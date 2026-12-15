#pragma once

#include <string>
#include <vector>
#include "../theme.hpp"
#include "../animations.hpp"

namespace ui {

enum class ViewMode {
    AppGrid,
    CodeExplorer,
    OffsetUpdater
};

enum class FilterCategory {
    All,
    Il2CppOnly,
    UserOnly
};

class TopBar {
public:
    TopBar();

    void Render(ViewMode& currentView,
                char* searchFilterBuf, size_t searchFilterBufSize,
                FilterCategory& currentFilter,
                size_t totalApps, size_t filteredApps,
                bool isDeviceConnected, const std::string& deviceSerial,
                const std::string& deviceModel, bool isRooted,
                bool& refreshRequested, bool& openSettingsRequested);

    float GetHeight() const { return m_barHeight; }

private:
    float m_barHeight = 54.0f;
    SpringFloat m_tabPillX{0.0f, 340.0f, 28.0f};
    SpringFloat m_tabPillW{104.0f, 340.0f, 28.0f};
    bool m_tabSpringInit = false;
};

} // namespace ui
