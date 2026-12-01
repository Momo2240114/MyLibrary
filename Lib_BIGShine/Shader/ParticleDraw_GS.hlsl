#include "ParticleCommon.hlsli"

StructuredBuffer<Particle> particleDataBuffer : register(t9);
StructuredBuffer<ParticleHeader> particleHeaderBuffer : register(t10);
StructuredBuffer<float4> trailHistoryBuffer : register(t11);

// Billboard 4頂点と、現在位置と履歴点それぞれの両端の頂点を出力する。
[maxvertexcount(4 + (PARTICLE_TRAIL_HISTORY_COUNT + 1) * 2)]
void main(point VS_OUT input[1], inout TriangleStream<GS_OUT> outStream)
{
    uint headerIndex = input[0].vertexID;
    ParticleHeader header = particleHeaderBuffer[headerIndex];
    if (header.alive == 0)
    {
        return;
    }

    Particle p = particleDataBuffer[header.particleIndex];

    float4 centerWorld = mul(float4(0.0f, 0.0f, 0.0f, 1.0f), invViewProjection);
    float4 rightWorld = mul(float4(1.0f, 0.0f, 0.0f, 1.0f), invViewProjection);
    float4 upWorld = mul(float4(0.0f, 1.0f, 0.0f, 1.0f), invViewProjection);
    centerWorld.xyz /= centerWorld.w;
    rightWorld.xyz /= rightWorld.w;
    upWorld.xyz /= upWorld.w;

    float3 right = normalize(rightWorld.xyz - centerWorld.xyz);
    float3 up = normalize(upWorld.xyz - centerWorld.xyz);
    float3 cameraForward = normalize(cross(right, up));

    float lifeRate = saturate(p.parameter.y / max(p.parameter.z, 0.0001f));
    float age = max(p.parameter.z - p.parameter.y, 0.0f);
    float sizeProgress = p.scale.w > 0.0f ? saturate(age / max(p.scale.w, 0.0001f)) : 1.0f - lifeRate;
    float size = lerp(p.scale.x, p.scale.z, sizeProgress);
    float renderType = p.parameter.w;

    [branch]
    if (useTrail != 0 && header.trailState != 0 && size > 0.0f)
    {
        const uint baseIndex_ = header.particleIndex * PARTICLE_TRAIL_HISTORY_COUNT;
        const uint sampleCount_ = header.trailState / PARTICLE_TRAIL_HISTORY_COUNT;
        const uint nextIndex_ = header.trailState % PARTICLE_TRAIL_HISTORY_COUNT;
        float4 points_[PARTICLE_TRAIL_HISTORY_COUNT + 1];
        float4 newerSample_ = float4(p.position.xyz, age);
        // 動的インデックス経由で SV_POSITION に渡すため、FXC が全要素の初期化を確認できる形にする。
        [unroll]
        for (uint i_ = 0u; i_ <= PARTICLE_TRAIL_HISTORY_COUNT; ++i_)
        {
            points_[i_] = newerSample_;
        }
        uint pointCount_ = 1u;
        const float oldestAge_ = age - trailDuration;

        [loop]
        for (uint i_ = 0u; i_ < sampleCount_; ++i_)
        {
            const uint index_ = (nextIndex_ + PARTICLE_TRAIL_HISTORY_COUNT - 1u - i_) % PARTICLE_TRAIL_HISTORY_COUNT;
            float4 sample_ = trailHistoryBuffer[baseIndex_ + index_];
            const bool reachedTail_ = sample_.w <= oldestAge_;
            if (reachedTail_)
            {
                // 履歴点の間で表示時間を使い切る場合は、その位置まで補間する。
                const float fraction_ = saturate((oldestAge_ - sample_.w) / max(newerSample_.w - sample_.w, 0.000001f));
                sample_.xyz = lerp(sample_.xyz, newerSample_.xyz, fraction_);
                sample_.w = oldestAge_;
            }
            newerSample_ = sample_;

            const float3 delta_ = sample_.xyz - points_[pointCount_ - 1u].xyz;
            if (dot(delta_, delta_) > PARTICLE_TRAIL_MIN_DISTANCE_SQ)
            {
                points_[pointCount_++] = sample_;
            }
            if (reachedTail_)
            {
                break;
            }
        }

        if (pointCount_ > 1u)
        {
            const float visibleDuration_ = max(age - points_[pointCount_ - 1u].w, 0.000001f);
            float3 previousSide_ = right;
            [loop]
            for (uint i_ = 0u; i_ < pointCount_; ++i_)
            {
                const uint before_ = max(i_, 1u) - 1u;
                const uint after_ = min(i_ + 1u, pointCount_ - 1u);
                const float3 tangent_ = points_[after_].xyz - points_[before_].xyz;
                float3 side_ = cross(tangent_, cameraForward);
                const float sideLengthSq_ = dot(side_, side_);
                side_ = sideLengthSq_ > PARTICLE_TRAIL_MIN_DISTANCE_SQ
                    ? side_ * rsqrt(sideLengthSq_) : previousSide_;
                if (i_ > 0u && dot(side_, previousSide_) < 0.0f)
                {
                    side_ = -side_;
                }
                previousSide_ = side_;

                const float lengthRate_ = saturate((age - points_[i_].w) / visibleDuration_);
                const float halfWidth_ = size * trailWidthScale * 0.5f * (1.0f - lengthRate_);
                const float3 offset_ = side_ * halfWidth_;
                [unroll]
                for (uint edge_ = 0u; edge_ < 2u; ++edge_)
                {
                    const float3 position_ = points_[i_].xyz + (edge_ == 0u ? -offset_ : offset_);
                    GS_OUT output_ = (GS_OUT)0;
                    output_.pos = mul(float4(position_, 1.0f), viewProjection);
                    output_.color = p.color;
                    output_.localTex = float2((float)edge_, lengthRate_);
                    output_.lifeRate = 1.0f - lifeRate;
                    output_.isTrail = 1u;
                    outStream.Append(output_);
                }
            }
            outStream.RestartStrip();
        }
    }

    // Render Type 1: stretched billboard. Velocity direction is used as long axis.
    if (renderType > 0.5f && dot(p.velocity.xyz, p.velocity.xyz) > 0.0001f)
    {
        up = normalize(p.velocity.xyz);
        float3 stretchedRight = cross(up, cameraForward);
        right = dot(stretchedRight, stretchedRight) > 0.0001f ? normalize(stretchedRight) : right;
        up = normalize(cross(cameraForward, right));
    }

    float s = sin(p.rotation);
    float c = cos(p.rotation);

    float2 offsets[4] = {
        float2(-0.5f, -0.5f),
        float2( 0.5f, -0.5f),
        float2(-0.5f,  0.5f),
        float2( 0.5f,  0.5f)
    };
    float2 uvs[4] = {
        float2(0, 1),
        float2(1, 1),
        float2(0, 0),
        float2(1, 0)
    };

    [unroll]
    for (uint i = 0; i < 4; ++i)
    {
        float2 local;
        local.x = offsets[i].x * c - offsets[i].y * s;
        local.y = offsets[i].x * s + offsets[i].y * c;

        float width = size;
        float height = size;
        if (renderType > 0.5f)
        {
            width = size * 0.5f;
            height = min(stretchMax, max(size, length(p.velocity.xyz) * max(stretchScale, 0.0f) + size));
        }

        float3 worldPos = p.position.xyz + right * local.x * width + up * local.y * height;

        GS_OUT output = (GS_OUT)0;
        output.pos = mul(float4(worldPos, 1.0f), viewProjection);
        output.color = p.color;
        output.tex = p.texcoord.xy + p.texcoord.zw * uvs[i];
        output.lifeRate = 1.0f - lifeRate;
        output.localTex = uvs[i];
        output.isTrail = 0u;
        outStream.Append(output);
    }
    outStream.RestartStrip();
}
