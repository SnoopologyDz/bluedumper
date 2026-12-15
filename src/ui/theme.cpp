#include "theme.hpp"
#include "animations.hpp"
#include "glass/glass.h"
#include <imgui_internal.h>
#include <filesystem>
#include <algorithm>
#include <cmath>

namespace ui {

ImFont* Theme::FontRegular = nullptr;
ImFont* Theme::FontBold = nullptr;
ImFont* Theme::FontCode = nullptr;
ImFont* Theme::FontIcons = nullptr;

void Theme::ApplyCyberVioletTheme(ImGuiStyle* dst) {
    ImGuiStyle& style = dst ? *dst : ImGui::GetStyle();

    // Sizing & Spacing
    style.WindowPadding     = ImVec2(16.0f, 16.0f);
    style.FramePadding      = ImVec2(12.0f, 8.0f);
    style.CellPadding       = ImVec2(8.0f, 6.0f);
    style.ItemSpacing       = ImVec2(10.0f, 8.0f);
    style.ItemInnerSpacing  = ImVec2(8.0f, 6.0f);
    style.TouchExtraPadding = ImVec2(0.0f, 0.0f);
    style.IndentSpacing     = 20.0f;
    style.ScrollbarSize     = 10.0f;
    style.GrabMinSize       = 10.0f;

    // High-polish Glass Rounding
    style.WindowRounding    = 12.0f;
    style.ChildRounding     = 10.0f;
    style.FrameRounding     = 8.0f;
    style.PopupRounding     = 10.0f;
    style.ScrollbarRounding = 10.0f;
    style.GrabRounding      = 6.0f;
    style.TabRounding       = 8.0f;

    // Borders
    style.WindowBorderSize  = 1.0f;
    style.ChildBorderSize   = 1.0f;
    style.PopupBorderSize   = 1.0f;
    style.FrameBorderSize   = 1.0f;
    style.TabBorderSize     = 0.0f;

    // Alignments
    style.WindowTitleAlign         = ImVec2(0.05f, 0.5f);
    style.WindowMenuButtonPosition = ImGuiDir_None;
    style.ColorButtonPosition      = ImGuiDir_Right;
    style.ButtonTextAlign          = ImVec2(0.5f, 0.5f);
    style.SelectableTextAlign      = ImVec2(0.0f, 0.5f);

    // Color Palette - Dark Red & Gold Frosted Glass
    ImVec4* c = style.Colors;

    c[ImGuiCol_Text]                  = colors::TextPrimary;
    c[ImGuiCol_TextDisabled]          = colors::TextMuted;
    c[ImGuiCol_WindowBg]              = ImVec4(0.055f, 0.014f, 0.020f, 0.48f); // Frosted crimson glass
    c[ImGuiCol_ChildBg]               = ImVec4(0.082f, 0.020f, 0.029f, 0.30f); // Glass child panel
    c[ImGuiCol_PopupBg]               = ImVec4(0.068f, 0.016f, 0.024f, 0.92f);
    c[ImGuiCol_Border]                = colors::GlassBorder;
    c[ImGuiCol_BorderShadow]          = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);

    c[ImGuiCol_FrameBg]               = ImVec4(0.118f, 0.029f, 0.042f, 0.52f);
    c[ImGuiCol_FrameBgHovered]        = ImVec4(0.180f, 0.045f, 0.062f, 0.70f);
    c[ImGuiCol_FrameBgActive]         = ImVec4(0.240f, 0.060f, 0.080f, 0.85f);

    c[ImGuiCol_TitleBg]               = ImVec4(0.045f, 0.012f, 0.018f, 0.78f);
    c[ImGuiCol_TitleBgActive]         = ImVec4(0.075f, 0.018f, 0.026f, 0.88f);
    c[ImGuiCol_TitleBgCollapsed]      = ImVec4(0.045f, 0.012f, 0.018f, 0.65f);

    c[ImGuiCol_MenuBarBg]             = ImVec4(0.068f, 0.018f, 0.025f, 0.78f);
    c[ImGuiCol_ScrollbarBg]           = ImVec4(0.045f, 0.012f, 0.018f, 0.25f);
    c[ImGuiCol_ScrollbarGrab]         = ImVec4(0.890f, 0.675f, 0.176f, 0.42f);
    c[ImGuiCol_ScrollbarGrabHovered]  = ImVec4(0.941f, 0.722f, 0.188f, 0.75f);
    c[ImGuiCol_ScrollbarGrabActive]   = colors::NeonCyan;

    c[ImGuiCol_CheckMark]             = colors::NeonCyan;
    c[ImGuiCol_SliderGrab]            = colors::CyberViolet;
    c[ImGuiCol_SliderGrabActive]      = colors::NeonCyanLight;

    c[ImGuiCol_Button]                = ImVec4(0.769f, 0.118f, 0.180f, 0.22f);
    c[ImGuiCol_ButtonHovered]         = ImVec4(0.769f, 0.118f, 0.180f, 0.42f);
    c[ImGuiCol_ButtonActive]          = ImVec4(0.941f, 0.722f, 0.188f, 0.55f);

    c[ImGuiCol_Header]                = ImVec4(0.769f, 0.118f, 0.180f, 0.24f);
    c[ImGuiCol_HeaderHovered]         = ImVec4(0.769f, 0.118f, 0.180f, 0.42f);
    c[ImGuiCol_HeaderActive]          = ImVec4(0.941f, 0.722f, 0.188f, 0.45f);

    c[ImGuiCol_Separator]             = ImVec4(0.890f, 0.675f, 0.176f, 0.22f);
    c[ImGuiCol_SeparatorHovered]      = colors::CyberViolet;
    c[ImGuiCol_SeparatorActive]       = colors::NeonCyan;

    c[ImGuiCol_ResizeGrip]            = ImVec4(0.890f, 0.675f, 0.176f, 0.24f);
    c[ImGuiCol_ResizeGripHovered]     = colors::CyberViolet;
    c[ImGuiCol_ResizeGripActive]      = colors::NeonCyan;

    c[ImGuiCol_Tab]                   = ImVec4(0.095f, 0.024f, 0.033f, 0.72f);
    c[ImGuiCol_TabHovered]            = ImVec4(0.769f, 0.118f, 0.180f, 0.44f);
    c[ImGuiCol_TabSelected]           = ImVec4(0.769f, 0.118f, 0.180f, 0.30f);
    c[ImGuiCol_TabDimmed]             = ImVec4(0.068f, 0.018f, 0.025f, 0.65f);
    c[ImGuiCol_TabDimmedSelected]     = ImVec4(0.769f, 0.118f, 0.180f, 0.20f);

    c[ImGuiCol_PlotLines]             = colors::NeonCyan;
    c[ImGuiCol_PlotLinesHovered]      = colors::CyberVioletLight;
    c[ImGuiCol_PlotHistogram]         = colors::CyberViolet;
    c[ImGuiCol_PlotHistogramHovered]  = colors::NeonCyan;

    c[ImGuiCol_TableHeaderBg]         = ImVec4(0.095f, 0.024f, 0.033f, 0.80f);
    c[ImGuiCol_TableBorderStrong]     = ImVec4(0.890f, 0.675f, 0.176f, 0.30f);
    c[ImGuiCol_TableBorderLight]      = ImVec4(0.890f, 0.675f, 0.176f, 0.12f);
    c[ImGuiCol_TableRowBg]            = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_TableRowBgAlt]         = ImVec4(0.140f, 0.035f, 0.048f, 0.18f);

    c[ImGuiCol_TextSelectedBg]        = ImVec4(0.941f, 0.722f, 0.188f, 0.32f);
    c[ImGuiCol_DragDropTarget]        = colors::NeonCyan;
    c[ImGuiCol_NavHighlight]          = colors::NeonCyan;
    c[ImGuiCol_NavWindowingHighlight] = ImVec4(1.0f, 0.92f, 0.75f, 0.70f);
    c[ImGuiCol_NavWindowingDimBg]     = ImVec4(0.0f, 0.0f, 0.0f, 0.40f);
    c[ImGuiCol_ModalWindowDimBg]      = ImVec4(0.04f, 0.01f, 0.015f, 0.65f);
}

void Theme::LoadFonts(ImGuiIO& io, float baseFontSize) {
    const std::string segoePath = "C:\\Windows\\Fonts\\segoeui.ttf";
    const std::string segoeBold = "C:\\Windows\\Fonts\\segoeuib.ttf";
    const std::string consola   = "C:\\Windows\\Fonts\\consola.ttf";

    if (std::filesystem::exists(segoePath)) {
        FontRegular = io.Fonts->AddFontFromFileTTF(segoePath.c_str(), baseFontSize);
    }
    if (std::filesystem::exists(segoeBold)) {
        FontBold = io.Fonts->AddFontFromFileTTF(segoeBold.c_str(), baseFontSize + 1.0f);
    }
    if (std::filesystem::exists(consola)) {
        FontCode = io.Fonts->AddFontFromFileTTF(consola.c_str(), baseFontSize - 1.0f);
    }

    if (!FontRegular) {
        FontRegular = io.Fonts->AddFontDefault();
    }
    if (!FontBold) {
        FontBold = FontRegular;
    }
    if (!FontCode) {
        FontCode = FontRegular;
    }
}

void Theme::DrawSoftShadow(ImDrawList* drawList, ImVec2 pMin, ImVec2 pMax,
                           ImU32 shadowCol, float radius, float rounding) {
    const int steps = 5;
    float baseAlpha = ((shadowCol >> 24) & 0xFF) / 255.0f;
    ImU32 rgb = shadowCol & 0x00FFFFFF;

    for (int i = 0; i < steps; ++i) {
        float factor = (float)(i + 1) / (float)steps;
        float currentRadius = radius * factor;
        float currentAlpha = baseAlpha * (1.0f - factor * 0.8f) * 0.25f;
        ImU32 layerCol = rgb | ((ImU32)(currentAlpha * 255.0f) << 24);

        ImVec2 sMin = ImVec2(pMin.x - currentRadius, pMin.y - currentRadius * 0.5f);
        ImVec2 sMax = ImVec2(pMax.x + currentRadius, pMax.y + currentRadius * 1.5f);
        drawList->AddRect(sMin, sMax, layerCol, rounding + currentRadius * 0.4f, 0, 1.5f);
    }
}

void Theme::DrawGlowingBorder(ImDrawList* drawList, ImVec2 pMin, ImVec2 pMax,
                             ImU32 color, float rounding, float thickness, float glowRadius) {
    float alpha = ((color >> 24) & 0xFF) / 255.0f;
    ImU32 rgb = color & 0x00FFFFFF;

    const int glowSteps = 4;
    for (int i = 1; i <= glowSteps; ++i) {
        float f = (float)i / (float)glowSteps;
        float expand = glowRadius * f;
        float layerAlpha = alpha * (1.0f - f) * 0.35f;
        ImU32 c = rgb | ((ImU32)(layerAlpha * 255.0f) << 24);
        drawList->AddRect(ImVec2(pMin.x - expand, pMin.y - expand),
                          ImVec2(pMax.x + expand, pMax.y + expand),
                          c, rounding + expand, 0, 1.0f);
    }

    drawList->AddRect(pMin, pMax, color, rounding, 0, thickness);
}

void Theme::DrawGlassCard(ImDrawList* drawList, ImVec2 pMin, ImVec2 pMax,
                         ImU32 bgCol, ImU32 borderCol, float rounding, float glowAlpha) {
    float bgAlpha = ((bgCol >> 24) & 0xFF) / 255.0f;

    // 1. Submit liquidDX11 real-time frosted glass primitive
    if (Glass::g && bgAlpha > 0.05f) {
        Glass::Primitive p;
        p.cx = (pMin.x + pMax.x) * 0.5f;
        p.cy = (pMin.y + pMax.y) * 0.5f;
        p.hw = (pMax.x - pMin.x) * 0.5f;
        p.hh = (pMax.y - pMin.y) * 0.5f;
        p.corner_radius = rounding;
        p.fade = (std::min)(1.0f, bgAlpha * 1.25f);
        p.elevate = 1.0f + glowAlpha * 0.4f;
        p.material = (glowAlpha > 0.5f) ? Glass::Material::Thick : Glass::Material::Regular;
        Glass::g->Submit(p);
    }

    // 2. Drop shadow
    DrawSoftShadow(drawList, pMin, pMax, IM_COL32(0, 0, 0, (int)(90 * bgAlpha)), 12.0f, rounding);

    // 3. Subtle glass tint fill
    drawList->AddRectFilled(pMin, pMax, bgCol, rounding);

    // 4. Subtle top-edge light sheen (physical glass reflection)
    ImU32 sheenCol = IM_COL32(255, 255, 255, (int)(20 * bgAlpha));
    drawList->AddLine(ImVec2(pMin.x + rounding, pMin.y + 0.5f),
                      ImVec2(pMax.x - rounding, pMin.y + 0.5f), sheenCol, 1.0f);

    // 5. Border with optional glow
    if (glowAlpha > 0.01f) {
        ImU32 rgb = borderCol & 0x00FFFFFF;
        float borderBaseAlpha = ((borderCol >> 24) & 0xFF) / 255.0f;
        float combined = (std::min)(1.0f, (std::max)(borderBaseAlpha, glowAlpha * 0.88f)) * bgAlpha;
        ImU32 glow = rgb | ((ImU32)(combined * 255.0f) << 24);
        DrawGlowingBorder(drawList, pMin, pMax, glow, rounding, 1.15f, 6.0f * glowAlpha);
    } else {
        drawList->AddRect(pMin, pMax, borderCol, rounding, 0, 1.0f);
    }
}

void Theme::DrawLinearGradient(ImDrawList* drawList, ImVec2 pMin, ImVec2 pMax,
                              ImU32 colTop, ImU32 colBottom, float rounding) {
    if (rounding <= 0.0f) {
        drawList->AddRectFilledMultiColor(pMin, pMax, colTop, colTop, colBottom, colBottom);
    } else {
        int vtxStart = drawList->VtxBuffer.Size;
        drawList->AddRectFilled(pMin, pMax, IM_COL32_WHITE, rounding);
        int vtxEnd = drawList->VtxBuffer.Size;
        ImGui::ShadeVertsLinearColorGradientKeepAlpha(drawList, vtxStart, vtxEnd, pMin, ImVec2(pMin.x, pMax.y), colTop, colBottom);
    }
}

void Theme::DrawBadge(const char* text, const ImVec4& color, bool filled, float rounding) {
    ImVec2 textSize = ImGui::CalcTextSize(text);
    ImVec2 padding(8.0f, 3.0f);
    ImVec2 pos = ImGui::GetCursorScreenPos();
    ImVec2 pMax(pos.x + textSize.x + padding.x * 2.0f, pos.y + textSize.y + padding.y * 2.0f);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImU32 colBg = filled ? colors::ToU32(color, 0.28f) : colors::ToU32(color, 0.12f);
    ImU32 colBorder = colors::ToU32(color, 0.65f);
    ImU32 colText = colors::ToU32(color, 1.0f);

    dl->AddRectFilled(pos, pMax, colBg, rounding);
    dl->AddRect(pos, pMax, colBorder, rounding, 0, 1.0f);
    dl->AddText(ImVec2(pos.x + padding.x, pos.y + padding.y), colText, text);

    ImGui::Dummy(ImVec2(pMax.x - pos.x, pMax.y - pos.y));
}

void Theme::DrawNeonProgressBar(float fraction, const ImVec2& size,
                                const char* overlayText, ImU32 colStart, ImU32 colEnd,
                                bool indeterminate) {
    ImVec2 pMin = ImGui::GetCursorScreenPos();
    ImVec2 pMax = ImVec2(pMin.x + size.x, pMin.y + size.y);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    if (colStart == 0) colStart = colors::ToU32(colors::NeonCyan);
    if (colEnd == 0)   colEnd   = colors::ToU32(colors::CyberViolet);

    float rounding = size.y * 0.5f;
    float time = AnimationManager::Get().globalTime;

    // Track background + subtle glass rim
    dl->AddRectFilled(pMin, pMax, IM_COL32(15, 23, 42, 200), rounding);
    dl->AddRect(pMin, pMax, IM_COL32(139, 92, 246, 55), rounding, 0, 1.0f);

    bool isIndeterminate = indeterminate || (fraction < 0.0f);

    if (isIndeterminate) {
        // Animated comet pulse sweeping across the track
        float cycle = std::fmod(time * 0.85f, 1.45f) - 0.22f; // -0.22 .. 1.23
        float pulseW = (std::max)(size.y * 2.0f, size.x * 0.34f);
        float px0 = pMin.x + cycle * size.x;
        float px1 = px0 + pulseW;

        float clampedX0 = (std::max)(pMin.x, px0);
        float clampedX1 = (std::min)(pMax.x, px1);

        if (clampedX1 > clampedX0 + 2.0f) {
            dl->PushClipRect(pMin, pMax, true);
            ImVec2 segMin(clampedX0, pMin.y);
            ImVec2 segMax(clampedX1, pMax.y);
            int vtxStart = dl->VtxBuffer.Size;
            dl->AddRectFilled(segMin, segMax, IM_COL32_WHITE, rounding);
            int vtxEnd = dl->VtxBuffer.Size;
            ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, vtxStart, vtxEnd, segMin, ImVec2(segMax.x, segMin.y), colStart, colEnd);

            // Bright core highlight in middle of pulse
            float midX = (clampedX0 + clampedX1) * 0.5f;
            dl->AddCircleFilled(ImVec2(midX, (pMin.y + pMax.y) * 0.5f), size.y * 0.7f, IM_COL32(255, 255, 255, 70), 20);
            dl->PopClipRect();
        }
    } else {
        float targetFrac = std::clamp(fraction, 0.0f, 1.0f);
        ImGuiID progId = ImGui::GetID("##neon_prog");
        SpringFloat& spring = AnimationManager::Get().GetProgressSpring(progId);
        if (targetFrac <= 0.0001f && spring.value < 0.002f) {
            spring.SnapTo(0.0f);
        } else {
            spring.SetTarget(targetFrac);
        }

        float smoothFrac = std::clamp(spring.value, 0.0f, 1.0f);

        if (smoothFrac > 0.004f) {
            float fillWidth = size.x * smoothFrac;
            ImVec2 fillMax = ImVec2(pMin.x + fillWidth, pMax.y);
            ImVec2 pillMax = ImVec2((std::min)(pMax.x, (std::max)(fillMax.x, pMin.x + size.y)), pMax.y);

            dl->PushClipRect(pMin, fillMax, true);

            // Rounded linear-gradient fill via vertex shading
            int vtxStart = dl->VtxBuffer.Size;
            dl->AddRectFilled(pMin, pillMax, IM_COL32_WHITE, rounding);
            int vtxEnd = dl->VtxBuffer.Size;
            ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, vtxStart, vtxEnd, pMin, ImVec2(pMax.x, pMin.y), colStart, colEnd);

            // Top specular highlight along fill
            dl->AddLine(ImVec2(pMin.x + rounding * 0.5f, pMin.y + 1.5f),
                        ImVec2(fillMax.x - 2.0f, pMin.y + 1.5f),
                        IM_COL32(255, 255, 255, 55), 1.0f);

            // Animated diagonal shimmer sweep while active (or subtle pulse near completion)
            if (smoothFrac > 0.03f) {
                float shimmerSpan = fillWidth + 90.0f;
                float shimmerCycle = std::fmod(time * 1.1f, 1.65f);
                if (shimmerCycle <= 1.0f) {
                    float sx = pMin.x - 45.0f + shimmerCycle * shimmerSpan;
                    float bandW = 34.0f;
                    float skew = size.y * 0.65f;
                    ImVec2 q1(sx, pMin.y);
                    ImVec2 q2(sx + bandW, pMin.y);
                    ImVec2 q3(sx + bandW - skew, pMax.y);
                    ImVec2 q4(sx - skew, pMax.y);
                    dl->AddQuadFilled(q1, q2, q3, q4, IM_COL32(255, 255, 255, 52));
                }
            }

            dl->PopClipRect();

            // Glowing leading edge bloom
            if (smoothFrac > 0.01f && smoothFrac < 0.999f) {
                float cy = (pMin.y + pMax.y) * 0.5f;
                ImVec2 tipCenter(fillMax.x - 1.5f, cy);
                ImU32 endRgb = colEnd & 0x00FFFFFF;
                dl->AddCircleFilled(tipCenter, size.y * 0.95f, endRgb | 0x33000000, 20);
                dl->AddCircleFilled(tipCenter, size.y * 0.55f, endRgb | 0x77000000, 20);
                dl->AddCircleFilled(tipCenter, size.y * 0.28f, IM_COL32(255, 255, 255, 190), 16);
            }
        }
    }

    // Overlay text with subtle dark drop-shadow for readability over bright fills
    if (overlayText && overlayText[0] != '\0') {
        ImVec2 textSize = ImGui::CalcTextSize(overlayText);
        ImVec2 textPos = ImVec2(pMin.x + (size.x - textSize.x) * 0.5f,
                                pMin.y + (size.y - textSize.y) * 0.5f);
        dl->AddText(ImVec2(textPos.x + 1.0f, textPos.y + 1.0f), IM_COL32(0, 0, 0, 175), overlayText);
        dl->AddText(textPos, colors::ToU32(colors::TextPrimary), overlayText);
    }

    ImGui::Dummy(size);
}

void Theme::DrawSpinner(ImDrawList* drawList, ImVec2 center, float radius,
                        ImU32 color, float thickness) {
    float t = AnimationManager::Get().globalTime;
    const int segments = 24;
    float startAngle = t * 5.2f;
    float sweep = 3.8f + 1.1f * std::sin(t * 3.1f);

    // Subtle track ring
    ImU32 rgb = color & 0x00FFFFFF;
    drawList->AddCircle(center, radius, rgb | 0x30000000, segments, thickness);

    // Rotating glowing arc
    drawList->PathClear();
    for (int i = 0; i <= segments; ++i) {
        float a = startAngle + ((float)i / (float)segments) * sweep;
        drawList->PathLineTo(ImVec2(center.x + std::cos(a) * radius, center.y + std::sin(a) * radius));
    }
    drawList->PathStroke(color, ImDrawFlags_None, thickness);

    // Leading bright dot
    float headA = startAngle + sweep;
    drawList->AddCircleFilled(ImVec2(center.x + std::cos(headA) * radius, center.y + std::sin(headA) * radius),
                              thickness * 0.85f, IM_COL32(255, 255, 255, 220), 12);
}

void Theme::DrawRefreshIcon(ImDrawList* drawList, ImVec2 center, float radius, ImU32 color, float thickness) {
    const int segs = 16;
    float a0 = 0.45f;
    float a1 = 5.45f;
    drawList->PathClear();
    for (int i = 0; i <= segs; ++i) {
        float a = a0 + (a1 - a0) * ((float)i / (float)segs);
        drawList->PathLineTo(ImVec2(center.x + std::cos(a) * radius, center.y + std::sin(a) * radius));
    }
    drawList->PathStroke(color, ImDrawFlags_None, thickness);

    // Arrowhead at a1
    ImVec2 tip(center.x + std::cos(a1) * radius, center.y + std::sin(a1) * radius);
    drawList->AddTriangleFilled(
        ImVec2(tip.x + 3.2f, tip.y + 1.8f),
        ImVec2(tip.x - 2.6f, tip.y + 3.2f),
        ImVec2(tip.x - 0.8f, tip.y - 2.6f),
        color
    );
}

void Theme::DrawGearIcon(ImDrawList* drawList, ImVec2 center, float radius, ImU32 color, float thickness) {
    drawList->AddCircle(center, radius * 0.56f, color, 16, thickness);
    drawList->AddCircle(center, radius * 0.22f, color, 12, thickness * 0.8f);
    const int teeth = 6;
    for (int i = 0; i < teeth; ++i) {
        float a = (float)i * (6.2831853f / (float)teeth);
        ImVec2 p0(center.x + std::cos(a) * (radius * 0.64f), center.y + std::sin(a) * (radius * 0.64f));
        ImVec2 p1(center.x + std::cos(a) * (radius * 1.02f), center.y + std::sin(a) * (radius * 1.02f));
        drawList->AddLine(p0, p1, color, thickness * 1.15f);
    }
}

void Theme::DrawCloseIcon(ImDrawList* drawList, ImVec2 center, float halfSize, ImU32 color, float thickness) {
    drawList->AddLine(ImVec2(center.x - halfSize, center.y - halfSize),
                      ImVec2(center.x + halfSize, center.y + halfSize), color, thickness);
    drawList->AddLine(ImVec2(center.x + halfSize, center.y - halfSize),
                      ImVec2(center.x - halfSize, center.y + halfSize), color, thickness);
}

bool Theme::DrawCyberButton(const char* label, const ImVec2& size,
                            const ImVec4& accentColor, bool prominent) {
    ImGui::PushID(label);

    ImVec2 btnSize = size;
    if (btnSize.x <= 0.0f) {
        ImVec2 textSize = ImGui::CalcTextSize(label, nullptr, true);
        btnSize.x = textSize.x + 24.0f;
    }
    if (btnSize.y <= 0.0f) {
        btnSize.y = 36.0f;
    }

    ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGuiID btnId = ImGui::GetID("##cyber_btn");
    bool clicked = ImGui::InvisibleButton(label, btnSize);
    bool hovered = ImGui::IsItemHovered();
    bool active  = ImGui::IsItemActive();

    ItemHoverState& hoverAnim = AnimationManager::Get().GetHoverState(btnId);
    hoverAnim.glowAlpha.SetTarget(hovered ? 1.0f : 0.0f);
    float hovT = hoverAnim.glowAlpha.value;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    float rounding = 8.0f;

    ImU32 fillCol;
    ImU32 borderCol;

    if (prominent) {
        if (active) {
            fillCol = colors::ToU32(accentColor, 0.95f);
            borderCol = colors::ToU32(colors::TextPrimary, 0.90f);
        } else {
            fillCol = colors::ToU32(accentColor, 0.68f + 0.18f * hovT);
            ImVec4 bCol(
                accentColor.x + (colors::NeonCyanLight.x - accentColor.x) * hovT * 0.45f,
                accentColor.y + (colors::NeonCyanLight.y - accentColor.y) * hovT * 0.45f,
                accentColor.z + (colors::NeonCyanLight.z - accentColor.z) * hovT * 0.45f,
                0.85f + 0.10f * hovT
            );
            borderCol = colors::ToU32(bCol);
        }
    } else {
        if (active) {
            fillCol = colors::ToU32(accentColor, 0.40f);
            borderCol = colors::ToU32(accentColor, 0.90f);
        } else {
            fillCol = colors::ToU32(accentColor, 0.12f + 0.14f * hovT);
            borderCol = colors::ToU32(accentColor, 0.35f + 0.42f * hovT);
        }
    }

    ImVec2 pMax = ImVec2(pos.x + btnSize.x, pos.y + btnSize.y);
    dl->AddRectFilled(pos, pMax, fillCol, rounding);

    if (prominent && hovT > 0.05f) {
        DrawGlowingBorder(dl, pos, pMax, borderCol, rounding, 1.4f, 7.0f * hovT);
    } else {
        dl->AddRect(pos, pMax, borderCol, rounding, 0, 1.0f);
    }

    // Text centered
    ImVec2 textSize = ImGui::CalcTextSize(label, nullptr, true);
    ImVec2 textPos = ImVec2(pos.x + (btnSize.x - textSize.x) * 0.5f,
                            pos.y + (btnSize.y - textSize.y) * 0.5f);
    if (active) {
        textPos.y += 1.0f; // Micro press displacement
    }
    dl->AddText(textPos, colors::ToU32(colors::TextPrimary), label, ImGui::FindRenderedTextEnd(label));

    ImGui::PopID();
    return clicked;
}

} // namespace ui
