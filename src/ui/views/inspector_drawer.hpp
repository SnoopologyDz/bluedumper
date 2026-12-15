#pragma once

#include <string>
#include <vector>
#include <d3d11.h>
#include <functional>
#include "../theme.hpp"
#include "app_grid.hpp"

namespace ui {

enum class DumpMode {
    RootMemory,     // Recommended: Dumps live uncompressed/unpacked libil2cpp.so from /proc/<pid>/maps
    ApkExtraction   // Extracts libil2cpp.so & global-metadata.dat directly from APK
};

struct LogLine {
    std::string timestamp;
    std::string text;
    int level = 0; // 0=Info, 1=Success, 2=Warn, 3=Error
};

class InspectorDrawer {
public:
    InspectorDrawer();

    // Render the sliding glass drawer on the right side of the screen
    void Render(bool& isOpen,
                const AppCardItem* selectedApp,
                float topOffset,
                std::function<void(const std::string& pkg, DumpMode mode, const std::string& abi)> onStartDump,
                std::function<void(const std::string& pkg)> onRunDumper,
                std::function<void(const std::string& pkg)> onOpenExplorer,
                std::function<void(const std::string& pkg)> onOpenOutputFolder,
                std::function<void(const std::string& pkg)> onOpenOffsetUpdater = nullptr);

    // Logging helpers
    void AddLog(const std::string& text, int level = 0);
    void ClearLog();

    // Progress updates (pass fraction < 0.0f for indeterminate pulse mode)
    void SetProgress(float fraction, const std::string& status);
    void SetRunning(bool running) { m_isRunning = running; }
    bool IsRunning() const { return m_isRunning; }

    // Configuration getters
    DumpMode GetDumpMode() const { return m_dumpMode; }
    const std::string& GetSelectedAbi() const { return m_selectedAbi; }

    float GetCurrentVisibleWidth() const;

private:
    float m_drawerWidth = 460.0f;
    DumpMode m_dumpMode = DumpMode::RootMemory;
    std::string m_selectedAbi = "arm64-v8a";

    bool m_isRunning = false;
    float m_progressFraction = 0.0f;
    std::string m_currentStatus = "Ready";

    std::vector<LogLine> m_logs;
    bool m_autoScroll = true;

    void RenderHeader(const AppCardItem& app, bool& isOpen);
    void RenderConfigSection(const AppCardItem& app);
    void RenderActionsSection(const AppCardItem& app,
                             std::function<void(const std::string&, DumpMode, const std::string&)> onStartDump,
                             std::function<void(const std::string&)> onRunDumper,
                             std::function<void(const std::string&)> onOpenExplorer,
                             std::function<void(const std::string&)> onOpenOutputFolder,
                             std::function<void(const std::string&)> onOpenOffsetUpdater);
    void RenderProgressSection();
    void RenderLogConsole();
};

} // namespace ui
