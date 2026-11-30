Texture2D SceneTexture : register(t0);
Texture2D VignetteTexture : register(t1);
SamplerState LinearClampSampler : register(s0);
SamplerState LinearWrapSampler : register(s1);

cbuffer CbVignette : register(b0)
{
    float2 screenSize;
    float2 center;
    float4 color;
    int enabled;
    float intensity;
    float smoothness;
    float rounded;
    float roundness;
    float opacity;
    float damageOpacity;
    float padding;
    float4 textureParams;
    float4 hatchParams;
}

struct VS_OUT
{
    float4 position : SV_POSITION;
    float2 texcoord : TEXCOORD0;
};

float4 main(VS_OUT input_) : SV_TARGET
{
    float4 sceneColor_ = SceneTexture.Sample(LinearClampSampler, input_.texcoord);
    const float2 radial_ = input_.texcoord - 0.5f;
    const float edgeStrength_ = smoothstep(0.30f, 0.62f, length(radial_));
    const float separation_ = edgeStrength_ * ((enabled != 0 ? saturate(opacity) : 0.0f) + damageOpacity * 5.5f);
    if (separation_ > 0.001f)
    {
        const float2 offset_ = radial_ * separation_ * 0.003f;
        sceneColor_.r = SceneTexture.Sample(LinearClampSampler, input_.texcoord + offset_).r;
        sceneColor_.b = SceneTexture.Sample(LinearClampSampler, input_.texcoord - offset_).b;
    }
    if (enabled != 0 && opacity > 0.0f)
    {
        float2 distance_ = abs(input_.texcoord - center) * intensity;
        float aspect_ = screenSize.x / max(screenSize.y, 1.0f);
        distance_.x *= lerp(1.0f, aspect_, saturate(rounded));
        distance_ = pow(saturate(distance_), max(roundness, 0.001f));

        float vignetteFactor_ = pow(saturate(1.0f - dot(distance_, distance_)), max(smoothness, 0.001f));
        float edgeMask_ = 1.0f - vignetteFactor_;
        if (textureParams.w > 0.5f)
        {
            float pattern_ = VignetteTexture.Sample(LinearWrapSampler, input_.texcoord * textureParams.xy).r;
            edgeMask_ *= lerp(1.0f, pattern_, saturate(textureParams.z));
        }
        float vignetteAmount_ = saturate(opacity) * edgeMask_;
        sceneColor_.rgb = lerp(sceneColor_.rgb, sceneColor_.rgb * color.rgb, vignetteAmount_);
        if (hatchParams.x > 0.0f)
        {
            float line_ = abs(frac((input_.position.x + input_.position.y) * 0.08f * max(hatchParams.y, 0.01f)) - 0.5f);
            float hatch_ = 1.0f - smoothstep(0.04f, 0.10f, line_);
            sceneColor_.rgb *= 1.0f - hatch_ * saturate(hatchParams.x) * vignetteAmount_ * 0.55f;
        }
    }
    if (damageOpacity > 0.0f)
    {
        float2 edgeDistance_ = abs(input_.texcoord - 0.5f) * 2.0f;
        float edge_ = smoothstep(0.62f, 1.0f, max(edgeDistance_.x, edgeDistance_.y));
        sceneColor_.rgb = lerp(sceneColor_.rgb, float3(0.65f, 0.12f, 0.16f), edge_ * damageOpacity);
    }
    return sceneColor_;
}
