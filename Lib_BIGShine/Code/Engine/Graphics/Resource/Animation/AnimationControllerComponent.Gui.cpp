#include "PrecompiledHeader.h"

// 通常 Inspector GUI / Sequencer GUI

#include "AnimationControllerComponent.h"
#include "AnimSequenceAdapter.h"
#include "Engine/GamePlay/Core/Object/GameObject.h"
#include "Engine/GamePlay/Core/Component/MotionWarpComponent.h"
#include "Engine/GamePlay/Core/Object/GameObjectManager.h"
#include "AnimationDataAsset.h"
#include "PoseLibraryResourceManager.h"
#include "IKMapComponent.h"
#include "Editor/AssetSlotGui.h"
#include "Engine/Platform/WindowsDialogHelper.h"
#include "Engine/Debug/TracyProfiler.h"

#include <imgui.h>
#include <imgui_stdlib.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <cmath>
#include <cctype>
#include <unordered_map>
#include <iterator>

namespace ed = ax::NodeEditor;

namespace
{
    bool ContainsCaseInsensitive(const std::string& text_, const std::string& query_)
    {
        if (query_.empty())
        {
            return true;
        }

        return std::search(
            text_.begin(), text_.end(),
            query_.begin(), query_.end(),
            [](unsigned char left_, unsigned char right_)
            {
                return std::tolower(left_) == std::tolower(right_);
            }) != text_.end();
    }
}

void AnimationControllerComponent::MarkSequenceAdapterDirty()
{
    // ステートイベントを編集したあとは、ImSequencer用のフレーム配列を次回表示時に組み直す。
    sequenceAdapterDirty = true;
}

void AnimationControllerComponent::RefreshSequenceAdapter()
{
    BS_PROFILE_SCOPE("RefreshSequenceAdapter");

    // SequencerAdapterは編集対象ステートとfpsを持つ表示用キャッシュなので、必要なときだけ同期する。
    if (sequenceAdapterState != editingState)
    {
        sequenceAdapterState = editingState;
        sequenceAdapterDirty = true;
    }

    sequenceAdapter.targetState = editingState;
    sequenceAdapter.duration = 0.0f;
    sequenceAdapter.fps = 60.0f;

    if (editingState && modelComponent)
    {
        if (editingState->type == AnimStateType::SEQUENCE)
        {
            for (const AnimSequenceClip& clip_ : editingState->sequenceClips)
            {
                sequenceAdapter.duration = (std::max)(sequenceAdapter.duration, clip_.endTime);
            }
            sequenceAdapter.duration = (std::max)(sequenceAdapter.duration, 1.0f);
        }
        else
        {
            sequenceAdapter.duration = modelComponent->GetAnimationDuration(editingState->animationIndex);
        }
    }

    if (sequenceAdapterDirty)
    {
        sequenceAdapter.SyncFrames();
        sequenceAdapterDirty = false;
    }
}

void AnimationControllerComponent::MarkActionCategoryCacheDirty()
{
    actionCategoryCacheDirty = true;
}

void AnimationControllerComponent::RefreshActionCategoryCache()
{
    BS_PROFILE_SCOPE("RefreshActionCategoryCache");

    // アクション候補はローカル、親、子、グローバルをまとめてポップアップに出すため、階層ごとに分類して保持する。
    std::shared_ptr<GameObject> ownerShared_ = GetGameObject();
    GameObject* owner_ = ownerShared_.get();
    if (cachedActionOwner != owner_)
    {
        cachedActionOwner = owner_;
        actionCategoryCacheDirty = true;
    }
    if (!actionCategoryCacheDirty)
    {
        return;
    }

    cachedActionCategories.clear();

    auto addRegistryCategories_ = [&](ActionRegistry& registry_, const std::string& sourceLabel_)
    {
        std::vector<std::string> categories_ = registry_.GetCategories();
        std::sort(categories_.begin(), categories_.end());
        for (const std::string& category_ : categories_)
        {
            CachedActionCategory entry_;
            entry_.category = category_;
            entry_.menuLabel = sourceLabel_ + " " + category_;
            entry_.actionNames = registry_.GetActionNames(category_);
            std::sort(entry_.actionNames.begin(), entry_.actionNames.end());
            cachedActionCategories.push_back(std::move(entry_));
        }
    };

    if (ownerShared_)
    {
        addRegistryCategories_(ownerShared_->localRegistry, "[Self]");

        auto parentTransform_ = ownerShared_->transform ? ownerShared_->transform->parent.lock() : nullptr;
        while (parentTransform_)
        {
            auto parentObject_ = parentTransform_->gameObject.lock();
            if (!parentObject_)
            {
                break;
            }

            addRegistryCategories_(parentObject_->localRegistry, "[Parent:" + parentObject_->GetName() + "]");
            parentTransform_ = parentObject_->transform ? parentObject_->transform->parent.lock() : nullptr;
        }

        auto collectChildActions_ = [&](auto&& self_, const std::shared_ptr<GameObject>& object_) -> void
        {
            if (!object_ || !object_->transform)
            {
                return;
            }

            for (const auto& childTransform_ : object_->transform->children)
            {
                if (!childTransform_)
                {
                    continue;
                }

                auto childObject_ = childTransform_->gameObject.lock();
                if (!childObject_)
                {
                    continue;
                }

                addRegistryCategories_(childObject_->localRegistry, "[Child:" + childObject_->GetName() + "]");
                self_(self_, childObject_);
            }
        };
        collectChildActions_(collectChildActions_, ownerShared_);
    }

    addRegistryCategories_(ActionRegistry::Instance(), "[Global]");
    actionCategoryCacheDirty = false;
}

void AnimationControllerComponent::MarkStateGuiCacheDirty()
{
    stateGuiCacheDirty = true;
}

void AnimationControllerComponent::RefreshStateGuiCache()
{
    // ステート数が増えてもGUIが重くならないよう、名前フィルタ後のindexだけをキャッシュしてリスト表示に使う。
    if (!stateGuiCacheDirty)
    {
        return;
    }

    cachedStateGuiEntries.clear();
    cachedStateGuiEntries.reserve(states.size());
    for (auto& [name_, statePtr_] : states)
    {
        cachedStateGuiEntries.push_back({ name_, statePtr_.get() });
    }
    std::sort(
        cachedStateGuiEntries.begin(),
        cachedStateGuiEntries.end(),
        [](const StateGuiEntry& left_, const StateGuiEntry& right_)
        {
            return left_.name < right_.name;
        });
    stateGuiCacheDirty = false;
}

void AnimationControllerComponent::MarkBlackboardGuiCacheDirty()
{
    blackboardGuiCacheDirty = true;
}

void AnimationControllerComponent::RefreshBlackboardGuiCache()
{
    // Blackboardのキー一覧は追加削除時だけ更新し、描画中は安定した順序で参照できるようにする。
    if (!blackboardGuiCacheDirty)
    {
        return;
    }

    const BlackboardCategory& blackboard_ = GetEditableBlackboard();
    cachedBlackboardKeys.clear();
    cachedBlackboardKeys.reserve(blackboard_.size());
    for (const auto& [key_, value_] : blackboard_)
    {
        cachedBlackboardKeys.push_back(key_);
    }
    std::sort(cachedBlackboardKeys.begin(), cachedBlackboardKeys.end());
    blackboardGuiCacheDirty = false;
}

void AnimationControllerComponent::MarkAnimationMaskCacheDirty()
{
    animationMaskCacheDirty = true;
}

void AnimationControllerComponent::RefreshAnimationMaskCache()
{
    BS_PROFILE_SCOPE("RefreshAnimationMaskCache");

    // ブレンドマスクは階層継承を表示するため、ノード深度と親からの選択状態を先に展開しておく。
    if (animationMaskCacheState != editingState)
    {
        animationMaskCacheState = editingState;
        animationMaskCacheDirty = true;
    }
    if (!animationMaskCacheDirty)
    {
        return;
    }

    cachedNodeDepths.clear();
    cachedMaskInheritedFlags.clear();
    cachedMaskRootNodeSet.clear();
    if (!editingState || !modelComponent)
    {
        animationMaskCacheDirty = false;
        return;
    }

    const auto& nodes_ = modelComponent->GetNodes();
    cachedNodeDepths.assign(nodes_.size(), 0);
    cachedMaskInheritedFlags.assign(nodes_.size(), false);
    cachedMaskRootNodeSet.insert(
        editingState->blendMaskRootNodes.begin(),
        editingState->blendMaskRootNodes.end());

    for (int nodeIndex_ = 0; nodeIndex_ < static_cast<int>(nodes_.size()); ++nodeIndex_)
    {
        int depth_ = 0;
        int parentIndex_ = nodes_[nodeIndex_].parentIndex;
        bool inherited_ = false;
        while (parentIndex_ >= 0 && parentIndex_ < static_cast<int>(nodes_.size()))
        {
            ++depth_;
            if (cachedMaskRootNodeSet.find(nodes_[parentIndex_].name) != cachedMaskRootNodeSet.end())
            {
                inherited_ = true;
            }
            parentIndex_ = nodes_[parentIndex_].parentIndex;
        }
        cachedNodeDepths[nodeIndex_] = depth_;
        cachedMaskInheritedFlags[nodeIndex_] = inherited_;
    }

    animationMaskCacheDirty = false;
}

void AnimationControllerComponent::MarkEffectAssetCacheDirty()
{
    effectAssetCacheDirty = true;
}

void AnimationControllerComponent::RefreshEffectAssetCache()
{
    BS_PROFILE_SCOPE("RefreshEffectAssetCache");

    // イベントから参照するVFXアセットは管理側のキーをGUI選択用に集め、手入力ミスを減らす。
    std::shared_ptr<GameObject> owner_ = GetGameObject();
    if (cachedEffectAssetOwner != owner_.get())
    {
        cachedEffectAssetOwner = owner_.get();
        effectAssetCacheDirty = true;
    }
    if (!effectAssetCacheDirty)
    {
        return;
    }

    cachedParticleAssetKeys.clear();
    cachedMeshEffectAssetKeys.clear();

    if (owner_)
    {
        const auto& effectManager_ = owner_->GetManager().GetEffectManager();
        cachedParticleAssetKeys = effectManager_.GetParticleAssetKeys();
        cachedMeshEffectAssetKeys = effectManager_.GetMeshVFXAssetKeys();

        const std::vector<std::string>& sequenceAssetKeys_ = effectManager_.GetVFXSequenceAssetKeys();
        cachedMeshEffectAssetKeys.insert(
            cachedMeshEffectAssetKeys.end(),
            sequenceAssetKeys_.begin(),
            sequenceAssetKeys_.end());

        std::sort(cachedParticleAssetKeys.begin(), cachedParticleAssetKeys.end());
        std::sort(cachedMeshEffectAssetKeys.begin(), cachedMeshEffectAssetKeys.end());
        cachedMeshEffectAssetKeys.erase(
            std::unique(cachedMeshEffectAssetKeys.begin(), cachedMeshEffectAssetKeys.end()),
            cachedMeshEffectAssetKeys.end());
    }

    effectAssetCacheDirty = false;
}

void AnimationControllerComponent::PreviewStateAtTime(AnimState* state_, float time_)
{
    BS_PROFILE_SCOPE("ScrubAnimationPreview");

    // Sequencer上のフレーム移動は再生状態を変えず、選択ステートの指定時刻だけをモデルへプレビュー反映する。
    if (!state_)
    {
        return;
    }
    if (animator.GetCurrentState() != state_)
    {
        ChangeState(state_->name, 0.0f);
    }
    SetAnimatorTime(time_);
}

void AnimationControllerComponent::Gui()
{
    BS_PROFILE_SCOPE("AnimationControllerComponent::Gui");

    if (!modelComponent)
    {
        return;
    }

    {
        BS_PROFILE_SCOPE("Animation GUI::Runtime Playback");

        // 実行中の再生状態を確認しつつ、エディタから任意ステートへ遷移できるデバッグ領域。
        ImGui::Text(IM_U8("モデル %s"), modelComponent->GetModelName().c_str());
        ImGui::TextDisabled(IM_U8("アニメーションエディターはメインメニューのWindowから開きます。"));

        ImGui::SeparatorText(IM_U8("実行中の再生###Runtime Playback"));
        const AnimState* runtimeState_ = animator.GetCurrentState();
        if (runtimeState_)
        {
            ImGui::Text(IM_U8("状態 %s"), runtimeState_->name.c_str());

            const float duration_ = (std::max)(animator.GetCurrentSampleDuration(), 0.001f);
            float playbackTime_ = std::clamp(animator.GetCurrentFadeTime(), 0.0f, duration_);
            if (ImGui::SliderFloat(
                IM_U8("再生位置###Playback Time"),
                &playbackTime_,
                0.0f,
                duration_,
                "%.3f sec"))
            {
                animator.SetCurrentTime(playbackTime_);
            }

            ImGui::Text("%.3f / %.3f sec", animator.GetCurrentFadeTime(), duration_);
        }
        else
        {
            ImGui::TextDisabled(IM_U8("再生中のアニメーションはありません。"));
        }


        ImGui::Text(
            IM_U8("ルートモーション %.3f %.3f %.3f"),
            rootMotionDelta.x,
            rootMotionDelta.y,
            rootMotionDelta.z);
    }

    {
        BS_PROFILE_SCOPE("Animation GUI::State Assets");

        ImGui::SeparatorText(IM_U8("ステートアセット###State Assets"));
        if (AssetSlotGui::Draw(
            "Import State",
            AssetSlotType::JSON,
            stateAssetImportPath,
            nullptr,
            "Data/Animation/StateData"))
        {
            if (!stateAssetImportPath.empty())
            {
                const bool loaded_ = LoadStateAsset(stateAssetImportPath);
                stateAssetStatus = loaded_
                    ? "Loaded: " + stateAssetImportPath
                    : "Not an AnimationState asset: " + stateAssetImportPath;
            }
        }
        if (!stateAssetStatus.empty())
        {
            ImGui::TextWrapped("%s", stateAssetStatus.c_str());
        }

        ImGui::Checkbox(IM_U8("遷移グラフを使う###useTransitionGraph"), &useTransitionGraph);
    }

    ImGui::Separator();


    if (ImGui::CollapsingHeader(IM_U8("モデルのクリップからステートを追加###Add State From Model Clip"), ImGuiTreeNodeFlags_None))
    {
        BS_PROFILE_SCOPE("Animation GUI::Add State From Model Clip");

        // モデル内クリップからステートを作る入口。既存名と衝突する場合は連番を付けて登録する。
        static int selectedAnimIndex_ = -1;
        const auto& animations_ = modelComponent->GetAnimations();

        ImGui::BeginChild("ModelAnimationClips", ImVec2(0.0f, 140.0f), true);
        ImGuiListClipper clipper_;
        clipper_.Begin(static_cast<int>(animations_.size()));
        while (clipper_.Step())
        {
            for (int index_ = clipper_.DisplayStart; index_ < clipper_.DisplayEnd; ++index_)
            {
                if (ImGui::Selectable(
                    animations_[index_].name.c_str(),
                    selectedAnimIndex_ == index_))
                {
                    selectedAnimIndex_ = index_;
                }
            }
        }
        ImGui::EndChild();

        if (selectedAnimIndex_ >= 0 &&
            selectedAnimIndex_ < static_cast<int>(animations_.size()) &&
            ImGui::Button(IM_U8("選択したクリップからステートを作成###Create State From Selected Clip"), ImVec2(-1.0f, 0.0f)))
        {
            std::string stateName_ = animations_[selectedAnimIndex_].name;
            const std::string baseName_ = stateName_;
            int suffix_ = 2;
            while (states.find(stateName_) != states.end())
            {
                stateName_ = baseName_ + "_" + std::to_string(suffix_++);
            }
            AddState(stateName_, selectedAnimIndex_);
            editingState = states[stateName_].get();
        }
    }

    ImGui::Separator();


    ImGui::TextColored(ImVec4(1, 1, 0, 1), "Registered Animation States");

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.12f, 0.12f, 0.12f, 1.0f));

    if (ImGui::BeginChild("StatesRegion", ImVec2(0, 200), true))
    {
        BS_PROFILE_SCOPE("Animation GUI::State List");

        // ステート一覧は検索とListClipperで軽くし、選択時はSequencerとマスクキャッシュも編集対象へ合わせる。
        std::string targetToDelete = "";

        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##StateSearch", "Search states...", &stateSearchText);
        ImGui::Separator();

        RefreshStateGuiCache();
        auto DrawStateRow_ = [&](const StateGuiEntry& entry_)
        {
            const std::string& name_ = entry_.name;
            AnimState* state_ = entry_.state;
            if (!state_)
            {
                return;
            }

            ImGui::PushID(name_.c_str());

            bool isCurrent_ = (animator.GetCurrentState() == state_);
            bool isEditing_ = (editingState == state_);


            if (isCurrent_) {
                ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.2f, 0.4f, 0.2f, 1.0f));
            }



            if (ImGui::Selectable(name_.c_str(), isEditing_, ImGuiSelectableFlags_AllowOverlap)) {
                editingState = state_;
                MarkSequenceAdapterDirty();
                MarkAnimationMaskCacheDirty();
            }

            if (isCurrent_)
            {
                ImGui::PopStyleColor();
            }


            ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - 150.0f);
            if (ImGui::SmallButton(IM_U8("保存###Save")))
            {
                const auto pathIt_ = stateAssetPaths.find(name_);
                const std::string path_ = pathIt_ != stateAssetPaths.end()
                    ? pathIt_->second
                    : std::string();
                stateAssetStatus = SaveStateAsset(name_, path_)
                    ? "Saved state: " + name_
                    : "Failed to save state: " + name_;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton(IM_U8("再生###Play"))) {
                ChangeState(name_, 0.2f);

                useTransitionGraph = false;
            }
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.4f, 0.1f, 0.1f, 1.0f));
            if (ImGui::SmallButton("X"))
            {
                targetToDelete = name_;
            }
            ImGui::PopStyleColor();

            ImGui::PopID();
        };

        if (stateSearchText.empty())
        {
            ImGuiListClipper clipper_;
            clipper_.Begin(static_cast<int>(cachedStateGuiEntries.size()));
            while (clipper_.Step())
            {
                for (int index_ = clipper_.DisplayStart;
                    index_ < clipper_.DisplayEnd && index_ < static_cast<int>(cachedStateGuiEntries.size());
                    ++index_)
                {
                    DrawStateRow_(cachedStateGuiEntries[index_]);
                }
            }
        }
        else
        {
            for (const StateGuiEntry& entry_ : cachedStateGuiEntries)
            {
                if (!ContainsCaseInsensitive(entry_.name, stateSearchText))
                {
                    continue;
                }
                DrawStateRow_(entry_);
            }
        }

        if (!targetToDelete.empty()) {
            if (editingState && editingState->name == targetToDelete)
            {
                editingState = nullptr;
            }
            RemoveState(targetToDelete);
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();


    ImGui::SeparatorText(IM_U8("ステートの設定###State Properties"));
    if (editingState)
    {
        BS_PROFILE_SCOPE("Animation GUI::State Properties");

        // ここから下は選択中ステートの詳細設定。名前変更、種類、ブレンド、RootMotionまでを直接編集する。
        ImGui::Text(IM_U8("編集中 %s"), editingState->name.c_str());

        if (stateRenameSourceName != editingState->name)
        {
            stateRenameSourceName = editingState->name;
            stateRenameText = editingState->name;
        }
        ImGui::SetNextItemWidth(-90.0f);
        const bool renameSubmitted_ = ImGui::InputText(
            "##StateName",
            &stateRenameText,
            ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        const bool renameClicked_ = ImGui::Button(IM_U8("名前を変更###Rename"));
        if (renameSubmitted_ || renameClicked_)
        {
            const std::string oldName_ = editingState->name;
            if (RenameState(oldName_, stateRenameText))
            {
                stateRenameSourceName = stateRenameText;
                stateAssetStatus = "Renamed state: " + oldName_ + " -> " + stateRenameText;
            }
            else
            {
                stateAssetStatus = "Failed to rename state. Name is empty or already in use.";
                stateRenameText = oldName_;
            }
        }

        const auto statePathIt_ = stateAssetPaths.find(editingState->name);
        const std::string currentStatePath_ = statePathIt_ != stateAssetPaths.end()
            ? statePathIt_->second
            : std::string();
        ImGui::TextDisabled(
            "%s",
            currentStatePath_.empty() ? "Unsaved state asset" : currentStatePath_.c_str());

        if (ImGui::Button(IM_U8("ステートを保存###Save State")))
        {
            stateAssetStatus = SaveStateAsset(editingState->name, currentStatePath_)
                ? "Saved state: " + editingState->name
                : "Failed to save state: " + editingState->name;
        }
        ImGui::SameLine();
        if (ImGui::Button(IM_U8("ステートを別名で保存...###Save State As...")))
        {
            const std::string initialPath_ = currentStatePath_.empty()
                ? BuildDefaultStateAssetPath(editingState->name)
                : currentStatePath_;
            const std::string selectedPath_ = WindowsDialogHelper::SaveJsonDialog(
                L"Save Animation State",
                initialPath_);
            if (!selectedPath_.empty())
            {
                stateAssetStatus = SaveStateAsset(editingState->name, selectedPath_)
                    ? "Saved state: " + selectedPath_
                    : "Failed to save state: " + selectedPath_;
            }
        }
        if (!currentStatePath_.empty())
        {
            ImGui::SameLine();
            if (ImGui::Button(IM_U8("ステートを再読み込み###Reload State")))
            {
                const std::string stateName_ = editingState->name;
                stateAssetStatus = LoadStateAsset(currentStatePath_)
                    ? "Reloaded state: " + stateName_
                    : "Failed to reload state: " + currentStatePath_;
            }
        }

        ImGui::TextUnformatted(IM_U8("ステートの種類"));
        int currentType_ = static_cast<int>(editingState->type);
        if (ImGui::RadioButton("Single", currentType_ == static_cast<int>(AnimStateType::Single)))
        {
            editingState->type = AnimStateType::Single;
            MarkSequenceAdapterDirty();
        }
        ImGui::SameLine();
        if (ImGui::RadioButton("Blend 1D", currentType_ == static_cast<int>(AnimStateType::Blend1D)))
        {
            editingState->type = AnimStateType::Blend1D;
            MarkSequenceAdapterDirty();
            MarkAnimationMaskCacheDirty();
        }
        ImGui::SameLine();
        if (ImGui::RadioButton("Blend 2D", currentType_ == static_cast<int>(AnimStateType::BLEND_2D)))
        {
            editingState->type = AnimStateType::BLEND_2D;
            MarkSequenceAdapterDirty();
        }
        ImGui::SameLine();
        if (ImGui::RadioButton("Custom", currentType_ == static_cast<int>(AnimStateType::Custom)))
        {
            editingState->type = AnimStateType::Custom;
            MarkSequenceAdapterDirty();
        }
        ImGui::SameLine();
        if (ImGui::RadioButton("Sequence", currentType_ == static_cast<int>(AnimStateType::SEQUENCE)))
        {
            editingState->type = AnimStateType::SEQUENCE;
            MarkSequenceAdapterDirty();
        }

        const auto& animations_ = modelComponent->GetAnimations();
        auto DrawAnimationIndex_ = [&](const char* label_, int& targetIndex_)
            {
                // アニメーション参照はインデックスで保存するため、候補名を検索しながら選べる共通UIにしている。
                ImGui::PushID(label_);
                const char* selectedName_ =
                    targetIndex_ >= 0 && targetIndex_ < static_cast<int>(animations_.size())
                    ? animations_[targetIndex_].name.c_str()
                    : "None";
                ImGui::SetNextItemWidth(-1.0f);
                if (ImGui::BeginCombo(label_, selectedName_))
                {
                    ImGui::SetNextItemWidth(-1.0f);
                    ImGui::InputTextWithHint(
                        "##AnimationClipSearch",
                        "Search animation clips...",
                        &animationClipSearchText);
                    ImGui::Separator();

                    if (animationClipSearchText.empty())
                    {
                        ImGuiListClipper clipper_;
                        clipper_.Begin(static_cast<int>(animations_.size()));
                        while (clipper_.Step())
                        {
                            for (int index_ = clipper_.DisplayStart; index_ < clipper_.DisplayEnd; ++index_)
                            {
                                if (ImGui::Selectable(
                                    animations_[index_].name.c_str(),
                                    targetIndex_ == index_))
                                {
                                    targetIndex_ = index_;
                                    MarkSequenceAdapterDirty();
                                    ImGui::CloseCurrentPopup();
                                }
                            }
                        }
                    }
                    else
                    {
                        for (int index_ = 0; index_ < static_cast<int>(animations_.size()); ++index_)
                        {
                            if (!ContainsCaseInsensitive(animations_[index_].name, animationClipSearchText))
                        {
                            continue;
                        }

                        if (ImGui::Selectable(
                                animations_[index_].name.c_str(),
                                targetIndex_ == index_))
                            {
                                targetIndex_ = index_;
                                MarkSequenceAdapterDirty();
                                ImGui::CloseCurrentPopup();
                            }
                        }
                    }
                    ImGui::EndCombo();
                }
                ImGui::PopID();
            };

        if (editingState->type == AnimStateType::Single)
        {
            // Singleは1つのアニメーションクリップをそのまま再生する通常ステート。
            DrawAnimationIndex_("Animation Clip", editingState->animationIndex);
        }
        else if (editingState->type == AnimStateType::Blend1D)
        {
            // Blend1Dはfloatパラメータを入力にして、A/Bクリップの重みと再生位相を補間する。
            DrawAnimationIndex_("Animation A", editingState->animIndexA);
            DrawAnimationIndex_("Animation B", editingState->animIndexB);

            ImGui::TextUnformatted(IM_U8("ブレンドパラメーター"));
            if (ImGui::Button(
                editingState->blendParamName.empty()
                ? "Select Blackboard Parameter"
                : editingState->blendParamName.c_str(),
                ImVec2(-1.0f, 0.0f)))
            {
                ImGui::OpenPopup("BlendParameterPopup");
            }
            if (ImGui::BeginPopup("BlendParameterPopup"))
            {
                RefreshBlackboardGuiCache();
                BlackboardCategory& editableBlackboard_ = GetEditableBlackboard();
                for (const std::string& parameterName_ : cachedBlackboardKeys)
                {
                    auto iterator_ = editableBlackboard_.find(parameterName_);
                    if (iterator_ != editableBlackboard_.end() &&
                        std::holds_alternative<float>(iterator_->second) &&
                        ImGui::MenuItem(parameterName_.c_str()))
                    {
                        editingState->blendParamName = parameterName_;
                    }
                }
                ImGui::EndPopup();
            }

            ImGui::SeparatorText(IM_U8("ブレンドのタイミング###Blend Timing"));
            ImGui::SliderFloat(
                IM_U8("既定のブレンド重み###Default Weight"),
                &editingState->blendDefaultWeight,
                0.0f,
                1.0f);
            ImGui::DragFloat(
                IM_U8("パラメーターの最小値###Parameter Min"),
                &editingState->blendParameterMin,
                0.01f);
            ImGui::DragFloat(
                IM_U8("パラメーターの最大値###Parameter Max"),
                &editingState->blendParameterMax,
                0.01f);
            ImGui::Checkbox(
                IM_U8("正規化した再生位置を同期###Synchronize Normalized Time"),
                &editingState->blendSyncNormalizedTime);
            ImGui::SliderFloat(
                IM_U8("アニメーションAの再生位相###Animation A Phase"),
                &editingState->blendPhaseOffsetA,
                -1.0f,
                1.0f);
            ImGui::SliderFloat(
                IM_U8("アニメーションBの再生位相###Animation B Phase"),
                &editingState->blendPhaseOffsetB,
                -1.0f,
                1.0f);
            ImGui::TextDisabled(
                IM_U8("位相は1周を1とした値です。0.5を指定するとアニメーションが半周ずれます。"));

            ImGui::SeparatorText(IM_U8("アニメーションマスク###Animation Mask"));
            if (ImGui::Checkbox(IM_U8("アニメーションマスクを使う###Use Animation Mask"), &editingState->blendUseMask))
            {
                MarkAnimationMaskCacheDirty();
            }
            if (editingState->blendUseMask)
            {
                // マスクはAnimation Bを適用するボーン範囲を指定するため、選択ノードの子孫もまとめて対象になる。
                ImGui::TextDisabled(
                    IM_U8("アニメーションBは選択したノードとその子孫にだけブレンドします。"));
                if (ImGui::SmallButton(IM_U8("マスクをクリア###Clear Mask")))
                {
                    editingState->blendMaskRootNodes.clear();
                    MarkAnimationMaskCacheDirty();
                }

                const auto& nodes_ = modelComponent->GetNodes();
                RefreshAnimationMaskCache();
                ImGui::BeginChild("AnimationMaskNodeList", ImVec2(0.0f, 190.0f), true);
                ImGuiListClipper maskClipper_;
                maskClipper_.Begin(static_cast<int>(nodes_.size()));
                while (maskClipper_.Step())
                {
                    for (int nodeIndex_ = maskClipper_.DisplayStart;
                        nodeIndex_ < maskClipper_.DisplayEnd;
                        ++nodeIndex_)
                    {
                        const auto& node_ = nodes_[nodeIndex_];
                        const int depth_ = nodeIndex_ < static_cast<int>(cachedNodeDepths.size())
                            ? cachedNodeDepths[nodeIndex_]
                            : 0;
                        const bool inherited_ = nodeIndex_ < static_cast<int>(cachedMaskInheritedFlags.size())
                            ? cachedMaskInheritedFlags[nodeIndex_]
                            : false;
                        bool selected_ = cachedMaskRootNodeSet.find(node_.name) != cachedMaskRootNodeSet.end();

                        ImGui::PushID(nodeIndex_);
                        ImGui::Indent(static_cast<float>(depth_) * 12.0f);
                        if (ImGui::Checkbox("##MaskNode", &selected_))
                        {
                            if (selected_)
                            {
                                editingState->blendMaskRootNodes.push_back(node_.name);
                            }
                            else
                            {
                                editingState->blendMaskRootNodes.erase(
                                    std::remove(
                                        editingState->blendMaskRootNodes.begin(),
                                        editingState->blendMaskRootNodes.end(),
                                        node_.name),
                                    editingState->blendMaskRootNodes.end());
                            }
                            MarkAnimationMaskCacheDirty();
                        }
                        ImGui::SameLine();
                        if (inherited_ && !selected_)
                        {
                            ImGui::TextDisabled("%s (Inherited)", node_.name.c_str());
                        }
                        else
                        {
                            ImGui::TextUnformatted(node_.name.c_str());
                        }
                        ImGui::Unindent(static_cast<float>(depth_) * 12.0f);
                        ImGui::PopID();
                    }
                }
                ImGui::EndChild();
            }
        }
        else if (editingState->type == AnimStateType::BLEND_2D)
        {
            // Blend2Dは移動入力などのVector2を使い、前後左右や斜め方向のクリップを同期しながら混ぜる。
            ImGui::SeparatorText(IM_U8("方向別アニメーション###Directional Animations"));
            if (ImGui::Button(IM_U8("前後斜めのテンプレートを適用###Apply F/B Lateral Template")))
            {
                editingState->blend2DUseEightDirections = false;
                editingState->blend2DUseForwardBackwardLateral = true;
                editingState->blend2DParamName = "MoveInput";
                editingState->blend2DDefaultInput = { 0.0f, 1.0f };
                editingState->blend2DSyncNormalizedTime = true;
                editingState->blend2DIdleThreshold = 0.05f;
            }
            if (ImGui::Checkbox(
                IM_U8("前後斜めのクリップを使う###Use F/B Lateral Clips"),
                &editingState->blend2DUseForwardBackwardLateral) &&
                editingState->blend2DUseForwardBackwardLateral)
            {
                editingState->blend2DUseEightDirections = false;
            }
            if (ImGui::Checkbox(
                IM_U8("8方向のクリップを使う###Use 8 Direction Clips"),
                &editingState->blend2DUseEightDirections) &&
                editingState->blend2DUseEightDirections)
            {
                editingState->blend2DUseForwardBackwardLateral = false;
            }
            ImGui::Checkbox(IM_U8("待機・停止クリップを使う###Use Idle / Stop Clip"), &editingState->blend2DUseIdleStop);
            if (editingState->blend2DUseIdleStop &&
                ImGui::TreeNode(IM_U8("待機・停止（0, 0）###Idle / Stop (0, 0)")))
            {
                DrawAnimationIndex_(
                    "Idle Animation", editingState->blend2DIdleAnimationIndex);
                ImGui::SliderFloat(
                    IM_U8("待機の再生位相###Idle Phase"),
                    &editingState->blend2DIdlePhaseOffset,
                    -1.0f,
                    1.0f);
                ImGui::DragFloat(
                    IM_U8("待機のしきい値###Idle Threshold"),
                    &editingState->blend2DIdleThreshold,
                    0.01f,
                    0.0f,
                    1.0f);
                ImGui::TreePop();
            }
            if (ImGui::TreeNode(IM_U8("前（0, +1）###Forward (0, +1)")))
            {
                DrawAnimationIndex_(
                    "Forward Animation", editingState->blend2DForwardAnimationIndex);
                ImGui::SliderFloat(
                    IM_U8("前の再生位相###Forward Phase"),
                    &editingState->blend2DForwardPhaseOffset,
                    -1.0f,
                    1.0f);
                ImGui::TreePop();
            }
            if (ImGui::TreeNode(IM_U8("後ろ（0, -1）###Backward (0, -1)")))
            {
                DrawAnimationIndex_(
                    "Backward Animation", editingState->blend2DBackwardAnimationIndex);
                ImGui::SliderFloat(
                    IM_U8("後ろの再生位相###Backward Phase"),
                    &editingState->blend2DBackwardPhaseOffset,
                    -1.0f,
                    1.0f);
                ImGui::TreePop();
            }
            if (!editingState->blend2DUseForwardBackwardLateral &&
                ImGui::TreeNode(IM_U8("左（-1, 0）###Left (-1, 0)")))
            {
                DrawAnimationIndex_(
                    "Left Animation", editingState->blend2DLeftAnimationIndex);
                ImGui::SliderFloat(
                    IM_U8("左の再生位相###Left Phase"),
                    &editingState->blend2DLeftPhaseOffset,
                    -1.0f,
                    1.0f);
                ImGui::TreePop();
            }
            if (!editingState->blend2DUseForwardBackwardLateral &&
                ImGui::TreeNode(IM_U8("右（+1, 0）###Right (+1, 0)")))
            {
                DrawAnimationIndex_(
                    "Right Animation", editingState->blend2DRightAnimationIndex);
                ImGui::SliderFloat(
                    IM_U8("右の再生位相###Right Phase"),
                    &editingState->blend2DRightPhaseOffset,
                    -1.0f,
                    1.0f);
                ImGui::TreePop();
            }
            if (editingState->blend2DUseEightDirections ||
                editingState->blend2DUseForwardBackwardLateral)
            {
                if (ImGui::TreeNode(IM_U8("左前（-1, +1）###Forward Left (-1, +1)")))
                {
                    DrawAnimationIndex_(
                        "Forward Left Animation",
                        editingState->blend2DForwardLeftAnimationIndex);
                    ImGui::SliderFloat(
                        IM_U8("左前の再生位相###Forward Left Phase"),
                        &editingState->blend2DForwardLeftPhaseOffset,
                        -1.0f,
                        1.0f);
                    ImGui::TreePop();
                }
                if (ImGui::TreeNode(IM_U8("右前（+1, +1）###Forward Right (+1, +1)")))
                {
                    DrawAnimationIndex_(
                        "Forward Right Animation",
                        editingState->blend2DForwardRightAnimationIndex);
                    ImGui::SliderFloat(
                        IM_U8("右前の再生位相###Forward Right Phase"),
                        &editingState->blend2DForwardRightPhaseOffset,
                        -1.0f,
                        1.0f);
                    ImGui::TreePop();
                }
                if (editingState->blend2DUseForwardBackwardLateral &&
                    ImGui::TreeNode(IM_U8("左前90度（-1, +0）###Forward Left 90 (-1, +0)")))
                {
                    DrawAnimationIndex_(
                        "Forward Left 90 Animation",
                        editingState->blend2DForwardLeft90AnimationIndex);
                    ImGui::SliderFloat(
                        IM_U8("左前90°の再生位相###Forward Left 90 Phase"),
                        &editingState->blend2DForwardLeft90PhaseOffset,
                        -1.0f,
                        1.0f);
                    ImGui::TreePop();
                }
                if (editingState->blend2DUseForwardBackwardLateral &&
                    ImGui::TreeNode(IM_U8("右前90度（+1, +0）###Forward Right 90 (+1, +0)")))
                {
                    DrawAnimationIndex_(
                        "Forward Right 90 Animation",
                        editingState->blend2DForwardRight90AnimationIndex);
                    ImGui::SliderFloat(
                        IM_U8("右前90°の再生位相###Forward Right 90 Phase"),
                        &editingState->blend2DForwardRight90PhaseOffset,
                        -1.0f,
                        1.0f);
                    ImGui::TreePop();
                }
                if (ImGui::TreeNode(IM_U8("左後ろ（-1, -1）###Backward Left (-1, -1)")))
                {
                    DrawAnimationIndex_(
                        "Backward Left Animation",
                        editingState->blend2DBackwardLeftAnimationIndex);
                    ImGui::SliderFloat(
                        IM_U8("左後ろの再生位相###Backward Left Phase"),
                        &editingState->blend2DBackwardLeftPhaseOffset,
                        -1.0f,
                        1.0f);
                    ImGui::TreePop();
                }
                if (ImGui::TreeNode(IM_U8("右後ろ（+1, -1）###Backward Right (+1, -1)")))
                {
                    DrawAnimationIndex_(
                        "Backward Right Animation",
                        editingState->blend2DBackwardRightAnimationIndex);
                    ImGui::SliderFloat(
                        IM_U8("右後ろの再生位相###Backward Right Phase"),
                        &editingState->blend2DBackwardRightPhaseOffset,
                        -1.0f,
                        1.0f);
                    ImGui::TreePop();
                }
                if (editingState->blend2DUseForwardBackwardLateral &&
                    ImGui::TreeNode(IM_U8("左後ろ90度（-1, 0）###Backward Left 90 (-1, 0)")))
                {
                    DrawAnimationIndex_(
                        "Backward Left 90 Animation",
                        editingState->blend2DBackwardLeft90AnimationIndex);
                    ImGui::SliderFloat(
                        IM_U8("左後ろ90°の再生位相###Backward Left 90 Phase"),
                        &editingState->blend2DBackwardLeft90PhaseOffset,
                        -1.0f,
                        1.0f);
                    ImGui::TreePop();
                }
                if (editingState->blend2DUseForwardBackwardLateral &&
                    ImGui::TreeNode(IM_U8("右後ろ90度（+1, 0）###Backward Right 90 (+1, 0)")))
                {
                    DrawAnimationIndex_(
                        "Backward Right 90 Animation",
                        editingState->blend2DBackwardRight90AnimationIndex);
                    ImGui::SliderFloat(
                        IM_U8("右後ろ90°の再生位相###Backward Right 90 Phase"),
                        &editingState->blend2DBackwardRight90PhaseOffset,
                        -1.0f,
                        1.0f);
                    ImGui::TreePop();
                }
            }

            ImGui::SeparatorText(IM_U8("ブレンド入力###Blend Input"));
            // 入力パラメータはVector2型のBlackboardだけに限定して、型違いの設定を避ける。
            if (ImGui::Button(
                editingState->blend2DParamName.empty()
                ? "Select Vector2 Parameter"
                : editingState->blend2DParamName.c_str(),
                ImVec2(-1.0f, 0.0f)))
            {
                ImGui::OpenPopup("Blend2DParameterPopup");
            }
            if (ImGui::BeginPopup("Blend2DParameterPopup"))
            {
                RefreshBlackboardGuiCache();
                BlackboardCategory& editableBlackboard_ = GetEditableBlackboard();
                for (const std::string& parameterName_ : cachedBlackboardKeys)
                {
                    auto iterator_ = editableBlackboard_.find(parameterName_);
                    if (iterator_ != editableBlackboard_.end() &&
                        std::holds_alternative<DirectX::SimpleMath::Vector2>(iterator_->second) &&
                        ImGui::MenuItem(parameterName_.c_str()))
                    {
                        editingState->blend2DParamName = parameterName_;
                    }
                }
                ImGui::EndPopup();
            }

            ImGui::DragFloat2(
                IM_U8("既定の入力###Default Input"),
                &editingState->blend2DDefaultInput.x,
                0.01f,
                -1.0f,
                1.0f);
            ImGui::Checkbox(
                IM_U8("正規化した再生位置を同期###Synchronize Normalized Time##Blend2D"),
                &editingState->blend2DSyncNormalizedTime);
            if (editingState->blend2DUseForwardBackwardLateral)
            {
                ImGui::TextDisabled(
                    IM_U8("Yで前進・後退を選び、Xで横方向の角度0・45・90度のクリップを混ぜます。"));
            }
            else
            {
                ImGui::TextDisabled(
                    IM_U8("Xで左・右、Yで後ろ・前をブレンドします。"));
                ImGui::TextDisabled(
                    IM_U8("斜め入力では、対応する2方向を自動でブレンドします。"));
            }
        }
        else if (editingState->type == AnimStateType::Custom)
        {
            // CustomはPose Animation Creatorで作った独自ポーズ列を参照するため、ライブラリ内の名前から選ぶ。
            if (poseLibrary && !poseLibrary->customAnims.empty())
            {
                ImGui::TextUnformatted(IM_U8("カスタムアニメーション"));
                ImGui::BeginChild("CustomAnimationList", ImVec2(0.0f, 110.0f), true);
                ImGuiListClipper customClipper_;
                customClipper_.Begin(static_cast<int>(poseLibrary->customAnims.size()));
                while (customClipper_.Step())
                {
                    for (int index_ = customClipper_.DisplayStart;
                        index_ < customClipper_.DisplayEnd;
                        ++index_)
                    {
                        if (ImGui::Selectable(
                            poseLibrary->customAnims[index_].name.c_str(),
                            editingState->customAnimIndex == index_))
                        {
                            editingState->customAnimIndex = index_;
                        }
                    }
                }
                ImGui::EndChild();
            }
            else
            {
                ImGui::TextDisabled(IM_U8("カスタムアニメーションはPose Animation Creatorで作成します。"));
            }
        }
        else if (editingState->type == AnimStateType::SEQUENCE)
        {
            // Sequenceは複数クリップを1つのステートとして扱い、コンボやボス行動の時間割を作る。
            ImGui::SeparatorText(IM_U8("アニメーションシーケンスのクリップ###Animation Sequence Clips"));
            if (ImGui::Button(IM_U8("シーケンスクリップを追加###Add Sequence Clip")))
            {
                AnimSequenceClip clip_{};
                clip_.animationIndex = editingState->animationIndex;
                clip_.fitToRange = true;
                if (!editingState->sequenceClips.empty())
                {
                    clip_.startTime = editingState->sequenceClips.back().endTime;
                    clip_.endTime = clip_.startTime + 1.0f;
                }
                editingState->sequenceClips.push_back(clip_);
                MarkSequenceAdapterDirty();
            }
            ImGui::SameLine();
            if (ImGui::Button(IM_U8("開始順に並べる###Sort By Start")))
            {
                std::sort(
                    editingState->sequenceClips.begin(),
                    editingState->sequenceClips.end(),
                    [](const AnimSequenceClip& left_, const AnimSequenceClip& right_)
                    {
                        return left_.startTime < right_.startTime;
                    });
                MarkSequenceAdapterDirty();
            }

            int removeClipIndex_ = -1;
            ImGui::BeginChild("SequenceClipList", ImVec2(0.0f, 220.0f), true);
            for (int clipIndex_ = 0;
                clipIndex_ < static_cast<int>(editingState->sequenceClips.size());
                ++clipIndex_)
            {
                AnimSequenceClip& clip_ = editingState->sequenceClips[clipIndex_];
                ImGui::PushID(clipIndex_);

                const std::string label_ = "Clip " + std::to_string(clipIndex_);
                if (ImGui::TreeNode(label_.c_str()))
                {
                    // 既存ステート名を参照し、Sequence内に小さなステート列を組み立てる。
                    RefreshStateGuiCache();
                    const char* selectedStateName_ = clip_.stateName.empty()
                        ? "Direct Animation Clip"
                        : clip_.stateName.c_str();
                    if (ImGui::BeginCombo(IM_U8("参照するステート###Source State"), selectedStateName_))
                    {
                        if (ImGui::Selectable("Direct Animation Clip", clip_.stateName.empty()))
                        {
                            clip_.stateName.clear();
                        }
                        ImGui::Separator();
                        for (const StateGuiEntry& entry_ : cachedStateGuiEntries)
                        {
                            if (!entry_.state || entry_.state == editingState)
                            {
                                continue;
                            }

                            const bool selected_ = clip_.stateName == entry_.name;
                            if (ImGui::Selectable(entry_.name.c_str(), selected_))
                            {
                                clip_.stateName = entry_.name;
                                clip_.animationIndex = entry_.state->animationIndex;
                                MarkSequenceAdapterDirty();
                            }
                            if (selected_)
                            {
                                ImGui::SetItemDefaultFocus();
                            }
                        }
                        ImGui::EndCombo();
                    }
                    if (clip_.stateName.empty())
                    {
                        DrawAnimationIndex_("Animation", clip_.animationIndex);
                    }
                    if (ImGui::DragFloat(IM_U8("開始時刻###Start Time"), &clip_.startTime, 0.01f, 0.0f, clip_.endTime, "%.3f"))
                    {
                        clip_.startTime = (std::clamp)(clip_.startTime, 0.0f, clip_.endTime);
                        MarkSequenceAdapterDirty();
                    }
                    if (ImGui::DragFloat(IM_U8("終了時刻###End Time"), &clip_.endTime, 0.01f, clip_.startTime, 999.0f, "%.3f"))
                    {
                        clip_.endTime = (std::max)(clip_.endTime, clip_.startTime);
                        MarkSequenceAdapterDirty();
                    }
                    ImGui::DragFloat(IM_U8("クリップの開始位置###Clip Start Time"), &clip_.clipStartTime, 0.01f, 0.0f, 999.0f, "%.3f");
                    ImGui::Checkbox(IM_U8("参照区間を指定範囲に合わせる###Fit Source To Range"), &clip_.fitToRange);
                    if (!clip_.fitToRange)
                    {
                        ImGui::DragFloat(IM_U8("クリップの再生速度###Clip Speed"), &clip_.playbackSpeed, 0.05f, 0.01f, 10.0f, "%.2fx");
                    }
                    if (ImGui::Button(IM_U8("クリップを削除###Remove Clip")))
                    {
                        removeClipIndex_ = clipIndex_;
                    }
                    ImGui::TreePop();
                }

                ImGui::PopID();
            }
            ImGui::EndChild();

            if (removeClipIndex_ >= 0)
            {
                editingState->sequenceClips.erase(
                    editingState->sequenceClips.begin() + removeClipIndex_);
                MarkSequenceAdapterDirty();
            }
            ImGui::TextDisabled(IM_U8("イベントはAnimation Sequence Editorのタイムラインで編集します。"));
        }
        ImGui::DragFloat(IM_U8("速度###Speed"), &editingState->playbackSpeed, 0.05f);
        ImGui::InputText(IM_U8("速度倍率のパラメーター###Speed Multiplier Parameter"), &editingState->playbackSpeedParamName);
        ImGui::Checkbox(IM_U8("武器の軌道をサンプリング###Sample Weapon Hit Boxes"), &editingState->sampleWeaponHitBoxes);
        ImGui::Checkbox(IM_U8("ループ再生###Loop"), &editingState->isLoop);


        ImGui::Spacing();
        if (ImGui::TreeNode(IM_U8("ルートモーション設定###Root Motion Settings")))
        {

            // RootMotionは見た目のノード移動を抜き取り、GameObject側へ移動量として適用するための設定。
            ImGui::Checkbox(IM_U8("ルートモーションを有効化###Enable Root Motion"), &editingState->rootMotion.enable);
            ImGui::Checkbox(IM_U8("無効時に見た目の移動を除去###Cut Visual Motion When Disabled"), &editingState->rootMotion.cutVisualWhenDisabled);

            if (editingState->rootMotion.enable || editingState->rootMotion.cutVisualWhenDisabled)
            {
                ImGui::Indent();

                ImGui::DragFloat(IM_U8("ルートモーション倍率###Root Motion Scale"), &editingState->rootMotionScale, 0.01f);

                ImGui::TextUnformatted(IM_U8("ルートモーション倍率のカーブ"));
                if (ImGui::Button(
                    editingState->rootMotionScaleCurveName.empty()
                    ? "No Curve"
                    : editingState->rootMotionScaleCurveName.c_str(),
                    ImVec2(-1.0f, 0.0f)))
                {
                    ImGui::OpenPopup("RootMotionCurvePopup");
                }
                if (ImGui::BeginPopup("RootMotionCurvePopup"))
                {
                    if (ImGui::MenuItem(IM_U8("カーブなし###No Curve")))
                    {
                        editingState->rootMotionScaleCurveName.clear();
                    }
                    const std::vector<std::string> curveNames_ = curveComponent
                        ? curveComponent->GetTrackNames()
                        : std::vector<std::string>();
                    for (const std::string& curveName_ : curveNames_)
                    {
                        if (ImGui::MenuItem(curveName_.c_str()))
                        {
                            editingState->rootMotionScaleCurveName = curveName_;
                        }
                    }
                    ImGui::EndPopup();
                }

                ImGui::TextDisabled(IM_U8("最終ルートモーション = 移動差分 × 倍率 × カーブ値"));

                const std::string sourcePreview_ = editingState->rootMotion.sourceNodeName.empty()
                    ? std::string("Model Default (") + modelComponent->GetRootMotionName() + ")"
                    : editingState->rootMotion.sourceNodeName;
                ImGui::TextUnformatted(IM_U8("モーションの基準ノード"));
                if (ImGui::Button(sourcePreview_.c_str(), ImVec2(-1.0f, 0.0f)))
                {
                    ImGui::OpenPopup("RootMotionNodePopup");
                }
                if (ImGui::BeginPopup("RootMotionNodePopup"))
                {
                    if (ImGui::MenuItem(IM_U8("モデルの既定値###Model Default")))
                    {
                        editingState->rootMotion.sourceNodeName.clear();
                    }

                    for (const auto& node_ : modelComponent->GetNodes())
                    {
                        if (ImGui::MenuItem(node_.name.c_str()))
                        {
                            editingState->rootMotion.sourceNodeName = node_.name;
                        }
                    }
                    ImGui::EndPopup();
                }
                ImGui::TextDisabled(IM_U8("見た目の移動除去が有効なら、ルートモーション無効時でも位置の移動成分を除去します。"));

                ImGui::Text(IM_U8("オブジェクトへ反映する位置"));
                ImGui::Checkbox("X##Pos", &editingState->rootMotion.applyPositionX);
                ImGui::SameLine();
                ImGui::Checkbox("Y##Pos", &editingState->rootMotion.applyPositionY);
                ImGui::SameLine();
                ImGui::Checkbox("Z##Pos", &editingState->rootMotion.applyPositionZ);

                ImGui::Text(IM_U8("基準ノードから追加で除去する位置成分"));
                ImGui::Checkbox("X##CutVisualPos", &editingState->rootMotion.cutVisualPositionX);
                ImGui::SameLine();
                ImGui::Checkbox("Y##CutVisualPos", &editingState->rootMotion.cutVisualPositionY);
                ImGui::SameLine();
                ImGui::Checkbox("Z##CutVisualPos", &editingState->rootMotion.cutVisualPositionZ);


                ImGui::Unindent();
            }

            ImGui::TreePop();
        }
        ImGui::TextDisabled(IM_U8("シーケンサーでイベントを編集するには、WindowのAnimation Sequenceを開きます。"));
    }
    else
    {
        ImGui::TextDisabled(IM_U8("一覧またはノードエディターで編集するステートを選んでください。"));
    }



    if (ImGui::CollapsingHeader(IM_U8("ブラックボードのパラメーター###Blackboard (Params)"), ImGuiTreeNodeFlags_DefaultOpen))
    {
        BS_PROFILE_SCOPE("Animation GUI::Blackboard Params");

        // ステート遷移やブレンド入力に使うランタイムパラメータを、ここで型付きで編集する。
        static char newVarName[64] = "";
        static int selectedType = 0; // 0:Float, 1:Int, 2:Bool, 3:Vector2
        const char* typeNames[] = { IM_U8("小数"), IM_U8("整数"), IM_U8("真偽値"), IM_U8("2次元ベクトル") };


        ImGui::SeparatorText(IM_U8("パラメーターを追加###Add New Parameter"));
        ImGui::SetNextItemWidth(150.0f);
        ImGui::InputText(IM_U8("名前###Name##BB"), newVarName, IM_ARRAYSIZE(newVarName));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(100.0f);
        ImGui::Combo(IM_U8("種類###Type##BB"), &selectedType, typeNames, IM_ARRAYSIZE(typeNames));
        ImGui::SameLine();
        if (ImGui::Button(IM_U8("追加###Add##BB")))
        {
            std::string name(newVarName);
            if (!name.empty() && GetEditableBlackboard().find(name) == GetEditableBlackboard().end())
            {
                switch (selectedType)
                {
                case 0: GetEditableBlackboard()[name] = 0.0f;
                    break;
                case 1: GetEditableBlackboard()[name] = 0;
                    break;
                case 2: GetEditableBlackboard()[name] = false;
                    break;
                case 3: GetEditableBlackboard()[name] = DirectX::SimpleMath::Vector2(0.0f, 0.0f);
                    break;
                }
                MarkBlackboardGuiCacheDirty();
                newVarName[0] = '\0';
            }
        }


        ImGui::SeparatorText(IM_U8("パラメーター###Parameters"));

        if (GetEditableBlackboard().empty())
        {
            ImGui::TextDisabled(IM_U8("パラメーターがありません。"));
        }
        else
        {
            std::string toDelete;
            BlackboardCategory& editableBlackboard_ = GetEditableBlackboard();
            RefreshBlackboardGuiCache();
            auto DrawBlackboardRow_ = [&](const std::string& key_, BlackBoardValue& val_)
            {
                ImGui::PushID(key_.c_str());


                ImGui::Text("%-20s", key_.c_str());
                ImGui::SameLine();


                if (auto* f = std::get_if<float>(&val_)) {
                    ImGui::SetNextItemWidth(100.0f);
                    ImGui::DragFloat("##v", f, 0.01f);
                }
                else if (auto* i = std::get_if<int>(&val_)) {
                    ImGui::SetNextItemWidth(100.0f);
                    ImGui::DragInt("##v", i);
                }
                else if (auto* b = std::get_if<bool>(&val_)) {
                    ImGui::Checkbox("##v", b);
                }
                else if (auto* v = std::get_if<DirectX::SimpleMath::Vector2>(&val_)) {
                    ImGui::SetNextItemWidth(180.0f);
                    ImGui::DragFloat2("##v", &v->x, 0.01f);
                }

                ImGui::SameLine();
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.4f, 0.1f, 0.1f, 1.0f));
                if (ImGui::Button("X##del"))
                {
                    toDelete = key_;
                }
                ImGui::PopStyleColor();

                ImGui::PopID();
            };

            ImGuiListClipper clipper_;
            clipper_.Begin(static_cast<int>(cachedBlackboardKeys.size()));
            while (clipper_.Step())
            {
                for (int index_ = clipper_.DisplayStart;
                    index_ < clipper_.DisplayEnd && index_ < static_cast<int>(cachedBlackboardKeys.size());
                    ++index_)
                {
                    const std::string& key_ = cachedBlackboardKeys[index_];
                    auto iterator_ = editableBlackboard_.find(key_);
                    if (iterator_ == editableBlackboard_.end())
                    {
                        continue;
                    }
                    DrawBlackboardRow_(iterator_->first, iterator_->second);
                }
            }
            if (!toDelete.empty())
            {
                editableBlackboard_.erase(toDelete);
                MarkBlackboardGuiCacheDirty();
            }
        }
    }

}

void AnimationControllerComponent::ShowSequencerEditor()
{
    BS_PROFILE_SCOPE("AnimationControllerComponent::ShowSequencerEditor");

    // 別ウィンドウでは選択ステートのClipとEventをタイムライン編集し、Inspector側のステート編集と同期する。
    ImGui::SetNextWindowSize(ImVec2(800, 400), ImGuiCond_FirstUseEver);


    if (!ImGui::Begin("Animation Sequence Editor", &showSequencerWindow))
    {
        ImGui::End();
        return;
    }

    if (!editingState)
    {
        ImGui::TextDisabled(IM_U8("イベントを編集するステートを選んでください。"));
        ImGui::End();
        return;

    }
    else
    {

        RefreshSequenceAdapter();
        if (sequencerSelectedEntry >= sequenceAdapter.GetItemCount())
        {
            sequencerSelectedEntry = -1;
        }


        int currentFrame = (int)(animator.GetCurrentFadeTime() * sequenceAdapter.fps);
        const int previousFrame_ = currentFrame;

        // ImSequencerの編集結果はフレーム値で返るため、対象イベントの秒数へ戻して保存する。


        ImGui::PushItemWidth(-1);



        if (ImGui::BeginChild("SequencerRegion", ImVec2(0, 300), true))
        {
            if (ImSequencer::Sequencer(&sequenceAdapter, &currentFrame, &sequencerExpanded, &sequencerSelectedEntry, &sequencerFirstFrame,
                ImSequencer::SEQUENCER_EDIT_ALL | ImSequencer::SEQUENCER_ADD |
                ImSequencer::SEQUENCER_DEL | ImSequencer::SEQUENCER_CHANGE_FRAME))
            {


                const int clipCount_ = sequenceAdapter.GetClipCount();
                if (sequencerSelectedEntry >= 0 && sequencerSelectedEntry < sequenceAdapter.GetItemCount())
                {
                    int* pStart, * pEnd;
                    sequenceAdapter.Get(sequencerSelectedEntry, &pStart, &pEnd, nullptr, nullptr);
                    if (sequencerSelectedEntry < clipCount_)
                    {
                        auto& clip_ = sequenceAdapter.targetState->sequenceClips[sequencerSelectedEntry];
                        clip_.startTime = sequenceAdapter.ToTime(*pStart);
                        clip_.endTime = sequenceAdapter.ToTime(*pEnd);
                    }
                    else
                    {
                        auto& ev = sequenceAdapter.targetState->events[sequencerSelectedEntry - clipCount_];
                        ev.startTime = sequenceAdapter.ToTime(*pStart);
                        ev.endTime = sequenceAdapter.ToTime(*pEnd);
                    }
                }
                MarkSequenceAdapterDirty();
            }
            ImGui::EndChild();
        }

        if (currentFrame != previousFrame_)
        {
            const int clampedFrame_ = (std::max)(
                sequenceAdapter.GetFrameMin(),
                (std::min)(sequenceAdapter.GetFrameMax(), currentFrame));
            PreviewStateAtTime(editingState, sequenceAdapter.ToTime(clampedFrame_));
        }


        ImGui::PopItemWidth();


        const int clipCount_ = sequenceAdapter.GetClipCount();
        if (sequencerSelectedEntry >= 0 && sequencerSelectedEntry < clipCount_)
        {
            if (ImGui::BeginChild("ClipDetails", ImVec2(0, 0), true))
            {
                AnimSequenceClip& clip_ = sequenceAdapter.targetState->sequenceClips[sequencerSelectedEntry];
                ImGui::TextColored(ImVec4(0.4f, 0.8f, 1.0f, 1.0f), "Editing State Clip #%d", sequencerSelectedEntry);
                ImGui::SameLine();
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.6f, 0.1f, 0.1f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.8f, 0.1f, 0.1f, 1.0f));
                if (ImGui::Button(IM_U8("クリップを削除###Delete Clip")))
                {
                    sequenceAdapter.Del(sequencerSelectedEntry);
                    MarkSequenceAdapterDirty();
                    sequencerSelectedEntry = -1;
                    ImGui::PopStyleColor(2);
                    ImGui::EndChild();
                    ImGui::End();
                    return;
                }
                ImGui::PopStyleColor(2);

                ImGui::SameLine(ImGui::GetWindowWidth() - 100);
                if (ImGui::Button(IM_U8("選択解除###Deselect")))
                {
                    sequencerSelectedEntry = -1;
                }

                RefreshStateGuiCache();
                const char* selectedStateName_ = clip_.stateName.empty()
                    ? "Direct Animation Clip"
                    : clip_.stateName.c_str();
                if (ImGui::BeginCombo(IM_U8("参照するステート###Source State"), selectedStateName_))
                {
                    if (ImGui::Selectable("Direct Animation Clip", clip_.stateName.empty()))
                    {
                        clip_.stateName.clear();
                        MarkSequenceAdapterDirty();
                    }
                    ImGui::Separator();
                    for (const StateGuiEntry& entry_ : cachedStateGuiEntries)
                    {
                        if (!entry_.state || entry_.state == editingState)
                        {
                            continue;
                        }

                        const bool selected_ = clip_.stateName == entry_.name;
                        if (ImGui::Selectable(entry_.name.c_str(), selected_))
                        {
                            clip_.stateName = entry_.name;
                            clip_.animationIndex = entry_.state->animationIndex;
                            MarkSequenceAdapterDirty();
                        }
                        if (selected_)
                        {
                            ImGui::SetItemDefaultFocus();
                        }
                    }
                    ImGui::EndCombo();
                }
                if (clip_.stateName.empty())
                {
                    const auto& animations_ = modelComponent->GetAnimations();
                    const char* selectedName_ =
                        clip_.animationIndex >= 0 && clip_.animationIndex < static_cast<int>(animations_.size())
                        ? animations_[clip_.animationIndex].name.c_str()
                        : "None";
                    if (ImGui::BeginCombo(IM_U8("アニメーション###Animation"), selectedName_))
                    {
                        for (int index_ = 0; index_ < static_cast<int>(animations_.size()); ++index_)
                        {
                            if (ImGui::Selectable(animations_[index_].name.c_str(), clip_.animationIndex == index_))
                            {
                                clip_.animationIndex = index_;
                                MarkSequenceAdapterDirty();
                            }
                        }
                        ImGui::EndCombo();
                    }
                }

                ImGui::PushItemWidth(120.0f);
                if (ImGui::DragFloat(IM_U8("開始（秒）###Start (s)"), &clip_.startTime, 0.01f, 0.0f, clip_.endTime))
                {
                    clip_.frameStart = sequenceAdapter.ToFrame(clip_.startTime);
                    MarkSequenceAdapterDirty();
                }
                ImGui::SameLine();
                if (ImGui::DragFloat(IM_U8("終了（秒）###End (s)"), &clip_.endTime, 0.01f, clip_.startTime, 999.0f))
                {
                    clip_.frameEnd = sequenceAdapter.ToFrame(clip_.endTime);
                    MarkSequenceAdapterDirty();
                }
                ImGui::PopItemWidth();

                ImGui::DragFloat(IM_U8("参照元の開始（秒）###Source Start (s)"), &clip_.clipStartTime, 0.01f, 0.0f, 999.0f, "%.3f");
                ImGui::Checkbox(IM_U8("参照区間を指定範囲に合わせる###Fit Source To Range"), &clip_.fitToRange);
                if (!clip_.fitToRange)
                {
                    ImGui::DragFloat(IM_U8("再生速度###Playback Speed"), &clip_.playbackSpeed, 0.05f, 0.01f, 10.0f, "%.2fx");
                }

                ImGui::EndChild();
            }
        }
        else if (sequencerSelectedEntry >= clipCount_ && sequencerSelectedEntry < sequenceAdapter.GetItemCount())
        {

            if (ImGui::BeginChild("EventDetails", ImVec2(0, 0), true))
            {
                const int eventIndex_ = sequencerSelectedEntry - clipCount_;
                auto& ev = sequenceAdapter.targetState->events[eventIndex_];


                ImGui::TextColored(ImVec4(0.4f, 0.8f, 1.0f, 1.0f), "Editing Event #%d", eventIndex_);
                ImGui::SameLine();


                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.6f, 0.1f, 0.1f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.8f, 0.1f, 0.1f, 1.0f));
                if (ImGui::Button(IM_U8("イベントを削除###Delete Event")))
                {

                    sequenceAdapter.Del(sequencerSelectedEntry);
                    MarkSequenceAdapterDirty();
                    sequencerSelectedEntry = -1;
                    ImGui::PopStyleColor(2);
                    ImGui::EndChild();
                    ImGui::End();
                    return;
                }
                ImGui::PopStyleColor(2);

                ImGui::SameLine(ImGui::GetWindowWidth() - 100);
                if (ImGui::Button(IM_U8("選択解除###Deselect")))
                {
                    sequencerSelectedEntry = -1;
                }


                ImGui::SetNextItemWidth(200.0f);
                if (ImGui::InputText(IM_U8("表示ラベル###Display Label"), &ev.eventLabel)) {

                }
                ImGui::SameLine();
                ImGui::TextDisabled("(Name on timeline)");

                ImGui::Separator();
                if (const auto owner_ = GetGameObject())
                {
                    if (const auto warp_ = owner_->GetComponent<MotionWarpComponent>())
                    {
                        warp_->DrawAnimationPresetPicker(ev, sequenceAdapter.targetState->name);
                    }
                }
                RefreshActionCategoryCache();
                if (ImGui::SmallButton(IM_U8("アクション一覧を更新###Refresh Actions")))
                {
                    MarkActionCategoryCacheDirty();
                    RefreshActionCategoryCache();
                }

                auto ActionField = [&](const char* label, std::string& targetStr) {
                    // Start/Update/Endの各Actionは直接入力もできるが、登録済みアクションから選ぶのが基本。
                    ImGui::SetNextItemWidth(250.0f);
                    ImGui::InputText(label, &targetStr);

                    ImGui::SameLine();
                    std::string popupName = std::string("ActionSelect##") + label;
                    if (ImGui::Button((std::string("Select##") + label).c_str())) {
                        ImGui::OpenPopup(popupName.c_str());
                    }

                    if (ImGui::BeginPopup(popupName.c_str())) {
                        if (ImGui::MenuItem(IM_U8("クリア###Clear"))) {
                            targetStr.clear();
                        }
                        ImGui::Separator();

                        for (const CachedActionCategory& entry : cachedActionCategories) {
                            if (ImGui::BeginMenu(entry.menuLabel.c_str())) {
                                for (const std::string& actionName : entry.actionNames) {
                                    if (ImGui::MenuItem(actionName.c_str())) {
                                        targetStr = actionName;
                                    }
                                }
                                ImGui::EndMenu();
                            }
                        }
                        ImGui::EndPopup();
                    }
                    };

                ActionField("Start Action", ev.startAction);
                ActionField("Update Action", ev.updateAction);
                ActionField("End Action", ev.endAction);
                ImGui::SeparatorText(IM_U8("ブラックボードへの書き込み###Blackboard Writes"));
                // イベント区間に入ったタイミングで書き込む値。攻撃判定やVFX指定をタイムラインから渡す。
                int removeWriteIndex_ = -1;
                for (int writeIndex_ = 0;
                    writeIndex_ < static_cast<int>(ev.blackboardWrites.size());
                    ++writeIndex_)
                {
                    AnimBlackboardWrite& write_ = ev.blackboardWrites[writeIndex_];
                    ImGui::PushID(writeIndex_);
                    ImGui::InputText(IM_U8("カテゴリ###Category"), &write_.category);
                    ImGui::InputText(IM_U8("キー###Key"), &write_.key);

                    int typeIndex_ = static_cast<int>(write_.type);
                    const char* typeNames_[] = { IM_U8("小数"), IM_U8("整数"), IM_U8("真偽値"), IM_U8("文字列") };
                    if (ImGui::Combo(IM_U8("種類###Type"), &typeIndex_, typeNames_, IM_ARRAYSIZE(typeNames_)))
                    {
                        write_.type = static_cast<ANIM_BLACKBOARD_VALUE_TYPE>(typeIndex_);
                    }

                    switch (write_.type)
                    {
                    case ANIM_BLACKBOARD_VALUE_TYPE::FLOAT:
                        ImGui::DragFloat(IM_U8("値###Value"), &write_.floatValue, 0.1f);
                        break;
                    case ANIM_BLACKBOARD_VALUE_TYPE::INT:
                        ImGui::DragInt(IM_U8("値###Value"), &write_.intValue);
                        break;
                    case ANIM_BLACKBOARD_VALUE_TYPE::BOOL:
                        ImGui::Checkbox(IM_U8("値###Value"), &write_.boolValue);
                        break;
                    case ANIM_BLACKBOARD_VALUE_TYPE::STRING:
                    {
                        const bool isParticleAsset_ = write_.key == "HitParticleAssetPath";
                        const bool isMeshVFXAsset_ = write_.key == "HitMeshVFXAssetPath";
                        std::shared_ptr<GameObject> owner_ = GetGameObject();
                        if ((isParticleAsset_ || isMeshVFXAsset_) && owner_)
                        {
                            std::string previewValue_ = write_.stringValue;
                            if (ImGui::BeginCombo(IM_U8("値###Value"), previewValue_.empty() ? "(None)" : previewValue_.c_str()))
                            {
                                RefreshEffectAssetCache();
                                const std::vector<std::string>& assets_ = isParticleAsset_
                                    ? cachedParticleAssetKeys
                                    : cachedMeshEffectAssetKeys;
                                if (ImGui::Selectable("(None)", write_.stringValue.empty()))
                                {
                                    write_.stringValue.clear();
                                }
                                for (const std::string& assetKey_ : assets_)
                                {
                                    const bool selected_ = previewValue_ == assetKey_;
                                    if (ImGui::Selectable(assetKey_.c_str(), selected_))
                                    {
                                        write_.stringValue = assetKey_;
                                    }
                                    if (selected_)
                                    {
                                        ImGui::SetItemDefaultFocus();
                                    }
                                }
                                ImGui::EndCombo();
                            }
                        }
                        else
                        {
                            ImGui::InputText(IM_U8("値###Value"), &write_.stringValue);
                        }
                        break;
                    }
                    }
                    if (ImGui::Button(IM_U8("書き込みを削除###Remove Write")))
                    {
                        removeWriteIndex_ = writeIndex_;
                    }
                    ImGui::Separator();
                    ImGui::PopID();
                }
                if (removeWriteIndex_ >= 0)
                {
                    ev.blackboardWrites.erase(ev.blackboardWrites.begin() + removeWriteIndex_);
                }
                auto addAttackWrite_ = [&ev](const char* key_, ANIM_BLACKBOARD_VALUE_TYPE type_)
                {
                    AnimBlackboardWrite write_{};
                    write_.category = "Attack";
                    write_.key = key_;
                    write_.type = type_;
                    ev.blackboardWrites.push_back(write_);
                };
                if (ImGui::Button("+ Damage"))
                {
                    addAttackWrite_("Damage", ANIM_BLACKBOARD_VALUE_TYPE::FLOAT);
                }
                ImGui::SameLine();
                if (ImGui::Button("+ HitStopDuration"))
                {
                    addAttackWrite_("HitStopDuration", ANIM_BLACKBOARD_VALUE_TYPE::FLOAT);
                }
                ImGui::SameLine();
                if (ImGui::Button("+ HitStopScale"))
                {
                    addAttackWrite_("HitStopScale", ANIM_BLACKBOARD_VALUE_TYPE::FLOAT);
                }
                ImGui::SameLine();
                if (ImGui::Button("+ HitStopLayer"))
                {
                    addAttackWrite_("HitStopLayerMask", ANIM_BLACKBOARD_VALUE_TYPE::INT);
                }
                ImGui::SameLine();
                if (ImGui::Button("+ KnockBack"))
                {
                    addAttackWrite_("KnockBackPower", ANIM_BLACKBOARD_VALUE_TYPE::FLOAT);
                }
                ImGui::SameLine();
                if (ImGui::Button("+ HitParticle"))
                {
                    addAttackWrite_("HitParticleAssetPath", ANIM_BLACKBOARD_VALUE_TYPE::STRING);
                }
                ImGui::SameLine();
                if (ImGui::Button("+ HitMeshVFX"))
                {
                    addAttackWrite_("HitMeshVFXAssetPath", ANIM_BLACKBOARD_VALUE_TYPE::STRING);
                }
                if (ImGui::Button(IM_U8("ブラックボードへの書き込みを追加###Add Blackboard Write")))
                {
                    ev.blackboardWrites.push_back(AnimBlackboardWrite{});
                }

                ImGui::Checkbox(IM_U8("ステート退出時に終了処理を実行###Call End On State Exit"), &ev.callEndOnStateExit);
                ImGui::Checkbox(IM_U8("再生速度を上書き###Override Playback Speed"), &ev.overridePlaybackSpeed);
                if (ev.overridePlaybackSpeed)
                {
                    ImGui::SetNextItemWidth(120.0f);
                    ImGui::DragFloat(IM_U8("再生速度###Playback Speed"), &ev.playbackSpeed, 0.05f, 0.01f, 10.0f, "%.2fx");
                }

                ImGui::Separator();


                ImGui::PushItemWidth(120.0f);
                if (ImGui::DragFloat(IM_U8("開始（秒）###Start (s)"), &ev.startTime, 0.01f, 0.0f, ev.endTime)) {
                    ev.frameStart = sequenceAdapter.ToFrame(ev.startTime);
                    MarkSequenceAdapterDirty();
                }
                ImGui::SameLine();
                if (ImGui::DragFloat(IM_U8("終了（秒）###End (s)"), &ev.endTime, 0.01f, ev.startTime, sequenceAdapter.duration)) {
                    ev.frameEnd = sequenceAdapter.ToFrame(ev.endTime);
                    MarkSequenceAdapterDirty();
                }
                ImGui::PopItemWidth();

                ImGui::EndChild();
            }
        }
        else
        {
            ImGui::TextDisabled(IM_U8("イベントのバーか名前をクリックすると詳細を編集できます。"));
        }

        ImGui::End();
    }

}

