cbuffer FoliageConstants : register(b0)
{
    row_major float4x4 model;
    row_major float4x4 viewProjection;
    float4 baseColor;
    float4 wind;
    float4 style;
    float4 lightDirection;
};

struct FoliagePixel
{
    float4 position : SV_POSITION;
    float2 uv : TEXCOORD0;
    float height : TEXCOORD1;
    float3 normal : TEXCOORD2;
};
