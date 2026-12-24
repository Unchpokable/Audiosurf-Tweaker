#pragma once

#include "lua/lua_d3d.hxx"
#include "lua/lua_script.hxx"

// Opt-in history of completed engine frames. All access is on the engine/render thread.
namespace tw::lua::profiler
{
struct callback_sample {
    float ms;
    std::uint32_t calls;
};

struct script_sample {
    int owner;
    float total_ms;
    std::array<callback_sample, k_callback_count> callbacks;
};

struct frame_sample {
    std::uint32_t number = 0;
    float script_ms = 0.f;
    std::optional<float> engine_interval_ms;
    std::optional<float> present_interval_ms;
    std::optional<float> present_call_ms;
    int untracked_scripts = 0;
    std::span<const script_sample> scripts;
};

struct d3d_sample {
    int owner = -1;
    std::array<callback_sample, static_cast<std::size_t>(d3d::profile_operation::count)> operations;
};

void initialize() noexcept;
void shutdown() noexcept;
[[nodiscard]] bool start(int script_count, int d3d_owner = -1) noexcept;
void stop() noexcept;

[[nodiscard]] bool recording() noexcept;
[[nodiscard]] int frame_count() noexcept;
[[nodiscard]] float history_seconds() noexcept;
[[nodiscard]] int slowest_frame() noexcept;
[[nodiscard]] int peak_lua_frame() noexcept;
// Indices are in chronological order. Views are valid until the next engine frame or start().
[[nodiscard]] frame_sample frame_at(int index) noexcept;
[[nodiscard]] const d3d_sample* d3d_at(int index) noexcept;
} // namespace tw::lua::profiler
