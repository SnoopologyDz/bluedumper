#include "animations.hpp"
#include "theme.hpp"
#include <imgui_internal.h>

namespace ui {

AnimationManager& AnimationManager::Get() {
    static AnimationManager s_instance;
    return s_instance;
}

void AnimationManager::Update(float dt) {
    globalTime += dt;

    // Update global springs
    drawerSlide.Update(dt);
    modalFade.Update(dt);
    modalScale.Update(dt);

    // Update ripples
    for (auto it = m_ripples.begin(); it != m_ripples.end();) {
        if (!it->Update(dt)) {
            it = m_ripples.erase(it);
        } else {
            ++it;
        }
    }

    // Update item hover springs
    for (auto& [id, state] : m_hoverStates) {
        state.scale.Update(dt);
        state.glowAlpha.Update(dt);
        state.elevateY.Update(dt);
    }

    // Update progress bar springs
    for (auto& [id, spring] : m_progressSprings) {
        spring.Update(dt);
    }

    // Update active toast notifications
    ToastManager::Get().Update(dt);
}

void AnimationManager::TriggerRipple(ImVec2 center, ImU32 color, float maxRadius, float duration) {
    Ripple r;
    r.center = center;
    r.currentRadius = 0.0f;
    r.maxRadius = maxRadius;
    r.elapsed = 0.0f;
    r.duration = duration;
    r.color = color;
    m_ripples.push_back(r);
}

void AnimationManager::RenderRipples(ImDrawList* drawList, ImVec2 clipMin, ImVec2 clipMax) {
    if (m_ripples.empty()) return;

    drawList->PushClipRect(clipMin, clipMax, true);

    for (const auto& r : m_ripples) {
        float alpha = r.GetAlpha();
        if (alpha <= 0.005f) continue;

        ImU32 baseRgb = r.color & 0x00FFFFFF;
        float origAlpha = ((r.color >> 24) & 0xFF) / 255.0f;
        ImU32 col = baseRgb | ((ImU32)(origAlpha * alpha * 255.0f) << 24);

        // Ring ripple
        drawList->AddCircle(r.center, r.currentRadius, col, 48, 2.5f);
        // Soft disc wash
        ImU32 washCol = baseRgb | ((ImU32)(origAlpha * alpha * 0.25f * 255.0f) << 24);
        drawList->AddCircleFilled(r.center, r.currentRadius, washCol, 48);
    }

    drawList->PopClipRect();
}

ItemHoverState& AnimationManager::GetHoverState(ImGuiID id) {
    return m_hoverStates[id];
}

SpringFloat& AnimationManager::GetProgressSpring(ImGuiID id) {
    auto it = m_progressSprings.find(id);
    if (it == m_progressSprings.end()) {
        auto [inserted, _] = m_progressSprings.emplace(id, SpringFloat(0.0f, 180.0f, 24.0f));
        return inserted->second;
    }
    return it->second;
}

// ============================================================================
// ToastManager Implementation
// ============================================================================

ToastManager& ToastManager::Get() {
    static ToastManager s_instance;
    return s_instance;
}

static const char* DefaultToastTitle(ToastType type) {
    switch (type) {
    case ToastType::Success: return "SUCCESS";
    case ToastType::Warning: return "WARNING";
    case ToastType::Error:   return "ERROR";
    case ToastType::Info:
    default:                 return "NOTICE";
    }
}

void ToastManager::Show(const std::string& message, ToastType type, float duration) {
    Show(DefaultToastTitle(type), message, type, duration);
}

void ToastManager::Show(const std::string& title, const std::string& message, ToastType type, float duration) {
    ToastItem item;
    item.id = m_nextId++;
    item.title = title;
    item.message = message;
    item.type = type;
    item.duration = (std::max)(1.0f, duration);
    item.elapsed = 0.0f;
    item.slideIn.SnapTo(1.0f);
    item.slideIn.SetTarget(0.0f);
    item.alpha.SnapTo(0.0f);
    item.alpha.SetTarget(1.0f);
    item.dismissing = false;

    m_toasts.push_back(std::move(item));

    // Keep at most 5 queued/visible toasts
    if (m_toasts.size() > 5) {
        m_toasts.erase(m_toasts.begin());
    }
}

void ToastManager::Info(const std::string& message, float duration) {
    Get().Show(message, ToastType::Info, duration);
}

void ToastManager::Success(const std::string& message, float duration) {
    Get().Show(message, ToastType::Success, duration);
}

void ToastManager::Warning(const std::string& message, float duration) {
    Get().Show(message, ToastType::Warning, duration);
}

void ToastManager::Error(const std::string& message, float duration) {
    Get().Show(message, ToastType::Error, duration);
}

void ToastManager::Clear() {
    m_toasts.clear();
}

void ToastManager::Update(float dt) {
    for (auto it = m_toasts.begin(); it != m_toasts.end();) {
        it->slideIn.Update(dt);
        it->alpha.Update(dt);
        it->offsetY.Update(dt);

        if (!it->dismissing) {
            it->elapsed += dt;
            if (it->elapsed >= it->duration) {
                it->dismissing = true;
                it->slideIn.SetTarget(1.0f);
                it->alpha.SetTarget(0.0f);
            }
        }

        if (it->dismissing && it->alpha.value <= 0.01f) {
            it = m_toasts.erase(it);
        } else {
            ++it;
        }
    }
}

void ToastManager::Render() {
    if (m_toasts.empty()) return;

    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    if (!dl || !viewport) return;

    const float toastW = 340.0f;
    const float marginRight = 18.0f;
    const float startTopY = 106.0f; // Below titlebar + topbar
    const float gap = 10.0f;

    float accumY = startTopY;
    ImVec2 mousePos = ImGui::GetIO().MousePos;
    bool mouseClicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left);

    // Render newest at top of stack
    for (int idx = (int)m_toasts.size() - 1; idx >= 0; --idx) {
        ToastItem& t = m_toasts[idx];
        float a = std::clamp(t.alpha.value, 0.0f, 1.0f);
        if (a <= 0.005f) continue;

        ImFont* bodyFont = Theme::FontRegular ? Theme::FontRegular : ImGui::GetFont();
        ImFont* titleFont = Theme::FontBold ? Theme::FontBold : bodyFont;
        const float fontSize = ImGui::GetFontSize();

        float textWrapW = toastW - 64.0f;
        ImVec2 msgSize = bodyFont->CalcTextSizeA(fontSize * 0.92f, FLT_MAX, textWrapW, t.message.c_str());
        float toastH = (std::max)(58.0f, 32.0f + msgSize.y + 14.0f);

        if (!t.offsetInit) {
            t.offsetY.SnapTo(accumY);
            t.offsetInit = true;
        } else {
            t.offsetY.SetTarget(accumY);
        }

        float slidePx = t.slideIn.value * (toastW + 32.0f);
        float x = viewport->Pos.x + viewport->Size.x - toastW - marginRight + slidePx;
        float y = viewport->Pos.y + t.offsetY.value;

        ImVec2 pMin(x, y);
        ImVec2 pMax(x + toastW, y + toastH);

        ImVec4 accent = colors::NeonCyan;
        switch (t.type) {
        case ToastType::Success: accent = colors::EmeraldGreen; break;
        case ToastType::Warning: accent = colors::WarningAmber; break;
        case ToastType::Error:   accent = colors::ErrorCoral;   break;
        case ToastType::Info:
        default:                 accent = colors::NeonCyan;     break;
        }

        bool hovered = (mousePos.x >= pMin.x && mousePos.x <= pMax.x &&
                        mousePos.y >= pMin.y && mousePos.y <= pMax.y);
        if (hovered && !t.dismissing) {
            // Pause auto-dismiss while hovering
            t.elapsed = (std::max)(0.0f, t.elapsed - ImGui::GetIO().DeltaTime);
            if (mouseClicked) {
                t.dismissing = true;
                t.slideIn.SetTarget(1.0f);
                t.alpha.SetTarget(0.0f);
            }
        }

        // Shadow + Frosted Obsidian Card
        Theme::DrawSoftShadow(dl, pMin, pMax, IM_COL32(0, 0, 0, (int)(150 * a)), 14.0f, 10.0f);
        dl->AddRectFilled(pMin, pMax, IM_COL32(12, 16, 26, (int)(242 * a)), 10.0f);
        Theme::DrawGlowingBorder(dl, pMin, pMax, colors::ToU32(accent, (hovered ? 0.85f : 0.55f) * a), 10.0f, 1.0f, 5.0f);

        // Left Accent Bar
        dl->AddRectFilled(ImVec2(pMin.x + 1.0f, pMin.y + 8.0f),
                          ImVec2(pMin.x + 4.5f, pMax.y - 8.0f),
                          colors::ToU32(accent, 0.95f * a), 2.0f);

        // Vector Status Icon
        ImVec2 iconCenter(pMin.x + 24.0f, pMin.y + 24.0f);
        dl->AddCircleFilled(iconCenter, 10.0f, colors::ToU32(accent, 0.18f * a), 24);
        dl->AddCircle(iconCenter, 10.0f, colors::ToU32(accent, 0.85f * a), 24, 1.2f);
        ImU32 iconInk = colors::ToU32(accent, a);

        if (t.type == ToastType::Success) {
            dl->AddLine(ImVec2(iconCenter.x - 4.0f, iconCenter.y + 0.5f),
                        ImVec2(iconCenter.x - 1.0f, iconCenter.y + 3.5f), iconInk, 1.8f);
            dl->AddLine(ImVec2(iconCenter.x - 1.0f, iconCenter.y + 3.5f),
                        ImVec2(iconCenter.x + 4.5f, iconCenter.y - 3.0f), iconInk, 1.8f);
        } else if (t.type == ToastType::Error) {
            dl->AddLine(ImVec2(iconCenter.x - 3.5f, iconCenter.y - 3.5f),
                        ImVec2(iconCenter.x + 3.5f, iconCenter.y + 3.5f), iconInk, 1.8f);
            dl->AddLine(ImVec2(iconCenter.x + 3.5f, iconCenter.y - 3.5f),
                        ImVec2(iconCenter.x - 3.5f, iconCenter.y + 3.5f), iconInk, 1.8f);
        } else if (t.type == ToastType::Warning) {
            dl->AddLine(ImVec2(iconCenter.x, iconCenter.y - 4.5f),
                        ImVec2(iconCenter.x, iconCenter.y + 1.0f), iconInk, 1.8f);
            dl->AddCircleFilled(ImVec2(iconCenter.x, iconCenter.y + 4.0f), 1.1f, iconInk);
        } else {
            dl->AddCircleFilled(ImVec2(iconCenter.x, iconCenter.y - 3.8f), 1.1f, iconInk);
            dl->AddLine(ImVec2(iconCenter.x, iconCenter.y - 1.0f),
                        ImVec2(iconCenter.x, iconCenter.y + 4.5f), iconInk, 1.8f);
        }

        // Title & Message
        float textX = pMin.x + 44.0f;
        dl->AddText(titleFont, fontSize * 0.85f, ImVec2(textX, pMin.y + 10.0f),
                    colors::ToU32(accent, a), t.title.c_str());
        dl->AddText(bodyFont, fontSize * 0.92f, ImVec2(textX, pMin.y + 27.0f),
                    colors::ToU32(colors::TextPrimary, a), t.message.c_str(), nullptr, textWrapW);

        // Lifetime progress bar along bottom edge
        float remainFrac = 1.0f - std::clamp(t.elapsed / t.duration, 0.0f, 1.0f);
        if (remainFrac > 0.01f) {
            float barX0 = pMin.x + 10.0f;
            float barX1 = pMin.x + 10.0f + (toastW - 20.0f) * remainFrac;
            dl->AddRectFilled(ImVec2(barX0, pMax.y - 3.5f), ImVec2(barX1, pMax.y - 1.5f),
                              colors::ToU32(accent, 0.70f * a), 1.0f);
        }

        accumY += toastH + gap;
    }
}

} // namespace ui
