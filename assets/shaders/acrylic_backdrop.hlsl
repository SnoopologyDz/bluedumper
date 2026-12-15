// =============================================================================
// BlueDump - Internal Frosted Acrylic Backdrop Shader (HLSL ps_5_0 / vs_5_0)
// =============================================================================
// Fallback background generator when desktop capture is disabled or unavailable.
// Creates a rich obsidian dark frosted acrylic backdrop with:
// - Multi-point cyber-violet & cyan ambient gradient illumination
// - Film-grade micro-grain dither to eliminate 8-bit banding
// - Smooth radial vignette falloff
// - Gentle time-based ambient luminance shimmer
// =============================================================================

cbuffer AcrylicParams : register(b0)
{
    float2 u_resolution;        // Viewport resolution in pixels
    float  u_time;              // Animation time in seconds
    float  u_noiseIntensity;    // Noise intensity (typically 0.015 - 0.035)
    float4 u_baseColor;         // Deep obsidian background (#0a0c12)
    float4 u_accentViolet;      // Ambient violet glow (#8b5cf6 / dark violet)
    float4 u_accentCyan;        // Ambient cyan glow (#06b6d4 / deep teal)
    float  u_vignetteStrength;  // Vignette intensity (e.g. 0.45)
    float  u_vignetteRadius;    // Vignette start radius (e.g. 0.75)
    float2 u_padding;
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

// Interleaved Gradient Noise (IGN) for authentic matte acrylic dither
float interleavedGradientNoise(float2 screenPos)
{
    return frac(52.9829189f * frac(dot(screenPos, float2(0.06711056f, 0.00583715f))));
}

float4 PSMain(PSInput input) : SV_TARGET
{
    float2 uv = input.uv;
    float2 pixelPos = uv * u_resolution;

    // Base obsidian color
    float3 color = u_baseColor.rgb;

    // Subtle ambient lighting:
    // 1. Violet ambient node at top-right (gently pulsating)
    float2 violetPos = float2(0.85f, 0.15f) + float2(sin(u_time * 0.2f) * 0.03f, cos(u_time * 0.15f) * 0.03f);
    float distViolet = length(uv - violetPos);
    float violetGlow = exp(-distViolet * 2.2f) * 0.22f;
    color += u_accentViolet.rgb * violetGlow;

    // 2. Cyan ambient node at bottom-left
    float2 cyanPos = float2(0.12f, 0.88f) + float2(cos(u_time * 0.18f) * 0.03f, sin(u_time * 0.22f) * 0.03f);
    float distCyan = length(uv - cyanPos);
    float cyanGlow = exp(-distCyan * 2.5f) * 0.18f;
    color += u_accentCyan.rgb * cyanGlow;

    // 3. Central subtle dark depth gradient (lighter near center, darker near borders)
    float2 centerOffset = (uv - 0.5f) * float2(u_resolution.x / max(u_resolution.y, 1.0f), 1.0f);
    float radialDist = length(centerOffset);
    float vignette = smoothstep(u_vignetteRadius, u_vignetteRadius + 0.6f, radialDist);
    color *= (1.0f - vignette * u_vignetteStrength);

    // 4. Matte acrylic frosted micro-grain dither
    float noise = (interleavedGradientNoise(pixelPos) - 0.5f) * u_noiseIntensity;
    color += noise;

    // Return solid opaque backdrop
    return float4(saturate(color), 1.0f);
}
