#pragma once

#include "DirectXMath.h"
#include "Engine/Physics/ColliderComponent.h"
#include "Engine/Physics/Collision.h"

class CollisionMath {
public:
    // --- 補助関数 ---
    static float Clamp(float n, float min, float max)
    {
        return (std::max)(min, (std::min)(n, max));
    }

    static DirectX::XMVECTOR ClosestPointOnSegment(DirectX::XMVECTOR P, DirectX::XMVECTOR A, DirectX::XMVECTOR B)
    {
        DirectX::XMVECTOR AB = DirectX::XMVectorSubtract(B, A);
        float t = DirectX::XMVectorGetX(DirectX::XMVector3Dot(DirectX::XMVectorSubtract(P, A), AB)) /
            DirectX::XMVectorGetX(DirectX::XMVector3Dot(AB, AB));
        return DirectX::XMVectorAdd(A, DirectX::XMVectorScale(AB, Clamp(t, 0.0f, 1.0f)));
    }

    // --- 1. 球 vs 球 ---
    static CollisionManifold SphereVsSphere(const Sphere& a, const Sphere& b) {
        CollisionManifold m;
        DirectX::XMVECTOR diff = DirectX::XMVectorSubtract(b.center, a.center);
        float dist = DirectX::XMVectorGetX(DirectX::XMVector3Length(diff));
        float radiusSum = a.radius + b.radius;
        if (dist < radiusSum) {
            m.isHit = true;
            m.depth = radiusSum - dist;
            m.normal = (dist > 0.0001f) ? DirectX::XMVector3Normalize(diff) : DirectX::XMVectorSet(0, 1, 0, 0);
        }
        return m;
    }

    // --- 2. OBB vs 球 ---
    static CollisionManifold OBBVsSphere(const OBB& a, const Sphere& b) {
        CollisionManifold m;
        // 箱のローカル空間に球の中心を変換
        DirectX::XMVECTOR d = DirectX::XMVectorSubtract(b.center, a.center);
        DirectX::XMVECTOR closest = a.center;
        for (int i = 0; i < 3; ++i) {
            float dist = DirectX::XMVectorGetX(DirectX::XMVector3Dot(d, a.axes[i]));
            dist = Clamp(dist, -a.halfSize[i], a.halfSize[i]);
            closest = DirectX::XMVectorAdd(closest, DirectX::XMVectorScale(a.axes[i], dist));
        }
        DirectX::XMVECTOR diff = DirectX::XMVectorSubtract(b.center, closest);
        float distSq = DirectX::XMVectorGetX(DirectX::XMVector3LengthSq(diff));
        if (distSq < b.radius * b.radius) {
            float dLen = sqrtf(distSq);
            m.isHit = true;
            m.depth = b.radius - dLen;
            m.normal = (dLen > 0.0001f) ? DirectX::XMVector3Normalize(diff) : DirectX::XMVectorSet(0, 1, 0, 0);
        }
        return m;
    }

    // --- 3. OBB vs OBB (分離軸定理 SAT) ---
    static CollisionManifold OBBVsOBB(const OBB& a, const OBB& b) {
        CollisionManifold m;
        m.depth = FLT_MAX;
        DirectX::XMVECTOR toCenter = DirectX::XMVectorSubtract(b.center, a.center);

        // 判定すべき15軸のリストを作成
        std::vector<DirectX::XMVECTOR> testAxes;
        for (int i = 0; i < 3; ++i)
        {
            testAxes.push_back(a.axes[i]);
            testAxes.push_back(b.axes[i]);
        }
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) {
                testAxes.push_back(DirectX::XMVector3Cross(a.axes[i], b.axes[j]));
            }
        }

        for (auto& axis : testAxes) {
            float lenSq = DirectX::XMVectorGetX(DirectX::XMVector3LengthSq(axis));
            if (lenSq < 0.001f)
            {
                continue;
            }
            DirectX::XMVECTOR L = DirectX::XMVector3Normalize(axis);

            // 投影範囲の計算
            auto GetProjectedRadius = [](const OBB& obb, DirectX::XMVECTOR L) {
                float r = 0;
                for (int i = 0; i < 3; ++i)
                {
                    r += obb.halfSize[i] * fabsf(DirectX::XMVectorGetX(DirectX::XMVector3Dot(obb.axes[i], L)));
                }
                return r;
                };

            float ra = GetProjectedRadius(a, L);
            float rb = GetProjectedRadius(b, L);
            float d = fabsf(DirectX::XMVectorGetX(DirectX::XMVector3Dot(toCenter, L)));

            float overlap = ra + rb - d;
            if (overlap <= 0)
            {
                return { false }; // 隙間があれば即終了
            }

            if (overlap < m.depth) {
                m.depth = overlap;
                m.normal = L;
            }
        }
        m.isHit = true;
        if (DirectX::XMVectorGetX(DirectX::XMVector3Dot(toCenter, m.normal)) < 0)
        {
            m.normal = DirectX::XMVectorNegate(m.normal);
        }
        return m;
    }

    // --- 4. カプセル vs 球 ---
    static CollisionManifold CapsuleVsSphere(const Capsule& a, const Sphere& b) {
        Sphere tempSphere = { ClosestPointOnSegment(b.center, a.p0, a.p1), a.radius };
        return SphereVsSphere(tempSphere, b);
    }

    // --- 5. カプセル vs カプセル ---
    static CollisionManifold CapsuleVsCapsule(const Capsule& a, const Capsule& b) {
        using namespace DirectX;

        const XMVECTOR segmentA_ = XMVectorSubtract(a.p1, a.p0);
        const XMVECTOR segmentB_ = XMVectorSubtract(b.p1, b.p0);
        const XMVECTOR startDelta_ = XMVectorSubtract(a.p0, b.p0);
        const float lengthSqA_ = XMVectorGetX(XMVector3Dot(segmentA_, segmentA_));
        const float lengthSqB_ = XMVectorGetX(XMVector3Dot(segmentB_, segmentB_));
        const float projectionA_ = XMVectorGetX(XMVector3Dot(segmentA_, startDelta_));
        const float projectionB_ = XMVectorGetX(XMVector3Dot(segmentB_, startDelta_));
        constexpr float SEGMENT_LENGTH_SQ_EPSILON = 0.000001f;

        float parameterA_ = 0.0f;
        float parameterB_ = 0.0f;
        if (lengthSqA_ <= SEGMENT_LENGTH_SQ_EPSILON)
        {
            if (lengthSqB_ > SEGMENT_LENGTH_SQ_EPSILON)
            {
                parameterB_ = Clamp(projectionB_ / lengthSqB_, 0.0f, 1.0f);
            }
        }
        else if (lengthSqB_ <= SEGMENT_LENGTH_SQ_EPSILON)
        {
            parameterA_ = Clamp(-projectionA_ / lengthSqA_, 0.0f, 1.0f);
        }
        else
        {
            const float dot_ = XMVectorGetX(XMVector3Dot(segmentA_, segmentB_));
            const float denominator_ = lengthSqA_ * lengthSqB_ - dot_ * dot_;
            if (denominator_ > SEGMENT_LENGTH_SQ_EPSILON * lengthSqA_ * lengthSqB_)
            {
                parameterA_ = Clamp((dot_ * projectionB_ - lengthSqB_ * projectionA_) / denominator_, 0.0f, 1.0f);
            }

            // Bの最近点が端点に制限されたときは、その端点を基準にAの最近点を求め直す。
            parameterB_ = (dot_ * parameterA_ + projectionB_) / lengthSqB_;
            if (parameterB_ < 0.0f)
            {
                parameterB_ = 0.0f;
                parameterA_ = Clamp(-projectionA_ / lengthSqA_, 0.0f, 1.0f);
            }
            else if (parameterB_ > 1.0f)
            {
                parameterB_ = 1.0f;
                parameterA_ = Clamp((dot_ - projectionA_) / lengthSqA_, 0.0f, 1.0f);
            }
        }

        const XMVECTOR closestA_ = XMVectorAdd(a.p0, XMVectorScale(segmentA_, parameterA_));
        const XMVECTOR closestB_ = XMVectorAdd(b.p0, XMVectorScale(segmentB_, parameterB_));
        return SphereVsSphere({ closestA_, a.radius }, { closestB_, b.radius });
    }

    // --- 6. OBB vs カプセル ---
    static CollisionManifold OBBVsCapsule(const OBB& a, const Capsule& b) {
        using namespace DirectX;

        // 1. カプセルの線分をOBBのローカル空間に変換
        auto TransformToLocal = [&](XMVECTOR worldPos) {
            XMVECTOR rel = XMVectorSubtract(worldPos, a.center);
            return XMVectorSet(
                XMVectorGetX(XMVector3Dot(rel, a.axes[0])),
                XMVectorGetX(XMVector3Dot(rel, a.axes[1])),
                XMVectorGetX(XMVector3Dot(rel, a.axes[2])), 0);
            };

        XMVECTOR localP0 = TransformToLocal(b.p0);
        XMVECTOR localP1 = TransformToLocal(b.p1);

        // 2. ローカル空間(AABB)における線分上の最近傍点Qを求める
        // 線分を細かく分割して判定するか、厳密な最短距離計算を行います。
        // ここでは実用的な精度を出すため、線分上の最近傍点を探索。
        XMVECTOR bestQ = localP0;
        float minDistSq = FLT_MAX;

        // 線分を分割してAABBに最も近い点を探す（簡易実装：ステップ数を増やすと精度UP）
        const int SAMPLES = 4;
        for (int i = 0; i <= SAMPLES; ++i) {
            XMVECTOR P = XMVectorLerp(localP0, localP1, (float)i / SAMPLES);
            // AABB(中心0, halfSize)へのクランプ
            XMVECTOR Q = XMVectorSet(
                Clamp(XMVectorGetX(P), -a.halfSize[0], a.halfSize[0]),
                Clamp(XMVectorGetY(P), -a.halfSize[1], a.halfSize[1]),
                Clamp(XMVectorGetZ(P), -a.halfSize[2], a.halfSize[2]), 0);

            float dSq = XMVectorGetX(XMVector3LengthSq(XMVectorSubtract(P, Q)));
            if (dSq < minDistSq)
            {
                minDistSq = dSq;
                bestQ = Q;
            }
        }

        // 3. ローカルの最短点Qをワールドに戻す
        XMVECTOR worldQ = a.center;
        for (int i = 0; i < 3; ++i)
        {
            worldQ = XMVectorAdd(worldQ, XMVectorScale(a.axes[i], XMVectorGetByIndex(bestQ, i)));
        }

        // 4. カプセルの線分上でworldQに最も近い点Paを求め、球判定
        XMVECTOR Pa = ClosestPointOnSegment(worldQ, b.p0, b.p1);

        CollisionManifold m = SphereVsSphere({ worldQ, 0.0f }, { Pa, b.radius });


        // OBB側の厚みはないので、最後にカプセル半径分だけdepthを調整
        // (※厳密にはOBB内の最近傍点Qを球とする判定)
        return m;
    }
};