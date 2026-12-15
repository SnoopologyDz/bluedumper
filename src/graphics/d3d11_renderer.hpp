#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <d3dcompiler.h>
#include <dcomp.h>
#include <wrl/client.h>
#include <string>
#include <vector>
#include <memory>
#include <algorithm>

namespace BlueDump::Graphics
{
    using Microsoft::WRL::ComPtr;

    class D3D11Renderer
    {
    public:
        D3D11Renderer();
        ~D3D11Renderer();

        // Non-copyable
        D3D11Renderer(const D3D11Renderer&) = delete;
        D3D11Renderer& operator=(const D3D11Renderer&) = delete;

        // Initialize D3D11 device, context, swap chain, render targets, blend states
        bool Initialize(HWND hWnd, int width, int height);

        // Handle window resizing
        bool Resize(int newWidth, int newHeight);

        // Frame life cycle
        void BeginFrame(const float clearColor[4]);
        void EndFrame(bool vsync = true);

        // State binding
        void SetMainRenderTarget();
        void SetRenderTarget(ID3D11RenderTargetView* rtv, ID3D11DepthStencilView* dsv = nullptr, int width = 0, int height = 0);
        void SetViewport(int x, int y, int width, int height);

        // Texture and Resource Helpers
        bool CreateTexture2D(int width, int height, DXGI_FORMAT format,
                             const void* initialData,
                             ID3D11Texture2D** outTex,
                             ID3D11ShaderResourceView** outSRV,
                             ID3D11RenderTargetView** outRTV = nullptr);

        bool CreateTexture2DFromRGBA8(int width, int height,
                                     const void* rgbaData,
                                     ID3D11Texture2D** outTex,
                                     ID3D11ShaderResourceView** outSRV);

        bool UpdateDynamicTexture(ID3D11Texture2D* texture, const void* data, int pitch);

        // Constant Buffer Helper
        bool CreateConstantBuffer(size_t byteWidth, ID3D11Buffer** outBuffer);
        void UpdateConstantBuffer(ID3D11Buffer* buffer, const void* data, size_t size);

        // Shader Compilation Helpers
        bool CompileVertexShader(const std::wstring& filePath, const std::string& entryPoint,
                                ID3D11VertexShader** outVS, ID3DBlob** outBytecode = nullptr);
        bool CompilePixelShader(const std::wstring& filePath, const std::string& entryPoint,
                               ID3D11PixelShader** outPS);

        bool CompileVertexShaderFromSource(const std::string& source, const std::string& entryPoint,
                                          ID3D11VertexShader** outVS, ID3DBlob** outBytecode = nullptr);
        bool CompilePixelShaderFromSource(const std::string& source, const std::string& entryPoint,
                                         ID3D11PixelShader** outPS);

        // Fullscreen procedural triangle render
        void RenderFullscreenTriangle(ID3D11PixelShader* ps,
                                     ID3D11ShaderResourceView* const* srvs = nullptr,
                                     UINT srvCount = 0,
                                     ID3D11Buffer* cb = nullptr);

        // Getters
        ID3D11Device*           GetDevice() const           { return m_device.Get(); }
        ID3D11DeviceContext*    GetDeviceContext() const    { return m_context.Get(); }
        IDXGISwapChain1*        GetSwapChain() const        { return m_swapChain.Get(); }
        ID3D11RenderTargetView* GetMainRenderTargetView() const { return m_mainRTV.Get(); }

        ID3D11BlendState*       GetAlphaBlendState() const  { return m_blendAlpha.Get(); }
        ID3D11BlendState*       GetAdditiveBlendState() const { return m_blendAdditive.Get(); }
        ID3D11BlendState*       GetOpaqueBlendState() const { return m_blendOpaque.Get(); }

        ID3D11SamplerState*     GetLinearClampSampler() const { return m_samplerLinearClamp.Get(); }
        ID3D11SamplerState*     GetLinearWrapSampler() const  { return m_samplerLinearWrap.Get(); }
        ID3D11SamplerState*     GetPointClampSampler() const  { return m_samplerPointClamp.Get(); }

        ID3D11VertexShader*     GetFullscreenVS() const     { return m_fullscreenVS.Get(); }

        int   GetWidth() const       { return m_width; }
        int   GetHeight() const      { return m_height; }
        float GetAspectRatio() const { return (m_height > 0) ? (static_cast<float>(m_width) / static_cast<float>(m_height)) : 1.0f; }
        HWND  GetWindowHandle() const { return m_hWnd; }
        bool  IsComposition() const   { return m_isComposition; }

    private:
        bool CreateCommonStates();
        bool CreateFullscreenVS();

        HWND m_hWnd = nullptr;
        int  m_width = 0;
        int  m_height = 0;
        bool m_isComposition = false;

        ComPtr<ID3D11Device>            m_device;
        ComPtr<ID3D11DeviceContext>     m_context;
        ComPtr<IDXGISwapChain1>         m_swapChain;
        ComPtr<ID3D11RenderTargetView>  m_mainRTV;
        ComPtr<IDCompositionDevice>     m_dcompDevice;
        ComPtr<IDCompositionTarget>     m_dcompTarget;
        ComPtr<IDCompositionVisual>     m_dcompVisual;

        ComPtr<ID3D11BlendState>        m_blendAlpha;
        ComPtr<ID3D11BlendState>        m_blendAdditive;
        ComPtr<ID3D11BlendState>        m_blendOpaque;

        ComPtr<ID3D11RasterizerState>   m_rasterizerSolid;
        ComPtr<ID3D11DepthStencilState> m_depthStencilDisabled;

        ComPtr<ID3D11SamplerState>      m_samplerLinearClamp;
        ComPtr<ID3D11SamplerState>      m_samplerLinearWrap;
        ComPtr<ID3D11SamplerState>      m_samplerPointClamp;

        ComPtr<ID3D11VertexShader>      m_fullscreenVS;
        D3D11_VIEWPORT                  m_viewport{};
    };
}
