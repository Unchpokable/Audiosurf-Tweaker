#pragma once

// GL reference implementation of tw::ui::backdrop::backend for the snapshot stand and the interactive
// smoke window. The D3D9 backend in the plugin (framework/overlay_glass) is the production one; this
// one checks the contract, the draw order, the rounded mask and the tint/opacity composite on the GL
// stand without a D3D device.
//
// install() only makes the backend current. GL entry points are loaded lazily on the first paint, from
// the context that is current then; all GL objects are created there and released by uninstall().
namespace tw::smoke::gl_backdrop
{
void install() noexcept;
void uninstall() noexcept;
} // namespace tw::smoke::gl_backdrop
