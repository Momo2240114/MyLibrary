#include "PrecompiledHeader.h"

#include "HitBox.h"

#include "Engine/GamePlay/Core/Component/BlackboardComponent.h"
#include "Engine/GamePlay/Core/Object/GameObject.h"
#include "Engine/GamePlay/Core/Object/GameObjectManager.h"
#include "Engine/Debug/TracyProfiler.h"
#include "Engine/Math/CollisionMath.h"

#include <algorithm>
#include <cmath>
#include "Engine/GamePlay/Transform/Transform.h"


HitBox::HitBox()
{
    // HitBoxは攻撃Action中の受付窓だけ有効にするColliderなので、生成時は無効にしておく。
    // 物理反応を持たないTriggerとして固定し、色は攻撃判定らしく赤系にする。
    enabled = false;
    EnforceHitBoxSettings();
    debugPrimitiveColor = { 1.0f, 0.2f, 0.2f, 1.0f };
}

const std::string& HitBox::GetName() const
{
    static std::string name = "HitBox";
    return name;
}

void HitBox::SetOwner(GameObject* owner_)
{
    // 武器や子ObjectにHitBoxが付いていても、攻撃者として扱うObjectを明示できるようにする。
    ownerObject = owner_;
}

void HitBox::SetAttackInstanceId(uint32_t attackInstanceId_)
{
    // 攻撃Actionが切り替わったら、過去にHitした対象履歴は別攻撃として扱うため消す。
    attackInstanceId = attackInstanceId_;
    templateWeaponMultiHit = false;
    ClearHitTargets();
}

void HitBox::SetHitGroupId(uint32_t hitGroupId_)
{
    hitGroupId = hitGroupId_;
}

void HitBox::SetDamage(float damage_)
{
    damage = damage_;
}

void HitBox::SetDamageRate(float damageRate_)
{
    damageRate = (std::max)(damageRate_, 0.0f);
}

void HitBox::SetFixedDamage(float fixedDamage_)
{
    fixedDamage = fixedDamage_;
}

void HitBox::SetDamageApplyType(DAMAGE_APPLY_TYPE damageApplyType_)
{
    damageApplyType = damageApplyType_;
}

void HitBox::SetDamageHitInterval(float damageHitInterval_)
{
    damageHitInterval = (std::max)(damageHitInterval_, 0.0f);
}

void HitBox::SetMaxHitCount(int maxHitCount_)
{
    maxHitCount = maxHitCount_;
}

void HitBox::SetImpactPower(float impactPower_)
{
    impactPower = (std::max)(impactPower_, 0.0f);
}

void HitBox::SetKnockBackPower(float knockBackPower_)
{
    knockBackPower = knockBackPower_;
}

bool HitBox::ShouldNotifyAttackerOnGuard() const
{
    // 近接攻撃だけ、Guardされた時に攻撃者側へ硬直/キャンセルなどの反応通知を返す。
    // ProjectileやRemoteは発生源と攻撃者が離れているため、攻撃者本人へ返さない。
    return attackSourceType == ATTACK_SOURCE_TYPE::MELEE;
}

void HitBox::SetAirLiftPower(float targetAirLiftPower_, float attackerAirLiftPower_)
{
    targetAirLiftPower = (std::max)(targetAirLiftPower_, 0.0f);
    attackerAirLiftPower = (std::max)(attackerAirLiftPower_, 0.0f);
}

void HitBox::SetHitEffectPath(const std::string& path_)
{
    // 外部のAttackTemplateなどから、Hit時に出すMeshVFXだけを差し替えるための簡易Setter。
    hitMeshVFXAssetPath = path_;
}

void HitBox::ClearHitTargets()
{
    // 同一activation中に既にHitした対象を忘れる。
    // 新しい攻撃IDやDebug操作で、対象へ再Hitさせたい時に呼ぶ。
    hitTargets.clear();
    activationTime = 0.0f;
}

void HitBox::SetAttackSector(float range_, float angle_, float halfHeight_, float minRange_)
{
    sectorRange = (std::max)(0.0f, range_);
    sectorMinRange = std::clamp(minRange_, 0.0f, sectorRange);
    sectorAngle = std::clamp(angle_, 0.1f, 360.0f);
    sectorHalfHeight = (std::max)(0.0f, halfHeight_);
}

void HitBox::SetAttackBox(float halfWidth_, float halfHeight_, float halfLength_)
{
    attackBoxHalfExtents = { (std::max)(0.0f, halfWidth_), (std::max)(0.0f, halfHeight_), (std::max)(0.0f, halfLength_) };
}

bool HitBox::IsWithinAttackSector(GameObject* target_) const
{
    if (sectorRange <= 0.0f && attackBoxHalfExtents.x <= 0.0f)
    {
        return true;
    }
    const auto owner_ = gameObject.lock();
    if (!owner_ || !owner_->transform || !target_ || !target_->transform)
    {
        return false;
    }
    const auto center_ = owner_->transform->GetWorldPosition();
    const auto position_ = target_->transform->GetWorldPosition();
    if (attackBoxHalfExtents.x > 0.0f)
    {
        // Guard、JustGuard、Dodgeも使用する共通判定で、帯の間の安全地帯を維持する。
        DirectX::XMFLOAT3 localPosition_{};
        DirectX::XMStoreFloat3(&localPosition_, DirectX::XMVector3TransformCoord(DirectX::XMLoadFloat3(&position_),
            DirectX::XMMatrixInverse(nullptr, owner_->transform->GetWorldMatrix())));
        return std::abs(localPosition_.x) <= attackBoxHalfExtents.x &&
            std::abs(localPosition_.y) <= attackBoxHalfExtents.y && std::abs(localPosition_.z) <= attackBoxHalfExtents.z;
    }
    const float dx_ = position_.x - center_.x;
    const float dz_ = position_.z - center_.z;
    const float distance_ = std::sqrt(dx_ * dx_ + dz_ * dz_);
    if (distance_ < sectorMinRange || distance_ > sectorRange || std::abs(position_.y - center_.y) > sectorHalfHeight)
    {
        return false;
    }
    if (sectorAngle >= 360.0f || distance_ < 0.0001f)
    {
        return true;
    }
    const float yaw_ = DirectX::XMConvertToRadians(owner_->transform->GetWorldRotation().y);
    const float dot_ = (dx_ * std::sin(yaw_) + dz_ * std::cos(yaw_)) / distance_;
    return dot_ >= std::cos(DirectX::XMConvertToRadians(sectorAngle * 0.5f));
}

bool HitBox::CanHit(GameObject* target_) const
{
    // ownerへの自爆判定と、同一Activation内の多重Hitをここで止める。
    // AttackSystem側のattackInstanceId履歴とあわせて、HitBox単体でも最低限の重複防止を持つ。
    if (target_ == nullptr || !IsWithinAttackSector(target_))
    {
        return false;
    }
    if (!canHitOwner && ownerObject == target_)
    {
        return false;
    }
    const auto iterator_ = hitTargets.find(target_);
    if (iterator_ == hitTargets.end())
    {
        return true;
    }
    if (!allowMultiHit || (maxHitCount > 0 && iterator_->second.count >= maxHitCount))
    {
        return false;
    }

    return !templateWeaponMultiHit || activationTime >= iterator_->second.nextHitTime;
}

void HitBox::RegisterHit(GameObject* target_)
{
    // Hit成立後に対象を記録し、allowMultiHitがfalseなら同じ受付窓で再Hitしないようにする。
    if (target_ != nullptr)
    {
        auto& hit_ = hitTargets[target_];
        ++hit_.count;
        if (templateWeaponMultiHit)
        {
            hit_.nextHitTime = activationTime + damageHitInterval;
        }
    }
}

std::shared_ptr<GameObject> HitBox::GetAttackOwner()
{
    // 明示Owner、CollisionOwner、HitBox自身のObjectの順で攻撃者を解決する。
    // 武器や子Colliderから発生したHitでも、親のPlayer/Enemyを攻撃者として扱えるようにする。
    if (ownerObject != nullptr)
    {
        return ownerObject->shared_from_this();
    }
    if (const std::shared_ptr<GameObject> collisionOwner_ = ResolveCollisionOwnerObject())
    {
        return collisionOwner_;
    }
    return GetGameObject();
}

void HitBox::Start()
{
    BS_PROFILE_SCOPE("HitBox::Start");

    // CapsuleColliderとして初期化し、ActionSequenceからHitBoxを開閉するActionを登録する。
    // Load直後は必ずDeactivateし、攻撃判定が出っぱなしになるのを防ぐ。
    CapsuleCollider::Start();
    RegisterActions();
    Deactivate();
}

void HitBox::Update(float deltaTime_)
{
    CapsuleCollider::Update(deltaTime_);
    if (templateWeaponMultiHit)
    {
        activationTime += (std::max)(0.0f,deltaTime_);
    }
}

void HitBox::Activate()
{
    BS_PROFILE_SCOPE("HitBox::Activate");

    // SequencerやActionから有効化される直前に、Blackboardで上書きされた攻撃値を反映する。
    // これにより同じHitBox Componentを使い回しつつ、AttackTemplateごとにDamage/VFX/SEを変えられる。
    ApplyBlackboardValues();
    if (ownerObject == nullptr)
    {
        // 明示OwnerがないHitBoxは、このActivateを1つの新しい攻撃としてAttackSystemからIDをもらう。
        // Action側でIDを先に設定している場合は、そのIDを使って多段Hitや複数HitBoxをまとめられる。
        const std::shared_ptr<GameObject> object_ = GetGameObject();
        if (object_)
        {
            SetAttackInstanceId(
                object_->GetManager().GetAttackSystem().CreateAttackInstance());
        }
    }
    ClearHitTargets();
    ++activationId;
    if (activationId == 0)
    {
        ++activationId;
    }
    // Trigger状態を消してから有効化し、前回受付窓の接触状態を引きずらないようにする。
    currentTriggers.clear();
    SetEnabled(true);
}

void HitBox::Deactivate()
{
    // 中断経路からの無効化では、未処理の途中姿勢も同時に破棄する。
    frameSweepSamples.clear();
    frameSweepOwner.reset();
    deactivateAfterFrameSweep = false;
    BS_PROFILE_SCOPE("HitBox::Deactivate");

    // 攻撃受付終了時はColliderを無効化し、Trigger状態とHit済み対象を破棄する。
    SetEnabled(false);
    currentTriggers.clear();
    ClearHitTargets();
}

// 判定窓を1フレームで通過しても、同じ攻撃IDのまま物理判定を一度通す。
void HitBox::AddFrameSweepSample(const Capsule& capsule_)
{
    if (frameSweepSamples.empty())
    {
        const auto owner_ = GetAttackOwner();
        frameSweepOwner = owner_;
        if (owner_ && owner_->transform)
        {
            frameSweepOwnerPosition = owner_->transform->GetWorldPosition();
        }
    }
    if (!IsEnabled())
    {
        deactivateAfterFrameSweep = true;
        ++activationId;
        if (activationId == 0)
        {
            ++activationId;
        }
        SetEnabled(true);
    }
    frameSweepSamples.push_back(capsule_);
}

// 窓内の姿勢と姿勢間を調べ、現在の終端姿勢だけによる当たり抜けを抑える。
CollisionManifold HitBox::CheckFrameSweep(const Capsule& other_, Capsule& contactCapsule_) const
{
    if (frameSweepSamples.empty())
    {
        return CollisionMath::CapsuleVsCapsule(contactCapsule_, other_);
    }
    BS_PROFILE_SCOPE("HitBox::CheckFrameSweep");
    DirectX::XMVECTOR displacement_ = DirectX::XMVectorZero();
    if (const auto owner_ = frameSweepOwner.lock(); owner_ && owner_->transform)
    {
        const auto position_ = owner_->transform->GetWorldPosition();
        displacement_ = DirectX::XMVectorSubtract(DirectX::XMLoadFloat3(&position_), DirectX::XMLoadFloat3(&frameSweepOwnerPosition));
    }
    for (std::size_t index_ = 0; index_ < frameSweepSamples.size(); ++index_)
    {
        const auto& current_ = frameSweepSamples[index_];
        const auto& previous_ = frameSweepSamples[index_ > 0 ? index_ - 1 : index_];
        const float travel_ = (std::max)(
            DirectX::XMVectorGetX(DirectX::XMVector3Length(DirectX::XMVectorSubtract(current_.p0, previous_.p0))),
            DirectX::XMVectorGetX(DirectX::XMVector3Length(DirectX::XMVectorSubtract(current_.p1, previous_.p1))));
        const int steps_ = std::clamp(static_cast<int>(std::ceil(travel_ / (std::max)(current_.radius * 0.5f, 0.01f))), 1, 32);
        for (int step_ = 0; step_ <= steps_; ++step_)
        {
            const float rate_ = static_cast<float>(step_) / steps_;
            Capsule sample_{};
            sample_.p0 = DirectX::XMVectorAdd(DirectX::XMVectorLerp(previous_.p0, current_.p0, rate_), displacement_);
            sample_.p1 = DirectX::XMVectorAdd(DirectX::XMVectorLerp(previous_.p1, current_.p1, rate_), displacement_);
            // 補間点間の隙間は半間隔の拡張で覆い、細い高速軌道を取りこぼさない。
            sample_.radius = (std::max)(previous_.radius, current_.radius) + travel_ / steps_ * 0.5f;
            const auto manifold_ = CollisionMath::CapsuleVsCapsule(sample_, other_);
            if (manifold_.isHit)
            {
                contactCapsule_ = sample_;
                return manifold_;
            }
        }
    }
    return {};
}

// フレームを越えて判定窓やサンプルを持ち越さず、通常の有効状態だけを残す。
void HitBox::FinishFrameSweep()
{
    frameSweepSamples.clear();
    frameSweepOwner.reset();
    if (deactivateAfterFrameSweep)
    {
        Deactivate();
    }
    deactivateAfterFrameSweep = false;
}

void HitBox::Gui()
{
    // 攻撃判定のDamage、HitStop、VFX、SE、CameraShake、Action名、Blackboard参照先をEditorで調整する。
    CapsuleCollider::Gui();
    ImGui::SeparatorText(IM_U8("攻撃設定###Attack"));
    ImGui::DragFloat(IM_U8("扇形の最大距離（0で無効）###Sector Range (0 = disabled)"), &sectorRange, 0.1f, 0.0f, 100.0f);
    sectorRange = (std::max)(0.0f, sectorRange);
    ImGui::DragFloat(IM_U8("扇形の最小距離###Sector Min Range"), &sectorMinRange, 0.1f, 0.0f, sectorRange);
    sectorMinRange = std::clamp(sectorMinRange, 0.0f, sectorRange);
    ImGui::DragFloat(IM_U8("扇形の角度###Sector Angle"), &sectorAngle, 0.5f, 0.1f, 360.0f);
    ImGui::DragFloat(IM_U8("扇形の半分の高さ###Sector Half Height"), &sectorHalfHeight, 0.1f, 0.0f, 10.0f);
    ImGui::DragFloat(IM_U8("旧形式のダメージ###Legacy Damage"), &damage, 0.1f, 0.0f, 99999.0f);
    ImGui::DragFloat(IM_U8("ダメージ倍率###Damage Rate"), &damageRate, 0.01f, 0.0f, 100.0f);
    ImGui::DragFloat(IM_U8("固定ダメージ###Fixed Damage"), &fixedDamage, 0.1f, -99999.0f, 99999.0f);
    const char* damageApplyTypeNames_[] = { IM_U8("単発ヒット"), IM_U8("多段ヒット"), IM_U8("持続ダメージ") };
    int damageApplyTypeIndex_ = static_cast<int>(damageApplyType);
    if (ImGui::Combo(
        IM_U8("ダメージの適用方式###Damage Apply Type"),
        &damageApplyTypeIndex_,
        damageApplyTypeNames_,
        IM_ARRAYSIZE(damageApplyTypeNames_)))
    {
        damageApplyType = static_cast<DAMAGE_APPLY_TYPE>(
            (std::clamp)(damageApplyTypeIndex_, 0, 2));
    }
    ImGui::DragFloat(IM_U8("再ヒット間隔###Damage Hit Interval"), &damageHitInterval, 0.01f, 0.0f, 99999.0f);
    ImGui::DragInt(IM_U8("最大ヒット数###Max Hit Count"), &maxHitCount, 1.0f, 0, 9999);
    ImGui::DragFloat(IM_U8("ヒットストップ時間###Hit Stop Duration"), &hitStopDuration, 0.001f, 0.0f, 10.0f, "%.3f s");
    ImGui::DragFloat(IM_U8("ヒットストップ中の速度倍率###Hit Stop Scale"), &hitStopScale, 0.01f, 0.0f, 1.0f, "%.2fx");
    ImGui::InputScalar(IM_U8("ヒットストップ対象レイヤー###Hit Stop Layer Mask"), ImGuiDataType_U32, &hitStopLayerMask);
    ImGui::InputScalar(IM_U8("攻撃インスタンスID###Attack Instance ID"), ImGuiDataType_U32, &attackInstanceId);
    ImGui::InputScalar(IM_U8("ヒットグループID###Hit Group ID"), ImGuiDataType_U32, &hitGroupId);
    ImGui::Checkbox(IM_U8("多段ヒットを許可###Allow Multi Hit"), &allowMultiHit);
    ImGui::Checkbox(IM_U8("攻撃の所有者にも当たる###Can Hit Owner"), &canHitOwner);
    ImGui::Checkbox(IM_U8("ガードを崩す###Guard Break"), &guardBreak);
    ImGui::Checkbox(IM_U8("ガード可能###Can Be Guarded"), &canBeGuarded);
    ImGui::Text(IM_U8("命中した対象数 %zu"), hitTargets.size());
    ImGui::Text(IM_U8("所有者 %s"), ownerObject ? ownerObject->GetName().c_str() : "(Self)");
    ImGui::DragFloat(IM_U8("衝撃値###Impact Power"), &impactPower, 0.1f, 0.0f, 99999.0f);
    ImGui::DragFloat(IM_U8("ノックバックの強さ###Knock Back Power"), &knockBackPower, 0.1f, 0.0f, 99999.0f);
    const char* attackSourceTypeNames_[] = { IM_U8("近接"), IM_U8("飛び道具"), IM_U8("遠隔") };
    int attackSourceTypeIndex_ = static_cast<int>(attackSourceType);
    if (ImGui::Combo(
        IM_U8("攻撃元の種類###Attack Source Type"),
        &attackSourceTypeIndex_,
        attackSourceTypeNames_,
        IM_ARRAYSIZE(attackSourceTypeNames_)))
    {
        attackSourceType = static_cast<ATTACK_SOURCE_TYPE>(
            (std::clamp)(attackSourceTypeIndex_, 0, 2));
    }
    ImGui::DragFloat(IM_U8("対象を打ち上げる力###Target Air Lift Power"), &targetAirLiftPower, 0.1f, 0.0f, 99999.0f);
    ImGui::DragFloat(IM_U8("攻撃者を浮かせる力###Attacker Air Lift Power"), &attackerAirLiftPower, 0.1f, 0.0f, 99999.0f);
    ImGui::Checkbox(IM_U8("有効化ごとに1回だけ命中###Hit Once Per Activation"), &hitOncePerActivation);
    ImGui::TextColored(
        enabled ? ImVec4(0.2f, 1.0f, 0.3f, 1.0f) : ImVec4(1.0f, 0.3f, 0.2f, 1.0f),
        enabled ? "HitBox: ACTIVE" : "HitBox: INACTIVE");
    if (ImGui::Button(IM_U8("攻撃判定を有効化（テスト）###Activate HitBox (Test)")))
    {
        Activate();
    }
    ImGui::SameLine();
    if (ImGui::Button(IM_U8("攻撃判定を無効化（テスト）###Deactivate HitBox (Test)")))
    {
        Deactivate();
    }
    char attackTagBuffer_[64];
    strncpy_s(attackTagBuffer_, attackTag.c_str(), sizeof(attackTagBuffer_));
    if (ImGui::InputText(IM_U8("攻撃タグ###Attack Tag"), attackTagBuffer_, sizeof(attackTagBuffer_)))
    {
        attackTag = attackTagBuffer_;
    }
    char justGuardedActionBuffer_[128];
    strncpy_s(justGuardedActionBuffer_, justGuardedActionName.c_str(), sizeof(justGuardedActionBuffer_));
    if (ImGui::InputText(IM_U8("ジャストガードされたときのアクション###Just Guarded Action"), justGuardedActionBuffer_, sizeof(justGuardedActionBuffer_)))
    {
        justGuardedActionName = justGuardedActionBuffer_;
    }

    ImGui::SeparatorText(IM_U8("命中パーティクル###Hit Particle"));
    char particleAssetBuffer_[256];
    strncpy_s(particleAssetBuffer_, hitParticleAssetPath.c_str(), sizeof(particleAssetBuffer_));
    if (ImGui::InputText(IM_U8("パーティクルアセット###Particle Asset"), particleAssetBuffer_, sizeof(particleAssetBuffer_)))
    {
        hitParticleAssetPath = particleAssetBuffer_;
    }
    char particleEmitterBuffer_[128];
    strncpy_s(particleEmitterBuffer_, hitParticleEmitterName.c_str(), sizeof(particleEmitterBuffer_));
    if (ImGui::InputText(IM_U8("パーティクルのエミッター###Particle Emitter"), particleEmitterBuffer_, sizeof(particleEmitterBuffer_)))
    {
        hitParticleEmitterName = particleEmitterBuffer_;
    }
    ImGui::DragFloat(IM_U8("パーティクルの寿命###Particle Life Time"), &hitParticleLifeTime, 0.01f, 0.0f, 30.0f);
    ImGui::DragFloat(IM_U8("パーティクルの法線方向オフセット###Particle Normal Offset"), &hitParticleNormalOffset, 0.01f, -10.0f, 10.0f);
    ImGui::Checkbox(IM_U8("衝突方向にパーティクルを向ける###Use Particle Impact Axis"), &hitParticleUseImpactAxis);
    ImGui::BeginDisabled(!hitParticleUseImpactAxis);
    ImGui::SliderFloat(IM_U8("攻撃者方向への補正率###Axis To Attacker Blend"), &hitParticleAxisToAttackerBlend, 0.0f, 1.0f);
    ImGui::EndDisabled();
    ImGui::Checkbox(IM_U8("パーティクルを対象へ引き寄せる###Use Particle Target Pull"), &hitParticleUseTargetAttraction);
    ImGui::BeginDisabled(!hitParticleUseTargetAttraction);
    ImGui::DragFloat(IM_U8("引き寄せの強さ###Target Pull Strength"), &hitParticleTargetAttractionStrength, 0.01f, -100.0f, 100.0f);
    ImGui::DragFloat(IM_U8("引き寄せの範囲###Target Pull Range"), &hitParticleTargetAttractionRange, 0.01f, 0.0f, 100.0f);
    ImGui::DragFloat(IM_U8("引き寄せの減衰###Target Pull Falloff"), &hitParticleTargetAttractionFalloff, 0.01f, 0.001f, 8.0f);
    ImGui::EndDisabled();

    ImGui::SeparatorText(IM_U8("命中メッシュVFX###Hit MeshVFX"));
    char meshVFXAssetBuffer_[256];
    strncpy_s(meshVFXAssetBuffer_, hitMeshVFXAssetPath.c_str(), sizeof(meshVFXAssetBuffer_));
    if (ImGui::InputText(IM_U8("メッシュVFXアセット###MeshVFX Asset"), meshVFXAssetBuffer_, sizeof(meshVFXAssetBuffer_)))
    {
        hitMeshVFXAssetPath = meshVFXAssetBuffer_;
    }
    ImGui::DragFloat(IM_U8("メッシュVFXの寿命###MeshVFX Life Time"), &hitMeshVFXLifeTime, 0.01f, 0.0f, 30.0f);
    ImGui::DragFloat(IM_U8("メッシュVFXの法線方向オフセット###MeshVFX Normal Offset"), &hitMeshVFXNormalOffset, 0.01f, -10.0f, 10.0f);
    char impactEffectAssetBuffer_[256];
    strncpy_s(impactEffectAssetBuffer_, hitImpactEffectAssetPath.c_str(), sizeof(impactEffectAssetBuffer_));
    if (ImGui::InputText(IM_U8("命中エフェクトアセット###Impact Effect Asset"), impactEffectAssetBuffer_, sizeof(impactEffectAssetBuffer_)))
    {
        hitImpactEffectAssetPath = impactEffectAssetBuffer_;
    }

    ImGui::SeparatorText(IM_U8("命中音###Hit Sound"));
    char hitSoundPathBuffer_[256];
    strncpy_s(hitSoundPathBuffer_, hitSoundPath.c_str(), sizeof(hitSoundPathBuffer_));
    if (ImGui::InputText(IM_U8("命中音のパス###Hit Sound Path"), hitSoundPathBuffer_, sizeof(hitSoundPathBuffer_)))
    {
        hitSoundPath = hitSoundPathBuffer_;
    }
    ImGui::DragFloat(IM_U8("命中音の音量###Hit Sound Volume"), &hitSoundVolume, 0.01f, 0.0f, 1.0f);
    ImGui::Checkbox(IM_U8("命中音をこもらせる###Hit Sound Muffled"), &hitSoundMuffled);
    ImGui::DragFloat(IM_U8("命中音のカットオフ###Hit Sound Cutoff"), &hitSoundMuffledCutoff, 10.0f, 10.0f, 22000.0f);

    ImGui::SeparatorText(IM_U8("カメラシェイク###Camera Shake"));
    ImGui::Checkbox(IM_U8("カメラシェイクを有効化###Camera Shake Enabled"), &cameraShakeEnabled);
    ImGui::DragFloat(IM_U8("被弾時の揺れ時間###Receive Duration"), &cameraShakeReceiveDuration, 0.01f, 0.0f, 5.0f);
    ImGui::DragFloat(IM_U8("被弾時の位置の揺れ###Receive Position Strength"), &cameraShakeReceivePositionStrength, 0.001f, 0.0f, 2.0f);
    ImGui::DragFloat(IM_U8("被弾時の回転の揺れ###Receive Rotation Strength"), &cameraShakeReceiveRotationStrength, 0.01f, 0.0f, 20.0f);
    ImGui::DragFloat(IM_U8("攻撃側の揺れ倍率###Attack Scale"), &cameraShakeAttackScale, 0.01f, 0.0f, 1.0f);
    ImGui::DragFloat(IM_U8("周波数###Frequency##CameraShake"), &cameraShakeFrequency, 0.1f, 0.0f, 120.0f);
    ImGui::DragInt(IM_U8("優先度###Priority##CameraShake"), &cameraShakePriority);

    ImGui::SeparatorText(IM_U8("アクション###Actions"));
    char actionPrefixBuffer_[64];
    strncpy_s(actionPrefixBuffer_, actionPrefix.c_str(), sizeof(actionPrefixBuffer_));
    if (ImGui::InputText(IM_U8("アクション名の接頭辞###Action Prefix"), actionPrefixBuffer_, sizeof(actionPrefixBuffer_)))
    {
        actionPrefix = actionPrefixBuffer_;
    }
    ImGui::Text(IM_U8("接頭辞が空欄の場合はオブジェクト名を使います。"));
    ImGui::Text(IM_U8("有効化アクション %s"), activateActionName.c_str());
    ImGui::Text(IM_U8("無効化アクション %s"), deactivateActionName.c_str());
    ImGui::SeparatorText(IM_U8("実際に使われるアクション名###Resolved Action Names"));
    ImGui::Text(IM_U8("有効化 %s"), GetActivateActionName().c_str());
    ImGui::Text(IM_U8("無効化 %s"), GetDeactivateActionName().c_str());
    if (ImGui::Button(IM_U8("攻撃判定のアクションを登録###Register HitBox Actions")))
    {
        RegisterActions();
    }

    ImGui::SeparatorText(IM_U8("ブラックボード入力###Blackboard Input"));
    char categoryBuffer_[64];
    strncpy_s(categoryBuffer_, blackboardCategory.c_str(), sizeof(categoryBuffer_));
    if (ImGui::InputText(IM_U8("カテゴリ###Category"), categoryBuffer_, sizeof(categoryBuffer_)))
    {
        blackboardCategory = categoryBuffer_;
    }
    char damageKeyBuffer_[64];
    strncpy_s(damageKeyBuffer_, damageKey.c_str(), sizeof(damageKeyBuffer_));
    if (ImGui::InputText(IM_U8("ダメージのキー###Damage Key"), damageKeyBuffer_, sizeof(damageKeyBuffer_)))
    {
        damageKey = damageKeyBuffer_;
    }
    char damageRateKeyBuffer_[64];
    strncpy_s(damageRateKeyBuffer_, damageRateKey.c_str(), sizeof(damageRateKeyBuffer_));
    if (ImGui::InputText(IM_U8("ダメージ倍率のキー###Damage Rate Key"), damageRateKeyBuffer_, sizeof(damageRateKeyBuffer_)))
    {
        damageRateKey = damageRateKeyBuffer_;
    }
    char fixedDamageKeyBuffer_[64];
    strncpy_s(fixedDamageKeyBuffer_, fixedDamageKey.c_str(), sizeof(fixedDamageKeyBuffer_));
    if (ImGui::InputText(IM_U8("固定ダメージのキー###Fixed Damage Key"), fixedDamageKeyBuffer_, sizeof(fixedDamageKeyBuffer_)))
    {
        fixedDamageKey = fixedDamageKeyBuffer_;
    }
    char hitStopKeyBuffer_[64];
    strncpy_s(hitStopKeyBuffer_, hitStopDurationKey.c_str(), sizeof(hitStopKeyBuffer_));
    if (ImGui::InputText(IM_U8("ヒットストップ時間のキー###Hit Stop Duration Key"), hitStopKeyBuffer_, sizeof(hitStopKeyBuffer_)))
    {
        hitStopDurationKey = hitStopKeyBuffer_;
    }
    char knockBackKeyBuffer_[64];
    strncpy_s(knockBackKeyBuffer_, knockBackPowerKey.c_str(), sizeof(knockBackKeyBuffer_));
    if (ImGui::InputText(IM_U8("ノックバックのキー###Knock Back Key"), knockBackKeyBuffer_, sizeof(knockBackKeyBuffer_)))
    {
        knockBackPowerKey = knockBackKeyBuffer_;
    }
    char hitSoundKeyBuffer_[64];
    strncpy_s(hitSoundKeyBuffer_, hitSoundPathKey.c_str(), sizeof(hitSoundKeyBuffer_));
    if (ImGui::InputText(IM_U8("命中音パスのキー###Hit Sound Path Key"), hitSoundKeyBuffer_, sizeof(hitSoundKeyBuffer_)))
    {
        hitSoundPathKey = hitSoundKeyBuffer_;
    }
}

void HitBox::Serialize(nlohmann::json& j_) const
{
    // Capsule形状に加えて、攻撃結果、演出、Action名、Blackboard参照Keyを保存する。
    // activationIdやHit済み対象などFrame中の履歴は保存しない。
    CapsuleCollider::Serialize(j_);
    j_["Damage"] = damage;
    j_["DamageRate"] = damageRate;
    j_["AttackPowerScale"] = attackPowerScale;
    j_["FixedDamage"] = fixedDamage;
    j_["DamageApplyType"] = static_cast<int>(damageApplyType);
    j_["DamageHitInterval"] = damageHitInterval;
    j_["MaxHitCount"] = maxHitCount;
    j_["HitStopDuration"] = hitStopDuration;
    j_["HitStopScale"] = hitStopScale;
    j_["HitStopLayerMask"] = hitStopLayerMask;
    j_["AttackInstanceId"] = attackInstanceId;
    j_["HitGroupId"] = hitGroupId;
    j_["AllowMultiHit"] = allowMultiHit;
    j_["SectorRange"] = sectorRange;
    if (sectorMinRange > 0.0f)
    {
        j_["SectorMinRange"] = sectorMinRange;
    }
    j_["SectorAngle"] = sectorAngle;
    j_["SectorHalfHeight"] = sectorHalfHeight;
    j_["CanHitOwner"] = canHitOwner;
    j_["GuardBreak"] = guardBreak;
    j_["CanBeGuarded"] = canBeGuarded;
    j_["TeamId"] = teamId;
    j_["SourceAction"] = sourceAction;
    j_["JustGuardedActionName"] = justGuardedActionName;
    j_["ImpactPower"] = impactPower;
    j_["KnockBackPower"] = knockBackPower;
    j_["AttackSourceType"] = static_cast<int>(attackSourceType);
    j_["TargetAirLiftPower"] = targetAirLiftPower;
    j_["AttackerAirLiftPower"] = attackerAirLiftPower;
    j_["HitOncePerActivation"] = hitOncePerActivation;
    j_["AttackTag"] = attackTag;
    j_["HitParticleAssetPath"] = hitParticleAssetPath;
    j_["HitParticleEmitterName"] = hitParticleEmitterName;
    j_["HitParticleLifeTime"] = hitParticleLifeTime;
    j_["HitParticleNormalOffset"] = hitParticleNormalOffset;
    j_["HitParticleUseImpactAxis"] = hitParticleUseImpactAxis;
    j_["HitParticleAxisToAttackerBlend"] = hitParticleAxisToAttackerBlend;
    j_["HitParticleUseTargetAttraction"] = hitParticleUseTargetAttraction;
    j_["HitParticleTargetAttractionStrength"] = hitParticleTargetAttractionStrength;
    j_["HitParticleTargetAttractionRange"] = hitParticleTargetAttractionRange;
    j_["HitParticleTargetAttractionFalloff"] = hitParticleTargetAttractionFalloff;
    j_["HitMeshVFXAssetPath"] = hitMeshVFXAssetPath;
    j_["HitMeshVFXLifeTime"] = hitMeshVFXLifeTime;
    j_["HitMeshVFXNormalOffset"] = hitMeshVFXNormalOffset;
    j_["HitImpactEffectAssetPath"] = hitImpactEffectAssetPath;
    j_["HitSoundPath"] = hitSoundPath;
    j_["HitSoundVolume"] = hitSoundVolume;
    j_["HitSoundMuffled"] = hitSoundMuffled;
    j_["HitSoundMuffledCutoff"] = hitSoundMuffledCutoff;
    j_["Feedback"] = feedback;
    j_["CameraShakeEnabled"] = cameraShakeEnabled;
    j_["CameraShakeReceiveDuration"] = cameraShakeReceiveDuration;
    j_["CameraShakeReceivePositionStrength"] = cameraShakeReceivePositionStrength;
    j_["CameraShakeReceiveRotationStrength"] = cameraShakeReceiveRotationStrength;
    j_["CameraShakeAttackScale"] = cameraShakeAttackScale;
    j_["CameraShakeFrequency"] = cameraShakeFrequency;
    j_["CameraShakePriority"] = cameraShakePriority;
    j_["ActionPrefix"] = actionPrefix;
    j_["ActivateActionName"] = activateActionName;
    j_["DeactivateActionName"] = deactivateActionName;
    j_["BlackboardCategory"] = blackboardCategory;
    j_["DamageKey"] = damageKey;
    j_["DamageRateKey"] = damageRateKey;
    j_["FixedDamageKey"] = fixedDamageKey;
    j_["HitStopDurationKey"] = hitStopDurationKey;
    j_["KnockBackPowerKey"] = knockBackPowerKey;
    j_["HitSoundPathKey"] = hitSoundPathKey;
}

void HitBox::Deserialize(const nlohmann::json& j_)
{
    // 保存値を復元しつつ、古いKey名にもFallbackして既存Sceneデータを読めるようにする。
    // Runtime履歴ではなく設定値だけを復元し、最後にHitBox固定設定を再適用する。
    CapsuleCollider::Deserialize(j_);
    damage = j_.value("Damage", 1.0f);
    const bool legacyRate_ = !j_.contains("AttackPowerScale");
    attackPowerScale = (std::max)(legacyRate_ ? j_.value("DamageRate", damage / 100.0f) : j_.value("AttackPowerScale", 1.0f), 0.0f);
    damageRate = legacyRate_ ? 1.0f : (std::max)(j_.value("DamageRate", 1.0f), 0.0f);
    fixedDamage = j_.value("FixedDamage", 0.0f);
    damageApplyType = static_cast<DAMAGE_APPLY_TYPE>(
        (std::clamp)(j_.value("DamageApplyType", 0), 0, 2));
    damageHitInterval = (std::max)(j_.value("DamageHitInterval", 0.0f), 0.0f);
    maxHitCount = j_.value("MaxHitCount", 1);
    hitStopDuration = j_.value("HitStopDuration", j_.value("HitStopTime", 0.0f));
    hitStopScale = (std::clamp)(j_.value("HitStopScale", j_.value("HitStopDir", 0.0f)), 0.0f, 1.0f);
    hitStopLayerMask = j_.value("HitStopLayerMask", 3u);
    attackInstanceId = j_.value("AttackInstanceId", 0u);
    templateWeaponMultiHit = false;
    ClearHitTargets();
    hitGroupId = j_.value("HitGroupId", 0u);
    allowMultiHit = j_.value("AllowMultiHit", false);
    SetAttackSector(j_.value("SectorRange", 0.0f), j_.value("SectorAngle", 360.0f),
        j_.value("SectorHalfHeight", 1.0f), j_.value("SectorMinRange", 0.0f));
    canHitOwner = j_.value("CanHitOwner", false);
    guardBreak = j_.value("GuardBreak", false);
    canBeGuarded = j_.value("CanBeGuarded", true);
    teamId = j_.value("TeamId", 0);
    sourceAction = j_.value("SourceAction", std::string{});
    justGuardedActionName = j_.value("JustGuardedActionName", std::string{});
    impactPower = (std::max)(j_.value("ImpactPower", damage), 0.0f);
    knockBackPower = j_.value("KnockBackPower", 0.0f);
    attackSourceType = static_cast<ATTACK_SOURCE_TYPE>(
        (std::clamp)(j_.value("AttackSourceType", 0), 0, 2));
    targetAirLiftPower = (std::max)(j_.value("TargetAirLiftPower", 0.0f), 0.0f);
    attackerAirLiftPower = (std::max)(j_.value("AttackerAirLiftPower", 0.0f), 0.0f);
    hitOncePerActivation = j_.value("HitOncePerActivation", true);
    attackTag = j_.value("AttackTag", std::string("Attack"));
    hitParticleAssetPath = j_.value("HitParticleAssetPath", std::string{});
    hitParticleEmitterName = j_.value("HitParticleEmitterName", std::string{});
    hitParticleLifeTime = (std::max)(j_.value("HitParticleLifeTime", 1.0f), 0.0f);
    hitParticleNormalOffset = j_.value("HitParticleNormalOffset", 0.0f);
    hitParticleUseImpactAxis = j_.value("HitParticleUseImpactAxis", false);
    hitParticleAxisToAttackerBlend =
        (std::clamp)(j_.value("HitParticleAxisToAttackerBlend", 0.0f), 0.0f, 1.0f);
    hitParticleUseTargetAttraction = j_.value("HitParticleUseTargetAttraction", false);
    hitParticleTargetAttractionStrength = j_.value("HitParticleTargetAttractionStrength", 0.0f);
    hitParticleTargetAttractionRange =
        (std::max)(j_.value("HitParticleTargetAttractionRange", 0.0f), 0.0f);
    hitParticleTargetAttractionFalloff =
        (std::max)(j_.value("HitParticleTargetAttractionFalloff", 1.0f), 0.001f);
    hitMeshVFXAssetPath = j_.value("HitMeshVFXAssetPath", std::string{});
    hitMeshVFXLifeTime = (std::max)(j_.value("HitMeshVFXLifeTime", 1.0f), 0.0f);
    hitMeshVFXNormalOffset = j_.value("HitMeshVFXNormalOffset", 0.0f);
    hitImpactEffectAssetPath = j_.value("HitImpactEffectAssetPath", std::string{});
    hitSoundPath = j_.value("HitSoundPath", std::string{});
    hitSoundVolume = (std::max)(j_.value("HitSoundVolume", 1.0f), 0.0f);
    hitSoundMuffled = j_.value("HitSoundMuffled", false);
    hitSoundMuffledCutoff = (std::max)(j_.value("HitSoundMuffledCutoff", 1200.0f), 10.0f);
    feedback = j_.value("Feedback", AttackFeedbackSettings{});
    cameraShakeEnabled = j_.value("CameraShakeEnabled", true);
    cameraShakeReceiveDuration =
        (std::max)(j_.value("CameraShakeReceiveDuration", 0.12f), 0.0f);
    cameraShakeReceivePositionStrength =
        (std::max)(j_.value("CameraShakeReceivePositionStrength", 0.025f), 0.0f);
    cameraShakeReceiveRotationStrength =
        (std::max)(j_.value("CameraShakeReceiveRotationStrength", 0.18f), 0.0f);
    cameraShakeAttackScale =
        (std::clamp)(j_.value("CameraShakeAttackScale", 0.5f), 0.0f, 1.0f);
    cameraShakeFrequency =
        (std::max)(j_.value("CameraShakeFrequency", 24.0f), 0.0f);
    cameraShakePriority = j_.value("CameraShakePriority", 5);
    actionPrefix = j_.value("ActionPrefix", std::string("HitBox"));
    activateActionName = "EnableHitBox";
    deactivateActionName = "DisableHitBox";
    blackboardCategory = j_.value("BlackboardCategory", std::string("Attack"));
    damageKey = j_.value("DamageKey", std::string("Damage"));
    damageRateKey = j_.value("DamageRateKey", std::string("DamageRate"));
    fixedDamageKey = j_.value("FixedDamageKey", std::string("FixedDamage"));
    hitStopDurationKey = j_.value("HitStopDurationKey", std::string{});
    if (hitStopDurationKey.empty())
    {
        hitStopDurationKey = j_.value("HitStopTimeKey", std::string("HitStopDuration"));
        if (hitStopDurationKey == "HitStopTime")
        {
            hitStopDurationKey = "HitStopDuration";
        }
    }
    knockBackPowerKey = j_.value("KnockBackPowerKey", std::string("KnockBackPower"));
    hitSoundPathKey = j_.value("HitSoundPathKey", std::string("HitSoundPath"));
    EnforceHitBoxSettings();
}

std::string HitBox::GetActionPrefix() const
{
    // Prefix未指定ならOwner名を使い、複数ObjectのHitBox Action名が衝突しないようにする。
    if (!actionPrefix.empty())
    {
        return actionPrefix;
    }

    auto owner_ = gameObject;
    if (owner_.lock())
    {
        return owner_.lock()->GetName();
    }

    return "HitBox";
}

std::string HitBox::GetActivateActionName() const
{
    // Prefix付きの有効化Action名を作り、Animation/ActionSequenceからこのHitBoxを開けるようにする。
    const std::string prefix_ = GetActionPrefix();

    if (prefix_.empty())
    {
        return activateActionName;
    }

    return prefix_ + "_" + activateActionName;
}

std::string HitBox::GetDeactivateActionName() const
{
    // 有効化と同じPrefix規則で、攻撃受付終了用Action名を作る。
    const std::string prefix_ = GetActionPrefix();

    if (prefix_.empty())
    {
        return deactivateActionName;
    }

    return prefix_ + "_" + deactivateActionName;
}

void HitBox::ApplyBlackboardValues()
{
    BS_PROFILE_SCOPE("HitBox::ApplyBlackboardValues");

    // 攻撃Action実行時にBlackboardへ流された一時データを読み取り、HitBoxの現在値へ反映する。
    // ComponentのScene保存値は基礎値として残し、実際の攻撃ごとの差分はBlackboardから上書きする設計。
    std::shared_ptr<GameObject> owner_ = GetGameObject();
    std::shared_ptr<BlackboardComponent> blackboard_;

    // HitBoxが武器などの子Objectに付いていても、親側Blackboardの攻撃情報を拾えるように上へたどる。
    while (owner_ && owner_->transform)
    {
        blackboard_ = owner_->GetComponent<BlackboardComponent>();
        if (blackboard_)
        {
            break;
        }

        const std::shared_ptr<Transform> parentTransform_ = owner_->transform->parent.lock();
        if (!parentTransform_)
        {
            break;
        }
        const std::shared_ptr<GameObject> parentObject_ = parentTransform_->gameObject.lock();
        if (!parentObject_)
        {
            break;
        }
        owner_ = parentObject_;
    }
    if (!blackboard_)
    {
        return;
    }

    float value_ = 0.0f;
    int intValue_ = 0;
    if (attackDataBlackboardOverrideEnabled)
    {
        // ActionSequenceやAttackTemplateRuntimeが書いた一時値で、DamageやHitStopを上書きする。
        // Key名を設定で持たせているため、攻撃ごとにBlackboard構成が少し違っても使える。
        if (!damageKey.empty() && blackboard_->GetFloat(blackboardCategory, damageKey, value_))
        {
            damage = value_;
        }
        if (!damageRateKey.empty() && blackboard_->GetFloat(blackboardCategory, damageRateKey, value_))
        {
            damageRate = (std::max)(value_, 0.0f);
        }
        if (!fixedDamageKey.empty() && blackboard_->GetFloat(blackboardCategory, fixedDamageKey, value_))
        {
            fixedDamage = value_;
        }
        if (blackboard_->GetFloat(blackboardCategory, "DamageHitInterval", value_))
        {
            damageHitInterval = (std::max)(value_, 0.0f);
        }
        if (blackboard_->GetInt(blackboardCategory, "MaxHitCount", intValue_))
        {
            maxHitCount = intValue_;
        }
        if (!hitStopDurationKey.empty() && blackboard_->GetFloat(blackboardCategory, hitStopDurationKey, value_))
        {
            hitStopDuration = value_;
        }
        else if (blackboard_->GetFloat(blackboardCategory, "HitStopTime", value_))
        {
            hitStopDuration = value_;
        }
        if (blackboard_->GetFloat(blackboardCategory, "HitStopScale", value_) ||
            blackboard_->GetFloat(blackboardCategory, "HitStopDir", value_))
        {
            hitStopScale = (std::clamp)(value_, 0.0f, 1.0f);
        }
        if (blackboard_->GetInt(blackboardCategory, "HitStopLayerMask", intValue_))
        {
            hitStopLayerMask = static_cast<uint32_t>((std::max)(intValue_, 0));
        }
        if (blackboard_->GetInt(blackboardCategory, "AttackInstanceId", intValue_))
        {
            attackInstanceId = static_cast<uint32_t>((std::max)(intValue_, 0));
        }
        if (blackboard_->GetInt(blackboardCategory, "HitGroupId", intValue_))
        {
            hitGroupId = static_cast<uint32_t>((std::max)(intValue_, 0));
        }
        if (!knockBackPowerKey.empty() && blackboard_->GetFloat(blackboardCategory, knockBackPowerKey, value_))
        {
            knockBackPower = value_;
        }
        if (blackboard_->GetFloat(blackboardCategory, "ImpactPower", value_))
        {
            impactPower = (std::max)(value_, 0.0f);
        }
        if (blackboard_->GetFloat(blackboardCategory, "TargetAirLiftPower", value_))
        {
            targetAirLiftPower = (std::max)(value_, 0.0f);
        }
        if (blackboard_->GetFloat(blackboardCategory, "AttackerAirLiftPower", value_))
        {
            attackerAirLiftPower = (std::max)(value_, 0.0f);
        }
    }

    std::string stringValue_;
    // Hit演出もBlackboardで上書きできる。AttackTemplateからParticle/MeshVFX/SEを差し替えるための経路。
    if (hitEffectBlackboardOverrideEnabled &&
        blackboard_->GetString(blackboardCategory, "HitParticleAssetPath", stringValue_))
    {
        hitParticleAssetPath = stringValue_;
    }
    if (hitEffectBlackboardOverrideEnabled &&
        blackboard_->GetString(blackboardCategory, "HitParticleEmitterName", stringValue_))
    {
        hitParticleEmitterName = stringValue_;
    }
    if (hitEffectBlackboardOverrideEnabled &&
        blackboard_->GetString(blackboardCategory, "HitMeshVFXAssetPath", stringValue_))
    {
        hitMeshVFXAssetPath = stringValue_;
    }
    if (!hitSoundPathKey.empty() && blackboard_->GetString(blackboardCategory, hitSoundPathKey, stringValue_))
    {
        hitSoundPath = stringValue_;
    }
    if (hitEffectBlackboardOverrideEnabled &&
        blackboard_->GetFloat(blackboardCategory, "HitParticleLifeTime", value_))
    {
        hitParticleLifeTime = (std::max)(value_, 0.0f);
    }
    if (hitEffectBlackboardOverrideEnabled &&
        blackboard_->GetFloat(blackboardCategory, "HitParticleNormalOffset", value_))
    {
        hitParticleNormalOffset = value_;
    }
    if (hitEffectBlackboardOverrideEnabled &&
        blackboard_->GetFloat(blackboardCategory, "HitParticleAxisToAttackerBlend", value_))
    {
        hitParticleAxisToAttackerBlend = (std::clamp)(value_, 0.0f, 1.0f);
    }
    if (hitEffectBlackboardOverrideEnabled &&
        blackboard_->GetFloat(blackboardCategory, "HitParticleTargetAttractionStrength", value_))
    {
        hitParticleTargetAttractionStrength = value_;
    }
    if (hitEffectBlackboardOverrideEnabled &&
        blackboard_->GetFloat(blackboardCategory, "HitParticleTargetAttractionRange", value_))
    {
        hitParticleTargetAttractionRange = (std::max)(value_, 0.0f);
    }
    if (hitEffectBlackboardOverrideEnabled &&
        blackboard_->GetFloat(blackboardCategory, "HitParticleTargetAttractionFalloff", value_))
    {
        hitParticleTargetAttractionFalloff = (std::max)(value_, 0.001f);
    }
    if (hitEffectBlackboardOverrideEnabled &&
        blackboard_->GetFloat(blackboardCategory, "HitMeshVFXLifeTime", value_))
    {
        hitMeshVFXLifeTime = (std::max)(value_, 0.0f);
    }
    if (hitEffectBlackboardOverrideEnabled &&
        blackboard_->GetFloat(blackboardCategory, "HitMeshVFXNormalOffset", value_))
    {
        hitMeshVFXNormalOffset = value_;
    }
    if (blackboard_->GetFloat(blackboardCategory, "HitSoundVolume", value_))
    {
        hitSoundVolume = (std::max)(value_, 0.0f);
    }
    if (blackboard_->GetFloat(blackboardCategory, "HitSoundMuffledCutoff", value_))
    {
        hitSoundMuffledCutoff = (std::max)(value_, 10.0f);
    }
    bool boolValue_ = false;
    if (blackboard_->GetBool(blackboardCategory, "HitSoundMuffled", boolValue_))
    {
        hitSoundMuffled = boolValue_;
    }
    if (hitEffectBlackboardOverrideEnabled &&
        blackboard_->GetBool(blackboardCategory, "HitParticleUseImpactAxis", boolValue_))
    {
        hitParticleUseImpactAxis = boolValue_;
    }
    if (hitEffectBlackboardOverrideEnabled &&
        blackboard_->GetBool(blackboardCategory, "HitParticleUseTargetAttraction", boolValue_))
    {
        hitParticleUseTargetAttraction = boolValue_;
    }
}

void HitBox::RegisterActions()
{
    BS_PROFILE_SCOPE("HitBox::RegisterActions");

    const std::shared_ptr<GameObject> owner_ = GetGameObject();
    if (!owner_)
    {
        return;
    }

    // Animation Sequencerから名前でHitBoxをON/OFFできるよう、Local Actionとして公開する。
    // lambdaはweak_ptr経由にし、Object削除後にActionが呼ばれても安全に抜けるようにする。
    std::weak_ptr<HitBox> weakHitBox_;
    for (const std::shared_ptr<Component>& component_ : owner_->colliderComponents)
    {
        const std::shared_ptr<HitBox> hitBox_ = std::dynamic_pointer_cast<HitBox>(component_);
        if (hitBox_.get() == this)
        {
            weakHitBox_ = hitBox_;
            break;
        }
    }

    const std::string activateName_ = GetActivateActionName();
    const std::string deactivateName_ = GetDeactivateActionName();

    if (!activateName_.empty())
    {
        owner_->RegisterAction("Combat", activateName_, [weakHitBox_]()
            {
                if (const std::shared_ptr<HitBox> hitBox_ = weakHitBox_.lock())
                {
                    hitBox_->Activate();
                }
            });
    }

    if (!deactivateName_.empty())
    {
        owner_->RegisterAction("Combat", deactivateName_, [weakHitBox_]()
            {
                if (const std::shared_ptr<HitBox> hitBox_ = weakHitBox_.lock())
                {
                    hitBox_->Deactivate();
                }
            });
    }

    const std::string actionPrefix_ = GetActionPrefix();
    owner_->RegisterAction("Combat", actionPrefix_ + "_NewAttackInstance", [weakHitBox_]()
        {
            // 複数HitBoxや複数受付窓を同じ攻撃として扱いたい時、Actionから明示的に新しい攻撃IDを作る。
            if (const std::shared_ptr<HitBox> hitBox_ = weakHitBox_.lock())
            {
                const std::shared_ptr<GameObject> object_ = hitBox_->GetGameObject();
                if (!object_)
            {
                return;
            }
            hitBox_->SetAttackInstanceId(
                    object_->GetManager().GetAttackSystem().CreateAttackInstance());
            }
        });
    owner_->RegisterAction("Combat", actionPrefix_ + "_ClearAttackHits", [weakHitBox_]()
        {
            // 攻撃IDに紐づくHit/Guard/JustDodge履歴をまとめて消し、同じAction内で再判定できる状態に戻す。
            if (const std::shared_ptr<HitBox> hitBox_ = weakHitBox_.lock())
            {
                hitBox_->ClearHitTargets();
                const std::shared_ptr<GameObject> object_ = hitBox_->GetGameObject();
                if (object_)
                {
                    object_->GetManager().GetAttackSystem().ClearAttackInstance(
                        hitBox_->attackInstanceId);
                    object_->GetManager().GetJustDodgeSystem().ClearAttackInstance(
                        hitBox_->attackInstanceId);
                    object_->GetManager().GetJustGuardSystem().ClearAttackInstance(
                        hitBox_->attackInstanceId);
                    object_->GetManager().GetGuardSystem().ClearAttackInstance(
                        hitBox_->attackInstanceId);
                }
            }
        });
}

void HitBox::EnforceHitBoxSettings()
{
    // HitBoxは物理的に押し返さず、TriggerとしてCombat SystemへHit候補を渡す。
    collisionRole = CollisionRole::HIT_BOX;
    usePhysicsResponse = false;
    physicsControlsTransform = false;
    useGravity = false;
    isTrigger = true;
}


