// =============================================================================
// BlueDump - Dynamic Water/Glass Ripple Distortion Shader (HLSL ps_5_0 / vs_5_0)
// =============================================================================
// Simulates physical propagating wave ripples from mouse clicks:
// - Aspect-ratio corrected circular wave propagation
// - Multi-ripple superposition (up to 16 simultaneous pulses)
// - Gaussian wavefront envelope with exponential spatial & temporal decay
// - UV refraction distortion with cyber-violet caustic specular crests
// =============================================================================

Texture2D    tInput   : register(t0);
SamplerState sSampler : register(s0);

struct Ripple
{
    float2 center;          // Click origin in normalized UV [0, 1]
    float  time;            // Elapsed seconds since click
    float  duration;        // Total duration (e.g. 1.2s)
    float  speed;           // Propagation speed (e.g. 0.8)
    float  amplitude;       // Peak displacement amplitude (e.g. 0.025)
    float  frequency;       // Wave spatial frequency (e.g. 35.0)
    float  decay;           // Spatial decay rate (e.g. 4.0)
};

cbuffer RippleParams : register(b0)
{
    float2 u_resolution;        // Viewport resolution in pixels
    int    u_rippleCount;       // Number of active ripples [0..16]
    float  u_globalIntensity;   // Master intensity multiplier
    Ripple u_ripples[16];       // Array of active ripples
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

float4 PSMain(PSInput input) : SV_TARGET
{
    float2 uv = input.uv;
    float aspect = u_resolution.x / max(u_resolution.y, 1.0f);

    float2 totalDisplacement = float2(0.0f, 0.0f);
    float totalCaustic = 0.0f;

    // Superimpose active ripples
    int count = clamp(u_rippleCount, 0, 16);
    [loop]
    for (int i = 0; i < count; ++i)
    {
        Ripple r = u_ripples[i];

        if (r.time <= 0.0f || r.time >= r.duration)
        {
            continue;
        }

        // Aspect-corrected delta
        float2 delta = uv - r.center;
        delta.x *= aspect;

        float dist = length(delta);
        float waveFront = r.time * r.speed;
        float wavePos = dist - waveFront;

        // Wavefront Gaussian envelope
        float ringWidth = 0.08f;
        float normWavePos = wavePos / ringWidth;
        float envelope = exp(-normWavePos * normWavePos);

        // Sinusoidal wave oscillation
        float wave = sin(wavePos * r.frequency);

        // Temporal & spatial dampening
        float life = saturate(1.0f - (r.time / r.duration));
        float spatialDamp = exp(-dist * r.decay);
        float weight = life * spatialDamp * envelope * r.amplitude * u_globalIntensity;

        // Radial displacement vector
        float2 dir = (dist > 0.0001f) ? (delta / dist) : float2(0.0f, 0.0f);
        dir.x /= aspect; // Return to UV scale

        float2 disp = dir * (wave * weight);
        totalDisplacement += disp;

        // Accumulate crest highlight
        totalCaustic += abs(wave) * weight * 15.0f;
    }

    // Refract background sample
    float2 distortedUV = saturate(uv + totalDisplacement);
    float4 color = tInput.Sample(sSampler, distortedUV);

    // Add neon cyber-violet shimmer on wave crests
    float3 causticColor = float3(0.545f, 0.361f, 0.965f); // #8b5cf6
    color.rgb += causticColor * totalCaustic;

    return color;
}
