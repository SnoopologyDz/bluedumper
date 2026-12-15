#pragma once

#include <windows.h>
#include <d3d11.h>
#ifdef IsMaximized
#undef IsMaximized
#endif
#ifdef IsMinimized
#undef IsMinimized
#endif
#include <dwmapi.h>
#include <imgui.h>
#include <string>

namespace ui {

class WindowFrame {
public:
    WindowFrame(HWND hwnd = nullptr);

    void SetHwnd(HWND hwnd) { m_hwnd = hwnd; }
    HWND GetHwnd() const { return m_hwnd; }

    // Win32 message handling helper for WM_NCHITTEST and borderless resizing
    LRESULT HandleWindowMessage(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam, bool& handled);

    // Render the custom cyber glass titlebar at the top of the window
    void RenderTitleBar(const char* title, bool isDeviceConnected, const char* deviceModel,
                        bool isRooted, bool& openSettingsRequest, bool& refreshDeviceRequest);

    bool ShouldClose() const { return m_shouldClose; }
    bool IsWindowMaximized() const;

    void Minimize();
    void MaximizeOrRestore();
    void Close();

    float GetTitleBarHeight() const { return m_titleBarHeight; }

    // Optional logo image drawn in place of the "SN" badge in the title bar
    void SetLogoTexture(ID3D11ShaderResourceView* srv) { m_logoTex = srv; }

private:
    HWND m_hwnd = nullptr;
    ID3D11ShaderResourceView* m_logoTex = nullptr;
    float m_titleBarHeight = 44.0f;
    float m_resizeBorderWidth = 6.0f;
    bool m_shouldClose = false;

    // Track titlebar button rects in screen coordinates for WM_NCHITTEST exclusion
    RECT m_closeBtnRect{0, 0, 0, 0};
    RECT m_maxBtnRect{0, 0, 0, 0};
    RECT m_minBtnRect{0, 0, 0, 0};
    RECT m_settingsBtnRect{0, 0, 0, 0};
    RECT m_refreshBtnRect{0, 0, 0, 0};
};

} // namespace ui
