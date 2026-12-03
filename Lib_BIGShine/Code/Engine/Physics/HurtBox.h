#pragma once

#include "CapsuleCollider.h"

#include <cstdint>
#include <unordered_map>

class HitBox;
class CharacterCollider;

// 攻撃を受けるためのCapsuleCollider。
// HitBoxからのDamage倍率、無敵時間、同一攻撃の重複Hit履歴を管理する。
class HurtBox : public CapsuleCollider
{
public:
    float damageMultiplier = 1.0f; // 部位別Damage倍率。
    std::string hurtTag = "Body"; // HitEventへ渡す受け側Tag。

    HurtBox();

    const std::string& GetName() const override;

    bool HasFixedCollisionRole() const override
    {
        return true;
    }

    bool HasFixedPhysicsBehavior() const override
    {
        return true;
    }

    void Start() override;
    void Update(float deltaTime_) override;
    void SetInvincible(bool invincible_);

    // 行動中の無敵を、通常の回避フラグや報酬Timerと独立して切り替える。
    void SetTemporaryInvincible(bool invincible_)
    {
        temporaryInvincible = invincible_;
    }

    bool IsTemporaryInvincible() const
    {
        return temporaryInvincible;
    }

    // 回避などの明示無敵を変更せず、指定時間の被弾拒否を追加する。
    void AddInvincibilityTime(float duration_);

    bool IsInvincible() const
    {
        return invincible || temporaryInvincible || grantedInvincibilityTimer > 0.0f;
    }

    bool CanReceiveHit(const HitBox& hitBox_, bool ignoreHitCooldown_ = false, bool allowSameAttackFollowUp_ = false) const;
    void RecordHit(const HitBox& hitBox_, bool applyHitCooldown_ = true);
    void ResetHitHistory();
    void Gui() override;
    void Serialize(nlohmann::json& j_) const override;
    void Deserialize(const nlohmann::json& j_) override;

private:
    // HurtBox用に固定したCollisionRoleとPhysics挙動を再適用する。
    void EnforceHurtBoxSettings();
    // ActionSequenceなどから呼ぶ無敵切り替えActionを登録する。
    void RegisterActions();
    void ResolveCharacterCollider();
    // CharacterColliderと同じ形状に追従する場合、Capsuleサイズを同期する。
    void SyncCharacterColliderShape();

private:
    float invincibilityDuration = 0.08f; // Hit後に自動で付く短い無敵時間。
    float invincibilityTimer = 0.0f; // 残り無敵時間。
    uint32_t lastHitAttackInstanceId = 0; // 短い被弾無敵を開始した攻撃。
    float grantedInvincibilityTimer = 0.0f; // 成功報酬の無敵。AnimationのON/OFFから独立して保持する。
    bool temporaryInvincible = false; // 行動終了時に解除し、保存データへ持ち越さない。
    bool invincible = false; // 現在無敵かどうか。
    bool syncCharacterColliderShape = true; // CharacterColliderの形状へ同期するか。
    std::weak_ptr<CharacterCollider> characterCollider;
    // HitBoxごとのActivation IDを覚え、同じ攻撃判定の重複Hitを防ぐ。
    std::unordered_map<const HitBox*, uint64_t> receivedActivationIds;
};
