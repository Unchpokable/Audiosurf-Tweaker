#include "pch.hxx"

#include "lua/lua_profiler.hxx"

#include "framework/d3d9_hooks.hxx"

#include "lua/lua_sched.hxx"

namespace
{
using tw::lua::k_callback_count;
using tw::lua::d3d::profile_operation;
using tw::lua::profiler::frame_sample;
using tw::lua::profiler::script_sample;

struct pending_script {
    std::array<std::int64_t, k_callback_count> ticks;
    std::array<std::uint32_t, k_callback_count> calls;
};

struct present_marker {
    std::uint32_t frame;
    std::int64_t tick;
};

struct frame_record {
    frame_sample sample;
    std::int64_t tick;
    tw::lua::profiler::d3d_sample d3d;
};

struct pending_operation {
    std::int64_t ticks;
    std::uint32_t calls;
};

constexpr int k_history_frames = 4096;
constexpr std::size_t k_history_bytes = 32 * 1024 * 1024;
constexpr float k_history_ms = 15000.f;
constexpr int k_max_scripts = 256;
constexpr int k_spare_scripts = 16;

std::array<frame_record, k_history_frames> g_frames;
std::unique_ptr<script_sample[]> g_samples;
std::array<pending_script, k_max_scripts> g_pending;
std::array<pending_operation, static_cast<std::size_t>(profile_operation::count)> g_pending_d3d;
frame_sample g_current;
std::optional<present_marker> g_last_present;
double g_ms_per_tick = 0.0;
std::int64_t g_current_tick = 0;
int g_script_capacity = 0;
int g_frame_capacity = 0;
int g_tracked_scripts = 0;
int g_frame_count = 0;
int g_next_frame = 0;
int g_d3d_owner = -1;
bool g_recording = false;
bool g_frame_open = false;
bool g_seen_present = false;

frame_record& record_at(int index) noexcept
{
    return g_frames[(g_next_frame + g_frame_capacity - g_frame_count + index) % g_frame_capacity];
}

float milliseconds(std::int64_t ticks) noexcept
{
    return static_cast<float>(static_cast<double>(ticks) * g_ms_per_tick);
}

void forget_present() noexcept
{
    g_last_present.reset();
    g_current.present_call_ms.reset();
}

void d3d_operation_finished(profile_operation operation, std::int64_t ticks) noexcept
{
    auto& pending = g_pending_d3d[static_cast<std::size_t>(operation)];
    pending.ticks += ticks;
    ++pending.calls;
}

bool begin_frame(std::uint32_t frame, std::int64_t tick, int script_count, double ms_per_tick, bool ready) noexcept
{
    g_frame_open = ready && ms_per_tick > 0.0;
    if(!g_frame_open) {
        forget_present();
        return false;
    }

    g_current = {};
    g_current.number = frame;
    g_current_tick = tick;
    g_seen_present = false;
    g_ms_per_tick = ms_per_tick;
    if(g_frame_count > 0) {
        auto& previous = record_at(g_frame_count - 1);
        const float interval = milliseconds(tick - previous.tick);
        if(previous.sample.number + 1 == frame && interval <= k_history_ms) {
            // The interval that just ended contains the previous frame's callbacks.
            previous.sample.engine_interval_ms = interval;
        }
    }

    g_tracked_scripts = std::min(g_script_capacity, script_count);
    g_current.untracked_scripts = script_count - g_tracked_scripts;
    std::fill_n(g_pending.begin(), g_tracked_scripts, pending_script {});
    if(g_d3d_owner >= 0) {
        g_pending_d3d.fill({});
        tw::lua::d3d::set_profile_observer({ g_d3d_owner, &d3d_operation_finished });
    }

    return true;
}

void callback_finished(int owner, int kind, std::int64_t ticks) noexcept
{
    if(owner >= 0 && owner < g_tracked_scripts && kind >= 0 && kind < k_callback_count) {
        auto& pending = g_pending[owner];
        pending.ticks[kind] += std::max(ticks, std::int64_t { 0 });
        ++pending.calls[kind];
    }
}

void observe_present(std::int64_t begin, std::int64_t end, HRESULT result) noexcept
{
    if(!g_frame_open) {
        return;
    }

    if(result != D3D_OK) {
        forget_present();
        return;
    }
    if(std::exchange(g_seen_present, true)) {
        return;
    }

    g_current.present_call_ms = milliseconds(end - begin);
    if(g_frame_count > 0 && g_last_present && g_last_present->frame + 1 == g_current.number) {
        auto& previous = record_at(g_frame_count - 1);
        const float interval = milliseconds(begin - g_last_present->tick);
        if(previous.sample.number == g_last_present->frame && interval <= k_history_ms) {
            previous.sample.present_interval_ms = interval;
        }
    }
    g_last_present = present_marker { g_current.number, begin };
}

void end_frame(bool ready) noexcept
{
    g_frame_open = false;
    if(g_d3d_owner >= 0) {
        tw::lua::d3d::set_profile_observer({});
    }
    if(!ready) {
        forget_present();
        return;
    }

    while(g_frame_count > 0 && milliseconds(g_current_tick - record_at(0).tick) > k_history_ms) {
        --g_frame_count;
    }

    auto* const samples = g_samples.get() + g_next_frame * g_script_capacity;
    int used = 0;
    std::int64_t frame_ticks = 0;
    for(int owner = 0; owner < g_tracked_scripts; ++owner) {
        const auto& pending = g_pending[owner];
        if(std::ranges::all_of(pending.calls, [](std::uint32_t calls) {
               return calls == 0;
           })) {
            continue;
        }

        auto& sample = samples[used++];
        sample.owner = owner;
        std::int64_t script_ticks = 0;
        for(int kind = 0; kind < k_callback_count; ++kind) {
            sample.callbacks[kind] = { milliseconds(pending.ticks[kind]), pending.calls[kind] };
            script_ticks += pending.ticks[kind];
        }
        sample.total_ms = milliseconds(script_ticks);
        frame_ticks += script_ticks;
    }

    g_current.scripts = { samples, static_cast<std::size_t>(used) };
    g_current.script_ms = milliseconds(frame_ticks);
    auto& frame = g_frames[g_next_frame];
    frame.sample = g_current;
    frame.tick = g_current_tick;
    frame.d3d.owner = g_d3d_owner;
    if(g_d3d_owner >= 0) {
        for(std::size_t index = 0; index < g_pending_d3d.size(); ++index) {
            const auto& pending = g_pending_d3d[index];
            frame.d3d.operations[index] = { milliseconds(pending.ticks), pending.calls };
        }
    }

    g_next_frame = (g_next_frame + 1) % g_frame_capacity;
    g_frame_count = std::min(g_frame_count + 1, g_frame_capacity);
}
} // namespace

namespace tw::lua::profiler
{
void initialize() noexcept
{
    framework::d3d9::attach_device_reset_listener(&forget_present, nullptr);
    framework::d3d9::attach_device_bind_listener(nullptr, &forget_present);
}

void shutdown() noexcept
{
    stop();
    framework::d3d9::detach_device_bind_listener(nullptr, &forget_present);
    framework::d3d9::detach_device_reset_listener(&forget_present, nullptr);
    g_frame_count = 0;
    g_samples.reset();
}

bool start(int script_count, int d3d_owner) noexcept
{
    const int capacity = std::min(std::clamp(script_count, 0, k_max_scripts) + k_spare_scripts, k_max_scripts);
    const auto sample_bytes = static_cast<std::size_t>(capacity) * sizeof(script_sample);
    const int frames = std::min(k_history_frames, static_cast<int>(k_history_bytes / sample_bytes));
    auto samples = std::unique_ptr<script_sample[]>(new(std::nothrow) script_sample[frames * capacity]);
    if(!samples) {
        return false;
    }

    g_samples = std::move(samples);
    g_script_capacity = capacity;
    g_frame_capacity = frames;
    g_frame_count = 0;
    g_next_frame = 0;
    g_d3d_owner = d3d_owner < script_count ? d3d_owner : -1;
    g_recording = true;
    g_frame_open = false;
    forget_present();

    d3d::set_profile_observer({});
    sched::set_profile_observer({ &begin_frame, &callback_finished, &end_frame });
    framework::d3d9::set_present_observer(&observe_present);
    return true;
}

void stop() noexcept
{
    d3d::set_profile_observer({});
    sched::set_profile_observer({});
    framework::d3d9::set_present_observer(nullptr);
    g_recording = false;
    g_frame_open = false;
    forget_present();
}

bool recording() noexcept
{
    return g_recording;
}

int frame_count() noexcept
{
    return g_frame_count;
}

float history_seconds() noexcept
{
    return g_frame_count > 1 ? milliseconds(record_at(g_frame_count - 1).tick - record_at(0).tick) / 1000.f : 0.f;
}

int slowest_frame() noexcept
{
    int selected = std::max(g_frame_count - 1, 0);
    float longest = 0.f;
    for(int index = 0; index < g_frame_count; ++index) {
        const float interval = record_at(index).sample.engine_interval_ms.value_or(0.f);
        if(interval >= longest) {
            longest = interval;
            selected = index;
        }
    }

    return selected;
}

int peak_lua_frame() noexcept
{
    int selected = 0;
    float longest = 0.f;
    for(int index = 0; index < g_frame_count; ++index) {
        const float elapsed = record_at(index).sample.script_ms;
        if(elapsed >= longest) {
            longest = elapsed;
            selected = index;
        }
    }

    return selected;
}

frame_sample frame_at(int index) noexcept
{
    if(index < 0 || index >= g_frame_count) {
        return {};
    }

    return record_at(index).sample;
}

const d3d_sample* d3d_at(int index) noexcept
{
    if(index < 0 || index >= g_frame_count) {
        return nullptr;
    }

    const auto& sample = record_at(index).d3d;
    return sample.owner >= 0 ? &sample : nullptr;
}
} // namespace tw::lua::profiler
