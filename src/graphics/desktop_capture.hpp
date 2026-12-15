#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <memory>
#include <chrono>

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

namespace BlueDump::Graphics
{
    using Microsoft::WRL::ComPtr;

    class DesktopCapture
    {
    public:
        DesktopCapture();
        ~DesktopCapture();

        DesktopCapture(const DesktopCapture&) = delete;
        DesktopCapture& operator=(const DesktopCapture&) = delete;

        // Initialize DXGI Desktop Duplication on the monitor containing hWnd
        bool Initialize(ID3D11Device* device, ID3D11DeviceContext* context, HWND hWnd);
        void Shutdown();

        // Captures the screen region directly under the window without recursion
        bool CaptureUnderWindow(int windowWidth, int windowHeight);

        // Toggles window affinity (WDA_EXCLUDEFROMCAPTURE)
        bool SetCaptureExclusion(bool exclude);

        // Getters
        ID3D11ShaderResourceView* GetBackdropSRV() const { return m_backdropSRV.Get(); }
        ID3D11Texture2D*          GetBackdropTexture() const { return m_backdropTexture.Get(); }
        bool                      HasValidFrame() const { return m_hasValidFrame; }
        bool                      IsInitialized() const { return m_initialized; }
        bool                      IsExclusionEnabled() const { return m_exclusionEnabled; }

        void Invalidate();

    private:
        bool ReinitializeDuplication();
        bool EnsureBackdropBuffer(int width, int height);

        ID3D11Device*           m_device = nullptr;
        ID3D11DeviceContext*    m_context = nullptr;
        HWND                    m_hWnd = nullptr;

        ComPtr<IDXGIOutputDuplication> m_duplication;
        ComPtr<ID3D11Texture2D>        m_desktopTexture;
        ComPtr<ID3D11Texture2D>        m_backdropTexture;
        ComPtr<ID3D11ShaderResourceView> m_backdropSRV;

        HMONITOR m_currentMonitor = nullptr;
        RECT     m_monitorRect{};
        int      m_backdropWidth = 0;
        int      m_backdropHeight = 0;

        bool m_initialized = false;
        bool m_hasValidFrame = false;
        bool m_exclusionEnabled = false;

        std::chrono::steady_clock::time_point m_lastCaptureTime;
        int m_consecutiveErrors = 0;
    };
}
