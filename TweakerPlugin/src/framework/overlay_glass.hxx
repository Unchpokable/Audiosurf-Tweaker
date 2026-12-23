#pragma once

// D3D9 backend for tw::ui::backdrop: captures the current render target around a UI rectangle,
// blurs it at half resolution and composites it back through a rounded-rectangle mask with tint and
// opacity. The renderer-agnostic half lives in ui/backdrop; this module owns the RTT pool, the three
// embedded shaders and the backend registration, and is driven by imgui_backend's device lifecycle.
//
// All entry points run on the render thread (the same thread that calls imgui_backend::render), so
// there is no locking: the state is file-local, touched only from the callbacks and lifecycle hooks
// below.
namespace tw::framework::overlay_glass
{
// Binds to `device` and registers the backdrop backend. Shaders are created here, before any frame
// can record a callback: if they cannot be loaded or the device cannot create ps_3_0/vs_3_0 the
// backend stays (or becomes) unregistered, so paint::window_begin/popup_menu take their existing
// solid-fill branch instead of recording a callback that could not draw. Idempotent for the same
// device; a different device releases/forgets the old one first. Returns true when bound and ready.
bool initialize(IDirect3DDevice9* device) noexcept;

// IDirect3DDevice9::Reset pre-listener. Drops every D3DPOOL_DEFAULT target before Reset (shaders
// survive Reset) and clears the transient-failure latch, so the next frame tries again.
void on_device_lost() noexcept;

// Reset post-listener (successful Reset only). Re-arms lazy target creation; nothing is allocated
// until a backdrop is actually painted.
void on_device_reset() noexcept;

// Device unbind / full shutdown. Releases the targets and shaders through the device (which is still
// alive at unbind) and unregisters the backend. Idempotent.
void shutdown() noexcept;

// True while bound to a device whose backdrop shaders exist - i.e. paint can draw at least the
// solid fallback from the tint. A transient capture failure does not clear this (it only switches to
// the solid fallback until the device resets).
[[nodiscard]] bool is_ready() noexcept;
} // namespace tw::framework::overlay_glass
