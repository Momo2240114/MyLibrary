#include "Foliage.hlsli"

struct FoliageVertex
{
    float3 position : POSITION;
    float3 normal : NORMAL;
    float2 uv : TEXCOORD0;
    float4 instanceRow0 : INSTANCE0;
    float4 instanceRow1 : INSTANCE1;
    float4 instanceRow2 : INSTANCE2;
    float4 instanceRow3 : INSTANCE3;
    float4 bend : BEND;
};

FoliagePixel main(FoliageVertex input_)
{
    const float4x4 instanceTransform_ = float4x4(
        input_.instanceRow0, input_.instanceRow1, input_.instanceRow2, input_.instanceRow3);
    float4 local_ = mul(float4(input_.position, 1.0), model);
    local_.y *= style.x;
    float4 position_ = mul(local_, instanceTransform_);

    // 高さを斜面の法線に沿って測り、根元を固定したまま HitBox の方向へ倒す。
    const float3 up_ = normalize(input_.instanceRow1.xyz);
    const float height_ = max(dot(position_.xyz - input_.instanceRow3.xyz, up_), 0.0);
    const float phase_ = dot(input_.instanceRow3.xz, wind.zw * 0.8) - wind.x;
    const float gust_ = 0.55 + 0.35 * sin(phase_) + 0.10 * sin(phase_ * 1.8);
    position_.xz += wind.zw * (height_ * height_ * gust_ * wind.y);
    position_.xz += input_.bend.xz * (height_ * 1.5);
    position_.xyz -= up_ * (input_.bend.y * height_ * 0.85);

    FoliagePixel output_;
    output_.position = mul(position_, viewProjection);
    output_.uv = input_.uv;
    output_.height = height_;
    float3 normal_ = mul(input_.normal, (float3x3)model);
    normal_.y /= style.x;
    output_.normal = mul(normal_, (float3x3)instanceTransform_);
    return output_;
}
