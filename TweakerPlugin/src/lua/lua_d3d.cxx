#include "pch.hxx"

#include "lua/lua_d3d.hxx"

#include "engine/channel_ref.hxx"
#include "engine/channel_vtable.hxx"
#include "engine/engine_control.hxx"
#include "engine/object_data_hook.hxx"

#include "framework/channel_shim.hxx"
#include "framework/d3d9_hooks.hxx"
#include "framework/d3d9_state.hxx"

#include "lua/lua_d3d_pass.hxx"
#include "lua/lua_log.hxx"
#include "lua/lua_registry.hxx"
#include "lua/lua_sched.hxx"
#include "lua/lua_shader.hxx"
#include "lua/lua_vm.hxx"

namespace
{
namespace shim = tw::framework::channel_shim;
namespace object_data = tw::engine::object_data_hook;
namespace d3d9 = tw::framework::d3d9;
namespace d3d_pass = tw::lua::d3d_pass;
namespace groups = tw::engine::groups;
namespace log = tw::lua::log;
namespace shader = tw::lua::shader;

constexpr GUID k_object { 0x10C20C0A, 0x7A55, 0x4084, { 0x86, 0x76, 0x95, 0xE5, 0x69, 0x9B, 0xCE, 0xC2 } };
constexpr GUID k_import_object { 0x624FAFE1, 0x326D, 0x4444, { 0x87, 0x68, 0xD0, 0xD4, 0x05, 0xFE, 0x0D, 0x23 } };

constexpr DWORD k_pixel_samplers = 16;
constexpr DWORD k_render_slot = k_pixel_samplers;
constexpr std::size_t k_object_sampler_state_count = 4;
constexpr UINT k_vertex_registers = 256;
constexpr UINT k_pixel_registers = 224;

struct render_state_rule {
    DWORD state;
    DWORD first_value;
    DWORD last_value;
    int since;
};

constexpr render_state_rule k_object_render_states[] {
    { D3DRS_FILLMODE, D3DFILL_WIREFRAME, D3DFILL_SOLID, tw::lua::k_direct3d_object_api },
    { D3DRS_ALPHABLENDENABLE, FALSE, TRUE, tw::lua::k_direct3d_object_render_state_api },
    { D3DRS_SRCBLEND, D3DBLEND_ZERO, D3DBLEND_SRCALPHASAT, tw::lua::k_direct3d_object_render_state_api },
    { D3DRS_DESTBLEND, D3DBLEND_ZERO, D3DBLEND_INVDESTCOLOR, tw::lua::k_direct3d_object_render_state_api },
    { D3DRS_BLENDOP, D3DBLENDOP_ADD, D3DBLENDOP_MAX, tw::lua::k_direct3d_object_render_state_api },
    { D3DRS_ZWRITEENABLE, FALSE, TRUE, tw::lua::k_direct3d_object_render_state_api },
    { D3DRS_ZENABLE, D3DZB_FALSE, D3DZB_TRUE, tw::lua::k_direct3d_object_render_state_api },
};

template<UINT Count>
struct shader_constants {
    std::array<float, Count * 4> values;
    std::bitset<Count> written;

    void set(UINT first, std::span<const float> data) noexcept
    {
        std::ranges::copy(data, values.begin() + first * 4);
        for(UINT i = first; i < first + data.size() / 4; ++i) {
            written.set(i);
        }
    }

    // Visit contiguous runs, leaving game-owned registers between them alone.
    void visit(auto&& run) const noexcept
    {
        UINT at = 0;
        while(at < Count) {
            if(!written.test(at)) {
                ++at;
                continue;
            }
            const UINT first = at++;
            while(at < Count && written.test(at)) {
                ++at;
            }
            run(first, std::span(values).subspan(first * 4, (at - first) * 4));
        }
    }

    void merge(const shader_constants& other) noexcept
    {
        if(other.written.any()) {
            other.visit([&](UINT first, auto data) {
                set(first, data);
            });
        }
    }
};

struct shader_settings {
    shader::binding binding;
    shader_constants<k_vertex_registers> vs;
    shader_constants<k_pixel_registers> ps;

    void merge(const shader_settings& other) noexcept
    {
        if(other.binding.vertex) {
            binding.vertex = other.binding.vertex;
            vs.written.reset();
            vs.merge(other.vs);
        }
        if(other.binding.pixel) {
            binding.pixel = other.binding.pixel;
            ps.written.reset();
            ps.merge(other.ps);
        }
    }

    bool apply(d3d9::state_scope& scope, const shader_settings* overrides = nullptr) const noexcept
    {
        const auto& vertex = overrides != nullptr && overrides->binding.vertex ? *overrides : *this;
        if(vertex.binding.vertex) {
            scope.vertex_shader(vertex.binding.vertex.get());
            vertex.vs.visit([&](UINT first, auto data) {
                scope.vertex_constants(first, data);
            });
        }
        const auto& pixel = overrides != nullptr && overrides->binding.pixel ? *overrides : *this;
        if(pixel.binding.pixel) {
            scope.pixel_shader(pixel.binding.pixel.get());
            pixel.ps.visit([&](UINT first, auto data) {
                scope.pixel_constants(first, data);
            });
        }
        return scope.complete();
    }
};

struct draw_setting {
    DWORD slot;
    DWORD state;
    DWORD value;
};

struct draw_settings {
    // One entry for each supported render state or sampler/state pair.
    std::array<draw_setting, k_pixel_samplers * k_object_sampler_state_count + std::size(k_object_render_states)> entries;
    std::size_t count = 0;
    std::unique_ptr<shader_settings> shaders;

    shader_settings& shader_state() noexcept
    {
        if(shaders == nullptr) {
            shaders = std::make_unique<shader_settings>();
        }
        return *shaders;
    }

    void set(DWORD slot, DWORD state, DWORD value) noexcept
    {
        for(auto& entry : std::span(entries).first(count)) {
            if(entry.slot == slot && entry.state == state) {
                entry.value = value;
                return;
            }
        }
        entries[count++] = { slot, state, value };
    }

    void merge(draw_settings& other) noexcept
    {
        for(const auto& entry : std::span(other.entries).first(other.count)) {
            set(entry.slot, entry.state, entry.value);
        }
        if(other.shaders != nullptr) {
            if(shaders == nullptr) {
                shaders = std::move(other.shaders);
            }
            else {
                shaders->merge(*other.shaders);
            }
        }
    }

    [[nodiscard]] bool empty() const noexcept
    {
        return count == 0 && shaders == nullptr;
    }

    bool apply_states(d3d9::state_scope& scope, const draw_settings* overrides = nullptr) const noexcept
    {
        for(const auto& entry : std::span(entries).first(count)) {
            const auto matches = [&entry](const draw_setting& over) {
                return entry.slot == over.slot && entry.state == over.state;
            };
            if(overrides != nullptr && std::ranges::any_of(std::span(overrides->entries).first(overrides->count), matches)) {
                continue;
            }

            const HRESULT result = entry.slot == k_render_slot
                ? scope.render_state(static_cast<D3DRENDERSTATETYPE>(entry.state), entry.value)
                : scope.sampler_state(entry.slot, static_cast<D3DSAMPLERSTATETYPE>(entry.state), entry.value);
            if(FAILED(result)) {
                return false;
            }
        }
        return true;
    }

    bool apply(d3d9::state_scope& scope, const draw_settings* overrides) const noexcept
    {
        if(!apply_states(scope, overrides) || (overrides != nullptr && !overrides->apply_states(scope))) {
            return false;
        }

        const auto* const geometry_shaders = overrides != nullptr ? overrides->shaders.get() : nullptr;
        if(shaders != nullptr) {
            return shaders->apply(scope, geometry_shaders);
        }
        return geometry_shaders == nullptr || geometry_shaders->apply(scope);
    }
};

struct draw_subscriber {
    int id;
    std::uint64_t order;
    bool per_geometry = false;
};

struct object_binding {
    A3d_Channel* channel;
    A3d_ChannelGroup* group;
    groups::generation generation;
    std::shared_ptr<std::vector<draw_subscriber>> subscribers;
    std::size_t geometry_subscribers = 0;
};

struct object_context {
    std::shared_ptr<const std::vector<draw_subscriber>> subscribers;
    std::uint64_t epoch;
    draw_settings settings;
    bool collected = false;
    bool has_geometry_subscribers = false;
};

struct frame_context {
    IDirect3DDevice9* device;
    std::optional<d3d9::state_scope> scope;
    std::uint64_t token = 0;
    int owner = -1;
    bool diffuse = false;
    draw_settings* object_settings = nullptr;
    A3d_Channel* geometry = nullptr;
    draw_settings pending;
    shader::binding bound_shaders;
};

struct diffuse_vertex {
    float x, y, z, rhw;
    DWORD color;
};

bool g_registered = false;
bool g_initialized = false;
bool g_listening = false;
bool g_warned_missing_unload_hook = false;
bool g_warned_stream_hook = false;
std::optional<std::uint32_t> g_group_revision;
A3d_ChannelGroup* g_hud_group = nullptr;
A3d_Channel* g_hud_channel = nullptr;

IDirect3DDevice9* g_device = nullptr;
bool g_device_ready = false;
bool g_device_changed = false;
bool g_dispatched = false;
std::uint64_t g_device_epoch = 0;
std::optional<bool> g_object_device_ok;
D3DCAPS9 g_caps {};
bool g_warned_draw_state = false;

std::vector<std::unique_ptr<object_binding>> g_objects;
std::size_t g_geometry_subscriptions = 0;

thread_local bool g_in_engine_pass = false;
thread_local frame_context* g_context = nullptr;
thread_local object_context* g_object = nullptr;
thread_local d3d9::state_scope* g_object_scope = nullptr;
std::uint64_t g_last_token = 0;

// Also used when Reset interrupts a callback or the prelude dispatcher itself fails.
void close_callback(frame_context& context) noexcept
{
    if(context.token == 0) {
        return;
    }
    context.token = 0;
    context.owner = -1;
    context.diffuse = false;
    context.scope.reset();
    context.bound_shaders = {};
    context.pending.count = 0;
    context.pending.shaders.reset();
}

IDirect3DDevice9* usable_device() noexcept
{
    return g_device_ready && !g_device_changed ? g_device : nullptr;
}

auto find_object(A3d_Channel* channel) noexcept
{
    return std::ranges::find_if(g_objects, [channel](const auto& entry) {
        return entry->channel == channel;
    });
}

std::vector<draw_subscriber>& edit_subscribers(object_binding& binding)
{
    if(binding.subscribers.use_count() > 1) {
        binding.subscribers = std::make_shared<std::vector<draw_subscriber>>(*binding.subscribers);
    }
    return *binding.subscribers;
}

void wrap_object(A3d_Channel* channel, void* edx, void* user, shim::original_call_fn original) noexcept
{
    const auto* binding = static_cast<const object_binding*>(user);
    object_context context { binding->subscribers, g_device_epoch };
    context.has_geometry_subscribers = binding->geometry_subscribers != 0;
    auto* const previous = std::exchange(g_object, &context);
    original(channel, edx);
    g_object = previous;
}

void collect_draw_settings(
    const object_context& object, IDirect3DDevice9* device, draw_settings& settings, A3d_Channel* geometry) noexcept
{
    frame_context context { device };
    context.object_settings = &settings;
    context.geometry = geometry;
    g_context = &context;

    for(const auto& subscriber : *object.subscribers) {
        if(object.epoch != g_device_epoch) {
            break;
        }
        if(subscriber.per_geometry == (geometry != nullptr)) {
            tw::lua::sched::dispatch_dx_draw(subscriber.id, device);
            close_callback(context);
        }
    }

    g_context = nullptr;
}

void draw_with_settings(
    A3d_Channel* channel, void* edx, shim::original_call_fn original, IDirect3DDevice9* device,
    const object_context& object, const draw_settings* overrides) noexcept
{
    if((object.settings.empty() && (overrides == nullptr || overrides->empty())) || object.epoch != g_device_epoch) {
        original(channel, edx);
        return;
    }

    d3d9::state_scope scope(device);
    if(!object.settings.apply(scope, overrides)) {
        scope.restore();
        if(!std::exchange(g_warned_draw_state, true)) {
            log::write(-1, "warning", "tw.dx.object3d_ch:on_draw", "could not apply draw state; drawing with game settings");
        }
        original(channel, edx);
        return;
    }
    g_object_scope = &scope;
    original(channel, edx);
    g_object_scope = nullptr;
}

void draw_geometry(
    A3d_Channel* channel, void* edx, shim::original_call_fn original, object_context& object, IDirect3DDevice9* device) noexcept
{
    if(!object.collected) {
        object.collected = true;
        collect_draw_settings(object, device, object.settings, nullptr);
    }

    if(!object.has_geometry_subscribers || object.epoch != g_device_epoch) {
        draw_with_settings(channel, edx, original, device, object, nullptr);
        return;
    }

    draw_settings overrides;
    collect_draw_settings(object, device, overrides, channel);
    draw_with_settings(channel, edx, original, device, object, &overrides);
}

void wrap_stream(A3d_Channel* channel, void* edx, shim::original_call_fn original) noexcept
{
    // Both regular ObjectData and verified derived channels reach this method through slot 22.
    // The per-instance CallChannel wrapper supplies the object only during its original call.
    auto* const object = g_object;
    if(object == nullptr || !g_in_engine_pass || object->epoch != g_device_epoch || g_context != nullptr || g_object_scope != nullptr) {
        original(channel, edx);
        return;
    }

    IDirect3DDevice9* const device = usable_device();
    if(device != nullptr) {
        if(!g_object_device_ok) {
            g_object_device_ok = device->TestCooperativeLevel() == D3D_OK;
        }
        if(*g_object_device_ok) {
            draw_geometry(channel, edx, original, *object, device);
            return;
        }
    }
    original(channel, edx);
}

void use_diffuse(d3d9::state_scope& scope) noexcept
{
    scope.vertex_shader(nullptr);
    scope.pixel_shader(nullptr);
    scope.fvf(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    scope.stage_state(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    scope.stage_state(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    scope.stage_state(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    scope.stage_state(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
    scope.stage_state(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
}

HRESULT draw_up(IDirect3DDevice9* device, D3DPRIMITIVETYPE primitive, UINT count, const void* vertices) noexcept
{
    // DrawPrimitiveUP clears stream 0. Preserve it even if the scope never sets a stream.
    IDirect3DVertexBuffer9* stream = nullptr;
    UINT offset = 0;
    UINT stride = 0;
    const HRESULT saved = device->GetStreamSource(0, &stream, &offset, &stride);
    if(FAILED(saved)) {
        return saved;
    }

    const HRESULT drawn = device->DrawPrimitiveUP(primitive, count, vertices, sizeof(diffuse_vertex));
    if(stream == nullptr) {
        return drawn;
    }

    const HRESULT restored = device->SetStreamSource(0, stream, offset, stride);
    stream->Release();
    return FAILED(drawn) ? drawn : restored;
}

void dispatch_frame() noexcept
{
    if(!g_listening || !g_in_engine_pass || g_context != nullptr || g_dispatched) {
        return;
    }

    IDirect3DDevice9* const device = usable_device();
    if(device == nullptr || device->TestCooperativeLevel() != D3D_OK) {
        return;
    }

    frame_context context { device };
    g_context = &context;
    g_dispatched = tw::lua::sched::dispatch_dx_frame(device);
    close_callback(context);
    g_context = nullptr;
}

void wrap_hud(A3d_Channel* channel, void* edx, void*, shim::original_call_fn original) noexcept
{
    dispatch_frame();
    original(channel, edx);
}

void attach_hud() noexcept
{
    constexpr auto group_name = "XX_StartHere";
    constexpr int channel_index = 2;
    constexpr auto channel_name = "Do_GUI";

    A3d_ChannelGroup* const group = tw::engine::channels::find_group(group_name);
    if(group == nullptr || group == g_hud_group) {
        return;
    }
    g_hud_group = group;

    A3d_Channel* const channel = tw::engine::channels::find_channel_at(group, channel_index);
    const char* const name = channel != nullptr ? tw::engine::channels::name_of(channel) : nullptr;
    if(name == nullptr || std::strcmp(name, channel_name) != 0
        || !tw::engine::channel_kind::is_type(channel, tw::engine::channel_kind::k_channel_caller)
        || !tw::engine::vtable::slot_is_code(channel, sizeof(void*))
        || !shim::subscribe_wrapper(channel, group, &wrap_hud, &g_hud_channel)) {
        log::writef(-1, "warning", "tw.dx.on_frame", "cannot hook {}#{} ({})", group_name, channel_index, channel_name);
        return;
    }

    g_hud_channel = channel;
}

void detach_hud() noexcept
{
    if(g_hud_channel != nullptr) {
        shim::unsubscribe(g_hud_channel, &g_hud_channel);
    }
    g_hud_channel = nullptr;
    g_hud_group = nullptr;
    g_group_revision.reset();
}

void on_group_unloading(A3d_ChannelGroup* group, groups::generation generation) noexcept
{
    d3d_pass::forget_group(group);
    if(g_hud_group == group) {
        // The group teardown already removed the shim.
        g_hud_channel = nullptr;
        g_hud_group = nullptr;
    }
    // The groups hook already retired the channel shims, including in-flight wrappers.
    std::erase_if(g_objects, [group, generation](const auto& binding) {
        if(binding->group != group || binding->generation != generation) {
            return false;
        }

        g_geometry_subscriptions -= binding->geometry_subscribers;
        return true;
    });
    if(g_objects.empty()) {
        object_data::request(nullptr);
    }
}

void begin_frame() noexcept
{
    if(!g_initialized) {
        return;
    }

    shader::purge_discarded();
    if(object_data::retrying_attach()) {
        if(!std::exchange(g_warned_stream_hook, true)) {
            log::write(-1, "warning", "tw.dx.object3d_ch:on_draw", "waiting for Quest3D's StreamVertexData hook");
        }
    }
    else {
        g_warned_stream_hook = false;
    }
    if(!g_listening) {
        detach_hud();
    }
    if(g_geometry_subscriptions == 0) {
        d3d_pass::refresh(false);
    }
    if(!g_listening && g_objects.empty()) {
        return;
    }

    if(!groups::hooks_installed()) {
        if(!std::exchange(g_warned_missing_unload_hook, true)) {
            log::write(-1, "warning", "tw.dx.on_frame", "waiting for Quest3D group unload hooks");
        }
        return;
    }

    if(const auto revision = groups::revision(); g_listening && revision != g_group_revision) {
        g_group_revision = revision;
        if(g_hud_channel == nullptr) {
            attach_hud();
        }
    }
    if(g_geometry_subscriptions != 0) {
        d3d_pass::refresh(true);
    }

    g_device_changed = false;
    g_dispatched = false;
    g_object_device_ok.reset();
    g_in_engine_pass = true;
}

void end_frame() noexcept
{
    g_in_engine_pass = false;
}

void on_device_ready() noexcept
{
    g_device_ready = g_device != nullptr;
    g_device_changed = true;
    ++g_device_epoch;
    g_warned_draw_state = false;
    g_caps = {};
    if(g_device_ready) {
        g_device->GetDeviceCaps(&g_caps);
    }
}

void on_device_bind(IDirect3DDevice9* device, HWND) noexcept
{
    g_device = device;
    on_device_ready();
}

void after_reset() noexcept
{
    shader::device_reset();
    on_device_ready();
}

void before_reset() noexcept
{
    tw::lua::api::tw_dx_end();
    if(g_object_scope != nullptr) {
        g_object_scope->restore();
    }
    g_device_ready = false;
    g_device_changed = true;
    ++g_device_epoch;
}

void on_device_unbind() noexcept
{
    before_reset();
    shader::unbind_device();
    g_device = nullptr;
}
} // namespace

namespace tw::lua::d3d
{
void initialize() noexcept
{
    if(g_initialized) {
        return;
    }

    g_initialized = true;
    g_warned_missing_unload_hook = false;

    if(!g_registered) {
        tw::engine::control::subscribe_pre(&begin_frame);
        tw::engine::control::subscribe_post(&end_frame);
        groups::subscribe_unloading(&on_group_unloading);
        g_registered = true;
    }

    d3d9::attach_device_bind_listener(&on_device_bind, &on_device_unbind);
    d3d9::attach_device_reset_listener(&before_reset, &after_reset);
}

void shutdown() noexcept
{
    if(!g_initialized) {
        return;
    }

    g_listening = false;
    g_initialized = false;
    g_in_engine_pass = false;
    detach_hud();
    d3d_pass::clear();
    for(const auto& object : g_objects) {
        shim::unsubscribe(object->channel, object.get());
    }
    g_objects.clear();
    g_geometry_subscriptions = 0;
    object_data::request(nullptr);

    d3d9::detach_device_reset_listener(&before_reset, &after_reset);
    d3d9::detach_device_bind_listener(&on_device_bind, &on_device_unbind);
    on_device_unbind();
    shader::clear();
}

bool dispatching() noexcept
{
    return g_context != nullptr;
}

bool is_object(A3d_Channel* channel, int api_version) noexcept
{
    return tw::engine::channels::is_concrete(channel)
        // ImportObject's CallChannel also hands its normal surfaces to Surface::Draw*.
        && (tw::engine::channel_kind::is_type(channel, k_object)
            || (api_version >= k_direct3d_import_object_api && tw::engine::channel_kind::is_type(channel, k_import_object)))
        && tw::engine::vtable::slot_is_code(channel, sizeof(void*));
}

bool subscribe_draw(A3d_Channel* channel, A3d_ChannelGroup* group, int id, std::uint64_t order, bool per_geometry) noexcept
{
    const auto generation = groups::generation_of(group);
    auto at = find_object(channel);
    if(at != g_objects.end() && ((*at)->group != group || (*at)->generation != generation)) {
        shim::unsubscribe(channel, at->get());
        g_geometry_subscriptions -= (*at)->geometry_subscribers;
        g_objects.erase(at);
        if(g_objects.empty()) {
            object_data::request(nullptr);
        }
        at = g_objects.end();
    }
    if(at == g_objects.end()) {
        auto binding = std::make_unique<object_binding>(channel, group, generation, std::make_shared<std::vector<draw_subscriber>>());
        if(!shim::subscribe_wrapper(channel, group, &wrap_object, binding.get())) {
            return false;
        }
        at = g_objects.insert(g_objects.end(), std::move(binding));
        object_data::request(&wrap_stream);
    }
    auto& subscribers = edit_subscribers(**at);
    subscribers.insert(std::ranges::upper_bound(subscribers, order, {}, &draw_subscriber::order), { id, order, per_geometry });
    if(per_geometry) {
        ++(*at)->geometry_subscribers;
        ++g_geometry_subscriptions;
    }
    return true;
}

void unsubscribe_draw(A3d_Channel* channel, int id) noexcept
{
    const auto at = find_object(channel);
    if(at == g_objects.end()) {
        return;
    }
    auto& subscribers = edit_subscribers(**at);
    const auto subscriber = std::ranges::find(subscribers, id, &draw_subscriber::id);
    if(subscriber == subscribers.end()) {
        return;
    }
    if(subscriber->per_geometry) {
        --(*at)->geometry_subscribers;
        --g_geometry_subscriptions;
    }
    subscribers.erase(subscriber);
    if(subscribers.empty()) {
        shim::unsubscribe(channel, at->get());
        g_objects.erase(at);
        if(g_objects.empty()) {
            object_data::request(nullptr);
        }
    }
}

void reorder_draw(A3d_Channel* channel, int id, std::uint64_t order) noexcept
{
    if(const auto at = find_object(channel); at != g_objects.end()) {
        auto& subscribers = edit_subscribers(**at);
        if(const auto item = std::ranges::find(subscribers, id, &draw_subscriber::id); item != subscribers.end()) {
            item->order = order;
            std::ranges::sort(subscribers, {}, &draw_subscriber::order);
        }
    }
}
} // namespace tw::lua::d3d

namespace
{
bool valid_token(std::uint64_t token) noexcept
{
    return g_context != nullptr && token != 0 && token == g_context->token && usable_device() == g_context->device
        && tw::lua::sched::current_owner() == g_context->owner;
}

d3d9::state_scope* scope_for(std::uint64_t token) noexcept
{
    return valid_token(token) && g_context->scope ? &*g_context->scope : nullptr;
}

HRESULT queue_sampler(DWORD sampler, DWORD state, DWORD value) noexcept
{
    if(state == D3DSAMP_MAXANISOTROPY) {
        if(value == 0 || value > g_caps.MaxAnisotropy) {
            return E_INVALIDARG;
        }
    }
    else if(state == D3DSAMP_MINFILTER || state == D3DSAMP_MAGFILTER) {
        if(value < D3DTEXF_POINT || value > D3DTEXF_ANISOTROPIC) {
            return E_INVALIDARG;
        }
        if(value == D3DTEXF_ANISOTROPIC) {
            const DWORD needed = state == D3DSAMP_MINFILTER ? D3DPTFILTERCAPS_MINFANISOTROPIC : D3DPTFILTERCAPS_MAGFANISOTROPIC;
            if((g_caps.TextureFilterCaps & needed) == 0) {
                return D3DERR_NOTAVAILABLE;
            }
        }
    }
    else if(state == D3DSAMP_MIPFILTER) {
        if(value > D3DTEXF_LINEAR) {
            return E_INVALIDARG;
        }
    }
    else {
        return E_NOTIMPL;
    }

    g_context->pending.set(sampler, static_cast<D3DSAMPLERSTATETYPE>(state), value);
    return D3D_OK;
}

HRESULT queue_render_state(DWORD state, DWORD value) noexcept
{
    const auto* const rule = std::ranges::find(k_object_render_states, state, &render_state_rule::state);
    if(rule == std::end(k_object_render_states) || tw::lua::registry::find(g_context->owner)->api < rule->since) {
        return E_NOTIMPL;
    }
    if(value < rule->first_value || value > rule->last_value) {
        return E_INVALIDARG;
    }
    if(state == D3DRS_BLENDOP && value != D3DBLENDOP_ADD && (g_caps.PrimitiveMiscCaps & D3DPMISCCAPS_BLENDOP) == 0) {
        return D3DERR_NOTAVAILABLE;
    }

    g_context->pending.set(k_render_slot, state, value);
    return D3D_OK;
}
} // namespace

namespace tw::lua::api
{
int tw_dx_access(int owner) noexcept
{
    if(owner < 0 || (owner != vm::loading_owner() && owner != sched::current_owner())) {
        return 0;
    }

    const script* const entry = registry::find(owner);
    return entry != nullptr && entry->enabled && entry->api >= k_direct3d_frame_api
        && entry->requires_direct3d();
}

int tw_dx_object_access(int owner) noexcept
{
    return tw_dx_access(owner) && registry::find(owner)->api >= k_direct3d_object_api;
}

int tw_dx_geometry_access(int owner) noexcept
{
    return tw_dx_object_access(owner) && registry::find(owner)->api >= k_direct3d_geometry_api;
}

void tw_dx_listening(int listening) noexcept
{
    g_listening = listening != 0;
}

std::uint64_t tw_dx_begin() noexcept
{
    const int owner = sched::current_owner();
    if(g_context == nullptr || g_context->token != 0 || usable_device() != g_context->device || !tw_dx_access(owner)) {
        return 0;
    }

    if(g_context->object_settings == nullptr) {
        g_context->scope.emplace(g_context->device);
    }
    g_context->owner = owner;
    g_context->token = ++g_last_token;
    return g_context->token;
}

void tw_dx_end() noexcept
{
    if(g_context != nullptr) {
        close_callback(*g_context);
    }
}

void tw_dx_finish_draw(int keep) noexcept
{
    if(keep && g_context != nullptr && g_context->object_settings != nullptr
        && g_context->token != 0 && usable_device() == g_context->device) {
        g_context->object_settings->merge(g_context->pending);
    }
}

int tw_dx_render_pass(std::uint64_t token) noexcept
{
    if(!valid_token(token) || g_context->geometry == nullptr) {
        return -1;
    }
    return static_cast<int>(d3d_pass::current());
}

const char* tw_dx_geometry(std::uint64_t token, int* index) noexcept
{
    if(!valid_token(token) || g_context->geometry == nullptr || index == nullptr) {
        return nullptr;
    }
    return tw::engine::channels::address_of(g_context->geometry, *index);
}

HRESULT tw_dx_texture_stage(std::uint64_t token, DWORD stage, DWORD* values) noexcept
{
    if(!valid_token(token) || g_context->geometry == nullptr) {
        return E_HANDLE;
    }
    if(stage >= 8 || values == nullptr) {
        return E_INVALIDARG;
    }

    auto* const device = g_context->device;
    constexpr D3DTEXTURESTAGESTATETYPE fields[] {
        D3DTSS_COLOROP, D3DTSS_COLORARG1, D3DTSS_COLORARG2, D3DTSS_ALPHAOP,
    };
    for(std::size_t i = 0; i < std::size(fields); ++i) {
        const HRESULT result = device->GetTextureStageState(stage, fields[i], &values[i]);
        if(FAILED(result)) {
            return result;
        }
    }

    IDirect3DBaseTexture9* texture = nullptr;
    const HRESULT result = device->GetTexture(stage, &texture);
    values[std::size(fields)] = texture != nullptr;
    if(texture != nullptr) {
        texture->Release();
    }
    return result;
}

HRESULT tw_dx_render_state(std::uint64_t token, DWORD state, DWORD value) noexcept
{
    if(!valid_token(token)) {
        return E_HANDLE;
    }
    if(g_context->object_settings != nullptr) {
        return queue_render_state(state, value);
    }
    if(state > D3DRS_BLENDOPALPHA) {
        return E_INVALIDARG;
    }

    return g_context->scope->render_state(static_cast<D3DRENDERSTATETYPE>(state), value);
}

HRESULT tw_dx_sampler_state(std::uint64_t token, DWORD sampler, DWORD state, DWORD value) noexcept
{
    if(!valid_token(token)) {
        return E_HANDLE;
    }
    if(sampler >= k_pixel_samplers || state > D3DSAMP_DMAPOFFSET) {
        return E_INVALIDARG;
    }

    if(g_context->object_settings != nullptr) {
        return queue_sampler(sampler, state, value);
    }
    return g_context->scope->sampler_state(sampler, static_cast<D3DSAMPLERSTATETYPE>(state), value);
}

DWORD tw_dx_max_anisotropy(std::uint64_t token) noexcept
{
    if(!valid_token(token)) {
        return 0;
    }
    return (g_caps.TextureFilterCaps & D3DPTFILTERCAPS_MINFANISOTROPIC) != 0 ? std::max<DWORD>(1, g_caps.MaxAnisotropy) : 1;
}

HRESULT tw_dx_shader(std::uint64_t token, int id) noexcept
{
    if(!valid_token(token)) {
        return E_HANDLE;
    }
    shader::binding binding;
    const HRESULT result = shader::prepare(g_context->owner, id, g_context->device, binding);
    if(FAILED(result)) {
        return result;
    }

    if(g_context->object_settings != nullptr) {
        auto& pending = g_context->pending.shader_state().binding;
        if(binding.vertex) {
            pending.vertex = std::move(binding.vertex);
        }
        else {
            pending.pixel = std::move(binding.pixel);
        }
        return D3D_OK;
    }

    auto& scope = *g_context->scope;
    if(binding.vertex) {
        scope.vertex_shader(binding.vertex.get());
        g_context->bound_shaders.vertex = std::move(binding.vertex);
    }
    else {
        scope.pixel_shader(binding.pixel.get());
        g_context->bound_shaders.pixel = std::move(binding.pixel);
    }
    return scope.complete() ? D3D_OK : E_FAIL;
}

HRESULT tw_dx_shader_constants(std::uint64_t token, int vertex, UINT first, const float* values, UINT count) noexcept
{
    if(!valid_token(token) || registry::find(g_context->owner)->api < k_direct3d_shader_api) {
        return E_HANDLE;
    }

    const UINT pixel_limit = D3DSHADER_VERSION_MAJOR(g_caps.PixelShaderVersion) >= 3 ? k_pixel_registers
        : D3DSHADER_VERSION_MAJOR(g_caps.PixelShaderVersion) >= 2 ? 32u : 0u;
    const UINT limit = vertex != 0 ? std::min<UINT>(g_caps.MaxVertexShaderConst, k_vertex_registers) : pixel_limit;
    if(values == nullptr || count == 0 || first >= limit || count > limit - first) {
        return E_INVALIDARG;
    }

    const std::span<const float> data { values, count * 4 };
    if(g_context->object_settings != nullptr) {
        auto& pending = g_context->pending.shader_state();
        if(vertex != 0) {
            pending.vs.set(first, data);
        }
        else {
            pending.ps.set(first, data);
        }
        return D3D_OK;
    }

    auto& scope = *g_context->scope;
    if(vertex != 0) {
        scope.vertex_constants(first, data);
    }
    else {
        scope.pixel_constants(first, data);
    }
    return scope.complete() ? D3D_OK : E_FAIL;
}

HRESULT tw_dx_diffuse(std::uint64_t token) noexcept
{
    if(valid_token(token) && g_context->object_settings != nullptr) {
        return E_NOTIMPL;
    }
    auto* const scope = scope_for(token);
    if(scope == nullptr) {
        return E_HANDLE;
    }

    use_diffuse(*scope);
    g_context->diffuse = scope->complete();
    return g_context->diffuse ? D3D_OK : E_FAIL;
}

HRESULT tw_dx_draw_up(std::uint64_t token, DWORD primitive, UINT count, const void* vertices) noexcept
{
    if(valid_token(token) && g_context->object_settings != nullptr) {
        return E_NOTIMPL;
    }
    auto* const scope = scope_for(token);
    if(scope == nullptr) {
        return E_HANDLE;
    }
    if(!scope->complete() || !g_context->diffuse || vertices == nullptr || count == 0
        || primitive < D3DPT_POINTLIST || primitive > D3DPT_TRIANGLEFAN) {
        return D3DERR_INVALIDCALL;
    }

    return draw_up(g_context->device, static_cast<D3DPRIMITIVETYPE>(primitive), count, vertices);
}
} // namespace tw::lua::api
