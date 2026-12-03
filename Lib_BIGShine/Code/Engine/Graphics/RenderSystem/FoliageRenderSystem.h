#pragma once

#include <span>

#include "Engine/GamePlay/Core/Component/ComponentBase.h"
#include "Engine/Physics/Collision.h"

class ModelResource;
class CameraComponent;
struct RenderContext;

class FoliageComponent : public Component
{
public:
    const std::string& GetName() const override
    {
        static const std::string NAME = "Foliage";
        return NAME;
    }

    void UpdateLoadState() override;
    void Update(float deltaTime_) override;
    void Gui() override;
    void Serialize(nlohmann::json& json_) const override;
    void Deserialize(const nlohmann::json& json_) override;
    void PaintSurface(const CameraComponent& camera_, float ndcX_, float ndcY_, bool erase_);
    bool IsPaintingSurface() const { return paintMode && paintOnModel; }
    bool ReactsToHitBoxes() const { return IsEnabled() && hitBendStrength > 0.0f; }
    void ApplyHitBoxes(std::span<const Capsule> capsules_, float deltaTime_);

private:
    friend class FoliageRenderSystem;
    static constexpr int MAX_CLUMP_COUNT = 2048;

    struct Placement
    {
        DirectX::XMFLOAT3 position{};
        DirectX::XMFLOAT3 normal{0.0f, 1.0f, 0.0f};
        DirectX::XMFLOAT3 bend{};
    };

    std::string modelPath;
    int clumpCount = 512;
    int seed = 37;
    float fieldWidth = 26.0f;
    float modelScale = 0.01f;
    float heightScale = 1.0f;
    float sizeVariation = 0.25f;
    float surfaceOffset = 0.0f;
    float cullDistance = 45.0f;
    float fadeDistance = 5.0f;
    int toonBands = 3;
    float shadeFloor = 0.55f;
    float windStrength = 1.0f;
    float windSpeed = 2.2f;
    float windAngle = 25.0f;
    float alphaCutoff = 0.5f;
    bool animateWind = true;
    bool paintOnModel = false;
    bool alignToSurface = false;
    float hitBendStrength = 0.8f;
    float hitRecoveryTime = 1.2f;

    bool paintMode = false;
    float brushRadius = 0.8f;
    float brushSpacing = 0.28f;
    std::vector<Placement> paintedPoints;
    std::vector<Placement> scatteredPoints;

    std::shared_ptr<ModelResource> model;
    std::string loadError;
    float windTime = 0.0f;
    float modelHeight = 0.0f;
};

class FoliageRenderSystem
{
public:
    void Render(std::span<FoliageComponent* const> components_, const RenderContext& context_);

private:
    struct Instance
    {
        DirectX::XMFLOAT4X4 transform;
        DirectX::XMFLOAT4 bend;
    };

    bool Initialize(ID3D11Device* device_);
    bool initializationAttempted = false;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vertexShader;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> pixelShader;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> inputLayout;
    Microsoft::WRL::ComPtr<ID3D11Buffer> constantBuffer;
    Microsoft::WRL::ComPtr<ID3D11Buffer> instanceBuffer;
    std::vector<Instance> visibleInstances;
};
