#include "settings_modal.hpp"
#include "../animations.hpp"
#include "glass/glass.h"
#include <imgui_internal.h>
#include <windows.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <algorithm>

namespace ui {

namespace {

std::string WideToUtf8(const wchar_t* wstr) {
    if (!wstr || wstr[0] == L'\0') return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out((size_t)(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), len, nullptr, nullptr);
    return out;
}

bool BrowseOpenFileW(HWND owner, const wchar_t* filter, const wchar_t* title, char* outBuf, size_t outBufSize) {
    wchar_t fileBuf[MAX_PATH] = {0};
    OPENFILENAMEW ofn = {0};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle = title;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        std::string utf8 = WideToUtf8(fileBuf);
        if (!utf8.empty()) {
            strncpy_s(outBuf, outBufSize, utf8.c_str(), _TRUNCATE);
            return true;
        }
    }
    return false;
}

bool BrowseFolderW(HWND owner, const wchar_t* title, char* outBuf, size_t outBufSize) {
    HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool shouldUninit = (hrInit == S_OK || hrInit == S_FALSE);

    bool picked = false;
    IFileOpenDialog* pFileOpen = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL,
                                  IID_IFileOpenDialog, reinterpret_cast<void**>(&pFileOpen));
    if (SUCCEEDED(hr) && pFileOpen) {
        DWORD opts = 0;
        if (SUCCEEDED(pFileOpen->GetOptions(&opts))) {
            pFileOpen->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        }
        if (title) {
            pFileOpen->SetTitle(title);
        }
        if (SUCCEEDED(pFileOpen->Show(owner))) {
            IShellItem* pItem = nullptr;
            if (SUCCEEDED(pFileOpen->GetResult(&pItem)) && pItem) {
                PWSTR pszFilePath = nullptr;
                if (SUCCEEDED(pItem->GetDisplayName(SIGDN_FILESYSPATH, &pszFilePath)) && pszFilePath) {
                    std::string utf8 = WideToUtf8(pszFilePath);
                    if (!utf8.empty()) {
                        strncpy_s(outBuf, outBufSize, utf8.c_str(), _TRUNCATE);
                        picked = true;
                    }
                    CoTaskMemFree(pszFilePath);
                }
                pItem->Release();
            }
        }
        pFileOpen->Release();
    }

    if (shouldUninit) {
        CoUninitialize();
    }
    return picked;
}

} // namespace

SettingsModal::SettingsModal() {
}

void SettingsModal::SyncFromSettings(const AppSettings& s) {
    strncpy_s(m_adbPathBuf, s.adbPath.c_str(), _TRUNCATE);
    strncpy_s(m_dumperPathBuf, s.dumperExePath.c_str(), _TRUNCATE);
    strncpy_s(m_outputDirBuf, s.outputDir.c_str(), _TRUNCATE);
    strncpy_s(m_serialBuf, s.customDeviceSerial.c_str(), _TRUNCATE);

    strncpy_s(m_offsetMappingsBuf, s.offsetMappingsPath.c_str(), _TRUNCATE);
    strncpy_s(m_offsetFingerprintsBuf, s.offsetFingerprintsPath.c_str(), _TRUNCATE);
    strncpy_s(m_offsetOutputDirBuf, s.offsetOutputDir.c_str(), _TRUNCATE);
}

void SettingsModal::SyncToSettings(AppSettings& s) {
    s.adbPath = m_adbPathBuf;
    s.dumperExePath = m_dumperPathBuf;
    s.outputDir = m_outputDirBuf;
    s.customDeviceSerial = m_serialBuf;

    s.offsetMappingsPath = m_offsetMappingsBuf;
    s.offsetFingerprintsPath = m_offsetFingerprintsBuf;
    s.offsetOutputDir = m_offsetOutputDirBuf;
}

void SettingsModal::SetAdbTestResult(const std::string& result, bool success) {
    m_adbTestStatus = result;
    m_adbTestSuccess = success;
}

void SettingsModal::Render(bool& isOpen, AppSettings& settings,
                           std::function<void(const std::string&)> onTestAdbConnection) {
    auto& anim = AnimationManager::Get();
    anim.modalFade.SetTarget(isOpen ? 1.0f : 0.0f);
    anim.modalScale.SetTarget(isOpen ? 1.0f : 0.92f);

    float fade = std::clamp(anim.modalFade.value, 0.0f, 1.0f);
    float scale = std::clamp(anim.modalScale.value, 0.85f, 1.02f);

    if (isOpen && !m_wasOpen) {
        SyncFromSettings(settings);
    }
    m_wasOpen = isOpen;

    if (fade <= 0.005f && !isOpen && !ImGui::IsPopupOpen("SettingsDialogModal")) {
        return;
    }

    if (isOpen) {
        ImGui::OpenPopup("SettingsDialogModal");
    }

    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImVec2 baseSize(620.0f, 470.0f);
    ImVec2 modalSize(baseSize.x * scale, baseSize.y * scale);
    ImVec2 modalPos(viewport->Pos.x + (viewport->Size.x - modalSize.x) * 0.5f,
                    viewport->Pos.y + (viewport->Size.y - modalSize.y) * 0.5f);

    ImGui::SetNextWindowPos(modalPos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(modalSize, ImGuiCond_Always);

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoResize |
                            ImGuiWindowFlags_NoMove |
                            ImGuiWindowFlags_NoCollapse |
                            ImGuiWindowFlags_NoTitleBar |
                            ImGuiWindowFlags_NoSavedSettings;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f, 20.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, fade);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(10, 13, 22, (int)(246 * fade)));
    ImGui::PushStyleColor(ImGuiCol_Border, colors::ToU32(colors::CyberViolet, 0.72f * fade));
    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4(0.02f, 0.03f, 0.05f, 0.65f * fade));

    HWND ownerHwnd = viewport->PlatformHandle ? reinterpret_cast<HWND>(viewport->PlatformHandle) : nullptr;

    if (ImGui::BeginPopupModal("SettingsDialogModal", nullptr, flags)) {
        if (!isOpen && fade <= 0.02f) {
            ImGui::CloseCurrentPopup();
        }
        if (isOpen && ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            isOpen = false;
        }

        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 pMin = ImGui::GetWindowPos();
        ImVec2 pMax = ImVec2(pMin.x + modalSize.x, pMin.y + modalSize.y);

        // Submit liquidDX11 frosted glass behind the modal
        if (Glass::g && fade > 0.05f) {
            Glass::Primitive p;
            p.cx = (pMin.x + pMax.x) * 0.5f;
            p.cy = (pMin.y + pMax.y) * 0.5f;
            p.hw = (pMax.x - pMin.x) * 0.5f;
            p.hh = (pMax.y - pMin.y) * 0.5f;
            p.corner_radius = 14.0f;
            p.fade = fade;
            p.elevate = 1.6f;
            p.material = Glass::Material::Thick;
            Glass::g->Submit(p);
        }

        Theme::DrawGlowingBorder(dl, pMin, pMax, colors::ToU32(colors::CyberViolet, 0.65f * fade),
                                 14.0f, 1.2f, 10.0f * fade);

        // Header
        if (Theme::FontBold) ImGui::PushFont(Theme::FontBold);
        ImGui::TextColored(colors::TextPrimary, "SNOWPOOLOGY TOOLS — SETTINGS");
        if (Theme::FontBold) ImGui::PopFont();

        ImGui::SameLine(modalSize.x - 50.0f);
        if (ImGui::InvisibleButton("##modal_close", ImVec2(26.0f, 26.0f))) {
            isOpen = false;
        }
        {
            ImVec2 cMin = ImGui::GetItemRectMin();
            ImVec2 cMax = ImGui::GetItemRectMax();
            bool hov = ImGui::IsItemHovered();
            if (hov) dl->AddRectFilled(cMin, cMax, colors::ToU32(colors::ErrorCoral, 0.35f), 6.0f);
            Theme::DrawCloseIcon(dl, ImVec2((cMin.x + cMax.x) * 0.5f, (cMin.y + cMax.y) * 0.5f),
                                 5.0f, hov ? IM_COL32(255, 255, 255, 255) : colors::ToU32(colors::TextSecondary), 1.5f);
        }

        ImGui::Separator();
        ImGui::Spacing();

        if (ImGui::BeginTabBar("##SettingsTabs")) {
            // Tab 1: Graphics Engine
            if (ImGui::BeginTabItem("Graphics & Glass")) {
                ImGui::Spacing();
                ImGui::TextColored(colors::NeonCyan, "liquidDX11 Glassmorphism Pipeline");
                ImGui::Spacing();

                ImGui::Checkbox("Enable Live Desktop Capture (DXGI Output Duplication)", &settings.enableDesktopCapture);
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Captures the desktop area directly behind SnowPoloogy Tools and applies refractive Dual Kawase blur.\nUncheck to use high-performance internal frosted acrylic backdrop.");
                }

                ImGui::Spacing();
                ImGui::SliderFloat("Blur Intensity", &settings.blurIntensity, 0.2f, 2.5f, "%.2fx");
                ImGui::SliderFloat("Glass Tint Opacity", &settings.glassTintAlpha, 0.2f, 1.0f, "%.2f");

                ImGui::Spacing();
                ImGui::Checkbox("Spring Physics Animations (Cards, Tabs & Drawer)", &settings.enableSpringAnimations);
                ImGui::Checkbox("Vertical Sync (VSync 60 FPS)", &settings.enableVsync);

                ImGui::EndTabItem();
            }

            // Tab 2: ADB & BlueStacks
            if (ImGui::BeginTabItem("ADB & BlueStacks")) {
                ImGui::Spacing();
                ImGui::TextColored(colors::NeonCyan, "Android Debug Bridge");
                ImGui::Spacing();

                ImGui::TextColored(colors::TextSecondary, "ADB Path:");
                ImGui::SetNextItemWidth(450.0f);
                ImGui::InputText("##AdbPath", m_adbPathBuf, sizeof(m_adbPathBuf));
                ImGui::SameLine();
                if (Theme::DrawCyberButton("...##BrowseAdb", ImVec2(42.0f, 30.0f), colors::CyberVioletLight, false)) {
                    BrowseOpenFileW(ownerHwnd,
                                    L"ADB Executable (adb.exe;HD-Adb.exe)\0*.exe\0All Files (*.*)\0*.*\0",
                                    L"Select ADB Executable",
                                    m_adbPathBuf, sizeof(m_adbPathBuf));
                }

                ImGui::Spacing();
                if (ImGui::Button("Auto-Detect BlueStacks HD-Adb.exe")) {
                    const char* defaultBs = "C:\\Program Files\\BlueStacks_nxt\\HD-Adb.exe";
                    strncpy_s(m_adbPathBuf, defaultBs, _TRUNCATE);
                }

                ImGui::Spacing();
                ImGui::TextColored(colors::TextSecondary, "Target Device / Port:");
                ImGui::SetNextItemWidth(220.0f);
                ImGui::InputText("##TargetDevice", m_serialBuf, sizeof(m_serialBuf));

                ImGui::Spacing();
                if (Theme::DrawCyberButton(" Test Connection ", ImVec2(145.0f, 30.0f), colors::NeonCyan, false)) {
                    SyncToSettings(settings);
                    if (onTestAdbConnection) {
                        onTestAdbConnection(settings.adbPath);
                    }
                }

                if (!m_adbTestStatus.empty()) {
                    ImGui::SameLine(0, 10.0f);
                    ImVec4 statusCol = m_adbTestSuccess ? colors::EmeraldGreen : colors::ErrorCoral;
                    ImGui::TextColored(statusCol, "%s", m_adbTestStatus.c_str());
                }

                ImGui::EndTabItem();
            }

            // Tab 3: Il2CppDumper
            if (ImGui::BeginTabItem("Il2CppDumper")) {
                ImGui::Spacing();
                ImGui::TextColored(colors::NeonCyan, "Il2CppDumper Configuration");
                ImGui::Spacing();

                ImGui::TextColored(colors::TextSecondary, "Il2CppDumper Executable:");
                ImGui::SetNextItemWidth(450.0f);
                ImGui::InputText("##DumperPath", m_dumperPathBuf, sizeof(m_dumperPathBuf));
                ImGui::SameLine();
                if (Theme::DrawCyberButton("...##BrowseDumper", ImVec2(42.0f, 30.0f), colors::CyberVioletLight, false)) {
                    BrowseOpenFileW(ownerHwnd,
                                    L"Il2CppDumper (Il2CppDumper.exe)\0*.exe\0All Files (*.*)\0*.*\0",
                                    L"Select Il2CppDumper.exe",
                                    m_dumperPathBuf, sizeof(m_dumperPathBuf));
                }

                ImGui::Spacing();
                ImGui::TextColored(colors::TextSecondary, "Output Folder:");
                ImGui::SetNextItemWidth(450.0f);
                ImGui::InputText("##OutputDir", m_outputDirBuf, sizeof(m_outputDirBuf));
                ImGui::SameLine();
                if (Theme::DrawCyberButton("...##BrowseOutDir", ImVec2(42.0f, 30.0f), colors::NeonCyan, false)) {
                    BrowseFolderW(ownerHwnd, L"Select Dump Output Folder", m_outputDirBuf, sizeof(m_outputDirBuf));
                }

                ImGui::Spacing();
                ImGui::Checkbox("ForceDump (Required for encrypted/obfuscated Il2Cpp)", &settings.optForceDump);
                ImGui::Checkbox("GenerateStruct (il2cpp.h C/C++ header for Ghidra / IDA)", &settings.optGenerateStruct);
                ImGui::Checkbox("GenerateDummyDll (Assembly-CSharp.dll for dnSpy / ILSpy)", &settings.optGenerateDummyDll);

                ImGui::EndTabItem();
            }

            // Tab 4: Offset Updater
            if (ImGui::BeginTabItem("Offset Updater")) {
                ImGui::Spacing();
                ImGui::TextColored(colors::EmeraldGreen, "Offset Updater & Fingerprint Engine");
                ImGui::Spacing();

                ImGui::TextColored(colors::TextSecondary, "Custom Mappings JSON:");
                ImGui::SetNextItemWidth(450.0f);
                ImGui::InputText("##OffsetMappings", m_offsetMappingsBuf, sizeof(m_offsetMappingsBuf));
                ImGui::SameLine();
                if (Theme::DrawCyberButton("...##BrowseMappings", ImVec2(42.0f, 30.0f), colors::EmeraldGreen, false)) {
                    BrowseOpenFileW(ownerHwnd,
                                    L"JSON Files (*.json)\0*.json\0All Files (*.*)\0*.*\0",
                                    L"Select Mappings JSON",
                                    m_offsetMappingsBuf, sizeof(m_offsetMappingsBuf));
                }

                ImGui::Spacing();
                ImGui::TextColored(colors::TextSecondary, "Fingerprints Database JSON:");
                ImGui::SetNextItemWidth(450.0f);
                ImGui::InputText("##OffsetFingerprints", m_offsetFingerprintsBuf, sizeof(m_offsetFingerprintsBuf));
                ImGui::SameLine();
                if (Theme::DrawCyberButton("...##BrowseFingerprints", ImVec2(42.0f, 30.0f), colors::EmeraldGreen, false)) {
                    BrowseOpenFileW(ownerHwnd,
                                    L"JSON Files (*.json)\0*.json\0All Files (*.*)\0*.*\0",
                                    L"Select Fingerprints JSON",
                                    m_offsetFingerprintsBuf, sizeof(m_offsetFingerprintsBuf));
                }

                ImGui::Spacing();
                ImGui::TextColored(colors::TextSecondary, "Generated Headers Output Folder:");
                ImGui::SetNextItemWidth(450.0f);
                ImGui::InputText("##OffsetOutDir", m_offsetOutputDirBuf, sizeof(m_offsetOutputDirBuf));
                ImGui::SameLine();
                if (Theme::DrawCyberButton("...##BrowseOffsetOut", ImVec2(42.0f, 30.0f), colors::NeonCyan, false)) {
                    BrowseFolderW(ownerHwnd, L"Select Offset Headers Output Folder",
                                  m_offsetOutputDirBuf, sizeof(m_offsetOutputDirBuf));
                }

                ImGui::Spacing();
                ImGui::Checkbox("Auto-populate Offset Updater paths after Il2CppDumper completes",
                                &settings.offsetAutoLoadAfterDump);

                ImGui::EndTabItem();
            }

            // Tab 5: About
            if (ImGui::BeginTabItem("About")) {
                ImGui::Spacing();
                if (Theme::FontBold) ImGui::PushFont(Theme::FontBold);
                ImGui::TextColored(colors::CyberVioletLight, "SnowPoloogy Tools — Native Edition");
                if (Theme::FontBold) ImGui::PopFont();
                ImGui::TextColored(colors::NeonCyanLight, "IL2CPP DUMPER & OFFSET UPDATER");
                ImGui::TextColored(colors::TextMuted, "High-performance IL2CPP dumper, explorer & offset updater for BlueStacks 5");
                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();

                ImGui::BulletText("Metadata v31 40-byte Il2CppMethodDefinition fix integrated");
                ImGui::BulletText("Metadata v39 (Unity 6) support via bundled net8 engine in tools/Il2CppDumper/v39");
                ImGui::BulletText("Direct /proc/<pid>/maps memory segment & APK extraction");
                ImGui::BulletText("C++20 Offset Updater with LCS Fingerprint Matcher & script.json InitBase");
                ImGui::BulletText("liquidDX11 refractive frosted glass & Dual Kawase blur");
                ImGui::BulletText("Embedded virtualized C# symbol and RVA code explorer");

                ImGui::Spacing();
                ImGui::TextColored(colors::TextSecondary, "Engine built with C++20, Direct3D 11, and Dear ImGui");

                ImGui::EndTabItem();
            }

            ImGui::EndTabBar();
        }

        // Bottom Action Bar
        ImGui::SetCursorPosY((std::max)(80.0f, modalSize.y - 50.0f));
        ImGui::Separator();
        ImGui::Spacing();

        if (Theme::DrawCyberButton("  Save & Close  ", ImVec2(136.0f, 32.0f), colors::CyberViolet, true)) {
            SyncToSettings(settings);
            isOpen = false;
            ToastManager::Success("Settings saved");
        }

        ImGui::SameLine(0, 10.0f);
        if (Theme::DrawCyberButton(" Cancel ", ImVec2(92.0f, 32.0f), colors::TextMuted, false)) {
            SyncFromSettings(settings);
            isOpen = false;
        }

        ImGui::EndPopup();
    }

    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(3);
}

} // namespace ui
