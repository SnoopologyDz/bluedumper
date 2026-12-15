#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <imgui.h>
#include <vector>
#include <string>
#include <unordered_map>
#include <algorithm>
#include <cmath>

namespace ui {

// Physical Spring Solver
class SpringFloat {
public:
    float value = 0.0f;
    float target = 0.0f;
    float velocity = 0.0f;
    float tension = 220.0f; // Stiffness (higher = snappier)
    float damping = 24.0f;  // Friction (critical damping ~ 2 * sqrt(tension * mass))
    float mass = 1.0f;

    SpringFloat(float initial = 0.0f, float k = 220.0f, float d = 24.0f, float m = 1.0f)
        : value(initial), target(initial), velocity(0.0f), tension(k), damping(d), mass(m) {}

    void SetTarget(float t) {
        target = t;
    }

    void SnapTo(float val) {
        value = val;
        target = val;
        velocity = 0.0f;
    }

    void Update(float dt) {
        // Clamp large dt to prevent instability
        dt = (std::min)(dt, 0.05f);

        // Semi-implicit Euler integration with micro-substepping
        const int substeps = 4;
        const float subDt = dt / (float)substeps;

        for (int i = 0; i < substeps; ++i) {
            float displacement = value - target;
            float springForce = -tension * displacement;
            float dampingForce = -damping * velocity;
            float acceleration = (springForce + dampingForce) / mass;

            velocity += acceleration * subDt;
            value += velocity * subDt;
        }

        // Snap to target if near rest
        if (std::abs(value - target) < 0.0005f && std::abs(velocity) < 0.001f) {
            value = target;
            velocity = 0.0f;
        }
    }

    bool IsResting(float eps = 0.001f) const {
        return std::abs(value - target) < eps && std::abs(velocity) < eps;
    }
};

class SpringVec2 {
public:
    SpringFloat x;
    SpringFloat y;

    SpringVec2(ImVec2 initial = ImVec2(0, 0), float k = 220.0f, float d = 24.0f)
        : x(initial.x, k, d), y(initial.y, k, d) {}

    void SetTarget(const ImVec2& t) {
        x.SetTarget(t.x);
        y.SetTarget(t.y);
    }

    void SnapTo(const ImVec2& val) {
        x.SnapTo(val.x);
        y.SnapTo(val.y);
    }

    void Update(float dt) {
        x.Update(dt);
        y.Update(dt);
    }

    ImVec2 GetValue() const {
        return ImVec2(x.value, y.value);
    }

    bool IsResting(float eps = 0.001f) const {
        return x.IsResting(eps) && y.IsResting(eps);
    }
};

// Click Ripple
struct Ripple {
    ImVec2 center;
    float currentRadius = 0.0f;
    float maxRadius = 140.0f;
    float elapsed = 0.0f;
    float duration = 0.50f; // Seconds
    ImU32 color = 0;

    bool Update(float dt) {
        elapsed += dt;
        if (elapsed >= duration) return false;

        // Ease-out cubic expansion
        float t = elapsed / duration;
        float easeOut = 1.0f - std::pow(1.0f - t, 3.0f);
        currentRadius = maxRadius * easeOut;
        return true;
    }

    float GetAlpha() const {
        float t = elapsed / duration;
        return (1.0f - t); // Linear fade
    }
};

// Item Interactive Hover State
struct ItemHoverState {
    SpringFloat scale{1.0f, 260.0f, 22.0f};      // 1.0f -> 1.03f
    SpringFloat glowAlpha{0.0f, 240.0f, 24.0f};  // 0.0f -> 1.0f
    SpringFloat elevateY{0.0f, 280.0f, 22.0f};   // 0.0f -> -3.0f px
};

// Toast Notification System
enum class ToastType {
    Info,
    Success,
    Warning,
    Error
};

struct ToastItem {
    int id = 0;
    std::string title;
    std::string message;
    ToastType type = ToastType::Info;
    float duration = 3.5f;
    float elapsed = 0.0f;
    SpringFloat slideIn{1.0f, 280.0f, 25.0f}; // 1.0f = offscreen right, 0.0f = resting
    SpringFloat alpha{0.0f, 260.0f, 24.0f};
    SpringFloat offsetY{0.0f, 280.0f, 25.0f};
    bool offsetInit = false;
    bool dismissing = false;
};

class ToastManager {
public:
    static ToastManager& Get();

    void Show(const std::string& message, ToastType type = ToastType::Info, float duration = 3.5f);
    void Show(const std::string& title, const std::string& message, ToastType type = ToastType::Info, float duration = 3.5f);

    static void Info(const std::string& message, float duration = 3.2f);
    static void Success(const std::string& message, float duration = 3.5f);
    static void Warning(const std::string& message, float duration = 4.0f);
    static void Error(const std::string& message, float duration = 4.5f);

    void Update(float dt);
    void Render();
    void Clear();

private:
    ToastManager() = default;
    std::vector<ToastItem> m_toasts;
    int m_nextId = 1;
};

class AnimationManager {
public:
    static AnimationManager& Get();

    void Update(float dt);
    void RenderRipples(ImDrawList* drawList, ImVec2 clipMin = ImVec2(0, 0), ImVec2 clipMax = ImVec2(10000, 10000));
    void TriggerRipple(ImVec2 center, ImU32 color, float maxRadius = 130.0f, float duration = 0.45f);

    ItemHoverState& GetHoverState(ImGuiID id);
    SpringFloat& GetProgressSpring(ImGuiID id);

    // Global Drawer slide spring (0.0f = fully open, 1.0f = closed)
    SpringFloat drawerSlide{1.0f, 240.0f, 26.0f};

    // Modal opacity and scale springs (0.0f = hidden, 1.0f = visible)
    SpringFloat modalFade{0.0f, 300.0f, 28.0f};
    SpringFloat modalScale{0.92f, 320.0f, 26.0f};

    // Global time tracker
    float globalTime = 0.0f;

private:
    AnimationManager() = default;
    std::vector<Ripple> m_ripples;
    std::unordered_map<ImGuiID, ItemHoverState> m_hoverStates;
    std::unordered_map<ImGuiID, SpringFloat> m_progressSprings;
};

} // namespace ui
