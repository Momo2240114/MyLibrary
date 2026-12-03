#include "PrecompiledHeader.h"

#include "FoliageRenderSystem.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <DirectXCollision.h>
#include <cstddef>
#include <d3dcompiler.h>
#include <exception>
#include <filesystem>
#include <objbase.h>
#include <random>

#include "Editor/AssetSlotGui.h"
#include "Engine/Common/DebugLog.h"
#include "Engine/GamePlay/Core/Object/GameObject.h"
#include "Engine/Graphics/Core/GraphicsDeviceManager.h"
#include "Engine/Graphics/Resource/ModelResourceManager.h"
#include "Engine/Physics/Collision.h"

#pragma comment(lib, "Ole32.lib")

namespace
{
    struct FoliageConstants
    {
        DirectX::XMFLOAT4X4 model;
        DirectX::XMFLOAT4X4 viewProjection;
        DirectX::XMFLOAT4 baseColor;
        DirectX::XMFLOAT4 wind;
        DirectX::XMFLOAT4 style;
        DirectX::XMFLOAT4 lightDirection;
    };

    static_assert(sizeof(FoliageConstants) % 16 == 0);

    bool IsRenderableClump(const GltfModelCommponennt::Mesh& mesh_)
    {
        return mesh_.node && mesh_.material && mesh_.material->baseMap && mesh_.vertexBuffer &&
            mesh_.indexBuffer && !mesh_.indices.empty() && mesh_.bones.empty();
    }

    DirectX::XMMATRIX GetMeshTransform(const GltfModelCommponennt::Node* node_)
    {
        using namespace DirectX;
        auto transform_ = XMMatrixIdentity();
        for (; node_; node_ = node_->parent)
        {
            transform_ = transform_ *
                XMMatrixScalingFromVector(XMLoadFloat3(&node_->scale)) *
                XMMatrixRotationQuaternion(XMLoadFloat4(&node_->rotation)) *
                XMMatrixTranslationFromVector(XMLoadFloat3(&node_->position));
        }
        return transform_;
    }
}

void FoliageComponent::UpdateLoadState()
{
    if ((model && (paintOnModel || !scatteredPoints.empty())) || !loadError.empty() || modelPath.empty())
    {
        return;
    }

    BS_PROFILE_SCOPE("FoliageComponent::UpdateLoadState");
    auto* device_ = GraphicsDeviceManager::Instance().GetDevice();
    if (!model)
    {
        std::error_code fileError_;
        const std::filesystem::path path_(std::u8string(modelPath.begin(), modelPath.end()));
        if ((path_.extension() != ".gltf" && path_.extension() != ".glb") ||
            !std::filesystem::is_regular_file(path_, fileError_))
        {
            loadError = "Choose an existing .gltf or .glb model.";
            return;
        }

        // PNG を読む WIC に必要な COM を、このスレッドでモデルの読み込み中だけ有効にする。
        struct ScopedCom
        {
            const HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

            ~ScopedCom()
            {
                if (SUCCEEDED(result))
                {
                    CoUninitialize();
                }
            }
        } com_;

        if (FAILED(com_.result) && com_.result != RPC_E_CHANGED_MODE)
        {
            loadError = "Could not initialize the grass texture loader.";
            return;
        }
        try
        {
            model = ModelResourceManager::Instance().GetOrCreateResource(device_, modelPath);
        }
        catch (const std::exception& exception_)
        {
            loadError = exception_.what();
            return;
        }
        if (!model || std::none_of(model->meshes.begin(), model->meshes.end(), IsRenderableClump))
        {
            loadError = "The model contains no renderable static mesh.";
            model.reset();
            return;
        }
        using namespace DirectX;
        modelHeight = 0.0f;
        for (const auto& mesh_ : model->meshes)
        {
            if (!IsRenderableClump(mesh_))
            {
                continue;
            }
            const auto transform_ = GetMeshTransform(mesh_.node);
            for (const auto& vertex_ : mesh_.vertices)
            {
                const float height_ = XMVectorGetY(XMVector3TransformCoord(XMLoadFloat3(&vertex_.position), transform_));
                modelHeight = (std::max)(modelHeight, height_);
            }
        }
    }

    if (paintOnModel)
    {
        return;
    }

    const float halfWidth_ = fieldWidth * 0.5f;
    std::mt19937 random_(static_cast<unsigned int>(seed));
    std::uniform_real_distribution<float> position_(-halfWidth_, halfWidth_);
    scatteredPoints.resize(clumpCount);
    for (auto& point_ : scatteredPoints)
    {
        point_ = {{position_(random_), 0.0f, position_(random_)}};
    }
}

void FoliageComponent::Update(float deltaTime_)
{
    if (animateWind)
    {
        windTime += deltaTime_ * windSpeed;
    }
}

void FoliageComponent::Gui()
{
    if (AssetSlotGui::Draw("Model Asset", AssetSlotType::MODEL, modelPath, nullptr, "Data/Model"))
    {
        model.reset();
        loadError.clear();
    }

    ImGui::Checkbox("Place on this object's model", &paintOnModel);
    bool placementChanged_ = ImGui::InputInt("Seed", &seed);
    if (paintOnModel)
    {
        ImGui::Checkbox("Paint in Scene", &paintMode);
        ImGui::TextDisabled("Drag to paint. Shift + drag erases.");
        ImGui::Text("%zu / %d clumps", paintedPoints.size(), MAX_CLUMP_COUNT);
        ImGui::DragFloat("Brush radius", &brushRadius, 0.05f, 0.05f, 10.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::DragFloat("Clump spacing", &brushSpacing, 0.02f, 0.05f, 5.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::Checkbox("Align to surface", &alignToSurface);
        ImGui::DragFloat("Surface offset", &surfaceOffset, 0.005f, -1.0f, 1.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
    }
    else
    {
        placementChanged_ |= ImGui::SliderInt("Grass clumps", &clumpCount, 1, MAX_CLUMP_COUNT, "%d", ImGuiSliderFlags_AlwaysClamp);
        placementChanged_ |= ImGui::DragFloat("Field width", &fieldWidth, 0.1f, 0.1f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    }
    if (placementChanged_)
    {
        scatteredPoints.clear();
    }

    if (ImGui::CollapsingHeader("Grass and shading"))
    {
        ImGui::DragFloat("Model scale", &modelScale, 0.001f, 0.0001f, 100.0f, "%.4f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::DragFloat("Height multiplier", &heightScale, 0.05f, 0.1f, 5.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SliderFloat("Size variation", &sizeVariation, 0.0f, 0.9f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SliderInt("Toon bands", &toonBands, 0, 6, "%d", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SliderFloat("Shadow brightness", &shadeFloor, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SliderFloat("Alpha cutoff", &alphaCutoff, 0.01f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::DragFloat("Cull distance (0 = off)", &cullDistance, 1.0f, 0.0f, 1000.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::DragFloat("Fade range", &fadeDistance, 0.5f, 0.0f, 100.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
    }
    if (ImGui::CollapsingHeader("Wind and HitBox"))
    {
        ImGui::Checkbox("Animate wind", &animateWind);
        ImGui::SliderFloat("Wind strength", &windStrength, 0.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SliderFloat("Wind speed", &windSpeed, 0.0f, 12.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SliderFloat("Wind direction", &windAngle, -180.0f, 180.0f, "%.0f deg", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SliderFloat("HitBox bend", &hitBendStrength, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SliderFloat("HitBox recovery (s)", &hitRecoveryTime, 0.05f, 5.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    }
    if (!loadError.empty())
    {
        ImGui::TextWrapped("%s", loadError.c_str());
    }
}

void FoliageComponent::Serialize(nlohmann::json& json_) const
{
    json_ = {
        {"ModelPath", modelPath}, {"ClumpCount", clumpCount}, {"Seed", seed},
        {"FieldWidth", fieldWidth}, {"ModelScale", modelScale}, {"AnimateWind", animateWind},
        {"WindStrength", windStrength}, {"AlphaCutoff", alphaCutoff},
        {"PaintOnModel", paintOnModel}, {"AlignToSurface", alignToSurface}, {"SurfaceOffset", surfaceOffset},
        {"BrushRadius", brushRadius}, {"BrushSpacing", brushSpacing},
        {"HeightScale", heightScale}, {"SizeVariation", sizeVariation},
        {"CullDistance", cullDistance}, {"FadeDistance", fadeDistance},
        {"ToonBands", toonBands}, {"ShadowBrightness", shadeFloor},
        {"WindSpeed", windSpeed}, {"WindAngle", windAngle},
        {"HitBendStrength", hitBendStrength}, {"HitRecoveryTime", hitRecoveryTime}
    };
    auto& points_ = json_["PaintedPoints"] = nlohmann::json::array();
    for (const auto& point_ : paintedPoints)
    {
        points_.push_back({point_.position.x, point_.position.y, point_.position.z,
            point_.normal.x, point_.normal.y, point_.normal.z});
    }
}

void FoliageComponent::Deserialize(const nlohmann::json& json_)
{
    modelPath = json_.value("ModelPath", std::string());
    clumpCount = std::clamp(json_.value("ClumpCount", 512), 1, MAX_CLUMP_COUNT);
    seed = json_.value("Seed", 37);
    fieldWidth = std::clamp(json_.value("FieldWidth", 26.0f), 0.1f, 1000.0f);
    modelScale = std::clamp(json_.value("ModelScale", 0.01f), 0.0001f, 100.0f);
    animateWind = json_.value("AnimateWind", true);
    windStrength = std::clamp(json_.value("WindStrength", 1.0f), 0.0f, 3.0f);
    alphaCutoff = std::clamp(json_.value("AlphaCutoff", 0.5f), 0.01f, 1.0f);
    paintOnModel = json_.value("PaintOnModel", false);
    alignToSurface = json_.value("AlignToSurface", false);
    surfaceOffset = std::clamp(json_.value("SurfaceOffset", 0.0f), -1.0f, 1.0f);
    brushRadius = std::clamp(json_.value("BrushRadius", 0.8f), 0.05f, 10.0f);
    brushSpacing = std::clamp(json_.value("BrushSpacing", 0.28f), 0.05f, 5.0f);
    heightScale = std::clamp(json_.value("HeightScale", 1.0f), 0.1f, 5.0f);
    sizeVariation = std::clamp(json_.value("SizeVariation", 0.25f), 0.0f, 0.9f);
    cullDistance = std::clamp(json_.value("CullDistance", 45.0f), 0.0f, 1000.0f);
    fadeDistance = std::clamp(json_.value("FadeDistance", 5.0f), 0.0f, 100.0f);
    toonBands = std::clamp(json_.value("ToonBands", 3), 0, 6);
    shadeFloor = std::clamp(json_.value("ShadowBrightness", 0.55f), 0.0f, 1.0f);
    windSpeed = std::clamp(json_.value("WindSpeed", 2.2f), 0.0f, 12.0f);
    windAngle = std::clamp(json_.value("WindAngle", 25.0f), -180.0f, 180.0f);
    hitBendStrength = std::clamp(json_.value("HitBendStrength", 0.8f), 0.0f, 1.0f);
    hitRecoveryTime = std::clamp(json_.value("HitRecoveryTime", 1.2f), 0.05f, 5.0f);
    paintedPoints.clear();
    if (const auto points_ = json_.find("PaintedPoints"); points_ != json_.end() && points_->is_array())
    {
        for (const auto& point_ : *points_)
        {
            if (paintedPoints.size() >= MAX_CLUMP_COUNT)
            {
                break;
            }
            if (!point_.is_array() || point_.size() != 6 ||
                !std::all_of(point_.begin(), point_.end(), [](const auto& value_) { return value_.is_number() && std::isfinite(value_.template get<float>()); }))
            {
                continue;
            }
            paintedPoints.push_back({{point_[0], point_[1], point_[2]}, {point_[3], point_[4], point_[5]}});
        }
    }
    paintMode = false;
    model.reset();
    scatteredPoints.clear();
    loadError.clear();
    windTime = 0.0f;
    modelHeight = 0.0f;
}

void FoliageComponent::PaintSurface(const CameraComponent& camera_, float ndcX_, float ndcY_, bool erase_)
{
    using namespace DirectX;
    const auto owner_ = GetGameObject();
    const auto surfaceModel_ = owner_ ? owner_->GetComponent<GltfModelCommponennt>() : nullptr;
    if (!surfaceModel_ || !surfaceModel_->IsEnabled() || !surfaceModel_->IsModelReady() ||
        (!erase_ && paintedPoints.size() >= MAX_CLUMP_COUNT))
    {
        return;
    }

    BS_PROFILE_SCOPE("FoliageComponent::PaintSurface");
    const auto world_ = owner_->transform->GetWorldMatrix();
    XMVECTOR determinant_;
    const auto inverseWorld_ = XMMatrixInverse(&determinant_, world_);
    if (std::abs(XMVectorGetX(determinant_)) < 1.0e-8f)
    {
        return;
    }

    struct SurfaceHit
    {
        XMVECTOR position;
        XMVECTOR normal;
    };
    auto raycast_ = [&](FXMVECTOR origin_, FXMVECTOR direction_, float maxDistance_, SurfaceHit& hit_)
    {
        bool found_ = false;
        for (const auto& mesh_ : surfaceModel_->GetMeshes())
        {
            if (!mesh_.node || !mesh_.bones.empty())
            {
                continue;
            }

            // 三角形を変換せず、メッシュのローカル空間でレイを当てる。
            const auto meshWorld_ = XMLoadFloat4x4(&mesh_.node->worldTransform);
            XMVECTOR meshDeterminant_;
            const auto inverseMesh_ = XMMatrixInverse(&meshDeterminant_, meshWorld_);
            if (std::abs(XMVectorGetX(meshDeterminant_)) < 1.0e-8f)
            {
                continue;
            }
            const auto localOrigin_ = XMVector3TransformCoord(origin_, inverseMesh_);
            const auto localDirection_ = XMVector3TransformNormal(direction_, inverseMesh_);
            const float localLength_ = XMVectorGetX(XMVector3Length(localDirection_));
            const auto localRay_ = XMVectorScale(localDirection_, 1.0f / localLength_);
            for (size_t index_ = 0; index_ + 2 < mesh_.indices.size(); index_ += 3)
            {
                const auto a_ = XMLoadFloat3(&mesh_.vertices[mesh_.indices[index_]].position);
                const auto b_ = XMLoadFloat3(&mesh_.vertices[mesh_.indices[index_ + 1]].position);
                const auto c_ = XMLoadFloat3(&mesh_.vertices[mesh_.indices[index_ + 2]].position);
                float distance_;
                if (!TriangleTests::Intersects(localOrigin_, localRay_, a_, b_, c_, distance_) ||
                    distance_ >= maxDistance_ * localLength_)
                {
                    continue;
                }

                maxDistance_ = distance_ / localLength_;
                hit_.position = XMVectorMultiplyAdd(direction_, XMVectorReplicate(maxDistance_), origin_);
                const auto localNormal_ = XMVector3Cross(XMVectorSubtract(b_, a_), XMVectorSubtract(c_, a_));
                hit_.normal = XMVector3Normalize(XMVector3TransformNormal(localNormal_, XMMatrixTranspose(inverseMesh_)));
                if (XMVectorGetX(XMVector3Dot(hit_.normal, direction_)) > 0.0f)
                {
                    hit_.normal = XMVectorNegate(hit_.normal);
                }
                found_ = true;
            }
        }
        return found_;
    };

    const auto inverseViewProjection_ = XMMatrixInverse(nullptr,
        XMLoadFloat4x4(&camera_.GetView()) * XMLoadFloat4x4(&camera_.GetProjection()));
    const auto rayStart_ = XMVector3TransformCoord(XMVectorSet(ndcX_, ndcY_, 0.0f, 1.0f), inverseViewProjection_);
    const auto rayEnd_ = XMVector3TransformCoord(XMVectorSet(ndcX_, ndcY_, 1.0f, 1.0f), inverseViewProjection_);
    const auto ray_ = XMVectorSubtract(rayEnd_, rayStart_);
    SurfaceHit center_{};
    if (!raycast_(rayStart_, XMVector3Normalize(ray_), XMVectorGetX(XMVector3Length(ray_)), center_))
    {
        return;
    }

    const auto isNear_ = [&](const Placement& point_, FXMVECTOR position_, float radius_)
    {
        const auto worldPosition_ = XMVector3TransformCoord(XMLoadFloat3(&point_.position), world_);
        return XMVectorGetX(XMVector3LengthSq(XMVectorSubtract(worldPosition_, position_))) < radius_ * radius_;
    };
    if (erase_)
    {
        std::erase_if(paintedPoints, [&](const Placement& point_) { return isNear_(point_, center_.position, brushRadius); });
        return;
    }

    const auto addPoint_ = [&](const SurfaceHit& hit_)
    {
        if (std::any_of(paintedPoints.begin(), paintedPoints.end(), [&](const Placement& point_)
            {
                return isNear_(point_, hit_.position, brushSpacing);
            }))
        {
            return;
        }

        auto& point_ = paintedPoints.emplace_back();
        XMStoreFloat3(&point_.position, XMVector3TransformCoord(hit_.position, inverseWorld_));
        XMStoreFloat3(&point_.normal, XMVector3Normalize(XMVector3TransformNormal(hit_.normal, XMMatrixTranspose(world_))));
    };

    addPoint_(center_);
    const auto tangent_ = XMVector3Normalize(XMVector3Orthogonal(center_.normal));
    const auto bitangent_ = XMVector3Cross(center_.normal, tangent_);
    std::mt19937 random_(static_cast<unsigned int>(seed) + static_cast<unsigned int>(paintedPoints.size()));
    std::uniform_real_distribution<float> randomUnit_(0.0f, 1.0f);
    for (int sample_ = 0; sample_ < 6 && paintedPoints.size() < MAX_CLUMP_COUNT; ++sample_)
    {
        const float radius_ = std::sqrt(randomUnit_(random_)) * brushRadius;
        const float angle_ = XM_2PI * randomUnit_(random_);
        const auto offset_ = XMVectorAdd(XMVectorScale(tangent_, radius_ * std::cos(angle_)),
            XMVectorScale(bitangent_, radius_ * std::sin(angle_)));
        const auto sampleStart_ = XMVectorAdd(XMVectorAdd(center_.position, offset_), XMVectorScale(center_.normal, brushRadius));
        SurfaceHit sampleHit_{};
        if (raycast_(sampleStart_, XMVectorNegate(center_.normal), brushRadius * 2.0f, sampleHit_))
        {
            addPoint_(sampleHit_);
        }
    }
}

void FoliageComponent::ApplyHitBoxes(std::span<const Capsule> capsules_, float deltaTime_)
{
    using namespace DirectX;
    const auto owner_ = GetGameObject();
    auto& points_ = paintOnModel ? paintedPoints : scatteredPoints;
    if (!model || !owner_ || owner_->IsPendingDestroy() || points_.empty() || deltaTime_ <= 0.0f)
    {
        return;
    }

    BS_PROFILE_SCOPE("FoliageComponent::ApplyHitBoxes");
    const auto world_ = owner_->transform->GetWorldMatrix();
    const float halfHeight_ = modelHeight * modelScale * heightScale * 0.5f;
    const float recovery_ = std::exp(-3.0f * deltaTime_ / hitRecoveryTime);
    for (auto& point_ : points_)
    {
        auto bend_ = XMVectorScale(XMLoadFloat3(&point_.bend), recovery_);
        if (!capsules_.empty())
        {
            const auto root_ = XMVector3TransformCoord(XMLoadFloat3(&point_.position), world_);
            const auto sample_ = XMVectorAdd(root_, XMVectorSet(0.0f, halfHeight_, 0.0f, 0.0f));
            for (const auto& capsule_ : capsules_)
            {
                const auto axis_ = XMVectorSubtract(capsule_.p1, capsule_.p0);
                const auto fromStart_ = XMVectorSubtract(sample_, capsule_.p0);
                const float axisLengthSq_ = XMVectorGetX(XMVector3LengthSq(axis_));
                const float along_ = axisLengthSq_ > 1.0e-6f ?
                    std::clamp(XMVectorGetX(XMVector3Dot(fromStart_, axis_)) / axisLengthSq_, 0.0f, 1.0f) : 0.0f;
                const auto away_ = XMVectorSubtract(fromStart_, XMVectorScale(axis_, along_));
                const float distance_ = XMVectorGetX(XMVector3Length(away_));
                if (distance_ >= capsule_.radius)
                {
                    continue;
                }

                const float strength_ = (1.0f - distance_ / capsule_.radius) * hitBendStrength;
                if (strength_ > XMVectorGetY(bend_))
                {
                    const float x_ = XMVectorGetX(away_);
                    const float z_ = XMVectorGetZ(away_);
                    const float distanceXZ_ = std::sqrt(x_ * x_ + z_ * z_);
                    bend_ = distanceXZ_ > 0.001f ?
                        XMVectorSet(x_ / distanceXZ_ * strength_, strength_, z_ / distanceXZ_ * strength_, 0.0f) :
                        XMVectorSet(strength_, strength_, 0.0f, 0.0f);
                }
            }
        }
        XMStoreFloat3(&point_.bend, bend_);
    }
}

bool FoliageRenderSystem::Initialize(ID3D11Device* device_)
{
    BS_PROFILE_SCOPE("FoliageRenderSystem::Initialize");
    Microsoft::WRL::ComPtr<ID3DBlob> vertexCode_;
    Microsoft::WRL::ComPtr<ID3DBlob> pixelCode_;
    if (FAILED(D3DReadFileToBlob(L"Data/Shader/FoliageVS.cso", vertexCode_.GetAddressOf())) ||
        FAILED(D3DReadFileToBlob(L"Data/Shader/FoliagePS.cso", pixelCode_.GetAddressOf())))
    {
        BS_LOG_ERROR(LOG_CATEGORY::RENDER, "Could not load FoliageVS.cso or FoliagePS.cso.");
        return false;
    }

    using Vertex = GltfModelCommponennt::Vertex;
    constexpr D3D11_INPUT_ELEMENT_DESC INPUT_ELEMENTS[] =
    {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, position), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, normal), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, texcoord), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "INSTANCE", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "INSTANCE", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "INSTANCE", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "INSTANCE", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 48, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "BEND", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, offsetof(Instance, bend), D3D11_INPUT_PER_INSTANCE_DATA, 1 },
    };

    D3D11_BUFFER_DESC desc_{};
    desc_.ByteWidth = sizeof(FoliageConstants);
    desc_.Usage = D3D11_USAGE_DEFAULT;
    desc_.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_BUFFER_DESC instanceDesc_{};
    instanceDesc_.ByteWidth = sizeof(Instance) * FoliageComponent::MAX_CLUMP_COUNT;
    instanceDesc_.Usage = D3D11_USAGE_DYNAMIC;
    instanceDesc_.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    instanceDesc_.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateVertexShader(vertexCode_->GetBufferPointer(), vertexCode_->GetBufferSize(),
            nullptr, vertexShader.GetAddressOf())) ||
        FAILED(device_->CreatePixelShader(pixelCode_->GetBufferPointer(), pixelCode_->GetBufferSize(),
            nullptr, pixelShader.GetAddressOf())) ||
        FAILED(device_->CreateInputLayout(INPUT_ELEMENTS, _countof(INPUT_ELEMENTS), vertexCode_->GetBufferPointer(),
            vertexCode_->GetBufferSize(), inputLayout.GetAddressOf())) ||
        FAILED(device_->CreateBuffer(&desc_, nullptr, constantBuffer.GetAddressOf())) ||
        FAILED(device_->CreateBuffer(&instanceDesc_, nullptr, instanceBuffer.GetAddressOf())))
    {
        BS_LOG_ERROR(LOG_CATEGORY::RENDER, "Could not create the foliage render resources.");
        return false;
    }
    visibleInstances.reserve(FoliageComponent::MAX_CLUMP_COUNT);
    return true;
}

void FoliageRenderSystem::Render(std::span<FoliageComponent* const> components_, const RenderContext& context_)
{
    if (components_.empty())
    {
        return;
    }
    if (!initializationAttempted)
    {
        initializationAttempted = true;
        if (!Initialize(context_.device))
        {
            return;
        }
    }
    if (!instanceBuffer)
    {
        return;
    }

    using namespace DirectX;
    BS_PROFILE_SCOPE("FoliageRenderSystem::Render");
    BS_PROFILE_GPU_SCOPE(GraphicsDeviceManager::Instance().GetTracyGpuContext(), "GPU::Foliage");
    auto* deviceContext_ = context_.deviceContext;
    const auto* states_ = context_.renderState;
    const auto viewProjection_ = XMLoadFloat4x4(&context_.camera->GetView()) *
        XMLoadFloat4x4(&context_.camera->GetProjection());
    const auto eye_ = XMLoadFloat3(&context_.camera->GetEye());
    DirectionalLight light_;
    if (context_.lights)
    {
        light_ = context_.lights->GetDirectionalLight();
        const auto candidate_ = context_.lights->GetStrongestDirectionalLight();
        if (candidate_.intensity > light_.intensity)
        {
            light_ = candidate_;
        }
    }
    const auto lightDirection_ = XMLoadFloat3(&light_.direction);
    const auto toLight_ = XMVectorGetX(XMVector3LengthSq(lightDirection_)) > 1.0e-6f ?
        XMVector3Normalize(XMVectorNegate(lightDirection_)) : XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);

    deviceContext_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    deviceContext_->IASetInputLayout(inputLayout.Get());
    deviceContext_->VSSetShader(vertexShader.Get(), nullptr, 0);
    deviceContext_->HSSetShader(nullptr, nullptr, 0);
    deviceContext_->DSSetShader(nullptr, nullptr, 0);
    deviceContext_->GSSetShader(nullptr, nullptr, 0);
    deviceContext_->PSSetShader(pixelShader.Get(), nullptr, 0);
    deviceContext_->VSSetConstantBuffers(0, 1, constantBuffer.GetAddressOf());
    deviceContext_->PSSetConstantBuffers(0, 1, constantBuffer.GetAddressOf());
    deviceContext_->RSSetState(states_->GetRasterizerState(RasterizerState::SolidCullNone));
    deviceContext_->OMSetDepthStencilState(states_->GetDepthStencilState(DepthState::TestAndWrite), 0);
    deviceContext_->OMSetBlendState(states_->GetBlendState(BlendState::Opaque), nullptr, D3D11_DEFAULT_SAMPLE_MASK);

    constexpr UINT STRIDES[] = { sizeof(GltfModelCommponennt::Vertex), sizeof(Instance) };
    constexpr UINT OFFSETS[] = { 0, 0 };
    for (auto* foliage_ : components_)
    {
        foliage_->UpdateLoadState();
        const auto owner_ = foliage_->GetGameObject();
        if (!foliage_->model || !owner_)
        {
            continue;
        }

        const auto world_ = owner_->transform->GetWorldMatrix();
        XMVECTOR determinant_;
        const auto inverseWorld_ = XMMatrixInverse(&determinant_, world_);
        if (std::abs(XMVectorGetX(determinant_)) < 1.0e-8f)
        {
            continue;
        }
        const auto normalMatrix_ = XMMatrixTranspose(inverseWorld_);
        const auto& points_ = foliage_->paintOnModel ? foliage_->paintedPoints : foliage_->scatteredPoints;
        const float far_ = foliage_->cullDistance;
        const float fade_ = (std::min)(foliage_->fadeDistance, far_);
        visibleInstances.clear();
        for (const auto& point_ : points_)
        {
            auto root_ = XMVector3TransformCoord(XMLoadFloat3(&point_.position), world_);
            const float distanceSq_ = XMVectorGetX(XMVector3LengthSq(XMVectorSubtract(root_, eye_)));
            if (far_ > 0.0f && distanceSq_ >= far_ * far_)
            {
                continue;
            }

            const float fadeScale_ = fade_ > 0.0f ? std::clamp((far_ - std::sqrt(distanceSq_)) / fade_, 0.0f, 1.0f) : 1.0f;
            uint32_t hash_ = static_cast<uint32_t>(foliage_->seed);
            for (float coordinate_ : {point_.position.x, point_.position.y, point_.position.z})
            {
                hash_ = (hash_ ^ std::bit_cast<uint32_t>(coordinate_)) * 16777619u;
            }
            hash_ ^= hash_ >> 16;
            const float angle_ = static_cast<float>(hash_ & 0xffffu) / 65536.0f * XM_2PI;
            const float variation_ = static_cast<float>(hash_ >> 16) / 65535.0f * 2.0f - 1.0f;
            const float scale_ = foliage_->modelScale * (1.0f + variation_ * foliage_->sizeVariation) * fadeScale_;

            const auto surfaceNormal_ = XMLoadFloat3(&point_.normal);
            const auto worldUp_ = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
            const auto normal_ = foliage_->paintOnModel &&
                XMVectorGetX(XMVector3LengthSq(surfaceNormal_)) > 1.0e-6f ?
                XMVector3Normalize(XMVector3TransformNormal(surfaceNormal_, normalMatrix_)) : worldUp_;
            const auto up_ = foliage_->alignToSurface ? normal_ : worldUp_;
            if (foliage_->paintOnModel)
            {
                root_ = XMVectorMultiplyAdd(normal_, XMVectorReplicate(foliage_->surfaceOffset), root_);
            }
            const auto forward_ = std::abs(XMVectorGetZ(up_)) < 0.9f ?
                XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f) : XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f);
            const auto right_ = XMVector3Normalize(XMVector3Cross(up_, forward_));
            const XMMATRIX basis_(right_, up_, XMVector3Cross(right_, up_), XMVectorSetW(root_, 1.0f));
            auto& instance_ = visibleInstances.emplace_back();
            XMStoreFloat4x4(&instance_.transform, XMMatrixScaling(scale_, scale_, scale_) * XMMatrixRotationY(angle_) * basis_);
            instance_.bend = foliage_->hitBendStrength > 0.0f ?
                XMFLOAT4{point_.bend.x, point_.bend.y, point_.bend.z, 0.0f} : XMFLOAT4{};
        }
        if (visibleInstances.empty())
        {
            continue;
        }
        D3D11_MAPPED_SUBRESOURCE mapped_{};
        if (FAILED(deviceContext_->Map(instanceBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped_)))
        {
            continue;
        }
        std::memcpy(mapped_.pData, visibleInstances.data(), visibleInstances.size() * sizeof(Instance));
        deviceContext_->Unmap(instanceBuffer.Get(), 0);

        FoliageConstants constants_{};
        XMStoreFloat4x4(&constants_.viewProjection, viewProjection_);
        const float windAngle_ = XMConvertToRadians(foliage_->windAngle);
        constants_.wind = {foliage_->windTime, foliage_->windStrength, std::cos(windAngle_), std::sin(windAngle_)};
        constants_.style = {foliage_->heightScale, foliage_->alphaCutoff, static_cast<float>(foliage_->toonBands), foliage_->shadeFloor};
        XMStoreFloat4(&constants_.lightDirection, toLight_);

        for (const auto& mesh_ : foliage_->model->meshes)
        {
            if (!IsRenderableClump(mesh_))
            {
                continue;
            }

            XMStoreFloat4x4(&constants_.model, GetMeshTransform(mesh_.node));
            constants_.baseColor = mesh_.material->baseColor;
            deviceContext_->UpdateSubresource(constantBuffer.Get(), 0, nullptr, &constants_, 0, 0);
            ID3D11Buffer* buffers_[] = { mesh_.vertexBuffer.Get(), instanceBuffer.Get() };
            deviceContext_->IASetVertexBuffers(0, _countof(buffers_), buffers_, STRIDES, OFFSETS);
            deviceContext_->IASetIndexBuffer(mesh_.indexBuffer.Get(), DXGI_FORMAT_R32_UINT, 0);
            deviceContext_->PSSetShaderResources(0, 1, mesh_.material->baseMap.GetAddressOf());
            auto* sampler_ = states_->GetSamplerState(
                mesh_.material->uvAddressMode == GltfModelCommponennt::UV_ADDRESS_MODE::CLAMP ?
                SamplerState::LinearClamp : SamplerState::LinearWrap);
            deviceContext_->PSSetSamplers(0, 1, &sampler_);
            deviceContext_->DrawIndexedInstanced(static_cast<UINT>(mesh_.indices.size()),
                static_cast<UINT>(visibleInstances.size()), 0, 0, 0);
        }
    }

    deviceContext_->RSSetState(states_->GetRasterizerState(RasterizerState::SolidCullBack));
    auto* sampler_ = states_->GetSamplerState(SamplerState::LinearWrap);
    deviceContext_->PSSetSamplers(0, 1, &sampler_);
}
