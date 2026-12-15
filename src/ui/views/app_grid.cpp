#include "app_grid.hpp"
#include "../animations.hpp"
#include <imgui_internal.h>
#include <algorithm>
#include <cctype>
#include <cmath>

namespace ui {

AppGrid::AppGrid() {}

static bool CaseInsensitiveFind(const std::string& str, const std::string& query) {
    if (query.empty()) return true;
    auto it = std::search(
        str.begin(), str.end(),
        query.begin(), query.end(),
        [](unsigned char ch1, unsigned char ch2) { return std::tolower(ch1) == std::tolower(ch2); }
    );
    return it != str.end();
}

void AppGrid::Render(const std::vector<AppCardItem>& items,
                    const char* searchFilter,
                    FilterCategory filter,
                    std::string& selectedPackage,
                    bool& openDrawerRequest,
                    float topOffset,
                    float rightDrawerOffset) {
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImVec2 gridPos = ImVec2(viewport->Pos.x, viewport->Pos.y + topOffset);
    float availWidth = (std::max)(200.0f, viewport->Size.x - rightDrawerOffset);
    float availHeight = (std::max)(200.0f, viewport->Size.y - topOffset);

    ImGui::SetNextWindowPos(gridPos);
    ImGui::SetNextWindowSize(ImVec2(availWidth, availHeight));
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration |
                            ImGuiWindowFlags_NoMove |
                            ImGuiWindowFlags_NoSavedSettings |
                            ImGuiWindowFlags_NoBackground;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f, 20.0f));

    if (ImGui::Begin("##AppGridScrollArea", nullptr, flags)) {
        // Filter items
        std::vector<const AppCardItem*> visibleItems;
        std::string query = searchFilter ? searchFilter : "";

        for (const auto& item : items) {
            if (filter == FilterCategory::Il2CppOnly && !item.hasIl2Cpp) continue;
            if (filter == FilterCategory::UserOnly && item.isSystem) continue;

            if (!query.empty()) {
                if (!CaseInsensitiveFind(item.label, query) &&
                    !CaseInsensitiveFind(item.packageName, query)) {
                    continue;
                }
            }

            visibleItems.push_back(&item);
        }

        // Trigger staggered fade-in whenever the visible set changes
        if (filter != m_lastFilter || query != m_lastSearchQuery || visibleItems.size() != m_lastVisibleCount) {
            m_lastFilter = filter;
            m_lastSearchQuery = query;
            m_lastVisibleCount = visibleItems.size();
            m_staggerTimer = 0.0f;
        }
        m_staggerTimer += (std::min)(ImGui::GetIO().DeltaTime, 0.05f);

        if (visibleItems.empty()) {
            ImGui::SetCursorPos(ImVec2((std::max)(24.0f, (availWidth - 320.0f) * 0.5f), availHeight * 0.35f));
            ImGui::BeginGroup();
            ImGui::TextColored(colors::TextSecondary, "No applications found matching criteria");
            ImGui::Spacing();
            ImGui::TextColored(colors::TextMuted, "Ensure BlueStacks or ADB device is connected");
            ImGui::EndGroup();
        } else {
            float contentWidth = ImGui::GetContentRegionAvail().x;
            int numCols = (int)((contentWidth + m_cardSpacing) / (m_cardWidth + m_cardSpacing));
            if (numCols < 1) numCols = 1;

            float effectiveSpacing = m_cardSpacing;
            if (numCols > 1) {
                effectiveSpacing = (contentWidth - (numCols * m_cardWidth)) / (numCols - 1);
            }

            int col = 0;
            for (size_t i = 0; i < visibleItems.size(); ++i) {
                const auto* item = visibleItems[i];
                bool isSelected = (selectedPackage == item->packageName);

                if (col > 0) {
                    ImGui::SameLine(0, effectiveSpacing);
                }

                // Staggered entrance ease-out cubic
                float delay = (float)(std::min)(i, (size_t)14) * 0.024f;
                float rawT = std::clamp((m_staggerTimer - delay) / 0.24f, 0.0f, 1.0f);
                float easeOut = 1.0f - std::pow(1.0f - rawT, 3.0f);
                float slideY = (1.0f - easeOut) * 14.0f;

                RenderAppCard(*item, isSelected, easeOut, slideY, selectedPackage, openDrawerRequest);

                col++;
                if (col >= numCols) {
                    col = 0;
                    ImGui::Spacing();
                }
            }
        }
    }
    ImGui::End();

    ImGui::PopStyleVar();
}

void AppGrid::RenderAppCard(const AppCardItem& item, bool isSelected,
                            float entranceAlpha, float entranceSlideY,
                            std::string& selectedPackage, bool& openDrawerRequest) {
    ImGui::PushID(item.packageName.c_str());

    ImVec2 basePos = ImGui::GetCursorScreenPos();
    ImGuiID cardId = ImGui::GetID("##card");
    ItemHoverState& hoverAnim = AnimationManager::Get().GetHoverState(cardId);

    // Invisible button to capture clicks and hover
    bool clicked = ImGui::InvisibleButton("##card_btn", ImVec2(m_cardWidth, m_cardHeight));
    bool isHovered = ImGui::IsItemHovered();

    // Update target for spring animation
    hoverAnim.scale.SetTarget(isHovered ? 1.028f : 1.0f);
    hoverAnim.glowAlpha.SetTarget((isHovered || isSelected) ? 1.0f : 0.0f);
    hoverAnim.elevateY.SetTarget(isHovered ? -3.5f : 0.0f);

    float currentScale = hoverAnim.scale.value;
    float glowAlpha = hoverAnim.glowAlpha.value;
    float elevate = hoverAnim.elevateY.value;

    if (clicked) {
        selectedPackage = item.packageName;
        m_selectedPackage = item.packageName;
        openDrawerRequest = true;
        AnimationManager::Get().TriggerRipple(ImGui::GetIO().MousePos,
                                             colors::ToU32(colors::CyberVioletLight, 0.6f));
    }

    if (entranceAlpha <= 0.01f) {
        ImGui::PopID();
        return;
    }

    // Calculate transformed card boundaries
    float scaledW = m_cardWidth * currentScale;
    float scaledH = m_cardHeight * currentScale;
    float offsetX = (m_cardWidth - scaledW) * 0.5f;
    float offsetY = (m_cardHeight - scaledH) * 0.5f + elevate + entranceSlideY;

    ImVec2 pMin = ImVec2(basePos.x + offsetX, basePos.y + offsetY);
    ImVec2 pMax = ImVec2(pMin.x + scaledW, pMin.y + scaledH);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    float rounding = 12.0f;

    // Card background: obsidian glass
    ImU32 bgCol = isSelected ? IM_COL32(20, 26, 44, (int)(232 * entranceAlpha)) :
                  isHovered  ? IM_COL32(18, 22, 36, (int)(214 * entranceAlpha)) :
                               IM_COL32(24, 7, 10, (int)(148 * entranceAlpha));

    ImU32 borderCol = isSelected ? colors::ToU32(colors::NeonCyan, 0.92f * entranceAlpha) :
                      item.hasIl2Cpp ? colors::ToU32(colors::CyberViolet, 0.42f * entranceAlpha) :
                      colors::ToU32(colors::GlassBorder, 0.25f * entranceAlpha);

    Theme::DrawGlassCard(dl, pMin, pMax, bgCol, borderCol, rounding, glowAlpha * entranceAlpha);

    // Subtle neon top accent line on hover or selection
    if (glowAlpha > 0.04f) {
        ImVec4 accentCol = isSelected ? colors::NeonCyan : colors::CyberVioletLight;
        dl->AddLine(ImVec2(pMin.x + 16.0f, pMin.y + 1.5f),
                    ImVec2(pMax.x - 16.0f, pMin.y + 1.5f),
                    colors::ToU32(accentCol, 0.80f * glowAlpha * entranceAlpha), 1.5f);
    }

    // Top-left App Icon
    ImVec2 iconPos = ImVec2(pMin.x + 14.0f, pMin.y + 14.0f);
    float iconSize = 44.0f;

    if (item.iconSrv) {
        dl->AddImageRounded((ImTextureID)item.iconSrv, iconPos,
                            ImVec2(iconPos.x + iconSize, iconPos.y + iconSize),
                            ImVec2(0, 0), ImVec2(1, 1),
                            IM_COL32(255, 255, 255, (int)(255 * entranceAlpha)), 8.0f);
    } else {
        ImU32 iconBg = item.hasIl2Cpp ? colors::ToU32(colors::CyberVioletDark, 0.85f * entranceAlpha) :
                       IM_COL32(30, 41, 59, (int)(220 * entranceAlpha));
        dl->AddRectFilled(iconPos, ImVec2(iconPos.x + iconSize, iconPos.y + iconSize), iconBg, 8.0f);
        dl->AddRect(iconPos, ImVec2(iconPos.x + iconSize, iconPos.y + iconSize),
                    item.hasIl2Cpp ? colors::ToU32(colors::CyberVioletLight, 0.7f * entranceAlpha)
                                   : IM_COL32(71, 85, 105, (int)(180 * entranceAlpha)),
                    8.0f, 0, 1.0f);

        std::string fallbackGlyph = item.hasIl2Cpp ? "IL" : (item.label.empty() ? "A" : item.label.substr(0, 1));
        ImVec2 lSize = ImGui::CalcTextSize(fallbackGlyph.c_str());
        dl->AddText(ImVec2(iconPos.x + (iconSize - lSize.x) * 0.5f, iconPos.y + (iconSize - lSize.y) * 0.5f),
                    colors::ToU32(colors::TextPrimary, entranceAlpha), fallbackGlyph.c_str());
    }

    // Top-right Badges
    float badgeRight = pMax.x - 12.0f;
    float badgeY = pMin.y + 14.0f;

    if (item.hasIl2Cpp) {
        ImVec2 bSize = ImGui::CalcTextSize("IL2CPP");
        float bW = bSize.x + 10.0f;
        float bH = 18.0f;
        ImVec2 bPos = ImVec2(badgeRight - bW, badgeY);

        dl->AddRectFilled(bPos, ImVec2(bPos.x + bW, bPos.y + bH), colors::ToU32(colors::CyberViolet, 0.30f * entranceAlpha), 4.0f);
        dl->AddRect(bPos, ImVec2(bPos.x + bW, bPos.y + bH), colors::ToU32(colors::CyberVioletLight, 0.80f * entranceAlpha), 4.0f, 0, 1.0f);
        dl->AddText(ImVec2(bPos.x + 5.0f, bPos.y + 2.0f), colors::ToU32(colors::TextPrimary, entranceAlpha), "IL2CPP");

        badgeRight -= (bW + 4.0f);
    }

    if (item.isUnity) {
        ImVec2 bSize = ImGui::CalcTextSize("Unity");
        float bW = bSize.x + 10.0f;
        float bH = 18.0f;
        ImVec2 bPos = ImVec2(badgeRight - bW, badgeY);

        dl->AddRectFilled(bPos, ImVec2(bPos.x + bW, bPos.y + bH), colors::ToU32(colors::NeonCyan, 0.25f * entranceAlpha), 4.0f);
        dl->AddRect(bPos, ImVec2(bPos.x + bW, bPos.y + bH), colors::ToU32(colors::NeonCyan, 0.70f * entranceAlpha), 4.0f, 0, 1.0f);
        dl->AddText(ImVec2(bPos.x + 5.0f, bPos.y + 2.0f), colors::ToU32(colors::NeonCyanLight, entranceAlpha), "Unity");
    }

    // App Label
    float textStartX = pMin.x + 14.0f;
    float textY = pMin.y + 68.0f;

    std::string displayLabel = item.label.empty() ? item.packageName : item.label;
    if (displayLabel.length() > 22) {
        displayLabel = displayLabel.substr(0, 20) + "..";
    }

    dl->AddText(ImVec2(textStartX, textY), colors::ToU32(colors::TextPrimary, entranceAlpha), displayLabel.c_str());

    // Package Name
    std::string displayPkg = item.packageName;
    if (displayPkg.length() > 25) {
        displayPkg = displayPkg.substr(0, 23) + "..";
    }
    dl->AddText(ImVec2(textStartX, textY + 20.0f), colors::ToU32(colors::TextMuted, entranceAlpha), displayPkg.c_str());

    // Footer Info: ABI and Version
    float footerY = pMax.y - 24.0f;
    std::string abiText = item.abi.empty() ? "arm64" : item.abi;
    dl->AddText(ImVec2(textStartX, footerY), colors::ToU32(colors::TextSecondary, entranceAlpha), abiText.c_str());

    if (!item.version.empty()) {
        std::string verText = "v" + item.version;
        if (verText.length() > 14) verText = verText.substr(0, 12) + "..";
        ImVec2 vSize = ImGui::CalcTextSize(verText.c_str());
        dl->AddText(ImVec2(pMax.x - 14.0f - vSize.x, footerY), colors::ToU32(colors::TextMuted, entranceAlpha), verText.c_str());
    }

    ImGui::PopID();
}

} // namespace ui
