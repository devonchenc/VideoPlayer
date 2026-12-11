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
    float4 yuvScaleOffset;  // x: yOffset, y: yScale, z: uvOffset, w: uvScale
    float4 matrixRow0;      // w: transferType
    float4 matrixRow1;
    float4 matrixRow2;    
    uint arraySlice;
    uint3 padding;
}

float3 HLGToLinear(float3 E)
{
    const float a = 0.17883277f;
    const float b = 0.28466892f;
    const float c = 0.55991073f;

    E = saturate(E);

    float3 low = (E * E) / 3.0f;
    float3 high = (exp((E - c) / a) + b) / 12.0f;

    return (E <= 0.5f) ? low : high;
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

    if (matrixRow0.w > 1.5f)    // HLG
    {
        // HLG inverse OETF
        float3 linear2020 = HLGToLinear(rgb);

        // Convert BT.2020 to BT.709
        static const float3x3 bt2020To709 = float3x3(
            1.6605f, -0.5876f, -0.0728f,
            -0.1246f, 1.1329f, -0.0083f,
            -0.0182f, -0.1006f, 1.1187f
        );

        float3 linear709 = mul(bt2020To709, linear2020);

        // Convert linear RGB to approximate SDR gamma
        rgb = pow(saturate(linear709), 1.0f / 2.2f);
    }

    return float4(saturate(rgb), 1.0f);
}
