#pragma once

#include "framework/channel_shim.hxx"

namespace tw::engine::object_data_hook
{
using stream_fn = framework::channel_shim::original_call_fn;
using wrapper_fn = void (*)(A3d_Channel*, void*, stream_fn) noexcept;

// Registers EngineLoop maintenance during startup, after the Lua pre-frame subscribers.
void initialize() noexcept;

// Engine thread only. A null wrapper stops dispatch immediately. The next pre-frame callback
// applies the requested detour change before Quest3D evaluates the graph.
void request(wrapper_fn wrapper) noexcept;
[[nodiscard]] bool retrying_attach() noexcept;
}
