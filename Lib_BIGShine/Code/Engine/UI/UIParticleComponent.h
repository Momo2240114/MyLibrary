#pragma once

#include "Engine/GamePlay/Core/Component/ComponentBase.h"

#include <random>

class SpriteRenderSystem;

class UIParticleComponent : public Component
{
public:
    static constexpr int MAX_PARTICLES = 2048;

    const std::string& GetName() const override;
    void Start() override;
    void Update(float deltaTime_) override;
    void UpdateUnscaled(float deltaTime_) override;
    void Gui() override;
    void Serialize(nlohmann::json& json_) const override;
    void Deserialize(const nlohmann::json& json_) override;

    bool LoadAsset(const std::string& path_);
    bool SaveAsset(const std::string& path_);
    void Restart(bool preview_ = false);
    void Stop();
    void StopPreview()
    {
        if (preview)
        {
            Stop();
        }
    }

    bool IsBehindWidget() const { return behindWidget; }

private:
    friend class SpriteRenderSystem;

    enum class Shape { POINT, RECTANGLE, RECTANGLE_EDGE, CIRCLE, CIRCLE_EDGE };

    struct EmitterFrame
    {
        DirectX::XMFLOAT2 center;
        DirectX::XMFLOAT2 halfSize;
        DirectX::XMFLOAT2 scale;
        DirectX::XMFLOAT2 screenSize;
        float rotation;
    };

    struct Particle
    {
        DirectX::XMFLOAT2 position;
        DirectX::XMFLOAT2 velocity;
        DirectX::XMFLOAT2 acceleration;
        DirectX::XMFLOAT2 scale{1.0f, 1.0f};
        float age = 0.0f;
        float lifetime;
        float size;
        float rotation;
        float angularSpeed;
    };

    void Advance(float deltaTime_);
    void Spawn(const EmitterFrame& frame_);
    bool PrepareTexture(ID3D11Device* device_);
    nlohmann::json WriteSettings() const;
    bool ReadSettings(const nlohmann::json& json_);

    std::string assetPath;
    std::string texturePath = "Data/Texture/Particle/kenney_particle-pack/PNG (Transparent)/star_09.png";
    float duration = 2.0f;
    bool loop = true;
    int maxParticles = 256;
    float rate = 60.0f;
    int burstCount = 32;
    Shape shape = Shape::RECTANGLE_EDGE;
    bool fitToWidget = true;
    DirectX::XMFLOAT2 shapeSize{100.0f, 100.0f};
    float edgeOffset = 8.0f;
    DirectX::XMFLOAT2 lifetimeRange{0.5f, 1.5f};
    DirectX::XMFLOAT2 speedRange{10.0f, 30.0f};
    DirectX::XMFLOAT2 sizeRange{2.0f, 8.0f};
    DirectX::XMFLOAT2 rotationRange{0.0f, 360.0f};
    DirectX::XMFLOAT2 angularSpeedRange{0.0f, 0.0f};
    DirectX::XMFLOAT2 acceleration{0.0f, 0.0f};
    DirectX::XMFLOAT4 color{1.0f, 1.0f, 1.0f, 1.0f};
    float endSizeScale = 0.65f;
    float fadeStart = 0.35f;
    bool outward = true;
    bool screenSpace = false;
    bool unscaledTime = true;
    bool behindWidget = true;
    bool additive = true;
    bool playOnStart = false;

    std::vector<Particle> particles;
    std::minstd_rand random{std::random_device{}()};
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> texture;
    bool textureLoadAttempted = false;
    bool playing = false;
    bool paused = false;
    bool preview = false;
    float elapsed = 0.0f;
    float emissionFraction = 0.0f;
    int pendingSpawn = 0;
    std::string assetStatus;
};
