#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <vector>
#include <memory>
#include <string>
#include <chrono>

#include "d3d11_renderer.hpp"
#include "desktop_capture.hpp"

namespace BlueDump::Graphics
{
    using Microsoft::WRL::ComPtr;

    struct RippleInstance
    {
        float posX = 0.0f;          // Normalized UV x [0..1]
        float posY = 0.0f;          // Normalized UV y [0..1]
        float time = 0.0f;          // Elapsed time in seconds
        float duration = 1.2f;      // Total lifetime
        float speed = 0.85f;        // Wave propagation speed
        float amplitude = 0.025f;   // Peak refraction displacement
        float frequency = 35.0f;    // Wave spatial frequency
        float decay = 3.5f;         // Damping factor
    };

    struct GlassPanelDesc
    {
        float x = 0.0f;
        float y = 0.0f;
        float width = 0.0f;
        float height = 0.0f;
        float cornerRadius = 12.0f;
        float refractionStrength = 0.02f;
        float chromaticAberration = 0.008f;
        float edgeGlowWidth = 14.0f;
        float borderWidth = 1.0f;
        float edgeGlowColor[4] = { 0.545f, 0.361f, 0.965f, 0.85f }; // #8b5cf6 Neon Violet
        float glassTint[4]     = { 0.039f, 0.047f, 0.071f, 0.65f }; // #0a0c12 Obsidian Dark
        float borderColor[4]   = { 0.25f, 0.28f, 0.40f, 0.50f };   // Subtle glowing border
        float specularPower = 24.0f;
    };

    class GlassPipeline
    {
    public:
        GlassPipeline();
        ~GlassPipeline();

        GlassPipeline(const GlassPipeline&) = delete;
        GlassPipeline& operator=(const GlassPipeline&) = delete;

        // Initialize blur chain textures, constant buffers, and compile shaders
        bool Initialize(D3D11Renderer* renderer, DesktopCapture* desktopCapture, const std::wstring& shaderDir = L"assets/shaders/");
        void Shutdown();

        // Called on window resize
        bool Resize(int width, int height);

        // Advance animations (ripples, acrylic shimmer)
        void Update(float deltaTime);

        // Trigger a water/glass ripple from mouse coordinates (pixels or normalized)
        void TriggerRipple(float mousePixelX, float mousePixelY, float intensity = 1.0f);

        // Executes the full pipeline:
        // 1. Capture desktop or generate acrylic backdrop
        // 2. Apply ripple distortion pass
        // 3. Multi-pass Dual Kawase blur pyramid
        // 4. Returns the final blurred backdrop SRV
        ID3D11ShaderResourceView* ProcessBackdrop();

        // Render a refractive frosted glass panel with edge glow and chromatic aberration
        void RenderGlassPanel(const GlassPanelDesc& desc);

        // Blits the full blurred backdrop into the target render target view
        void BlitBackdrop(ID3D11RenderTargetView* targetRTV = nullptr);

        // Configuration
        void SetLiveCaptureEnabled(bool enabled) { m_liveCaptureEnabled = enabled; }
        bool IsLiveCaptureEnabled() const        { return m_liveCaptureEnabled; }
        bool IsLiveCaptureActive() const;

        void SetBlurIterations(int iterations)   { m_blurIterations = (std::clamp)(iterations, 1, 6); }
        int  GetBlurIterations() const           { return m_blurIterations; }

        void SetBlurOffset(float offset)         { m_blurOffset = (std::clamp)(offset, 0.5f, 4.0f); }
        float GetBlurOffset() const              { return m_blurOffset; }

        void SetAcrylicNoise(float noise)        { m_acrylicNoise = noise; }
        float GetAcrylicNoise() const            { return m_acrylicNoise; }

        ID3D11ShaderResourceView* GetBlurredBackdropSRV() const;
        ID3D11ShaderResourceView* GetRawBackdropSRV() const;

    private:
        struct RenderTargetPyramidLevel
        {
            int width = 0;
            int height = 0;
            ComPtr<ID3D11Texture2D>          texture;
            ComPtr<ID3D11RenderTargetView>    rtv;
            ComPtr<ID3D11ShaderResourceView>  srv;
        };

        bool CreatePyramidLevels(int width, int height);
        bool CompileShaders(const std::wstring& shaderDir);
        bool CreateConstantBuffers();

        void RenderAcrylicBackdrop(ID3D11RenderTargetView* targetRTV, int width, int height);
        void ApplyRipples(ID3D11ShaderResourceView* sourceSRV, ID3D11RenderTargetView* targetRTV, int width, int height);
        void ExecuteKawaseBlur();

        D3D11Renderer*  m_renderer = nullptr;
        DesktopCapture* m_desktopCapture = nullptr;

        int m_width = 0;
        int m_height = 0;
        float m_totalTime = 0.0f;

        bool  m_liveCaptureEnabled = true;
        int   m_blurIterations = 4;
        float m_blurOffset = 1.4f;
        float m_acrylicNoise = 0.025f;

        // Active ripple instances
        std::vector<RippleInstance> m_activeRipples;

        // Render targets
        RenderTargetPyramidLevel m_rawBackdrop;
        RenderTargetPyramidLevel m_rippleBackdrop;
        std::vector<RenderTargetPyramidLevel> m_pyramidDown;
        std::vector<RenderTargetPyramidLevel> m_pyramidUp;

        // Shaders
        ComPtr<ID3D11PixelShader> m_psKawaseDown;
        ComPtr<ID3D11PixelShader> m_psKawaseUp;
        ComPtr<ID3D11PixelShader> m_psAcrylicBackdrop;
        ComPtr<ID3D11PixelShader> m_psRippleEffect;
        ComPtr<ID3D11PixelShader> m_psGlassRefraction;

        // Constant Buffers
        ComPtr<ID3D11Buffer> m_cbDownsample;
        ComPtr<ID3D11Buffer> m_cbUpsample;
        ComPtr<ID3D11Buffer> m_cbAcrylic;
        ComPtr<ID3D11Buffer> m_cbRipple;
        ComPtr<ID3D11Buffer> m_cbGlass;
    };
}
