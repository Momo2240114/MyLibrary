#include "Foliage.hlsli"

Texture2D baseMap : register(t0);
SamplerState baseSampler : register(s0);

float4 main(FoliagePixel input_) : SV_TARGET
{
    const float4 color_ = baseMap.Sample(baseSampler, input_.uv) * baseColor;
    clip(color_.a - style.y);

    const float3 normal_ = input_.normal * rsqrt(max(dot(input_.normal, input_.normal), 1.0e-12));
    const float light_ = saturate(abs(dot(normal_, lightDirection.xyz)));
    float ramp_ = light_;
    if (style.z > 1.0)
    {
        ramp_ = saturate(floor(light_ * style.z) / (style.z - 1.0));
    }
    else if (style.z == 1.0)
    {
        ramp_ = 1.0;
    }
    const float rootShade_ = lerp(0.7, 1.0, saturate(input_.height * 4.0));
    return float4(color_.rgb * rootShade_ * lerp(style.w, 1.0, ramp_), 1.0);
}
