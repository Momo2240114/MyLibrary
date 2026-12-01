#include "PrecompiledHeader.h"

#include "IKMapComponent.h"
#include "SpringBoneSimulationComponent.h"

#include "Engine/GamePlay/Core/Object/GameObject.h"
#include "Engine/Graphics/Core/GraphicsDeviceManager.h"
#include "Engine/Graphics/Resource/GlTFModel.h"

#include <algorithm>
#include <cmath>
#include <map>

using namespace DirectX;

//--- テスト用 Static 風パラメータ-- -
DirectX::XMFLOAT3 IKMapComponent::windDirection = { 1.0f, 0.0f, 0.0f };
float             IKMapComponent::windStrength = 0.0f;
bool              IKMapComponent::windEnabled = false;

namespace
{
// IKMap内の物理計算で使う最小限のベクトル演算。ボーン座標とシミュレーション点を同じ形式で扱う。
XMFLOAT3 GetTranslation(const XMFLOAT4X4& matrix_)
{
    return { matrix_._41, matrix_._42, matrix_._43 };
}

XMFLOAT3 Add(const XMFLOAT3& a_, const XMFLOAT3& b_)
{
    return { a_.x + b_.x, a_.y + b_.y, a_.z + b_.z };
}

XMFLOAT3 Subtract(const XMFLOAT3& a_, const XMFLOAT3& b_)
{
    return { a_.x - b_.x, a_.y - b_.y, a_.z - b_.z };
}

XMFLOAT3 Scale(const XMFLOAT3& value_, float scale_)
{
    return { value_.x * scale_, value_.y * scale_, value_.z * scale_ };
}

float Length(const XMFLOAT3& value_)
{
    return std::sqrt(value_.x * value_.x + value_.y * value_.y + value_.z * value_.z);
}

XMFLOAT3 Normalize(const XMFLOAT3& value_)
{
    const float length_ = Length(value_);
    if (length_ <= 0.00001f)
        {
            return { 0.0f, 0.0f, 0.0f };
        }
        return Scale(value_, 1.0f / length_);
}

XMFLOAT3 ApplyRootMotion(
    const XMFLOAT3& position_, const XMFLOAT4X4& previousRootTransform_,
    const XMFLOAT4X4& currentRootTransform_, float rotationFollow_)
{
    // ルートボーンの移動と回転をシミュレーション点へ反映し、キャラクター移動時に髪や布だけ取り残されないようにする。
    const XMFLOAT3 previousRootPosition_ = GetTranslation(previousRootTransform_);
    const XMFLOAT3 currentRootPosition_ = GetTranslation(currentRootTransform_);
    const XMMATRIX previousRootMatrix_ = XMLoadFloat4x4(&previousRootTransform_);
    const XMMATRIX currentRootMatrix_ = XMLoadFloat4x4(&currentRootTransform_);
    const XMMATRIX rootMotionDelta_ = XMMatrixInverse(nullptr, previousRootMatrix_) * currentRootMatrix_;

    XMVECTOR scale_;
    XMVECTOR rotation_;
    XMVECTOR translation_;
    if (!XMMatrixDecompose(&scale_, &rotation_, &translation_, rootMotionDelta_))
    {
        return Add(position_, Subtract(currentRootPosition_, previousRootPosition_));
    }

    const XMVECTOR followedRotation_ = XMQuaternionSlerp(
        XMQuaternionIdentity(),
        XMQuaternionNormalize(rotation_),
        std::clamp(rotationFollow_, 0.0f, 1.0f));
    const XMMATRIX followedRotationMatrix_ = XMMatrixRotationQuaternion(followedRotation_);
    const XMFLOAT3 localOffset_ = Subtract(position_, previousRootPosition_);
    XMFLOAT3 rotatedOffset_;
    XMStoreFloat3(
        &rotatedOffset_,
        XMVector3TransformNormal(XMLoadFloat3(&localOffset_), followedRotationMatrix_));
    return Add(currentRootPosition_, rotatedOffset_);
}

float GetStiffnessScale(const IKMapComponent::IKChain& chain_, size_t pointIndex_)
{
    // 根元はアニメーション姿勢へ強く戻し、先端ほど揺れを残せるように剛性を段階的に落とす。
    if (chain_.simulatedPositions.size() <= 1)
        {
            return 1.0f;
        }

        const float normalizedPosition_ = static_cast<float>(pointIndex_)
        / static_cast<float>(chain_.simulatedPositions.size() - 1);
    const float smoothPosition_ = normalizedPosition_ * normalizedPosition_ * (3.0f - 2.0f * normalizedPosition_);
    const float tipScale_ = std::clamp(chain_.tipStiffnessScale, 0.0f, 1.0f);
    return 1.0f + (tipScale_ - 1.0f) * smoothPosition_;
}

void SolveDistanceConstraint(
    std::vector<XMFLOAT3>& positions_, size_t indexA_, size_t indexB_,
    float targetLength_, float stiffness_)
{
    // Verlet風の点列が伸び縮みしすぎないよう、隣接点や曲げ点の距離を目標長へ近づける。
    XMFLOAT3 difference_ = Subtract(positions_[indexB_], positions_[indexA_]);
    const float distance_ = Length(difference_);
    if (distance_ <= 0.00001f)
        {
            return;
        }

        const XMFLOAT3 correction_ = Scale(
        difference_, ((distance_ - targetLength_) / distance_) * stiffness_);
    if (indexA_ == 0)
    {
        positions_[indexB_] = Subtract(positions_[indexB_], correction_);
        return;
    }

    positions_[indexA_] = Add(positions_[indexA_], Scale(correction_, 0.5f));
    positions_[indexB_] = Subtract(positions_[indexB_], Scale(correction_, 0.5f));
}

}

const std::string& IKMapComponent::GetName() const
{
    static std::string name = "IKMapComponent";
    return name;
}

void IKMapComponent::Start()
{
    // モデルのボーン配列を取得し、スプリング用の共有シミュレーションコンポーネントも必要なら用意する。
    auto owner_ = GetGameObject();
    model = owner_ ? owner_->GetComponent<GltfModelCommponennt>().get() : nullptr;
    if (owner_)
    {
        owner_->GetOrAddComponent<SpringBoneSimulationComponent>();
    }
    ResetSimulation();
}

bool IKMapComponent::IsLoadReady() const
{
    const auto owner_ = const_cast<IKMapComponent*>(this)->GetGameObject();
    const auto model_ = owner_ ? owner_->GetComponent<GltfModelCommponennt>() : nullptr;
    if (!model_)
    {
        return true;
    }

    model_->UpdateLoadState();
    return !model_->IsModelLoading();
}

void IKMapComponent::LateUpdate(float deltaTime_)
{
    (void)deltaTime_;
}

bool IKMapComponent::ConsumeSimulationWarmupRequest()
{
    const bool requested_ = simulationWarmupRequested;
    simulationWarmupRequested = false;
    return requested_;
}

bool IKMapComponent::ResolveChain(IKChain& chain_)
{
    // 名前で指定されたroot/tipノードを親方向へたどり、実際に解くボーンindex列へ変換する。
    if (!model || chain_.rootNodeName.empty() || chain_.tipNodeName.empty())
    {
        return false;
    }
    if (!chain_.nodeIndices.empty())
    {
        return chain_.nodeIndices.size() >= 2;
    }

    const int rootIndex_ = model->GetNodeIndex(chain_.rootNodeName.c_str());
    const int tipIndex_ = model->GetNodeIndex(chain_.tipNodeName.c_str());
    if (rootIndex_ < 0 || tipIndex_ < 0)
    {
        return false;
    }

    std::vector<int> reverseIndices_;
    int currentIndex_ = tipIndex_;
    const auto& nodes_ = model->GetNodes();
    while (currentIndex_ >= 0)
    {
        reverseIndices_.push_back(currentIndex_);
        if (currentIndex_ == rootIndex_)
        {
            break;
        }
        currentIndex_ = nodes_.at(currentIndex_).parentIndex;
    }
    if (reverseIndices_.empty() || reverseIndices_.back() != rootIndex_)
    {
        return false;
    }

    chain_.nodeIndices.assign(reverseIndices_.rbegin(), reverseIndices_.rend());
    chain_.initialized = false;
    return chain_.nodeIndices.size() >= 2;
}

void IKMapComponent::SimulateSpringChain(IKChain& chain_, float deltaTime_)
{
    // SPRING_BONE/CLOTH_BONE用の物理更新。アニメーション姿勢を基準にしつつ、重力、慣性、制約で揺れを作る。
    const auto& nodes_ = model->GetNodes();
    if (!chain_.initialized
        || chain_.simulatedPositions.size() != chain_.nodeIndices.size()
        || chain_.segmentLengths.size() + 1 != chain_.nodeIndices.size())
    {
        // 初期化時は現在のボーン位置をシミュレーション点にし、隣接距離と曲げ距離を制約の基準として保存する。
        chain_.simulatedPositions.clear();
        chain_.previousPositions.clear();
        chain_.segmentLengths.clear();
        chain_.bendLengths.clear();
        for (const int nodeIndex_ : chain_.nodeIndices)
        {
            XMFLOAT3 position_ = GetTranslation(nodes_.at(nodeIndex_).worldTransform);

            if (!chain_.simulatedPositions.empty())
            {
                position_.y += chain_.startLift;
            }

            chain_.simulatedPositions.push_back(position_);
            chain_.previousPositions.push_back(position_);
        }
        for (size_t pointIndex_ = 1; pointIndex_ < chain_.simulatedPositions.size(); ++pointIndex_)
        {
            chain_.segmentLengths.push_back(Length(Subtract(
                chain_.simulatedPositions[pointIndex_], chain_.simulatedPositions[pointIndex_ - 1])));
        }
        for (size_t pointIndex_ = 2; pointIndex_ < chain_.simulatedPositions.size(); ++pointIndex_)
        {
            chain_.bendLengths.push_back(Length(Subtract(
                chain_.simulatedPositions[pointIndex_], chain_.simulatedPositions[pointIndex_ - 2])));
        }
        chain_.previousRootTransform = nodes_.at(chain_.nodeIndices.front()).worldTransform;

        if (chain_.collideWithBodyColliders)
        {
            // 開始直後に体コライダーへめり込んだ状態を避けるため、数回だけ衝突解決を先に回しておく。
            const int warmupCount_ = std::clamp(chain_.startCollisionWarmup, 0, 16);

            for (int warmupIndex_ = 0; warmupIndex_ < warmupCount_; ++warmupIndex_)
            {
                for (size_t pointIndex_ = 1; pointIndex_ < chain_.simulatedPositions.size(); ++pointIndex_)
                {
                    ResolveBodyCollision(chain_, pointIndex_);
                }

                for (size_t pointIndex_ = 1; pointIndex_ < chain_.simulatedPositions.size(); ++pointIndex_)
                {
                    SolveDistanceConstraint(
                        chain_.simulatedPositions,
                        pointIndex_ - 1,
                        pointIndex_,
                        chain_.segmentLengths[pointIndex_ - 1],
                        1.0f);
                }
            }

            chain_.previousPositions = chain_.simulatedPositions;
        }

        chain_.initialized = true;
        return;
    }

    const XMFLOAT4X4 currentRootTransform_ = nodes_.at(chain_.nodeIndices.front()).worldTransform;
    // ルートの移動/回転を過去位置にも反映し、キャラクター移動分を速度として誤認しないようにする。
    for (size_t pointIndex_ = 0; pointIndex_ < chain_.simulatedPositions.size(); ++pointIndex_)
    {
        chain_.simulatedPositions[pointIndex_] = ApplyRootMotion(
            chain_.simulatedPositions[pointIndex_],
            chain_.previousRootTransform,
            currentRootTransform_,
            chain_.rootRotationFollow);
        chain_.previousPositions[pointIndex_] = ApplyRootMotion(
            chain_.previousPositions[pointIndex_],
            chain_.previousRootTransform,
            currentRootTransform_,
            chain_.rootRotationFollow);
    }
    chain_.previousRootTransform = currentRootTransform_;

    const XMFLOAT3 animatedRoot_ = GetTranslation(currentRootTransform_);
    const int substeps_ = std::clamp(chain_.solverSubsteps, 1, 8);
    const int iterations_ = std::clamp(chain_.solverIterations, 1, 16);
    const float substepDeltaTime_ = deltaTime_ / static_cast<float>(substeps_);
    const float substepDamping_ = std::pow(std::clamp(chain_.damping, 0.0f, 0.999f), 1.0f / substeps_);

    for (int substepIndex_ = 0; substepIndex_ < substeps_; ++substepIndex_)
    {
        // サブステップごとに根元をアニメーションへ固定し、先端側だけ慣性と外力で更新する。
        chain_.simulatedPositions.front() = animatedRoot_;
        chain_.previousPositions.front() = animatedRoot_;
        for (size_t pointIndex_ = 1; pointIndex_ < chain_.simulatedPositions.size(); ++pointIndex_)
        {
            const XMFLOAT3 current_ = chain_.simulatedPositions[pointIndex_];
            const XMFLOAT3 velocity_ = Scale(Subtract(current_, chain_.previousPositions[pointIndex_]), substepDamping_);
            const XMFLOAT3 animatedPosition_ = GetTranslation(nodes_.at(chain_.nodeIndices[pointIndex_]).worldTransform);
            const float stiffnessScale_ = GetStiffnessScale(chain_, pointIndex_);
            const float pointStiffness_ = std::clamp(chain_.stiffness * stiffnessScale_, 0.0f, 1.0f);
            const float substepStiffness_ = 1.0f - std::pow(1.0f - pointStiffness_, 1.0f / substeps_);
            const XMFLOAT3 animationPull_ = Scale(Subtract(animatedPosition_, current_), substepStiffness_);
            const XMFLOAT3 gravity_ = {
                0.0f, -chain_.gravity * substepDeltaTime_ * substepDeltaTime_, 0.0f
            };

            // テスト用風力（root は固定なのでスキップ）
            XMFLOAT3 wind_ = { 0.0f, 0.0f, 0.0f };
            if (windEnabled && windStrength > 0.0f)
            {
                const float windScale_ = windStrength * substepDeltaTime_ * substepDeltaTime_;
                wind_ = Scale(windDirection, windScale_);
            }

            chain_.previousPositions[pointIndex_] = current_;
            chain_.simulatedPositions[pointIndex_] = Add(Add(Add(Add(current_, velocity_), animationPull_), gravity_), wind_);
        }

        for (int iterationIndex_ = 0; iterationIndex_ < iterations_; ++iterationIndex_)
        {
            // 距離制約、曲げ制約、体コライダーの順で反復し、揺れた点列をボーン長に近い形へ戻す。
            chain_.simulatedPositions.front() = animatedRoot_;
            for (size_t pointIndex_ = 1; pointIndex_ < chain_.simulatedPositions.size(); ++pointIndex_)
            {
                SolveDistanceConstraint(
                    chain_.simulatedPositions, pointIndex_ - 1, pointIndex_,
                    chain_.segmentLengths[pointIndex_ - 1], 1.0f);
            }
            for (size_t pointIndex_ = 2; pointIndex_ < chain_.simulatedPositions.size(); ++pointIndex_)
            {
                SolveDistanceConstraint(
                    chain_.simulatedPositions, pointIndex_ - 2, pointIndex_,
                    chain_.bendLengths[pointIndex_ - 2],
                    std::clamp(chain_.bendStiffness * GetStiffnessScale(chain_, pointIndex_), 0.0f, 1.0f));
            }
            if (chain_.collideWithBodyColliders)
            {
                for (size_t pointIndex_ = 1; pointIndex_ < chain_.simulatedPositions.size(); ++pointIndex_)
                {
                    ResolveBodyCollision(chain_, pointIndex_);
                }
            }
        }
    }
}

void IKMapComponent::BuildClothConstraints()
{
    // 同じCloth GroupのチェーンをCloth Order順につなぎ、横方向と斜め方向の簡易布制約を作る。
    clothConstraints.clear();

    std::map<int, std::vector<size_t>> groupChainIndices_;
    for (size_t chainIndex_ = 0; chainIndex_ < chains.size(); ++chainIndex_)
    {
        const auto& chain_ = chains[chainIndex_];
        if (!chain_.enabled || chain_.type != IK_TYPE::CLOTH_BONE || !chain_.initialized)
        {
            continue;
        }
        groupChainIndices_[chain_.clothGroup].push_back(chainIndex_);
    }

    for (auto& [groupIndex_, chainIndices_] : groupChainIndices_)
    {
        (void)groupIndex_;
        std::stable_sort(
            chainIndices_.begin(), chainIndices_.end(),
            [this](size_t chainIndexA_, size_t chainIndexB_)
            {
                return chains[chainIndexA_].clothOrder < chains[chainIndexB_].clothOrder;
            });

        for (size_t pairIndex_ = 1; pairIndex_ < chainIndices_.size(); ++pairIndex_)
        {
            const size_t chainIndexA_ = chainIndices_[pairIndex_ - 1];
            const size_t chainIndexB_ = chainIndices_[pairIndex_];
            const auto& positionsA_ = chains[chainIndexA_].simulatedPositions;
            const auto& positionsB_ = chains[chainIndexB_].simulatedPositions;
            const size_t pointCount_ = (std::min)(positionsA_.size(), positionsB_.size());
            if (pointCount_ < 2)
            {
                continue;
            }

            // Match normalized layers so chains with different bone counts still connect at their tips.
            for (size_t layerIndex_ = 1; layerIndex_ < pointCount_; ++layerIndex_)
            {
                const float normalizedLayer_ = static_cast<float>(layerIndex_)
                    / static_cast<float>(pointCount_ - 1);
                const size_t pointIndexA_ = static_cast<size_t>(std::round(
                    normalizedLayer_ * static_cast<float>(positionsA_.size() - 1)));
                const size_t pointIndexB_ = static_cast<size_t>(std::round(
                    normalizedLayer_ * static_cast<float>(positionsB_.size() - 1)));

                ClothConstraint lateralConstraint_;
                lateralConstraint_.chainIndexA = chainIndexA_;
                lateralConstraint_.pointIndexA = pointIndexA_;
                lateralConstraint_.chainIndexB = chainIndexB_;
                lateralConstraint_.pointIndexB = pointIndexB_;
                lateralConstraint_.targetLength = Length(Subtract(positionsB_[pointIndexB_], positionsA_[pointIndexA_]));
                clothConstraints.push_back(lateralConstraint_);

                if (layerIndex_ + 1 >= pointCount_)
                {
                    continue;
                }

                const float nextNormalizedLayer_ = static_cast<float>(layerIndex_ + 1)
                    / static_cast<float>(pointCount_ - 1);
                const size_t nextPointIndexA_ = static_cast<size_t>(std::round(
                    nextNormalizedLayer_ * static_cast<float>(positionsA_.size() - 1)));
                const size_t nextPointIndexB_ = static_cast<size_t>(std::round(
                    nextNormalizedLayer_ * static_cast<float>(positionsB_.size() - 1)));

                ClothConstraint diagonalConstraintA_ = lateralConstraint_;
                diagonalConstraintA_.pointIndexB = nextPointIndexB_;
                diagonalConstraintA_.targetLength = Length(Subtract(
                    positionsB_[diagonalConstraintA_.pointIndexB],
                    positionsA_[diagonalConstraintA_.pointIndexA]));
                diagonalConstraintA_.diagonal = true;
                clothConstraints.push_back(diagonalConstraintA_);

                ClothConstraint diagonalConstraintB_ = lateralConstraint_;
                diagonalConstraintB_.pointIndexA = nextPointIndexA_;
                diagonalConstraintB_.targetLength = Length(Subtract(
                    positionsB_[diagonalConstraintB_.pointIndexB],
                    positionsA_[diagonalConstraintB_.pointIndexA]));
                diagonalConstraintB_.diagonal = true;
                clothConstraints.push_back(diagonalConstraintB_);
            }
        }
    }

    clothConstraintsInitialized = true;
}

void IKMapComponent::SolveClothConstraints()
{
    // 布制約は対象チェーンの最大反復回数に合わせて解き、隣のチェーンとの距離感を保つ。
    if (!clothConstraintsInitialized)
    {
        BuildClothConstraints();
    }

    int maximumIterations_ = 1;
    for (const auto& chain_ : chains)
    {
        if (!chain_.enabled || chain_.type != IK_TYPE::CLOTH_BONE)
        {
            continue;
        }
        maximumIterations_ = (std::max)(maximumIterations_, std::clamp(chain_.solverIterations, 1, 16));
    }

    for (int iterationIndex_ = 0; iterationIndex_ < maximumIterations_; ++iterationIndex_)
    {
        for (const auto& constraint_ : clothConstraints)
        {
            SolveClothConstraint(constraint_);
        }
    }
}

void IKMapComponent::SolveClothConstraint(const ClothConstraint& constraint_)
{
    // 横/斜め制約ごとの剛性を使い、2本のチェーン上の対応点を目標距離へ近づける。
    if (constraint_.chainIndexA >= chains.size() || constraint_.chainIndexB >= chains.size())
    {
        return;
    }

    auto& chainA_ = chains[constraint_.chainIndexA];
    auto& chainB_ = chains[constraint_.chainIndexB];
    if (!chainA_.enabled || !chainB_.enabled
        || chainA_.type != IK_TYPE::CLOTH_BONE || chainB_.type != IK_TYPE::CLOTH_BONE)
    {
        return;
    }
    if (constraint_.pointIndexA >= chainA_.simulatedPositions.size()
        || constraint_.pointIndexB >= chainB_.simulatedPositions.size())
    {
        return;
    }

    auto& positionA_ = chainA_.simulatedPositions[constraint_.pointIndexA];
    auto& positionB_ = chainB_.simulatedPositions[constraint_.pointIndexB];
    const XMFLOAT3 difference_ = Subtract(positionB_, positionA_);
    const float distance_ = Length(difference_);
    if (distance_ <= 0.00001f)
    {
        return;
    }

    const float stiffnessScaleA_ = GetStiffnessScale(chainA_, constraint_.pointIndexA);
    const float stiffnessScaleB_ = GetStiffnessScale(chainB_, constraint_.pointIndexB);
    const float chainStiffnessA_ = (constraint_.diagonal ? chainA_.diagonalStiffness : chainA_.lateralStiffness)
        * stiffnessScaleA_;
    const float chainStiffnessB_ = (constraint_.diagonal ? chainB_.diagonalStiffness : chainB_.lateralStiffness)
        * stiffnessScaleB_;
    const float stiffness_ = std::clamp((chainStiffnessA_ + chainStiffnessB_) * 0.5f, 0.0f, 1.0f);
    const XMFLOAT3 correction_ = Scale(
        difference_, ((distance_ - constraint_.targetLength) / distance_) * stiffness_ * 0.5f);
    positionA_ = Add(positionA_, correction_);
    positionB_ = Subtract(positionB_, correction_);

    if (chainA_.collideWithBodyColliders)
    {
        ResolveBodyCollision(chainA_, constraint_.pointIndexA);
    }
    if (chainB_.collideWithBodyColliders)
    {
        ResolveBodyCollision(chainB_, constraint_.pointIndexB);
    }
}

void IKMapComponent::ResolveBodyCollision(IKChain& chain_, size_t pointIndex_)
{
    // 髪や布の点が体の球/カプセル状コライダーへ入ったら外側へ押し戻す。
    auto& position_ = chain_.simulatedPositions[pointIndex_];
    for (auto& sphere_ : bodyCollisionSpheres)
    {
        XMFLOAT3 center_;
        if (!sphere_.enabled || !GetBodyCollisionSphereCenter(sphere_, center_))
        {
            continue;
        }

        const XMFLOAT3 difference_ = Subtract(position_, center_);
        const float distance_ = Length(difference_);
        const float minimumDistance_ = sphere_.radius + chain_.collisionRadius;
        if (distance_ >= minimumDistance_)
        {
            continue;
        }

        XMFLOAT3 direction_ = Normalize(difference_);
        if (distance_ <= 0.00001f)
        {
            direction_ = { 0.0f, 1.0f, 0.0f };
        }
        position_ = Add(center_, Scale(direction_, minimumDistance_));
        chain_.previousPositions[pointIndex_] = position_;
    }

    for (size_t sphereIndex_ = 0; sphereIndex_ + 1 < bodyCollisionSpheres.size(); ++sphereIndex_)
    {
        auto& sphereA_ = bodyCollisionSpheres[sphereIndex_];
        auto& sphereB_ = bodyCollisionSpheres[sphereIndex_ + 1];
        if (!sphereA_.connectToNext || !sphereA_.enabled || !sphereB_.enabled)
        {
            continue;
        }

        XMFLOAT3 centerA_;
        XMFLOAT3 centerB_;
        if (!GetBodyCollisionSphereCenter(sphereA_, centerA_)
            || !GetBodyCollisionSphereCenter(sphereB_, centerB_))
        {
            continue;
        }

        const XMFLOAT3 segment_ = Subtract(centerB_, centerA_);
        const float segmentLengthSquared_ =
            segment_.x * segment_.x + segment_.y * segment_.y + segment_.z * segment_.z;
        if (segmentLengthSquared_ <= 0.00001f)
        {
            continue;
        }

        const XMFLOAT3 fromA_ = Subtract(position_, centerA_);
        const float interpolation_ = std::clamp(
            (fromA_.x * segment_.x + fromA_.y * segment_.y + fromA_.z * segment_.z)
            / segmentLengthSquared_,
            0.0f,
            1.0f);
        const XMFLOAT3 closestPoint_ = Add(centerA_, Scale(segment_, interpolation_));
        const float interpolatedRadius_ =
            sphereA_.radius + (sphereB_.radius - sphereA_.radius) * interpolation_;
        const float minimumDistance_ = interpolatedRadius_ + chain_.collisionRadius;
        const XMFLOAT3 difference_ = Subtract(position_, closestPoint_);
        const float distance_ = Length(difference_);
        if (distance_ >= minimumDistance_)
        {
            continue;
        }

        XMFLOAT3 direction_ = Normalize(difference_);
        if (distance_ <= 0.00001f)
        {
            direction_ = { 0.0f, 0.0f, 1.0f };
        }
        position_ = Add(closestPoint_, Scale(direction_, minimumDistance_));
        chain_.previousPositions[pointIndex_] = position_;
    }
}

bool IKMapComponent::GetBodyCollisionSphereCenter(BodyCollisionSphere& sphere_, XMFLOAT3& center_)
{
    // コライダーはノード名とローカルオフセットで指定し、初回だけノードindexを解決して再利用する。
    if (!model || sphere_.nodeName.empty())
    {
        return false;
    }
    if (sphere_.nodeIndex < 0)
    {
        sphere_.nodeIndex = model->GetNodeIndex(sphere_.nodeName.c_str());
    }
    if (sphere_.nodeIndex < 0)
    {
        return false;
    }

    const auto& nodes_ = model->GetNodes();
    const XMMATRIX nodeWorld_ = XMLoadFloat4x4(&nodes_.at(sphere_.nodeIndex).worldTransform);
    XMStoreFloat3(
        &center_,
        XMVector3TransformCoord(XMLoadFloat3(&sphere_.offset), nodeWorld_));
    return true;
}

void IKMapComponent::ApplySpringChain(IKChain& chain_)
{
    // シミュレーション点の方向へ各ボーンを回転させ、最終的な揺れをモデルのローカル姿勢へ反映する。
    auto& nodes_ = model->GetNodes();
    bool chainChanged_ = false;
    for (size_t nodeIndex_ = 0; nodeIndex_ + 1 < chain_.nodeIndices.size(); ++nodeIndex_)
    {
        model->UpdateNodeTransformOnly(chain_.nodeIndices[nodeIndex_]);
        model->UpdateNodeTransformOnly(chain_.nodeIndices[nodeIndex_ + 1]);
        auto& node_ = nodes_.at(chain_.nodeIndices[nodeIndex_]);
        const auto& child_ = nodes_.at(chain_.nodeIndices[nodeIndex_ + 1]);

        const XMFLOAT3 currentPosition_ = GetTranslation(node_.worldTransform);
        const XMFLOAT3 childPosition_ = GetTranslation(child_.worldTransform);
        const XMFLOAT3 currentDirection_ = Normalize(Subtract(childPosition_, currentPosition_));
        const XMFLOAT3 targetDirection_ = Normalize(Subtract(chain_.simulatedPositions[nodeIndex_ + 1], currentPosition_));
        if (Length(currentDirection_) <= 0.00001f || Length(targetDirection_) <= 0.00001f)
        {
            continue;
        }

        const XMVECTOR currentDirectionVector_ = XMLoadFloat3(&currentDirection_);
        const XMVECTOR targetDirectionVector_ = XMLoadFloat3(&targetDirection_);
        const XMVECTOR axis_ = XMVector3Cross(currentDirectionVector_, targetDirectionVector_);
        const float axisLength_ = XMVectorGetX(XMVector3Length(axis_));
        const float dot_ = std::clamp(XMVectorGetX(XMVector3Dot(currentDirectionVector_, targetDirectionVector_)), -1.0f, 1.0f);
        if (axisLength_ <= 0.00001f)
        {
            continue;
        }

        const float angle_ = std::acos(dot_) * std::clamp(chain_.influence, 0.0f, 1.0f);
        const XMMATRIX deltaWorldRotation_ = XMMatrixRotationAxis(axis_, angle_);
        XMMATRIX nodeWorldRotation_ = XMLoadFloat4x4(&node_.worldTransform);
        nodeWorldRotation_.r[3] = XMVectorSet(0, 0, 0, 1);

        XMMATRIX parentWorldRotation_ = XMMatrixIdentity();
        if (node_.parent)
        {
            parentWorldRotation_ = XMLoadFloat4x4(&node_.parent->worldTransform);
            parentWorldRotation_.r[3] = XMVectorSet(0, 0, 0, 1);
        }
        else
        {
            auto owner_ = GetGameObject();
            if (!owner_ || !owner_->transform)
            {
                continue;
            }

            parentWorldRotation_ = owner_->transform->GetWorldMatrix();
            parentWorldRotation_.r[3] = XMVectorSet(0, 0, 0, 1);
        }

        const XMMATRIX desiredWorldRotation_ = nodeWorldRotation_ * deltaWorldRotation_;
        const XMMATRIX desiredLocalRotation_ = desiredWorldRotation_ * XMMatrixInverse(nullptr, parentWorldRotation_);
        XMVECTOR scale_;
        XMVECTOR rotation_;
        XMVECTOR translation_;
        if (XMMatrixDecompose(&scale_, &rotation_, &translation_, desiredLocalRotation_))
        {
            XMStoreFloat4(&node_.rotation, XMQuaternionNormalize(rotation_));
            model->UpdateNodeTransformOnly(chain_.nodeIndices[nodeIndex_]);
            chainChanged_ = true;
        }
    }

    if (chainChanged_)
    {
        model->UpdateNodeTransformFrom(chain_.nodeIndices.front());
    }
}

void IKMapComponent::Gui()
{
    // InspectorではIKチェーン定義と体コリジョンをまとめて編集し、実際の解決は各IKコンポーネントやSpring側が利用する。
    if (!model)
    {
        auto owner_ = GetGameObject();
        model = owner_ ? owner_->GetComponent<GltfModelCommponennt>().get() : nullptr;
    }
    if (!model)
    {
        ImGui::TextDisabled("Requires GltfModel on the same GameObject.");
        return;
    }
    ImGui::TextDisabled("IKMap stores Spring, Cloth and Foot IK chain definitions.");
    if (ImGui::Button("Add Hair Chain"))
    {
        chains.emplace_back();
    }
    ImGui::SameLine();
    if (ImGui::Button("Add Foot L"))
    {
        AddFootChain("FootL");
    }
    ImGui::SameLine();
    if (ImGui::Button("Add Foot R"))
    {
        AddFootChain("FootR");
    }
    ImGui::SameLine();
    if (ImGui::Button("Add Look Chain"))
    {
        AddLookAtChain("LookAt");
    }
    ImGui::SameLine();
    if (ImGui::Button("Add Shield Block"))
    {
        AddShieldBlockChain("ShieldBlock");
    }
    ImGui::SameLine();
    if (ImGui::Button("Add Upper Body Lean"))
    {
        AddUpperBodyLeanChain("UpperBodyLean");
    }
    ImGui::SameLine();
    if (ImGui::Button("Add Dragon Tail"))
    {
        AddDragonTailChain("DragonTail");
    }
    ImGui::SameLine();
    if (ImGui::Button("Reset Simulation"))
    {
        ResetSimulation();
    }

    const auto& nodes_ = model->GetNodes();
    ImGui::SeparatorText("Body Collision Spheres");
    // 髪や布を体へめり込ませないための簡易コライダー。連結すると首や胴体のようなカプセル近似にできる。
    ImGui::TextDisabled("Lightweight approximation used to keep hair outside the body.");
    if (ImGui::Button("Add Body Collision Sphere"))
    {
        bodyCollisionSpheres.emplace_back();
    }
    int removeSphereIndex_ = -1;
    for (size_t sphereIndex_ = 0; sphereIndex_ < bodyCollisionSpheres.size(); ++sphereIndex_)
    {
        auto& sphere_ = bodyCollisionSpheres[sphereIndex_];
        ImGui::PushID(static_cast<int>(sphereIndex_) + 10000);
        if (ImGui::TreeNode("Body Collision Sphere"))
        {
            ImGui::Checkbox(IM_U8("有効###Enabled"), &sphere_.enabled);
            char sphereNameBuffer_[64];
            strncpy_s(sphereNameBuffer_, sphere_.name.c_str(), sizeof(sphereNameBuffer_));
            if (ImGui::InputText(IM_U8("名前###Name"), sphereNameBuffer_, sizeof(sphereNameBuffer_)))
            {
                sphere_.name = sphereNameBuffer_;
            }

            const char* nodePreview_ = sphere_.nodeName.empty() ? "Select Node" : sphere_.nodeName.c_str();
            if (ImGui::BeginCombo(IM_U8("ノード###Node"), nodePreview_))
            {
                for (const auto& node_ : nodes_)
                {
                    if (ImGui::Selectable(node_.name.c_str(), sphere_.nodeName == node_.name))
                    {
                        sphere_.nodeName = node_.name;
                        sphere_.nodeIndex = -1;
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::DragFloat3(IM_U8("位置補正###Offset"), &sphere_.offset.x, 0.001f);
            ImGui::DragFloat(IM_U8("半径###Radius"), &sphere_.radius, 0.001f, 0.0f, 10.0f);
            if (sphereIndex_ + 1 < bodyCollisionSpheres.size())
            {
                ImGui::Checkbox(IM_U8("次の点と接続###Connect To Next"), &sphere_.connectToNext);
                ImGui::TextDisabled("Fills the gap to the next sphere with a tapered capsule.");
            }
            if (ImGui::Button("Remove Sphere"))
            {
                removeSphereIndex_ = static_cast<int>(sphereIndex_);
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    if (removeSphereIndex_ >= 0)
    {
        bodyCollisionSpheres.erase(bodyCollisionSpheres.begin() + removeSphereIndex_);
    }

    ImGui::SeparatorText("IK Chains");
    // チェーンごとにroot/tipと用途を持ち、用途別コンポーネントが同じ定義を参照して解く。
    int removeIndex_ = -1;
    for (size_t chainIndex_ = 0; chainIndex_ < chains.size(); ++chainIndex_)
    {
        auto& chain_ = chains[chainIndex_];
        ImGui::PushID(static_cast<int>(chainIndex_));
        const char* chainTreeLabel_ = "Spring Bone Chain";
        if (chain_.type == IK_TYPE::CLOTH_BONE)
        {
            chainTreeLabel_ = "Cloth Bone Chain";
        }
        if (chain_.type == IK_TYPE::FOOT)
        {
            chainTreeLabel_ = "Foot IK Chain";
        }
        if (chain_.type == IK_TYPE::LOOK_AT)
        {
            chainTreeLabel_ = "Look At IK Chain";
        }
        if (chain_.type == IK_TYPE::DRAGON_NECK)
        {
            chainTreeLabel_ = "Dragon Neck IK Chain";
        }
        if (chain_.type == IK_TYPE::DRAGON_TAIL)
        {
            chainTreeLabel_ = "Dragon Tail IK Chain";
        }
        if (chain_.type == IK_TYPE::SHIELD_BLOCK)
        {
            chainTreeLabel_ = "Shield Block IK Chain";
        }
        if (chain_.type == IK_TYPE::UPPER_BODY_LEAN)
        {
            chainTreeLabel_ = "Upper Body Lean IK Chain";
        }
        if (ImGui::TreeNode(chainTreeLabel_))
        {
            ImGui::Checkbox(IM_U8("有効###Enabled"), &chain_.enabled);
            char nameBuffer_[64];
            strncpy_s(nameBuffer_, chain_.name.c_str(), sizeof(nameBuffer_));
            if (ImGui::InputText(IM_U8("名前###Name"), nameBuffer_, sizeof(nameBuffer_)))
            {
                chain_.name = nameBuffer_;
            }

            int typeIndex_ = 0;
            if (chain_.type == IK_TYPE::FOOT)
            {
                typeIndex_ = 1;
            }
            if (chain_.type == IK_TYPE::CLOTH_BONE)
            {
                typeIndex_ = 2;
            }
            if (chain_.type == IK_TYPE::LOOK_AT)
            {
                typeIndex_ = 3;
            }
            if (chain_.type == IK_TYPE::UPPER_BODY_LEAN)
            {
                typeIndex_ = 4;
            }
            if (chain_.type == IK_TYPE::DRAGON_NECK)
            {
                typeIndex_ = 5;
            }
            if (chain_.type == IK_TYPE::DRAGON_TAIL)
            {
                typeIndex_ = 6;
            }
            if (chain_.type == IK_TYPE::SHIELD_BLOCK)
            {
                typeIndex_ = 7;
            }
            const char* typeNames_[] = {
                "Spring Bone",
                "Foot IK",
                "Cloth Bone",
                "Look At IK",
                "Upper Body Lean IK",
                "Dragon Neck IK",
                "Dragon Tail IK",
                "Shield Block IK"
            };
            if (ImGui::Combo(IM_U8("IKの種類###IK Type"), &typeIndex_, typeNames_, IM_ARRAYSIZE(typeNames_)))
            {
                switch (typeIndex_)
                {
                case 1:
                    chain_.type = IK_TYPE::FOOT;
                    break;
                case 2:
                    chain_.type = IK_TYPE::CLOTH_BONE;
                    break;
                case 3:
                    chain_.type = IK_TYPE::LOOK_AT;
                    break;
                case 4:
                    chain_.type = IK_TYPE::UPPER_BODY_LEAN;
                    break;
                case 5:
                    chain_.type = IK_TYPE::DRAGON_NECK;
                    break;
                case 6:
                    chain_.type = IK_TYPE::DRAGON_TAIL;
                    break;
                case 7:
                    chain_.type = IK_TYPE::SHIELD_BLOCK;
                    break;
                default:
                    chain_.type = IK_TYPE::SPRING_BONE;
                    break;
                }
                ResetSimulation();
            }
            if (chain_.type == IK_TYPE::CLOTH_BONE)
            {
                // Cloth Boneは複数チェーンを横につなぐため、GroupとOrderで隣接関係を決める。
                if (ImGui::DragInt(IM_U8("布のグループ###Cloth Group"), &chain_.clothGroup, 0.1f))
                {
                    ResetSimulation();
                }
                if (ImGui::DragInt(IM_U8("布の並び順###Cloth Order"), &chain_.clothOrder, 0.1f))
                {
                    ResetSimulation();
                }
                ImGui::SliderFloat(IM_U8("横方向の剛性###Lateral Stiffness"), &chain_.lateralStiffness, 0.0f, 1.0f);
                ImGui::SliderFloat(IM_U8("斜め方向の剛性###Diagonal Stiffness"), &chain_.diagonalStiffness, 0.0f, 1.0f);
                ImGui::TextDisabled("Chains in the same group connect in ascending Cloth Order.");
            }

            const char* rootPreview_ = chain_.rootNodeName.empty() ? "Select Root" : chain_.rootNodeName.c_str();
            if (ImGui::BeginCombo(IM_U8("根元のノード###Root Node"), rootPreview_))
            {
                for (const auto& node_ : nodes_)
                {
                    if (ImGui::Selectable(node_.name.c_str(), chain_.rootNodeName == node_.name))
                    {
                        chain_.rootNodeName = node_.name;
                        chain_.nodeIndices.clear();
                        chain_.initialized = false;
                    }
                }
                ImGui::EndCombo();
            }

            const char* tipPreview_ = chain_.tipNodeName.empty() ? "Select Tip" : chain_.tipNodeName.c_str();
            if (ImGui::BeginCombo(IM_U8("先端のノード###Tip Node"), tipPreview_))
            {
                for (const auto& node_ : nodes_)
                {
                    if (ImGui::Selectable(node_.name.c_str(), chain_.tipNodeName == node_.name))
                    {
                        chain_.tipNodeName = node_.name;
                        chain_.nodeIndices.clear();
                        chain_.initialized = false;
                    }
                }
                ImGui::EndCombo();
            }

            if (chain_.type == IK_TYPE::SPRING_BONE || chain_.type == IK_TYPE::CLOTH_BONE)
            {
                // 物理系チェーンは揺れや硬さ、体コライダーとの接触をここで調整する。
                ImGui::DragFloat(IM_U8("重力###Gravity"), &chain_.gravity, 0.1f, 0.0f, 100.0f);
                if (ImGui::Button("Apply Rope Preset"))
                {
                    chain_.damping = 0.96f;
                    chain_.stiffness = 0.01f;
                    chain_.bendStiffness = 0.02f;
                    chain_.solverSubsteps = 2;
                    chain_.solverIterations = 6;
                    chain_.initialized = false;
                }

                ImGui::DragFloat(IM_U8("開始時の持ち上げ量###Start Lift"), &chain_.startLift, 0.001f, -1.0f, 1.0f);
                ImGui::DragInt(IM_U8("開始時の衝突なじませ時間###Start Collision Warmup"), &chain_.startCollisionWarmup, 0.1f, 0, 16);
                ImGui::SliderFloat(IM_U8("減衰###Damping"), &chain_.damping, 0.0f, 0.999f);
                ImGui::SliderFloat(IM_U8("アニメーション姿勢へ戻る強さ###Animation Stiffness"), &chain_.stiffness, 0.0f, 1.0f);
                ImGui::SliderFloat(IM_U8("曲がりにくさ###Bend Stiffness"), &chain_.bendStiffness, 0.0f, 1.0f);
                ImGui::SliderFloat(IM_U8("先端の剛性倍率###Tip Stiffness Scale"), &chain_.tipStiffnessScale, 0.0f, 1.0f);
                ImGui::TextDisabled("Root uses full stiffness; the tip uses this stiffness scale.");
                ImGui::SliderFloat(IM_U8("根元の回転への追従###Root Rotation Follow"), &chain_.rootRotationFollow, 0.0f, 1.0f);
                ImGui::TextDisabled("Lower values preserve more turning inertia.");
                ImGui::DragInt(IM_U8("計算のサブステップ数###Solver Substeps"), &chain_.solverSubsteps, 0.1f, 1, 8);
                ImGui::DragInt(IM_U8("計算の反復回数###Solver Iterations"), &chain_.solverIterations, 0.1f, 1, 16);
                ImGui::TextDisabled("More iterations make the chain behave like a tighter rope.");
                ImGui::Checkbox(IM_U8("身体の球判定と衝突###Collide With Body Spheres"), &chain_.collideWithBodyColliders);
                if (chain_.collideWithBodyColliders)
                {
                    ImGui::DragFloat(IM_U8("衝突判定の半径###Collision Radius"), &chain_.collisionRadius, 0.001f, 0.0f, 1.0f);
                    ImGui::TextDisabled("Keeps spring points outside registered body spheres.");
                }
            }
            else if (chain_.type == IK_TYPE::FOOT)
            {
                // 足IKは接地判定後に解くため、IKMapでは使用ボーンと補正量だけを定義する。
                ImGui::TextDisabled("Solved by FootIKComponent after the animation pose is applied.");
                const char* polePreview_ = chain_.footPoleNodeName.empty()
                    ? "Animation Bend Direction"
                    : chain_.footPoleNodeName.c_str();
                if (ImGui::BeginCombo(IM_U8("曲げ方向の基準ノード###Pole Node"), polePreview_))
                {
                    const bool useAnimationDirection_ = chain_.footPoleNodeName.empty();
                    if (ImGui::Selectable("Animation Bend Direction", useAnimationDirection_))
                    {
                        chain_.footPoleNodeName.clear();
                    }
                    for (const auto& node_ : nodes_)
                    {
                        if (ImGui::Selectable(node_.name.c_str(), chain_.footPoleNodeName == node_.name))
                        {
                            chain_.footPoleNodeName = node_.name;
                        }
                    }
                    ImGui::EndCombo();
                }
                ImGui::SliderFloat(IM_U8("曲げ方向の重み###Bend Direction Weight"), &chain_.footBendWeight, 0.0f, 1.0f);
                ImGui::DragFloat(IM_U8("足を上げる高さの上限###Max Step Up"), &chain_.footMaxStepUp, 0.01f, 0.0f, 5.0f);
                ImGui::DragFloat(IM_U8("足を下げる高さの上限###Max Step Down"), &chain_.footMaxStepDown, 0.01f, 0.0f, 5.0f);
                ImGui::DragFloat(IM_U8("足の高さ補正###Foot Height Offset"), &chain_.footHeightOffset, 0.001f, -1.0f, 1.0f);
                ImGui::DragFloat(IM_U8("位置の追従速度###Position Speed"), &chain_.footPositionSpeed, 0.1f, 0.0f, 100.0f);
                ImGui::DragFloat(IM_U8("回転の追従速度###Rotation Speed"), &chain_.footRotationSpeed, 0.1f, 0.0f, 100.0f);
                ImGui::DragInt(IM_U8("足IKの反復回数###Foot Solver Iterations"), &chain_.footSolverIterations, 0.1f, 1, 32);
                ImGui::Checkbox(IM_U8("動く足場も判定###Include Dynamic Ground"), &chain_.footIncludeDynamicColliders);
                ImGui::Checkbox(IM_U8("足の角度を地面に合わせる###Align Foot To Ground"), &chain_.footAlignToGround);
            }
            else if (chain_.type == IK_TYPE::LOOK_AT)
            {
                // LookAt系は向く軸、角度上限、ブレンド速度を持ち、頭や上半身の追従幅を制御する。
                ImGui::TextDisabled("Solved by HumanLookAtIKComponent after the animation pose is applied.");
                ImGui::DragFloat3(IM_U8("ローカル正面軸###Local Forward Axis"), &chain_.lookForwardAxis.x, 0.01f, -1.0f, 1.0f);
                ImGui::DragFloat(IM_U8("左右角の上限（度）###Max Yaw Degrees"), &chain_.lookMaxYawDegrees, 1.0f, 0.0f, 180.0f);
                ImGui::DragFloat(IM_U8("上下角の上限（度）###Max Pitch Degrees"), &chain_.lookMaxPitchDegrees, 1.0f, 0.0f, 89.0f);
                ImGui::SliderFloat(IM_U8("根元の回転の重み###Root Rotation Weight"), &chain_.lookRootWeight, 0.0f, 1.0f);
                ImGui::SliderFloat(IM_U8("先端の回転の重み###Tip Rotation Weight"), &chain_.lookTipWeight, 0.0f, 1.0f);
                ImGui::DragFloat(
                    IM_U8("盾側の肩の左右角###Shield Shoulder Yaw"),
                    &chain_.lookShieldShoulderYawDegrees,
                    1.0f,
                    -90.0f,
                    90.0f);
                ImGui::DragFloat(IM_U8("注視補正の切り替え速度###Look Blend Speed"), &chain_.lookBlendSpeed, 0.1f, 0.0f, 50.0f);
            }
            else if (chain_.type == IK_TYPE::SHIELD_BLOCK)
            {
                // 盾ガードIKは肘から手首までの比率と探索範囲を持ち、攻撃方向へ盾を向けるために使う。
                ImGui::TextDisabled("Solved by ShieldBlockIKComponent after the animation pose is applied.");
                ImGui::SliderFloat(IM_U8("肘と手首の補正配分###Elbow Wrist Ratio"), &chain_.shieldElbowWristRatio, 0.0f, 1.0f);
                ImGui::DragFloat(IM_U8("探索半径###Search Radius"), &chain_.shieldSearchRadius, 0.01f, 0.0f, 100.0f);
                ImGui::DragFloat(IM_U8("左右角の上限（度）###Max Yaw Degrees"), &chain_.shieldMaxYawDegrees, 1.0f, 0.0f, 180.0f);
                ImGui::DragFloat(IM_U8("上下角の上限（度）###Max Pitch Degrees"), &chain_.shieldMaxPitchDegrees, 1.0f, 0.0f, 89.0f);
                const char* polePreview_ = chain_.shieldPoleNodeName.empty()
                    ? "Animation Bend Direction"
                    : chain_.shieldPoleNodeName.c_str();
                if (ImGui::BeginCombo(IM_U8("曲げ方向の基準ノード###Pole Node"), polePreview_))
                {
                    const bool useAnimationDirection_ = chain_.shieldPoleNodeName.empty();
                    if (ImGui::Selectable("Animation Bend Direction", useAnimationDirection_))
                    {
                        chain_.shieldPoleNodeName.clear();
                    }
                    for (const auto& node_ : nodes_)
                    {
                        if (ImGui::Selectable(node_.name.c_str(), chain_.shieldPoleNodeName == node_.name))
                        {
                            chain_.shieldPoleNodeName = node_.name;
                        }
                    }
                    ImGui::EndCombo();
                }
                ImGui::DragFloat(IM_U8("盾補正の切り替え速度###Shield Blend Speed"), &chain_.shieldBlendSpeed, 0.1f, 0.0f, 50.0f);
            }
            else if (chain_.type == IK_TYPE::UPPER_BODY_LEAN)
            {
                ImGui::TextDisabled("Solved by UpperBodyLeanIKComponent after the animation pose is applied.");
            }
            else if (chain_.type == IK_TYPE::DRAGON_NECK ||
                chain_.type == IK_TYPE::DRAGON_TAIL)
            {
                // ドラゴン専用IKはCommandコンポーネント側で解き、IKMapでは使用ボーン列だけを定義する。
                ImGui::TextDisabled("Solved by Dragon command IK components after the animation pose is applied.");
            }
            ImGui::SliderFloat(IM_U8("影響度###Influence"), &chain_.influence, 0.0f, 1.0f);
            ImGui::Text("Resolved Bones: %d", static_cast<int>(chain_.nodeIndices.size()));
            if (ImGui::Button("Remove Chain"))
            {
                removeIndex_ = static_cast<int>(chainIndex_);
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    if (removeIndex_ >= 0)
    {
        chains.erase(chains.begin() + removeIndex_);
    }
}

void IKMapComponent::Serialize(nlohmann::json& j_) const
{

    // 体コライダーとチェーン定義をそのまま保存し、エディタで調整したIK設定をモデルごとに再現する。

    j_["ShowBodyCollisionShapes"] = showBodyCollisionShapes;
    j_["BodyCollisionShapeColor"] = {
        bodyCollisionShapeColor.x,
        bodyCollisionShapeColor.y,
        bodyCollisionShapeColor.z,
        bodyCollisionShapeColor.w
    };
    j_["BodyCollisionSpheres"] = nlohmann::json::array();
    for (const auto& sphere_ : bodyCollisionSpheres)
    {
        j_["BodyCollisionSpheres"].push_back({
            { "Name", sphere_.name },
            { "Node", sphere_.nodeName },
            { "Offset", { sphere_.offset.x, sphere_.offset.y, sphere_.offset.z } },
            { "Radius", sphere_.radius },
            { "ConnectToNext", sphere_.connectToNext },
            { "Enabled", sphere_.enabled }
        });
    }

    j_["Chains"] = nlohmann::json::array();
    for (const auto& chain_ : chains)
    {
        j_["Chains"].push_back({
            { "StartLift", chain_.startLift },
            { "StartCollisionWarmup", chain_.startCollisionWarmup },
            { "Name", chain_.name },
            { "Type", static_cast<int>(chain_.type) },
            { "RootNode", chain_.rootNodeName },
            { "TipNode", chain_.tipNodeName },
            { "Gravity", chain_.gravity },
            { "Damping", chain_.damping },
            { "Stiffness", chain_.stiffness },
            { "BendStiffness", chain_.bendStiffness },
            { "LateralStiffness", chain_.lateralStiffness },
            { "DiagonalStiffness", chain_.diagonalStiffness },
            { "TipStiffnessScale", chain_.tipStiffnessScale },
            { "RootRotationFollow", chain_.rootRotationFollow },
            { "SolverSubsteps", chain_.solverSubsteps },
            { "SolverIterations", chain_.solverIterations },
            { "ClothGroup", chain_.clothGroup },
            { "ClothOrder", chain_.clothOrder },
            { "Influence", chain_.influence },
            { "CollisionRadius", chain_.collisionRadius },
            { "CollideWithBodyColliders", chain_.collideWithBodyColliders },
            { "FootPoleNode", chain_.footPoleNodeName },
            { "FootMaxStepUp", chain_.footMaxStepUp },
            { "FootMaxStepDown", chain_.footMaxStepDown },
            { "FootHeightOffset", chain_.footHeightOffset },
            { "FootPositionSpeed", chain_.footPositionSpeed },
            { "FootRotationSpeed", chain_.footRotationSpeed },
            { "FootBendWeight", chain_.footBendWeight },
            { "FootSolverIterations", chain_.footSolverIterations },
            { "FootIncludeDynamicColliders", chain_.footIncludeDynamicColliders },
            { "FootAlignToGround", chain_.footAlignToGround },
            { "LookForwardAxis", { chain_.lookForwardAxis.x, chain_.lookForwardAxis.y, chain_.lookForwardAxis.z } },
            { "LookMaxYawDegrees", chain_.lookMaxYawDegrees },
            { "LookMaxPitchDegrees", chain_.lookMaxPitchDegrees },
            { "LookRootWeight", chain_.lookRootWeight },
            { "LookTipWeight", chain_.lookTipWeight },
            { "LookShieldShoulderYawDegrees", chain_.lookShieldShoulderYawDegrees },
            { "LookBlendSpeed", chain_.lookBlendSpeed },
            { "ShieldElbowWristRatio", chain_.shieldElbowWristRatio },
            { "ShieldSearchRadius", chain_.shieldSearchRadius },
            { "ShieldMaxYawDegrees", chain_.shieldMaxYawDegrees },
            { "ShieldMaxPitchDegrees", chain_.shieldMaxPitchDegrees },
            { "ShieldPoleNode", chain_.shieldPoleNodeName },
            { "ShieldBlendSpeed", chain_.shieldBlendSpeed },
            { "Enabled", chain_.enabled }
        });
    }
}

void IKMapComponent::Deserialize(const nlohmann::json& j_)
{
    // 旧データに無い項目は既定値で補い、読み込み後はResolve時にノードindexを再構築する。
    chains.clear();
    bodyCollisionSpheres.clear();
    showBodyCollisionShapes = j_.value("ShowBodyCollisionShapes", true);
    if (j_.contains("BodyCollisionShapeColor"))
    {
        bodyCollisionShapeColor = {
            j_["BodyCollisionShapeColor"][0],
            j_["BodyCollisionShapeColor"][1],
            j_["BodyCollisionShapeColor"][2],
            j_["BodyCollisionShapeColor"][3]
        };
    }
    if (j_.contains("BodyCollisionSpheres"))
    {
        for (const auto& sphereJson_ : j_["BodyCollisionSpheres"])
        {
            BodyCollisionSphere sphere_;
            sphere_.name = sphereJson_.value("Name", std::string("Head"));
            sphere_.nodeName = sphereJson_.value("Node", std::string());
            if (sphereJson_.contains("Offset"))
            {
                sphere_.offset = {
                    sphereJson_["Offset"][0],
                    sphereJson_["Offset"][1],
                    sphereJson_["Offset"][2]
                };
            }
            sphere_.radius = sphereJson_.value("Radius", 0.15f);
            sphere_.connectToNext = sphereJson_.value("ConnectToNext", false);
            sphere_.enabled = sphereJson_.value("Enabled", true);
            bodyCollisionSpheres.push_back(sphere_);
        }
    }
    if (!j_.contains("Chains"))
    {
        return;
    }
    for (const auto& chainJson_ : j_["Chains"])
    {
        IKChain chain_;
        chain_.name = chainJson_.value("Name", std::string("Hair"));
        chain_.type = static_cast<IK_TYPE>(chainJson_.value("Type", static_cast<int>(IK_TYPE::SPRING_BONE)));
        chain_.rootNodeName = chainJson_.value("RootNode", std::string());
        chain_.tipNodeName = chainJson_.value("TipNode", std::string());
        chain_.gravity = chainJson_.value("Gravity", 9.8f);
        chain_.damping = chainJson_.value("Damping", 0.88f);
        chain_.stiffness = chainJson_.value("Stiffness", 0.02f);
        chain_.bendStiffness = chainJson_.value("BendStiffness", 0.02f);
        chain_.lateralStiffness = chainJson_.value("LateralStiffness", 0.35f);
        chain_.diagonalStiffness = chainJson_.value("DiagonalStiffness", 0.15f);
        chain_.tipStiffnessScale = chainJson_.value("TipStiffnessScale", 0.2f);
        chain_.rootRotationFollow = chainJson_.value("RootRotationFollow", 0.7f);
        chain_.solverSubsteps = chainJson_.value("SolverSubsteps", 2);
        chain_.solverIterations = chainJson_.value("SolverIterations", 4);
        chain_.clothGroup = chainJson_.value("ClothGroup", 0);
        chain_.clothOrder = chainJson_.value("ClothOrder", 0);
        chain_.influence = chainJson_.value("Influence", 1.0f);
        chain_.collisionRadius = chainJson_.value("CollisionRadius", 0.02f);
        chain_.collideWithBodyColliders = chainJson_.value(
            "CollideWithBodyColliders", chainJson_.value("CollideWithOwnMesh", true));
        chain_.footPoleNodeName = chainJson_.value("FootPoleNode", std::string());
        chain_.footMaxStepUp = chainJson_.value("FootMaxStepUp", 0.45f);
        chain_.footMaxStepDown = chainJson_.value("FootMaxStepDown", 0.75f);
        chain_.footHeightOffset = chainJson_.value("FootHeightOffset", 0.03f);
        chain_.footPositionSpeed = chainJson_.value("FootPositionSpeed", 18.0f);
        chain_.footRotationSpeed = chainJson_.value("FootRotationSpeed", 14.0f);
        chain_.footBendWeight = chainJson_.value("FootBendWeight", 0.8f);
        chain_.footSolverIterations = chainJson_.value("FootSolverIterations", 8);
        chain_.footIncludeDynamicColliders = chainJson_.value("FootIncludeDynamicColliders", false);
        chain_.footAlignToGround = chainJson_.value("FootAlignToGround", true);
        if (chainJson_.contains("LookForwardAxis"))
        {
            chain_.lookForwardAxis = {
                chainJson_["LookForwardAxis"][0],
                chainJson_["LookForwardAxis"][1],
                chainJson_["LookForwardAxis"][2]
            };
        }
        chain_.lookMaxYawDegrees = chainJson_.value("LookMaxYawDegrees", 70.0f);
        chain_.lookMaxPitchDegrees = chainJson_.value("LookMaxPitchDegrees", 35.0f);
        chain_.lookRootWeight = chainJson_.value("LookRootWeight", 0.18f);
        chain_.lookTipWeight = chainJson_.value("LookTipWeight", 1.0f);
        chain_.lookShieldShoulderYawDegrees = chainJson_.value(
            "LookShieldShoulderYawDegrees", 18.0f);
        chain_.lookBlendSpeed = chainJson_.value("LookBlendSpeed", 8.0f);
        chain_.shieldElbowWristRatio = chainJson_.value("ShieldElbowWristRatio", 0.7f);
        chain_.shieldSearchRadius = chainJson_.value("ShieldSearchRadius", 3.0f);
        chain_.shieldMaxYawDegrees = chainJson_.value("ShieldMaxYawDegrees", 80.0f);
        chain_.shieldMaxPitchDegrees = chainJson_.value("ShieldMaxPitchDegrees", 55.0f);
        chain_.shieldPoleNodeName = chainJson_.value("ShieldPoleNode", std::string());
        chain_.shieldBlendSpeed = chainJson_.value("ShieldBlendSpeed", 10.0f);
        chain_.enabled = chainJson_.value("Enabled", true);
        chain_.startLift = chainJson_.value("StartLift", 0.08f);
        chain_.startCollisionWarmup = chainJson_.value("StartCollisionWarmup", 4);
        chains.push_back(chain_);
    }
}

IKMapComponent::IKChain& IKMapComponent::AddSpringChain(
    const std::string& name_, const std::string& rootNodeName_, const std::string& tipNodeName_)
{
    // コード側から標準のスプリングチェーンを登録するためのヘルパー。
    IKChain chain_;
    chain_.name = name_;
    chain_.type = IK_TYPE::SPRING_BONE;
    chain_.rootNodeName = rootNodeName_;
    chain_.tipNodeName = tipNodeName_;
    chains.push_back(chain_);
    return chains.back();
}

IKMapComponent::IKChain& IKMapComponent::AddFootChain(
    const std::string& name_,
    const std::string& rootNodeName_,
    const std::string& tipNodeName_)
{
    // 同名の足IKが既にある場合は再利用し、二重登録で設定が増えないようにする。
    const auto existingChain_ = std::find_if(
        chains.begin(),
        chains.end(),
        [&name_](const IKChain& chain_)
        {
            return chain_.type == IK_TYPE::FOOT && chain_.name == name_;
        });
    if (existingChain_ != chains.end())
    {
        return *existingChain_;
    }

    IKChain chain_;
    chain_.name = name_;
    chain_.type = IK_TYPE::FOOT;
    chain_.rootNodeName = rootNodeName_;
    chain_.tipNodeName = tipNodeName_;
    chain_.collideWithBodyColliders = false;
    chains.push_back(chain_);
    return chains.back();
}

IKMapComponent::IKChain& IKMapComponent::AddLookAtChain(
    const std::string& name_,
    const std::string& rootNodeName_,
    const std::string& tipNodeName_)
{
    // 視線IK用チェーンは物理衝突を使わないため、登録時にコリジョンを無効化しておく。
    const auto existingChain_ = std::find_if(
        chains.begin(),
        chains.end(),
        [&name_](const IKChain& chain_)
        {
            return chain_.type == IK_TYPE::LOOK_AT && chain_.name == name_;
        });
    if (existingChain_ != chains.end())
    {
        return *existingChain_;
    }

    IKChain chain_;
    chain_.name = name_;
    chain_.type = IK_TYPE::LOOK_AT;
    chain_.rootNodeName = rootNodeName_;
    chain_.tipNodeName = tipNodeName_;
    chain_.collideWithBodyColliders = false;
    chains.push_back(chain_);
    return chains.back();
}

IKMapComponent::IKChain& IKMapComponent::AddShieldBlockChain(
    const std::string& name_,
    const std::string& rootNodeName_,
    const std::string& tipNodeName_)
{
    const auto existingChain_ = std::find_if(
        chains.begin(),
        chains.end(),
        [&name_](const IKChain& chain_)
        {
            return chain_.type == IK_TYPE::SHIELD_BLOCK && chain_.name == name_;
        });
    if (existingChain_ != chains.end())
    {
        return *existingChain_;
    }

    IKChain chain_;
    chain_.name = name_;
    chain_.type = IK_TYPE::SHIELD_BLOCK;
    chain_.rootNodeName = rootNodeName_;
    chain_.tipNodeName = tipNodeName_;
    chain_.collideWithBodyColliders = false;
    chain_.shieldElbowWristRatio = 0.7f;
    chain_.shieldSearchRadius = 3.0f;
    chain_.shieldMaxYawDegrees = 80.0f;
    chain_.shieldMaxPitchDegrees = 55.0f;
    chain_.shieldBlendSpeed = 10.0f;
    chains.push_back(chain_);
    return chains.back();
}

IKMapComponent::IKChain& IKMapComponent::AddUpperBodyLeanChain(
    const std::string& name_,
    const std::string& rootNodeName_,
    const std::string& tipNodeName_)
{
    const auto existingChain_ = std::find_if(
        chains.begin(),
        chains.end(),
        [&name_](const IKChain& chain_)
        {
            return chain_.type == IK_TYPE::UPPER_BODY_LEAN && chain_.name == name_;
        });
    if (existingChain_ != chains.end())
    {
        return *existingChain_;
    }

    IKChain chain_;
    chain_.name = name_;
    chain_.type = IK_TYPE::UPPER_BODY_LEAN;
    chain_.rootNodeName = rootNodeName_;
    chain_.tipNodeName = tipNodeName_;
    chain_.collideWithBodyColliders = false;
    chains.push_back(chain_);
    return chains.back();
}


IKMapComponent::IKChain& IKMapComponent::AddDragonNeckChain(
    const std::string& name_,
    const std::string& rootNodeName_,
    const std::string& tipNodeName_)
{
    const auto existingChain_ = std::find_if(
        chains.begin(),
        chains.end(),
        [&name_](const IKChain& chain_)
        {
            return chain_.type == IK_TYPE::DRAGON_NECK && chain_.name == name_;
        });

    if (existingChain_ != chains.end())
    {
        return *existingChain_;
    }

    IKChain chain_;
    chain_.name = name_;
    chain_.type = IK_TYPE::DRAGON_NECK;
    chain_.rootNodeName = rootNodeName_;
    chain_.tipNodeName = tipNodeName_;
    chain_.collideWithBodyColliders = false;
    chain_.lookForwardAxis = { 0.0f, 0.0f, 1.0f };
    chain_.lookMaxYawDegrees = 55.0f;
    chain_.lookMaxPitchDegrees = 30.0f;
    chain_.lookRootWeight = 0.2f;
    chain_.lookTipWeight = 1.0f;

    chains.push_back(chain_);
    return chains.back();
}


IKMapComponent::IKChain& IKMapComponent::AddDragonTailChain(
    const std::string& name_,
    const std::string& rootNodeName_,
    const std::string& tipNodeName_)
{
    const auto existingChain_ = std::find_if(
        chains.begin(),
        chains.end(),
        [&name_](const IKChain& chain_)
        {
            return chain_.type == IK_TYPE::DRAGON_TAIL && chain_.name == name_;
        });

    if (existingChain_ != chains.end())
    {
        return *existingChain_;
    }

    IKChain chain_;
    chain_.name = name_;
    chain_.type = IK_TYPE::DRAGON_TAIL;
    chain_.rootNodeName = rootNodeName_;
    chain_.tipNodeName = tipNodeName_;
    chain_.collideWithBodyColliders = false;
    chain_.influence = 1.0f;

    chains.push_back(chain_);
    return chains.back();
}

IKMapComponent::IKChain* IKMapComponent::FindChain(const std::string& name_)
{
    const auto chainIterator_ = std::find_if(
        chains.begin(),
        chains.end(),
        [&name_](const IKChain& chain_)
        {
            return chain_.name == name_;
        });

    if (chainIterator_ == chains.end())
    {
        return nullptr;
    }
    return &(*chainIterator_);
}

const IKMapComponent::IKChain* IKMapComponent::FindChain(const std::string& name_) const
{
    const auto chainIterator_ = std::find_if(
        chains.begin(),
        chains.end(),
        [&name_](const IKChain& chain_)
        {
            return chain_.name == name_;
        });

    if (chainIterator_ == chains.end())
    {
        return nullptr;
    }
    return &(*chainIterator_);
}

bool IKMapComponent::ResolveChainByName(const std::string& name_)
{
    IKChain* chain_ = FindChain(name_);
    if (!chain_)
    {
        return false;
    }

    return ResolveChain(*chain_);
}

void IKMapComponent::ResetSimulation()
{
    // ノード解決、布制約、シミュレーション履歴を捨て、次フレームに現在のアニメーション姿勢から作り直す。
    clothConstraints.clear();
    clothConstraintsInitialized = false;
    for (auto& sphere_ : bodyCollisionSpheres)
    {
        sphere_.nodeIndex = -1;
    }
    for (auto& chain_ : chains)
    {
        chain_.nodeIndices.clear();
        chain_.segmentLengths.clear();
        chain_.bendLengths.clear();
        chain_.simulatedPositions.clear();
        chain_.previousPositions.clear();
        chain_.initialized = false;
    }
}
