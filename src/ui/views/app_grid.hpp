#pragma once

#include <string>
#include <vector>
#include <d3d11.h>
#include "../theme.hpp"
#include "top_bar.hpp"

namespace ui {

struct AppCardItem {
    std::string packageName;
    std::string label;
    std::string version;
    std::string abi;
    std::string apkPath;
    bool hasIl2Cpp = false;
    bool isSystem = false;
    bool isUnity = false;
    ID3D11ShaderResourceView* iconSrv = nullptr;
};

class AppGrid {
public:
    AppGrid();

    // Render the responsive fluid grid of app cards
    void Render(const std::vector<AppCardItem>& items,
                const char* searchFilter,
                FilterCategory filter,
                std::string& selectedPackage,
                bool& openDrawerRequest,
                float topOffset,
                float rightDrawerOffset);

    // Selected card highlight
    const std::string& GetSelectedPackage() const { return m_selectedPackage; }
    void SetSelectedPackage(const std::string& pkg) { m_selectedPackage = pkg; }

private:
    std::string m_selectedPackage;
    float m_cardWidth = 220.0f;
    float m_cardHeight = 150.0f;
    float m_cardSpacing = 16.0f;

    // Staggered entrance animation state
    FilterCategory m_lastFilter = FilterCategory::All;
    std::string m_lastSearchQuery;
    size_t m_lastVisibleCount = 0;
    float m_staggerTimer = 0.0f;

    void RenderAppCard(const AppCardItem& item, bool isSelected,
                       float entranceAlpha, float entranceSlideY,
                       std::string& selectedPackage, bool& openDrawerRequest);
};

} // namespace ui
