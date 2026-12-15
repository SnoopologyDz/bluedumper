#include "d3d11_renderer.hpp"
#include <iostream>
#include <fstream>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "dcomp.lib")

namespace BlueDump::Graphics
{
    static const char* g_fullscreenVSSource = R"(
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
    )";

    D3D11Renderer::D3D11Renderer() = default;

    D3D11Renderer::~D3D11Renderer()
    {
        if (m_context)
        {
            m_context->ClearState();
        }
    }

    bool D3D11Renderer::Initialize(HWND hWnd, int width, int height)
    {
        m_hWnd = hWnd;
        m_width = (width > 0) ? width : 1280;
        m_height = (height > 0) ? height : 800;

        UINT createDeviceFlags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#if defined(_DEBUG)
        // createDeviceFlags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

        D3D_FEATURE_LEVEL featureLevels[] = {
            D3D_FEATURE_LEVEL_11_1,
            D3D_FEATURE_LEVEL_11_0,
            D3D_FEATURE_LEVEL_10_1,
            D3D_FEATURE_LEVEL_10_0
        };
        D3D_FEATURE_LEVEL featureLevel;

        // Create DXGI Factory
        ComPtr<IDXGIFactory2> dxgiFactory;
        HRESULT hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&dxgiFactory));
        if (FAILED(hr))
        {
            hr = CreateDXGIFactory1(IID_PPV_ARGS(reinterpret_cast<IDXGIFactory1**>(dxgiFactory.GetAddressOf())));
            if (FAILED(hr)) return false;
        }

        // Enumerate high performance adapter if possible
        ComPtr<IDXGIAdapter1> adapter;
        for (UINT i = 0; dxgiFactory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i)
        {
            DXGI_ADAPTER_DESC1 desc;
            adapter->GetDesc1(&desc);
            if (!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
            {
                break;
            }
            adapter.Reset();
        }

        hr = D3D11CreateDevice(
            adapter.Get(),
            adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
            nullptr,
            createDeviceFlags,
            featureLevels,
            ARRAYSIZE(featureLevels),
            D3D11_SDK_VERSION,
            &m_device,
            &featureLevel,
            &m_context
        );

        if (FAILED(hr))
        {
            // Fallback without 11.1
            hr = D3D11CreateDevice(
                nullptr,
                D3D_DRIVER_TYPE_HARDWARE,
                nullptr,
                createDeviceFlags,
                &featureLevels[1],
                ARRAYSIZE(featureLevels) - 1,
                D3D11_SDK_VERSION,
                &m_device,
                &featureLevel,
                &m_context
            );
            if (FAILED(hr)) return false;
        }

        // Per-pixel alpha only works through DirectComposition: an HWND swap chain is
        // always composited by DWM as an opaque surface (layered-window attributes are
        // ignored for D3D content). So we present through a composition swap chain.
        m_isComposition = false;
        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width = m_width;
        sd.Height = m_height;
        sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.Stereo = FALSE;
        sd.SampleDesc.Count = 1;
        sd.SampleDesc.Quality = 0;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.Scaling = DXGI_SCALING_STRETCH;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        sd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        sd.Flags = 0;

        hr = dxgiFactory->CreateSwapChainForComposition(m_device.Get(), &sd, nullptr, &m_swapChain);
        if (SUCCEEDED(hr))
        {
            ComPtr<IDXGIDevice> dxgiDevice;
            hr = m_device.As(&dxgiDevice);
            if (SUCCEEDED(hr))
                hr = DCompositionCreateDevice(dxgiDevice.Get(), IID_PPV_ARGS(&m_dcompDevice));
            if (SUCCEEDED(hr)) hr = m_dcompDevice->CreateTargetForHwnd(m_hWnd, TRUE, &m_dcompTarget);
            if (SUCCEEDED(hr)) hr = m_dcompDevice->CreateVisual(&m_dcompVisual);
            if (SUCCEEDED(hr)) hr = m_dcompVisual->SetContent(m_swapChain.Get());
            if (SUCCEEDED(hr)) hr = m_dcompTarget->SetRoot(m_dcompVisual.Get());
            if (SUCCEEDED(hr)) hr = m_dcompDevice->Commit();

            m_isComposition = SUCCEEDED(hr);
            if (!m_isComposition)
            {
                m_dcompVisual.Reset();
                m_dcompTarget.Reset();
                m_dcompDevice.Reset();
                m_swapChain.Reset();
            }
        }

        if (!m_isComposition)
        {
            // Fallback: opaque HWND swap chain so the app still runs if DComp is unavailable.
            sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            sd.BufferCount = 2;
            sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;

            hr = dxgiFactory->CreateSwapChainForHwnd(
                m_device.Get(),
                m_hWnd,
                &sd,
                nullptr,
                nullptr,
                &m_swapChain
            );
            if (FAILED(hr))
            {
                sd.BufferCount = 1;
                sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
                hr = dxgiFactory->CreateSwapChainForHwnd(
                    m_device.Get(),
                    m_hWnd,
                    &sd,
                    nullptr,
                    nullptr,
                    &m_swapChain
                );
            }
            if (FAILED(hr)) return false;

            LONG_PTR exStyle = GetWindowLongPtrW(m_hWnd, GWL_EXSTYLE);
            SetWindowLongPtrW(m_hWnd, GWL_EXSTYLE, exStyle | WS_EX_LAYERED);
            SetLayeredWindowAttributes(m_hWnd, 0, 255, LWA_ALPHA);
        }

        // Disable DXGI handling of Alt+Enter
        dxgiFactory->MakeWindowAssociation(m_hWnd, DXGI_MWA_NO_ALT_ENTER);

        // Create Main Render Target View
        ComPtr<ID3D11Texture2D> backBuffer;
        hr = m_swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer));
        if (FAILED(hr)) return false;

        hr = m_device->CreateRenderTargetView(backBuffer.Get(), nullptr, &m_mainRTV);
        if (FAILED(hr)) return false;

        // Viewport
        SetViewport(0, 0, m_width, m_height);

        // States and fullscreen vertex shader
        if (!CreateCommonStates()) return false;
        if (!CreateFullscreenVS()) return false;

        return true;
    }

    bool D3D11Renderer::Resize(int newWidth, int newHeight)
    {
        if (!m_swapChain || newWidth <= 0 || newHeight <= 0)
        {
            return false;
        }

        if (m_width == newWidth && m_height == newHeight && m_mainRTV)
        {
            return true;
        }

        m_width = newWidth;
        m_height = newHeight;

        // Release old render target view
        m_mainRTV.Reset();

        // Resize buffers
        HRESULT hr = m_swapChain->ResizeBuffers(0, m_width, m_height, DXGI_FORMAT_UNKNOWN, 0);
        if (FAILED(hr)) return false;

        if (m_dcompDevice) m_dcompDevice->Commit();


        // Recreate render target view
        ComPtr<ID3D11Texture2D> backBuffer;
        hr = m_swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer));
        if (FAILED(hr)) return false;

        hr = m_device->CreateRenderTargetView(backBuffer.Get(), nullptr, &m_mainRTV);
        if (FAILED(hr)) return false;

        SetViewport(0, 0, m_width, m_height);
        return true;
    }

    void D3D11Renderer::BeginFrame(const float clearColor[4])
    {
        if (!m_context || !m_mainRTV) return;

        m_context->ClearRenderTargetView(m_mainRTV.Get(), clearColor);
        SetMainRenderTarget();
    }

    void D3D11Renderer::EndFrame(bool vsync)
    {
        if (m_swapChain)
        {
            m_swapChain->Present(vsync ? 1 : 0, 0);
        }
    }

    void D3D11Renderer::SetMainRenderTarget()
    {
        if (!m_context || !m_mainRTV) return;

        ID3D11RenderTargetView* rtvs[] = { m_mainRTV.Get() };
        m_context->OMSetRenderTargets(1, rtvs, nullptr);
        m_context->RSSetViewports(1, &m_viewport);
    }

    void D3D11Renderer::SetRenderTarget(ID3D11RenderTargetView* rtv, ID3D11DepthStencilView* dsv, int width, int height)
    {
        if (!m_context) return;

        ID3D11RenderTargetView* rtvs[] = { rtv };
        m_context->OMSetRenderTargets(1, rtvs, dsv);

        if (width > 0 && height > 0)
        {
            SetViewport(0, 0, width, height);
        }
    }

    void D3D11Renderer::SetViewport(int x, int y, int width, int height)
    {
        m_viewport.TopLeftX = static_cast<FLOAT>(x);
        m_viewport.TopLeftY = static_cast<FLOAT>(y);
        m_viewport.Width = static_cast<FLOAT>(width);
        m_viewport.Height = static_cast<FLOAT>(height);
        m_viewport.MinDepth = 0.0f;
        m_viewport.MaxDepth = 1.0f;

        if (m_context)
        {
            m_context->RSSetViewports(1, &m_viewport);
        }
    }

    bool D3D11Renderer::CreateTexture2D(int width, int height, DXGI_FORMAT format,
                                        const void* initialData,
                                        ID3D11Texture2D** outTex,
                                        ID3D11ShaderResourceView** outSRV,
                                        ID3D11RenderTargetView** outRTV)
    {
        if (!m_device || width <= 0 || height <= 0) return false;

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = format;
        desc.SampleDesc.Count = 1;
        desc.SampleDesc.Quality = 0;
        desc.Usage = outRTV ? D3D11_USAGE_DEFAULT : (initialData ? D3D11_USAGE_DEFAULT : D3D11_USAGE_DYNAMIC);
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (outRTV ? D3D11_BIND_RENDER_TARGET : 0);
        desc.CPUAccessFlags = (desc.Usage == D3D11_USAGE_DYNAMIC) ? D3D11_CPU_ACCESS_WRITE : 0;
        desc.MiscFlags = 0;

        D3D11_SUBRESOURCE_DATA subData{};
        D3D11_SUBRESOURCE_DATA* pSubData = nullptr;
        if (initialData)
        {
            subData.pSysMem = initialData;
            subData.SysMemPitch = width * 4; // Assuming 4 bytes per pixel (RGBA/BGRA)
            subData.SysMemSlicePitch = 0;
            pSubData = &subData;
        }

        ComPtr<ID3D11Texture2D> tex;
        HRESULT hr = m_device->CreateTexture2D(&desc, pSubData, &tex);
        if (FAILED(hr)) return false;

        if (outSRV)
        {
            D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
            srvDesc.Format = format;
            srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            srvDesc.Texture2D.MostDetailedMip = 0;
            srvDesc.Texture2D.MipLevels = 1;

            hr = m_device->CreateShaderResourceView(tex.Get(), &srvDesc, outSRV);
            if (FAILED(hr)) return false;
        }

        if (outRTV)
        {
            hr = m_device->CreateRenderTargetView(tex.Get(), nullptr, outRTV);
            if (FAILED(hr)) return false;
        }

        if (outTex)
        {
            *outTex = tex.Detach();
        }

        return true;
    }

    bool D3D11Renderer::CreateTexture2DFromRGBA8(int width, int height,
                                                const void* rgbaData,
                                                ID3D11Texture2D** outTex,
                                                ID3D11ShaderResourceView** outSRV)
    {
        return CreateTexture2D(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, rgbaData, outTex, outSRV, nullptr);
    }

    bool D3D11Renderer::UpdateDynamicTexture(ID3D11Texture2D* texture, const void* data, int pitch)
    {
        if (!m_context || !texture || !data) return false;

        D3D11_MAPPED_SUBRESOURCE mapped{};
        HRESULT hr = m_context->Map(texture, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        if (FAILED(hr)) return false;

        D3D11_TEXTURE2D_DESC desc;
        texture->GetDesc(&desc);

        const BYTE* src = reinterpret_cast<const BYTE*>(data);
        BYTE* dst = reinterpret_cast<BYTE*>(mapped.pData);
        int rowBytes = (std::min)(pitch, static_cast<int>(mapped.RowPitch));

        for (UINT y = 0; y < desc.Height; ++y)
        {
            memcpy(dst + y * mapped.RowPitch, src + y * pitch, rowBytes);
        }

        m_context->Unmap(texture, 0);
        return true;
    }

    bool D3D11Renderer::CreateConstantBuffer(size_t byteWidth, ID3D11Buffer** outBuffer)
    {
        if (!m_device || !outBuffer || byteWidth == 0) return false;

        // Size must be multiple of 16
        size_t alignedSize = (byteWidth + 15) & ~15;

        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = static_cast<UINT>(alignedSize);
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

        HRESULT hr = m_device->CreateBuffer(&desc, nullptr, outBuffer);
        return SUCCEEDED(hr);
    }

    void D3D11Renderer::UpdateConstantBuffer(ID3D11Buffer* buffer, const void* data, size_t size)
    {
        if (!m_context || !buffer || !data || size == 0) return;

        D3D11_MAPPED_SUBRESOURCE mapped{};
        HRESULT hr = m_context->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
        if (SUCCEEDED(hr))
        {
            memcpy(mapped.pData, data, size);
            m_context->Unmap(buffer, 0);
        }
    }

    bool D3D11Renderer::CompileVertexShader(const std::wstring& filePath, const std::string& entryPoint,
                                           ID3D11VertexShader** outVS, ID3DBlob** outBytecode)
    {
        ComPtr<ID3DBlob> blob;
        ComPtr<ID3DBlob> errorBlob;

        UINT compileFlags = D3DCOMPILE_ENABLE_STRICTNESS;
#if defined(_DEBUG)
        compileFlags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
        compileFlags |= D3DCOMPILE_OPTIMIZATION_LEVEL3;
#endif

        HRESULT hr = D3DCompileFromFile(
            filePath.c_str(),
            nullptr,
            D3D_COMPILE_STANDARD_FILE_INCLUDE,
            entryPoint.c_str(),
            "vs_5_0",
            compileFlags,
            0,
            &blob,
            &errorBlob
        );

        if (FAILED(hr))
        {
            // Try relative fallback
            std::wstring altPath = L"assets/shaders/" + filePath.substr(filePath.find_last_of(L"/\\") + 1);
            hr = D3DCompileFromFile(
                altPath.c_str(),
                nullptr,
                D3D_COMPILE_STANDARD_FILE_INCLUDE,
                entryPoint.c_str(),
                "vs_5_0",
                compileFlags,
                0,
                &blob,
                &errorBlob
            );
        }

        if (FAILED(hr))
        {
            return false;
        }

        hr = m_device->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, outVS);
        if (FAILED(hr)) return false;

        if (outBytecode)
        {
            *outBytecode = blob.Detach();
        }

        return true;
    }

    bool D3D11Renderer::CompilePixelShader(const std::wstring& filePath, const std::string& entryPoint,
                                          ID3D11PixelShader** outPS)
    {
        ComPtr<ID3DBlob> blob;
        ComPtr<ID3DBlob> errorBlob;

        UINT compileFlags = D3DCOMPILE_ENABLE_STRICTNESS;
#if defined(_DEBUG)
        compileFlags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#else
        compileFlags |= D3DCOMPILE_OPTIMIZATION_LEVEL3;
#endif

        HRESULT hr = D3DCompileFromFile(
            filePath.c_str(),
            nullptr,
            D3D_COMPILE_STANDARD_FILE_INCLUDE,
            entryPoint.c_str(),
            "ps_5_0",
            compileFlags,
            0,
            &blob,
            &errorBlob
        );

        if (FAILED(hr))
        {
            // Try relative fallback
            std::wstring altPath = L"assets/shaders/" + filePath.substr(filePath.find_last_of(L"/\\") + 1);
            hr = D3DCompileFromFile(
                altPath.c_str(),
                nullptr,
                D3D_COMPILE_STANDARD_FILE_INCLUDE,
                entryPoint.c_str(),
                "ps_5_0",
                compileFlags,
                0,
                &blob,
                &errorBlob
            );
        }

        if (FAILED(hr))
        {
            return false;
        }

        hr = m_device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, outPS);
        return SUCCEEDED(hr);
    }

    bool D3D11Renderer::CompileVertexShaderFromSource(const std::string& source, const std::string& entryPoint,
                                                     ID3D11VertexShader** outVS, ID3DBlob** outBytecode)
    {
        ComPtr<ID3DBlob> blob;
        ComPtr<ID3DBlob> errorBlob;

        HRESULT hr = D3DCompile(
            source.data(),
            source.size(),
            nullptr,
            nullptr,
            nullptr,
            entryPoint.c_str(),
            "vs_5_0",
            D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
            0,
            &blob,
            &errorBlob
        );

        if (FAILED(hr)) return false;

        hr = m_device->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, outVS);
        if (FAILED(hr)) return false;

        if (outBytecode)
        {
            *outBytecode = blob.Detach();
        }

        return true;
    }

    bool D3D11Renderer::CompilePixelShaderFromSource(const std::string& source, const std::string& entryPoint,
                                                    ID3D11PixelShader** outPS)
    {
        ComPtr<ID3DBlob> blob;
        ComPtr<ID3DBlob> errorBlob;

        HRESULT hr = D3DCompile(
            source.data(),
            source.size(),
            nullptr,
            nullptr,
            nullptr,
            entryPoint.c_str(),
            "ps_5_0",
            D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
            0,
            &blob,
            &errorBlob
        );

        if (FAILED(hr)) return false;

        hr = m_device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, outPS);
        return SUCCEEDED(hr);
    }

    void D3D11Renderer::RenderFullscreenTriangle(ID3D11PixelShader* ps,
                                                ID3D11ShaderResourceView* const* srvs,
                                                UINT srvCount,
                                                ID3D11Buffer* cb)
    {
        if (!m_context || !ps || !m_fullscreenVS) return;

        // Bind fullscreen vertex shader and no input layout / buffers needed
        m_context->IASetInputLayout(nullptr);
        m_context->IASetVertexBuffers(0, 0, nullptr, nullptr, nullptr);
        m_context->IASetIndexBuffer(nullptr, DXGI_FORMAT_UNKNOWN, 0);
        m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

        m_context->VSSetShader(m_fullscreenVS.Get(), nullptr, 0);
        m_context->PSSetShader(ps, nullptr, 0);

        if (srvs && srvCount > 0)
        {
            m_context->PSSetShaderResources(0, srvCount, srvs);
        }

        if (cb)
        {
            ID3D11Buffer* cbs[] = { cb };
            m_context->PSSetConstantBuffers(0, 1, cbs);
            m_context->VSSetConstantBuffers(0, 1, cbs);
        }

        // Draw 3 vertices for the procedural triangle
        m_context->Draw(3, 0);

        // Unbind SRVs to avoid hazardous pipeline stalls
        if (srvs && srvCount > 0)
        {
            ID3D11ShaderResourceView* nullSRVs[8] = { nullptr };
            m_context->PSSetShaderResources(0, (std::min)(srvCount, 8u), nullSRVs);
        }
    }

    bool D3D11Renderer::CreateCommonStates()
    {
        if (!m_device) return false;

        // 1. Alpha Blend State
        D3D11_BLEND_DESC blendDesc{};
        blendDesc.RenderTarget[0].BlendEnable = TRUE;
        blendDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
        blendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        blendDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        blendDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        blendDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        blendDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        blendDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;

        HRESULT hr = m_device->CreateBlendState(&blendDesc, &m_blendAlpha);
        if (FAILED(hr)) return false;

        // 2. Additive Blend State
        blendDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
        blendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
        blendDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        blendDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        blendDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
        blendDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;

        hr = m_device->CreateBlendState(&blendDesc, &m_blendAdditive);
        if (FAILED(hr)) return false;

        // 3. Opaque Blend State
        blendDesc.RenderTarget[0].BlendEnable = FALSE;
        hr = m_device->CreateBlendState(&blendDesc, &m_blendOpaque);
        if (FAILED(hr)) return false;

        // 4. Rasterizer State (Solid, Cull None)
        D3D11_RASTERIZER_DESC rastDesc{};
        rastDesc.FillMode = D3D11_FILL_SOLID;
        rastDesc.CullMode = D3D11_CULL_NONE;
        rastDesc.DepthClipEnable = TRUE;
        hr = m_device->CreateRasterizerState(&rastDesc, &m_rasterizerSolid);
        if (FAILED(hr)) return false;
        m_context->RSSetState(m_rasterizerSolid.Get());

        // 5. Depth Stencil Disabled
        D3D11_DEPTH_STENCIL_DESC dsDesc{};
        dsDesc.DepthEnable = FALSE;
        dsDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        dsDesc.StencilEnable = FALSE;
        hr = m_device->CreateDepthStencilState(&dsDesc, &m_depthStencilDisabled);
        if (FAILED(hr)) return false;
        m_context->OMSetDepthStencilState(m_depthStencilDisabled.Get(), 0);

        // 6. Sampler States
        D3D11_SAMPLER_DESC sampDesc{};
        sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sampDesc.MinLOD = 0;
        sampDesc.MaxLOD = D3D11_FLOAT32_MAX;
        hr = m_device->CreateSamplerState(&sampDesc, &m_samplerLinearClamp);
        if (FAILED(hr)) return false;

        sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
        sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_WRAP;
        sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
        hr = m_device->CreateSamplerState(&sampDesc, &m_samplerLinearWrap);
        if (FAILED(hr)) return false;

        sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        hr = m_device->CreateSamplerState(&sampDesc, &m_samplerPointClamp);
        if (FAILED(hr)) return false;

        // Bind default samplers
        ID3D11SamplerState* samplers[] = { m_samplerLinearClamp.Get(), m_samplerLinearWrap.Get(), m_samplerPointClamp.Get() };
        m_context->PSSetSamplers(0, 3, samplers);

        return true;
    }

    bool D3D11Renderer::CreateFullscreenVS()
    {
        return CompileVertexShaderFromSource(g_fullscreenVSSource, "VSMain", &m_fullscreenVS);
    }
}
