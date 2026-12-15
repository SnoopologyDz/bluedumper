#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

// ImGui and Backends
#include <imgui.h>
#include <imgui_impl_win32.h>
#include <imgui_impl_dx11.h>

// JSON
#include <json.hpp>

// Graphics Engine
#include "graphics/d3d11_renderer.hpp"
#include "graphics/desktop_capture.hpp"
#include "graphics/glass_pipeline.hpp"
#include "graphics/texture_cache.hpp"

// liquidDX11 Glass Engine
#include "glass/backdrop.h"
#include "glass/glass.h"

// Core
#include "core/task_queue.hpp"
#include "core/adb_manager.hpp"
#include "core/apk_parser.hpp"
#include "core/memory_dumper.hpp"
#include "core/dumper_runner.hpp"

// UI Layer
#include "ui/theme.hpp"
#include "ui/animations.hpp"
#include "ui/window_frame.hpp"
#include "ui/views/top_bar.hpp"
#include "ui/views/app_grid.hpp"
#include "ui/views/inspector_drawer.hpp"
#include "ui/views/code_explorer.hpp"
#include "ui/views/offset_updater_view.hpp"
#include "ui/views/settings_modal.hpp"

// Forward declare ImGui message handler
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// Global UI state pointer for WndProc
static ui::WindowFrame* g_windowFrame = nullptr;
static BlueDump::Graphics::D3D11Renderer* g_renderer = nullptr;
static BlueDump::Graphics::GlassPipeline* g_glassPipeline = nullptr;
static Glass::Backdrop g_backdrop;
static Glass::Renderer g_glass_renderer;

namespace {

namespace fs = std::filesystem;

fs::path GetExeDir() {
    wchar_t buf[MAX_PATH] = {0};
    DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return fs::current_path();
    }
    return fs::path(buf).parent_path();
}

fs::path ResolveExistingResource(const std::vector<fs::path>& candidates, const fs::path& fallback) {
    std::error_code ec;
    const fs::path exeDir = GetExeDir();
    const fs::path cwd = fs::current_path(ec);

    std::vector<fs::path> roots = { cwd, exeDir };
    fs::path cur = exeDir;
    for (int i = 0; i < 4; ++i) {
        if (!cur.has_parent_path()) break;
        fs::path parent = cur.parent_path();
        if (parent == cur) break;
        roots.push_back(parent);
        cur = parent;
    }

    for (const auto& root : roots) {
        if (root.empty()) continue;
        for (const auto& rel : candidates) {
            fs::path p = rel.is_absolute() ? rel : (root / rel);
            if (fs::exists(p, ec)) {
                return p;
            }
        }
    }
    return fallback.is_absolute() ? fallback : (exeDir / fallback);
}

std::string FormatHexAddress(uint64_t value) {
    std::ostringstream oss;
    oss << "0x" << std::hex << std::uppercase << value;
    return oss.str();
}

std::string ToLowerCopy(const std::string& s) {
    std::string out = s;
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

bool MatchesCardFilter(const ui::AppCardItem& item, const char* searchFilter, ui::FilterCategory filter) {
    if (filter == ui::FilterCategory::Il2CppOnly && !item.hasIl2Cpp) return false;
    if (filter == ui::FilterCategory::UserOnly && item.isSystem) return false;

    if (searchFilter && searchFilter[0] != '\0') {
        std::string query = ToLowerCopy(searchFilter);
        std::string label = ToLowerCopy(item.label);
        std::string pkg = ToLowerCopy(item.packageName);
        if (label.find(query) == std::string::npos && pkg.find(query) == std::string::npos) {
            return false;
        }
    }
    return true;
}

std::pair<std::string, std::string> FindDumpAndScriptPaths(const std::string& outputDir, const std::string& pkg) {
    std::error_code ec;
    std::vector<fs::path> candidateDirs;
    if (!outputDir.empty()) {
        fs::path base = fs::path(outputDir) / pkg;
        candidateDirs.push_back(base / "memory" / "CppDump");
        candidateDirs.push_back(base / "CppDump");
        candidateDirs.push_back(base / "memory");
        candidateDirs.push_back(base);
    }
    fs::path localDumps = ResolveExistingResource({ fs::path("dumps") / pkg }, fs::path("dumps") / pkg);
    candidateDirs.push_back(localDumps / "memory" / "CppDump");
    candidateDirs.push_back(localDumps / "CppDump");
    candidateDirs.push_back(localDumps / "memory");
    candidateDirs.push_back(localDumps);

    for (const auto& dir : candidateDirs) {
        fs::path dumpCs = dir / "dump.cs";
        if (fs::exists(dumpCs, ec) && fs::is_regular_file(dumpCs, ec)) {
            fs::path scriptJson = dir / "script.json";
            std::string scriptStr;
            if (fs::exists(scriptJson, ec) && fs::is_regular_file(scriptJson, ec)) {
                scriptStr = scriptJson.string();
            }
            return { dumpCs.string(), scriptStr };
        }
    }
    return { "", "" };
}

void LoadAppSettings(const fs::path& configPath,
                     ui::AppSettings& settings,
                     nlohmann::json& rawConfig,
                     std::string& outCacheDir) {
    rawConfig = nlohmann::json::object();
    std::error_code ec;
    if (!fs::exists(configPath, ec)) {
        return;
    }

    try {
        std::ifstream ifs(configPath);
        if (!ifs.is_open()) return;
        nlohmann::json j;
        ifs >> j;
        if (!j.is_object()) return;
        rawConfig = j;

        auto readStr = [&](const char* key, std::string& dst, bool allowEmpty) {
            if (j.contains(key) && j[key].is_string()) {
                std::string val = j[key].get<std::string>();
                if (allowEmpty || !val.empty()) {
                    dst = val;
                }
            }
        };
        auto readBool = [&](const char* key, bool& dst) {
            if (j.contains(key) && j[key].is_boolean()) {
                dst = j[key].get<bool>();
            }
        };
        auto readFloat = [&](const char* key, float& dst, float minV, float maxV) {
            if (j.contains(key) && j[key].is_number()) {
                dst = std::clamp(j[key].get<float>(), minV, maxV);
            }
        };
        auto readInt = [&](const char* key, int& dst) {
            if (j.contains(key) && j[key].is_number_integer()) {
                dst = j[key].get<int>();
            }
        };

        readStr("adb_path", settings.adbPath, false);
        readStr("address", settings.customDeviceSerial, false);
        readInt("adb_port", settings.adbPort);
        readStr("output_dir", settings.outputDir, false);
        readStr("il2cppdumper_path", settings.dumperExePath, false);
        readStr("cache_dir", outCacheDir, false);

        readBool("enable_desktop_capture", settings.enableDesktopCapture);
        readFloat("blur_intensity", settings.blurIntensity, 0.2f, 2.5f);
        readFloat("glass_tint_alpha", settings.glassTintAlpha, 0.2f, 1.0f);
        readBool("enable_spring_animations", settings.enableSpringAnimations);
        readBool("enable_vsync", settings.enableVsync);

        readBool("opt_force_dump", settings.optForceDump);
        readBool("opt_generate_struct", settings.optGenerateStruct);
        readBool("opt_generate_dummy_dll", settings.optGenerateDummyDll);

        readStr("offset_mappings_path", settings.offsetMappingsPath, false);
        readStr("offset_fingerprints_path", settings.offsetFingerprintsPath, false);
        readStr("offset_output_dir", settings.offsetOutputDir, false);
        readBool("offset_auto_load_after_dump", settings.offsetAutoLoadAfterDump);
    } catch (...) {
        // Keep defaults on malformed config.json
    }
}

bool SaveAppSettings(const fs::path& configPath,
                     const ui::AppSettings& settings,
                     nlohmann::json& rawConfig) {
    if (!rawConfig.is_object()) {
        rawConfig = nlohmann::json::object();
    }

    rawConfig["adb_path"] = settings.adbPath;
    rawConfig["address"] = settings.customDeviceSerial;
    rawConfig["adb_port"] = settings.adbPort;
    rawConfig["output_dir"] = settings.outputDir;
    rawConfig["il2cppdumper_path"] = settings.dumperExePath;

    rawConfig["enable_desktop_capture"] = settings.enableDesktopCapture;
    rawConfig["blur_intensity"] = settings.blurIntensity;
    rawConfig["glass_tint_alpha"] = settings.glassTintAlpha;
    rawConfig["enable_spring_animations"] = settings.enableSpringAnimations;
    rawConfig["enable_vsync"] = settings.enableVsync;

    rawConfig["opt_force_dump"] = settings.optForceDump;
    rawConfig["opt_generate_struct"] = settings.optGenerateStruct;
    rawConfig["opt_generate_dummy_dll"] = settings.optGenerateDummyDll;

    rawConfig["offset_mappings_path"] = settings.offsetMappingsPath;
    rawConfig["offset_fingerprints_path"] = settings.offsetFingerprintsPath;
    rawConfig["offset_output_dir"] = settings.offsetOutputDir;
    rawConfig["offset_auto_load_after_dump"] = settings.offsetAutoLoadAfterDump;

    std::error_code ec;
    if (configPath.has_parent_path()) {
        fs::create_directories(configPath.parent_path(), ec);
    }

    std::ofstream ofs(configPath, std::ios::trunc);
    if (!ofs.is_open()) return false;
    ofs << rawConfig.dump(2) << '\n';
    return ofs.good();
}

} // namespace

LRESULT CALLBACK WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) {
        return true;
    }

    if (g_windowFrame) {
        bool handled = false;
        LRESULT res = g_windowFrame->HandleWindowMessage(hWnd, msg, wParam, lParam, handled);
        if (handled) {
            return res;
        }
    }

    switch (msg) {
    case WM_SIZE:
        if (g_renderer && wParam != SIZE_MINIMIZED) {
            int w = LOWORD(lParam);
            int h = HIWORD(lParam);
            g_renderer->Resize(w, h);
            if (g_glassPipeline) {
                g_glassPipeline->Resize(w, h);
            }
        }
        return 0;

    case WM_LBUTTONDOWN:
        if (g_glassPipeline) {
            float x = static_cast<float>(LOWORD(lParam));
            float y = static_cast<float>(HIWORD(lParam));
            g_glassPipeline->TriggerRipple(x, y, 1.0f);
        }
        break;

    case WM_CLOSE:
        PostQuitMessage(0);
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPWSTR lpCmdLine, int nShowCmd) {
    (void)hPrevInstance;
    (void)lpCmdLine;
    (void)nShowCmd;

    // High DPI awareness
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    // Resolve application icon if present
    fs::path iconPath = ResolveExistingResource(
        { fs::path("assets/bluedump.ico"), fs::path("bluedump.ico") },
        fs::path("assets/bluedump.ico"));
    HICON hAppIcon = nullptr;
    HICON hAppIconSm = nullptr;
    {
        std::error_code ec;
        if (fs::exists(iconPath, ec)) {
            hAppIcon = static_cast<HICON>(LoadImageW(nullptr, iconPath.wstring().c_str(), IMAGE_ICON, 0, 0, LR_LOADFROMFILE | LR_DEFAULTSIZE));
            hAppIconSm = static_cast<HICON>(LoadImageW(nullptr, iconPath.wstring().c_str(), IMAGE_ICON, 16, 16, LR_LOADFROMFILE));
        }
    }

    // Register Window Class
    const wchar_t* CLASS_NAME = L"SnoopologyWindowClass";
    WNDCLASSEXW wc = {0};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.style = CS_CLASSDC | CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hIcon = hAppIcon;
    wc.hIconSm = hAppIconSm ? hAppIconSm : hAppIcon;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = CLASS_NAME;
    RegisterClassExW(&wc);

    // Window creation with borderless resize frame
    int initWidth = 1280;
    int initHeight = 800;
    int screenW = GetSystemMetrics(SM_CXSCREEN);
    int screenH = GetSystemMetrics(SM_CYSCREEN);
    int posX = (std::max)(0, (screenW - initWidth) / 2);
    int posY = (std::max)(0, (screenH - initHeight) / 2);

    DWORD style = WS_POPUP | WS_VISIBLE | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_THICKFRAME;
    // WS_EX_NOREDIRECTIONBITMAP is required so DirectComposition owns the client area
    // and DWM honors the per-pixel alpha of our composition swap chain.
    HWND hWnd = CreateWindowExW(
        WS_EX_APPWINDOW | WS_EX_NOREDIRECTIONBITMAP,
        CLASS_NAME,
        L"Snoopology - IL2CPP Dumper & Offset Updater",
        style,
        posX, posY, initWidth, initHeight,
        nullptr, nullptr, hInstance, nullptr
    );

    if (!hWnd) {
        return 1;
    }

    // Per-pixel alpha is provided by the DirectComposition swap chain created in the
    // renderer; layered-window attributes and DWM frame extension cannot make D3D
    // content transparent, so they are intentionally not used here.

    // Initialize D3D11 Renderer
    auto renderer = std::make_unique<BlueDump::Graphics::D3D11Renderer>();
    if (!renderer->Initialize(hWnd, initWidth, initHeight)) {
        DestroyWindow(hWnd);
        return 1;
    }
    g_renderer = renderer.get();

    // Load persisted configuration
    ui::AppSettings settings;
    nlohmann::json rawConfig = nlohmann::json::object();
    std::string configuredCacheDir;
    fs::path configPath = ResolveExistingResource({ fs::path("config.json") }, fs::path("config.json"));
    LoadAppSettings(configPath, settings, rawConfig, configuredCacheDir);

    // Ensure dumperExePath resolves cleanly when running from bin/x64/<Config>/
    {
        std::error_code ec;
        if (!fs::exists(settings.dumperExePath, ec)) {
            fs::path resolvedDumper = ResolveExistingResource(
                { fs::path(settings.dumperExePath), fs::path("tools/Il2CppDumper/Il2CppDumper.exe") },
                fs::path(settings.dumperExePath));
            if (fs::exists(resolvedDumper, ec)) {
                settings.dumperExePath = resolvedDumper.string();
            }
        }
    }

    // Resolve shader directory
    fs::path shaderDir = ResolveExistingResource(
        { fs::path("assets/shaders"), fs::path("BlueDumpCpp/assets/shaders") },
        fs::path("assets/shaders"));
    std::wstring shaderDirW = shaderDir.wstring();
    if (!shaderDirW.empty() && shaderDirW.back() != L'\\' && shaderDirW.back() != L'/') {
        shaderDirW.push_back(L'/');
    }

    // Initialize Desktop Capture and Glass Pipeline
    // NOTE: only Glass::Backdrop opens a desktop duplication session. Opening a second
    // duplication on the same output from the same process is unreliable, so the legacy
    // GlassPipeline capture path stays disabled.
    auto desktopCapture = std::make_unique<BlueDump::Graphics::DesktopCapture>();

    auto glassPipeline = std::make_unique<BlueDump::Graphics::GlassPipeline>();
    glassPipeline->Initialize(renderer.get(), desktopCapture.get(), shaderDirW);
    glassPipeline->SetLiveCaptureEnabled(false);
    glassPipeline->SetBlurOffset(1.4f * settings.blurIntensity);
    g_glassPipeline = glassPipeline.get();

    // Initialize Texture Cache & disk icon cache directory
    auto textureCache = std::make_unique<BlueDump::Graphics::TextureCache>();
    textureCache->Initialize(renderer->GetDevice(), renderer->GetDeviceContext());
    {
        fs::path iconCacheDir;
        if (!configuredCacheDir.empty()) {
            iconCacheDir = fs::path(configuredCacheDir) / "icons";
        } else {
            iconCacheDir = ResolveExistingResource({ fs::path("cache/icons") }, fs::path("cache/icons"));
        }
        textureCache->SetDiskCacheDirectory(iconCacheDir.string());
        textureCache->LoadFromDiskCache("com.dts.freefireth");
    }

    // Title bar logo (assets/snoopology_logo.png, also used to build assets/bluedump.ico)
    {
        std::error_code ec;
        fs::path logoPath = ResolveExistingResource(
            { fs::path("assets/snoopology_logo.png") }, fs::path("assets/snoopology_logo.png"));
        if (fs::exists(logoPath, ec)) {
            textureCache->LoadFromFile("app_logo", logoPath.wstring());
        }
    }

    // Initialize liquidDX11 Real-time Glass Engine
    bool backdropInitialized = false;
    if (g_glass_renderer.Init(renderer->GetDevice(), renderer->GetDeviceContext())) {
        Glass::g = &g_glass_renderer;
        if (settings.enableDesktopCapture) {
            // Exclude this window from capture before the duplication session opens, so the
            // frosted backdrop never contains a copy of the app itself.
            SetWindowDisplayAffinity(hWnd, WDA_EXCLUDEFROMCAPTURE);
            backdropInitialized = g_backdrop.Init(renderer->GetDevice(), renderer->GetDeviceContext(), hWnd);
        }
        Glass::SetAppearance(0); // Dark obsidian appearance
        Glass::SetAccent(0.86f, 0.16f, 0.20f); // Dark Red / Crimson glass accent
    }

    auto syncCaptureAffinity = [&](bool wantCapture) {
        // Keep this window out of its own desktop capture, otherwise the frosted backdrop
        // would contain a copy of itself and feed back recursively.
        SetWindowDisplayAffinity(hWnd, wantCapture ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE);
        desktopCapture->SetCaptureExclusion(false);
        glassPipeline->SetLiveCaptureEnabled(false);
    };
    syncCaptureAffinity(settings.enableDesktopCapture);
    bool lastEnableDesktopCapture = settings.enableDesktopCapture;

    // Initialize ImGui
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    ui::Theme::ApplyCyberVioletTheme();
    ui::Theme::LoadFonts(io, 15.0f);

    ImGui_ImplWin32_Init(hWnd);
    ImGui_ImplDX11_Init(renderer->GetDevice(), renderer->GetDeviceContext());

    // UI Components
    ui::WindowFrame windowFrame(hWnd);
    windowFrame.SetLogoTexture(textureCache->GetExact("app_logo"));
    g_windowFrame = &windowFrame;

    ui::TopBar topBar;
    ui::AppGrid appGrid;
    ui::InspectorDrawer inspectorDrawer;
    ui::CodeExplorer codeExplorer;
    ui::OffsetUpdaterView offsetUpdaterView;
    ui::SettingsModal settingsModal;

    // Apply OffsetUpdaterView defaults from loaded settings
    offsetUpdaterView.SetDefaultOutputDir(settings.offsetOutputDir);
    offsetUpdaterView.SetDefaultMappingsPath(settings.offsetMappingsPath);
    offsetUpdaterView.SetDefaultFingerprintsPath(settings.offsetFingerprintsPath);

    // App State
    ui::ViewMode currentView = ui::ViewMode::AppGrid;
    ui::FilterCategory currentFilter = ui::FilterCategory::All;
    char searchFilter[128] = {0};

    std::vector<ui::AppCardItem> appCards;
    std::string selectedPackage;
    bool isDrawerOpen = false;
    bool isSettingsOpen = false;
    bool wasSettingsOpen = false;

    bool isDeviceConnected = false;
    std::string deviceSerial = settings.customDeviceSerial;
    std::string deviceModel = "BlueStacks 5";
    bool isRooted = false;

    // Initialize Core Services
    auto& taskQueue = bluedump::core::TaskQueue::instance();
    auto& adb = bluedump::core::AdbManager::instance();
    adb.initialize(settings.adbPath);
    if (std::string detectedAdb = adb.get_adb_path(); !detectedAdb.empty()) {
        settings.adbPath = detectedAdb;
    }

    std::atomic<uint64_t> refreshGeneration{0};

    // Refresh devices & packages function
    auto refreshDevicesAndApps = [&]() {
        const uint64_t gen = refreshGeneration.fetch_add(1) + 1;
        taskQueue.dispatch([&, gen]() {
            taskQueue.post_main([&]() {
                inspectorDrawer.AddLog("Scanning for connected BlueStacks instances...", 0);
            });

            if (!settings.customDeviceSerial.empty() &&
                settings.customDeviceSerial != "127.0.0.1:5555" &&
                settings.customDeviceSerial.find(':') != std::string::npos) {
                auto colon = settings.customDeviceSerial.rfind(':');
                try {
                    int customPort = std::stoi(settings.customDeviceSerial.substr(colon + 1));
                    if (customPort > 0) adb.connect_bluestacks(customPort);
                } catch (...) {}
            }
            adb.auto_connect_bluestacks();
            auto devices = adb.enumerate_devices();

            if (!devices.empty()) {
                const auto& dev = devices[0];
                adb.select_device(dev.serial);

                bool rooted = adb.check_root();
                std::string model = dev.get_display_label();
                std::string serial = dev.serial;

                taskQueue.post_main([&, serial, model, rooted]() {
                    isDeviceConnected = true;
                    deviceSerial = serial;
                    deviceModel = model;
                    isRooted = rooted;
                    inspectorDrawer.AddLog("Connected to device: " + model + " [" + (rooted ? "ROOTED" : "UNROOTED") + "]", 1);
                    ui::ToastManager::Success("Connected: " + model);
                });

                // Enumerate packages
                auto pkgs = adb.enumerate_packages(false);
                std::vector<ui::AppCardItem> newCards;
                newCards.reserve(pkgs.size());

                for (const auto& p : pkgs) {
                    textureCache->LoadFromDiskCache(p.package_name);

                    ui::AppCardItem card;
                    card.packageName = p.package_name;
                    card.label = p.label.empty() ? p.package_name : p.label;
                    card.version = p.version;
                    card.abi = p.abi;
                    card.apkPath = p.apk_path;
                    card.hasIl2Cpp = p.has_il2cpp;
                    card.isSystem = p.is_system;
                    card.isUnity = p.has_il2cpp;
                    card.iconSrv = textureCache->Get(p.package_name);
                    newCards.push_back(card);
                }

                // Ensure Free Fire entry is available if present locally in dumps
                const std::string ffPkg = "com.dts.freefireth";
                bool foundFF = false;
                for (const auto& c : newCards) {
                    if (c.packageName == ffPkg) {
                        foundFF = true;
                        break;
                    }
                }
                if (!foundFF) {
                    textureCache->LoadFromDiskCache(ffPkg);
                    ui::AppCardItem ffCard;
                    ffCard.packageName = ffPkg;
                    ffCard.label = "Free Fire";
                    ffCard.version = "1.132.1";
                    ffCard.abi = "arm64-v8a";
                    ffCard.hasIl2Cpp = true;
                    ffCard.isUnity = true;
                    ffCard.isSystem = false;
                    ffCard.iconSrv = textureCache->Get(ffPkg);
                    newCards.insert(newCards.begin(), ffCard);
                }

                taskQueue.post_main([&, newCards, gen]() {
                    if (refreshGeneration.load() != gen) return;
                    appCards = newCards;
                    inspectorDrawer.AddLog("Enumerated " + std::to_string(appCards.size()) + " packages.", 0);
                });

                // Background pass: fetch missing app icons & labels via ApkParser and cache on disk
                std::vector<bluedump::core::PackageInfo> orderedPkgs = pkgs;
                std::stable_sort(orderedPkgs.begin(), orderedPkgs.end(),
                    [](const bluedump::core::PackageInfo& a, const bluedump::core::PackageInfo& b) {
                        if (a.has_il2cpp != b.has_il2cpp) return a.has_il2cpp > b.has_il2cpp;
                        return a.is_system < b.is_system;
                    });

                for (const auto& p : orderedPkgs) {
                    if (refreshGeneration.load() != gen) break;
                    if (textureCache->Has(p.package_name) && !p.label.empty() && p.label != p.package_name) {
                        continue;
                    }

                    auto details = bluedump::core::ApkParser::fetch_package_details(p.package_name, p.apk_path);
                    if (!details) continue;

                    ID3D11ShaderResourceView* srv = nullptr;
                    if (!details->icon_data.empty()) {
                        if (textureCache->LoadFromMemory(p.package_name,
                                                         details->icon_data.data(),
                                                         details->icon_data.size(),
                                                         true)) {
                            srv = textureCache->Get(p.package_name);
                        }
                    }

                    std::string pkgName = p.package_name;
                    std::string parsedLabel = details->label;
                    std::string parsedVer = details->version_name;
                    bool parsedIl2Cpp = details->has_il2cpp;
                    std::string parsedAbi = !details->abis.empty() ? details->abis[0] : "";

                    taskQueue.post_main([&, gen, pkgName, parsedLabel, parsedVer, parsedIl2Cpp, parsedAbi, srv]() {
                        if (refreshGeneration.load() != gen) return;
                        for (auto& card : appCards) {
                            if (card.packageName == pkgName) {
                                if (srv) card.iconSrv = srv;
                                if (!parsedLabel.empty() && (card.label.empty() || card.label == card.packageName)) {
                                    card.label = parsedLabel;
                                }
                                if (!parsedVer.empty() && card.version.empty()) {
                                    card.version = parsedVer;
                                }
                                if (parsedIl2Cpp) {
                                    card.hasIl2Cpp = true;
                                    card.isUnity = true;
                                }
                                if (!parsedAbi.empty() && card.abi.empty()) {
                                    card.abi = parsedAbi;
                                }
                                break;
                            }
                        }
                    });
                }
            } else {
                taskQueue.post_main([&, gen]() {
                    if (refreshGeneration.load() != gen) return;
                    isDeviceConnected = false;
                    inspectorDrawer.AddLog("No active BlueStacks device detected on port 5555.", 2);

                    if (appCards.empty()) {
                        textureCache->LoadFromDiskCache("com.dts.freefireth");

                        ui::AppCardItem ffCard;
                        ffCard.packageName = "com.dts.freefireth";
                        ffCard.label = "Free Fire (Verified Dump)";
                        ffCard.version = "1.132.1";
                        ffCard.abi = "arm64-v8a";
                        ffCard.hasIl2Cpp = true;
                        ffCard.isUnity = true;
                        ffCard.iconSrv = textureCache->Get("com.dts.freefireth");
                        appCards.push_back(ffCard);

                        ui::AppCardItem sampleCard;
                        sampleCard.packageName = "com.unity.samplegame";
                        sampleCard.label = "Unity Sample";
                        sampleCard.version = "2.4.0";
                        sampleCard.abi = "arm64-v8a";
                        sampleCard.hasIl2Cpp = true;
                        sampleCard.isUnity = true;
                        sampleCard.iconSrv = textureCache->Get("com.unity.samplegame");
                        appCards.push_back(sampleCard);
                    }
                });
            }
        });
    };

    // Kick off initial discovery
    refreshDevicesAndApps();

    // Action Handlers
    std::function<void(const std::string&)> onRunDumper;
    std::function<void(const std::string&, ui::DumpMode, const std::string&)> onStartDump;
    std::function<void(const std::string&)> onOpenExplorer;
    std::function<void(const std::string&)> onOpenOutputFolder;
    std::function<void(const std::string&)> onOpenOffsetUpdater;
    std::function<void(const std::string&)> onTestAdb;

    onRunDumper = [&](const std::string& pkg) {
        inspectorDrawer.SetRunning(true);
        inspectorDrawer.SetProgress(-1.0f, "Running Il2CppDumper...");
        inspectorDrawer.AddLog("Running patched Il2CppDumper for: " + pkg, 0);

        const std::string outDirCopy = settings.outputDir;
        const std::string dumperPathCopy = settings.dumperExePath;

        taskQueue.dispatch([&, pkg, outDirCopy, dumperPathCopy]() {
            std::string dumpDir = outDirCopy + "/" + pkg;
            auto artifacts = bluedump::core::DumperRunner::run_dumper(
                dumpDir, dumperPathCopy,
                [&](const std::string& line) {
                    taskQueue.post_main([&, line]() {
                        inspectorDrawer.AddLog(line, 0);
                    });
                },
                [&](float pct, const std::string& status) {
                    taskQueue.post_main([&, pct, status]() {
                        inspectorDrawer.SetProgress(pct / 100.0f, status);
                    });
                }
            );

            taskQueue.post_main([&, artifacts, pkg]() {
                inspectorDrawer.SetRunning(false);
                if (artifacts.success) {
                    inspectorDrawer.SetProgress(1.0f, "Decompilation Succeeded!");
                    inspectorDrawer.AddLog("dump.cs generated (" + std::to_string(artifacts.dump_cs_size) + " B).", 1);
                    inspectorDrawer.AddLog("DummyDll assemblies: " + std::to_string(artifacts.dummy_dll_count) + " files.", 1);
                    ui::ToastManager::Success("Il2CppDumper finished for " + pkg);

                    // Auto-load in CodeExplorer
                    if (!artifacts.dump_cs_path.empty()) {
                        codeExplorer.LoadDumpFile(artifacts.dump_cs_path);
                    }
                    // Auto-populate OffsetUpdaterView paths when enabled
                    if (settings.offsetAutoLoadAfterDump && !artifacts.dump_cs_path.empty()) {
                        offsetUpdaterView.SetDumpPaths(artifacts.dump_cs_path, artifacts.script_json_path);
                        inspectorDrawer.AddLog("Populated Offset Updater with dump.cs & script.json.", 1);
                    }
                } else {
                    inspectorDrawer.SetProgress(0.0f, "Decompilation Failed");
                    inspectorDrawer.AddLog("Il2CppDumper error: " + artifacts.error_message, 3);
                    ui::ToastManager::Error("Il2CppDumper failed: " + artifacts.error_message);
                }
            });
        });
    };

    onStartDump = [&](const std::string& pkg, ui::DumpMode mode, const std::string& abi) {
        inspectorDrawer.SetRunning(true);
        inspectorDrawer.SetProgress(-1.0f, "Initializing dump...");
        inspectorDrawer.AddLog("Initiating dump for: " + pkg + " [ABI: " + abi + "]", 0);

        const std::string outBaseDir = settings.outputDir;

        taskQueue.dispatch([&, pkg, mode, abi, outBaseDir]() {
            std::error_code ec;
            std::string outDir = outBaseDir + "/" + pkg;
            fs::create_directories(outDir, ec);

            if (mode == ui::DumpMode::RootMemory) {
                taskQueue.post_main([&]() {
                    inspectorDrawer.AddLog("Mode: Root Memory. Querying /proc/<pid>/maps...", 0);
                });

                auto res = bluedump::core::MemoryDumper::dump_root_memory(
                    pkg, outBaseDir,
                    [&](const std::string& step, const std::string& detail, float percent) {
                        taskQueue.post_main([&, step, detail, percent]() {
                            inspectorDrawer.SetProgress(percent / 100.0f, step);
                            inspectorDrawer.AddLog(step + ": " + detail, 0);
                        });
                    }
                );

                taskQueue.post_main([&, res, pkg]() {
                    inspectorDrawer.SetRunning(false);
                    for (const auto& warn : res.warnings) {
                        inspectorDrawer.AddLog("Warning: " + warn, 2);
                    }
                    if (res.success) {
                        inspectorDrawer.SetProgress(1.0f, "Dump Complete!");
                        inspectorDrawer.AddLog(
                            "Dump successful! libil2cpp.so: " + std::to_string(res.libil2cpp_size) +
                            " B, metadata: " + std::to_string(res.metadata_size) + " B", 1);
                        inspectorDrawer.AddLog(
                            "Image base: " + FormatHexAddress(res.image_base) + ". Automatically running Il2CppDumper...", 1);
                        ui::ToastManager::Success("Memory dump complete for " + pkg);
                        if (onRunDumper) {
                            onRunDumper(pkg);
                        }
                    } else {
                        inspectorDrawer.SetProgress(0.0f, "Failed");
                        inspectorDrawer.AddLog("Dump failed: " + res.error_message, 3);
                        ui::ToastManager::Error("Memory dump failed: " + res.error_message);
                    }
                });
            } else {
                taskQueue.post_main([&]() {
                    inspectorDrawer.AddLog("Mode: APK Extraction. Inspecting base & split APKs...", 0);
                });

                auto res = bluedump::core::ApkParser::dump_apk_il2cpp(
                    pkg, outBaseDir, abi,
                    [&](const std::string& step, const std::string& detail, float percent) {
                        taskQueue.post_main([&, step, detail, percent]() {
                            inspectorDrawer.SetProgress(percent / 100.0f, step);
                            inspectorDrawer.AddLog(step + ": " + detail, 0);
                        });
                    }
                );

                taskQueue.post_main([&, res, pkg]() {
                    inspectorDrawer.SetRunning(false);
                    for (const auto& warn : res.warnings) {
                        inspectorDrawer.AddLog("Warning: " + warn, 2);
                    }
                    if (res.success) {
                        inspectorDrawer.SetProgress(1.0f, "APK Extracted!");
                        inspectorDrawer.AddLog(
                            "APK extracted [" + res.abi + "]! libil2cpp.so: " +
                            std::to_string(res.libil2cpp_size) + " B, metadata: " +
                            std::to_string(res.metadata_size) + " B (v" +
                            std::to_string(res.metadata_version) + ")", 1);
                        if (res.lib_is_packed || res.metadata_is_encrypted) {
                            inspectorDrawer.AddLog(
                                "Note: Binary/metadata appears protected or encrypted — Root Memory dump is recommended if Il2CppDumper fails.",
                                2);
                        }
                        ui::ToastManager::Success("APK extracted for " + pkg + ". Running Il2CppDumper...");
                        if (onRunDumper) {
                            onRunDumper(pkg);
                        }
                    } else {
                        inspectorDrawer.SetProgress(0.0f, "APK Extraction Failed");
                        inspectorDrawer.AddLog("APK extraction failed: " + res.error_message, 3);
                        ui::ToastManager::Error("APK extraction failed: " + res.error_message);
                    }
                });
            }
        });
    };

    onOpenExplorer = [&](const std::string& pkg) {
        currentView = ui::ViewMode::CodeExplorer;
        auto [dumpPath, scriptPath] = FindDumpAndScriptPaths(settings.outputDir, pkg);
        (void)scriptPath;
        if (!dumpPath.empty()) {
            codeExplorer.LoadDumpFile(dumpPath);
        } else {
            ui::ToastManager::Warning("No dump.cs found for " + pkg);
        }
    };

    onOpenOutputFolder = [&](const std::string& pkg) {
        std::error_code ec;
        std::string path = settings.outputDir + "/" + pkg;
        if (fs::exists(path + "/memory/CppDump", ec)) {
            path += "/memory/CppDump";
        } else if (fs::exists(path + "/CppDump", ec)) {
            path += "/CppDump";
        } else {
            fs::create_directories(path, ec);
        }
        ShellExecuteA(nullptr, "open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    };

    onOpenOffsetUpdater = [&](const std::string& pkg) {
        currentView = ui::ViewMode::OffsetUpdater;
        auto [dumpPath, scriptPath] = FindDumpAndScriptPaths(settings.outputDir, pkg);
        if (!dumpPath.empty()) {
            offsetUpdaterView.SetDumpPaths(dumpPath, scriptPath);
            ui::ToastManager::Info("Loaded " + pkg + " into Offset Updater");
        } else {
            ui::ToastManager::Warning("No dump.cs found yet for " + pkg + " — browse manually or run dumper");
        }
    };

    onTestAdb = [&](const std::string& path) {
        taskQueue.dispatch([&, path]() {
            bool ok = adb.initialize(path);
            if (ok) {
                adb.auto_connect_bluestacks();
                auto devs = adb.enumerate_devices();
                std::string msg = "ADB initialized! " + std::to_string(devs.size()) + " device(s) found.";
                taskQueue.post_main([&, msg]() {
                    settingsModal.SetAdbTestResult(msg, true);
                });
            } else {
                taskQueue.post_main([&]() {
                    settingsModal.SetAdbTestResult("Cannot locate or run ADB at given path.", false);
                });
            }
        });
    };

    // Frame timing
    auto lastFrameTime = std::chrono::high_resolution_clock::now();

    // Main Run Loop
    bool running = true;
    while (running && !windowFrame.ShouldClose()) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) {
                running = false;
            }
        }
        if (!running) break;

        // Compute delta time
        auto now = std::chrono::high_resolution_clock::now();
        float dt = std::chrono::duration<float>(now - lastFrameTime).count();
        lastFrameTime = now;
        dt = (std::min)(dt, 0.1f); // Clamp spike

        // Drain tasks posted to main thread
        taskQueue.drain_main_queue();

        // Update Animations & liquidDX11 Glass
        ui::AnimationManager::Get().Update(dt);
        if (settings.enableDesktopCapture != lastEnableDesktopCapture) {
            syncCaptureAffinity(settings.enableDesktopCapture);
            lastEnableDesktopCapture = settings.enableDesktopCapture;
        }
        glassPipeline->SetBlurOffset(1.4f * settings.blurIntensity);
        glassPipeline->Update(dt);

        const bool useLiveBackdrop = settings.enableDesktopCapture && backdropInitialized && g_backdrop.hasFrame();
        if (useLiveBackdrop) {
            g_backdrop.Capture();
        }
        RECT cr; GetClientRect(hWnd, &cr);
        POINT clientOrigin{ 0, 0 }; ClientToScreen(hWnd, &clientOrigin);
        const int cw = cr.right - cr.left, ch = cr.bottom - cr.top;
        const int origin_x = clientOrigin.x - g_backdrop.originX();
        const int origin_y = clientOrigin.y - g_backdrop.originY();
        ImVec2 cursor_local = ImVec2(io.MousePos.x - static_cast<float>(clientOrigin.x),
                                     io.MousePos.y - static_cast<float>(clientOrigin.y));
        g_glass_renderer.BeginFrame(cw, ch, origin_x, origin_y, g_backdrop.width(), g_backdrop.height(), cursor_local);

        // ImGui Frame
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        // Glassmorphism base: the blurred desktop capture fills the client area, then a
        // translucent dark-crimson tint sits on top (controlled by the Glass Tint slider).
        {
            ImGuiViewport* vp = ImGui::GetMainViewport();
            const ImVec2 vpMax(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y);

            if (useLiveBackdrop && g_backdrop.width() > 0 && g_backdrop.height() > 0) {
                const float dw = static_cast<float>(g_backdrop.width());
                const float dh = static_cast<float>(g_backdrop.height());
                const ImVec2 uv0(static_cast<float>(origin_x) / dw, static_cast<float>(origin_y) / dh);
                const ImVec2 uv1(uv0.x + vp->Size.x / dw, uv0.y + vp->Size.y / dh);
                ImGui::GetBackgroundDrawList()->AddImage(
                    (ImTextureID)(intptr_t)g_backdrop.heavySRV(),
                    vp->Pos, vpMax, uv0, uv1, IM_COL32(255, 255, 255, 255));
            }

            int tintAlpha = static_cast<int>(std::clamp(settings.glassTintAlpha, 0.15f, 0.95f) * 140.0f);
            ImGui::GetBackgroundDrawList()->AddRectFilled(
                vp->Pos,
                vpMax,
                IM_COL32(22, 4, 7, tintAlpha),
                12.0f
            );
        }

        // View rendering
        bool refreshRequested = false;
        windowFrame.RenderTitleBar("Snoopology", isDeviceConnected, deviceModel.c_str(),
                                   isRooted, isSettingsOpen, refreshRequested);

        size_t filteredCount = 0;
        for (const auto& card : appCards) {
            if (MatchesCardFilter(card, searchFilter, currentFilter)) {
                ++filteredCount;
            }
        }

        topBar.Render(currentView, searchFilter, sizeof(searchFilter), currentFilter,
                      appCards.size(), filteredCount, isDeviceConnected, deviceSerial,
                      deviceModel, isRooted, refreshRequested, isSettingsOpen);

        if (refreshRequested) {
            refreshDevicesAndApps();
        }

        float topOffset = windowFrame.GetTitleBarHeight() + topBar.GetHeight();

        // Find selected app
        const ui::AppCardItem* selectedAppPtr = nullptr;
        for (const auto& card : appCards) {
            if (card.packageName == selectedPackage) {
                selectedAppPtr = &card;
                break;
            }
        }

        if (currentView == ui::ViewMode::AppGrid) {
            appGrid.Render(appCards, searchFilter, currentFilter, selectedPackage,
                           isDrawerOpen, topOffset, inspectorDrawer.GetCurrentVisibleWidth());

            inspectorDrawer.Render(isDrawerOpen, selectedAppPtr, topOffset,
                                   onStartDump, onRunDumper, onOpenExplorer,
                                   onOpenOutputFolder, onOpenOffsetUpdater);
        } else if (currentView == ui::ViewMode::CodeExplorer) {
            codeExplorer.Render(topOffset);
        } else if (currentView == ui::ViewMode::OffsetUpdater) {
            offsetUpdaterView.Render(topOffset);
        }

        // Settings Modal + config.json persistence on close
        settingsModal.Render(isSettingsOpen, settings, onTestAdb);
        if (wasSettingsOpen && !isSettingsOpen) {
            SaveAppSettings(configPath, settings, rawConfig);
            adb.set_adb_path(settings.adbPath);
            offsetUpdaterView.SetDefaultOutputDir(settings.offsetOutputDir);
            offsetUpdaterView.SetDefaultMappingsPath(settings.offsetMappingsPath);
            offsetUpdaterView.SetDefaultFingerprintsPath(settings.offsetFingerprintsPath);
        }
        wasSettingsOpen = isSettingsOpen;

        // Animated Toast Notifications & Click Ripples
        ui::ToastManager::Get().Render();
        ui::AnimationManager::Get().RenderRipples(ImGui::GetForegroundDrawList());

        // ImGui Render
        ImGui::Render();
        renderer->SetMainRenderTarget();
        const float transparentClear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        renderer->GetDeviceContext()->ClearRenderTargetView(renderer->GetMainRenderTargetView(), transparentClear);
        // Give the glass panels the blurred desktop so they refract it like frosted glass.
        ID3D11ShaderResourceView* backdropHeavy = useLiveBackdrop ? g_backdrop.heavySRV() : nullptr;
        ID3D11ShaderResourceView* backdropSoft  = useLiveBackdrop ? g_backdrop.softSRV()  : nullptr;
        g_glass_renderer.Render(backdropHeavy, backdropSoft);

        // Render ImGui draw data over the glass
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

        // Present swapchain
        renderer->EndFrame(settings.enableVsync);
    }

    // Persist settings cleanly on shutdown
    SaveAppSettings(configPath, settings, rawConfig);

    // Clean Shutdown
    taskQueue.shutdown();

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    g_backdrop.Shutdown();
    g_glass_renderer.Shutdown();
    glassPipeline->Shutdown();
    desktopCapture->Shutdown();
    textureCache->Shutdown();
    renderer.reset();

    if (hAppIcon) DestroyIcon(hAppIcon);
    if (hAppIconSm) DestroyIcon(hAppIconSm);
    DestroyWindow(hWnd);
    UnregisterClassW(CLASS_NAME, hInstance);

    return 0;
}
