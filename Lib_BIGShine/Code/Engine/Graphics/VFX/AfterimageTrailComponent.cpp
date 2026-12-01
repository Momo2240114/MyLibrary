#include "PrecompiledHeader.h"

#include "AfterimageTrailComponent.h"

#include "Engine/Debug/TracyProfiler.h"
#include "Engine/GamePlay/Core/Object/GameObject.h"
#include "Engine/GamePlay/Serialize/ComponentRegistry.h"

#include <algorithm>
#include <cmath>
#include <imgui.h>
#include <nlohmann/json.hpp>

namespace
{
    // ローカル空間の点をワールド空間へ変換し、軌跡メッシュの端点作成に使う。
    DirectX::XMFLOAT3 TransformPosition(
        const DirectX::XMFLOAT3& position_,
        const DirectX::XMMATRIX& transform_)
    {
        DirectX::XMFLOAT3 result_{};
        DirectX::XMStoreFloat3(
            &result_,
            DirectX::XMVector3TransformCoord(
                DirectX::XMLoadFloat3(&position_), transform_));
        return result_;
    }
}

AfterimageTrailComponent::AfterimageTrailComponent()
{
    // 残像の帯はモデルテクスチャに依存せず、加算合成と Fresnel で発光感を作る。
    MeshVFXPart part_{};
    part_.renderEnabled = true;
    part_.useMaterialBaseTexture = false;
    part_.useMaterialNormalTexture = false;
    part_.color = { 0.18f, 0.85f, 1.0f, 1.0f };
    part_.alpha = 0.65f;
    part_.useFresnel = true;
    part_.fresnelPower = 1.8f;
    part_.fresnelStrength = 0.9f;
    part_.useVertexNoise = true;
    part_.vertexNoiseHorizontalStrength = 0.12f;
    part_.vertexNoiseVerticalStrength = 0.08f;
    part_.vertexNoiseHorizontalScale = 1.8f;
    part_.vertexNoiseVerticalScale = 1.2f;
    part_.vertexNoiseSpeed = { 0.0f, 2.5f, 0.0f };
    part_.blendMode = MeshVFXBlendMode::ADDITIVE;

    MeshVFXAsset asset_{};
    asset_.parts.push_back(part_);
    SetAsset(asset_);

    // デフォルトではイベントから開始する想定なので、生成直後はサンプルを溜めない。
    SetEmitting(false);
    SetLifeTime(0.28f);
    SetMaxSampleCount(48);
    SetMinimumSampleDistance(0.05f);
}

void AfterimageTrailComponent::Start()
{
    TrailMeshComponent::Start();
    RegisterActions();
}

void AfterimageTrailComponent::LateUpdate(float deltaTime_)
{
    BS_PROFILE_SCOPE("AfterimageTrailComponent::LateUpdate");
    DirectX::XMFLOAT3 leftPosition_{};
    DirectX::XMFLOAT3 rightPosition_{};
    if (IsEmitting() && GetTrailSegment(leftPosition_, rightPosition_))
    {
        // 現在フレームの左右端点を TrailMeshComponent へ渡し、帯状メッシュとして連結する。
        AddSample(leftPosition_, rightPosition_);
    }

    TrailMeshComponent::LateUpdate(deltaTime_);
}

void AfterimageTrailComponent::Gui()
{
    BS_PROFILE_SCOPE("AfterimageTrailComponent::Gui");
    TrailMeshComponent::Gui();
    ImGui::SeparatorText("Afterimage Trail");
    ImGui::DragFloat(IM_U8("軌跡の幅###Trail Width"), &trailWidth, 0.01f, 0.001f, 100.0f);
    ImGui::DragFloat(IM_U8("上下位置の補正###Vertical Offset"), &verticalOffset, 0.01f, -100.0f, 100.0f);
    ImGui::DragFloat(IM_U8("揺れ幅###Wobble Amplitude"), &wobbleAmplitude, 0.01f, 0.0f, 100.0f);
    ImGui::DragFloat(IM_U8("揺れの速度###Wobble Speed"), &wobbleSpeed, 0.1f, 0.0f, 100.0f);
}

void AfterimageTrailComponent::Serialize(nlohmann::json& json_) const
{
    BS_PROFILE_SCOPE("AfterimageTrailComponent::Serialize");
    TrailMeshComponent::Serialize(json_);
    json_["AfterimageTrailWidth"] = trailWidth;
    json_["AfterimageTrailVerticalOffset"] = verticalOffset;
    json_["AfterimageTrailWobbleAmplitude"] = wobbleAmplitude;
    json_["AfterimageTrailWobbleSpeed"] = wobbleSpeed;
}

void AfterimageTrailComponent::Deserialize(const nlohmann::json& json_)
{
    BS_PROFILE_SCOPE("AfterimageTrailComponent::Deserialize");
    TrailMeshComponent::Deserialize(json_);
    if (!json_.contains("TrailEmitting"))
    {
        SetEmitting(false);
    }
    trailWidth = (std::max)(json_.value("AfterimageTrailWidth", 1.8f), 0.001f);
    verticalOffset = json_.value("AfterimageTrailVerticalOffset", 0.8f);
    wobbleAmplitude = (std::max)(json_.value("AfterimageTrailWobbleAmplitude", 0.35f), 0.0f);
    wobbleSpeed = (std::max)(json_.value("AfterimageTrailWobbleSpeed", 18.0f), 0.0f);
}

void AfterimageTrailComponent::RegisterActions()
{
    const std::shared_ptr<GameObject> owner_ = gameObject.lock();
    if (!owner_)
    {
        return;
    }

    // 攻撃アニメーション側からタイミング指定できるよう、ローカルアクションへ公開する。
    auto& registry_ = owner_->GetLocalRegistry();
    registry_.RegisterAction("VFX", "AfterimageTrailStart", [this]()
    {
        StartTrail();
    });
    registry_.RegisterAction("VFX", "AfterimageTrailStop", [this]()
    {
        StopTrail();
    });
    registry_.RegisterAction("VFX", "AfterimageTrailClear", [this]()
    {
        ClearTrail();
    });
}

bool AfterimageTrailComponent::GetTrailSegment(
    DirectX::XMFLOAT3& leftPosition_,
    DirectX::XMFLOAT3& rightPosition_) const
{
    const std::shared_ptr<GameObject> owner_ = gameObject.lock();
    if (!owner_ || !owner_->transform)
    {
        return false;
    }

    const DirectX::XMMATRIX world_ = owner_->transform->GetWorldMatrix();

    // キャラクター中心から少し上へずらした位置を軌跡の中心として扱う。
    const DirectX::XMFLOAT3 center_ = TransformPosition(
        { 0.0f, verticalOffset, 0.0f },
        world_);

    // ワールド行列の X 軸を左右方向として使う。スケールが潰れている時だけ既定方向へ戻す。
    DirectX::XMVECTOR right_ = DirectX::XMVectorSetW(world_.r[0], 0.0f);
    if (DirectX::XMVectorGetX(DirectX::XMVector3LengthSq(right_)) < 0.000001f)
    {
        right_ = DirectX::XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f);
    }
    else
    {
        right_ = DirectX::XMVector3Normalize(right_);
    }

    // 幅に時間揺れを混ぜ、完全に静的な帯に見えないようにする。
    const float wobble_ = std::sin(GetTime() * wobbleSpeed) * wobbleAmplitude;
    const float width_ = (std::max)(trailWidth + wobble_, 0.001f);
    const DirectX::XMVECTOR centerVector_ = DirectX::XMLoadFloat3(&center_);
    const DirectX::XMVECTOR halfWidth_ = DirectX::XMVectorScale(right_, width_ * 0.5f);
    DirectX::XMStoreFloat3(&leftPosition_, DirectX::XMVectorSubtract(centerVector_, halfWidth_));
    DirectX::XMStoreFloat3(&rightPosition_, DirectX::XMVectorAdd(centerVector_, halfWidth_));
    return true;
}

REGISTER_COMPONENT(AfterimageTrailComponent, "AfterimageTrailComponent")
