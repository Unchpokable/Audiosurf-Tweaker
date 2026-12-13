#include "pch.hxx"

#include "lua/lua_d3d.hxx"

#include "engine/channel_ref.hxx"
#include "engine/channel_vtable.hxx"
#include "engine/engine_control.hxx"
#include "engine/engine_frame.hxx"
#include "framework/channel_shim.hxx"
#include "framework/d3d9_hooks.hxx"
#include "framework/d3d9_state.hxx"
#include "framework/present_channel.hxx"
#include "lua/lua_log.hxx"
#include "plugin/paths.hxx"

namespace
{
namespace shim = tw::framework::channel_shim;
namespace d3d9 = tw::framework::d3d9;
namespace frame = tw::engine::frame;
namespace groups = tw::engine::groups;
namespace log = tw::lua::log;

using clock = std::chrono::steady_clock;
using milliseconds = std::chrono::duration<double, std::milli>;

constexpr GUID k_channel_caller { 0x9E2350D9, 0xA93D, 0x4CC1, { 0xBC, 0xCE, 0x93, 0x0A, 0x60, 0xAF, 0x14, 0xA4 } };
constexpr GUID k_object { 0x10C20C0A, 0x7A55, 0x4084, { 0x86, 0x76, 0x95, 0xE5, 0x69, 0x9B, 0xCE, 0xC2 } };
constexpr int k_trace_frames = 4;
constexpr std::size_t k_timing_frames = 120;
constexpr auto k_marker_time = std::chrono::seconds { 3 };
constexpr DWORD k_unavailable = std::numeric_limits<DWORD>::max();

enum class phase { trace, baseline, scoped, finished };
enum class target_id : std::size_t { hud, road, rocket, count };
constexpr std::size_t k_target_count = static_cast<std::size_t>(target_id::count);

struct target {
    target_id id;
    const char* group_name;
    int channel_index;
    const char* name;
    GUID type;
    A3d_ChannelGroup* group = nullptr;
    A3d_Channel* channel = nullptr;
    int traces = 0;
};

struct state_snapshot {
    DWORD min_filter = k_unavailable;
    DWORD mag_filter = k_unavailable;
    DWORD anisotropy = k_unavailable;
    DWORD antialias = k_unavailable;
};

struct target_frame {
    unsigned calls = 0;
    unsigned draws = 0;
};

struct frame_sample {
    clock::time_point started;
    std::array<target_frame, k_target_count> targets {};
    unsigned present_calls = 0;
    unsigned trials = 0;
    unsigned failed_draws = 0;
    milliseconds draw_probe_cpu {};
    bool device_changed = false;
};

struct object_call {
    target& object;
    bool trace;
    bool traced_draw = false;
};

struct timing_window {
    std::array<double, k_timing_frames> engine_ms {};
    std::array<double, k_timing_frames> probe_ms {};
    std::size_t frames = 0;
    unsigned trials = 0;
    unsigned failed_draws = 0;
    unsigned hud_calls = 0;
    unsigned present_calls = 0;
    unsigned road_calls = 0;
    unsigned road_draws = 0;
    unsigned rocket_calls = 0;
    unsigned rocket_draws = 0;
};

std::array<target, k_target_count> g_targets {{
    { target_id::hud, "XX_StartHere", 2, "Do_GUI", k_channel_caller },
    { target_id::road, "Render_IndustrialTunnel", 7477, "ZZRoadSurfaceWhite", k_object },
    { target_id::rocket, "PlayerCar_Rocket2", 1, "Rocket2_StaticFront", k_object },
}};
bool g_registered = false;
bool g_enabled = false;
bool g_in_frame = false;
bool g_warned_missing_unload_hook = false;
bool g_reported_unavailable_device = false;
std::optional<std::uint32_t> g_group_revision;
IDirect3DDevice9* g_device = nullptr;
bool g_device_ready = false;
D3DCAPS9 g_caps {};
phase g_phase = phase::trace;
clock::time_point g_marker_until {};
int g_trace_frames = 0;
int g_frames_without_hud = 0;
frame_sample g_frame;
timing_window g_window;
object_call* g_object_call = nullptr;

target_frame& counts(target_id id) noexcept
{
    return g_frame.targets[static_cast<std::size_t>(id)];
}

void rearm() noexcept
{
    g_phase = phase::trace;
    g_marker_until = {};
    g_trace_frames = 0;
    g_reported_unavailable_device = false;
    g_window = {};
    for(target& item : g_targets) {
        item.traces = 0;
    }
}

IDirect3DDevice9* usable_device() noexcept
{
    return g_device_ready && !g_frame.device_changed ? g_device : nullptr;
}

void trace_state(const char* object, const char* point, const state_snapshot& state, const char* texture, HRESULT result = D3D_OK) noexcept
{
    log::writef(-1, "info", "d3d-probe",
        "frame={} {} {} stage0_texture={} min={} mag={} max_aniso={} msaa_state={} hr=0x{:08X}",
        frame::count(), object, point, texture, state.min_filter, state.mag_filter, state.anisotropy, state.antialias,
        static_cast<unsigned long>(result));
}

state_snapshot snapshot(IDirect3DDevice9* device) noexcept
{
    state_snapshot state;
    const auto sampler = [device](D3DSAMPLERSTATETYPE type) noexcept {
        DWORD value = 0;
        return SUCCEEDED(device->GetSamplerState(0, type, &value)) ? value : k_unavailable;
    };

    state.min_filter = sampler(D3DSAMP_MINFILTER);
    state.mag_filter = sampler(D3DSAMP_MAGFILTER);
    state.anisotropy = sampler(D3DSAMP_MAXANISOTROPY);
    DWORD value = 0;
    if(SUCCEEDED(device->GetRenderState(D3DRS_MULTISAMPLEANTIALIAS, &value))) {
        state.antialias = value;
    }

    return state;
}

D3DSURFACE_DESC target_desc(IDirect3DDevice9* device) noexcept
{
    D3DSURFACE_DESC desc {};
    IDirect3DSurface9* target_surface = nullptr;
    if(SUCCEEDED(device->GetRenderTarget(0, &target_surface)) && target_surface != nullptr) {
        (void)target_surface->GetDesc(&desc);
        target_surface->Release();
    }

    return desc;
}

void trace_hud(IDirect3DDevice9* device, const D3DVIEWPORT9& viewport, HRESULT result) noexcept
{
    IDirect3DSurface9* target_surface = nullptr;
    IDirect3DSurface9* back_buffer = nullptr;
    IDirect3DSurface9* depth = nullptr;
    D3DSURFACE_DESC color_desc {};
    D3DSURFACE_DESC depth_desc {};

    (void)device->GetRenderTarget(0, &target_surface);
    (void)device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back_buffer);
    (void)device->GetDepthStencilSurface(&depth);
    if(target_surface != nullptr) {
        (void)target_surface->GetDesc(&color_desc);
    }
    if(depth != nullptr) {
        (void)depth->GetDesc(&depth_desc);
    }

    log::writef(-1, "info", "d3d-probe",
        "frame={} tree={} Do_GUI device={} back_buffer={} rt={}x{} fmt={} msaa={}/{} depth_fmt={} depth_msaa={}/{} "
        "viewport={},{},{}x{} marker_hr=0x{:08X}",
        frame::count(), frame::tree_count(), static_cast<void*>(device),
        back_buffer != nullptr && target_surface == back_buffer,
        color_desc.Width, color_desc.Height, static_cast<int>(color_desc.Format), static_cast<int>(color_desc.MultiSampleType),
        color_desc.MultiSampleQuality, static_cast<int>(depth_desc.Format), static_cast<int>(depth_desc.MultiSampleType),
        depth_desc.MultiSampleQuality, viewport.X, viewport.Y, viewport.Width, viewport.Height, static_cast<unsigned long>(result));

    if(depth != nullptr) {
        depth->Release();
    }
    if(back_buffer != nullptr) {
        back_buffer->Release();
    }
    if(target_surface != nullptr) {
        target_surface->Release();
    }
}

HRESULT draw_marker(IDirect3DDevice9* device, const D3DVIEWPORT9& viewport) noexcept
{
    // DrawPrimitiveUP clears stream 0. Preserve it even if the scope never sets a stream.
    IDirect3DVertexBuffer9* stream = nullptr;
    UINT offset = 0;
    UINT stride = 0;
    const HRESULT saved = device->GetStreamSource(0, &stream, &offset, &stride);
    if(FAILED(saved)) {
        return saved;
    }

    struct vertex {
        float x, y, z, rhw;
        DWORD color;
    };
    // Cover the stock top HUD band (XX_gui::Do_ShowScore), so its frame and text can overlap the marker.
    const float left = static_cast<float>(viewport.X);
    const float right = left + static_cast<float>(viewport.Width);
    const float top = static_cast<float>(viewport.Y);
    const float bottom = top + static_cast<float>(viewport.Height) * 0.14f;
    constexpr DWORD k_magenta = 0xFFFF18D8;
    const std::array<vertex, 4> vertices {{
        { left, top, 0.0f, 1.0f, k_magenta },
        { right, top, 0.0f, 1.0f, k_magenta },
        { left, bottom, 0.0f, 1.0f, k_magenta },
        { right, bottom, 0.0f, 1.0f, k_magenta },
    }};

    d3d9::state_scope scope(device);
    scope.vertex_shader(nullptr);
    scope.pixel_shader(nullptr);
    scope.fvf(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    scope.stage_state(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    scope.stage_state(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    scope.stage_state(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    scope.stage_state(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
    scope.stage_state(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    scope.render_state(D3DRS_ZENABLE, D3DZB_FALSE);
    scope.render_state(D3DRS_ZWRITEENABLE, FALSE);
    scope.render_state(D3DRS_CULLMODE, D3DCULL_NONE);
    scope.render_state(D3DRS_FILLMODE, D3DFILL_SOLID);
    scope.render_state(D3DRS_COLORWRITEENABLE, 0xF);
    scope.render_state(D3DRS_ALPHABLENDENABLE, FALSE);
    scope.render_state(D3DRS_ALPHATESTENABLE, FALSE);
    scope.render_state(D3DRS_STENCILENABLE, FALSE);
    scope.render_state(D3DRS_SCISSORTESTENABLE, FALSE);
    scope.render_state(D3DRS_FOGENABLE, FALSE);

    HRESULT result = D3DERR_INVALIDCALL;
    if(scope.complete()) {
        result = device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, vertices.data(), sizeof(vertex));
        if(stream != nullptr) {
            const HRESULT restored = device->SetStreamSource(0, stream, offset, stride);
            if(SUCCEEDED(result) && FAILED(restored)) {
                result = restored;
            }
        }
    }

    if(stream != nullptr) {
        stream->Release();
    }

    return result;
}

void before_hud() noexcept
{
    if(++counts(target_id::hud).calls != 1 || g_phase != phase::trace) {
        return;
    }

    IDirect3DDevice9* const device = usable_device();
    if(device == nullptr) {
        return;
    }

    const HRESULT device_result = device->TestCooperativeLevel();
    if(FAILED(device_result)) {
        g_frame.device_changed = true;
        if(!std::exchange(g_reported_unavailable_device, true)) {
            log::writef(-1, "warning", "d3d-probe", "frame={} Do_GUI device unavailable hr=0x{:08X}",
                frame::count(), static_cast<unsigned long>(device_result));
        }
        return;
    }

    if(g_marker_until == clock::time_point {}) {
        g_marker_until = clock::now() + k_marker_time;
    }

    D3DVIEWPORT9 viewport {};
    const HRESULT viewport_result = device->GetViewport(&viewport);
    const HRESULT marker = SUCCEEDED(viewport_result) ? draw_marker(device, viewport) : viewport_result;
    if(g_trace_frames < k_trace_frames) {
        trace_hud(device, viewport, marker);
    }
}

void wrap_channel(A3d_Channel* channel, void* edx, void* user, shim::original_call_fn original) noexcept
{
    if(!g_in_frame || g_phase == phase::finished) {
        original(channel, edx);
        return;
    }

    target& object = *static_cast<target*>(user);
    if(object.id == target_id::hud) {
        before_hud();
        original(channel, edx);
        return;
    }

    const bool first = ++counts(object.id).calls == 1;
    IDirect3DDevice9* const device = usable_device();
    const bool trace = device != nullptr && first && g_phase == phase::trace && object.traces < k_trace_frames;
    if(trace) {
        trace_state(object.name, "channel-in", snapshot(device), "unknown");
    }

    object_call call { object, trace };
    object_call* const previous = std::exchange(g_object_call, &call);
    original(channel, edx);
    g_object_call = previous;

    if(trace && usable_device() == device) {
        trace_state(object.name, "channel-out", snapshot(device), "unknown");
    }
    if(trace) {
        ++object.traces;
    }
}

bool anisotropy_supported() noexcept
{
    return g_caps.MaxAnisotropy > 1 && (g_caps.TextureFilterCaps & D3DPTFILTERCAPS_MINFANISOTROPIC) != 0;
}

void apply_anisotropy(d3d9::state_scope& scope) noexcept
{
    scope.sampler_state(0, D3DSAMP_MINFILTER, D3DTEXF_ANISOTROPIC);
    scope.sampler_state(0, D3DSAMP_MAXANISOTROPY, std::min(g_caps.MaxAnisotropy, 4ul));
}

HRESULT probe_draw(IDirect3DDevice9* device, IDirect3DBaseTexture9* texture, void* context, d3d9::draw_submit_fn submit) noexcept
{
    if(g_object_call == nullptr || usable_device() != device) {
        return submit(context);
    }

    object_call& call = *g_object_call;
    ++counts(call.object.id).draws;
    const bool trace = call.trace && !std::exchange(call.traced_draw, true);
    const bool textured = texture != nullptr;
    const bool anisotropy = textured && anisotropy_supported();

    if(trace) {
        const state_snapshot before = snapshot(device);
        const D3DSURFACE_DESC color = target_desc(device);
        const bool msaa = color.MultiSampleType != D3DMULTISAMPLE_NONE && before.antialias != k_unavailable
            && (g_caps.RasterCaps & D3DPRASTERCAPS_MULTISAMPLE_TOGGLE) != 0;
        const char* const texture_status = textured ? "bound" : "none";
        trace_state(call.object.name, "draw-before", before, texture_status);
        log::writef(-1, "info", "d3d-probe", "frame={} {} draw target={}x{} samples={}/{} anisotropy={} msaa_toggle={}",
            frame::count(), call.object.name, color.Width, color.Height, static_cast<int>(color.MultiSampleType),
            color.MultiSampleQuality, anisotropy, msaa);

        if(call.object.traces == 1 && (anisotropy || msaa)) {
            d3d9::state_scope scope(device);
            if(anisotropy) {
                apply_anisotropy(scope);
            }
            if(msaa) {
                scope.render_state(D3DRS_MULTISAMPLEANTIALIAS, before.antialias == 0 ? TRUE : FALSE);
            }

            const state_snapshot applied = snapshot(device);
            const HRESULT result = submit(context);
            scope.restore();
            trace_state(call.object.name, "draw-applied", applied, texture_status);
            trace_state(call.object.name, "draw-restored", snapshot(device), texture_status, result);
            return result;
        }
    }

    if(g_phase != phase::baseline && g_phase != phase::scoped) {
        return submit(context);
    }

    const auto started = clock::now();
    if(g_phase == phase::scoped && anisotropy) {
        d3d9::state_scope scope(device);
        apply_anisotropy(scope);
        const auto before = clock::now();
        const HRESULT result = submit(context);
        const auto after = clock::now();
        scope.restore();
        g_frame.draw_probe_cpu += (before - started) + (clock::now() - after);
        ++g_frame.trials;
        g_frame.failed_draws += FAILED(result);
        return result;
    }

    const auto before = clock::now();
    const HRESULT result = submit(context);
    const auto after = clock::now();
    g_frame.draw_probe_cpu += (before - started) + (clock::now() - after);
    g_frame.failed_draws += FAILED(result);
    return result;
}

void attach_targets() noexcept
{
    for(target& item : g_targets) {
        if(item.channel != nullptr) {
            continue;
        }

        A3d_ChannelGroup* const group = tw::engine::channels::find_group(item.group_name);
        if(group == nullptr || group == item.group) {
            continue;
        }
        item.group = group;

        A3d_Channel* const channel = tw::engine::channels::find_channel_at(group, item.channel_index);
        const char* const name = channel != nullptr ? tw::engine::channels::name_of(channel) : nullptr;
        if(name == nullptr || std::strcmp(name, item.name) != 0 || !tw::engine::channel_kind::is_type(channel, item.type)
            || !tw::engine::vtable::slot_is_code(channel, sizeof(void*))
            || !shim::subscribe_wrapper(channel, group, &wrap_channel, &item)) {
            log::writef(-1, "warning", "d3d-probe", "{}#{} expected {} found {}", item.group_name, item.channel_index, item.name,
                name != nullptr ? name : "<none>");
            continue;
        }

        item.channel = channel;
        item.traces = 0;
        log::writef(-1, "info", "d3d-probe", "attached {}#{} {} generation={}", item.group_name, item.channel_index,
            item.name, groups::generation_of(group));
    }
}

void on_group_unloading(A3d_ChannelGroup* group, groups::generation) noexcept
{
    for(target& item : g_targets) {
        if(item.group == group) {
            item.channel = nullptr;
            item.group = nullptr;
        }
    }
}

void begin_frame() noexcept
{
    if(!g_enabled) {
        return;
    }

    if(!groups::hooks_installed()) {
        if(!std::exchange(g_warned_missing_unload_hook, true)) {
            log::write(-1, "warning", "d3d-probe", "waiting for Quest3D group unload hooks");
        }
        return;
    }

    if(const auto revision = groups::revision(); revision != g_group_revision) {
        g_group_revision = revision;
        attach_targets();
    }

    g_frame = {};
    g_frame.started = clock::now();
    g_in_frame = true;
}

void on_present() noexcept
{
    if(g_in_frame) {
        ++g_frame.present_calls;
    }
}

void record_timing() noexcept
{
    const auto index = g_window.frames++;
    g_window.engine_ms[index] = milliseconds(clock::now() - g_frame.started).count();
    g_window.probe_ms[index] = g_frame.draw_probe_cpu.count();
    g_window.trials += g_frame.trials;
    g_window.failed_draws += g_frame.failed_draws;
    g_window.hud_calls += counts(target_id::hud).calls;
    g_window.present_calls += g_frame.present_calls;
    g_window.road_calls += counts(target_id::road).calls;
    g_window.road_draws += counts(target_id::road).draws;
    g_window.rocket_calls += counts(target_id::rocket).calls;
    g_window.rocket_draws += counts(target_id::rocket).draws;

    if(g_window.frames < k_timing_frames) {
        return;
    }

    std::ranges::sort(g_window.engine_ms);
    std::ranges::sort(g_window.probe_ms);
    constexpr std::size_t k_p50 = k_timing_frames / 2 - 1;
    constexpr std::size_t k_p95 = k_timing_frames * 95 / 100 - 1;
    log::writef(-1, "info", "d3d-probe",
        "timing={} frames={} engine_ms p50={:.3f} p95={:.3f} draw_probe_cpu_us/frame p50={:.2f} p95={:.2f} "
        "hud={} Present-channel={} road calls/draws={}/{} rocket calls/draws={}/{} scopes={} failed_draws={}",
        g_phase == phase::baseline ? "baseline" : "scoped", g_window.frames, g_window.engine_ms[k_p50], g_window.engine_ms[k_p95],
        g_window.probe_ms[k_p50] * 1000, g_window.probe_ms[k_p95] * 1000, g_window.hud_calls, g_window.present_calls,
        g_window.road_calls, g_window.road_draws,
        g_window.rocket_calls, g_window.rocket_draws, g_window.trials, g_window.failed_draws);

    g_window = {};
    g_phase = g_phase == phase::baseline ? phase::scoped : phase::finished;
}

void end_frame() noexcept
{
    if(!g_in_frame) {
        return;
    }

    g_in_frame = false;
    if(g_phase == phase::finished) {
        return;
    }

    const auto hud_calls = counts(target_id::hud).calls;
    if(hud_calls == 0) {
        if(g_frames_without_hud < 120 && ++g_frames_without_hud == 120) {
            log::writef(-1, "info", "d3d-probe", "frame={} no Do_GUI for 120 engine frames, last Present calls={}",
                frame::count(), g_frame.present_calls);
        }
        return;
    }
    g_frames_without_hud = 0;

    if(usable_device() == nullptr) {
        if(!std::exchange(g_reported_unavailable_device, true)) {
            log::writef(-1, "info", "d3d-probe", "frame={} Do_GUI={} waiting for a stable device",
                frame::count(), hud_calls);
        }
        return;
    }
    g_reported_unavailable_device = false;

    if(g_phase == phase::trace && g_trace_frames < k_trace_frames) {
        log::writef(-1, "info", "d3d-probe",
            "frame={} Do_GUI={} Present-channel={} road calls/draws={}/{} rocket calls/draws={}/{}",
            frame::count(), hud_calls, g_frame.present_calls, counts(target_id::road).calls, counts(target_id::road).draws,
            counts(target_id::rocket).calls, counts(target_id::rocket).draws);
        ++g_trace_frames;
    }

    if(g_phase == phase::trace && g_trace_frames == k_trace_frames && clock::now() >= g_marker_until) {
        g_phase = phase::baseline;
    }
    else if(g_phase == phase::baseline || g_phase == phase::scoped) {
        record_timing();
    }
}

void on_device_ready() noexcept
{
    g_device_ready = g_device != nullptr;
    g_frame.device_changed = true;
    g_caps = {};
    if(g_device_ready) {
        (void)g_device->GetDeviceCaps(&g_caps);
    }

    rearm();
    log::writef(-1, "info", "d3d-probe", "device ready={} max_aniso={} filter_caps=0x{:08X} raster_caps=0x{:08X}",
        static_cast<void*>(g_device), g_caps.MaxAnisotropy, g_caps.TextureFilterCaps, g_caps.RasterCaps);
}

void on_device_bind(IDirect3DDevice9* device, HWND) noexcept
{
    g_device = device;
    on_device_ready();
}

void before_reset() noexcept
{
    g_device_ready = false;
    g_frame.device_changed = true;
    log::writef(-1, "info", "d3d-probe", "frame={} reset begin device={}", frame::count(), static_cast<void*>(g_device));
}

void on_device_unbind() noexcept
{
    g_device = nullptr;
    g_device_ready = false;
    g_frame.device_changed = true;
}
} // namespace

namespace tw::lua::d3d
{
void initialize() noexcept
{
    if(g_enabled || !log::is_open()) {
        return;
    }

    const auto flag = tw::plugin::paths::config_file(L"lua-d3d-probe.flag");
    std::error_code error;
    if(flag.empty() || !std::filesystem::is_regular_file(flag, error)) {
        return;
    }

    g_enabled = true;
    g_group_revision.reset();
    g_frames_without_hud = 0;
    rearm();

    if(!g_registered) {
        // The frame/present/group subscriber lists are wired once during startup.
        tw::engine::control::subscribe_pre(&begin_frame);
        tw::engine::control::subscribe_post(&end_frame);
        groups::subscribe_unloading(&on_group_unloading);
        tw::framework::present_channel::subscribe(&on_present, nullptr);
        g_registered = true;
    }

    d3d9::attach_device_bind_listener(&on_device_bind, &on_device_unbind);
    d3d9::attach_device_reset_listener(&before_reset, &on_device_ready);
    d3d9::attach_draw_probe(&probe_draw);
    log::write(-1, "info", "d3d-probe", "enabled; 4294967295 denotes an unreadable state");
}

void shutdown() noexcept
{
    if(!g_enabled) {
        return;
    }

    g_enabled = false;
    g_in_frame = false;
    for(target& item : g_targets) {
        if(item.channel != nullptr) {
            shim::unsubscribe(item.channel, &item);
        }
        item.channel = nullptr;
        item.group = nullptr;
    }

    d3d9::attach_draw_probe(nullptr);
    d3d9::detach_device_reset_listener(&before_reset, &on_device_ready);
    d3d9::detach_device_bind_listener(&on_device_bind, &on_device_unbind);
    on_device_unbind();
}
} // namespace tw::lua::d3d
