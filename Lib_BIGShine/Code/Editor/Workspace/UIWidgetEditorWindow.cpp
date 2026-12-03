#include "PrecompiledHeader.h"

#include "UIWidgetEditorWindow.h"

#include "Engine/Debug/TracyProfiler.h"
#include "Engine/GamePlay/Core/Object/GameObject.h"
#include "Engine/GamePlay/Core/Object/GameObjectManager.h"
#include "Engine/Graphics/Core/GraphicsDeviceManager.h"
#include "Engine/Graphics/Resource/Sprite.h"
#include "Engine/UI/ScreenFadeComponent.h"
#include "Engine/UI/UIAnimationPlayerComponent.h"
#include "Engine/UI/UIMotionComponent.h"
#include "Engine/UI/UIParticleComponent.h"
#include "Engine/UI/UITextComponent.h"
#include "Engine/UI/UIVisualEffectComponent.h"
#include "Engine/UI/UIVertexModifierComponent.h"
#include "Engine/UI/UIWidgetComponent.h"
#include "Engine/UI/WidgetBoardComponent.h"

#include <algorithm>
#include <cmath>

namespace
{
    // ペイン間のResize Handle幅。
    constexpr float SPLITTER_SIZE = 6.0f;

    ImU32 ToImColor(const DirectX::XMFLOAT4& color_)
    {
        // EngineのFloat ColorをImGui描画用のU32へ変換する。
        return ImGui::ColorConvertFloat4ToU32(ImVec4(color_.x, color_.y, color_.z, color_.w));
    }

    void DrawVerticalSplitter(const char* id_, float height_, float& width_, float direction_)
    {
        // InvisibleButtonでDrag領域を作り、左右Paneの幅を変更する。
        ImGui::InvisibleButton(id_, ImVec2(SPLITTER_SIZE, height_));
        const bool hovered_ = ImGui::IsItemHovered();
        const bool active_ = ImGui::IsItemActive();
        ImGui::GetWindowDrawList()->AddRectFilled(
            ImGui::GetItemRectMin(),
            ImGui::GetItemRectMax(),
            ImGui::GetColorU32(hovered_ || active_ ? ImGuiCol_SeparatorHovered : ImGuiCol_Separator));
        if (hovered_ || active_)
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        }
        if (active_)
        {
            width_ += ImGui::GetIO().MouseDelta.x * direction_;
        }
    }

    void DrawHorizontalSplitter(const char* id_, float width_, float& height_, float direction_)
    {
        ImGui::InvisibleButton(id_, ImVec2(width_, SPLITTER_SIZE));
        const bool hovered_ = ImGui::IsItemHovered();
        const bool active_ = ImGui::IsItemActive();
        ImGui::GetWindowDrawList()->AddRectFilled(
            ImGui::GetItemRectMin(),
            ImGui::GetItemRectMax(),
            ImGui::GetColorU32(hovered_ || active_ ? ImGuiCol_SeparatorHovered : ImGuiCol_Separator));
        if (hovered_ || active_)
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        }
        if (active_)
        {
            height_ += ImGui::GetIO().MouseDelta.y * direction_;
        }
    }

    int CalculateTransformDepth(const std::shared_ptr<GameObject>& object_)
    {
        // Transform階層の深さを求め、Hierarchy表示のIndentに使う。
        int depth_ = 0;
        if (!object_ || !object_->transform)
        {
            return depth_;
        }

        auto parentTransform_ = object_->transform->parent.lock();
        while (parentTransform_)
        {
            ++depth_;
            parentTransform_ = parentTransform_->parent.lock();
        }

        return depth_;
    }
}

UIWidgetEditorWindow::UIWidgetEditorWindow(GameObjectManager* manager_)
    : EditorWorkspaceWindow("UI Widget Workspace", manager_)
{
    // Workspaceは必要なときだけ開くため、初期状態では非表示にする。
    isVisible = false;
    style.backgroundColor = ImVec4(0.055f, 0.06f, 0.065f, 1.0f);
    style.titleBarColor = ImVec4(0.13f, 0.22f, 0.25f, 1.0f);
}

bool UIWidgetEditorWindow::ShouldPauseScene() const
{
    // 編集モードでは同じUIをScene側でも描画すると、Viewportの切替で残像が消えてしまう。
    return gameObjectManager && gameObjectManager->SupportsEditorPlayMode() &&
        gameObjectManager->GetEditorPlayMode() == EditorPlayMode::EDITOR;
}

void UIWidgetEditorWindow::OnVisibilityChanged(bool visible_)
{
    if (!visible_)
    {
        StopEffectsPreview();
        selectedPreviewTarget = {};
        return;
    }
    if (const auto object_ = gameObjectManager ? gameObjectManager->GetSelectedObject() : nullptr;
        object_ && (object_->GetComponent<UIWidgetComponent>() || object_->GetComponent<WidgetBoardComponent>()))
    {
        SelectObject(object_);
    }
}

void UIWidgetEditorWindow::Draw()
{
    BS_PROFILE_SCOPE("UIWidgetEditorWindow::Draw");

    if (!ShouldPauseScene())
    {
        StopEffectsPreview();
    }

    // Scene上のUI構成が変わってもPreview/Hierarchyへ追従できるよう、自動更新する。
    if (autoRefresh)
    {
        RefreshCache();
    }

    // Inspectorへフォーカスを戻しても、独立したプレビューを作業画面の手前に残す。
    if (!BeginWorkspaceWindow(ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoBringToFrontOnFocus))
    {
        EndEditorWindow();
        return;
    }

    if (ImGui::BeginMenuBar())
    {
        DrawToolbar();
        ImGui::EndMenuBar();
    }

    const ImVec2 available_ = ImGui::GetContentRegionAvail();
    // 画面が狭い場合でも各ペインの最低幅/高さを守る。
    hierarchyWidth = std::clamp(hierarchyWidth, 220.0f, (std::max)(220.0f, available_.x * 0.38f));
    inspectorWidth = std::clamp(inspectorWidth, 280.0f, (std::max)(280.0f, available_.x * 0.45f));
    animationHeight = std::clamp(animationHeight, 120.0f, (std::max)(120.0f, available_.y * 0.45f));

    const float centerWidth_ = (std::max)(260.0f, available_.x - hierarchyWidth - inspectorWidth - SPLITTER_SIZE * 2.0f);
    const float previewHeight_ = (std::max)(160.0f, available_.y - animationHeight - SPLITTER_SIZE);

    // 左: Hierarchy、中央: Preview + Animation、右: Inspector の3ペインで構成する。
    ImGui::BeginChild("UIWidgetHierarchy", ImVec2(hierarchyWidth, available_.y), true);
    DrawHierarchyPanel();
    ImGui::EndChild();

    ImGui::SameLine(0.0f, 0.0f);
    DrawVerticalSplitter("##UIWidgetHierarchySplitter", available_.y, hierarchyWidth, 1.0f);
    ImGui::SameLine(0.0f, 0.0f);

    ImGui::BeginChild("UIWidgetCenter", ImVec2(centerWidth_, available_.y), false);
    ImGui::BeginChild("UIWidgetPreview", ImVec2(centerWidth_, previewHeight_), true,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    const auto designSize_ = DrawPreviewPanel(ImGui::GetContentRegionAvail());
    ImGui::EndChild();

    DrawHorizontalSplitter("##UIWidgetAnimationSplitter", centerWidth_, animationHeight, -1.0f);

    ImGui::BeginChild("UIWidgetAnimation", ImVec2(centerWidth_, 0.0f), true);
    DrawAnimationPanel();
    ImGui::EndChild();
    ImGui::EndChild();

    ImGui::SameLine(0.0f, 0.0f);
    DrawVerticalSplitter("##UIWidgetInspectorSplitter", available_.y, inspectorWidth, -1.0f);
    ImGui::SameLine(0.0f, 0.0f);

    ImGui::BeginChild("UIWidgetInspector", ImVec2(inspectorWidth, available_.y), true);
    DrawInspectorPanel();
    ImGui::EndChild();

    EndEditorWindow();

    if (showSelectedPreview)
    {
        DrawSelectedPreviewWindow(designSize_);
        if (!showSelectedPreview)
        {
            selectedPreviewTarget = {};
        }
    }
}

void UIWidgetEditorWindow::RefreshCache()
{
    BS_PROFILE_SCOPE("UIWidgetEditorWindow::RefreshCache");

    widgets.clear();
    boardObjects.clear();
    if (!gameObjectManager)
    {
        return;
    }

    const auto& objects_ = gameObjectManager->GetObjects();
    if (const auto current_ = selectedObject.lock();
        current_ && (current_->IsPendingDestroy() || std::find(objects_.begin(), objects_.end(), current_) == objects_.end()))
    {
        SelectObject(nullptr);
    }

    // Scene内Objectを走査し、BoardとWidgetの両方をEditor用Cacheへ集める。
    for (const auto& object_ : objects_)
    {
        if (!object_ || object_->IsPendingDestroy())
        {
            continue;
        }

        std::shared_ptr<WidgetBoardComponent> board_ = object_->GetComponent<WidgetBoardComponent>();
        if (board_)
        {
            boardObjects.push_back(object_);
        }

        std::shared_ptr<UIWidgetComponent> widget_ = object_->GetComponent<UIWidgetComponent>();
        if (!widget_)
        {
            continue;
        }

        WidgetEntry entry_;
        entry_.object = object_;
        entry_.widget = widget_;
        entry_.sprite = object_->GetComponent<SpriteRenderer>();
        // Widget自身がBoardを持たない場合は親階層から所属Boardを探す。
        entry_.board = board_ ? board_ : ResolveBoard(object_);
        entry_.vertexModifier = object_->GetComponent<UIVertexModifierComponent>();
        entry_.animationPlayer = object_->GetComponent<UIAnimationPlayerComponent>();
        widgets.push_back(entry_);
    }

    std::stable_sort(
        widgets.begin(),
        widgets.end(),
        [](const WidgetEntry& left_, const WidgetEntry& right_)
        {
            // 親Widgetが先に表示/計算されるよう、Transform階層の浅い順に並べる。
            return CalculateTransformDepth(left_.object) < CalculateTransformDepth(right_.object);
        });
}

void UIWidgetEditorWindow::DrawToolbar()
{
    BS_PROFILE_SCOPE("UIWidgetEditorWindow::DrawToolbar");

    if (ImGui::MenuItem(IM_U8("一覧を更新###Refresh")))
    {
        RefreshCache();
    }
    ImGui::MenuItem(IM_U8("一覧を自動更新###Auto Refresh"), nullptr, &autoRefresh);

    if (ImGui::MenuItem(IM_U8("選択したオブジェクトにボードを追加###Add Board To Selected")))
    {
        // Scene選択中ObjectをUI Boardとして使えるようにする。
        if (gameObjectManager && gameObjectManager->GetSelectedObject())
        {
            gameObjectManager->GetSelectedObject()->GetOrAddComponent<WidgetBoardComponent>();
            RefreshCache();
        }
    }

    if (ImGui::MenuItem(IM_U8("選択したオブジェクトをウィジェット化###Make Selected Widget")))
    {
        // Scene選択中ObjectへUI Widgetに必要なComponentをまとめて追加する。
        EnsureWidgetObject();
        RefreshCache();
    }
}

void UIWidgetEditorWindow::DrawHierarchyPanel()
{
    BS_PROFILE_SCOPE("UIWidgetEditorWindow::DrawHierarchyPanel");

    DrawSelectedObjectTools();
    ImGui::Separator();

    ImGui::Text(IM_U8("ボード一覧"));
    // BoardはCanvas単位なので、Widget一覧とは別に先頭へ表示する。
    for (const std::shared_ptr<GameObject>& boardObject_ : boardObjects)
    {
        if (!boardObject_)
        {
            continue;
        }
        const bool selected_ = selectedObject.lock() == boardObject_;
        if (ImGui::Selectable(boardObject_->GetName().c_str(), selected_))
        {
            SelectObject(boardObject_);
        }
    }

    ImGui::Separator();
    ImGui::Text(IM_U8("ウィジェット一覧"));
    for (WidgetEntry& entry_ : widgets)
    {
        if (!entry_.object || !entry_.widget)
        {
            continue;
        }

        const int depth_ = CalculateTransformDepth(entry_.object);
        // Transform階層の深さでIndentし、親子関係を視覚的に分かりやすくする。
        ImGui::Indent(depth_ * 16.0f);
        const bool selected_ = selectedObject.lock() == entry_.object;
        const std::string label_ = entry_.widget->GetWidgetId().empty()
            ? entry_.object->GetName()
            : entry_.widget->GetWidgetId();
        if (ImGui::Selectable(label_.c_str(), selected_))
        {
            SelectObject(entry_.object);
        }
        ImGui::Unindent(depth_ * 16.0f);
    }
}

void UIWidgetEditorWindow::DrawEffectsPreviewControls(GameObject& object_, bool editing_)
{
    const auto motion_ = object_.GetComponent<UIMotionComponent>();
    const auto effect_ = object_.GetComponent<UIVisualEffectComponent>();
    const auto particles_ = object_.GetComponent<UIParticleComponent>();
    const bool playMotion_ = motion_ && motion_->IsEnabled() && motion_->IsStarted();
    const bool playEffect_ = effect_ && effect_->IsEnabled() && effect_->IsStarted();
    const bool playParticles_ = particles_ && particles_->IsEnabled() && particles_->IsStarted();
    ImGui::BeginDisabled(!editing_ || !(playMotion_ || playEffect_ || playParticles_));
    if (ImGui::SmallButton(IM_U8("演出を試写###Preview Effects")))
    {
        if (playMotion_)
        {
            motion_->Play(true);
        }
        if (playEffect_)
        {
            effect_->Play(true);
        }
        if (playParticles_)
        {
            particles_->Restart(true);
        }
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(IM_U8("停止###Stop Effects")))
    {
        StopEffectsPreview();
    }
    ImGui::EndDisabled();
}

DirectX::XMFLOAT2 UIWidgetEditorWindow::DrawPreviewPanel(const ImVec2& previewSize_)
{
    BS_PROFILE_SCOPE("UIWidgetEditorWindow::DrawPreviewPanel");

    const auto selected_ = selectedObject.lock();
    const bool editing_ = ShouldPauseScene();
    bool focusSelected_ = false;
    if (selected_ && !selected_->IsPendingDestroy() && selected_->GetComponent<UIWidgetComponent>())
    {
        DrawEffectsPreviewControls(*selected_, editing_);
        ImGui::SameLine();
        focusSelected_ = ImGui::SmallButton(IM_U8("選択UIを拡大###Focus Selected"));
        ImGui::SameLine();
    }
    ImGui::Checkbox(IM_U8("配置ガイド###Layout Guides"), &showLayoutGuides);
    if (ImGui::SmallButton(IM_U8("選択UIを別ウィンドウで表示###Open Selected Preview")))
    {
        if (showSelectedPreview)
        {
            ImGui::SetWindowFocus(IM_U8("選択UIプレビュー###Selected UI Preview"));
        }
        showSelectedPreview = true;
    }

    DirectX::XMFLOAT2 designSize_ = { 1920.0f, 1080.0f };
    if (selected_ && !selected_->IsPendingDestroy())
    {
        // 選択中Widgetが所属するBoardの基準解像度をPreview Canvasとして使う。
        if (std::shared_ptr<WidgetBoardComponent> board_ = ResolveBoard(selected_))
        {
            designSize_ = board_->GetReferenceResolution();
        }
    }
    else if (!boardObjects.empty() && boardObjects.front())
    {
        if (std::shared_ptr<WidgetBoardComponent> board_ = boardObjects.front()->GetComponent<WidgetBoardComponent>())
        {
            designSize_ = board_->GetReferenceResolution();
        }
    }
    constexpr float MAX_CANVAS_SIZE = 4096.0f;
    designSize_.x = std::isfinite(designSize_.x) ? std::ceil(std::clamp(designSize_.x, 1.0f, MAX_CANVAS_SIZE)) : 1920.0f;
    designSize_.y = std::isfinite(designSize_.y) ? std::ceil(std::clamp(designSize_.y, 1.0f, MAX_CANVAS_SIZE)) : 1080.0f;

    ImGui::Text(IM_U8("キャンバス %.0f × %.0f"), designSize_.x, designSize_.y);
    ImGui::SameLine();
    if (ImGui::SmallButton(IM_U8("表示範囲に合わせる###Fit")))
    {
        previewAutoFit = true;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("100%"))
    {
        previewZoom = 1.0f;
        previewPan = ImVec2(0.0f, 0.0f);
        previewAutoFit = false;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(IM_U8("中央に移動###Center")))
    {
        previewPan = ImVec2(0.0f, 0.0f);
        previewAutoFit = false;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120.0f);
    if (ImGui::SliderFloat(IM_U8("表示倍率###Zoom"), &previewZoom, 0.05f, 4.0f, "%.2fx"))
    {
        previewAutoFit = false;
    }

    ImDrawList* drawList_ = ImGui::GetWindowDrawList();
    const ImVec2 origin_ = ImGui::GetCursorScreenPos();
    const ImVec2 remainingSize_ = ImGui::GetContentRegionAvail();
    const ImVec2 canvasSize_ = ImVec2(
        (std::max)(1.0f, previewSize_.x),
        (std::max)(1.0f, remainingSize_.y));
    const ImVec2 canvasEnd_ = ImVec2(origin_.x + canvasSize_.x, origin_.y + canvasSize_.y);

    // 背景の入力領域がWidgetのドラッグ操作を奪わないよう、配置領域だけを確保する。
    ImGui::Dummy(canvasSize_);
    const bool canvasHovered_ = ImGui::IsItemHovered();
    const ImVec2 afterCanvasCursor_ = ImGui::GetCursorScreenPos();
    drawList_->AddRectFilled(origin_, canvasEnd_, IM_COL32(18, 21, 23, 255));
    drawList_->AddRect(origin_, canvasEnd_, IM_COL32(80, 92, 96, 255));

    previewZoom = std::clamp(previewZoom, 0.05f, 4.0f);
    const float fitZoom_ = (std::min)(
        canvasSize_.x / designSize_.x,
        canvasSize_.y / designSize_.y) * 0.95f;
    if (previewAutoFit)
    {
        // Canvas全体がPreview領域に収まるよう、ZoomとPanを自動設定する。
        previewZoom = std::clamp(fitZoom_, 0.05f, 4.0f);
        previewPan = ImVec2(
            (canvasSize_.x - designSize_.x * previewZoom) * 0.5f,
            (canvasSize_.y - designSize_.y * previewZoom) * 0.5f);
    }

    ImGuiIO& io_ = ImGui::GetIO();
    if (canvasHovered_ && io_.MouseWheel != 0.0f)
    {
        // Mouse位置を中心にZoomし、拡大縮小しても見ている場所がずれにくいようにする。
        const ImVec2 mouseLocal_ = ImVec2(io_.MousePos.x - origin_.x, io_.MousePos.y - origin_.y);
        const float oldZoom_ = previewZoom;
        const float zoomScale_ = io_.MouseWheel > 0.0f ? 1.1f : 1.0f / 1.1f;
        previewZoom = std::clamp(previewZoom * zoomScale_, 0.05f, 4.0f);
        if (oldZoom_ > 0.0001f)
        {
            previewPan.x = mouseLocal_.x - (mouseLocal_.x - previewPan.x) * (previewZoom / oldZoom_);
            previewPan.y = mouseLocal_.y - (mouseLocal_.y - previewPan.y) * (previewZoom / oldZoom_);
        }
        previewAutoFit = false;
    }
    if (canvasHovered_ &&
        (ImGui::IsMouseDragging(ImGuiMouseButton_Middle) || ImGui::IsMouseDragging(ImGuiMouseButton_Right)))
    {
        // Middle/Right DragでPreview CanvasをPanする。
        previewPan.x += io_.MouseDelta.x;
        previewPan.y += io_.MouseDelta.y;
        previewAutoFit = false;
    }

    if (focusSelected_)
    {
        for (const auto& entry_ : widgets)
        {
            if (entry_.object->IsPendingDestroy())
            {
                continue;
            }
            entry_.widget->CalculateLayout(entry_.board.get(), ResolveParentWidget(entry_.widget.get()), designSize_);
            if (entry_.object == selected_)
            {
                const auto& rect_ = entry_.widget->GetScreenRect();
                const auto size_ = rect_.GetSize();
                const float zoom_ = (std::min)(canvasSize_.x / (std::max)(size_.x, 1.0f),
                    canvasSize_.y / (std::max)(size_.y, 1.0f));
                previewZoom = std::clamp(zoom_ * 0.55f, 0.05f, 4.0f);
                previewPan = {
                    canvasSize_.x * 0.5f - (rect_.min.x + size_.x * 0.5f) * previewZoom,
                    canvasSize_.y * 0.5f - (rect_.min.y + size_.y * 0.5f) * previewZoom};
                previewAutoFit = false;
                break;
            }
        }
    }

    const ImVec2 designOrigin_ = ImVec2(origin_.x + previewPan.x, origin_.y + previewPan.y);
    const ImVec2 designEnd_ = ImVec2(
        designOrigin_.x + designSize_.x * previewZoom,
        designOrigin_.y + designSize_.y * previewZoom);
    drawList_->PushClipRect(origin_, canvasEnd_, true);
    auto* previewTexture_ = editing_ ? RenderPreview(previewTarget, designSize_) : nullptr;
    if (previewTexture_)
    {
        drawList_->AddImage(reinterpret_cast<ImTextureID>(previewTexture_), designOrigin_, designEnd_);
    }
    else
    {
        drawList_->AddRectFilled(designOrigin_, designEnd_, IM_COL32(28, 32, 35, 255));
    }
    drawList_->AddRect(designOrigin_, designEnd_, IM_COL32(120, 135, 140, 255));

    for (WidgetEntry& entry_ : widgets)
    {
        if (entry_.object->IsPendingDestroy())
        {
            continue;
        }

        // Preview上でも実際のLayout計算と同じ経路を使い、表示差を減らす。
        UIWidgetComponent* parentWidget_ = ResolveParentWidget(entry_.widget.get());
        entry_.widget->CalculateLayout(entry_.board.get(), parentWidget_, designSize_);
        const UIScreenRect& rect_ = entry_.widget->GetScreenRect();

        ImVec2 min_ = ImVec2(
            designOrigin_.x + rect_.min.x * previewZoom,
            designOrigin_.y + rect_.min.y * previewZoom);
        ImVec2 max_ = ImVec2(
            designOrigin_.x + rect_.max.x * previewZoom,
            designOrigin_.y + rect_.max.y * previewZoom);
        const bool isSelected_ = selected_ == entry_.object;
        const ImU32 color_ = isSelected_ ? IM_COL32(70, 180, 210, 230) : IM_COL32(130, 150, 155, 170);
        if (!previewTexture_ && entry_.sprite && entry_.sprite->IsVisible())
        {
            // SpriteRendererがTextureを持つ場合はUV範囲込みでPreviewへ描画する。
            const DirectX::XMFLOAT4 spriteColor_ = entry_.sprite->GetColor();
            ID3D11ShaderResourceView* texture_ = entry_.sprite->GetTexture().Get();
            if (texture_)
            {
                DirectX::XMFLOAT2 textureSize_ = entry_.sprite->GetTextureSize();
                textureSize_.x = (std::max)(1.0f, textureSize_.x);
                textureSize_.y = (std::max)(1.0f, textureSize_.y);

                const DirectX::XMFLOAT2 catPos_ = entry_.sprite->GetCatPos();
                const DirectX::XMFLOAT2 catSize_ = entry_.sprite->GetCatSize();
                const ImVec2 uvMin_ = ImVec2(catPos_.x / textureSize_.x, catPos_.y / textureSize_.y);
                const ImVec2 uvMax_ = ImVec2(
                    (catPos_.x + catSize_.x) / textureSize_.x,
                    (catPos_.y + catSize_.y) / textureSize_.y);

                drawList_->AddImage(
                    reinterpret_cast<ImTextureID>(texture_),
                    min_,
                    max_,
                    uvMin_,
                    uvMax_,
                    ToImColor(spriteColor_));
            }
            else if (spriteColor_.w > 0.0f)
            {
                // Textureが無いSpriteはColor矩形として表示し、Layoutだけ確認できるようにする。
                drawList_->AddRectFilled(min_, max_, ToImColor(spriteColor_));
            }
        }
        if (!showLayoutGuides)
        {
            continue;
        }
        drawList_->AddRect(min_, max_, color_, 0.0f, 0, isSelected_ ? 3.0f : 1.5f);
        drawList_->AddText(ImVec2(min_.x + 4.0f, min_.y + 4.0f), color_, entry_.widget->GetWidgetId().c_str());

        const ImVec2 center_ = ImVec2((min_.x + max_.x) * 0.5f, (min_.y + max_.y) * 0.5f);
        ImGui::SetCursorScreenPos(ImVec2(center_.x - 8.0f, center_.y - 8.0f));
        ImGui::PushID(entry_.object.get());
        ImGui::InvisibleButton("WidgetDragHandle", ImVec2(16.0f, 16.0f));
        if (ImGui::IsItemClicked())
        {
            SelectObject(entry_.object);
        }
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
        {
            // Preview上のDragをanchoredPositionへ逆変換して反映する。
            const ImVec2 delta_ = ImGui::GetIO().MouseDelta;
            UIRectTransform& rectTransform_ = entry_.widget->GetRectTransform();
            const DirectX::XMFLOAT2 scale_ = entry_.board
                ? entry_.board->CalculateBoardScale(designSize_)
                : DirectX::XMFLOAT2{ 1.0f, 1.0f };
            rectTransform_.anchoredPosition.x += delta_.x / (std::max)(0.0001f, scale_.x * previewZoom);
            rectTransform_.anchoredPosition.y += delta_.y / (std::max)(0.0001f, scale_.y * previewZoom);
            entry_.widget->MarkLayoutDirty();
        }
        ImGui::PopID();
    }
    if (editing_ && !previewTexture_)
    {
        drawList_->AddText(ImVec2(origin_.x + 8.0f, origin_.y + 8.0f), IM_COL32(255, 200, 120, 255),
            IM_U8("演出プレビューの描画先を作成できませんでした。"));
    }
    drawList_->PopClipRect();

    ImGui::SetCursorScreenPos(afterCanvasCursor_);
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
    return designSize_;
}

void UIWidgetEditorWindow::DrawSelectedPreviewWindow(const DirectX::XMFLOAT2& designSize_)
{
    ImGui::SetNextWindowSize(ImVec2(440.0f, 340.0f), ImGuiCond_FirstUseEver);
    const auto* viewport_ = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport_->WorkPos.x + viewport_->WorkSize.x * 0.5f,
        viewport_->WorkPos.y + viewport_->WorkSize.y * 0.45f), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
    const auto selected_ = selectedObject.lock();
    if (ImGui::Begin(IM_U8("選択UIプレビュー###Selected UI Preview"), &showSelectedPreview, ImGuiWindowFlags_NoDocking) &&
        showSelectedPreview)
    {
        const auto entry_ = std::find_if(widgets.begin(), widgets.end(), [&](const WidgetEntry& widget_)
        {
            return widget_.object == selected_ && !widget_.object->IsPendingDestroy();
        });
        if (!ShouldPauseScene())
        {
            ImGui::TextUnformatted(IM_U8("編集モードでプレビューできます。"));
        }
        else if (entry_ == widgets.end())
        {
            ImGui::TextUnformatted(IM_U8("ウィジェット一覧からUIを選択してください。"));
        }
        else if (!entry_->sprite && !entry_->object->GetComponent<UIParticleComponent>())
        {
            ImGui::TextUnformatted(IM_U8("スプライトかUIパーティクルを持つウィジェットを選択してください。"));
        }
        else
        {
            ImGui::TextUnformatted(selected_->GetName().c_str());
            DrawEffectsPreviewControls(*selected_, true);
            if (!entry_->widget->IsVisible() || (entry_->board && !entry_->board->IsVisible()) ||
                (entry_->sprite && !entry_->sprite->IsVisible()))
            {
                ImGui::TextUnformatted(IM_U8("対象のUIが非表示になっています。"));
            }

            // 基準のRectだけで中央を決め、再生中の位置・拡縮モーションを打ち消さない。
            UIWidgetComponent baseWidget_;
            baseWidget_.GetRectTransform() = entry_->widget->GetRectTransform();
            baseWidget_.CalculateLayout(entry_->board.get(), ResolveParentWidget(entry_->widget.get()), designSize_);
            const auto& baseRect_ = baseWidget_.GetScreenRect();
            const auto size_ = baseRect_.GetSize();
            const DirectX::XMFLOAT2 screenOffset_{
                (designSize_.x - size_.x) * 0.5f - baseRect_.min.x,
                (designSize_.y - size_.y) * 0.5f - baseRect_.min.y};
            if (auto* texture_ = RenderPreview(selectedPreviewTarget, designSize_, selected_.get(), screenOffset_))
            {
                const float padding_ = (std::max)(48.0f, (std::max)(size_.x, size_.y) * 0.15f);
                const DirectX::XMFLOAT2 cropSize_{(std::min)(designSize_.x, size_.x + 2.0f * padding_),
                    (std::min)(designSize_.y, size_.y + 2.0f * padding_)};
                const ImVec2 available_ = ImGui::GetContentRegionAvail();
                const float fit_ = (std::min)((std::max)(1.0f, available_.x) / cropSize_.x,
                    (std::max)(1.0f, available_.y) / cropSize_.y);
                const ImVec2 imageSize_(cropSize_.x * fit_, cropSize_.y * fit_);
                const ImVec2 uvMin_(0.5f - 0.5f * cropSize_.x / designSize_.x, 0.5f - 0.5f * cropSize_.y / designSize_.y);
                const ImVec2 uvMax_(1.0f - uvMin_.x, 1.0f - uvMin_.y);
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (std::max)(0.0f, (available_.x - imageSize_.x) * 0.5f));
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (std::max)(0.0f, (available_.y - imageSize_.y) * 0.5f));
                ImGui::Image(reinterpret_cast<ImTextureID>(texture_), imageSize_, uvMin_, uvMax_);
            }
            else
            {
                ImGui::TextUnformatted(IM_U8("演出プレビューの描画先を作成できませんでした。"));
            }
        }
    }
    ImGui::End();
}

ID3D11ShaderResourceView* UIWidgetEditorWindow::RenderPreview(EditorRenderTarget& target_,
    const DirectX::XMFLOAT2& designSize_, const GameObject* onlyObject_, const DirectX::XMFLOAT2& screenOffset_)
{
    BS_PROFILE_SCOPE("UIWidgetEditorWindow::RenderPreview");
    auto& graphics_ = GraphicsDeviceManager::Instance();
    auto* device_ = graphics_.GetDevice();
    auto* context_ = graphics_.GetContext();
    if (!device_ || !context_ ||
        !target_.Resize(device_, static_cast<int>(designSize_.x), static_cast<int>(designSize_.y)))
    {
        return nullptr;
    }
    if (!previewSpritesInitialized)
    {
        previewSprites.Initialize(device_, context_);
        previewSpritesInitialized = true;
    }

    for (const auto& entry_ : widgets)
    {
        if ((onlyObject_ && entry_.object.get() != onlyObject_) || entry_.object->IsPendingDestroy() ||
            entry_.object->GetComponent<ScreenFadeComponent>())
        {
            continue;
        }
        const auto particles_ = entry_.object->GetComponent<UIParticleComponent>();
        const bool drawParticles_ = particles_ && particles_->IsEnabled() && particles_->IsStarted();
        const bool drawSprite_ = entry_.sprite && entry_.sprite->IsEnabled();
        if (!drawParticles_ && !drawSprite_)
        {
            continue;
        }

        SpriteRenderSystem::SpriteRenderCommand command_;
        command_.sprite = entry_.sprite;
        command_.widget = entry_.widget.get();
        command_.widgetBoard = entry_.board.get();
        command_.vertexModifier = entry_.vertexModifier.get();
        command_.boardLayer = entry_.board ? entry_.board->GetBoardLayer() : 0;
        command_.boardZOrder = entry_.board ? entry_.board->GetZOrder() : 0;
        command_.widgetZOrder = entry_.widget->GetZOrder();
        command_.hierarchyOrder = CalculateTransformDepth(entry_.object);
        command_.screenOffset = screenOffset_;
        if (drawParticles_ && particles_->IsBehindWidget())
        {
            command_.particle = particles_;
            previewSprites.Submit(command_);
            command_.particle.reset();
        }
        if (drawSprite_)
        {
            command_.shaderID = entry_.sprite->GetSpriteShaderID();
            previewSprites.Submit(command_);
        }
        if (drawParticles_ && !particles_->IsBehindWidget())
        {
            command_.particle = particles_;
            previewSprites.Submit(command_);
        }
    }

    const float background_[4] = {0.11f, 0.125f, 0.14f, 1.0f};
    target_.Begin(context_, background_);
    target_.ResetRenderTarget(context_);
    const auto* states_ = graphics_.GetRenderState();
    context_->OMSetBlendState(states_->GetBlendState(BlendState::TransparencyKeepAlpha), nullptr, 0xffffffff);
    context_->OMSetDepthStencilState(states_->GetDepthStencilState(DepthState::NoTestNoWrite), 0);
    context_->RSSetState(states_->GetRasterizerState(RasterizerState::SolidCullNone));
    previewSprites.RenderAll(context_);
    graphics_.SetBackBufferRenderTarget();
    return target_.GetShaderResourceView();
}

void UIWidgetEditorWindow::StopEffectsPreview()
{
    if (const auto object_ = selectedObject.lock())
    {
        if (const auto motion_ = object_->GetComponent<UIMotionComponent>())
        {
            motion_->StopPreview();
        }
        if (const auto effect_ = object_->GetComponent<UIVisualEffectComponent>())
        {
            effect_->StopPreview();
        }
        if (const auto particles_ = object_->GetComponent<UIParticleComponent>())
        {
            particles_->StopPreview();
        }
    }
}

void UIWidgetEditorWindow::DrawInspectorPanel()
{
    BS_PROFILE_SCOPE("UIWidgetEditorWindow::DrawInspectorPanel");

    std::shared_ptr<GameObject> selectedObject_ = selectedObject.lock();
    if (!selectedObject_ || selectedObject_->IsPendingDestroy())
    {
        ImGui::TextUnformatted(IM_U8("UIオブジェクトが選択されていません"));
        return;
    }

    ImGui::Text(IM_U8("オブジェクト %s"), selectedObject_->GetName().c_str());
    if (ImGui::Button(IM_U8("シーンで選択###Select In Scene")))
    {
        // Inspectorで見ているObjectを通常Scene選択にも反映する。
        gameObjectManager->SetSelectedObject(selectedObject_);
    }
    ImGui::Separator();

    if (std::shared_ptr<WidgetBoardComponent> board_ = selectedObject_->GetComponent<WidgetBoardComponent>())
    {
        if (ImGui::CollapsingHeader(IM_U8("ウィジェットボード###Widget Board"), ImGuiTreeNodeFlags_DefaultOpen))
        {
            board_->DrawGuiProfiled();
        }
    }

    if (std::shared_ptr<UIWidgetComponent> widget_ = selectedObject_->GetComponent<UIWidgetComponent>())
    {
        if (ImGui::CollapsingHeader(IM_U8("UIウィジェット###UI Widget"), ImGuiTreeNodeFlags_DefaultOpen))
        {
            widget_->DrawGuiProfiled();
        }
    }

    if (std::shared_ptr<SpriteRenderer> sprite_ = selectedObject_->GetComponent<SpriteRenderer>())
    {
        if (ImGui::CollapsingHeader(IM_U8("スプライト描画設定###Sprite Renderer")))
        {
            sprite_->DrawGuiProfiled();
        }
    }

    if (const auto text_ = selectedObject_->GetComponent<UITextComponent>())
    {
        if (ImGui::CollapsingHeader(IM_U8("テキスト###UI Text")))
        {
            text_->DrawGuiProfiled();
        }
    }

    if (selectedObject_->GetComponent<UIWidgetComponent>())
    {
        ImGui::Separator();
        const auto motion_ = selectedObject_->GetComponent<UIMotionComponent>();
        const auto effect_ = selectedObject_->GetComponent<UIVisualEffectComponent>();
        const auto particles_ = selectedObject_->GetComponent<UIParticleComponent>();
        if (!ShouldPauseScene())
        {
            ImGui::TextUnformatted(IM_U8("編集モードで演出を試写できます。"));
        }
        else
        {
            if (!motion_ || !effect_ || !particles_)
            {
                if (ImGui::Button(IM_U8("演出を追加###Add UI Effect")))
                {
                    ImGui::OpenPopup("##Add UI Effect");
                }
                if (ImGui::BeginPopup("##Add UI Effect"))
                {
                    if (!motion_ && ImGui::MenuItem(IM_U8("モーション###Add Motion")))
                    {
                        selectedObject_->AddComponent<UIMotionComponent>();
                    }
                    if (!effect_ && ImGui::MenuItem(IM_U8("画像・文字エフェクト###Add Visual Effect")))
                    {
                        selectedObject_->AddComponent<UIVisualEffectComponent>();
                    }
                    if (!particles_ && ImGui::MenuItem(IM_U8("UIパーティクル###Add Particles")))
                    {
                        selectedObject_->AddComponent<UIParticleComponent>();
                    }
                    ImGui::EndPopup();
                }
            }
            if (motion_ && ImGui::CollapsingHeader(IM_U8("モーション###UI Motion")))
            {
                ImGui::PushID("UI Motion");
                motion_->DrawGuiProfiled();
                ImGui::PopID();
            }
            if (effect_ && ImGui::CollapsingHeader(IM_U8("画像・文字エフェクト###UI Visual Effect")))
            {
                ImGui::PushID("UI Visual Effect");
                effect_->DrawGuiProfiled();
                ImGui::PopID();
            }
            if (particles_ && ImGui::CollapsingHeader(IM_U8("UIパーティクル###UI Particles")))
            {
                ImGui::PushID("UI Particles");
                particles_->DrawGuiProfiled();
                ImGui::PopID();
            }
        }
    }

    if (std::shared_ptr<UIVertexModifierComponent> vertexModifier_ = selectedObject_->GetComponent<UIVertexModifierComponent>())
    {
        if (ImGui::CollapsingHeader(IM_U8("頂点補正設定###Vertex Modifier"), ImGuiTreeNodeFlags_DefaultOpen))
        {
            vertexModifier_->DrawGuiProfiled();
        }
    }

    if (std::shared_ptr<UIAnimationPlayerComponent> animationPlayer_ = selectedObject_->GetComponent<UIAnimationPlayerComponent>())
    {
        if (ImGui::CollapsingHeader(IM_U8("アニメーション再生設定###Animation Player")))
        {
            animationPlayer_->DrawGuiProfiled();
        }
    }
}

void UIWidgetEditorWindow::DrawAnimationPanel()
{
    BS_PROFILE_SCOPE("UIWidgetEditorWindow::DrawAnimationPanel");

    std::shared_ptr<GameObject> selectedObject_ = selectedObject.lock();
    if (!selectedObject_ || selectedObject_->IsPendingDestroy())
    {
        ImGui::TextUnformatted(IM_U8("アニメーション再生を編集するウィジェットを選択してください。"));
        return;
    }

    std::shared_ptr<UIAnimationPlayerComponent> animationPlayer_ =
        selectedObject_->GetComponent<UIAnimationPlayerComponent>();
    if (!animationPlayer_)
    {
        // AnimationComponentが無いWidgetには、このPanelから追加できる。
        if (ImGui::Button(IM_U8("アニメーション再生コンポーネントを追加###Add Animation Player")))
        {
            selectedObject_->AddComponent<UIAnimationPlayerComponent>();
            RefreshCache();
        }
        return;
    }

    animationPlayer_->DrawGuiProfiled();
}

void UIWidgetEditorWindow::DrawSelectedObjectTools()
{
    if (!gameObjectManager)
    {
        return;
    }

    std::shared_ptr<GameObject> sceneSelected_ = gameObjectManager->GetSelectedObject();
    if (!sceneSelected_)
    {
        ImGui::TextUnformatted(IM_U8("シーンでの選択なし"));
        return;
    }

    ImGui::Text(IM_U8("シーンでの選択 %s"), sceneSelected_->GetName().c_str());
    if (ImGui::Button(IM_U8("選択中のオブジェクトを使用###Use Selection")))
    {
        SelectObject(sceneSelected_);
    }
    if (ImGui::Button(IM_U8("不足しているUIコンポーネントを追加###Add Missing UI Components")))
    {
        // 選択ObjectをUI編集可能な構成へ揃える。
        EnsureWidgetObject();
        RefreshCache();
    }
}

void UIWidgetEditorWindow::SelectObject(const std::shared_ptr<GameObject>& object_)
{
    // Workspace内選択とGameObjectManagerのScene選択を同期する。
    if (selectedObject.lock() != object_)
    {
        StopEffectsPreview();
    }
    selectedObject = object_;
    if (gameObjectManager && object_)
    {
        gameObjectManager->SetSelectedObject(object_);
    }
}

void UIWidgetEditorWindow::EnsureWidgetObject()
{
    if (!gameObjectManager)
    {
        return;
    }
    std::shared_ptr<GameObject> object_ = gameObjectManager->GetSelectedObject();
    if (!object_)
    {
        return;
    }

    // UI WidgetとしてPreview/編集するために必要な基本Componentを追加する。
    object_->GetOrAddComponent<SpriteRenderer>();
    object_->GetOrAddComponent<UIWidgetComponent>();
    object_->GetOrAddComponent<UIVertexModifierComponent>();
    SelectObject(object_);
}

std::shared_ptr<WidgetBoardComponent> UIWidgetEditorWindow::ResolveBoard(
    const std::shared_ptr<GameObject>& object_) const
{
    if (!object_ || !object_->transform)
    {
        return nullptr;
    }

    std::shared_ptr<WidgetBoardComponent> board_ = object_->GetComponent<WidgetBoardComponent>();
    if (board_)
    {
        return board_;
    }

    // 自身にBoardが無い場合は親Transformをたどって所属Boardを探す。
    auto parentTransform_ = object_->transform->parent.lock();
    while (parentTransform_)
    {
        auto parentObject_ = parentTransform_->gameObject.lock();
        if (parentObject_)
        {
            board_ = parentObject_->GetComponent<WidgetBoardComponent>();
            if (board_)
            {
                return board_;
            }
        }
        parentTransform_ = parentTransform_->parent.lock();
    }

    return nullptr;
}

UIWidgetComponent* UIWidgetEditorWindow::ResolveParentWidget(UIWidgetComponent* widget_) const
{
    if (!widget_)
    {
        return nullptr;
    }
    return widget_->GetParentWidget();
}
