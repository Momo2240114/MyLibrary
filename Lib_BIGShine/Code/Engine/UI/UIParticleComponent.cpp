#include "PrecompiledHeader.h"
#include "UIParticleComponent.h"

#include "UIAsset.h"
#include "Editor/AssetSlotGui.h"
#include "Engine/GamePlay/Core/Object/GameObjectManager.h"
#include "Engine/Graphics/Core/CPUResourceLoader.h"
#include "Engine/Graphics/Core/GraphicsDeviceManager.h"
#include "Engine/Platform/WindowsDialogHelper.h"

#include <algorithm>
#include <cmath>
#include <fstream>

const std::string& UIParticleComponent::GetName() const
{
    static const std::string NAME = "UIParticleComponent";
    return NAME;
}

void UIParticleComponent::Start()
{
    if (playOnStart && GetManager().GetEditorPlayMode() != EditorPlayMode::EDITOR)
    {
        Restart();
    }
}

void UIParticleComponent::Restart(bool preview_)
{
    Stop();
    preview = preview_;
    playing = true;
    pendingSpawn = (std::min)(burstCount, maxParticles);
}

void UIParticleComponent::Stop()
{
    particles.clear();
    playing = paused = preview = false;
    elapsed = emissionFraction = 0.0f;
    pendingSpawn = 0;
}

void UIParticleComponent::Update(float deltaTime_)
{
    if (!unscaledTime && !preview)
    {
        Advance(deltaTime_);
    }
}

void UIParticleComponent::UpdateUnscaled(float deltaTime_)
{
    if (unscaledTime || preview)
    {
        Advance(deltaTime_);
    }
}

void UIParticleComponent::Advance(float deltaTime_)
{
    if (paused || !std::isfinite(deltaTime_) || deltaTime_ <= 0.0f ||
        (!playing && particles.empty()))
    {
        return;
    }
    BS_PROFILE_SCOPE("UIParticleComponent::Advance");
    for (auto& particle_ : particles)
    {
        particle_.age += deltaTime_;
        if (particle_.age >= particle_.lifetime)
        {
            continue;
        }
        particle_.position.x += (particle_.velocity.x + 0.5f * particle_.acceleration.x * deltaTime_) * deltaTime_;
        particle_.position.y += (particle_.velocity.y + 0.5f * particle_.acceleration.y * deltaTime_) * deltaTime_;
        particle_.velocity.x += particle_.acceleration.x * deltaTime_;
        particle_.velocity.y += particle_.acceleration.y * deltaTime_;
        particle_.rotation += particle_.angularSpeed * deltaTime_;
    }
    std::erase_if(particles, [](const Particle& particle_) { return particle_.age >= particle_.lifetime; });

    if (!playing)
    {
        return;
    }
    const float emissionTime_ = loop ? deltaTime_ : (std::min)(deltaTime_, (std::max)(0.0f, duration - elapsed));
    const float emitted_ = emissionFraction + rate * emissionTime_;
    emissionFraction = emitted_ - std::floor(emitted_);
    pendingSpawn = (std::min)(maxParticles,
        pendingSpawn + static_cast<int>((std::min)(emitted_, static_cast<float>(maxParticles))));
    elapsed += deltaTime_;
    if (elapsed >= duration)
    {
        if (loop)
        {
            const float cycles_ = (std::min)(std::floor(elapsed / duration), static_cast<float>(maxParticles));
            pendingSpawn = (std::min)(maxParticles, pendingSpawn + burstCount * static_cast<int>(cycles_));
            elapsed = std::fmod(elapsed, duration);
        }
        else
        {
            playing = false;
        }
    }
}

void UIParticleComponent::Spawn(const EmitterFrame& frame_)
{
    const int count_ = (std::min)(pendingSpawn, maxParticles - static_cast<int>(particles.size()));
    pendingSpawn = 0;
    if (count_ <= 0)
    {
        return;
    }
    particles.reserve(maxParticles);
    const auto sample_ = [this](float min_, float max_)
    {
        return std::uniform_real_distribution<float>(min_, max_)(random);
    };
    const DirectX::XMFLOAT2 halfSize_ = fitToWidget ? frame_.halfSize
        : DirectX::XMFLOAT2{shapeSize.x * 0.5f, shapeSize.y * 0.5f};
    const float cosine_ = std::cos(frame_.rotation);
    const float sine_ = std::sin(frame_.rotation);
    // SCREEN 粒子は生成時に画面比率へ変換し、親の移動と解像度変更から切り離す。
    const auto toScreenVector_ = [&](DirectX::XMFLOAT2 value_)
    {
        value_.x *= frame_.scale.x;
        value_.y *= frame_.scale.y;
        return DirectX::XMFLOAT2{
            (value_.x * cosine_ - value_.y * sine_) / frame_.screenSize.x,
            (value_.x * sine_ + value_.y * cosine_) / frame_.screenSize.y};
    };

    for (int index_ = 0; index_ < count_; ++index_)
    {
        float angle_ = sample_(0.0f, DirectX::XM_2PI);
        DirectX::XMFLOAT2 position_{};
        switch (shape)
        {
        case Shape::RECTANGLE:
            position_ = {sample_(-halfSize_.x, halfSize_.x), sample_(-halfSize_.y, halfSize_.y)};
            break;
        case Shape::RECTANGLE_EDGE:
        {
            const float x_ = (std::max)(0.0f, halfSize_.x + edgeOffset);
            const float y_ = (std::max)(0.0f, halfSize_.y + edgeOffset);
            // 外周上の距離を一様に選び、辺の長さに比例する密度にする。
            const float distance_ = sample_(0.0f, 4.0f * (x_ + y_));
            if (distance_ < 2.0f * x_)
            {
                position_ = {distance_ - x_, -y_};
            }
            else if (distance_ < 2.0f * (x_ + y_))
            {
                position_ = {x_, distance_ - 2.0f * x_ - y_};
            }
            else if (distance_ < 4.0f * x_ + 2.0f * y_)
            {
                position_ = {3.0f * x_ + 2.0f * y_ - distance_, y_};
            }
            else
            {
                position_ = {-x_, 4.0f * x_ + 3.0f * y_ - distance_};
            }
            break;
        }
        case Shape::CIRCLE:
        case Shape::CIRCLE_EDGE:
        {
            const bool edge_ = shape == Shape::CIRCLE_EDGE;
            const float radius_ = edge_ ? 1.0f : std::sqrt(sample_(0.0f, 1.0f));
            const float offset_ = edge_ ? edgeOffset : 0.0f;
            position_ = {std::cos(angle_) * radius_ * (std::max)(0.0f, halfSize_.x + offset_),
                std::sin(angle_) * radius_ * (std::max)(0.0f, halfSize_.y + offset_)};
            break;
        }
        case Shape::POINT:
            break;
        }

        if (outward && (position_.x != 0.0f || position_.y != 0.0f))
        {
            angle_ = std::atan2(position_.y, position_.x);
        }
        else if (!outward)
        {
            angle_ = sample_(0.0f, DirectX::XM_2PI);
        }
        const float speed_ = sample_(speedRange.x, speedRange.y);
        Particle particle_{};
        particle_.position = position_;
        particle_.velocity = {std::cos(angle_) * speed_, std::sin(angle_) * speed_};
        particle_.acceleration = acceleration;
        particle_.lifetime = sample_(lifetimeRange.x, lifetimeRange.y);
        particle_.size = sample_(sizeRange.x, sizeRange.y);
        particle_.rotation = DirectX::XMConvertToRadians(sample_(rotationRange.x, rotationRange.y));
        particle_.angularSpeed = DirectX::XMConvertToRadians(sample_(angularSpeedRange.x, angularSpeedRange.y));
        if (screenSpace)
        {
            particle_.position = toScreenVector_(position_);
            particle_.position.x += frame_.center.x / frame_.screenSize.x;
            particle_.position.y += frame_.center.y / frame_.screenSize.y;
            particle_.velocity = toScreenVector_(particle_.velocity);
            particle_.acceleration = toScreenVector_(acceleration);
            particle_.scale = {frame_.scale.x / frame_.screenSize.x, frame_.scale.y / frame_.screenSize.y};
            particle_.rotation += frame_.rotation;
        }
        particles.push_back(particle_);
    }
}

bool UIParticleComponent::PrepareTexture(ID3D11Device* device_)
{
    if (!textureLoadAttempted)
    {
        textureLoadAttempted = true;
        if (!texturePath.empty())
        {
            const auto path_ = WindowsDialogHelper::Utf8ToPath(texturePath);
            CPUResourceLoader::LoadTextureFromFile(device_, path_.c_str(), texture.GetAddressOf(), nullptr, TextureType::Data);
        }
    }
    return texture.Get() != nullptr;
}

nlohmann::json UIParticleComponent::WriteSettings() const
{
    return {{"Texture", texturePath}, {"Duration", duration}, {"Loop", loop},
        {"MaxParticles", maxParticles}, {"Rate", rate}, {"BurstCount", burstCount},
        {"Shape", static_cast<int>(shape)}, {"FitToWidget", fitToWidget},
        {"ShapeSize", {shapeSize.x, shapeSize.y}}, {"EdgeOffset", edgeOffset},
        {"Lifetime", {lifetimeRange.x, lifetimeRange.y}}, {"Speed", {speedRange.x, speedRange.y}},
        {"Size", {sizeRange.x, sizeRange.y}}, {"Rotation", {rotationRange.x, rotationRange.y}},
        {"AngularSpeed", {angularSpeedRange.x, angularSpeedRange.y}},
        {"Acceleration", {acceleration.x, acceleration.y}}, {"Color", {color.x, color.y, color.z, color.w}},
        {"EndSizeScale", endSizeScale}, {"FadeStart", fadeStart}, {"Outward", outward},
        {"ScreenSpace", screenSpace}, {"UnscaledTime", unscaledTime}, {"BehindWidget", behindWidget},
        {"Additive", additive}};
}

bool UIParticleComponent::ReadSettings(const nlohmann::json& json_)
{
    if (!json_.is_object())
    {
        return false;
    }
    const auto schema_ = WriteSettings();
    for (const auto& [key_, value_] : json_.items())
    {
        const auto expected_ = schema_.find(key_);
        if (expected_ == schema_.end())
        {
            continue;
        }
        if (expected_->is_array())
        {
            if (!value_.is_array() || value_.size() != expected_->size() ||
                !std::all_of(value_.begin(), value_.end(), [](const auto& item_) { return item_.is_number(); }))
            {
                return false;
            }
        }
        else if (expected_->is_number() ? !value_.is_number() : expected_->type() != value_.type())
        {
            return false;
        }
    }

    const auto pair_ = [&](const char* key_, DirectX::XMFLOAT2 fallback_, float min_, float max_, bool sort_)
    {
        const auto found_ = json_.find(key_);
        if (found_ == json_.end())
        {
            return fallback_;
        }
        const float x_ = std::clamp((*found_)[0].get<float>(), min_, max_);
        const float y_ = std::clamp((*found_)[1].get<float>(), min_, max_);
        if (sort_ && x_ > y_)
        {
            return DirectX::XMFLOAT2{y_, x_};
        }
        return DirectX::XMFLOAT2{x_, y_};
    };
    texturePath = json_.value("Texture", texturePath);
    duration = std::clamp(json_.value("Duration", duration), 0.01f, 120.0f);
    loop = json_.value("Loop", loop);
    maxParticles = static_cast<int>(std::clamp(json_.value("MaxParticles", static_cast<float>(maxParticles)),
        1.0f, static_cast<float>(MAX_PARTICLES)));
    burstCount = static_cast<int>(std::clamp(json_.value("BurstCount", static_cast<float>(burstCount)),
        0.0f, static_cast<float>(maxParticles)));
    rate = std::clamp(json_.value("Rate", rate), 0.0f, 8192.0f);
    shape = static_cast<Shape>(static_cast<int>(std::clamp(json_.value("Shape", static_cast<float>(shape)), 0.0f, 4.0f)));
    fitToWidget = json_.value("FitToWidget", fitToWidget);
    shapeSize = pair_("ShapeSize", shapeSize, 0.0f, 8192.0f, false);
    edgeOffset = std::clamp(json_.value("EdgeOffset", edgeOffset), -4096.0f, 4096.0f);
    lifetimeRange = pair_("Lifetime", lifetimeRange, 0.01f, 120.0f, true);
    speedRange = pair_("Speed", speedRange, 0.0f, 4096.0f, true);
    sizeRange = pair_("Size", sizeRange, 0.1f, 1024.0f, true);
    rotationRange = pair_("Rotation", rotationRange, -3600.0f, 3600.0f, true);
    angularSpeedRange = pair_("AngularSpeed", angularSpeedRange, -3600.0f, 3600.0f, true);
    acceleration = pair_("Acceleration", acceleration, -4096.0f, 4096.0f, false);
    if (const auto found_ = json_.find("Color"); found_ != json_.end())
    {
        color = {std::clamp((*found_)[0].get<float>(), 0.0f, 4.0f), std::clamp((*found_)[1].get<float>(), 0.0f, 4.0f),
            std::clamp((*found_)[2].get<float>(), 0.0f, 4.0f), std::clamp((*found_)[3].get<float>(), 0.0f, 1.0f)};
    }
    endSizeScale = std::clamp(json_.value("EndSizeScale", endSizeScale), 0.0f, 4.0f);
    fadeStart = std::clamp(json_.value("FadeStart", fadeStart), 0.0f, 0.99f);
    outward = json_.value("Outward", outward);
    screenSpace = json_.value("ScreenSpace", screenSpace);
    unscaledTime = json_.value("UnscaledTime", unscaledTime);
    behindWidget = json_.value("BehindWidget", behindWidget);
    additive = json_.value("Additive", additive);
    Stop();
    texture.Reset();
    textureLoadAttempted = false;
    return true;
}

bool UIParticleComponent::LoadAsset(const std::string& path_)
{
    UIAsset asset_;
    if (!asset_.Load(path_, "UIParticle") || !ReadSettings(asset_.GetSettings()))
    {
        assetStatus = "Could not load UI particle asset.";
        return false;
    }
    assetPath = path_;
    assetStatus.clear();
    return true;
}

bool UIParticleComponent::SaveAsset(const std::string& path_)
{
    std::ofstream file_(WindowsDialogHelper::Utf8ToPath(path_));
    const nlohmann::json json_{{"AssetType", "UIParticle"}, {"Settings", WriteSettings()}};
    file_ << json_.dump(4) << '\n';
    file_.close();
    if (!file_)
    {
        assetStatus = "Could not save UI particle asset.";
        return false;
    }
    assetPath = path_;
    assetStatus.clear();
    return true;
}

void UIParticleComponent::Serialize(nlohmann::json& json_) const
{
    json_ = {{"AssetPath", assetPath}, {"PlayOnStart", playOnStart}, {"Settings", WriteSettings()}};
}

void UIParticleComponent::Deserialize(const nlohmann::json& json_)
{
    if (!json_.is_object())
    {
        return;
    }
    if (const auto settings_ = json_.find("Settings"); settings_ != json_.end())
    {
        ReadSettings(*settings_);
    }
    if (const auto path_ = json_.find("AssetPath"); path_ != json_.end() && path_->is_string())
    {
        assetPath = path_->get<std::string>();
        if (!assetPath.empty())
        {
            LoadAsset(assetPath);
        }
    }
    if (const auto play_ = json_.find("PlayOnStart"); play_ != json_.end() && play_->is_boolean())
    {
        playOnStart = play_->get<bool>();
    }
}

void UIParticleComponent::Gui()
{
    std::string selectedPath_ = assetPath;
    if (AssetSlotGui::Draw("UI Particle Asset", AssetSlotType::JSON, selectedPath_, nullptr, "Data/UI"))
    {
        if (selectedPath_.empty())
        {
            assetPath.clear();
            assetStatus.clear();
        }
        else
        {
            LoadAsset(selectedPath_);
        }
    }
    if (ImGui::Button("Save particle JSON..."))
    {
        const std::string path_ = WindowsDialogHelper::SaveJsonDialog(L"Save UI Particle",
            assetPath.empty() ? "Data/UI" : assetPath, GraphicsDeviceManager::Instance().GetWindowHandle());
        if (!path_.empty())
        {
            SaveAsset(path_);
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Reload") && !assetPath.empty())
    {
        LoadAsset(assetPath);
    }
    if (!assetStatus.empty())
    {
        ImGui::TextUnformatted(assetStatus.c_str());
    }
    if (ImGui::Button(paused ? "Resume" : "Play"))
    {
        if (!paused && !playing)
        {
            Restart();
        }
        paused = false;
        preview = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Pause")) { paused = true; }
    ImGui::SameLine();
    if (ImGui::Button("Restart")) { Restart(true); }
    ImGui::SameLine();
    if (ImGui::Button("Stop")) { Stop(); }
    ImGui::Checkbox("Play On Start", &playOnStart);

    bool changed_ = AssetSlotGui::Draw("Texture", AssetSlotType::TEXTURE, texturePath, texture.Get(), "Data/Texture/Particle");
    changed_ |= ImGui::DragFloat("Duration", &duration, 0.01f, 0.01f, 120.0f);
    changed_ |= ImGui::Checkbox("Loop", &loop);
    changed_ |= ImGui::SliderInt("Max Particles", &maxParticles, 1, MAX_PARTICLES);
    changed_ |= ImGui::DragFloat("Rate Over Time", &rate, 1.0f, 0.0f, 8192.0f);
    changed_ |= ImGui::SliderInt("Burst", &burstCount, 0, maxParticles);
    int shape_ = static_cast<int>(shape);
    if (ImGui::Combo("Shape", &shape_, "Point\0Rectangle\0Rectangle Edge\0Circle\0Circle Edge\0"))
    {
        shape = static_cast<Shape>(shape_);
        changed_ = true;
    }
    changed_ |= ImGui::Checkbox("Fit To Widget", &fitToWidget);
    if (!fitToWidget)
    {
        changed_ |= ImGui::DragFloat2("Shape Size", &shapeSize.x, 1.0f, 0.0f, 8192.0f);
    }
    changed_ |= ImGui::DragFloat("Edge Offset", &edgeOffset, 1.0f, -4096.0f, 4096.0f);
    changed_ |= ImGui::DragFloatRange2("Lifetime", &lifetimeRange.x, &lifetimeRange.y, 0.01f, 0.01f, 120.0f);
    changed_ |= ImGui::DragFloatRange2("Speed", &speedRange.x, &speedRange.y, 1.0f, 0.0f, 4096.0f);
    changed_ |= ImGui::DragFloatRange2("Size", &sizeRange.x, &sizeRange.y, 0.1f, 0.1f, 1024.0f);
    changed_ |= ImGui::DragFloatRange2("Rotation", &rotationRange.x, &rotationRange.y, 1.0f, -3600.0f, 3600.0f);
    changed_ |= ImGui::DragFloatRange2("Angular Speed", &angularSpeedRange.x, &angularSpeedRange.y, 1.0f, -3600.0f, 3600.0f);
    changed_ |= ImGui::DragFloat2("Acceleration", &acceleration.x, 1.0f, -4096.0f, 4096.0f);
    changed_ |= ImGui::ColorEdit4("Color", &color.x);
    changed_ |= ImGui::DragFloat("End Size Scale", &endSizeScale, 0.01f, 0.0f, 4.0f);
    changed_ |= ImGui::SliderFloat("Fade Start", &fadeStart, 0.0f, 0.99f);
    changed_ |= ImGui::Checkbox("Outward Velocity", &outward);
    changed_ |= ImGui::Checkbox("Screen Space", &screenSpace);
    changed_ |= ImGui::Checkbox("Unscaled Time", &unscaledTime);
    changed_ |= ImGui::Checkbox("Behind Widget", &behindWidget);
    changed_ |= ImGui::Checkbox("Additive Blend", &additive);
    if (changed_)
    {
        // 編集した設定はシーンに保存し、共有アセットは明示的に保存したときだけ更新する。
        const bool wasPlaying_ = playing || !particles.empty();
        const bool wasPreview_ = preview;
        assetPath.clear();
        ReadSettings(WriteSettings());
        if (wasPlaying_)
        {
            Restart(wasPreview_);
        }
    }
}
