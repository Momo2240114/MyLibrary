#include "sprite.hlsli"

cbuffer Viewport : register(b0)
{
    float2 inverseViewport;
    float2 padding;
};

[maxvertexcount(4)]
void main(point VS_OUT input[1], inout TriangleStream<VS_OUT> stream)
{
    const float2 corners[4] = {float2(-1, -1), float2(-1, 1), float2(1, -1), float2(1, 1)};
    // Sprite VSの未使用成分に、粒子の回転角と半サイズを渡す。
    float sine, cosine;
    sincos(input[0].position.z, sine, cosine);
    for (uint i = 0; i < 4; ++i)
    {
        const float2 offset = corners[i] * input[0].texcoord;
        const float2 rotated = float2(offset.x * cosine - offset.y * sine, offset.x * sine + offset.y * cosine);
        const float2 pixel = input[0].position.xy + rotated;
        VS_OUT output;
        output.position = float4(pixel.x * inverseViewport.x * 2 - 1, 1 - pixel.y * inverseViewport.y * 2, 0, 1);
        output.color = input[0].color;
        output.texcoord = corners[i] * 0.5 + 0.5;
        stream.Append(output);
    }
}
