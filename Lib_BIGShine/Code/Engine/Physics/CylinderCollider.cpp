#include "PrecompiledHeader.h"

#include "CylinderCollider.h"
#include "Engine/Graphics/Core/GraphicsDeviceManager.h"

void CylinderCollider::Gui()
{
    // 円柱形状をEditorで調整し、変更時はPhysX Actorを作り直す。
    ColliderComponent::Gui();

    bool changed_ = false;
    changed_ |= ImGui::DragFloat(IM_U8("半径###Radius"), &radius, 0.01f, 0.01f, 1000.0f);
    changed_ |= ImGui::DragFloat(IM_U8("半分の高さ###Half Height"), &halfHeight, 0.01f, 0.01f, 1000.0f);
    changed_ |= ImGui::SliderInt(IM_U8("分割数###Segments"), &segments, 6, 64);
    if (changed_)
    {
        RecreatePhysXActor();
    }
}

void CylinderCollider::Update(float dt_)
{
    (void)dt_;
    if (!shapeRenderEnabled)
    {
        return;
    }

    // Debug表示用に、ObjectのWorld ScaleとOffsetを反映した円柱を描画する。
    auto owner_ = GetGameObject();
    if (!owner_)
    {
        return;
    }

    auto scale_ = owner_->transform->GetWorldScale();
    auto world_ = owner_->transform->GetWorld();
    world_._41 += offset.x;
    world_._42 += offset.y;
    world_._43 += offset.z;

    auto& renderer_ = GraphicsDeviceManager::Instance().GetShapeRendererSystem();
    renderer_.DrawCylinder(world_, radius * scale_.x, halfHeight * 2.0f * scale_.y, debugPrimitiveColor);
}
