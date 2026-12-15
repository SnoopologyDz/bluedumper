#include "desktop_capture.hpp"
#include <algorithm>
#include <iostream>

namespace BlueDump::Graphics
{
    DesktopCapture::DesktopCapture()
        : m_lastCaptureTime(std::chrono::steady_clock::now())
    {
    }

    DesktopCapture::~DesktopCapture()
    {
        Shutdown();
    }

    bool DesktopCapture::Initialize(ID3D11Device* device, ID3D11DeviceContext* context, HWND hWnd)
    {
        if (!device || !context || !hWnd) return false;

        m_device = device;
        m_context = context;
        m_hWnd = hWnd;

        // Apply WDA_EXCLUDEFROMCAPTURE to exclude window from desktop capture
        SetCaptureExclusion(true);

        // Initialize duplication
        if (!ReinitializeDuplication())
        {
            // Desktop duplication might fail on VMs or headless sessions; capture falls back to acrylic
            m_initialized = false;
            return false;
        }

        m_initialized = true;
        m_consecutiveErrors = 0;
        return true;
    }

    void DesktopCapture::Shutdown()
    {
        if (m_exclusionEnabled && m_hWnd && IsWindow(m_hWnd))
        {
            SetCaptureExclusion(false);
        }

        m_duplication.Reset();
        m_desktopTexture.Reset();
        m_backdropTexture.Reset();
        m_backdropSRV.Reset();

        m_initialized = false;
        m_hasValidFrame = false;
        m_currentMonitor = nullptr;
    }

    void DesktopCapture::Invalidate()
    {
        m_hasValidFrame = false;
    }

    bool DesktopCapture::SetCaptureExclusion(bool exclude)
    {
        if (!m_hWnd || !IsWindow(m_hWnd)) return false;

        DWORD affinity = exclude ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE;
        BOOL result = SetWindowDisplayAffinity(m_hWnd, affinity);
        if (result)
        {
            m_exclusionEnabled = exclude;
            return true;
        }

        // On older Windows, WDA_EXCLUDEFROMCAPTURE might fail
        m_exclusionEnabled = false;
        return false;
    }

    bool DesktopCapture::ReinitializeDuplication()
    {
        m_duplication.Reset();
        m_desktopTexture.Reset();

        if (!m_device || !m_hWnd) return false;

        // Find which monitor the window is currently on
        HMONITOR hMon = MonitorFromWindow(m_hWnd, MONITOR_DEFAULTTONEAREST);
        if (!hMon) return false;

        m_currentMonitor = hMon;
        MONITORINFOEXW monInfo{};
        monInfo.cbSize = sizeof(monInfo);
        if (GetMonitorInfoW(hMon, &monInfo))
        {
            m_monitorRect = monInfo.rcMonitor;
        }
        else
        {
            return false;
        }

        // Locate corresponding DXGI Adapter and Output
        ComPtr<IDXGIDevice> dxgiDevice;
        HRESULT hr = m_device->QueryInterface(IID_PPV_ARGS(&dxgiDevice));
        if (FAILED(hr)) return false;

        ComPtr<IDXGIAdapter> dxgiAdapter;
        hr = dxgiDevice->GetAdapter(&dxgiAdapter);
        if (FAILED(hr)) return false;

        ComPtr<IDXGIOutput> targetOutput;
        for (UINT i = 0; dxgiAdapter->EnumOutputs(i, &targetOutput) != DXGI_ERROR_NOT_FOUND; ++i)
        {
            DXGI_OUTPUT_DESC desc;
            targetOutput->GetDesc(&desc);
            if (desc.Monitor == hMon)
            {
                break;
            }
            targetOutput.Reset();
        }

        if (!targetOutput)
        {
            // Fallback to primary output 0
            if (FAILED(dxgiAdapter->EnumOutputs(0, &targetOutput)))
            {
                return false;
            }
        }

        ComPtr<IDXGIOutput1> output1;
        hr = targetOutput.As(&output1);
        if (FAILED(hr)) return false;

        // Create Desktop Duplication
        hr = output1->DuplicateOutput(m_device, &m_duplication);
        if (FAILED(hr))
        {
            m_duplication.Reset();
            return false;
        }

        return true;
    }

    bool DesktopCapture::EnsureBackdropBuffer(int width, int height)
    {
        if (width <= 0 || height <= 0) return false;

        if (m_backdropTexture && m_backdropWidth == width && m_backdropHeight == height)
        {
            return true;
        }

        m_backdropWidth = width;
        m_backdropHeight = height;
        m_backdropTexture.Reset();
        m_backdropSRV.Reset();

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = m_backdropWidth;
        desc.Height = m_backdropHeight;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM; // Desktop Duplication default format
        desc.SampleDesc.Count = 1;
        desc.SampleDesc.Quality = 0;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        desc.CPUAccessFlags = 0;

        HRESULT hr = m_device->CreateTexture2D(&desc, nullptr, &m_backdropTexture);
        if (FAILED(hr)) return false;

        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = desc.Format;
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Texture2D.MostDetailedMip = 0;
        srvDesc.Texture2D.MipLevels = 1;

        hr = m_device->CreateShaderResourceView(m_backdropTexture.Get(), &srvDesc, &m_backdropSRV);
        return SUCCEEDED(hr);
    }

    bool DesktopCapture::CaptureUnderWindow(int windowWidth, int windowHeight)
    {
        if (!m_initialized && !ReinitializeDuplication())
        {
            return false;
        }

        if (!EnsureBackdropBuffer(windowWidth, windowHeight))
        {
            return false;
        }

        // Check if window has moved to another monitor
        HMONITOR hMon = MonitorFromWindow(m_hWnd, MONITOR_DEFAULTTONEAREST);
        if (hMon != m_currentMonitor)
        {
            if (!ReinitializeDuplication())
            {
                return m_hasValidFrame;
            }
        }

        // Get window client screen rectangle
        RECT clientRect{};
        GetClientRect(m_hWnd, &clientRect);
        POINT topLeft{ clientRect.left, clientRect.top };
        ClientToScreen(m_hWnd, &topLeft);

        int winScreenX = topLeft.x;
        int winScreenY = topLeft.y;
        int winW = (std::max)(1, static_cast<int>(clientRect.right - clientRect.left));
        int winH = (std::max)(1, static_cast<int>(clientRect.bottom - clientRect.top));

        // Acquire desktop frame with small timeout (e.g. 5ms) to prevent dropping app FPS
        DXGI_OUTDUPL_FRAME_INFO frameInfo{};
        ComPtr<IDXGIResource> desktopResource;

        HRESULT hr = m_duplication->AcquireNextFrame(5, &frameInfo, &desktopResource);

        if (hr == DXGI_ERROR_WAIT_TIMEOUT)
        {
            // Desktop is unchanged: smooth caching continues using existing frame
            return m_hasValidFrame;
        }

        if (FAILED(hr))
        {
            if (hr == DXGI_ERROR_ACCESS_LOST)
            {
                m_duplication.Reset();
                ReinitializeDuplication();
            }
            m_consecutiveErrors++;
            return m_hasValidFrame;
        }

        // New frame successfully acquired
        m_consecutiveErrors = 0;

        ComPtr<ID3D11Texture2D> acquiredTexture;
        hr = desktopResource.As(&acquiredTexture);
        if (SUCCEEDED(hr) && acquiredTexture)
        {
            // Determine source box in monitor coordinates
            D3D11_TEXTURE2D_DESC monDesc;
            acquiredTexture->GetDesc(&monDesc);

            int monLeft = m_monitorRect.left;
            int monTop = m_monitorRect.top;

            int relX = winScreenX - monLeft;
            int relY = winScreenY - monTop;

            int srcLeft = (std::clamp)(relX, 0, static_cast<int>(monDesc.Width));
            int srcTop = (std::clamp)(relY, 0, static_cast<int>(monDesc.Height));
            int srcRight = (std::clamp)(relX + winW, 0, static_cast<int>(monDesc.Width));
            int srcBottom = (std::clamp)(relY + winH, 0, static_cast<int>(monDesc.Height));

            if (srcRight > srcLeft && srcBottom > srcTop)
            {
                D3D11_BOX srcBox{};
                srcBox.left = static_cast<UINT>(srcLeft);
                srcBox.top = static_cast<UINT>(srcTop);
                srcBox.front = 0;
                srcBox.right = static_cast<UINT>(srcRight);
                srcBox.bottom = static_cast<UINT>(srcBottom);
                srcBox.back = 1;

                UINT dstX = static_cast<UINT>((std::max)(0, -relX));
                UINT dstY = static_cast<UINT>((std::max)(0, -relY));

                m_context->CopySubresourceRegion(
                    m_backdropTexture.Get(),
                    0,
                    dstX, dstY, 0,
                    acquiredTexture.Get(),
                    0,
                    &srcBox
                );

                m_hasValidFrame = true;
                m_lastCaptureTime = std::chrono::steady_clock::now();
            }
        }

        m_duplication->ReleaseFrame();
        return m_hasValidFrame;
    }
}
