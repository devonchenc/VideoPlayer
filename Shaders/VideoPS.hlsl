struct VertexShaderOutput
{
    float4 position : SV_POSITION;
    float2 texcoord : TEXCOORD0;
};

Texture2DArray<float>  g_yTexture  : register(t0);
Texture2DArray<float2> g_uvTexture : register(t1);
SamplerState g_sampler : register(s0);

cbuffer ColorConversionParams : register(b0)
{
    float4 yuvScaleOffset;   // x: yOffset, y: yScale, z: uvOffset, w: uvScale
    float4 matrixRow0;
    float4 matrixRow1;
    float4 matrixRow2;    
    uint arraySlice;
    uint3 padding;
}

float4 PSMain(VertexShaderOutput input) : SV_TARGET
{
    float3 uvw = float3(input.texcoord, arraySlice);
    float y = g_yTexture.Sample(g_sampler, uvw);
    float2 uv = g_uvTexture.Sample(g_sampler, uvw);

    float3 yuv = float3((y - yuvScaleOffset.x) * yuvScaleOffset.y, (uv - yuvScaleOffset.z) * yuvScaleOffset.w);

    float3 rgb;
    rgb.r = dot(matrixRow0.xyz, yuv);
    rgb.g = dot(matrixRow1.xyz, yuv);
    rgb.b = dot(matrixRow2.xyz, yuv);

    return float4(saturate(rgb), 1.0);
}
