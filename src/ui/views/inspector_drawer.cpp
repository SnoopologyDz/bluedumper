#include "inspector_drawer.hpp"
#include "../animations.hpp"
#include "glass/glass.h"
#include <imgui_internal.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace ui {

InspectorDrawer::InspectorDrawer() {
    AddLog("Snoopology inspector initialized.", 0);
}

float InspectorDrawer::GetCurrentVisibleWidth() const {
    float slide = AnimationManager::Get().drawerSlide.value; // 0.0f = open, 1.0f = closed
    return m_drawerWidth * (1.0f - slide);
}

void InspectorDrawer::AddLog(const std::string& text, int level) {
    auto now = std::chrono::system_clock::now();
    auto in_time_t = std::chrono::system_clock::to_time_t(now);
    std::tm tmBuf{};
    localtime_s(&tmBuf, &in_time_t);
    std::stringstream ss;
    ss << std::put_time(&tmBuf, "%H:%M:%S");

    LogLine line;
    line.timestamp = ss.str();
    line.text = text;
    line.level = level;
    m_logs.push_back(line);

    if (m_logs.size() > 500) {
        m_logs.erase(m_logs.begin(), m_logs.begin() + 100);
    }
}

void InspectorDrawer::ClearLog() {
    m_logs.clear();
}

void InspectorDrawer::SetProgress(float fraction, const std::string& status) {
    m_progressFraction = fraction;
    m_currentStatus = status;
}

void InspectorDrawer::Render(bool& isOpen,
                            const AppCardItem* selectedApp,
                            float topOffset,
                            std::function<void(const std::string& pkg, DumpMode mode, const std::string& abi)> onStartDump,
                            std::function<void(const std::string& pkg)> onRunDumper,
                            std::function<void(const std::string& pkg)> onOpenExplorer,
                            std::function<void(const std::string& pkg)> onOpenOutputFolder,
                            std::function<void(const std::string& pkg)> onOpenOffsetUpdater) {
    // Update spring animation target based on isOpen
    AnimationManager::Get().drawerSlide.SetTarget(isOpen ? 0.0f : 1.0f);
    float slide = AnimationManager::Get().drawerSlide.value;

    // If completely closed and resting, skip drawing
    if (slide >= 0.999f && !isOpen) {
        return;
    }

    float visibility = std::clamp(1.0f - slide, 0.0f, 1.0f);
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    float totalH = viewport->Size.y - topOffset;
    float currentX = viewport->Pos.x + viewport->Size.x - (m_drawerWidth * visibility);
    ImVec2 drawerPos = ImVec2(currentX, viewport->Pos.y + topOffset);
    ImVec2 drawerSize = ImVec2(m_drawerWidth, totalH);

    ImGui::SetNextWindowPos(drawerPos);
    ImGui::SetNextWindowSize(drawerSize);
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration |
                            ImGuiWindowFlags_NoMove |
                            ImGuiWindowFlags_NoSavedSettings |
                            ImGuiWindowFlags_NoBackground;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(20.0f, 16.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, std::clamp(visibility * 1.15f, 0.0f, 1.0f));

    if (ImGui::Begin("##InspectorDrawerPanel", nullptr, flags)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 pMin = drawerPos;
        ImVec2 pMax = ImVec2(drawerPos.x + drawerSize.x, drawerPos.y + drawerSize.y);

        // Submit liquidDX11 frosted glass backdrop for the drawer
        if (Glass::g && visibility > 0.05f) {
            Glass::Primitive p;
            p.cx = (pMin.x + pMax.x) * 0.5f;
            p.cy = (pMin.y + pMax.y) * 0.5f;
            p.hw = (pMax.x - pMin.x) * 0.5f;
            p.hh = (pMax.y - pMin.y) * 0.5f;
            p.corner_radius = 0.0f;
            p.fade = visibility;
            p.elevate = 1.2f;
            p.material = Glass::Material::Thick;
            Glass::g->Submit(p);
        }

        // Soft drop shadow extending towards the left
        Theme::DrawSoftShadow(dl, pMin, pMax, IM_COL32(0, 0, 0, (int)(165 * visibility)), 24.0f, 0.0f);

        // Obsidian frosted glass fill
        dl->AddRectFilled(pMin, pMax, IM_COL32(20, 6, 9, (int)(178 * visibility)));

        // Left border neon glow line
        dl->AddLine(ImVec2(pMin.x, pMin.y), ImVec2(pMin.x, pMax.y),
                    colors::ToU32(colors::CyberViolet, 0.85f * visibility), 1.5f);

        if (selectedApp) {
            RenderHeader(*selectedApp, isOpen);
            ImGui::Separator();
            ImGui::Spacing();

            RenderConfigSection(*selectedApp);
            ImGui::Spacing();

            RenderActionsSection(*selectedApp, onStartDump, onRunDumper,
                                 onOpenExplorer, onOpenOutputFolder, onOpenOffsetUpdater);
            ImGui::Spacing();

            RenderProgressSection();
            ImGui::Spacing();

            RenderLogConsole();
        } else {
            ImGui::SetCursorPosY(totalH * 0.4f);
            ImGui::TextColored(colors::TextMuted, "Select an app from the grid to inspect");
        }
    }
    ImGui::End();

    ImGui::PopStyleVar(2);
}

void InspectorDrawer::RenderHeader(const AppCardItem& app, bool& isOpen) {
    ImGui::BeginGroup();

    // Close button (X) on top-right
    float btnSize = 28.0f;
    ImGui::SetCursorPosX(m_drawerWidth - btnSize - 20.0f);
    if (ImGui::InvisibleButton("##drawer_close", ImVec2(btnSize, btnSize))) {
        isOpen = false;
    }
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 bMin = ImGui::GetItemRectMin();
        ImVec2 bMax = ImGui::GetItemRectMax();
        bool hov = ImGui::IsItemHovered();
        if (hov) dl->AddRectFilled(bMin, bMax, colors::ToU32(colors::ErrorCoral, 0.40f), 6.0f);
        ImVec2 center = ImVec2(bMin.x + btnSize * 0.5f, bMin.y + btnSize * 0.5f);
        ImU32 col = hov ? IM_COL32(255, 255, 255, 255) : colors::ToU32(colors::TextSecondary);
        Theme::DrawCloseIcon(dl, center, 5.0f, col, 1.5f);
    }

    // App Icon & Info Row
    ImGui::SetCursorPos(ImVec2(20.0f, 18.0f));
    float iconSize = 60.0f;
    ImVec2 iconPos = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    if (app.iconSrv) {
        dl->AddImageRounded((ImTextureID)app.iconSrv, iconPos,
                            ImVec2(iconPos.x + iconSize, iconPos.y + iconSize),
                            ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, 255), 10.0f);
    } else {
        ImU32 iconBg = app.hasIl2Cpp ? colors::ToU32(colors::CyberVioletDark, 0.90f) : IM_COL32(30, 41, 59, 230);
        dl->AddRectFilled(iconPos, ImVec2(iconPos.x + iconSize, iconPos.y + iconSize), iconBg, 10.0f);
        dl->AddRect(iconPos, ImVec2(iconPos.x + iconSize, iconPos.y + iconSize),
                    colors::ToU32(colors::CyberVioletLight, 0.8f), 10.0f, 0, 1.5f);

        const char* l = app.hasIl2Cpp ? "IL2CPP" : "APP";
        ImVec2 sz = ImGui::CalcTextSize(l);
        dl->AddText(ImVec2(iconPos.x + (iconSize - sz.x) * 0.5f, iconPos.y + (iconSize - sz.y) * 0.5f),
                    colors::ToU32(colors::TextPrimary), l);
    }

    ImGui::Dummy(ImVec2(iconSize, iconSize));
    ImGui::SameLine(0, 16.0f);

    ImGui::BeginGroup();
    std::string title = app.label.empty() ? app.packageName : app.label;
    if (title.length() > 30) title = title.substr(0, 28) + "..";
    if (Theme::FontBold) ImGui::PushFont(Theme::FontBold);
    ImGui::TextColored(colors::TextPrimary, "%s", title.c_str());
    if (Theme::FontBold) ImGui::PopFont();

    std::string pkgDisp = app.packageName;
    if (pkgDisp.length() > 36) pkgDisp = pkgDisp.substr(0, 34) + "..";
    ImGui::TextColored(colors::TextMuted, "%s", pkgDisp.c_str());

    std::string ver = app.version.empty() ? "v1.0" : ("v" + app.version);
    std::string abiDisp = app.abi.empty() ? "arm64-v8a" : app.abi;
    ImGui::TextColored(colors::TextSecondary, "%s  |  %s", ver.c_str(), abiDisp.c_str());
    ImGui::EndGroup();

    ImGui::EndGroup();
}

void InspectorDrawer::RenderConfigSection(const AppCardItem& app) {
    ImGui::TextColored(colors::NeonCyan, "DUMP CONFIGURATION");
    ImGui::Spacing();

    // Mode Selector
    ImGui::TextColored(colors::TextSecondary, "Mode:");
    ImGui::SameLine();

    int modeInt = (m_dumpMode == DumpMode::RootMemory) ? 0 : 1;
    if (ImGui::RadioButton("Root Memory (/proc/maps)", modeInt == 0)) {
        m_dumpMode = DumpMode::RootMemory;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Reads uncompressed/decrypted libil2cpp.so and global-metadata.dat from live memory.");
    }

    ImGui::SameLine(0, 12.0f);
    if (ImGui::RadioButton("APK Archive", modeInt == 1)) {
        m_dumpMode = DumpMode::ApkExtraction;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Pulls and decompresses libil2cpp.so and metadata directly from the installed APK.");
    }

    // ABI Selector
    ImGui::Spacing();
    ImGui::TextColored(colors::TextSecondary, "Target ABI:");
    ImGui::SameLine();

    const char* abis[] = { "arm64-v8a", "armeabi-v7a", "x86_64", "x86" };
    for (int i = 0; i < 4; ++i) {
        if (i > 0) ImGui::SameLine(0, 6.0f);
        bool selected = (m_selectedAbi == abis[i]);
        if (Theme::DrawCyberButton(abis[i], ImVec2(0, 24.0f),
                                   selected ? colors::NeonCyan : colors::TextMuted, selected)) {
            m_selectedAbi = abis[i];
        }
    }
}

void InspectorDrawer::RenderActionsSection(const AppCardItem& app,
                                          std::function<void(const std::string&, DumpMode, const std::string&)> onStartDump,
                                          std::function<void(const std::string&)> onRunDumper,
                                          std::function<void(const std::string&)> onOpenExplorer,
                                          std::function<void(const std::string&)> onOpenOutputFolder,
                                          std::function<void(const std::string&)> onOpenOffsetUpdater) {
    ImGui::TextColored(colors::NeonCyan, "ACTIONS");
    ImGui::Spacing();

    float fullW = m_drawerWidth - 40.0f;
    float btnW = (fullW - 8.0f) * 0.5f;

    // Row 1: Primary Dump & Decompile actions
    std::string dumpLabel = m_isRunning ? "Dumping..." : "Dump Binaries";
    if (Theme::DrawCyberButton(dumpLabel.c_str(), ImVec2(btnW, 36.0f), colors::CyberViolet, true)) {
        if (!m_isRunning && onStartDump) {
            onStartDump(app.packageName, m_dumpMode, m_selectedAbi);
        }
    }

    ImGui::SameLine(0, 8.0f);

    if (Theme::DrawCyberButton("Run Il2CppDumper", ImVec2(btnW, 36.0f), colors::NeonCyan, true)) {
        if (onRunDumper) {
            onRunDumper(app.packageName);
        }
    }

    ImGui::Spacing();

    // Row 2: Analysis Views (Code Explorer & Offset Updater)
    if (Theme::DrawCyberButton("Explore Code", ImVec2(btnW, 32.0f), colors::CyberVioletLight, false)) {
        if (onOpenExplorer) {
            onOpenExplorer(app.packageName);
        }
    }

    ImGui::SameLine(0, 8.0f);

    if (Theme::DrawCyberButton("Update Offsets", ImVec2(btnW, 32.0f), colors::EmeraldGreen, false)) {
        if (onOpenOffsetUpdater) {
            onOpenOffsetUpdater(app.packageName);
        }
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Open Offset Updater with this package's dump.cs & script.json");
    }

    ImGui::Spacing();

    // Row 3: Open Output Folder
    if (Theme::DrawCyberButton("Open Output Folder", ImVec2(fullW, 28.0f), colors::TextSecondary, false)) {
        if (onOpenOutputFolder) {
            onOpenOutputFolder(app.packageName);
        }
    }
}

void InspectorDrawer::RenderProgressSection() {
    ImGui::TextColored(colors::NeonCyan, "STATUS & PROGRESS");

    if (m_isRunning) {
        ImGui::SameLine();
        float rightEdge = m_drawerWidth - 22.0f;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 winPos = ImGui::GetWindowPos();

        // Pulsing status pill + rotating neon spinner
        float pulse = 0.55f + 0.45f * std::sin(AnimationManager::Get().globalTime * 4.0f);
        ImVec2 spinCenter(winPos.x + rightEdge - 8.0f, ImGui::GetItemRectMin().y + ImGui::GetItemRectSize().y * 0.5f);
        Theme::DrawSpinner(dl, spinCenter, 6.5f, colors::ToU32(colors::NeonCyanLight, 0.95f), 2.0f);

        const char* activeTag = "RUNNING";
        ImVec2 tagSz = ImGui::CalcTextSize(activeTag);
        dl->AddText(ImVec2(spinCenter.x - tagSz.x - 14.0f, ImGui::GetItemRectMin().y),
                    colors::ToU32(colors::NeonCyanLight, pulse), activeTag);
    }

    ImGui::Spacing();

    char progressText[128];
    if (m_isRunning && m_progressFraction < 0.0f) {
        snprintf(progressText, sizeof(progressText), "%s", m_currentStatus.c_str());
    } else {
        float pct = std::clamp(m_progressFraction, 0.0f, 1.0f) * 100.0f;
        snprintf(progressText, sizeof(progressText), "%s (%.0f%%)", m_currentStatus.c_str(), pct);
    }

    bool isIndeterminate = (m_isRunning && m_progressFraction < 0.0f);
    Theme::DrawNeonProgressBar(m_progressFraction, ImVec2(m_drawerWidth - 40.0f, 22.0f),
                               progressText, 0, 0, isIndeterminate);
}

void InspectorDrawer::RenderLogConsole() {
    ImGui::BeginGroup();

    ImGui::TextColored(colors::NeonCyan, "EXECUTION LOG");
    ImGui::SameLine();
    ImGui::SetCursorPosX(m_drawerWidth - 110.0f);

    if (ImGui::SmallButton("Clear")) {
        ClearLog();
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Copy")) {
        std::string allLogs;
        for (const auto& line : m_logs) {
            allLogs += "[" + line.timestamp + "] " + line.text + "\n";
        }
        ImGui::SetClipboardText(allLogs.c_str());
        ToastManager::Success("Copied execution log to clipboard");
    }

    float availH = (std::max)(130.0f, ImGui::GetContentRegionAvail().y - 4.0f);
    ImVec2 termSize(m_drawerWidth - 40.0f, availH);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(8, 10, 16, 230));
    ImGui::PushStyleColor(ImGuiCol_Border, colors::ToU32(colors::GlassBorder, 0.35f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 8.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));

    if (ImGui::BeginChild("##TerminalLogs", termSize, true)) {
        for (const auto& line : m_logs) {
            ImVec4 col = colors::TextSecondary;
            if (line.level == 1) col = colors::EmeraldGreen;
            else if (line.level == 2) col = colors::WarningAmber;
            else if (line.level == 3) col = colors::ErrorCoral;

            ImGui::TextColored(colors::TextMuted, "[%s]", line.timestamp.c_str());
            ImGui::SameLine(0, 6.0f);
            ImGui::PushStyleColor(ImGuiCol_Text, col);
            ImGui::TextWrapped("%s", line.text.c_str());
            ImGui::PopStyleColor();
        }

        if (m_autoScroll && ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) {
            ImGui::SetScrollHereY(1.0f);
        }
    }
    ImGui::EndChild();

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);

    ImGui::EndGroup();
}

} // namespace ui
