#pragma once

#include <imgui.h>
#include <string>

namespace ui {

namespace colors {
    // Brand Colors — Dark Red & Gold Frosted Glass
    inline constexpr ImVec4 ObsidianBg         = ImVec4(0.055f, 0.014f, 0.020f, 0.88f); // #0e0405 Deep crimson obsidian
    inline constexpr ImVec4 ObsidianGlassCard  = ImVec4(0.098f, 0.024f, 0.033f, 0.54f); // Translucent crimson glass
    inline constexpr ImVec4 ObsidianHeader     = ImVec4(0.071f, 0.018f, 0.025f, 0.78f);
    inline constexpr ImVec4 GlassBorder        = ImVec4(0.890f, 0.675f, 0.176f, 0.28f); // Gold translucent border
    inline constexpr ImVec4 GlassBorderGlow    = ImVec4(0.961f, 0.761f, 0.220f, 0.82f); // Gold luminous glow

    // Primary Accent (Dark Red / Crimson)
    inline constexpr ImVec4 CyberViolet        = ImVec4(0.769f, 0.118f, 0.180f, 1.0f);  // #c41e2e Crimson
    inline constexpr ImVec4 CyberVioletLight   = ImVec4(0.910f, 0.235f, 0.294f, 1.0f);  // #e83c4b Ruby
    inline constexpr ImVec4 CyberVioletDark    = ImVec4(0.482f, 0.055f, 0.098f, 1.0f);  // #7b0e19 Deep dark red
    inline constexpr ImVec4 CyberVioletAlpha   = ImVec4(0.769f, 0.118f, 0.180f, 0.26f);

    // Secondary Accent (Imperial Gold)
    inline constexpr ImVec4 NeonCyan           = ImVec4(0.941f, 0.722f, 0.188f, 1.0f);  // #f0b830 Gold
    inline constexpr ImVec4 NeonCyanLight      = ImVec4(0.992f, 0.847f, 0.380f, 1.0f);  // #fdd861 Bright gold
    inline constexpr ImVec4 NeonCyanAlpha      = ImVec4(0.941f, 0.722f, 0.188f, 0.26f);

    // Emerald Green (Success, Root status)
    inline constexpr ImVec4 EmeraldGreen       = ImVec4(0.063f, 0.725f, 0.506f, 1.0f);  // #10b981
    inline constexpr ImVec4 EmeraldLight       = ImVec4(0.204f, 0.827f, 0.604f, 1.0f);  // #34d399
    inline constexpr ImVec4 EmeraldAlpha       = ImVec4(0.063f, 0.725f, 0.506f, 0.25f);

    // Warning Amber & Error Coral
    inline constexpr ImVec4 WarningAmber       = ImVec4(0.961f, 0.620f, 0.043f, 1.0f);  // #f59e0b
    inline constexpr ImVec4 ErrorCoral         = ImVec4(0.957f, 0.286f, 0.286f, 1.0f);  // #f44949

    // Typography
    inline constexpr ImVec4 TextPrimary        = ImVec4(0.985f, 0.965f, 0.955f, 1.0f);  // Warm ivory
    inline constexpr ImVec4 TextSecondary      = ImVec4(0.780f, 0.680f, 0.650f, 1.0f);  // Warm rose-gray
    inline constexpr ImVec4 TextMuted          = ImVec4(0.540f, 0.430f, 0.410f, 1.0f);  // Muted bronze

    // Helper conversion to ImU32
    inline ImU32 ToU32(const ImVec4& col, float alphaMultiplier = 1.0f) {
        return ImGui::ColorConvertFloat4ToU32(ImVec4(col.x, col.y, col.z, col.w * alphaMultiplier));
    }
}

class Theme {
public:
    static void ApplyCyberVioletTheme(ImGuiStyle* dst = nullptr);
    static void LoadFonts(ImGuiIO& io, float baseFontSize = 15.0f);

    // Custom Glass & Neon drawing primitives
    static void DrawSoftShadow(ImDrawList* drawList, ImVec2 pMin, ImVec2 pMax,
                               ImU32 shadowCol, float radius = 16.0f, float rounding = 12.0f);

    static void DrawGlowingBorder(ImDrawList* drawList, ImVec2 pMin, ImVec2 pMax,
                                 ImU32 color, float rounding = 12.0f, float thickness = 1.0f,
                                 float glowRadius = 8.0f);

    static void DrawGlassCard(ImDrawList* drawList, ImVec2 pMin, ImVec2 pMax,
                             ImU32 bgCol, ImU32 borderCol, float rounding = 12.0f,
                             float glowAlpha = 0.0f);

    static void DrawLinearGradient(ImDrawList* drawList, ImVec2 pMin, ImVec2 pMax,
                                  ImU32 colTop, ImU32 colBottom, float rounding = 0.0f);

    static void DrawBadge(const char* text, const ImVec4& color, bool filled = false, float rounding = 6.0f);

    // Smooth spring-interpolated neon progress bar with animated shimmer & indeterminate mode (fraction < 0 or indeterminate = true)
    static void DrawNeonProgressBar(float fraction, const ImVec2& size,
                                    const char* overlayText = nullptr,
                                    ImU32 colStart = 0, ImU32 colEnd = 0,
                                    bool indeterminate = false);

    // Smooth rotating neon spinner for active background tasks
    static void DrawSpinner(ImDrawList* drawList, ImVec2 center, float radius,
                            ImU32 color, float thickness = 2.2f);

    // Crisp vector icon helpers (avoid missing font glyph boxes)
    static void DrawRefreshIcon(ImDrawList* drawList, ImVec2 center, float radius, ImU32 color, float thickness = 1.6f);
    static void DrawGearIcon(ImDrawList* drawList, ImVec2 center, float radius, ImU32 color, float thickness = 1.5f);
    static void DrawCloseIcon(ImDrawList* drawList, ImVec2 center, float halfSize, ImU32 color, float thickness = 1.5f);

    static bool DrawCyberButton(const char* label, const ImVec2& size = ImVec2(0, 0),
                                const ImVec4& accentColor = colors::CyberViolet,
                                bool prominent = false);

    static ImFont* FontRegular;
    static ImFont* FontBold;
    static ImFont* FontCode;
    static ImFont* FontIcons;
};

} // namespace ui
