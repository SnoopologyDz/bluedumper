// =============================================================================
// BlueDump - Dual Kawase Blur: Downsample Pass (HLSL ps_5_0 / vs_5_0)
// =============================================================================
// Marius Bjorge Dual Kawase blur downsample filter.
// Takes 5 bilinear samples: center (weight 4) + 4 corner taps (weight 1 each)
// divided by 8 to avoid box artifacts and prevent high-frequency aliasing.
// =============================================================================

Texture2D    tInput   : register(t0);
SamplerState sSampler : register(s0);

cbuffer DownsampleParams : register(b0)
{
    float2 u_resolution;    // Output target resolution in pixels
    float2 u_halfPixel;     // 0.5f / input resolution
    float  u_offset;        // Kawase offset multiplier (typically 1.0)
    float  u_prefilter;     // Optional prefilter threshold factor
};

struct VSInput
{
    uint vertexID : SV_VertexID;
};

struct PSInput
{
    float4 position : SV_POSITION;
    float2 uv       : TEXCOORD0;
};

// Procedural fullscreen triangle covering [-1, 1] clip space
PSInput VSMain(VSInput input)
{
    PSInput output;
    output.uv = float2((input.vertexID == 1) ? 2.0f : 0.0f,
                       (input.vertexID == 2) ? 2.0f : 0.0f);
    output.position = float4(output.uv.x * 2.0f - 1.0f,
                             1.0f - output.uv.y * 2.0f,
                             0.0f, 1.0f);
    return output;
}

float4 PSMain(PSInput input) : SV_TARGET
{
    float2 uv = input.uv;
    float2 offset = u_halfPixel * u_offset;

    // 5-tap Dual Kawase Downsample
    // Center sample weighted at 4.0
    float4 sum = tInput.Sample(sSampler, uv) * 4.0f;

    // 4 corner samples at half-pixel offset weighted at 1.0 each
    sum += tInput.Sample(sSampler, uv + float2(-offset.x, -offset.y));
    sum += tInput.Sample(sSampler, uv + float2(+offset.x, -offset.y));
    sum += tInput.Sample(sSampler, uv + float2(-offset.x, +offset.y));
    sum += tInput.Sample(sSampler, uv + float2(+offset.x, +offset.y));

    float4 result = sum * 0.125f; // sum / 8.0f

    // Soft clamp / prefilter if enabled
    if (u_prefilter > 0.0f)
    {
        result.rgb = min(result.rgb, float3(2.0f, 2.0f, 2.0f));
    }

    return result;
}
