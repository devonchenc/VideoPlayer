struct VertexShaderOutput
{
    float4 position : SV_POSITION;
    float2 texcoord : TEXCOORD0;
};

Texture2D<float>  g_yTexture  : register(t0);
Texture2D<float2> g_uvTexture : register(t1);
SamplerState g_sampler : register(s0);

float4 PSMain(VertexShaderOutput input) : SV_TARGET
{
    float y = g_yTexture.Sample(g_sampler, input.texcoord);
    float2 uv = g_uvTexture.Sample(g_sampler, input.texcoord);

    // Convert YUV to RGB (BT.709 Limited Range)
    float Y = 1.164383 * (y - 0.0625);
    float U = uv.x - 0.5;
    float V = uv.y - 0.5;

    float3 rgb;
    rgb.r = Y + 1.5748 * V;
    rgb.g = Y - 0.187324 * U - 0.468124 * V;
    rgb.b = Y + 1.8556 * U;

    return float4(saturate(rgb), 1.0);
}
