// =============================================================================
// BlueDump - Dual Kawase Blur: Upsample Pass (HLSL ps_5_0 / vs_5_0)
// =============================================================================
// Marius Bjorge Dual Kawase blur upsample filter.
// Takes 8 bilinear samples: 4 diagonal taps (weight 2 each) + 4 axial taps (weight 1 each)
// divided by 12.0 for smooth, wide, high-fidelity diffusion without blockiness.
// =============================================================================

Texture2D    tInput   : register(t0);
SamplerState sSampler : register(s0);

cbuffer UpsampleParams : register(b0)
{
    float2 u_resolution;    // Output target resolution in pixels
    float2 u_halfPixel;     // 0.5f / input resolution
    float  u_offset;        // Kawase offset multiplier (typically 1.0 to 2.5)
    float  u_alpha;         // Output alpha / blend weight multiplier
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
    float2 d = u_halfPixel * u_offset;

    // 8-tap Dual Kawase Upsample Filter
    // 4 Diagonal taps weighted at 2.0 each
    float4 sum = 0.0f;
    sum += tInput.Sample(sSampler, uv + float2(-d.x, -d.y)) * 2.0f;
    sum += tInput.Sample(sSampler, uv + float2(+d.x, -d.y)) * 2.0f;
    sum += tInput.Sample(sSampler, uv + float2(-d.x, +d.y)) * 2.0f;
    sum += tInput.Sample(sSampler, uv + float2(+d.x, +d.y)) * 2.0f;

    // 4 Axial taps weighted at 1.0 each (at 2x offset)
    sum += tInput.Sample(sSampler, uv + float2(-d.x * 2.0f, 0.0f));
    sum += tInput.Sample(sSampler, uv + float2(+d.x * 2.0f, 0.0f));
    sum += tInput.Sample(sSampler, uv + float2(0.0f, -d.y * 2.0f));
    sum += tInput.Sample(sSampler, uv + float2(0.0f, +d.y * 2.0f));

    float4 color = sum * (1.0f / 12.0f);
    color.a *= u_alpha;

    return color;
}
