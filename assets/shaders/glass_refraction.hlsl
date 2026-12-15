// =============================================================================
// BlueDump - Refractive Frosted Glass Shader (HLSL ps_5_0 / vs_5_0)
// =============================================================================
// Features:
// - Physical curved glass refraction
// - 3-channel Chromatic Aberration (R/G/B optical dispersion)
// - Analytical SDF rounded-box curvature & edge normals
// - Cyber violet / neon cyan edge glow with power falloff
// - Liquid glass specular highlights & top-rim sheen
// - Micro-grain frosted dither to eliminate dark banding
// =============================================================================

Texture2D    tBlurred     : register(t0);
Texture2D    tNormal      : register(t1);
SamplerState sLinearClamp : register(s0);
SamplerState sLinearWrap  : register(s1);

cbuffer GlassParams : register(b0)
{
    float2 u_resolution;            // Screen / viewport resolution in pixels
    float2 u_glassPos;              // Glass rect top-left (x, y) in pixels
    float2 u_glassSize;             // Glass rect dimensions (width, height) in pixels
    float  u_cornerRadius;          // Corner radius in pixels
    float  u_refractionStrength;    // Refraction distortion factor (e.g. 0.02)
    float  u_chromaticAberration;   // Chromatic aberration dispersion (e.g. 0.008)
    float  u_edgeGlowWidth;         // Outer/inner rim glow width in pixels
    float  u_borderWidth;           // Glowing border width in pixels
    float  u_hasNormalMap;          // 1.0f if normal map texture is active
    float4 u_edgeGlowColor;         // Cyber violet or neon cyan glow
    float4 u_glassTint;             // Obsidian dark tint
    float4 u_borderColor;           // High-tech neon border color
    float  u_time;                  // Animation timestamp
    float  u_specularPower;         // Specular highlight power (e.g. 32.0)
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

// Signed distance to a rounded box
float sdRoundedBox(float2 p, float2 b, float r)
{
    float2 q = abs(p) - b + float2(r, r);
    return min(max(q.x, q.y), 0.0f) + length(max(q, 0.0f)) - r;
}

// Analytical gradient for smooth normal generation
float2 sdRoundedBoxGrad(float2 p, float2 b, float r)
{
    float2 q = abs(p) - b + float2(r, r);
    float2 s = sign(p);
    if (q.x > 0.0f && q.y > 0.0f)
    {
        return normalize(q) * s;
    }
    if (q.x > q.y)
    {
        return float2(s.x, 0.0f);
    }
    return float2(0.0f, s.y);
}

float4 PSMain(PSInput input) : SV_TARGET
{
    float2 pixelPos = input.uv * u_resolution;
    float2 boxCenter = u_glassPos + u_glassSize * 0.5f;
    float2 halfBox = u_glassSize * 0.5f;
    float2 p = pixelPos - boxCenter;

    // Evaluate signed distance
    float dist = sdRoundedBox(p, halfBox, u_cornerRadius);

    // Antialiased glass boundary alpha
    float panelAlpha = 1.0f - smoothstep(-0.5f, 0.5f, dist);
    if (panelAlpha <= 0.001f)
    {
        discard;
    }

    // Distance inside box
    float innerDist = max(-dist, 0.0f);

    // Compute surface normal from edge bevel
    float2 edgeGrad = sdRoundedBoxGrad(p, halfBox, u_cornerRadius);
    float bevelWidth = max(u_cornerRadius, 12.0f);
    float bevelFactor = saturate(innerDist / bevelWidth);
    float edgeCurvature = (1.0f - bevelFactor) * (1.0f - bevelFactor);

    float3 normal = float3(-edgeGrad * edgeCurvature * 0.85f, 1.0f);

    // Optional normal map detail blend
    if (u_hasNormalMap > 0.5f)
    {
        float4 normTex = tNormal.Sample(sLinearWrap, input.uv * 4.0f);
        float3 mappedNorm = normTex.xyz * 2.0f - 1.0f;
        normal = normalize(normal + float3(mappedNorm.xy * 0.25f, 0.0f));
    }
    else
    {
        normal = normalize(normal);
    }

    // Refraction with Chromatic Aberration (R, G, B dispersion)
    float2 refractVec = normal.xy * u_refractionStrength;
    float ca = u_chromaticAberration;

    float2 uvR = input.uv + refractVec * (1.0f + ca);
    float2 uvG = input.uv + refractVec;
    float2 uvB = input.uv + refractVec * (1.0f - ca);

    float r = tBlurred.Sample(sLinearClamp, uvR).r;
    float g = tBlurred.Sample(sLinearClamp, uvG).g;
    float b = tBlurred.Sample(sLinearClamp, uvB).b;
    float a = tBlurred.Sample(sLinearClamp, uvG).a;
    float4 refractedBg = float4(r, g, b, a);

    // Frosted micro-grain dither to prevent color banding
    float grain = (frac(sin(dot(pixelPos + float2(u_time * 0.05f, 0.0f), float2(12.9898f, 78.233f))) * 43758.5453f) - 0.5f) * 0.015f;
    refractedBg.rgb += grain;

    // Obsidian glass tint blend
    float3 tintedColor = lerp(refractedBg.rgb, u_glassTint.rgb, u_glassTint.a);

    // Edge glow (rim lighting with neon falloff)
    float rimFactor = 1.0f - smoothstep(0.0f, u_edgeGlowWidth, innerDist);
    rimFactor = pow(max(rimFactor, 0.0f), 1.6f);
    float3 edgeGlow = u_edgeGlowColor.rgb * (rimFactor * u_edgeGlowColor.a);

    // Specular highlight (top sheen)
    float3 lightDir = normalize(float3(-0.25f, -0.7f, 0.65f));
    float3 viewDir  = float3(0.0f, 0.0f, 1.0f);
    float3 halfDir  = normalize(lightDir + viewDir);
    float NdotH     = max(dot(normal, halfDir), 0.0f);
    float specular  = pow(max(NdotH, 0.00001f), max(u_specularPower, 1.0f)) * 0.45f;

    // Glowing border outline
    float borderDist = abs(dist);
    float borderAlpha = 1.0f - smoothstep(max(u_borderWidth - 0.75f, 0.0f), u_borderWidth + 0.75f, borderDist);
    float3 borderGlow = u_borderColor.rgb * (borderAlpha * u_borderColor.a);

    // Combine all lighting passes
    float3 finalRgb = tintedColor + edgeGlow + specular + borderGlow;
    float finalAlpha = panelAlpha * saturate(u_glassTint.a + rimFactor * 0.4f + borderAlpha);

    return float4(finalRgb, finalAlpha);
}
