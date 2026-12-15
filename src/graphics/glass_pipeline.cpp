#include "glass_pipeline.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>

namespace BlueDump::Graphics
{
    // Constant Buffer Alignments matching HLSL register(b0)
    struct DownsampleParamsCB
    {
        float resolution[2];
        float halfPixel[2];
        float offset;
        float prefilter;
        float padding[2];
    };

    struct UpsampleParamsCB
    {
        float resolution[2];
        float halfPixel[2];
        float offset;
        float alpha;
        float padding[2];
    };

    struct AcrylicParamsCB
    {
        float resolution[2];
        float time;
        float noiseIntensity;
        float baseColor[4];
        float accentViolet[4];
        float accentCyan[4];
        float vignetteStrength;
        float vignetteRadius;
        float padding[2];
    };

    struct GpuRipple
    {
        float center[2];
        float time;
        float duration;
        float speed;
        float amplitude;
        float frequency;
        float decay;
    };

    struct RippleParamsCB
    {
        float resolution[2];
        int   rippleCount;
        float globalIntensity;
        GpuRipple ripples[16];
    };

    struct GlassParamsCB
    {
        float resolution[2];
        float glassPos[2];
        float glassSize[2];
        float cornerRadius;
        float refractionStrength;
        float chromaticAberration;
        float edgeGlowWidth;
        float borderWidth;
        float hasNormalMap;
        float edgeGlowColor[4];
        float glassTint[4];
        float borderColor[4];
        float time;
        float specularPower;
        float padding[2];
    };

    GlassPipeline::GlassPipeline() = default;

    GlassPipeline::~GlassPipeline()
    {
        Shutdown();
    }

    bool GlassPipeline::Initialize(D3D11Renderer* renderer, DesktopCapture* desktopCapture, const std::wstring& shaderDir)
    {
        if (!renderer) return false;

        m_renderer = renderer;
        m_desktopCapture = desktopCapture;

        m_width = renderer->GetWidth();
        m_height = renderer->GetHeight();

        if (!CompileShaders(shaderDir))
        {
            return false;
        }

        if (!CreateConstantBuffers())
        {
            return false;
        }

        if (!CreatePyramidLevels(m_width, m_height))
        {
            return false;
        }

        return true;
    }

    void GlassPipeline::Shutdown()
    {
        m_activeRipples.clear();

        m_rawBackdrop.texture.Reset();
        m_rawBackdrop.rtv.Reset();
        m_rawBackdrop.srv.Reset();

        m_rippleBackdrop.texture.Reset();
        m_rippleBackdrop.rtv.Reset();
        m_rippleBackdrop.srv.Reset();

        m_pyramidDown.clear();
        m_pyramidUp.clear();

        m_psKawaseDown.Reset();
        m_psKawaseUp.Reset();
        m_psAcrylicBackdrop.Reset();
        m_psRippleEffect.Reset();
        m_psGlassRefraction.Reset();

        m_cbDownsample.Reset();
        m_cbUpsample.Reset();
        m_cbAcrylic.Reset();
        m_cbRipple.Reset();
        m_cbGlass.Reset();

        m_renderer = nullptr;
        m_desktopCapture = nullptr;
    }

    bool GlassPipeline::Resize(int width, int height)
    {
        if (width <= 0 || height <= 0) return false;

        m_width = width;
        m_height = height;

        return CreatePyramidLevels(m_width, m_height);
    }

    void GlassPipeline::Update(float deltaTime)
    {
        m_totalTime += deltaTime;

        // Update active ripples
        for (auto it = m_activeRipples.begin(); it != m_activeRipples.end(); )
        {
            it->time += deltaTime;
            if (it->time >= it->duration)
            {
                it = m_activeRipples.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    void GlassPipeline::TriggerRipple(float mousePixelX, float mousePixelY, float intensity)
    {
        if (m_width <= 0 || m_height <= 0) return;

        // Keep at most 16 ripples
        if (m_activeRipples.size() >= 16)
        {
            m_activeRipples.erase(m_activeRipples.begin());
        }

        RippleInstance ripple{};
        ripple.posX = mousePixelX / static_cast<float>(m_width);
        ripple.posY = mousePixelY / static_cast<float>(m_height);
        ripple.time = 0.001f;
        ripple.duration = 1.35f;
        ripple.speed = 0.85f;
        ripple.amplitude = 0.022f * (std::clamp)(intensity, 0.2f, 2.0f);
        ripple.frequency = 36.0f;
        ripple.decay = 3.6f;

        m_activeRipples.push_back(ripple);
    }

    bool GlassPipeline::IsLiveCaptureActive() const
    {
        return m_liveCaptureEnabled && m_desktopCapture && m_desktopCapture->HasValidFrame();
    }

    ID3D11ShaderResourceView* GlassPipeline::GetBlurredBackdropSRV() const
    {
        if (!m_pyramidUp.empty() && m_pyramidUp.back().srv)
        {
            return m_pyramidUp.back().srv.Get();
        }
        return m_rawBackdrop.srv.Get();
    }

    ID3D11ShaderResourceView* GlassPipeline::GetRawBackdropSRV() const
    {
        return m_rawBackdrop.srv.Get();
    }

    bool GlassPipeline::CreatePyramidLevels(int width, int height)
    {
        if (!m_renderer || width <= 0 || height <= 0) return false;

        // 1. Full-res raw backdrop texture
        m_rawBackdrop.width = width;
        m_rawBackdrop.height = height;
        m_rawBackdrop.texture.Reset();
        m_rawBackdrop.rtv.Reset();
        m_rawBackdrop.srv.Reset();

        if (!m_renderer->CreateTexture2D(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, nullptr,
                                        &m_rawBackdrop.texture, &m_rawBackdrop.srv, &m_rawBackdrop.rtv))
        {
            return false;
        }

        // 2. Full-res ripple-distorted texture
        m_rippleBackdrop.width = width;
        m_rippleBackdrop.height = height;
        m_rippleBackdrop.texture.Reset();
        m_rippleBackdrop.rtv.Reset();
        m_rippleBackdrop.srv.Reset();

        if (!m_renderer->CreateTexture2D(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, nullptr,
                                        &m_rippleBackdrop.texture, &m_rippleBackdrop.srv, &m_rippleBackdrop.rtv))
        {
            return false;
        }

        // 3. Downsample pyramid levels (1/2, 1/4, 1/8, 1/16, 1/32)
        int curW = width;
        int curH = height;
        int maxLevels = (std::clamp)(m_blurIterations, 1, 6);

        m_pyramidDown.resize(maxLevels);
        for (int i = 0; i < maxLevels; ++i)
        {
            curW = (std::max)(1, curW / 2);
            curH = (std::max)(1, curH / 2);

            m_pyramidDown[i].width = curW;
            m_pyramidDown[i].height = curH;
            m_pyramidDown[i].texture.Reset();
            m_pyramidDown[i].rtv.Reset();
            m_pyramidDown[i].srv.Reset();

            if (!m_renderer->CreateTexture2D(curW, curH, DXGI_FORMAT_R8G8B8A8_UNORM, nullptr,
                                            &m_pyramidDown[i].texture,
                                            &m_pyramidDown[i].srv,
                                            &m_pyramidDown[i].rtv))
            {
                return false;
            }
        }

        // 4. Upsample pyramid levels back up to full resolution
        // Levels match: from lowest downsample up back to 1/2 and full res
        m_pyramidUp.resize(maxLevels);
        for (int i = maxLevels - 1; i >= 0; --i)
        {
            int upW = (i == 0) ? width : m_pyramidDown[i - 1].width;
            int upH = (i == 0) ? height : m_pyramidDown[i - 1].height;

            m_pyramidUp[i].width = upW;
            m_pyramidUp[i].height = upH;
            m_pyramidUp[i].texture.Reset();
            m_pyramidUp[i].rtv.Reset();
            m_pyramidUp[i].srv.Reset();

            if (!m_renderer->CreateTexture2D(upW, upH, DXGI_FORMAT_R8G8B8A8_UNORM, nullptr,
                                            &m_pyramidUp[i].texture,
                                            &m_pyramidUp[i].srv,
                                            &m_pyramidUp[i].rtv))
            {
                return false;
            }
        }

        return true;
    }

    bool GlassPipeline::CompileShaders(const std::wstring& shaderDir)
    {
        std::wstring dir = shaderDir;
        if (!dir.empty() && dir.back() != L'/' && dir.back() != L'\\')
        {
            dir += L'/';
        }

        if (!m_renderer->CompilePixelShader(dir + L"kawase_downsample.hlsl", "PSMain", &m_psKawaseDown))
        {
            // Fallback attempt
            if (!m_renderer->CompilePixelShader(L"assets/shaders/kawase_downsample.hlsl", "PSMain", &m_psKawaseDown))
                return false;
        }

        if (!m_renderer->CompilePixelShader(dir + L"kawase_upsample.hlsl", "PSMain", &m_psKawaseUp))
        {
            if (!m_renderer->CompilePixelShader(L"assets/shaders/kawase_upsample.hlsl", "PSMain", &m_psKawaseUp))
                return false;
        }

        if (!m_renderer->CompilePixelShader(dir + L"acrylic_backdrop.hlsl", "PSMain", &m_psAcrylicBackdrop))
        {
            if (!m_renderer->CompilePixelShader(L"assets/shaders/acrylic_backdrop.hlsl", "PSMain", &m_psAcrylicBackdrop))
                return false;
        }

        if (!m_renderer->CompilePixelShader(dir + L"ripple_effect.hlsl", "PSMain", &m_psRippleEffect))
        {
            if (!m_renderer->CompilePixelShader(L"assets/shaders/ripple_effect.hlsl", "PSMain", &m_psRippleEffect))
                return false;
        }

        if (!m_renderer->CompilePixelShader(dir + L"glass_refraction.hlsl", "PSMain", &m_psGlassRefraction))
        {
            if (!m_renderer->CompilePixelShader(L"assets/shaders/glass_refraction.hlsl", "PSMain", &m_psGlassRefraction))
                return false;
        }

        return true;
    }

    bool GlassPipeline::CreateConstantBuffers()
    {
        if (!m_renderer->CreateConstantBuffer(sizeof(DownsampleParamsCB), &m_cbDownsample)) return false;
        if (!m_renderer->CreateConstantBuffer(sizeof(UpsampleParamsCB), &m_cbUpsample)) return false;
        if (!m_renderer->CreateConstantBuffer(sizeof(AcrylicParamsCB), &m_cbAcrylic)) return false;
        if (!m_renderer->CreateConstantBuffer(sizeof(RippleParamsCB), &m_cbRipple)) return false;
        if (!m_renderer->CreateConstantBuffer(sizeof(GlassParamsCB), &m_cbGlass)) return false;

        return true;
    }

    void GlassPipeline::RenderAcrylicBackdrop(ID3D11RenderTargetView* targetRTV, int width, int height)
    {
        AcrylicParamsCB cb{};
        cb.resolution[0] = static_cast<float>(width);
        cb.resolution[1] = static_cast<float>(height);
        cb.time = m_totalTime;
        cb.noiseIntensity = m_acrylicNoise;

        // Dark Red & Gold crimson glass palette
        cb.baseColor[0] = 0.055f; cb.baseColor[1] = 0.014f; cb.baseColor[2] = 0.020f; cb.baseColor[3] = 1.0f;     // #0e0405
        cb.accentViolet[0] = 0.769f; cb.accentViolet[1] = 0.118f; cb.accentViolet[2] = 0.180f; cb.accentViolet[3] = 1.0f; // #c41e2e
        cb.accentCyan[0] = 0.941f; cb.accentCyan[1] = 0.722f; cb.accentCyan[2] = 0.188f; cb.accentCyan[3] = 1.0f;   // #f0b830
        cb.vignetteStrength = 0.42f;
        cb.vignetteRadius = 0.75f;

        m_renderer->UpdateConstantBuffer(m_cbAcrylic.Get(), &cb, sizeof(cb));

        m_renderer->SetRenderTarget(targetRTV, nullptr, width, height);
        m_renderer->RenderFullscreenTriangle(m_psAcrylicBackdrop.Get(), nullptr, 0, m_cbAcrylic.Get());
    }

    void GlassPipeline::ApplyRipples(ID3D11ShaderResourceView* sourceSRV, ID3D11RenderTargetView* targetRTV, int width, int height)
    {
        if (m_activeRipples.empty())
        {
            // Fast direct copy if no ripples active
            ID3D11Resource* srcRes = nullptr;
            ID3D11Resource* dstRes = nullptr;
            sourceSRV->GetResource(&srcRes);
            targetRTV->GetResource(&dstRes);
            if (srcRes && dstRes)
            {
                m_renderer->GetDeviceContext()->CopyResource(dstRes, srcRes);
                srcRes->Release();
                dstRes->Release();
                return;
            }
        }

        RippleParamsCB cb{};
        cb.resolution[0] = static_cast<float>(width);
        cb.resolution[1] = static_cast<float>(height);
        cb.rippleCount = static_cast<int>((std::min)(m_activeRipples.size(), static_cast<size_t>(16)));
        cb.globalIntensity = 1.0f;

        for (int i = 0; i < cb.rippleCount; ++i)
        {
            const auto& r = m_activeRipples[i];
            cb.ripples[i].center[0] = r.posX;
            cb.ripples[i].center[1] = r.posY;
            cb.ripples[i].time = r.time;
            cb.ripples[i].duration = r.duration;
            cb.ripples[i].speed = r.speed;
            cb.ripples[i].amplitude = r.amplitude;
            cb.ripples[i].frequency = r.frequency;
            cb.ripples[i].decay = r.decay;
        }

        m_renderer->UpdateConstantBuffer(m_cbRipple.Get(), &cb, sizeof(cb));

        m_renderer->SetRenderTarget(targetRTV, nullptr, width, height);
        ID3D11ShaderResourceView* srvs[] = { sourceSRV };
        m_renderer->RenderFullscreenTriangle(m_psRippleEffect.Get(), srvs, 1, m_cbRipple.Get());
    }

    void GlassPipeline::ExecuteKawaseBlur()
    {
        int levels = (std::clamp)(m_blurIterations, 1, static_cast<int>(m_pyramidDown.size()));
        if (levels <= 0) return;

        // --- Downsample Chain ---
        ID3D11ShaderResourceView* currentSourceSRV = m_rippleBackdrop.srv.Get();
        int srcW = m_width;
        int srcH = m_height;

        for (int i = 0; i < levels; ++i)
        {
            DownsampleParamsCB downCB{};
            downCB.resolution[0] = static_cast<float>(m_pyramidDown[i].width);
            downCB.resolution[1] = static_cast<float>(m_pyramidDown[i].height);
            downCB.halfPixel[0] = 0.5f / static_cast<float>(srcW);
            downCB.halfPixel[1] = 0.5f / static_cast<float>(srcH);
            downCB.offset = m_blurOffset;
            downCB.prefilter = (i == 0) ? 1.0f : 0.0f;

            m_renderer->UpdateConstantBuffer(m_cbDownsample.Get(), &downCB, sizeof(downCB));

            m_renderer->SetRenderTarget(m_pyramidDown[i].rtv.Get(), nullptr, m_pyramidDown[i].width, m_pyramidDown[i].height);
            ID3D11ShaderResourceView* srvs[] = { currentSourceSRV };
            m_renderer->RenderFullscreenTriangle(m_psKawaseDown.Get(), srvs, 1, m_cbDownsample.Get());

            currentSourceSRV = m_pyramidDown[i].srv.Get();
            srcW = m_pyramidDown[i].width;
            srcH = m_pyramidDown[i].height;
        }

        // --- Upsample Chain ---
        for (int i = levels - 1; i >= 0; --i)
        {
            UpsampleParamsCB upCB{};
            upCB.resolution[0] = static_cast<float>(m_pyramidUp[i].width);
            upCB.resolution[1] = static_cast<float>(m_pyramidUp[i].height);
            upCB.halfPixel[0] = 0.5f / static_cast<float>(srcW);
            upCB.halfPixel[1] = 0.5f / static_cast<float>(srcH);
            upCB.offset = m_blurOffset * 1.25f;
            upCB.alpha = 1.0f;

            m_renderer->UpdateConstantBuffer(m_cbUpsample.Get(), &upCB, sizeof(upCB));

            m_renderer->SetRenderTarget(m_pyramidUp[i].rtv.Get(), nullptr, m_pyramidUp[i].width, m_pyramidUp[i].height);
            ID3D11ShaderResourceView* srvs[] = { currentSourceSRV };
            m_renderer->RenderFullscreenTriangle(m_psKawaseUp.Get(), srvs, 1, m_cbUpsample.Get());

            currentSourceSRV = m_pyramidUp[i].srv.Get();
            srcW = m_pyramidUp[i].width;
            srcH = m_pyramidUp[i].height;
        }
    }

    ID3D11ShaderResourceView* GlassPipeline::ProcessBackdrop()
    {
        if (!m_renderer) return nullptr;

        bool capturedDesktop = false;
        if (m_liveCaptureEnabled && m_desktopCapture)
        {
            capturedDesktop = m_desktopCapture->CaptureUnderWindow(m_width, m_height);
        }

        if (capturedDesktop && m_desktopCapture->GetBackdropSRV())
        {
            // Desktop capture succeeded: copy/blit into raw backdrop
            ID3D11Resource* srcRes = nullptr;
            ID3D11Resource* dstRes = nullptr;
            m_desktopCapture->GetBackdropSRV()->GetResource(&srcRes);
            m_rawBackdrop.srv->GetResource(&dstRes);
            if (srcRes && dstRes)
            {
                m_renderer->GetDeviceContext()->CopyResource(dstRes, srcRes);
                srcRes->Release();
                dstRes->Release();
            }
        }
        else
        {
            // Generate dark frosted acrylic backdrop
            RenderAcrylicBackdrop(m_rawBackdrop.rtv.Get(), m_width, m_height);
        }

        // Apply mouse ripple wave distortion
        ApplyRipples(m_rawBackdrop.srv.Get(), m_rippleBackdrop.rtv.Get(), m_width, m_height);

        // Execute Dual Kawase multi-pass blur chain
        ExecuteKawaseBlur();

        return GetBlurredBackdropSRV();
    }

    void GlassPipeline::RenderGlassPanel(const GlassPanelDesc& desc)
    {
        if (!m_renderer || !m_psGlassRefraction) return;

        GlassParamsCB cb{};
        cb.resolution[0] = static_cast<float>(m_width);
        cb.resolution[1] = static_cast<float>(m_height);
        cb.glassPos[0] = desc.x;
        cb.glassPos[1] = desc.y;
        cb.glassSize[0] = desc.width;
        cb.glassSize[1] = desc.height;
        cb.cornerRadius = desc.cornerRadius;
        cb.refractionStrength = desc.refractionStrength;
        cb.chromaticAberration = desc.chromaticAberration;
        cb.edgeGlowWidth = desc.edgeGlowWidth;
        cb.borderWidth = desc.borderWidth;
        cb.hasNormalMap = 0.0f;

        memcpy(cb.edgeGlowColor, desc.edgeGlowColor, sizeof(cb.edgeGlowColor));
        memcpy(cb.glassTint, desc.glassTint, sizeof(cb.glassTint));
        memcpy(cb.borderColor, desc.borderColor, sizeof(cb.borderColor));

        cb.time = m_totalTime;
        cb.specularPower = desc.specularPower;

        m_renderer->UpdateConstantBuffer(m_cbGlass.Get(), &cb, sizeof(cb));

        ID3D11ShaderResourceView* srvs[] = { GetBlurredBackdropSRV(), nullptr };

        // Alpha blending for seamless compositing
        float blendFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        m_renderer->GetDeviceContext()->OMSetBlendState(m_renderer->GetAlphaBlendState(), blendFactor, 0xffffffff);

        m_renderer->RenderFullscreenTriangle(m_psGlassRefraction.Get(), srvs, 2, m_cbGlass.Get());
    }

    void GlassPipeline::BlitBackdrop(ID3D11RenderTargetView* targetRTV)
    {
        if (!m_renderer) return;

        ID3D11RenderTargetView* rtv = targetRTV ? targetRTV : m_renderer->GetMainRenderTargetView();
        m_renderer->SetRenderTarget(rtv, nullptr, m_width, m_height);

        // Simple direct full-screen blit using opaque blend
        float blendFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        m_renderer->GetDeviceContext()->OMSetBlendState(m_renderer->GetOpaqueBlendState(), blendFactor, 0xffffffff);

        ID3D11ShaderResourceView* srvs[] = { GetBlurredBackdropSRV() };
        m_renderer->RenderFullscreenTriangle(m_psKawaseUp.Get(), srvs, 1, m_cbUpsample.Get());
    }
}
