#pragma once

#include <imgui.h>
#include <imgui_internal.h>

// Renderer-independent contract for a window backdrop (frosted glass / blur). The UI builds a
// callback into the window's own draw list before its background; the active backend (D3D9 in the
// DLL, a reference implementation in smoke) captures the target below it and composites the
// material. Nothing here knows D3D9 or OpenGL - see ui/backdrop.cxx and framework/overlay_glass.
namespace tw::ui::backdrop
{
struct style {
    float blur_px = 20.f;
    ImVec4 tint { 0.f, 0.f, 0.f, 0.90f };
    float rounding = 0.f;
    bool noise = false;
};

struct backend {
    // Draw the backdrop for `rect` in place. Must restore all state it changes. If capture/blur is
    // unavailable it still draws a solid fallback from `tint` (so the window never loses its fill).
    void (*paint)(ImDrawList* draw, const ImRect& rect, const style& material, float opacity) noexcept = nullptr;
};

void set_backend(const backend* value) noexcept;
void set_enabled(bool value) noexcept;
[[nodiscard]] bool enabled() noexcept;
[[nodiscard]] bool available() noexcept;

// Returns true when a callback was recorded (a backend is active and opacity is visible). False
// means the caller should draw its ordinary solid fill. AddCallback copies the request into the
// draw list, so its lifetime is the frame.
bool add(ImDrawList* draw, const ImRect& rect, const style& material, float opacity);
} // namespace tw::ui::backdrop
