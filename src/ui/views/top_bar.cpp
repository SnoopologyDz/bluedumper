#include "top_bar.hpp"
#include "../animations.hpp"
#include <imgui_internal.h>
#include <algorithm>
#include <cstdio>

namespace ui {

TopBar::TopBar() {}

void TopBar::Render(ViewMode& currentView,
                    char* searchFilterBuf, size_t searchFilterBufSize,
                    FilterCategory& currentFilter,
                    size_t totalApps, size_t filteredApps,
                    bool isDeviceConnected, const std::string& deviceSerial,
                    const std::string& deviceModel, bool isRooted,
                    bool& refreshRequested, bool& openSettingsRequested) {
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImVec2 pos = ImVec2(viewport->Pos.x, viewport->Pos.y + 44.0f); // Right below titlebar
    ImVec2 size = ImVec2(viewport->Size.x, m_barHeight);

    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(size);
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration |
                            ImGuiWindowFlags_NoMove |
                            ImGuiWindowFlags_NoSavedSettings |
                            ImGuiWindowFlags_NoBringToFrontOnFocus |
                            ImGuiWindowFlags_NoBackground;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f, 8.0f));

    if (ImGui::Begin("##TopBarView", nullptr, flags)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 pMin = pos;
        ImVec2 pMax = ImVec2(pos.x + size.x, pos.y + size.y);

        // Glass bar background (translucent dark crimson)
        dl->AddRectFilled(pMin, pMax, IM_COL32(20, 5, 8, 165));
        dl->AddLine(ImVec2(pMin.x, pMax.y - 1.0f), ImVec2(pMax.x, pMax.y - 1.0f),
                    colors::ToU32(colors::GlassBorder, 0.45f), 1.0f);

        // ------------------------------------------------------------------
        // Left: Navigation Tabs with Spring-Animated Pill & Glowing Underline
        // ------------------------------------------------------------------
        struct TabDef {
            ViewMode mode;
            const char* label;
            float width;
            ImVec4 accent;
        };
        const TabDef tabs[3] = {
            { ViewMode::AppGrid,       "Apps Grid",      102.0f, colors::CyberViolet },
            { ViewMode::CodeExplorer,  "Code Explorer",  120.0f, colors::NeonCyan },
            { ViewMode::OffsetUpdater, "Offset Updater", 124.0f, colors::EmeraldGreen }
        };

        float tabY = (m_barHeight - 32.0f) * 0.5f;
        float tabStartX = 16.0f;
        float tabGap = 6.0f;

        // Compute target rect for active tab indicator
        float activeRelX = tabStartX;
        float activeW = tabs[0].width;
        ImVec4 activeAccent = tabs[0].accent;
        {
            float curX = tabStartX;
            for (const auto& t : tabs) {
                if (t.mode == currentView) {
                    activeRelX = curX;
                    activeW = t.width;
                    activeAccent = t.accent;
                    break;
                }
                curX += t.width + tabGap;
            }
        }

        float dt = (std::min)(ImGui::GetIO().DeltaTime, 0.05f);
        if (!m_tabSpringInit) {
            m_tabPillX.SnapTo(activeRelX);
            m_tabPillW.SnapTo(activeW);
            m_tabSpringInit = true;
        } else {
            m_tabPillX.SetTarget(activeRelX);
            m_tabPillW.SetTarget(activeW);
            m_tabPillX.Update(dt);
            m_tabPillW.Update(dt);
        }

        // Draw animated active pill + glowing bottom underline behind tab labels
        {
            ImVec2 pillMin(pMin.x + m_tabPillX.value, pMin.y + tabY);
            ImVec2 pillMax(pillMin.x + m_tabPillW.value, pillMin.y + 32.0f);
            dl->AddRectFilled(pillMin, pillMax, colors::ToU32(activeAccent, 0.20f), 8.0f);
            dl->AddRect(pillMin, pillMax, colors::ToU32(activeAccent, 0.55f), 8.0f, 0, 1.0f);

            // Glowing underline bar
            ImVec2 ulMin(pillMin.x + 12.0f, pMax.y - 3.5f);
            ImVec2 ulMax(pillMax.x - 12.0f, pMax.y - 0.5f);
            dl->AddRectFilled(ImVec2(ulMin.x - 4.0f, ulMin.y - 2.0f),
                              ImVec2(ulMax.x + 4.0f, ulMax.y + 1.0f),
                              colors::ToU32(activeAccent, 0.25f), 2.0f);
            dl->AddRectFilled(ulMin, ulMax, colors::ToU32(activeAccent, 0.95f), 1.5f);
        }

        // Render clickable tab items
        ImGui::SetCursorPos(ImVec2(tabStartX, tabY));
        for (int i = 0; i < 3; ++i) {
            if (i > 0) ImGui::SameLine(0, tabGap);
            const auto& t = tabs[i];
            bool isActive = (currentView == t.mode);

            ImGui::PushID(i);
            ImVec2 tPos = ImGui::GetCursorScreenPos();
            if (ImGui::InvisibleButton("##nav_tab", ImVec2(t.width, 32.0f))) {
                currentView = t.mode;
                AnimationManager::Get().TriggerRipple(
                    ImVec2(tPos.x + t.width * 0.5f, tPos.y + 16.0f),
                    colors::ToU32(t.accent, 0.45f), 90.0f, 0.35f);
            }
            bool hov = ImGui::IsItemHovered();
            if (hov && !isActive) {
                dl->AddRectFilled(tPos, ImVec2(tPos.x + t.width, tPos.y + 32.0f),
                                  IM_COL32(255, 255, 255, 14), 8.0f);
            }

            ImVec2 txtSz = ImGui::CalcTextSize(t.label);
            ImVec2 txtPos(tPos.x + (t.width - txtSz.x) * 0.5f,
                          tPos.y + (32.0f - txtSz.y) * 0.5f);
            ImU32 txtCol = isActive ? colors::ToU32(colors::TextPrimary)
                         : hov      ? colors::ToU32(colors::TextSecondary)
                                    : colors::ToU32(colors::TextMuted);
            dl->AddText(txtPos, txtCol, t.label);
            ImGui::PopID();
        }

        float afterTabsX = tabStartX + tabs[0].width + tabs[1].width + tabs[2].width + tabGap * 2.0f + 16.0f;

        // ------------------------------------------------------------------
        // Right: Device Status & Action Buttons
        // ------------------------------------------------------------------
        const float rightActionW = 166.0f; // Refresh (76) + Settings (82) + gap (8)
        float deviceTextW = isDeviceConnected ? (isRooted ? 185.0f : 135.0f) : 175.0f;
        float rightSectionX = size.x - rightActionW - deviceTextW - 18.0f;

        // ------------------------------------------------------------------
        // Center: Filter Category Pills & Search (AppGrid only)
        // ------------------------------------------------------------------
        if (currentView == ViewMode::AppGrid && rightSectionX > afterTabsX + 180.0f) {
            auto drawFilterBtn = [&](const char* label, FilterCategory cat) {
                bool active = (currentFilter == cat);
                ImVec4 accent = active ? colors::CyberVioletLight : colors::TextMuted;
                if (Theme::DrawCyberButton(label, ImVec2(0, 28.0f), accent, active)) {
                    currentFilter = cat;
                }
            };

            ImGui::SetCursorPos(ImVec2(afterTabsX, (m_barHeight - 28.0f) * 0.5f));
            drawFilterBtn("All", FilterCategory::All);
            ImGui::SameLine(0, 4.0f);
            drawFilterBtn("IL2CPP", FilterCategory::Il2CppOnly);
            ImGui::SameLine(0, 4.0f);
            drawFilterBtn("User", FilterCategory::UserOnly);

            float cursorNowX = ImGui::GetCursorPosX() + 14.0f;
            float availForSearch = rightSectionX - cursorNowX - 16.0f;

            if (availForSearch >= 110.0f) {
                bool showCount = availForSearch >= 250.0f;
                float searchWidth = showCount
                    ? std::clamp(availForSearch - 86.0f, 120.0f, 220.0f)
                    : std::clamp(availForSearch - 28.0f, 110.0f, 220.0f);

                ImGui::SameLine(0, 14.0f);
                ImGui::SetNextItemWidth(searchWidth);
                ImGui::SetCursorPosY((m_barHeight - 32.0f) * 0.5f);

                ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 16.0f);
                ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(20, 26, 42, 185));
                ImGui::PushStyleColor(ImGuiCol_Border, colors::ToU32(colors::GlassBorder, 0.5f));

                ImGui::InputTextWithHint("##SearchApps", "Search apps, packages...", searchFilterBuf, searchFilterBufSize);

                ImGui::PopStyleColor(2);
                ImGui::PopStyleVar();

                // Vector Clear button
                if (searchFilterBuf[0] != '\0') {
                    ImGui::SameLine(0, 4.0f);
                    ImGui::SetCursorPosY((m_barHeight - 24.0f) * 0.5f);
                    if (ImGui::InvisibleButton("##ClearSearchBtn", ImVec2(24.0f, 24.0f))) {
                        searchFilterBuf[0] = '\0';
                    }
                    ImVec2 cMin = ImGui::GetItemRectMin();
                    ImVec2 cMax = ImGui::GetItemRectMax();
                    bool hov = ImGui::IsItemHovered();
                    if (hov) dl->AddRectFilled(cMin, cMax, IM_COL32(255, 255, 255, 22), 6.0f);
                    Theme::DrawCloseIcon(dl, ImVec2((cMin.x + cMax.x) * 0.5f, (cMin.y + cMax.y) * 0.5f),
                                         4.0f, hov ? colors::ToU32(colors::ErrorCoral) : colors::ToU32(colors::TextSecondary), 1.4f);
                }

                if (showCount) {
                    ImGui::SameLine(0, 12.0f);
                    ImGui::SetCursorPosY((m_barHeight - ImGui::GetTextLineHeight()) * 0.5f);
                    char countBuf[64];
                    if (filteredApps != totalApps) {
                        snprintf(countBuf, sizeof(countBuf), "%zu / %zu", filteredApps, totalApps);
                    } else {
                        snprintf(countBuf, sizeof(countBuf), "%zu apps", totalApps);
                    }
                    ImGui::TextColored(colors::TextMuted, "%s", countBuf);
                }
            }
        }

        // Render Right Section
        ImGui::SetCursorPos(ImVec2(rightSectionX, (m_barHeight - ImGui::GetTextLineHeight()) * 0.5f));

        if (isDeviceConnected) {
            std::string label = deviceModel.empty() ? deviceSerial : deviceModel;
            if (label.length() > 16) label = label.substr(0, 14) + "..";

            ImGui::TextColored(colors::NeonCyan, "ADB:");
            ImGui::SameLine(0, 5.0f);
            ImGui::TextColored(colors::TextPrimary, "%s", label.c_str());

            if (isRooted) {
                ImGui::SameLine(0, 6.0f);
                ImGui::SetCursorPosY((m_barHeight - (ImGui::GetTextLineHeight() + 6.0f)) * 0.5f);
                Theme::DrawBadge("ROOT", colors::EmeraldGreen, true, 4.0f);
            }
        } else {
            ImGui::TextColored(colors::WarningAmber, "ADB Offline (5555)");
        }

        ImGui::SetCursorPos(ImVec2(size.x - rightActionW - 16.0f, (m_barHeight - 28.0f) * 0.5f));
        if (Theme::DrawCyberButton("Refresh", ImVec2(76.0f, 28.0f), colors::NeonCyan, false)) {
            refreshRequested = true;
            ImVec2 c = ImVec2((ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5f,
                              (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f);
            AnimationManager::Get().TriggerRipple(c, colors::ToU32(colors::NeonCyan, 0.45f));
        }

        ImGui::SameLine(0, 8.0f);
        if (Theme::DrawCyberButton("Settings", ImVec2(82.0f, 28.0f), colors::CyberVioletLight, false)) {
            openSettingsRequested = true;
            ImVec2 c = ImVec2((ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5f,
                              (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f);
            AnimationManager::Get().TriggerRipple(c, colors::ToU32(colors::CyberVioletLight, 0.45f));
        }
    }
    ImGui::End();

    ImGui::PopStyleVar();
}

} // namespace ui
