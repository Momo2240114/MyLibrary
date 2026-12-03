#include "PrecompiledHeader.h"
#include "BattleHudComponent.h"
#include "UIWidgetComponent.h"
#include "UIParticleComponent.h"
#include "UIPresentationPresets.h"
#include "Editor/AssetSlotGui.h"
#include "UIProgressBarComponent.h"
#include "UIVisualEffectComponent.h"
#include "GameMenuComponent.h"
#include "UITextComponent.h"
#include "UIMotionComponent.h"
#include "UISpriteSheetComponent.h"
#include "Engine/GamePlay/Core/Component/BlackboardComponent.h"
#include "WidgetBoardComponent.h"
#include "Engine/GamePlay/Core/Object/GameObject.h"
#include "Engine/GamePlay/Core/Object/GameObjectManager.h"
#include "Engine/GamePlay/System/AttackSystem.h"
#include "Engine/GamePlay/System/JustGuardSystem.h"
#include "Engine/GamePlay/Combat/HealthComponent.h"
#include "Engine/GamePlay/Input/KeyConfig.h"
#include "Engine/Graphics/Core/GraphicsDeviceManager.h"
#include "Engine/Graphics/Resource/Sprite.h"
#include "Engine/Graphics/RenderSystem/SpriteRenderSystem.h"
#include "Engine/GamePlay/Camera/CameraComponent.h"
#include "Engine/Physics/HurtBox.h"
#include "Game/Charcter/Player/PlayerControllerComponent.h"
#include "Game/Charcter/Player/PlayerInputResolver.h"
#include "Game/GameMode/GameModeManager.h"
#include "Game/AI/Human/HumanBossAIComponent.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string_view>
#include <utility>

namespace
{
    constexpr float DAMAGE_POPUP_LIFETIME = 0.78f;
    constexpr int BARRIER_CRACK_STAGE_COUNT = 4;
    constexpr float HUD_BRIGHTNESS = 1.15f;
    constexpr float SKILL_FLASH_DURATION = 0.42f;
    constexpr float BUTTON_FLASH_DURATION = 0.15f;
    constexpr float SKILL_READY_PULSE_DURATION = 0.32f;
    constexpr float HEALTH_DANGER_RECOVERY_MARGIN = 0.03f;
    constexpr float HEALTH_DANGER_PULSE_PERIOD = 1.2f;
    // 装備の分類に対応した素材を選び、登録されていないスキルは空欄へ戻す。
    const char* SkillIcon(const PlayerSkillDefinition* definition_)
    {
        if (!definition_)
        {
            return "Skills/Skill_Empty";
        }
        switch (definition_->category)
        {
        case SkillCategory::RUSH: return "Skills/Skill_ChargeRound";
        case SkillCategory::LAUNCHER: return "Skills/Skill_LauncherRound";
        case SkillCategory::HEAL: return "Skills/Skill_HealRound";
        case SkillCategory::BUFF: return "Skills/Skill_BuffRound";
        case SkillCategory::PROJECTILE: return "Skills/Skill_MagicRound";
        default: return "Skills/Skill_ComboRound";
        }
    }

    // UI用の補間だけを進め、操作やCooldownの経過には介入しない。
    float Approach(float value_, float target_, float deltaTime_, float duration_)
    {
        const float step_ = (std::max)(0.0f, deltaTime_) / (std::max)(0.001f, duration_);
        return value_ < target_ ? (std::min)(target_, value_ + step_) : (std::max)(target_, value_ - step_);
    }

    // NaNや最大HPが0のデータを描画へ伝搬させず、HP割合を0から1へ収める。
    float HealthRate(const std::shared_ptr<HealthComponent>& health_)
    {
        if (!health_ || !std::isfinite(health_->GetMaxHealth()) || health_->GetMaxHealth() <= 0.0f ||
            !std::isfinite(health_->GetCurrentHealth()))
        {
            return 0.0f;
        }
        return std::clamp(health_->GetCurrentHealth() / health_->GetMaxHealth(), 0.0f, 1.0f);
    }
}

void BattleHudComponent::Start()
{
    BS_PROFILE_SCOPE("BattleHudComponent::Start");
    inputAtlas.Initialize();
    if (!damageUIAsset.Load(damageUIAssetPath, "UIAsset"))
    {
        damageUIAsset.Load(DEFAULT_DAMAGE_UI_ASSET, "UIAsset");
    }
    if (!damageParticleAsset.Load(damageParticleAssetPath, "UIParticle"))
    {
        damageParticleAsset.Load(DEFAULT_DAMAGE_PARTICLE_ASSET, "UIParticle");
    }
    ResolveElements();
    hudAlpha = 0.0f;
    paletteAlpha = 0.0f;
    const auto owner_ = GetGameObject();
    if (!owner_)
    {
        return;
    }
    // Object側のAction寿命管理へ登録し、Scene破棄後にthisを参照する通知を残さない。
    const std::weak_ptr<GameObject> weakOwner_ = owner_;
    owner_->RegisterGlobalAction("UI", "Hud_Show", [weakOwner_]()
    {
        const auto owner_ = weakOwner_.lock();
        if (const auto hud_ = owner_ ? owner_->GetComponent<BattleHudComponent>() : nullptr)
        {
            hud_->requestedVisible = true;
        }
    });
    owner_->RegisterGlobalAction("UI", "Hud_Hide", [weakOwner_]()
    {
        const auto owner_ = weakOwner_.lock();
        if (const auto hud_ = owner_ ? owner_->GetComponent<BattleHudComponent>() : nullptr)
        {
            hud_->requestedVisible = false;
        }
    });
    for (auto& element_ : elements)
    {
        ApplyElement(element_, 0.0f);
    }
}

void BattleHudComponent::ResolveElements()
{
    BS_PROFILE_SCOPE("BattleHudComponent::ResolveElements");
    elements.clear();
    elementIndices.clear();
    guideDisplayCache = {};
    actionBindings.clear();
    bindingVisuals.clear();
    guideDeviceInitialized = false;
    guideDeviceAlpha = 0.0f;
    healthSources = {};
    healthBars = {};
    healthTextInitialized = {};
    playerHealthDanger = false;
    damagePopups = {};
    nextDamagePopup = 0;
    barrierPopupSource.reset();
    elements.reserve(112);
    elementIndices.reserve(112);
    for (const auto& object_ : GetManager().GetObjects())
    {
        if (!object_ || object_->IsPendingDestroy())
        {
            continue;
        }
        const auto widget_ = object_->GetComponent<UIWidgetComponent>();
        if (!widget_)
        {
            continue;
        }
        const auto& name_ = object_->GetName();
        const int group_ = name_.find("BossHealth") == 0 || name_ == "BossNamePlate" ? 1 :
            name_.find("PlayerHp") == 0 || name_.find("PlayerFace") == 0 || name_ == "PlayerStatusRoot" || name_.find("HudStatus") == 0 ? 2 :
            name_.find("HudGuide") == 0 ? 3 : 0;
        if (!group_)
        {
            continue;
        }
        HudElement element_;
        element_.object = object_;
        element_.widget = widget_;
        element_.sprite = object_->GetComponent<SpriteRenderer>();
        element_.text = object_->GetComponent<UITextComponent>();
        if (const auto sprite_ = element_.sprite.lock())
        {
            element_.color = sprite_->GetConfiguredColor();
        }
        element_.position = widget_->GetRectTransform().anchoredPosition;
        element_.size = widget_->GetRectTransform().sizeDelta;
        // Scene保存済みの描画用Rectへ倍率を再適用しないよう、保存時の基準配置を優先する。
        if (savedLayouts.contains(name_))
        {
            const auto& layout_ = savedLayouts[name_];
            if (layout_.is_array() && layout_.size() == 4)
            {
                element_.position = { layout_[0].get<float>(),layout_[1].get<float>() };
                element_.size = { layout_[2].get<float>(),layout_[3].get<float>() };
            }
        }
        element_.group = group_;
        elementIndices.emplace(name_,elements.size());
        elements.push_back(element_);
    }
    // HPゲージのComponentは表示要素の解決時に保持し、毎フレームの型検索を避ける。
    const std::array<const char*, 2> barNames_ = { "BossHealthBar","PlayerHpBar" };
    for (std::size_t index_ = 0; index_ < barNames_.size(); ++index_)
    {
        if (const auto element_ = FindElement(barNames_[index_]))
        {
            if (const auto object_ = element_->object.lock())
            {
                healthBars[index_] = object_->GetComponent<UIProgressBarComponent>();
            }
        }
    }
}

BattleHudComponent::HudElement* BattleHudComponent::FindElement(const std::string& name_)
{
    const auto iterator_ = elementIndices.find(name_);
    if (iterator_ == elementIndices.end())
    {
        return nullptr;
    }
    auto& element_ = elements[iterator_->second];
    if (const auto object_ = element_.object.lock(); object_ && !object_->IsPendingDestroy() && object_->GetName() == name_)
    {
        return &element_;
    }
    return nullptr;
}

void BattleHudComponent::ApplyElement(HudElement& element_, float alpha_, float brightness_)
{
    const auto object_ = element_.object.lock();
    const auto widget_ = element_.widget.lock();
    if (!object_ || object_->IsPendingDestroy() || !widget_)
    {
        return;
    }
    const auto& name_ = object_->GetName();
    const bool menuHint_ = name_.starts_with("HudGuideMenu");
    const float scale_ = element_.group == 1 ? bossScale : element_.group == 2 ? playerScale : menuHint_ ? 1.0f : guideScale;
    auto& rect_ = widget_->GetRectTransform();
    const auto previousPosition_ = rect_.anchoredPosition;
    const auto previousSize_ = rect_.sizeDelta;
    const auto previousScale_ = rect_.localScale;
    const auto position_ = element_.runtimeLayout ? element_.runtimePosition : element_.position;
    const auto size_ = element_.runtimeLayout ? element_.runtimeSize : element_.size;
    rect_.anchoredPosition = { position_.x * scale_, position_.y * scale_ };
    rect_.sizeDelta = { size_.x * scale_, size_.y * scale_ };
    if (name_ == "BossHealthBar")
    {
        rect_.anchoredPosition = bossPosition;
        rect_.sizeDelta = { bossWidth * scale_, bossHeight * scale_ };
    }
    else if (name_ == "PlayerStatusRoot")
    {
        rect_.anchoredPosition = playerPosition;
    }
    else if (name_ == "HudGuideRoot")
    {
        rect_.anchoredPosition = element_.runtimeLayout ? position_ : guidePosition;
    }
    else if (name_ == "BossHealthFrame" || name_ == "BossHealthAwakened")
    {
        rect_.sizeDelta = { (bossWidth + 40.0f) * scale_, (bossHeight + 16.0f) * scale_ };
    }
    if (name_.find("SkillIcon") != std::string::npos || name_.find("CooldownMask") != std::string::npos || name_.find("ReadyFrame") != std::string::npos)
    {
        rect_.localScale = {iconScale,iconScale};
    }
    else if (name_.find("CooldownText") != std::string::npos)
    {
        rect_.localScale = { cooldownTextScale,cooldownTextScale };
    }
    else if (element_.group == 3 && !element_.text.expired())
    {
        const float textScale_ = menuHint_ ? 1.0f : labelScale;
        rect_.localScale = { textScale_,textScale_ };
    }
    // 色のフェードだけで配置を無効化せず、座標や倍率が変わった場合だけ更新を通知する。
    if (previousPosition_.x != rect_.anchoredPosition.x || previousPosition_.y != rect_.anchoredPosition.y ||
        previousSize_.x != rect_.sizeDelta.x || previousSize_.y != rect_.sizeDelta.y ||
        previousScale_.x != rect_.localScale.x || previousScale_.y != rect_.localScale.y)
    {
        widget_->MarkLayoutDirty();
    }
    if (const auto sprite_ = element_.sprite.lock())
    {
        auto color_ = element_.color;
        // Flashと端部Highlightは既存ProgressBarの演出色を保ち、透明度だけを後段で掛ける。
        if (name_.find("Flash") != std::string::npos || name_.find("EdgeHighlight") != std::string::npos)
        {
            color_ = sprite_->GetColor();
        }
        else if (element_.group != 3)
        {
            brightness_ *= HUD_BRIGHTNESS;
        }
        color_.x *= brightness_;
        color_.y *= brightness_;
        color_.z *= brightness_;
        color_.w *= std::clamp(alpha_, 0.0f, 1.0f);
        // 実行中のフェード値をSceneの初期色へ混入させない。
        sprite_->SetRuntimeColor(color_);
        // 複合入力の未使用セルを描画せず、非表示の要素によるMapとDrawを増やさない。
        const bool playerHpFill_ = name_ == "PlayerHpCurrent" || name_ == "PlayerHpDamageDelay" || name_ == "PlayerHpHealDelay";
        // 幅が0のゲージをHUDの透明度更新で再表示すると、最小1pxの塗りが残る。
        sprite_->SetRuntimeVisible(color_.w > 0.001f && (!playerHpFill_ || rect_.anchorMax.x > rect_.anchorMin.x));
    }
}

void BattleHudComponent::SetText(const std::string& name_, const std::string& text_)
{
    if (const auto element_ = FindElement(name_))
    {
        if (const auto textComponent_ = element_->text.lock())
        {
            textComponent_->SetText(text_);
        }
    }
}

void BattleHudComponent::SetAlpha(const std::string& name_, float alpha_, float brightness_)
{
    if (auto element_ = FindElement(name_))
    {
        ApplyElement(*element_, alpha_, brightness_);
    }
}

void BattleHudComponent::UpdateHealth(float deltaTime_, bool visible_)
{
    BS_PROFILE_SCOPE("BattleHudComponent::UpdateHealth");
    auto& manager_ = GetManager();
    const auto mode_ = manager_.GetGameModeManager();
    const bool human_ = mode_ && mode_->GetCurrentBattlePhase() >= static_cast<int>(BossBattlePhase::PHASE_2);
    // ボスの所有権はSceneに置く。名前を解決し直すことで形態移行時の古い参照を使用しない。
    auto boss_ = manager_.Find(human_ ? "HumanBoss" : "TestTarget");
    if (boss_ && (boss_->IsPendingDestroy() || !boss_->IsCombatReady()))
    {
        boss_.reset();
    }
    const auto bossAI_ = boss_ ? boss_->GetComponent<HumanBossAIComponent>() : nullptr;
    const bool invulnerable_ = bossAI_ && bossAI_->IsBerserkInvulnerable();
    const bool invulnerabilityChanged_ = bossInvulnerable != invulnerable_;
    bossInvulnerable = invulnerable_;
    const auto player_ = manager_.Find("PlayerModel");
    const std::array<std::shared_ptr<GameObject>, 2> actors_ = { boss_, player_ && !player_->IsPendingDestroy() ? player_ : nullptr };
    for (std::size_t index_ = 0; index_ < actors_.size(); ++index_)
    {
        auto& previous_ = index_ == 0 ? previousBoss : previousPlayer;
        const bool actorChanged_ = previous_.lock() != actors_[index_];
        // Objectの切替やComponentの差替え時だけ再取得し、Scene側の所有権は保持しない。
        if (actorChanged_ || healthSources[index_].expired())
        {
            healthSources[index_] = actors_[index_] ? actors_[index_]->GetComponent<HealthComponent>() : nullptr;
        }
        const auto health_ = actors_[index_] ? healthSources[index_].lock() : nullptr;
        const float rate_ = HealthRate(health_);
        if (const auto bar_ = healthBars[index_].lock())
        {
            if (actorChanged_)
            {
                bar_->ResetDisplayedRate(rate_);
            }
            else
            {
                bar_->SetTargetRate(rate_);
            }
            // HPの読取と同じフレームに既存の補間処理を進め、時間経過は間引かない。
            if (bar_->IsEnabled() && !bar_->ShouldUpdate())
            {
                bar_->Update(deltaTime_);
            }
        }
        previous_ = actors_[index_];
        const float healthValue_ = health_ && std::isfinite(health_->GetCurrentHealth()) ? std::round((std::max)(0.0f,health_->GetCurrentHealth())) : -1.0f;
        const float maxValue_ = health_ && std::isfinite(health_->GetMaxHealth()) ? std::round((std::max)(0.0f,health_->GetMaxHealth())) : -1.0f;
        if (!healthTextInitialized[index_] || displayedHealth[index_] != healthValue_ ||
            displayedMaxHealth[index_] != maxValue_ || (index_ == 0 && invulnerabilityChanged_))
        {
            char buffer_[96]{};
            if (healthValue_ >= 0.0f && maxValue_ >= 0.0f)
            {
                std::snprintf(buffer_, sizeof(buffer_), "%.0f / %.0f", healthValue_, maxValue_);
            }
            // 無敵をHP量から推定せず、攻撃受付と同じ実行時状態で明示する。
            SetText(index_ == 0 ? "BossHealthValue" : "PlayerHpValue",
                index_ == 0 && invulnerable_ ? std::string("無敵 | ") + buffer_ : std::string(buffer_));
            displayedHealth[index_] = healthValue_;
            displayedMaxHealth[index_] = maxValue_;
            healthTextInitialized[index_] = true;
        }
        for (auto& element_ : elements)
        {
            if (element_.group == static_cast<int>(index_) + 1)
            {
                ApplyElement(element_, health_ ? hudAlpha : 0.0f);
            }
        }
    }

    if (const auto frame_ = FindElement("PlayerHpFrame"))
    {
        const auto health_ = actors_[1] ? healthSources[1].lock() : nullptr;
        const float rate_ = HealthRate(health_);
        // 表情と同じ低HPのしきい値を使い、回復時は余裕を持たせて警告の連続切替を防ぐ。
        const float threshold_ = portraitLowHealthRate + (playerHealthDanger ? HEALTH_DANGER_RECOVERY_MARGIN : 0.0f);
        const bool danger_ = visible_ && hudAlpha > 0.05f && rate_ > 0.0f && rate_ <= threshold_;
        if (danger_ != playerHealthDanger)
        {
            if (const auto object_ = frame_->object.lock())
            {
                if (const auto particles_ = object_->GetComponent<UIParticleComponent>())
                {
                    if (danger_)
                    {
                        particles_->Restart();
                    }
                    else
                    {
                        particles_->Stop();
                    }
                }
            }
            playerHealthDanger = danger_;
        }
        if (danger_)
        {
            const float pulse_ = 0.5f + 0.5f * std::cos(pulseTime * DirectX::XM_2PI / HEALTH_DANGER_PULSE_PERIOD);
            if (const auto sprite_ = frame_->sprite.lock())
            {
                auto color_ = sprite_->GetColor();
                color_.y *= std::lerp(0.66f, 0.29f, pulse_);
                color_.z *= std::lerp(0.58f, 0.24f, pulse_);
                sprite_->SetRuntimeColor(color_);
            }
            if (const auto fill_ = FindElement("PlayerHpCurrent"))
            {
                if (const auto sprite_ = fill_->sprite.lock())
                {
                    auto color_ = sprite_->GetColor();
                    // ピンチ中も残量を読めるよう、点滅の谷でゲージを消さない。
                    color_.x *= std::lerp(0.82f, 1.45f, pulse_);
                    color_.y *= std::lerp(0.70f, 0.48f, pulse_);
                    color_.z *= std::lerp(0.66f, 0.44f, pulse_);
                    color_.w *= std::lerp(0.72f, 1.0f, pulse_);
                    sprite_->SetRuntimeColor(color_);
                }
            }
        }
    }
    else
    {
        playerHealthDanger = false;
    }

    const int style_ = human_ ? 1 : 0;
    if (bossStyle != style_)
    {
        // Texture読込は形態が切り替わった時だけ行い、毎フレームの生成を避ける。
        const std::array<std::pair<const char*, const char*>, 1> paths_ = { {
            { "BossHealthFrame", human_ ? "Boss/BossBar_HumanFrame" : "Boss/BossBar_Frame" }
        } };
        for (const auto& path_ : paths_)
        {
            if (auto element_ = FindElement(path_.first))
            {
                if (const auto sprite_ = element_->sprite.lock())
                {
                    sprite_->LoadTexture(GraphicsDeviceManager::Instance().GetDevice(), std::string("Data/Sprite/UI/Hud/") + path_.second + ".png");
                    const auto size_ = sprite_->GetTextureSize();
                    sprite_->SetUVRect(0,0,size_.x,size_.y);
                }
            }
        }
        SetText("BossNamePlate", human_ ? "黒泥の鏡像" : "断崖の龍");
        bossStyle = style_;
    }
    // 人型AIがBlackboardへ公開したPhaseだけを参照し、HPから暴走条件を推定しない。
    int phase_ = 0;
    if (const auto blackboard_ = boss_ ? boss_->GetComponent<BlackboardComponent>() : nullptr)
    {
        blackboard_->GetInt("HumanBossAI", "Phase", phase_);
    }
    // 名前欄へ状態説明を連結すると既定幅で折り返すため、無敵はHP値と色で表示する。
    SetText("BossNamePlate", human_ ? "黒泥の鏡像" : "断崖の龍");
    // 両形態の顔素材はモデルと一致しないため表示しない。バー本体とフレームは維持する。
    SetAlpha("BossHealthDecoration",0.0f);
    SetAlpha("BossHealthAwakened", invulnerable_ ? hudAlpha * (0.8f + 0.15f*std::sin(pulseTime*6.0f)) :
        human_ && phase_ >= 3 && boss_ ? hudAlpha * (0.55f + 0.12f*std::sin(pulseTime*2.0f)) : 0.0f);
    const float barrierAlpha_ = invulnerable_ ? hudAlpha : 0.0f;
    SetAlpha("BossHealthBarrier", barrierAlpha_);
    const bool showBarrier_ = barrierAlpha_ > 0.001f;
    if (showBarrier_ != bossBarrierEffectsVisible)
    {
        const auto element_ = FindElement("BossHealthBarrier");
        if (const auto barrier_ = element_ ? element_->object.lock() : nullptr)
        {
            if (const auto effect_ = barrier_->GetComponent<UIVisualEffectComponent>())
            {
                if (showBarrier_)
                {
                    effect_->Play();
                }
                else
                {
                    effect_->Stop();
                }
            }
            if (const auto particles_ = barrier_->GetComponent<UIParticleComponent>())
            {
                if (showBarrier_)
                {
                    particles_->Restart();
                }
                else
                {
                    particles_->Stop();
                }
            }
            bossBarrierEffectsVisible = showBarrier_;
        }
    }
    if (invulnerable_)
    {
        // Frameも着色するため、HP5％の短い残量でも無敵状態を読み取れる。
        for (const auto name_ : {"BossHealthCurrent","BossHealthFrame","BossHealthValue"})
        {
            if (const auto element_ = FindElement(name_))
            {
                if (const auto sprite_ = element_->sprite.lock())
                {
                    sprite_->SetRuntimeColor({0.72f,0.55f,1.0f,hudAlpha});
                }
            }
        }
    }
}

// 元のScene配置を書き換えず、実行中のデバイス用配置だけを更新する。
void BattleHudComponent::SetGuideLayout(const std::string& name_, DirectX::XMFLOAT2 position_, DirectX::XMFLOAT2 size_)
{
    if (auto element_ = FindElement(name_))
    {
        element_->runtimeLayout = true;
        element_->runtimePosition = position_;
        element_->runtimeSize = size_;
    }
}

void BattleHudComponent::SetGuideBand(const std::string& name_, DirectX::XMFLOAT2 leadingEdge_, float width_, bool left_, float alpha_)
{
    if (auto* element_ = FindElement(name_))
    {
        element_->runtimeLayout = true;
        element_->runtimePosition = {leadingEdge_.x + (left_ ? -0.5f : 0.5f) * width_, leadingEdge_.y};
        element_->runtimeSize = {width_, 40.0f};
        if (const auto sprite_ = element_->sprite.lock(); sprite_ && (sprite_->GetCatSize().x < 0.0f) != left_)
        {
            const auto size_ = sprite_->GetTextureSize();
            sprite_->SetUVRect(left_ ? size_.x : 0.0f, 0.0f, left_ ? -size_.x : size_.x, size_.y);
        }
        ApplyElement(*element_, alpha_);
    }
}

void BattleHudComponent::SetGuideLabel(const std::string& name_, DirectX::XMFLOAT2 position_, DirectX::XMFLOAT2 size_, bool left_, float alpha_)
{
    if (auto* element_ = FindElement(name_))
    {
        element_->runtimeLayout = true;
        element_->runtimePosition = position_;
        element_->runtimeSize = size_;
        if (const auto text_ = element_->text.lock())
        {
            text_->SetRuntimeHorizontalAlign(left_ ? UI_TEXT_HORIZONTAL_ALIGN::RIGHT : UI_TEXT_HORIZONTAL_ALIGN::LEFT);
        }
        ApplyElement(*element_, alpha_);
    }
}

const InputCombo& BattleHudComponent::GetGuideBinding(const std::string& action_)
{
    const auto iterator_ = actionBindings.find(action_);
    if (iterator_ != actionBindings.end())
    {
        return iterator_->second;
    }
    return actionBindings.emplace(action_,InputIconAtlas::FindBinding(action_,guideDevice)).first->second;
}

const std::string& BattleHudComponent::PresentBinding(const std::string& prefix_, const InputCombo& combo_, float alpha_, DirectX::XMFLOAT2 position_, float size_,
    bool singleBadge_, float brightness_)
{
    auto& visual_ = bindingVisuals[prefix_];
    const bool changed_ = !visual_.initialized || visual_.combo.size() != combo_.size() ||
        !std::equal(combo_.begin(),combo_.end(),visual_.combo.begin(),[](const InputUnit& left_, const InputUnit& right_)
        {
        return left_.device == right_.device && left_.code == right_.code;
    });
    if (changed_)
    {
        visual_.combo = combo_;
        visual_.icons = {};
        visual_.fallback.clear();
        if (!visual_.initialized)
        {
            for (std::size_t index_ = 0; index_ < visual_.names.size(); ++index_)
            {
                visual_.names[index_] = prefix_ + (index_ == 0 ? "" : std::to_string(index_));
            }
        }
        bool missing_ = combo_.empty() || combo_.size() > visual_.icons.size();
        for (std::size_t index_ = 0; index_ < combo_.size() && index_ < visual_.icons.size(); ++index_)
        {
            const auto& name_ = visual_.names[index_];
            if (const auto element_ = FindElement(name_))
            {
                if (const auto sprite_ = element_->sprite.lock())
                {
                    visual_.icons[index_] = inputAtlas.Apply(*sprite_,guideDevice,combo_[index_].code);
                }
            }
            missing_ |= !visual_.icons[index_];
        }
        if (missing_ || combo_.size() > 1)
        {
            for (const auto& unit_ : combo_)
            {
                if (!visual_.fallback.empty())
                {
                    visual_.fallback += " + ";
                }
                visual_.fallback += InputIconAtlas::GetKeyLabel(guideDevice,unit_.code);
            }
            if (combo_.empty())
            {
                visual_.fallback = "未割当";
            }
            visual_.fallback = "[" + visual_.fallback + "] ";
        }
        visual_.initialized = true;
    }
    for (std::size_t index_ = 0; index_ < visual_.icons.size(); ++index_)
    {
        const auto& name_ = visual_.names[index_];
        SetGuideLayout(name_,{position_.x + static_cast<float>(index_) * (size_ + 4.0f),position_.y},{size_,size_});
        const bool showIcon_ = visual_.icons[index_] && (!singleBadge_ || (index_ == 0 && combo_.size() == 1));
        SetAlpha(name_,showIcon_ ? alpha_ : 0.0f,brightness_);
    }
    return visual_.fallback;
}

void BattleHudComponent::UpdateGuide(const std::shared_ptr<PlayerControllerComponent>& player_, float deltaTime_, bool visible_)
{
    BS_PROFILE_SCOPE("BattleHudComponent::UpdateGuide");
    const auto& keys_ = KeyConfig::Instance();
    auto desiredDevice_ = keys_.GetActiveDevice();
    if (desiredDevice_ != InputDisplayDevice::KEYBOARD_MOUSE && controllerIconType != 0)
    {
        desiredDevice_ = controllerIconType == 1 ? InputDisplayDevice::XBOX_PAD : InputDisplayDevice::PLAYSTATION_PAD;
    }
    if (previewDevice > 0)
    {
        desiredDevice_ = static_cast<InputDisplayDevice>(previewDevice - 1);
    }
    if (!guideDeviceInitialized)
    {
        guideDevice = desiredDevice_;
        guideDeviceInitialized = true;
    }
    // 切替先が変わっても進行中のフェードを巻き戻さず、完全に消えた時点で配置とUVを交換する。
    guideDeviceAlpha = Approach(guideDeviceAlpha,desiredDevice_ == guideDevice ? 1.0f : 0.0f,deltaTime_,0.075f);
    const bool deviceChanged_ = desiredDevice_ != guideDevice && guideDeviceAlpha <= 0.0f;
    if (deviceChanged_)
    {
        guideDevice = desiredDevice_;
    }
    if (deviceChanged_ || observedBindingsRevision != keys_.GetBindingsRevision())
    {
        actionBindings.clear();
        bindingVisuals.clear();
        menuAction.clear();
        observedBindingsRevision = keys_.GetBindingsRevision();
        for (auto& cache_ : guideDisplayCache)
        {
            cache_.normalInitialized = false;
            cache_.skillInitialized = false;
            cache_.hintInitialized = false;
        }
    }
    const bool keyboard_ = guideDevice == InputDisplayDevice::KEYBOARD_MOUSE;
    skillFlashRemaining = (std::max)(0.0f, skillFlashRemaining - deltaTime_);
    const auto skillStartCount_ = player_ ? player_->GetSkillStartCount() : 0;
    const bool skillPlayerChanged_ = skillFlashPlayer.lock() != player_;
    if (skillPlayerChanged_ || !player_)
    {
        skillFlashPlayer = player_;
        observedSkillStartCount = skillStartCount_;
        skillFlashRemaining = 0.0f;
        for (auto& cache_ : guideDisplayCache)
        {
            cache_.cooldownTenths = -1.0f;
            cache_.readyPulse = 0.0f;
        }
    }
    else if (observedSkillStartCount != skillStartCount_)
    {
        observedSkillStartCount = skillStartCount_;
        skillFlashSlot = PlayerSkillLoadout::GetSlotIndex(player_->GetLastStartedSkillAction());
        skillFlashRemaining = SKILL_FLASH_DURATION;
    }

    std::array<const PlayerSkillInputBinding*, PlayerSkillLoadout::SLOT_COUNT> skillBindings_{};
    bool skillHeld_ = !keyboard_ && previewDevice > 0 && previewSkillPalette;
    if (player_)
    {
        for (const auto& binding_ : player_->GetSkillInputBindings())
        {
            if (binding_.slotIndex < 0 || binding_.slotIndex >= static_cast<int>(skillBindings_.size()) ||
                GetGuideBinding(binding_.modifierAction).empty() || GetGuideBinding(binding_.triggerAction).empty())
            {
                continue;
            }
            const bool held_ = keys_.ActionPressed(binding_.modifierAction);
            if (keyboard_ && !held_)
            {
                continue;
            }
            skillHeld_ |= held_;
            auto& selected_ = skillBindings_[binding_.slotIndex];
            const bool previousHeld_ = selected_ && keys_.ActionPressed(selected_->modifierAction);
            if (!selected_ || (held_ && !previousHeld_) || (held_ == previousHeld_ && binding_.priority > selected_->priority))
            {
                selected_ = &binding_;
            }
        }
    }
    paletteAlpha = Approach(paletteAlpha,!keyboard_ && skillHeld_ ? 1.0f : 0.0f,deltaTime_,paletteFadeDuration);
    const float alpha_ = hudAlpha * guideOpacity * guideDeviceAlpha;
    const bool expanded_ = !keyboard_ && paletteAlpha >= 0.5f;
    // 同じスキルWidgetを移動し、縮小表示と展開表示が重ならないよう中間で切り替える。
    const float normalAlpha_ = alpha_ * (keyboard_ ? 1.0f : std::clamp(1.0f - paletteAlpha * 2.0f,0.0f,1.0f));
    const float skillAlpha_ = keyboard_ ? alpha_ : alpha_ * std::abs(paletteAlpha * 2.0f - 1.0f);
    const float extraScale_ = (std::max)(0.0f, guideScale - 1.0f);
    const DirectX::XMFLOAT2 rootPosition_{
        guidePosition.x + (keyboard_ ? 128.0f : 0.0f) - (keyboard_ ? 182.0f : 316.0f) * extraScale_,
        guidePosition.y - 200.0f * extraScale_};
    SetGuideLayout("HudGuideRoot",rootPosition_,{0,0});
    SetAlpha("HudGuideRoot",alpha_);
    SetAlpha("HudGuideBackground",0.0f);

    const auto mode_ = GetManager().GetGameModeManager();
    const bool controlLocked_ = !player_ || !player_->IsEnabled() || (mode_ && (mode_->IsPlayerControlLocked() || mode_->IsGameplayLocked()));
    static const std::array<std::string, 4> ACTIONS = {"Player.StrongAttack","Player.WeakAttack","Player.JustGuard","Player.Jump"};
    const std::array<const char*, 4> labels_ = {"強攻撃","弱攻撃","パリィ","ジャンプ"};
    const std::array<PLAYER_ACTION, 4> states_ = {PLAYER_ACTION::STRONG_ATTACK,PLAYER_ACTION::WEAK_ATTACK,PLAYER_ACTION::JUST_GUARD,PLAYER_ACTION::JUMP};
    const auto currentAction_ = player_ ? player_->GetCurrentAction() : PLAYER_ACTION::NONE;
    const auto owner_ = player_ ? player_->GetGameObject() : nullptr;
    const auto health_ = owner_ ? owner_->GetComponent<HealthComponent>() : nullptr;
    const bool dead_ = !health_ || health_->IsDead();
    const auto blackboard_ = owner_ ? owner_->GetComponent<BlackboardComponent>() : nullptr;
    bool comboOpen_ = false;
    if (blackboard_)
    {
        blackboard_->GetBool(PlayerBlackboardCategory::PLAYER,PlayerBlackboardKey::CAN_COMBO,comboOpen_);
    }

    std::array<DirectX::XMFLOAT2, 4> normalPositions_{};
    std::array<DirectX::XMFLOAT2, 4> skillPositions_{};
    // フェイスボタンへの再割り当てを反映し、重複やフェイス以外の入力は左の行へ逃がす。
    const auto facePosition_ = [](const InputCombo& combo_, const auto& used_, std::size_t index_) -> DirectX::XMFLOAT2
    {
        const auto position_ = [](PadCode code_) -> DirectX::XMFLOAT2
        {
            switch (code_)
            {
            case PadCode::Y: return {-152,-76};
            case PadCode::X: return {-244,16};
            case PadCode::B: return {-60,16};
            case PadCode::A: return {-152,108};
            default: return {};
            }
        };
        for (const auto& unit_ : combo_)
        {
            const auto face_ = position_(static_cast<PadCode>(unit_.code));
            if (face_.x != 0.0f && std::none_of(used_.begin(), used_.begin() + index_, [face_](const auto& earlier_)
                { return earlier_.x == face_.x && earlier_.y == face_.y; }))
            {
                return face_;
            }
        }
        return {-445,-106.0f + static_cast<float>(index_) * 72.0f};
    };

    struct GuideNames
    {
        std::string button;
        std::string label;
        std::string band;
        std::string highlight;
        std::string skillButton;
        std::string skillBand;
        std::string skillLabel;
        std::string skillKeyText;
        std::string skillIcon;
        std::string cooldownMask;
        std::string cooldownText;
        std::string readyFrame;
    };
    static const auto GUIDE_NAMES = []
    {
        std::array<GuideNames, 4> names_{};
        for (std::size_t index_ = 0; index_ < names_.size(); ++index_)
        {
            const auto prefix_ = "HudGuide" + std::to_string(index_);
            names_[index_] = {
                prefix_ + "Button",prefix_ + "Label",prefix_ + "Band",
                prefix_ + "Highlight",prefix_ + "SkillButton",prefix_ + "SkillBand",
                prefix_ + "SkillLabel",prefix_ + "SkillKeyText",prefix_ + "SkillIcon",
                prefix_ + "CooldownMask",prefix_ + "CooldownText",prefix_ + "ReadyFrame"};
        }
        return names_;
    }();
    for (std::size_t index_ = 0; index_ < ACTIONS.size(); ++index_)
    {
        const auto& names_ = GUIDE_NAMES[index_];
        auto& cache_ = guideDisplayCache[index_];
        const float row_ = static_cast<float>(index_);
        const auto& normalBinding_ = GetGuideBinding(ACTIONS[index_]);
        const auto position_ = keyboard_ ? DirectX::XMFLOAT2{-33,-396.0f + row_ * 46.0f} : facePosition_(normalBinding_,normalPositions_,index_);
        normalPositions_[index_] = position_;
        const bool normalLeft_ = !keyboard_ && position_.x < -152.0f;
        const float normalDirection_ = normalLeft_ ? -1.0f : 1.0f;
        const bool ready_ = !controlLocked_ && !dead_ && player_->CanDisplayActionReady(states_[index_]);
        const bool active_ = !controlLocked_ && !dead_ && (currentAction_ == states_[index_] ||
            (index_ == 0 && (currentAction_ == PLAYER_ACTION::AIR_STRONG_ATTACK || currentAction_ == PLAYER_ACTION::STRONG_CHARGE_ATTACK || currentAction_ == PLAYER_ACTION::AIR_STRONG_CHARGE_ATTACK)) ||
            (index_ == 1 && currentAction_ == PLAYER_ACTION::AIR_WEAK_ATTACK));
        cache_.buttonFlash = !controlLocked_ && !dead_ && normalAlpha_ > 0.0f && keys_.ActionPressedIn(ACTIONS[index_]) ? BUTTON_FLASH_DURATION :
            (std::max)(0.0f, cache_.buttonFlash - deltaTime_);
        const float buttonFlash_ = cache_.buttonFlash / BUTTON_FLASH_DURATION;
        const auto& fallback_ = PresentBinding(names_.button,normalBinding_,normalAlpha_ * (ready_ || active_ ? 1.0f : 0.76f),
            position_,36.0f,true,1.0f + buttonFlash_ * 0.30f);
        if (!cache_.normalInitialized || cache_.comboOpen != comboOpen_)
        {
            SetText(names_.label,fallback_ + (index_ == 1 && comboOpen_ ? "連撃受付" : labels_[index_]));
            cache_.normalInitialized = true;
            cache_.comboOpen = comboOpen_;
        }
        SetGuideBand(names_.band,{position_.x - normalDirection_ * 18.0f,position_.y},keyboard_ ? 233.0f : 204.0f,normalLeft_,normalAlpha_);
        SetGuideLabel(names_.label,{position_.x + normalDirection_ * 98.0f,position_.y},{150,36},normalLeft_,normalAlpha_);
        SetGuideLayout(names_.highlight,position_,{44,44});
        SetAlpha(names_.highlight,normalAlpha_ * (std::max)(buttonFlash_,active_ ? 0.45f : 0.0f));

        const auto* binding_ = skillBindings_[index_];
        const auto skillAction_ = PlayerSkillLoadout::GetSlotAction(index_);
        const auto* definition_ = player_ ? player_->GetSkillDefinition(skillAction_) : nullptr;
        static const std::array<std::string, 4> DIRECT_SKILL_ACTIONS = {"Player.SkillA","Player.SkillB","Player.SkillC","Player.SkillD"};
        const std::string& inputAction_ = binding_ ? binding_->triggerAction : DIRECT_SKILL_ACTIONS[index_];
        const auto& trigger_ = GetGuideBinding(inputAction_);
        const bool useChord_ = binding_ && (keyboard_ || binding_->modifierAction != "Player.SkillModifier");
        const auto chordKey_ = useChord_ ? binding_->modifierAction + "+" + inputAction_ : std::string{};
        const auto& bindingKey_ = useChord_ ? chordKey_ : inputAction_;
        if (useChord_ && !actionBindings.contains(bindingKey_))
        {
            auto chord_ = GetGuideBinding(binding_->modifierAction);
            chord_.insert(chord_.end(),trigger_.begin(),trigger_.end());
            actionBindings.emplace(bindingKey_,std::move(chord_));
        }
        const auto& skillCombo_ = useChord_ ? actionBindings.at(bindingKey_) : trigger_;
        if (!keyboard_ && expanded_)
        {
            skillPositions_[index_] = facePosition_(trigger_,skillPositions_,index_);
        }
        else
        {
            skillPositions_[index_] = keyboard_ ? DirectX::XMFLOAT2{-83,4.0f + 54.0f * row_} : DirectX::XMFLOAT2{-240.0f + 58.0f * row_,-168};
        }
        const auto skillPosition_ = skillPositions_[index_];
        const bool skillLeft_ = expanded_ && skillPosition_.x < -152.0f;
        const float skillDirection_ = skillLeft_ ? -1.0f : 1.0f;
        const float iconSize_ = expanded_ ? 68.0f : 44.0f;
        const bool showSkillName_ = keyboard_ || expanded_;
        const DirectX::XMFLOAT2 skillButtonPosition_ = keyboard_ ? DirectX::XMFLOAT2{-33,skillPosition_.y} :
            DirectX::XMFLOAT2{skillPosition_.x,skillPosition_.y + (expanded_ ? 40.0f : 26.0f)};
        const auto& skillFallback_ = PresentBinding(names_.skillButton,skillCombo_,skillAlpha_,skillButtonPosition_,
            keyboard_ || expanded_ ? 34.0f : 26.0f,true);
        const std::string_view skillName_ = definition_ ? std::string_view(definition_->name) : "未設定";
        const bool skillChanged_ = cache_.skillName != skillName_;
        if (!cache_.skillInitialized || skillChanged_ || cache_.skillBinding != bindingKey_)
        {
            if (skillChanged_)
            {
                cache_.cooldownTenths = -1.0f;
                cache_.readyPulse = 0.0f;
            }
            auto label_ = skillFallback_;
            label_ += skillName_;
            SetText(names_.skillLabel,label_);
            SetText(names_.skillKeyText,skillFallback_);
            cache_.skillName = skillName_;
            cache_.skillBinding = bindingKey_;
            cache_.skillInitialized = true;
        }
        if (showSkillName_)
        {
            SetGuideBand(names_.skillBand,keyboard_ ? DirectX::XMFLOAT2{-103,skillPosition_.y} :
                DirectX::XMFLOAT2{skillPosition_.x - skillDirection_ * 24.0f,skillPosition_.y},keyboard_ ? 285.0f : 232.0f,skillLeft_,skillAlpha_);
        }
        else
        {
            SetAlpha(names_.skillBand,0.0f);
        }
        SetGuideLabel(names_.skillLabel,keyboard_ ? DirectX::XMFLOAT2{68,skillPosition_.y} :
            DirectX::XMFLOAT2{skillPosition_.x + skillDirection_ * 125.0f,skillPosition_.y},{154,34},skillLeft_,
            showSkillName_ ? skillAlpha_ : 0.0f);
        SetGuideLayout(names_.skillKeyText,skillButtonPosition_,{58,20});
        SetAlpha(names_.skillKeyText,!showSkillName_ && !skillFallback_.empty() ? skillAlpha_ : 0.0f);

        const float remaining_ = definition_ ? player_->GetRemainingSkillCooldown(definition_->name) : 0.0f;
        const float duration_ = definition_ ? definition_->cooldown : 0.0f;
        const bool cooling_ = std::isfinite(remaining_) && remaining_ > 0.0f;
        const float rate_ = cooling_ && duration_ > 0.0f ? std::clamp(remaining_ / duration_,0.0f,1.0f) : 0.0f;
        const bool usable_ = definition_ && !skillCombo_.empty() && !controlLocked_ && !dead_ && player_->CanDisplayActionReady(skillAction_);
        const bool activeSkill_ = definition_ && currentAction_ == skillAction_;
        const float tenths_ = cooling_ ? std::ceil(remaining_ * 10.0f) : 0.0f;
        const int state_ = !definition_ ? 0 : cooling_ ? 1 : usable_ ? 2 : 3;
        const bool cooldownCompleted_ = definition_ && cache_.cooldownTenths > 0.0f && std::isfinite(remaining_) && !cooling_;
        cache_.readyPulse = cooldownCompleted_ ? SKILL_READY_PULSE_DURATION :
            (std::max)(0.0f,cache_.readyPulse - deltaTime_);
        if (cache_.cooldownTenths != tenths_ || cache_.skillState != state_)
        {
            char time_[24]{};
            if (cooling_)
            {
                std::snprintf(time_,sizeof(time_),"%.1f",tenths_ / 10.0f);
            }
            SetText(names_.cooldownText,cooling_ ? time_ : state_ == 3 ? "×" : "");
            cache_.cooldownTenths = tenths_;
            cache_.skillState = state_;
        }
        const int category_ = definition_ ? static_cast<int>(definition_->category) : -1;
        if (cache_.iconCategory != category_)
        {
            if (const auto element_ = FindElement(names_.skillIcon))
            {
                if (const auto sprite_ = element_->sprite.lock())
                {
                    sprite_->LoadTexture(GraphicsDeviceManager::Instance().GetDevice(),std::string("Data/Sprite/UI/Hud/") + SkillIcon(definition_) + ".png");
                    const auto size_ = sprite_->GetTextureSize();
                    sprite_->SetUVRect(0,0,size_.x,size_.y);
                }
            }
            cache_.iconCategory = category_;
        }
        SetGuideLayout(names_.skillIcon,skillPosition_,{iconSize_,iconSize_});
        SetGuideLayout(names_.cooldownMask,skillPosition_,{iconSize_,iconSize_});
        SetGuideLayout(names_.cooldownText,skillPosition_,{expanded_ ? 56.0f : 44.0f,expanded_ ? 27.0f : 22.0f});
        if (const auto element_ = FindElement(names_.cooldownMask))
        {
            if (const auto sprite_ = element_->sprite.lock())
            {
                sprite_->SetUVGridIndex(std::clamp(static_cast<int>(std::ceil(rate_ * 64.0f)),0,64),9,{128,128});
            }
        }
        const float useFlash_ = static_cast<int>(index_) == skillFlashSlot ? skillFlashRemaining / SKILL_FLASH_DURATION : 0.0f;
        const float pulse_ = (std::max)(useFlash_,cache_.readyPulse / SKILL_READY_PULSE_DURATION);
        const float iconBrightness_ = cooling_ ? 0.46f : usable_ || activeSkill_ ? 1.0f : 0.64f;
        SetAlpha(names_.skillIcon,skillAlpha_,iconBrightness_ * (1.0f + useFlash_ * 0.26f));
        SetAlpha(names_.cooldownMask,cooling_ ? skillAlpha_ : 0.0f);
        SetAlpha(names_.cooldownText,cooling_ || (state_ == 3 && !activeSkill_) ? skillAlpha_ : 0.0f);
        if (const auto frame_ = FindElement(names_.readyFrame))
        {
            const float frameSize_ = iconSize_ * (1.0f + 0.20f * pulse_);
            SetGuideLayout(names_.readyFrame,skillPosition_,{frameSize_,frameSize_});
            if (const auto object_ = frame_->object.lock())
            {
                if (const auto effect_ = object_->GetComponent<UIVisualEffectComponent>())
                {
                    effect_->SetRuntimeStrength(0.26f + 0.68f * pulse_);
                }
                if (const auto particles_ = object_->GetComponent<UIParticleComponent>())
                {
                    if (!visible_ || controlLocked_ || dead_ || skillChanged_ || skillPlayerChanged_ || cooling_ || skillCombo_.empty())
                    {
                        cache_.readyParticlesPending = false;
                        particles_->Stop();
                    }
                    else
                    {
                        // クールダウンが先に終わった場合は、スキルを入力できる状態まで通知を待つ。
                        cache_.readyParticlesPending |= cooldownCompleted_;
                        if (cache_.readyParticlesPending && usable_ && skillAlpha_ > 0.05f)
                        {
                            cache_.readyParticlesPending = false;
                            particles_->Restart();
                        }
                    }
                }
            }
            const float frameAlpha_ = (std::max)(pulse_,usable_ ? 0.62f : 0.0f);
            ApplyElement(*frame_,definition_ ? skillAlpha_ * frameAlpha_ : 0.0f);
        }
    }

    static const std::array<std::string,4> HINT_ACTIONS = {"Player.Dodge","Player.Guard","Player.SkillModifier","Player.LockOn"};
    const std::array<const char*,4> hintLabels_ = {"回避","ガード","スキル長押し","ロック切替"};
    std::size_t visibleHintIndex_ = 0;
    struct HintNames
    {
        std::string button;
        std::string text;
        std::string background;
    };
    static const auto HINT_NAMES = []
    {
        std::array<HintNames, 4> names_{};
        for (std::size_t index_ = 0; index_ < names_.size(); ++index_)
        {
            const auto prefix_ = "HudGuideHint" + std::to_string(index_);
            names_[index_] = {
                prefix_ + "Button",prefix_ + "Text",prefix_ + "Background"};
        }
        return names_;
    }();
    for (std::size_t index_ = 0; index_ < HINT_ACTIONS.size(); ++index_)
    {
        const auto& names_ = HINT_NAMES[index_];
        const auto& combo_ = GetGuideBinding(HINT_ACTIONS[index_]);
        const float hintAlpha_ = combo_.empty() ? 0.0f : alpha_;
        const float row_ = static_cast<float>(visibleHintIndex_);
        const DirectX::XMFLOAT2 position_ = keyboard_ ? DirectX::XMFLOAT2{-33,-212.0f + row_ * 46.0f} :
            DirectX::XMFLOAT2{170,-76.0f + row_ * 52.0f};
        if (!combo_.empty())
        {
            ++visibleHintIndex_;
        }
        auto& cache_ = guideDisplayCache[index_];
        cache_.hintFlash = hintAlpha_ > 0.0f && keys_.ActionPressedIn(HINT_ACTIONS[index_]) ? BUTTON_FLASH_DURATION :
            (std::max)(0.0f,cache_.hintFlash - deltaTime_);
        const float glow_ = cache_.hintFlash / BUTTON_FLASH_DURATION;
        const auto& fallback_ = PresentBinding(names_.button,combo_,hintAlpha_,position_,36.0f,true,1.0f + 0.36f * glow_);
        if (!cache_.hintInitialized)
        {
            SetText(names_.text,combo_.empty() ? std::string{} : fallback_ + hintLabels_[index_]);
            cache_.hintInitialized = true;
        }
        SetGuideLabel(names_.text,{position_.x + (keyboard_ ? 98.0f : 82.0f),position_.y},{keyboard_ ? 150.0f : 118.0f,36},false,hintAlpha_);
        SetGuideBand(names_.background,{position_.x - 18.0f,position_.y},keyboard_ ? 233.0f : 164.0f,false,hintAlpha_);
    }

    if (gameMenu.expired())
    {
        if (const auto menuObject_ = GetManager().Find("GameMenu"))
        {
            gameMenu = menuObject_->GetComponent<GameMenuComponent>();
        }
    }
    float menuAlpha_ = 0.0f;
    if (const auto menu_ = gameMenu.lock(); menu_ && menu_->IsEnabled())
    {
        const auto& toggleAction_ = menu_->GetToggleInputAction();
        const auto& combo_ = GetGuideBinding(toggleAction_);
        menuAlpha_ = combo_.empty() ? 0.0f : hudAlpha * guideDeviceAlpha;
        const auto& fallback_ = PresentBinding("HudGuideMenuButton",combo_,menuAlpha_,{-154,-38},36.0f,true);
        if (menuAction != toggleAction_)
        {
            SetText("HudGuideMenuText",fallback_ + "メニュー");
            menuAction = toggleAction_;
        }
        SetGuideLayout("HudGuideMenuText",{-77,-38},{106,30});
    }
    if (menuAlpha_ <= 0.0f)
    {
        SetAlpha("HudGuideMenuButton",0.0f);
    }
    SetAlpha("HudGuideMenuText",menuAlpha_);
    bool guard_ = false;
    bool justGuard_ = false;
    bool justDodge_ = false;
    if (blackboard_)
    {
        blackboard_->GetBool(PlayerBlackboardCategory::PLAYER,PlayerBlackboardKey::IS_GUARD,guard_);
        blackboard_->GetBool(PlayerBlackboardCategory::PLAYER,PlayerBlackboardKey::JUST_GUARD_COUNTER_TAG,justGuard_);
        blackboard_->GetBool(PlayerBlackboardCategory::PLAYER,PlayerBlackboardKey::DODGED_COUNTER_TAG,justDodge_);
    }

    const bool showFollowUps_ = !controlLocked_ && !dead_ && alpha_ > 0.0f;
    const auto bufferedAction_ = showFollowUps_ ? player_->GetBufferedAction() : PLAYER_ACTION::NONE;
    constexpr float ROW_SPACING = 64.0f;
    constexpr float BUTTON_X = 128.0f;
    constexpr float BUTTON_SIZE = 42.0f;
    float starAlpha_ = 0.0f;
    std::size_t visibleFollowUpIndex_ = 0;
    for (const bool rush_ : { true, false })
    {
        const std::string prefix_ = rush_ ? "HudGuideFollowUpRush" : "HudGuideFollowUpCounter";
        const auto& inputAction_ = rush_ ? ACTIONS[1] : ACTIONS[0];
        const auto followUp_ = rush_ ? PLAYER_ACTION::JUST_DODGE_RUSH : PLAYER_ACTION::COUNTER_ATTACK;
        const auto& combo_ = GetGuideBinding(inputAction_);
        const bool active_ = currentAction_ == followUp_;
        const bool queued_ = bufferedAction_ == followUp_;
        const bool inputConsumed_ = showFollowUps_ &&
            PlayerInputResolver::IsActionConsumed(keys_, player_->GetSkillInputBindings(), inputAction_);
        const bool hasSuccessTag_ = rush_ ? justDodge_ && !justGuard_ : justDodge_ || justGuard_;
        // 派生を先行入力した時点で成功Tagが消えるため、予約中と攻撃中も対応する案内を表示する。
        const bool available_ = showFollowUps_ && !combo_.empty() &&
            (active_ || queued_ || (hasSuccessTag_ && !inputConsumed_ && player_->CanDisplayActionReady(followUp_)));
        if (!available_)
        {
            SetAlpha(prefix_ + "Background", 0.0f);
            SetAlpha(prefix_ + "Button", 0.0f);
            SetAlpha(prefix_ + "Text", 0.0f);
            continue;
        }

        const float y_ = (keyboard_ ? -110.0f : -250.0f) + static_cast<float>(visibleFollowUpIndex_++) * ROW_SPACING;
        const float offsetX_ = keyboard_ ? -570.0f : -720.0f;
        SetGuideLayout(prefix_ + "Background", { 266.0f + offsetX_, y_ }, { 348.0f, 54.0f });
        SetGuideLayout(prefix_ + "Text", { 299.0f + offsetX_, y_ }, { 260.0f, 32.0f });
        const auto& fallback_ = PresentBinding(prefix_ + "Button", combo_,
            combo_.size() == 1 ? alpha_ : 0.0f, { BUTTON_X + offsetX_, y_ }, BUTTON_SIZE);
        const bool repeatRush_ = rush_ && active_ && player_->HasNextRushCombo();
        const char* label_ = repeatRush_ ? "連打で追撃" : rush_ ? "ラッシュ" : "カウンター";
        if (keyboard_ && combo_.size() == 1 && combo_.front().code == (rush_ ? VK_LBUTTON : VK_RBUTTON))
        {
            if (repeatRush_)
            {
                label_ = "左クリック連打で追撃";
            }
            else if (!active_ && !queued_)
            {
                label_ = rush_ ? "左クリックでラッシュ" : "右クリックでカウンター";
            }
            SetText(prefix_ + "Text", label_);
        }
        else
        {
            SetText(prefix_ + "Text", fallback_ + label_);
        }
        SetAlpha(prefix_ + "Background", alpha_);
        SetAlpha(prefix_ + "Text", alpha_);

        if (repeatRush_ && !inputConsumed_ && fallback_.empty())
        {
            SetGuideLayout("HudGuideFollowUpRushStar", { BUTTON_X + offsetX_, y_ }, { BUTTON_SIZE, BUTTON_SIZE });
            starAlpha_ = alpha_;
        }
    }

    if (auto* star_ = FindElement("HudGuideFollowUpRushStar"))
    {
        const auto sprite_ = star_->sprite.lock();
        const bool showStar_ = starAlpha_ > 0.001f;
        if (sprite_ && sprite_->IsVisible() != showStar_)
        {
            if (const auto object_ = star_->object.lock())
            {
                if (const auto motion_ = object_->GetComponent<UIMotionComponent>())
                {
                    if (showStar_)
                    {
                        motion_->Play();
                    }
                    else
                    {
                        motion_->Stop();
                    }
                }
            }
        }
        ApplyElement(*star_, starAlpha_);
    }

    const auto hurtbox_ = owner_ ? owner_->GetComponent<HurtBox>() : nullptr;
    SetAlpha("HudStatusGuard",hudAlpha * (guard_ ? 1.0f : 0.0f));
    SetAlpha("HudStatusJustGuard",hudAlpha * (justGuard_ ? 1.0f : 0.0f));
    SetAlpha("HudStatusInvincible",hudAlpha * (hurtbox_ && hurtbox_->IsInvincible() ? 1.0f : 0.0f));
}

// 表情表示は戦闘状態を読むだけに留め、TriggerやCounterTagを消費しない。
void BattleHudComponent::UpdatePortrait(const std::shared_ptr<PlayerControllerComponent>& player_, float deltaTime_)
{
    BS_PROFILE_SCOPE("BattleHudComponent::UpdatePortrait");
    const auto element_ = FindElement("PlayerFaceIcon");
    const auto face_ = element_ ? element_->object.lock() : nullptr;
    const auto sheet_ = face_ ? face_->GetComponent<UISpriteSheetComponent>() : nullptr;
    if (!sheet_)
    {
        return;
    }
    const auto owner_ = player_ ? player_->GetGameObject() : nullptr;
    const auto health_ = owner_ ? owner_->GetComponent<HealthComponent>() : nullptr;
    if (!owner_ || !health_ || !std::isfinite(health_->GetCurrentHealth()))
    {
        sheet_->ClearRuntimeCell();
        portraitPlayer.reset();
        portraitHealth.reset();
        portraitPreviousHealth = -1.0f;
        portraitHoldTime = 0.0f;
        return;
    }
    const bool changed_ = portraitPlayer.lock() != owner_ || portraitHealth.lock() != health_;
    const float healthValue_ = health_->GetCurrentHealth();
    if (changed_)
    {
        portraitPlayer = owner_;
        portraitHealth = health_;
        portraitPreviousHealth = healthValue_;
        portraitHoldTime = 0.0f;
        portraitJustGuard = portraitParried = false;
        portraitAttackInstance = portraitGuardInstance = portraitGuardHitGroup = 0;
    }
    portraitHoldTime = (std::max)(0.0f, portraitHoldTime - (std::max)(0.0f, deltaTime_));
    bool justGuard_ = false, counter_ = false, parried_ = false;
    int attackInstance_ = 0, guardInstance_ = 0, guardHitGroup_ = 0;
    bool guardSucceeded_ = false;
    const auto blackboard_ = owner_->GetComponent<BlackboardComponent>();
    if (blackboard_)
    {
        blackboard_->GetBool(PlayerBlackboardCategory::PLAYER, PlayerBlackboardKey::JUST_GUARD_COUNTER_TAG, justGuard_);
        blackboard_->GetBool(PlayerBlackboardCategory::PLAYER, PlayerBlackboardKey::COUNTER_TAG, counter_);
        blackboard_->GetBool("Guard", "JustGuardSucceeded", guardSucceeded_);
        blackboard_->GetInt("Guard", "AttackInstanceId", guardInstance_);
        blackboard_->GetInt("Guard", "HitGroupId", guardHitGroup_);
        blackboard_->GetBool("GuardReaction", "AttackJustGuarded", parried_);
        blackboard_->GetInt("GuardReaction", "AttackInstanceId", attackInstance_);
    }
    const bool guardEvent_ = guardSucceeded_ && (guardInstance_ != portraitGuardInstance || guardHitGroup_ != portraitGuardHitGroup);
    // ダメージを最優先の一時表情とし、同じ成功フラグを毎フレーム延長しない。
    if (healthValue_ < portraitPreviousHealth)
    {
        portraitTransient = 1;
        portraitHoldTime = portraitHoldDuration;
    }
    else if (parried_ && (!portraitParried || attackInstance_ != portraitAttackInstance))
        {
        portraitTransient = 2;
        portraitHoldTime = portraitHoldDuration;
    }
    else if (healthValue_ > portraitPreviousHealth || guardEvent_ || (justGuard_ && !portraitJustGuard))
        {
        portraitTransient = 3;
        portraitHoldTime = portraitHoldDuration;
    }
    portraitPreviousHealth = healthValue_;
    portraitJustGuard = justGuard_;
    portraitParried = parried_;
    portraitAttackInstance = attackInstance_;
    portraitGuardInstance = guardInstance_;
    portraitGuardHitGroup = guardHitGroup_;
    const auto action_ = player_->GetCurrentAction();
    const bool skill_ = action_ == PLAYER_ACTION::SKILL_A || action_ == PLAYER_ACTION::SKILL_B ||
        action_ == PLAYER_ACTION::SKILL_C || action_ == PLAYER_ACTION::SKILL_D;
    const auto definition_ = skill_ ? player_->GetSkillDefinition(action_) : nullptr;
    // 死亡・瀕死を基準に、一時反応、回復スキル、攻撃スキルと反撃待機の順で選ぶ。
    int expression_ = 0;
    if (health_->IsDead())
    {
        expression_ = 2;
    }
    else if (portraitHoldTime > 0.0f)
    {
        expression_ = portraitTransient;
    }
    else if (HealthRate(health_) <= portraitLowHealthRate)
    {
        expression_ = 2;
    }
    else if (definition_ && definition_->category == SkillCategory::HEAL)
    {
        expression_ = 3;
    }
    else if (skill_ || counter_ || action_ == PLAYER_ACTION::COUNTER_ATTACK)
    {
        expression_ = 4;
    }
    sheet_->SetRuntimeCell(portraitColumns[expression_]);
}

bool BattleHudComponent::UpdatesPlayerHealthBar(const UIProgressBarComponent* bar_) const
{
    const auto owner_ = gameObject.lock();
    return IsEnabled() && IsStarted() && ShouldLateUpdate() && !freezeHudInformation &&
        owner_ && !owner_->IsPendingDestroy() && healthBars[1].lock().get() == bar_;
}

void BattleHudComponent::LateUpdate(float deltaTime_)
{
    BS_PROFILE_SCOPE("BattleHudComponent::LateUpdate");
    BS_PROFILE_PLOT("HUD.InformationUpdatesEnabled",freezeHudInformation ? 0 : 1);
    // 情報転送の負荷を切り分けるため、既存のSpriteとTextを残して更新だけ停止する。
    if (freezeHudInformation)
    {
        return;
    }
    pulseTime += (std::max)(0.0f, deltaTime_);
    const auto mode_ = GetManager().GetGameModeManager();
    const auto sourceObject_ = GetManager().Find("UI");
    const auto sourceBoard_ = sourceObject_ ? sourceObject_->GetComponent<WidgetBoardComponent>() : nullptr;
    // 既存UI_Show/HideによるBoard抑制を受け取り、別Board上のHUDをフェードさせる。
    const bool sourceVisible_ = !sourceBoard_ || (sourceBoard_->IsEnabled() && sourceBoard_->IsVisible());
    const bool battleFinished_ = mode_ && mode_->GetCurrentBattlePhase() == static_cast<int>(BossBattlePhase::DEFEATED);
    const bool visible_ = requestedVisible && sourceVisible_ && !battleFinished_ &&
        !(hideDuringPresentation && mode_ && mode_->IsPresentationPlaying());
    hudAlpha = Approach(hudAlpha,visible_ ? 1.0f : 0.0f,deltaTime_,fadeDuration);
    UpdateHealth(deltaTime_,visible_);
    const auto playerObject_ = GetManager().Find("PlayerModel");
    const auto player_ = playerObject_ && !playerObject_->IsPendingDestroy() ? playerObject_->GetComponent<PlayerControllerComponent>() : nullptr;
    UpdateGuide(player_,std::exchange(guideDeltaTime,0.0f),visible_);
    UpdatePortrait(player_,deltaTime_);

    if (!visible_)
    {
        for (auto& popup_ : damagePopups)
        {
            popup_.elapsed = DAMAGE_POPUP_LIFETIME;
        }
        return;
    }

    const auto trainingDummy_ = GetManager().GetLoadedSceneName() == "TutorialScene"
        ? GetManager().Find("TrainingDummy") : nullptr;
    for (const auto& hit_ : GetManager().GetAttackSystem().GetFrameHitEvents())
    {
        const auto attacker_ = hit_.attacker.lock();
        const auto target_ = hit_.target.lock();
        if (!playerObject_ || !target_ || !target_->transform ||
            (attacker_ != playerObject_ && target_ != playerObject_))
        {
            continue;
        }
        // 練習人形はHPを持たないので、命中時の計算ダメージを表示する。
        const float damage_ = target_ == trainingDummy_ && !target_->GetComponent<HealthComponent>()
            ? hit_.damage : hit_.appliedHealthDamage;
        const bool barrierHit_ = hit_.barrierRemainingRate >= 0.0f;
        if (!barrierHit_ && (damage_ <= 0.0f || !std::isfinite(damage_)))
        {
            continue;
        }
        DamagePopupStyle style_ = DamagePopupStyle::NORMAL;
        if (barrierHit_)
        {
            style_ = DamagePopupStyle::BARRIER;
        }
        else if (target_ == playerObject_)
        {
            style_ = DamagePopupStyle::RECEIVED;
        }
        else if (hit_.hurtTag == "HEAD" || hit_.emphasizeDamagePopup)
        {
            style_ = DamagePopupStyle::EMPHASIZED;
        }
        auto position_ = hit_.hasHitContact ? hit_.hitPosition : target_->transform->GetWorldPosition();
        position_.y += hit_.hasHitContact ? 0.32f : 1.35f;
        AddDamagePopup(position_, damage_, style_, hit_.barrierRemainingRate);
    }
    for (const auto& guard_ : GetManager().GetJustGuardSystem().GetFrameJustGuardEvents())
    {
        if (guard_.barrierRemainingRate < 0.0f || !playerObject_ || guard_.defender.lock() != playerObject_)
        {
            continue;
        }
        if (const auto boss_ = guard_.attacker.lock(); boss_ && boss_->transform)
        {
            auto position_ = boss_->transform->GetWorldPosition();
            position_.y += 1.35f;
            AddDamagePopup(position_, 0.0f, DamagePopupStyle::BARRIER, guard_.barrierRemainingRate);
        }
    }
}

void BattleHudComponent::Update(float deltaTime_)
{
    if (freezeHudInformation)
    {
        return;
    }
    for (auto& popup_ : damagePopups)
    {
        if (popup_.particles && popup_.elapsed < DAMAGE_POPUP_LIFETIME)
        {
            popup_.particles->Update(deltaTime_);
        }
    }
}

void BattleHudComponent::UpdateUnscaled(float deltaTime_)
{
    if (freezeHudInformation)
    {
        return;
    }
    guideDeltaTime = (std::max)(0.0f,deltaTime_);
    for (auto& popup_ : damagePopups)
    {
        popup_.elapsed = (std::min)(DAMAGE_POPUP_LIFETIME, popup_.elapsed + guideDeltaTime);
        if (popup_.particles && popup_.elapsed < DAMAGE_POPUP_LIFETIME)
        {
            popup_.particles->UpdateUnscaled(guideDeltaTime);
        }
    }
}

std::shared_ptr<GameObject> BattleHudComponent::CreateDamageSprite(const char* name_)
{
    auto object_ = std::make_shared<GameObject>(name_);
    object_->SetManager(&GetManager());
    object_->SetNoSaveObject();
    object_->transform->gameObject = object_;
    object_->AddComponent<SpriteRenderer>()->Deserialize({{"SdrTexture", true}, {"LinearSampling", true}});
    const auto widget_ = object_->AddComponent<UIWidgetComponent>();
    widget_->Deserialize({{"InputEnabled", false}, {"RaycastTarget", false}});
    auto& rect_ = widget_->GetRectTransform();
    rect_.anchorMin = rect_.anchorMax = {0.0f, 0.0f};
    return object_;
}

void BattleHudComponent::AddDamagePopup(DirectX::XMFLOAT3 position_, float damage_, DamagePopupStyle style_, float barrierRemainingRate_)
{
    auto& popup_ = damagePopups[nextDamagePopup % damagePopups.size()];
    popup_.offsetX = (static_cast<float>(nextDamagePopup++ % 5) - 2.0f) * 13.0f;
    popup_.elapsed = 0.0f;
    const bool styleChanged_ = !popup_.label || popup_.style != style_;
    if (popup_.particles && style_ != DamagePopupStyle::EMPHASIZED)
    {
        popup_.particles->Stop();
    }
    const bool barrier_ = style_ == DamagePopupStyle::BARRIER;
    popup_.style = style_;
    popup_.worldPosition = position_;

    if (barrier_)
    {
        // 一撃ごとの耐久を残すため、数字を生成した時点でコマを決める。
        popup_.barrierCrackStage = barrierRemainingRate_ > 0.75f ? 0 :
            barrierRemainingRate_ > 0.50f ? 1 : barrierRemainingRate_ > 0.25f ? 2 : 3;
        if (!popup_.barrierLabel)
        {
            const auto object_ = CreateDamageSprite("BarrierDamagePopup");
            const auto sprite_ = object_->GetComponent<SpriteRenderer>();
            if (barrierPopupSource)
            {
                sprite_->SetTextureResource(barrierPopupSource->GetTexture(), barrierPopupSource->GetTexture2dDesc());
                popup_.barrierLabel = object_;
            }
            else if (sprite_->LoadTexture(GraphicsDeviceManager::Instance().GetDevice(),
                UIPresentationPresets::String(damageUIAsset.GetSettings(), "BarrierTexture", "Data/Texture/BarrierDamageDigits.png")))
            {
                barrierPopupSource = sprite_;
                popup_.barrierLabel = object_;
            }
        }
        if (popup_.barrierLabel)
        {
            const auto sprite_ = popup_.barrierLabel->GetComponent<SpriteRenderer>();
            const auto textureSize_ = sprite_->GetTextureSize();
            sprite_->SetUVGridIndex(popup_.barrierCrackStage, BARRIER_CRACK_STAGE_COUNT,
                {textureSize_.x / BARRIER_CRACK_STAGE_COUNT, textureSize_.y});
            return;
        }
    }

    const auto& asset_ = damageUIAsset.GetSettings();
    if (!popup_.label)
    {
        popup_.label = CreateDamageSprite("DamagePopup");
        const auto text_ = popup_.label->AddComponent<UITextComponent>(false);
        try
        {
            const auto entry_ = asset_.find("Text");
            if (entry_ != asset_.end() && entry_->is_object())
            {
                text_->Deserialize(*entry_);
            }
        }
        catch (const nlohmann::json::exception&)
        {
            text_->Deserialize({{"FontPath", "Data/Font/NotoSansJP-Regular.otf"}, {"FontSize", 24.0f},
                {"FontStrokeWidth", 0.8f}, {"Padding", 7.0f}, {"Color", {1.0f, 1.0f, 1.0f, 1.0f}},
                {"MaxWidth", 0.0f}, {"AutoSizeWidget", false}});
        }
        // HUDの時計で直接サンプルし、共通のUIEffect Actionは登録しない。
        popup_.label->AddComponent<UIVisualEffectComponent>(false)->SetStarted(true);
    }

    const auto effect_ = popup_.label->GetComponent<UIVisualEffectComponent>();
    if (styleChanged_)
    {
        constexpr std::array<const char*, 4> STYLE_NAMES{"Normal", "Emphasized", "Received", "Barrier"};
        const auto styles_ = asset_.find("DamageStyles");
        const auto styleName_ = STYLE_NAMES[static_cast<std::size_t>(style_)];
        const auto styleSettings_ = styles_ != asset_.end() && styles_->is_object()
            ? styles_->value(styleName_, nlohmann::json{}) : nlohmann::json{};
        popup_.color = UIPresentationPresets::Color(styleSettings_, "Color", {1.0f, 0.91f, 0.54f, 1.0f});
        effect_->Deserialize(styleSettings_.is_object()
            ? styleSettings_.value("Effect", nlohmann::json::object()) : nlohmann::json::object());
    }
    effect_->Play();

    char damageText_[48]{};
    std::snprintf(damageText_, sizeof(damageText_), "%.0f", barrier_ ? 0.0f : (std::max)(1.0f, damage_));
    const auto text_ = popup_.label->GetComponent<UITextComponent>();
    text_->SetText(damageText_);
    text_->Update(0.0f);

    if (style_ == DamagePopupStyle::EMPHASIZED && !damageParticleAsset.GetSettings().empty())
    {
        if (!popup_.particles)
        {
            popup_.particles = popup_.label->AddComponent<UIParticleComponent>(false);
            popup_.particles->Deserialize({{"Settings", damageParticleAsset.GetSettings()}});
        }
        popup_.particles->Restart();
    }
}

void BattleHudComponent::SubmitDamagePopups(SpriteRenderSystem& sprites_, const CameraComponent& camera_)
{
    BS_PROFILE_SCOPE("BattleHudComponent::SubmitDamagePopups");
    if (!IsEnabled() || !IsStarted() || hudAlpha <= 0.001f ||
        std::none_of(damagePopups.begin(), damagePopups.end(), [](const DamagePopup& popup_)
        {
            return popup_.elapsed < DAMAGE_POPUP_LIFETIME;
        }))
    {
        return;
    }

    D3D11_VIEWPORT viewport_{};
    UINT viewportCount_ = 1;
    GraphicsDeviceManager::Instance().GetContext()->RSGetViewports(&viewportCount_, &viewport_);
    if (viewport_.Width <= 0.0f || viewport_.Height <= 0.0f)
    {
        return;
    }

    const auto viewProjection_ = camera_.GetViewProjection();
    const float screenScale_ = (std::min)(viewport_.Width / 1280.0f, viewport_.Height / 720.0f);
    const auto submit_ = [&](GameObject& object_, DirectX::XMFLOAT2 position_, DirectX::XMFLOAT2 size_,
        const DirectX::XMFLOAT4& color_, int zOrder_)
    {
        const auto sprite_ = object_.GetComponent<SpriteRenderer>();
        const auto widget_ = object_.GetComponent<UIWidgetComponent>();
        auto& rect_ = widget_->GetRectTransform();
        rect_.anchoredPosition = position_;
        rect_.sizeDelta = size_;
        widget_->MarkLayoutDirty();
        sprite_->SetRuntimeColor(color_);
        SpriteRenderSystem::SpriteRenderCommand command_;
        command_.sprite = sprite_;
        command_.widget = widget_.get();
        command_.boardLayer = 10;
        command_.widgetZOrder = zOrder_;
        sprites_.Submit(command_);
    };

    for (const auto& popup_ : damagePopups)
    {
        const bool barrier_ = popup_.style == DamagePopupStyle::BARRIER;
        const bool barrierSprite_ = barrier_ && popup_.barrierLabel;
        const auto& label_ = barrierSprite_ ? popup_.barrierLabel : popup_.label;
        if (!label_ || popup_.elapsed >= DAMAGE_POPUP_LIFETIME)
        {
            continue;
        }
        const auto& world_ = popup_.worldPosition;
        DirectX::XMFLOAT4 clip_{};
        DirectX::XMStoreFloat4(&clip_, DirectX::XMVector4Transform(
            DirectX::XMVectorSet(world_.x, world_.y, world_.z, 1.0f), viewProjection_));
        if (!(clip_.w > 0.0001f && clip_.z >= 0.0f && clip_.z <= clip_.w &&
            std::abs(clip_.x) <= clip_.w && std::abs(clip_.y) <= clip_.w))
        {
            continue;
        }

        const float progress_ = popup_.elapsed / DAMAGE_POPUP_LIFETIME;
        const float alpha_ = hudAlpha * std::clamp((1.0f - progress_) / 0.35f, 0.0f, 1.0f);
        const float pop_ = 1.0f - std::clamp(popup_.elapsed / 0.16f, 0.0f, 1.0f);
        const bool emphasized_ = popup_.style == DamagePopupStyle::EMPHASIZED;
        const float scale_ = screenScale_ * (emphasized_ ? 1.03f + pop_ * 0.30f : 0.83f + pop_ * 0.20f);
        const auto textureSize_ = label_->GetComponent<SpriteRenderer>()->GetTextureSize();
        const DirectX::XMFLOAT2 labelSize_ = barrierSprite_
            ? DirectX::XMFLOAT2{40.0f * scale_, 40.0f * scale_}
            : DirectX::XMFLOAT2{textureSize_.x * scale_, textureSize_.y * scale_};
        const float marginX_ = (std::min)(labelSize_.x, viewport_.Width) * 0.5f;
        const float marginY_ = (std::min)(labelSize_.y, viewport_.Height) * 0.5f;
        const float crackShake_ = barrierSprite_ && popup_.barrierCrackStage >= 2
            ? std::sin(popup_.elapsed * 85.0f) * pop_ * static_cast<float>(popup_.barrierCrackStage) : 0.0f;
        const DirectX::XMFLOAT2 position_{
            std::clamp((1.0f + clip_.x / clip_.w) * viewport_.Width * 0.5f + (popup_.offsetX + crackShake_) * screenScale_,
                marginX_, viewport_.Width - marginX_),
            std::clamp((1.0f - clip_.y / clip_.w) * viewport_.Height * 0.5f - (15.0f + 52.0f * progress_) * screenScale_,
                marginY_, viewport_.Height - marginY_)
        };
        if (barrierSprite_)
        {
            submit_(*label_, position_, labelSize_, {1.0f, 1.0f, 1.0f, alpha_}, 62);
            continue;
        }

        label_->GetComponent<UIVisualEffectComponent>()->SetSampleTime(popup_.elapsed);
        auto fill_ = popup_.color;
        fill_.w *= alpha_;
        submit_(*label_, position_, labelSize_, fill_, 62);
        if (emphasized_ && popup_.particles)
        {
            SpriteRenderSystem::SpriteRenderCommand command_;
            command_.particle = popup_.particles;
            command_.widget = label_->GetComponent<UIWidgetComponent>().get();
            command_.boardLayer = 10;
            command_.widgetZOrder = popup_.particles->IsBehindWidget() ? 61 : 63;
            command_.particleScale = screenScale_;
            command_.particleOpacity = alpha_;
            sprites_.Submit(command_);
        }
    }
}

void BattleHudComponent::Gui()
{
    BS_PROFILE_SCOPE("BattleHudComponent::Gui");
    ImGui::Text(IM_U8("使用中の入力機器 %s"),InputIconAtlas::GetDeviceName(KeyConfig::Instance().GetActiveDevice()));
    ImGui::Text(IM_U8("コントローラー %s"),ControllerInput::Instance().IsConnected() ? ControllerInput::Instance().GetName().c_str() : "Disconnected");
    ImGui::Combo(IM_U8("コントローラーアイコンの種類###Controller Icon Type"),&controllerIconType,IM_U8("自動\0Xbox\0PlayStation\0"));
    ImGui::Combo(IM_U8("ガイドのプレビュー###Guide Preview"),&previewDevice,IM_U8("現在の入力機器\0キーボード・マウス\0Xbox\0PlayStation\0"));
    ImGui::Checkbox(IM_U8("スキルパレットをプレビュー###Preview Skill Palette"),&previewSkillPalette);
    ImGui::Text(IM_U8("表示中の入力機器 %s"),InputIconAtlas::GetDeviceName(guideDevice));
    inputAtlas.Initialize();
    inputAtlas.Gui(previewDevice > 0 ? static_cast<InputDisplayDevice>(previewDevice - 1) : guideDevice);
    ImGui::Checkbox(IM_U8("HUDを表示###HUD Visible"),&requestedVisible);
    ImGui::SliderFloat(IM_U8("低HPの表情へ切り替える割合###Portrait Low HP Rate"), &portraitLowHealthRate, 0.01f, 0.9f);
    ImGui::SliderFloat(IM_U8("表情を維持する時間###Portrait Reaction Hold"), &portraitHoldDuration, 0.1f, 2.0f);
    const char* PORTRAIT_LABELS[] = {
        IM_U8("通常の表情セル###Normal Cell"), IM_U8("被弾の表情セル###Damage Cell"),
        IM_U8("会心・弾かれ時の表情セル###Critical / Parried Cell"),
        IM_U8("回復・ジャストガードの表情セル###Heal / Just Guard Cell"),
        IM_U8("スキル・カウンターの表情セル###Skill / Counter Cell")
    };
    for (std::size_t index_ = 0; index_ < portraitColumns.size(); ++index_)
    {
        if (ImGui::InputInt(PORTRAIT_LABELS[index_], &portraitColumns[index_]))
        {
            portraitColumns[index_] = std::clamp(portraitColumns[index_], 0, 255);
        }
    }
    ImGui::Checkbox(IM_U8("HUDの情報更新を停止###Freeze HUD Information (keep drawing)"),&freezeHudInformation);
    ImGui::Checkbox(IM_U8("演出中は非表示###Hide During Presentation"),&hideDuringPresentation);
    ImGui::DragFloat2(IM_U8("ボスHPの位置###Boss Position"),&bossPosition.x,1.0f);
    ImGui::DragFloat(IM_U8("ボスHPの拡大率###Boss Scale"),&bossScale,0.01f,0.25f,2.0f);
    ImGui::DragFloat(IM_U8("ボスHPバーの幅###Boss Width"),&bossWidth,1.0f,100.0f,1200.0f);
    ImGui::DragFloat(IM_U8("ボスHPバーの高さ###Boss Height"),&bossHeight,0.5f,4.0f,24.0f);
    ImGui::DragFloat2(IM_U8("プレイヤーHUDの位置###Player Position"),&playerPosition.x,1.0f);
    ImGui::DragFloat(IM_U8("プレイヤーHUDの拡大率###Player Scale"),&playerScale,0.01f,0.25f,2.0f);
    ImGui::DragFloat2(IM_U8("操作ガイドの位置###Guide Position"),&guidePosition.x,1.0f);
    ImGui::DragFloat(IM_U8("操作ガイドの拡大率###Guide Scale"),&guideScale,0.01f,0.25f,1.5f);
    ImGui::SliderFloat(IM_U8("操作ガイドの不透明度###Guide Opacity"),&guideOpacity,0.0f,1.0f);
    ImGui::DragFloat(IM_U8("スキルアイコンの拡大率###Skill Icon Scale"),&iconScale,0.01f,0.5f,1.15f,"%.2f",ImGuiSliderFlags_AlwaysClamp);
    ImGui::DragFloat(IM_U8("クールダウン文字の拡大率###Cooldown Text Scale"),&cooldownTextScale,0.01f,0.5f,1.5f);
    ImGui::DragFloat(IM_U8("ガイドラベルの拡大率###Guide Label Scale"),&labelScale,0.01f,0.5f,1.0f,"%.2f",ImGuiSliderFlags_AlwaysClamp);
    ImGui::DragFloat(IM_U8("HUDのフェード時間###HUD Fade Duration"),&fadeDuration,0.01f,0.01f,2.0f);
    ImGui::DragFloat(IM_U8("パレットのフェード時間###Palette Fade Duration"),&paletteFadeDuration,0.01f,0.01f,0.5f);
    auto uiAssetPath_ = damageUIAssetPath;
    if (AssetSlotGui::Draw("Damage UI Asset", AssetSlotType::JSON, uiAssetPath_, nullptr, "Data/UI"))
    {
        if (uiAssetPath_.empty())
        {
            uiAssetPath_ = DEFAULT_DAMAGE_UI_ASSET;
        }
        if (damageUIAsset.Load(uiAssetPath_, "UIAsset"))
        {
            damageUIAssetPath = uiAssetPath_;
            damagePopups = {};
            barrierPopupSource.reset();
        }
    }
    auto particlePath_ = damageParticleAssetPath;
    if (AssetSlotGui::Draw("Damage UI Particle Asset", AssetSlotType::JSON, particlePath_, nullptr, "Data/UI"))
    {
        if (particlePath_.empty())
        {
            particlePath_ = DEFAULT_DAMAGE_PARTICLE_ASSET;
        }
        if (damageParticleAsset.Load(particlePath_, "UIParticle"))
        {
            damageParticleAssetPath = particlePath_;
            damagePopups = {};
        }
    }
}

void BattleHudComponent::Serialize(nlohmann::json& json_) const
{
    BS_PROFILE_SCOPE("BattleHudComponent::Serialize");
    json_ = { {"BossPosition",{bossPosition.x,bossPosition.y}}, {"PlayerPosition",{playerPosition.x,playerPosition.y}},
        {"GuidePosition",{guidePosition.x,guidePosition.y}}, {"BossWidth",bossWidth}, {"BossHeight",bossHeight},
        {"BossScale",bossScale}, {"PlayerScale",playerScale}, {"GuideScale",guideScale}, {"GuideOpacity",guideOpacity},
        {"IconScale",iconScale}, {"CooldownTextScale",cooldownTextScale}, {"LabelScale",labelScale},
        {"ControllerIconType",controllerIconType}, {"FadeDuration",fadeDuration}, {"PaletteFadeDuration",paletteFadeDuration}, {"HideDuringPresentation",hideDuringPresentation} };
    json_["DamageUIAsset"] = damageUIAssetPath;
    json_["DamageParticleAsset"] = damageParticleAssetPath;
    json_["PortraitColumns"] = portraitColumns;
    json_["PortraitLowHealthRate"] = portraitLowHealthRate;
    json_["PortraitHoldDuration"] = portraitHoldDuration;
    json_["ElementLayouts"] = nlohmann::json::object();
    for (const auto& element_ : elements)
    {
        if (const auto object_ = element_.object.lock(); object_ && !object_->IsPendingDestroy())
        {
            json_["ElementLayouts"][object_->GetName()] = { element_.position.x,element_.position.y,element_.size.x,element_.size.y };
        }
    }
}

void BattleHudComponent::Deserialize(const nlohmann::json& json_)
{
    BS_PROFILE_SCOPE("BattleHudComponent::Deserialize");
    // 既存データに項目がない場合は宣言時の既定値を保つ。
    const auto readPosition_ = [&json_](const char* key_, DirectX::XMFLOAT2& position_)
    {
        if (json_.contains(key_) && json_[key_].is_array() && json_[key_].size() == 2)
        {
            position_ = { json_[key_][0].get<float>(),json_[key_][1].get<float>() };
        }
    };
    damageUIAssetPath = UIPresentationPresets::String(json_, "DamageUIAsset", DEFAULT_DAMAGE_UI_ASSET);
    damageParticleAssetPath = UIPresentationPresets::String(json_, "DamageParticleAsset", DEFAULT_DAMAGE_PARTICLE_ASSET);
    readPosition_("BossPosition",bossPosition);
    readPosition_("PlayerPosition",playerPosition);
    readPosition_("GuidePosition",guidePosition);
    bossWidth = std::clamp(json_.value("BossWidth",bossWidth),100.0f,1200.0f);
    bossHeight = std::clamp(json_.value("BossHeight",bossHeight),4.0f,24.0f);
    bossScale = std::clamp(json_.value("BossScale",bossScale),0.25f,2.0f);
    playerScale = std::clamp(json_.value("PlayerScale",playerScale),0.25f,2.0f);
    guideScale = std::clamp(json_.value("GuideScale",guideScale),0.25f,1.5f);
    guideOpacity = std::clamp(json_.value("GuideOpacity",guideOpacity),0.0f,1.0f);
    iconScale = std::clamp(json_.value("IconScale",iconScale),0.5f,1.15f);
    cooldownTextScale = std::clamp(json_.value("CooldownTextScale",cooldownTextScale),0.5f,1.5f);
    labelScale = std::clamp(json_.value("LabelScale",labelScale),0.5f,1.0f);
    fadeDuration = (std::max)(0.01f,json_.value("FadeDuration",fadeDuration));
    paletteFadeDuration = (std::max)(0.01f,json_.value("PaletteFadeDuration",paletteFadeDuration));
    controllerIconType = std::clamp(json_.value("ControllerIconType",0),0,2);
    hideDuringPresentation = json_.value("HideDuringPresentation",hideDuringPresentation);
    portraitLowHealthRate = std::clamp(json_.value("PortraitLowHealthRate", 0.25f), 0.01f, 0.9f);
    portraitHoldDuration = std::clamp(json_.value("PortraitHoldDuration", 0.8f), 0.1f, 2.0f);
    if (json_.contains("PortraitColumns") && json_["PortraitColumns"].is_array() && json_["PortraitColumns"].size() == portraitColumns.size())
    {
        for (std::size_t index_ = 0; index_ < portraitColumns.size(); ++index_)
        {
            if (json_["PortraitColumns"][index_].is_number_integer())
            {
                portraitColumns[index_] = std::clamp(json_["PortraitColumns"][index_].get<int>(), 0, 255);
            }
        }
    }
    savedLayouts = json_.value("ElementLayouts",nlohmann::json::object());
    if (!savedLayouts.is_object())
    {
        savedLayouts = nlohmann::json::object();
    }
}
