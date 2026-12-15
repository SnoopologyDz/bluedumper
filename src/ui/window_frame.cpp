#include "window_frame.hpp"
#include "theme.hpp"
#include "animations.hpp"
#include <windowsx.h>
#include <cstring>
#include <cmath>
#ifdef IsMaximized
#undef IsMaximized
#endif
#ifdef IsMinimized
#undef IsMinimized
#endif

namespace ui {

WindowFrame::WindowFrame(HWND hwnd) : m_hwnd(hwnd) {
}

bool WindowFrame::IsWindowMaximized() const {
    if (!m_hwnd) return false;
    WINDOWPLACEMENT wp;
    wp.length = sizeof(WINDOWPLACEMENT);
    if (GetWindowPlacement(m_hwnd, &wp)) {
        return wp.showCmd == SW_MAXIMIZE;
    }
    return false;
}

void WindowFrame::Minimize() {
    if (m_hwnd) {
        ShowWindow(m_hwnd, SW_MINIMIZE);
    }
}

void WindowFrame::MaximizeOrRestore() {
    if (m_hwnd) {
        if (IsWindowMaximized()) {
            ShowWindow(m_hwnd, SW_RESTORE);
        } else {
            ShowWindow(m_hwnd, SW_MAXIMIZE);
        }
    }
}

void WindowFrame::Close() {
    m_shouldClose = true;
    if (m_hwnd) {
        PostMessage(m_hwnd, WM_CLOSE, 0, 0);
    }
}

LRESULT WindowFrame::HandleWindowMessage(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam, bool& handled) {
    handled = false;

    switch (msg) {
    case WM_NCCALCSIZE: {
        // Remove standard non-client frame borders while preserving resize behaviors
        if (wParam == TRUE) {
            handled = true;
            return 0;
        }
        break;
    }

    case WM_NCHITTEST: {
        POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        POINT clientPt = pt;
        ScreenToClient(hWnd, &clientPt);

        RECT winRect;
        GetWindowRect(hWnd, &winRect);

        int x = pt.x - winRect.left;
        int y = pt.y - winRect.top;
        int w = winRect.right - winRect.left;
        int h = winRect.bottom - winRect.top;
        int border = (int)m_resizeBorderWidth;

        bool maximized = IsWindowMaximized();

        // Handle resize edges if not maximized
        if (!maximized) {
            if (x < border && y < border) { handled = true; return HTTOPLEFT; }
            if (x >= w - border && y < border) { handled = true; return HTTOPRIGHT; }
            if (x < border && y >= h - border) { handled = true; return HTBOTTOMLEFT; }
            if (x >= w - border && y >= h - border) { handled = true; return HTBOTTOMRIGHT; }
            if (y < border) { handled = true; return HTTOP; }
            if (y >= h - border) { handled = true; return HTBOTTOM; }
            if (x < border) { handled = true; return HTLEFT; }
            if (x >= w - border) { handled = true; return HTRIGHT; }
        }

        // Titlebar area
        if (clientPt.y >= 0 && clientPt.y < (int)m_titleBarHeight) {
            bool overButton = PtInRect(&m_refreshBtnRect, pt) ||
                              PtInRect(&m_settingsBtnRect, pt) ||
                              PtInRect(&m_minBtnRect, pt) ||
                              PtInRect(&m_maxBtnRect, pt) ||
                              PtInRect(&m_closeBtnRect, pt);
            if (overButton || (m_closeBtnRect.right == 0 && clientPt.x > (w - 280))) {
                handled = true;
                return HTCLIENT;
            }
            handled = true;
            return HTCAPTION;
        }

        handled = true;
        return HTCLIENT;
    }

    case WM_CLOSE: {
        m_shouldClose = true;
        break;
    }
    }

    return 0;
}

void WindowFrame::RenderTitleBar(const char* title, bool isDeviceConnected, const char* deviceModel,
                                 bool isRooted, bool& openSettingsRequest, bool& refreshDeviceRequest) {
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImVec2 barPos = viewport->Pos;
    ImVec2 barSize = ImVec2(viewport->Size.x, m_titleBarHeight);

    ImGui::SetNextWindowPos(barPos);
    ImGui::SetNextWindowSize(barSize);
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration |
                            ImGuiWindowFlags_NoMove |
                            ImGuiWindowFlags_NoSavedSettings |
                            ImGuiWindowFlags_NoBringToFrontOnFocus |
                            ImGuiWindowFlags_NoBackground;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);

    if (ImGui::Begin("##TitleBarWindow", nullptr, flags)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 pMin = barPos;
        ImVec2 pMax = ImVec2(barPos.x + barSize.x, barPos.y + barSize.y);

        // Glass Titlebar Background with subtle bottom border
        dl->AddRectFilled(pMin, pMax, IM_COL32(18, 5, 8, 178));
        dl->AddLine(ImVec2(pMin.x, pMax.y - 1.0f), ImVec2(pMax.x, pMax.y - 1.0f),
                    colors::ToU32(colors::GlassBorder, 0.65f), 1.0f);

        // App Logo Icon Badge
        float iconSize = 24.0f;
        ImVec2 iconPos = ImVec2(pMin.x + 14.0f, pMin.y + (m_titleBarHeight - iconSize) * 0.5f);
        ImVec2 iconMax = ImVec2(iconPos.x + iconSize, iconPos.y + iconSize);

        if (m_logoTex) {
            dl->AddImageRounded((ImTextureID)(intptr_t)m_logoTex, iconPos, iconMax,
                                ImVec2(0, 0), ImVec2(1, 1),
                                IM_COL32(255, 255, 255, 255), 6.0f);
            dl->AddRect(iconPos, iconMax, colors::ToU32(colors::NeonCyanLight, 0.55f), 6.0f, 0, 1.0f);
        } else {
            Theme::DrawLinearGradient(dl, iconPos, iconMax,
                                      colors::ToU32(colors::CyberViolet, 0.95f),
                                      colors::ToU32(colors::NeonCyan, 0.85f), 6.0f);
            dl->AddRect(iconPos, iconMax, colors::ToU32(colors::NeonCyanLight, 0.90f), 6.0f, 0, 1.0f);

            const char* glyph = "SN";
            ImVec2 gSz = ImGui::CalcTextSize(glyph);
            ImVec2 logoTextPos = ImVec2(iconPos.x + (iconSize - gSz.x) * 0.5f,
                                        iconPos.y + (iconSize - gSz.y) * 0.5f);
            dl->AddText(logoTextPos, IM_COL32(255, 255, 255, 255), glyph);
        }

        // Rebrand fallback if caller passes legacy "BlueDump"
        const char* brandTitle = (title && title[0] != '\0' && std::strcmp(title, "BlueDump") != 0)
            ? title
            : "Snoopology";

        // App Title & Subtitle
        ImGui::SetCursorPos(ImVec2(48.0f, (m_titleBarHeight - ImGui::GetTextLineHeight()) * 0.5f));
        if (Theme::FontBold) ImGui::PushFont(Theme::FontBold);
        ImGui::TextColored(colors::TextPrimary, "%s", brandTitle);
        if (Theme::FontBold) ImGui::PopFont();

        if (barSize.x > 880.0f) {
            ImGui::SameLine(0, 10.0f);
            ImGui::SetCursorPosY((m_titleBarHeight - ImGui::GetTextLineHeight()) * 0.5f);
            ImGui::TextColored(colors::TextMuted, "|");
            ImGui::SameLine(0, 10.0f);
            ImGui::SetCursorPosY((m_titleBarHeight - ImGui::GetTextLineHeight()) * 0.5f);
            ImGui::TextColored(colors::NeonCyanLight, "IL2CPP DUMPER & OFFSET UPDATER");
        }

        // Device Connection Pill in Titlebar
        if (barSize.x > 640.0f) {
            ImGui::SameLine(0, 22.0f);
            ImVec4 statusDotCol = isDeviceConnected ? colors::EmeraldGreen : colors::WarningAmber;
            const char* statusText = isDeviceConnected
                ? (deviceModel && deviceModel[0] ? deviceModel : "ADB Connected")
                : "No Device (127.0.0.1:5555)";

            ImVec2 dotPos = ImVec2(ImGui::GetCursorScreenPos().x + 2.0f, barPos.y + m_titleBarHeight * 0.5f);
            dl->AddCircleFilled(dotPos, 4.0f, colors::ToU32(statusDotCol));
            if (isDeviceConnected) {
                float pulse = 0.5f + 0.5f * std::sin(AnimationManager::Get().globalTime * 3.2f);
                dl->AddCircle(dotPos, 5.5f + pulse * 2.5f,
                              colors::ToU32(statusDotCol, 0.55f - pulse * 0.35f), 16, 1.2f);
            }

            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 14.0f);
            ImGui::SetCursorPosY((m_titleBarHeight - ImGui::GetTextLineHeight()) * 0.5f);
            ImGui::TextColored(isDeviceConnected ? colors::TextSecondary : colors::WarningAmber, "%s", statusText);

            if (isDeviceConnected && isRooted) {
                ImGui::SameLine(0, 8.0f);
                ImGui::SetCursorPosY((m_titleBarHeight - (ImGui::GetTextLineHeight() + 6.0f)) * 0.5f);
                Theme::DrawBadge("ROOTED", colors::EmeraldGreen, false, 4.0f);
            }
        }

        // Right side Window Control Buttons
        float btnWidth = 44.0f;
        float btnHeight = m_titleBarHeight - 1.0f;
        float rightGroupW = btnWidth * 3.0f + 4.0f + 34.0f * 2.0f + 12.0f;
        float currentX = barSize.x - rightGroupW;

        ImGui::SetCursorPos(ImVec2(currentX, 0.0f));

        // Refresh Device Button (vector icon)
        if (ImGui::InvisibleButton("##title_refresh", ImVec2(34.0f, btnHeight))) {
            refreshDeviceRequest = true;
            ImVec2 c = ImVec2((ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5f,
                              (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f);
            AnimationManager::Get().TriggerRipple(c, colors::ToU32(colors::NeonCyan, 0.5f));
        }
        {
            ImVec2 bMin = ImGui::GetItemRectMin();
            ImVec2 bMax = ImGui::GetItemRectMax();
            m_refreshBtnRect = { (LONG)bMin.x, (LONG)bMin.y, (LONG)bMax.x, (LONG)bMax.y };
            bool hov = ImGui::IsItemHovered();
            if (hov) dl->AddRectFilled(bMin, bMax, IM_COL32(255, 255, 255, 18));
            ImVec2 center((bMin.x + bMax.x) * 0.5f, (bMin.y + bMax.y) * 0.5f);
            Theme::DrawRefreshIcon(dl, center, 6.2f,
                                   hov ? colors::ToU32(colors::NeonCyan) : colors::ToU32(colors::TextSecondary), 1.6f);
            if (hov) ImGui::SetTooltip("Refresh connected BlueStacks / ADB instances");
        }

        ImGui::SameLine(0, 2.0f);

        // Settings Button (vector icon)
        if (ImGui::InvisibleButton("##title_settings", ImVec2(34.0f, btnHeight))) {
            openSettingsRequest = true;
            ImVec2 c = ImVec2((ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5f,
                              (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f);
            AnimationManager::Get().TriggerRipple(c, colors::ToU32(colors::CyberViolet, 0.5f));
        }
        {
            ImVec2 bMin = ImGui::GetItemRectMin();
            ImVec2 bMax = ImGui::GetItemRectMax();
            m_settingsBtnRect = { (LONG)bMin.x, (LONG)bMin.y, (LONG)bMax.x, (LONG)bMax.y };
            bool hov = ImGui::IsItemHovered();
            if (hov) dl->AddRectFilled(bMin, bMax, IM_COL32(255, 255, 255, 18));
            ImVec2 center((bMin.x + bMax.x) * 0.5f, (bMin.y + bMax.y) * 0.5f);
            Theme::DrawGearIcon(dl, center, 6.5f,
                                hov ? colors::ToU32(colors::CyberVioletLight) : colors::ToU32(colors::TextSecondary), 1.5f);
            if (hov) ImGui::SetTooltip("Settings & Preferences");
        }

        ImGui::SameLine(0, 10.0f);

        // Minimize Button
        if (ImGui::InvisibleButton("##title_min", ImVec2(btnWidth, btnHeight))) {
            Minimize();
        }
        {
            ImVec2 bMin = ImGui::GetItemRectMin();
            ImVec2 bMax = ImGui::GetItemRectMax();
            m_minBtnRect = { (LONG)bMin.x, (LONG)bMin.y, (LONG)bMax.x, (LONG)bMax.y };
            bool hov = ImGui::IsItemHovered();
            if (hov) dl->AddRectFilled(bMin, bMax, IM_COL32(255, 255, 255, 25));
            float cy = bMin.y + btnHeight * 0.5f;
            dl->AddLine(ImVec2(bMin.x + 17.0f, cy), ImVec2(bMax.x - 17.0f, cy),
                        hov ? IM_COL32(255, 255, 255, 255) : colors::ToU32(colors::TextSecondary), 1.5f);
        }

        ImGui::SameLine(0, 0);

        // Maximize / Restore Button
        if (ImGui::InvisibleButton("##title_max", ImVec2(btnWidth, btnHeight))) {
            MaximizeOrRestore();
        }
        {
            ImVec2 bMin = ImGui::GetItemRectMin();
            ImVec2 bMax = ImGui::GetItemRectMax();
            m_maxBtnRect = { (LONG)bMin.x, (LONG)bMin.y, (LONG)bMax.x, (LONG)bMax.y };
            bool hov = ImGui::IsItemHovered();
            if (hov) dl->AddRectFilled(bMin, bMax, IM_COL32(255, 255, 255, 25));

            bool maxed = IsWindowMaximized();
            float boxSize = 10.0f;
            ImVec2 boxMin = ImVec2(bMin.x + (btnWidth - boxSize) * 0.5f, bMin.y + (btnHeight - boxSize) * 0.5f);
            ImVec2 boxMax = ImVec2(boxMin.x + boxSize, boxMin.y + boxSize);
            ImU32 iconCol = hov ? IM_COL32(255, 255, 255, 255) : colors::ToU32(colors::TextSecondary);

            if (!maxed) {
                dl->AddRect(boxMin, boxMax, iconCol, 1.0f, 0, 1.5f);
            } else {
                dl->AddRect(ImVec2(boxMin.x + 2, boxMin.y - 2), ImVec2(boxMax.x + 2, boxMax.y - 2), iconCol, 1.0f, 0, 1.0f);
                dl->AddRect(ImVec2(boxMin.x - 1, boxMin.y + 1), ImVec2(boxMax.x - 1, boxMax.y + 1), iconCol, 1.0f, 0, 1.2f);
            }
        }

        ImGui::SameLine(0, 0);

        // Close Button
        if (ImGui::InvisibleButton("##title_close", ImVec2(btnWidth + 4.0f, btnHeight))) {
            Close();
        }
        {
            ImVec2 bMin = ImGui::GetItemRectMin();
            ImVec2 bMax = ImGui::GetItemRectMax();
            m_closeBtnRect = { (LONG)bMin.x, (LONG)bMin.y, (LONG)bMax.x, (LONG)bMax.y };
            bool hov = ImGui::IsItemHovered();
            if (hov) dl->AddRectFilled(bMin, bMax, colors::ToU32(colors::ErrorCoral, 0.90f));

            ImVec2 center = ImVec2(bMin.x + (btnWidth + 4.0f) * 0.5f, bMin.y + btnHeight * 0.5f);
            ImU32 iconCol = hov ? IM_COL32(255, 255, 255, 255) : colors::ToU32(colors::TextSecondary);
            Theme::DrawCloseIcon(dl, center, 5.0f, iconCol, 1.5f);
        }
    }
    ImGui::End();

    ImGui::PopStyleVar(2);
}

} // namespace ui
