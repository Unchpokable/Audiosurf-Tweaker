#include "pch.hxx"

#include "lua/lua_d3d.hxx"

#include "engine/channel_ref.hxx"
#include "engine/channel_vtable.hxx"
#include "engine/engine_control.hxx"
#include "engine/engine_frame.hxx"
#include "engine/object_data_hook.hxx"

#include "framework/channel_shim.hxx"
#include "framework/d3d9_hooks.hxx"
#include "framework/d3d9_state.hxx"

#include "lua/lua_d3d_bake.hxx"
#include "lua/lua_d3d_pass.hxx"
#include "lua/lua_d3d_target.hxx"
#include "lua/lua_log.hxx"
#include "lua/lua_registry.hxx"
#include "lua/lua_sched.hxx"
#include "lua/lua_shader.hxx"
#include "lua/lua_vm.hxx"

#include <numeric>

namespace
{
namespace shim = tw::framework::channel_shim;
namespace object_data = tw::engine::object_data_hook;
namespace d3d9 = tw::framework::d3d9;
namespace d3d_pass = tw::lua::d3d_pass;
namespace targets = tw::lua::d3d_target;
namespace groups = tw::engine::groups;
namespace log = tw::lua::log;
namespace shader = tw::lua::shader;
using tw::lua::d3d::draw_callback;
using tw::lua::d3d::profile_operation;

// Scope timers are armed only during detailed recording. Once armed they report the
// elapsed render-thread time, including time spent inside a D3D9 call.
class profile_scope {
public:
    explicit profile_scope(profile_operation operation, bool selected = true) noexcept;
    ~profile_scope() noexcept;
    profile_scope(const profile_scope&) = delete;
    profile_scope& operator=(const profile_scope&) = delete;

    void finish() noexcept;

private:
    profile_operation m_operation;
    decltype(tw::lua::d3d::profile_observer::finished) m_finished;
    LARGE_INTEGER m_begin;
};

constexpr GUID k_object { 0x10C20C0A, 0x7A55, 0x4084, { 0x86, 0x76, 0x95, 0xE5, 0x69, 0x9B, 0xCE, 0xC2 } };
constexpr GUID k_import_object { 0x624FAFE1, 0x326D, 0x4444, { 0x87, 0x68, 0xD0, 0xD4, 0x05, 0xFE, 0x0D, 0x23 } };

constexpr DWORD k_pixel_samplers = 16;
constexpr DWORD k_render_slot = k_pixel_samplers;
constexpr std::size_t k_object_sampler_state_count = 4;
constexpr UINT k_vertex_registers = 256;
constexpr UINT k_pixel_registers = 224;
constexpr D3DTRANSFORMSTATETYPE k_scene_transforms[] { D3DTS_WORLD, D3DTS_VIEW, D3DTS_PROJECTION };
constexpr UINT k_scene_transform_registers = static_cast<UINT>(std::size(k_scene_transforms) * 4);
constexpr int k_matrix_values = 16;
constexpr UINT k_max_effect_vertices = 3072;
constexpr std::size_t k_max_postprocess_draws = 256;
constexpr std::size_t k_no_postprocess_draw = k_max_postprocess_draws;
constexpr DWORD k_effect_fvf = D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_TEX1;
constexpr DWORD k_player_tex3_fvf = D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_TEX3;

constexpr UINT k_max_instances = 256;
constexpr UINT k_instance_first_texcoord = 3;
constexpr UINT k_instance_field_count = 5;
constexpr UINT k_instance_field_components = 4;
constexpr UINT k_max_instance_values = k_max_instances * k_instance_field_count * k_instance_field_components;
constexpr std::size_t k_instance_declaration_cache_size = 8;
// Both supported FVF layouts begin with position, normal and the first UV set.
constexpr D3DVERTEXELEMENT9 k_instance_mesh_elements[] {
    { 0, 0, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
    { 0, 12, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_NORMAL, 0 },
    { 0, 24, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
};
constexpr D3DVERTEXELEMENT9 k_instance_part_position { 0, 32, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 1 };
constexpr BYTE k_instance_element_types[] {
    D3DDECLTYPE_UNUSED, D3DDECLTYPE_FLOAT1, D3DDECLTYPE_FLOAT2, D3DDECLTYPE_FLOAT3, D3DDECLTYPE_FLOAT4,
};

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

struct geometry_material {
    shader_settings shaders;
    int transform_first;
};

struct draw_setting {
    DWORD slot;
    DWORD state;
    DWORD value;
};

struct mask_request {
    int owner;
    int target;
    bool scene_depth;
};

struct mask_requests {
    std::array<mask_request, 4> requests {};
    std::size_t count = 0;

    [[nodiscard]] std::span<const mask_request> active() const noexcept
    {
        return std::span(requests).first(count);
    }

    bool set(mask_request request) noexcept
    {
        auto items = std::span(requests).first(count);
        if(const auto old = std::ranges::find(items, request.target, &mask_request::target); old != items.end()) {
            *old = request;
            return true;
        }
        if(count == requests.size()) {
            return false;
        }
        requests[count++] = request;
        return true;
    }
};

enum class mesh_capture { none, overlay, replace };

struct registry_ref {
    int value;

    explicit registry_ref(int ref) noexcept : value(ref) {}
    registry_ref(registry_ref&& other) noexcept : value(std::exchange(other.value, LUA_NOREF)) {}
    registry_ref& operator=(registry_ref&& other) noexcept
    {
        std::swap(value, other.value);
        return *this;
    }
    ~registry_ref()
    {
        if(value >= 0) {
            if(auto* const lua = tw::lua::vm::state(); lua != nullptr) {
                luaL_unref(lua, LUA_REGISTRYINDEX, value);
            }
        }
    }
};

struct postprocess_request {
    int owner = -1;
    mesh_capture capture = mesh_capture::none;
    std::optional<registry_ref> data;
};

using postprocess_requests = std::vector<postprocess_request>;

struct draw_settings {
    // One entry for each supported render state or sampler/state pair.
    std::array<draw_setting, k_pixel_samplers * k_object_sampler_state_count + std::size(k_object_render_states)> entries;
    std::size_t count = 0;
    std::unique_ptr<shader_settings> shaders;
    std::unique_ptr<geometry_material> material;
    mask_requests masks;
    std::shared_ptr<postprocess_requests> postprocess;
    A3d_Channel* postprocess_geometry = nullptr;
    d3d_pass::route_id postprocess_route = d3d_pass::k_no_route;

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
        if(other.material != nullptr) {
            material = std::move(other.material);
        }
        for(const auto& mask : other.masks.active()) {
            masks.set(mask);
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
    draw_callback kind = draw_callback::object;
    int owner = -1;
};

struct object_binding {
    A3d_Channel* channel;
    A3d_ChannelGroup* group;
    groups::generation generation;
    std::shared_ptr<std::vector<draw_subscriber>> subscribers;
    std::size_t geometry_subscribers = 0;
    std::size_t postprocess_subscribers = 0;
};

struct object_context {
    std::shared_ptr<const std::vector<draw_subscriber>> subscribers;
    std::uint64_t epoch;
    draw_settings settings;
    bool collected = false;
    bool has_geometry_subscribers = false;
    bool has_postprocess_subscribers = false;
    A3d_Channel* channel = nullptr;
};

struct release_resource {
    void operator()(IUnknown* resource) const noexcept { resource->Release(); }
};

struct postprocess_targets {
    std::unique_ptr<IDirect3DSurface9, release_resource> color;
    std::unique_ptr<IDirect3DSurface9, release_resource> depth;
    D3DVIEWPORT9 viewport {};
};

struct captured_mesh {
    std::unique_ptr<IDirect3DVertexBuffer9, release_resource> vertices;
    std::unique_ptr<IDirect3DIndexBuffer9, release_resource> indices;
    d3d9::indexed_draw draw {};
    d3d_pass::mesh_capture_policy policy = d3d_pass::mesh_capture_policy::none;
    DWORD fvf = 0;
    UINT offset = 0;
    UINT stride = 0;
};

using instance_layout = std::array<UINT, k_instance_field_count>;

struct instance_declaration {
    std::unique_ptr<IDirect3DVertexDeclaration9, release_resource> binding;
    instance_layout layout {};
    bool owned_mesh = false;
};

struct instance_stream {
    std::unique_ptr<IDirect3DVertexBuffer9, release_resource> buffer;
    std::array<instance_declaration, k_instance_declaration_cache_size> declarations;
    std::array<float, k_max_instance_values> values;
    std::size_t uploaded_values = 0;
    std::size_t next_declaration = 0;
};

struct postprocess_draw {
    std::shared_ptr<const std::vector<draw_subscriber>> subscribers;
    std::shared_ptr<postprocess_requests> requests;
    captured_mesh mesh;
    std::array<float, k_scene_transform_registers * 4> transforms;
    std::array<char, MAX_PATH> group;
    int geometry_index;
    int replaced_by = -1;
    bool replacement_drawn = false;
    std::size_t next = k_no_postprocess_draw;
};

struct postprocess_queue {
    postprocess_targets targets;
    std::optional<std::uint32_t> last_destination;
    std::size_t first = k_no_postprocess_draw;
    std::size_t last = k_no_postprocess_draw;
};

struct frame_context {
    IDirect3DDevice9* device;
    std::optional<d3d9::state_scope> scope;
    std::uint64_t token = 0;
    int owner = -1;
    bool diffuse = false;
    draw_settings* object_settings = nullptr;
    A3d_Channel* geometry = nullptr;
    postprocess_draw* postprocess = nullptr;
    draw_settings pending;
    postprocess_request pending_postprocess;
    shader::binding bound_shaders;
    std::array<int, k_pixel_samplers> sampled_targets {};
};

struct target_pass {
    d3d9::state_scope scope;
    shader::binding bound_shaders;
    int id;
    bool saved_diffuse;

    target_pass(IDirect3DDevice9* device, int id, bool diffuse) noexcept
        : scope(device)
        , id(id)
        , saved_diffuse(diffuse)
    {
    }
};

struct effect_vertex {
    float x, y, z;
    float nx, ny, nz;
    float u, v;
};

struct diffuse_vertex {
    float x, y, z, rhw;
    DWORD color;
};

struct fullscreen_vertex {
    float x, y, z, rhw, u, v;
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
bool g_warned_material = false;

instance_stream g_instance_stream;

std::vector<std::unique_ptr<object_binding>> g_objects;
std::size_t g_geometry_subscriptions = 0;
std::size_t g_postprocess_subscriptions = 0;
// Route queues link into one bounded pool. Individual worlds release their queues within the frame.
std::array<postprocess_draw, k_max_postprocess_draws> g_postprocess_draws;
std::size_t g_postprocess_count = 0;
std::vector<postprocess_queue> g_postprocess_queues;
bool g_warned_postprocess_limit = false;
bool g_warned_postprocess_target = false;
bool g_warned_undrawn_replacement = false;

thread_local bool g_in_engine_pass = false;
thread_local frame_context* g_context = nullptr;
tw::lua::d3d::profile_observer g_profile_observer;
thread_local object_context* g_object = nullptr;
thread_local d3d9::state_scope* g_object_scope = nullptr;
thread_local d3d9::state_scope* g_material_scope = nullptr;
thread_local const draw_settings* g_indexed_settings = nullptr;
std::optional<target_pass> g_target_pass;
std::uint64_t g_last_token = 0;

profile_scope::profile_scope(profile_operation operation, bool selected) noexcept
    : m_operation(operation)
    , m_finished(selected ? g_profile_observer.finished : nullptr)
{
    if(m_finished != nullptr) {
        ::QueryPerformanceCounter(&m_begin);
    }
}

profile_scope::~profile_scope() noexcept
{
    finish();
}

void profile_scope::finish() noexcept
{
    if(const auto finished = std::exchange(m_finished, nullptr); finished != nullptr) {
        LARGE_INTEGER end;
        ::QueryPerformanceCounter(&end);
        finished(m_operation, end.QuadPart - m_begin.QuadPart);
    }
}

bool profile_postprocess_callback() noexcept
{
    return g_profile_observer.finished != nullptr && g_context != nullptr && g_context->postprocess != nullptr
        && g_context->owner == g_profile_observer.owner;
}

void close_target_pass(frame_context& context) noexcept
{
    if(g_target_pass) {
        context.diffuse = g_target_pass->saved_diffuse;
        g_target_pass.reset();
    }
}

// Also used when Reset interrupts a callback or the prelude dispatcher itself fails.
void close_callback(frame_context& context) noexcept
{
    if(context.token == 0) {
        return;
    }
    close_target_pass(context);
    context.token = 0;
    context.owner = -1;
    context.diffuse = false;
    context.scope.reset();
    context.bound_shaders = {};
    context.sampled_targets.fill(0);
    context.pending.count = 0;
    context.pending.shaders.reset();
    context.pending.material.reset();
    context.pending.masks.count = 0;
    context.pending_postprocess = {};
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
    context.has_postprocess_subscribers = binding->postprocess_subscribers != 0;
    context.channel = channel;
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

    const auto kind = geometry != nullptr ? draw_callback::geometry : draw_callback::object;
    for(const auto& subscriber : *object.subscribers) {
        if(object.epoch != g_device_epoch) {
            break;
        }
        if(subscriber.kind == kind) {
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

bool read_scene_transforms(IDirect3DDevice9* device, std::span<float, k_scene_transform_registers * 4> values) noexcept
{
    for(std::size_t i = 0; i < std::size(k_scene_transforms); ++i) {
        D3DMATRIX transform {};
        if(FAILED(device->GetTransform(k_scene_transforms[i], &transform))) {
            return false;
        }
        static_assert(sizeof(transform) == sizeof(float) * k_matrix_values);
        std::memcpy(values.data() + i * k_matrix_values, &transform, sizeof(transform));
    }
    return std::ranges::all_of(values, [](float value) { return std::isfinite(value); });
}

void clear_postprocess_queue(postprocess_queue& queue) noexcept
{
    const profile_scope timing(profile_operation::queue_cleanup, queue.first != k_no_postprocess_draw);
    for(auto index = queue.first; index != k_no_postprocess_draw; index = g_postprocess_draws[index].next) {
        auto& draw = g_postprocess_draws[index];
        if(draw.replaced_by >= 0 && !draw.replacement_drawn) {
            queue.last_destination.reset();
            if(!std::exchange(g_warned_undrawn_replacement, true)) {
                log::write(draw.replaced_by, "warning", "tw.dx.StateStack:capture_mesh", "accepted replacement had no successful late draw");
            }
        }

        draw.subscribers.reset();
        draw.requests.reset();
        draw.mesh = {};
    }

    queue.targets = {};
    queue.first = queue.last = k_no_postprocess_draw;
}

void clear_postprocess_queues() noexcept
{
    for(auto& queue : g_postprocess_queues) {
        clear_postprocess_queue(queue);
    }
}

void clear_postprocess() noexcept
{
    clear_postprocess_queues();
    g_postprocess_count = 0;
}

void finish_postprocess_world() noexcept
{
    if(g_in_engine_pass) {
        clear_postprocess_queues();
    }
}

bool read_postprocess_targets(IDirect3DDevice9* device, postprocess_targets& targets) noexcept
{
    IDirect3DSurface9* color = nullptr;
    IDirect3DSurface9* depth = nullptr;
    const HRESULT color_result = device->GetRenderTarget(0, &color);
    const HRESULT depth_result = device->GetDepthStencilSurface(&depth);
    targets.color.reset(color);
    targets.depth.reset(depth);
    return SUCCEEDED(color_result) && SUCCEEDED(depth_result) && color != nullptr && depth != nullptr
        && SUCCEEDED(device->GetViewport(&targets.viewport));
}

bool matches_postprocess_targets(const postprocess_targets& expected, const postprocess_targets& actual) noexcept
{
    const auto& viewport = expected.viewport;
    const auto& candidate = actual.viewport;
    return actual.color == expected.color && actual.depth == expected.depth
        && candidate.X == viewport.X && candidate.Y == viewport.Y && candidate.Width == viewport.Width
        && candidate.Height == viewport.Height && candidate.MinZ == viewport.MinZ && candidate.MaxZ == viewport.MaxZ;
}

bool capture_mode_allowed(mesh_capture mode, d3d_pass::mesh_capture_policy policy) noexcept
{
    return (mode == mesh_capture::overlay && policy != d3d_pass::mesh_capture_policy::none)
        || (mode == mesh_capture::replace && policy == d3d_pass::mesh_capture_policy::replace);
}

captured_mesh capture_mesh(IDirect3DDevice9* device, const d3d9::indexed_draw& draw, d3d_pass::mesh_capture_policy policy) noexcept
{
    const profile_scope timing(profile_operation::mesh_capture);
    DWORD fvf = 0;
    if(draw.base_vertex != 0 || draw.vertex_count == 0 || FAILED(device->GetFVF(&fvf))) {
        return {};
    }

    const bool player_tex3 = policy == d3d_pass::mesh_capture_policy::overlay && fvf == k_player_tex3_fvf;
    if(fvf != k_effect_fvf && !player_tex3) {
        return {};
    }

    const auto expected_stride = sizeof(effect_vertex) + (player_tex3 ? 4 * sizeof(float) : 0);
    captured_mesh mesh;
    IDirect3DVertexBuffer9* stream = nullptr;
    IDirect3DIndexBuffer9* indices = nullptr;
    const HRESULT stream_result = device->GetStreamSource(0, &stream, &mesh.offset, &mesh.stride);
    mesh.vertices.reset(stream);
    const HRESULT indices_result = device->GetIndices(&indices);
    mesh.indices.reset(indices);
    if(FAILED(stream_result) || FAILED(indices_result) || !mesh.vertices || !mesh.indices || mesh.stride != expected_stride) {
        return {};
    }

    D3DVERTEXBUFFER_DESC vertex_desc {};
    D3DINDEXBUFFER_DESC index_desc {};
    const auto vertex_end = mesh.offset + (std::uint64_t(draw.min_vertex) + draw.vertex_count) * mesh.stride;
    const auto index_end = (std::uint64_t(draw.first_index) + std::uint64_t(draw.primitive_count) * 3) * sizeof(WORD);
    if(FAILED(mesh.vertices->GetDesc(&vertex_desc)) || FAILED(mesh.indices->GetDesc(&index_desc))
        || ((vertex_desc.Usage | index_desc.Usage) & D3DUSAGE_DYNAMIC) != 0
        || vertex_desc.Pool != D3DPOOL_DEFAULT || index_desc.Pool != D3DPOOL_DEFAULT
        || index_desc.Format != D3DFMT_INDEX16 || vertex_end > vertex_desc.Size || index_end > index_desc.Size) {
        return {};
    }

    mesh.draw = draw;
    mesh.policy = policy;
    mesh.fvf = fvf;
    return mesh;
}

bool queue_postprocess(IDirect3DDevice9* device, const object_context& object, A3d_Channel* geometry, d3d_pass::route_id route,
    const std::shared_ptr<postprocess_requests>& requests = {}, const d3d9::indexed_draw* draw = nullptr, int replacement = -1) noexcept
{
    const profile_scope timing(profile_operation::enqueue);
    if(g_postprocess_count == g_postprocess_draws.size()) {
        if(!std::exchange(g_warned_postprocess_limit, true)) {
            log::write(-1, "warning", "tw.dx.object3d_ch:on_postprocess", "effect draw limit reached");
        }
        return false;
    }

    const auto index = g_postprocess_count;
    auto& entry = g_postprocess_draws[index];
    const char* const group = tw::engine::channels::address_of(geometry, entry.geometry_index);
    if(group == nullptr) {
        return false;
    }
    const std::string_view path(group);
    if(path.size() >= entry.group.size() || !read_scene_transforms(device, entry.transforms)) {
        return false;
    }

    auto& queue = g_postprocess_queues[route];
    const bool empty = queue.first == k_no_postprocess_draw;
    postprocess_targets targets;
    if(!read_postprocess_targets(device, targets) || (!empty && !matches_postprocess_targets(queue.targets, targets))) {
        return false;
    }

    const bool wants_mesh = requests != nullptr && std::ranges::any_of(*requests, [](const postprocess_request& request) {
        return request.capture != mesh_capture::none;
    });
    if(wants_mesh && draw != nullptr) {
        const auto policy = d3d_pass::mesh_policy(route, object.channel, geometry, path, entry.geometry_index);
        if(policy != d3d_pass::mesh_capture_policy::none
            && (replacement < 0 || policy == d3d_pass::mesh_capture_policy::replace)
            && std::ranges::any_of(*requests, [policy](const postprocess_request& request) {
                   return capture_mode_allowed(request.capture, policy);
               })) {
            entry.mesh = capture_mesh(device, *draw, policy);
        }
    }
    if(replacement >= 0 && !entry.mesh.vertices) {
        return false;
    }

    std::ranges::copy(path, entry.group.begin());
    entry.group[path.size()] = '\0';
    entry.subscribers = object.subscribers;
    entry.requests = requests;
    entry.replaced_by = replacement;
    entry.replacement_drawn = false;
    entry.next = k_no_postprocess_draw;
    if(empty) {
        queue.targets = std::move(targets);
        queue.first = index;
    }
    else {
        g_postprocess_draws[queue.last].next = index;
    }
    queue.last = index;
    ++g_postprocess_count;
    return true;
}

void dispatch_postprocess(d3d_pass::route_id route) noexcept
{
    if(!g_in_engine_pass || g_context != nullptr) {
        return;
    }

    auto& queue = g_postprocess_queues[route];
    if(queue.first == k_no_postprocess_draw) {
        return;
    }

    auto* const device = usable_device();
    if(device == nullptr) {
        clear_postprocess_queue(queue);
        return;
    }

    postprocess_targets actual;
    if(!read_postprocess_targets(device, actual) || !matches_postprocess_targets(queue.targets, actual)) {
        if(!std::exchange(g_warned_postprocess_target, true)) {
            log::write(-1, "warning", "tw.dx.object3d_ch:on_postprocess", "scene targets or viewport changed before the effect phase");
        }
        clear_postprocess_queue(queue);
        return;
    }
    queue.last_destination = tw::engine::frame::count();
    // Drop the extra COM references before Lua runs. The device keeps the targets bound.
    actual = {};
    queue.targets = {};

    const auto epoch = g_device_epoch;
    for(auto index = queue.first; index != k_no_postprocess_draw; index = g_postprocess_draws[index].next) {
        auto& draw = g_postprocess_draws[index];
        const auto subscribers = draw.subscribers;
        if(epoch != g_device_epoch || subscribers == nullptr) {
            break;
        }

        frame_context context { device };
        context.postprocess = &draw;
        g_context = &context;
        for(const auto& subscriber : *subscribers) {
            if(epoch != g_device_epoch || draw.subscribers == nullptr) {
                break;
            }
            if(subscriber.kind == draw_callback::postprocess) {
                tw::lua::sched::dispatch_dx_draw(subscriber.id, device);
                close_callback(context);
            }
        }
        g_context = nullptr;
    }
    clear_postprocess_queue(queue);
}

bool supports_material(IDirect3DDevice9* device, const d3d9::indexed_draw& draw) noexcept
{
    DWORD fvf = 0;
    return draw.primitive == D3DPT_TRIANGLELIST && draw.primitive_count != 0 && SUCCEEDED(device->GetFVF(&fvf))
        && (fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZ && (fvf & D3DFVF_NORMAL) != 0;
}

void report_material_fallback(std::string_view reason) noexcept
{
    if(!std::exchange(g_warned_material, true)) {
        log::write(-1, "warning", "tw.dx.StateStack:shader_pair", reason);
    }
}

HRESULT draw_material(IDirect3DDevice9* device, const d3d9::indexed_draw& draw, const geometry_material& material) noexcept
{
    if(!supports_material(device, draw)) {
        report_material_fallback("shader pair skipped because the draw has no supported XYZ and NORMAL layout");
        return draw.replay(device);
    }

    std::array<float, k_scene_transform_registers * 4> transforms;
    if(material.transform_first >= 0 && !read_scene_transforms(device, transforms)) {
        report_material_fallback("shader pair skipped because the scene transforms could not be read");
        return draw.replay(device);
    }

    d3d9::state_scope scope(device);
    if(material.shaders.apply(scope) && material.transform_first >= 0) {
        scope.vertex_constants(static_cast<UINT>(material.transform_first), transforms);
    }
    if(!scope.complete()) {
        scope.restore();
        report_material_fallback("shader pair state could not be applied. Drawing with the previous shaders");
        return draw.replay(device);
    }

    g_material_scope = &scope;
    const HRESULT result = draw.replay(device);
    g_material_scope = nullptr;
    if((result == D3DERR_INVALIDCALL || result == D3DERR_NOTAVAILABLE) && usable_device() == device) {
        scope.restore();
        report_material_fallback("the device rejected the shader pair draw. Drawing with the previous shaders");
        return draw.replay(device);
    }
    return result;
}

HRESULT wrap_indexed_geometry(IDirect3DDevice9* device, const d3d9::indexed_draw& draw) noexcept
{
    const auto* const settings = g_indexed_settings;
    if(settings == nullptr || usable_device() != device) {
        return draw.replay(device);
    }

    const auto can_queue = [&] {
        return g_indexed_settings == settings && g_object != nullptr && settings->postprocess_geometry != nullptr
            && draw.primitive == D3DPT_TRIANGLELIST && draw.primitive_count != 0
            && settings->postprocess_route == d3d_pass::current_postprocess_route() && usable_device() == device;
    };
    if(settings->postprocess && settings->material == nullptr && settings->masks.count == 0 && settings->empty()
        && can_queue() && g_object->settings.empty()) {
        const auto route = settings->postprocess_route;
        const auto preceding_frame = g_postprocess_queues[route].last_destination;
        if(preceding_frame && *preceding_frame + 1 == tw::engine::frame::count()) {
            const auto replacement = std::ranges::find_if(*settings->postprocess, [](const postprocess_request& request) {
                return request.capture == mesh_capture::replace && tw::lua::sched::runnable(request.owner);
            });
            if(replacement != settings->postprocess->end()
                && queue_postprocess(device, *g_object, settings->postprocess_geometry, route,
                    settings->postprocess, &draw, replacement->owner)) {
                return D3D_OK;
            }
        }
    }

    const HRESULT result = settings->material != nullptr ? draw_material(device, draw, *settings->material) : draw.replay(device);
    // The pair's state has already been restored. The mask still uses the stock vertex inputs.
    if(SUCCEEDED(result) && can_queue()) {
        queue_postprocess(device, *g_object, settings->postprocess_geometry, settings->postprocess_route, settings->postprocess, &draw);
    }
    if(SUCCEEDED(result) && g_indexed_settings == settings && settings->masks.count != 0) {
        const auto frame = tw::engine::frame::count();
        for(const auto& request : settings->masks.active()) {
            targets::capture_mask(device, g_caps, request.owner, request.target, frame, request.scene_depth, draw);
            if(usable_device() != device) {
                break;
            }
        }
    }
    return result;
}

void draw_geometry(
    A3d_Channel* channel, void* edx, shim::original_call_fn original, object_context& object, IDirect3DDevice9* device) noexcept
{
    if(!object.collected) {
        object.collected = true;
        collect_draw_settings(object, device, object.settings, nullptr);
    }

    if((!object.has_geometry_subscribers && !object.has_postprocess_subscribers) || object.epoch != g_device_epoch) {
        draw_with_settings(channel, edx, original, device, object, nullptr);
        return;
    }

    draw_settings overrides;
    if(object.has_geometry_subscribers) {
        collect_draw_settings(object, device, overrides, channel);
    }
    if(object.has_postprocess_subscribers) {
        overrides.postprocess_route = d3d_pass::current_postprocess_route();
        if(overrides.postprocess_route != d3d_pass::k_no_route) {
            overrides.postprocess_geometry = channel;
        }
    }
    if((overrides.material != nullptr || overrides.masks.count != 0 || overrides.postprocess_geometry != nullptr)
        && object.epoch == g_device_epoch) {
        g_indexed_settings = &overrides;
        d3d9::set_indexed_draw_wrapper(&wrap_indexed_geometry);
        draw_with_settings(channel, edx, original, device, object, &overrides);
        d3d9::set_indexed_draw_wrapper(nullptr);
        g_indexed_settings = nullptr;
        return;
    }
    draw_with_settings(channel, edx, original, device, object, &overrides);
}

void wrap_stream(A3d_Channel* channel, void* edx, shim::original_call_fn original) noexcept
{
    // Both regular ObjectData and verified derived channels reach this method through slot 22.
    // The per-instance CallChannel wrapper supplies the object only during its original call.
    auto* const object = g_object;
    if(object == nullptr || !g_in_engine_pass || object->epoch != g_device_epoch || g_context != nullptr
        || g_object_scope != nullptr || g_indexed_settings != nullptr) {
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

HRESULT draw_up(IDirect3DDevice9* device, D3DPRIMITIVETYPE primitive, UINT count, const void* vertices, UINT stride_bytes) noexcept
{
    // DrawPrimitiveUP clears stream 0. Preserve it even if the scope never sets a stream.
    IDirect3DVertexBuffer9* stream = nullptr;
    UINT offset = 0;
    UINT stride = 0;
    const HRESULT saved = device->GetStreamSource(0, &stream, &offset, &stride);
    if(FAILED(saved)) {
        return saved;
    }

    const HRESULT drawn = device->DrawPrimitiveUP(primitive, count, vertices, stride_bytes);
    if(stream == nullptr) {
        return drawn;
    }

    const HRESULT restored = device->SetStreamSource(0, stream, offset, stride);
    stream->Release();
    return FAILED(drawn) ? drawn : restored;
}

HRESULT draw_fullscreen(IDirect3DDevice9* device, bool use_shader) noexcept
{
    D3DVIEWPORT9 viewport {};
    const HRESULT read = device->GetViewport(&viewport);
    if(FAILED(read)) {
        return read;
    }
    // D3D9 XYZRHW coordinates need a half-pixel offset for texel-centred sampling.
    const auto left = static_cast<float>(viewport.X) - 0.5f;
    const auto top = static_cast<float>(viewport.Y) - 0.5f;
    const auto right = left + static_cast<float>(viewport.Width);
    const auto bottom = top + static_cast<float>(viewport.Height);
    const fullscreen_vertex quad[] {
        { left, top, 0.f, 1.f, 0.f, 0.f }, { right, top, 0.f, 1.f, 1.f, 0.f },
        { left, bottom, 0.f, 1.f, 0.f, 1.f }, { right, bottom, 0.f, 1.f, 1.f, 1.f },
    };

    d3d9::state_scope scope(device);
    scope.vertex_shader(nullptr);
    scope.fvf(D3DFVF_XYZRHW | D3DFVF_TEX1);
    scope.render_state(D3DRS_ZENABLE, D3DZB_FALSE);
    scope.render_state(D3DRS_ZWRITEENABLE, FALSE);
    scope.render_state(D3DRS_STENCILENABLE, FALSE);
    scope.render_state(D3DRS_ALPHATESTENABLE, FALSE);
    scope.render_state(D3DRS_CULLMODE, D3DCULL_NONE);
    scope.render_state(D3DRS_FILLMODE, D3DFILL_SOLID);
    scope.render_state(D3DRS_FOGENABLE, FALSE);
    scope.render_state(D3DRS_SCISSORTESTENABLE, FALSE);
    scope.render_state(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN
        | D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);
    if(!use_shader) {
        scope.pixel_shader(nullptr);
        scope.stage_state(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        scope.stage_state(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        scope.stage_state(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
        scope.stage_state(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
        scope.stage_state(0, D3DTSS_TEXCOORDINDEX, 0);
        scope.stage_state(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
        scope.stage_state(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
        scope.stage_state(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    }
    return scope.complete() ? draw_up(device, D3DPT_TRIANGLESTRIP, 2, quad, sizeof(fullscreen_vertex)) : E_FAIL;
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
    clear_postprocess();
    for(auto& queue : g_postprocess_queues) {
        queue.last_destination.reset();
    }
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
        g_postprocess_subscriptions -= binding->postprocess_subscribers;
        return true;
    });
    if(g_objects.empty()) {
        object_data::request(nullptr);
    }
}

void refresh_render_passes(bool wanted, bool postprocess) noexcept
{
    d3d_pass::postprocess_callbacks callbacks;
    if(postprocess) {
        if(g_postprocess_queues.empty()) {
            g_postprocess_queues.resize(d3d_pass::postprocess_route_count());
        }

        callbacks = { &dispatch_postprocess, &finish_postprocess_world };
    }

    d3d_pass::refresh(wanted, callbacks);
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
    if(g_geometry_subscriptions == 0 && g_postprocess_subscriptions == 0) {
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
    if(g_geometry_subscriptions != 0 || g_postprocess_subscriptions != 0) {
        refresh_render_passes(true, g_postprocess_subscriptions != 0);
    }

    g_device_changed = false;
    g_dispatched = false;
    g_object_device_ok.reset();
    g_in_engine_pass = true;
}

void end_frame() noexcept
{
    clear_postprocess();
    g_in_engine_pass = false;
}

void on_device_ready() noexcept
{
    g_device_ready = g_device != nullptr;
    g_device_changed = true;
    ++g_device_epoch;
    g_warned_draw_state = false;
    g_warned_material = false;
    g_warned_postprocess_limit = false;
    g_warned_postprocess_target = false;
    g_warned_undrawn_replacement = false;
    g_caps = {};
    if(g_device_ready) {
        g_device->GetDeviceCaps(&g_caps);
    }
}

void on_device_bind(IDirect3DDevice9* device, HWND) noexcept
{
    if(device != g_device) {
        targets::reset();
        tw::lua::d3d_bake::release_device();
        g_instance_stream = {};
    }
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
    clear_postprocess();
    for(auto& queue : g_postprocess_queues) {
        queue.last_destination.reset();
    }
    tw::lua::api::tw_dx_end();
    targets::restore_capture();
    if(auto* const scope = std::exchange(g_material_scope, nullptr)) {
        scope->restore();
    }
    if(g_object_scope != nullptr) {
        g_object_scope->restore();
    }
    d3d9::set_indexed_draw_wrapper(nullptr);
    g_indexed_settings = nullptr;
    targets::reset();
    tw::lua::d3d_bake::release_device();
    g_instance_stream = {};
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
void set_profile_observer(profile_observer observer) noexcept
{
    g_profile_observer = observer;
}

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
    g_postprocess_subscriptions = 0;
    object_data::request(nullptr);

    d3d9::detach_device_reset_listener(&before_reset, &after_reset);
    d3d9::detach_device_bind_listener(&on_device_bind, &on_device_unbind);
    on_device_unbind();
    shader::clear();
    targets::clear();
    d3d_bake::clear();
}

bool dispatching() noexcept
{
    return g_context != nullptr;
}

void drop_owner(int owner) noexcept
{
    for(auto& draw : std::span(g_postprocess_draws).first(g_postprocess_count)) {
        if(draw.requests) {
            std::erase_if(*draw.requests, [owner](const postprocess_request& request) { return request.owner == owner; });
        }
    }
    targets::drop_owner(owner);
    d3d_bake::drop_owner(owner);
}

bool is_object(A3d_Channel* channel, int api_version) noexcept
{
    return tw::engine::channels::is_concrete(channel)
        // ImportObject's CallChannel also hands its normal surfaces to Surface::Draw*.
        && (tw::engine::channel_kind::is_type(channel, k_object)
            || (api_version >= k_direct3d_import_object_api && tw::engine::channel_kind::is_type(channel, k_import_object)))
        && tw::engine::vtable::slot_is_code(channel, sizeof(void*));
}

bool subscribe_draw(A3d_Channel* channel, A3d_ChannelGroup* group, int id, std::uint64_t order, draw_callback kind, int owner) noexcept
{
    const auto generation = groups::generation_of(group);
    auto at = find_object(channel);
    if(at != g_objects.end() && ((*at)->group != group || (*at)->generation != generation)) {
        shim::unsubscribe(channel, at->get());
        g_geometry_subscriptions -= (*at)->geometry_subscribers;
        g_postprocess_subscriptions -= (*at)->postprocess_subscribers;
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
    subscribers.insert(std::ranges::upper_bound(subscribers, order, {}, &draw_subscriber::order), { id, order, kind, owner });
    if(kind == draw_callback::geometry) {
        ++(*at)->geometry_subscribers;
        ++g_geometry_subscriptions;
    }
    else if(kind == draw_callback::postprocess) {
        ++(*at)->postprocess_subscribers;
        ++g_postprocess_subscriptions;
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
    if(subscriber->kind == draw_callback::geometry) {
        --(*at)->geometry_subscribers;
        --g_geometry_subscriptions;
    }
    else if(subscriber->kind == draw_callback::postprocess) {
        --(*at)->postprocess_subscribers;
        --g_postprocess_subscriptions;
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
        && (g_context->postprocess == nullptr || g_context->postprocess->subscribers != nullptr)
        && tw::lua::sched::current_owner() == g_context->owner;
}

bool can_request_postprocess(std::uint64_t token) noexcept
{
    return valid_token(token) && g_context->geometry != nullptr && g_context->object_settings != nullptr && g_object != nullptr
        && tw::lua::api::tw_dx_geometry_access(g_context->owner) != 0
        && std::ranges::any_of(*g_object->subscribers, [](const draw_subscriber& subscription) {
               return subscription.kind == draw_callback::postprocess && subscription.owner == g_context->owner;
           });
}

const postprocess_request* current_postprocess_request() noexcept
{
    const auto& requests = g_context->postprocess->requests;
    if(requests == nullptr) {
        return nullptr;
    }

    const auto request = std::ranges::find(*requests, g_context->owner, &postprocess_request::owner);
    return request == requests->end() ? nullptr : &*request;
}

bool has_postprocess_mesh() noexcept
{
    const auto& mesh = g_context->postprocess->mesh;
    const auto* const request = current_postprocess_request();
    return mesh.vertices && request != nullptr && capture_mode_allowed(request->capture, mesh.policy);
}

bool has_overlay_mesh() noexcept
{
    const auto& source = *g_context->postprocess;
    const auto* const request = current_postprocess_request();
    return source.mesh.vertices && request != nullptr && request->capture == mesh_capture::overlay && source.replaced_by < 0;
}

void commit_postprocess_request(frame_context& context)
{
    auto& pending = context.pending_postprocess;
    if((pending.capture == mesh_capture::none && !pending.data) || d3d_pass::current_postprocess_route() == d3d_pass::k_no_route) {
        return;
    }

    auto& requests = context.object_settings->postprocess;
    if(!requests) {
        requests = std::make_shared<postprocess_requests>();
    }

    const auto previous = std::ranges::find(*requests, context.owner, &postprocess_request::owner);
    if(previous == requests->end()) {
        pending.owner = context.owner;
        requests->push_back(std::move(pending));
        return;
    }

    if(pending.capture != mesh_capture::none) {
        previous->capture = pending.capture;
    }
    if(pending.data) {
        previous->data = std::move(pending.data);
    }
}

bool prepare_postprocess_draw(d3d9::state_scope& scope) noexcept
{
    const auto& settings = g_context->pending;
    scope.render_state(D3DRS_ZENABLE, D3DZB_TRUE);
    scope.render_state(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    scope.render_state(D3DRS_ZWRITEENABLE, FALSE);
    scope.render_state(D3DRS_STENCILENABLE, FALSE);
    scope.render_state(D3DRS_ALPHATESTENABLE, FALSE);
    scope.render_state(D3DRS_ALPHABLENDENABLE, TRUE);
    scope.render_state(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    scope.render_state(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    scope.render_state(D3DRS_BLENDOP, D3DBLENDOP_ADD);
    scope.render_state(D3DRS_CULLMODE, D3DCULL_NONE);
    scope.render_state(D3DRS_FILLMODE, D3DFILL_SOLID);
    scope.render_state(D3DRS_FOGENABLE, FALSE);
    scope.render_state(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE);
    if(!settings.apply_states(scope) || !settings.material->shaders.apply(scope)) {
        return false;
    }

    if(settings.material->transform_first >= 0) {
        scope.vertex_constants(static_cast<UINT>(settings.material->transform_first), g_context->postprocess->transforms);
    }
    return scope.complete();
}

bool prepare_captured_draw(d3d9::state_scope& scope, const captured_mesh& mesh) noexcept
{
    scope.fvf(mesh.fvf);
    if(!prepare_postprocess_draw(scope)) {
        return false;
    }

    scope.stream_source(0, mesh.vertices.get(), mesh.offset, mesh.stride);
    scope.indices(mesh.indices.get());
    return scope.complete();
}

HRESULT get_instance_declaration(IDirect3DDevice9* device, const instance_layout& layout, bool owned_mesh,
    IDirect3DVertexDeclaration9*& result) noexcept
{
    auto& stream = g_instance_stream;
    const auto at = std::ranges::find_if(stream.declarations, [&layout, owned_mesh](const auto& entry) {
        return entry.binding && entry.owned_mesh == owned_mesh && entry.layout == layout;
    });
    if(at != stream.declarations.end()) {
        result = at->binding.get();
        return D3D_OK;
    }

    std::array<D3DVERTEXELEMENT9, std::size(k_instance_mesh_elements) + k_instance_field_count + 2> elements;
    auto out = std::ranges::copy(k_instance_mesh_elements, elements.begin()).out;
    if(owned_mesh) {
        *out++ = k_instance_part_position;
    }

    WORD offset = 0;
    for(UINT field = 0; field < layout.size(); ++field) {
        const UINT components = layout[field];
        if(components == 0) {
            continue;
        }
        *out++ = { 1, offset, k_instance_element_types[components], D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD,
            static_cast<BYTE>(k_instance_first_texcoord + field) };
        offset += static_cast<WORD>(components * sizeof(float));
    }
    *out = D3DDECL_END();

    const HRESULT created = device->CreateVertexDeclaration(elements.data(), &result);
    if(SUCCEEDED(created)) {
        auto& entry = stream.declarations[stream.next_declaration];
        entry.binding.reset(result);
        entry.layout = layout;
        entry.owned_mesh = owned_mesh;
        stream.next_declaration = (stream.next_declaration + 1) % stream.declarations.size();
    }
    return created;
}

HRESULT prepare_instance_stream(IDirect3DDevice9* device, std::span<const float> values) noexcept
{
    auto& stream = g_instance_stream;
    if(!stream.buffer) {
        IDirect3DVertexBuffer9* buffer = nullptr;
        const HRESULT result = device->CreateVertexBuffer(k_max_instance_values * sizeof(float),
            D3DUSAGE_WRITEONLY | D3DUSAGE_DYNAMIC, 0, D3DPOOL_DEFAULT, &buffer, nullptr);
        if(FAILED(result)) {
            return result;
        }
        stream.buffer.reset(buffer);
    }

    const auto bytes = static_cast<UINT>(values.size_bytes());
    if(stream.uploaded_values == values.size() && std::memcmp(stream.values.data(), values.data(), bytes) == 0) {
        return D3D_OK;
    }

    // Reuse the same upload across draws that share instance rows.
    const profile_scope upload(profile_operation::instance_upload, profile_postprocess_callback());
    stream.uploaded_values = 0;
    void* destination = nullptr;
    const HRESULT locked = stream.buffer->Lock(0, bytes, &destination, D3DLOCK_DISCARD);
    if(FAILED(locked)) {
        return locked;
    }
    std::memcpy(destination, values.data(), bytes);
    const HRESULT unlocked = stream.buffer->Unlock();
    if(FAILED(unlocked)) {
        stream.buffer.reset();
        return unlocked;
    }

    std::memcpy(stream.values.data(), values.data(), bytes);
    stream.uploaded_values = values.size();
    return D3D_OK;
}

bool can_draw_instances(IDirect3DDevice9* device) noexcept
{
    return g_caps.MaxStreams >= 2 && D3DSHADER_VERSION_MAJOR(g_caps.VertexShaderVersion) >= 3
        && !device->GetSoftwareVertexProcessing();
}

HRESULT submit_instanced_mesh(IDirect3DDevice9* device, IDirect3DVertexBuffer9* vertices, IDirect3DIndexBuffer9* indices,
    UINT offset, UINT stride, const d3d9::indexed_draw& draw, const UINT* fields, const float* values, UINT count, bool owned_mesh) noexcept
{
    if(fields == nullptr || values == nullptr || count == 0 || count > k_max_instances) {
        return E_INVALIDARG;
    }

    instance_layout layout;
    std::copy_n(fields, layout.size(), layout.begin());
    if(std::ranges::any_of(layout, [](UINT components) { return components > k_instance_field_components; })) {
        return E_INVALIDARG;
    }
    const UINT row_values = std::accumulate(layout.begin(), layout.end(), 0u);
    const auto instance_stride = static_cast<UINT>(row_values * sizeof(float));
    if(row_values == 0) {
        return E_INVALIDARG;
    }
    if(instance_stride > g_caps.MaxStreamStride) {
        return D3DERR_NOTAVAILABLE;
    }

    const auto epoch = g_device_epoch;
    const bool profiled = profile_postprocess_callback();
    IDirect3DVertexDeclaration9* declaration = nullptr;
    const HRESULT declared = get_instance_declaration(device, layout, owned_mesh, declaration);
    if(FAILED(declared)) {
        return declared;
    }

    const HRESULT ready = prepare_instance_stream(device, { values, row_values * count });
    if(FAILED(ready)) {
        return ready;
    }

    d3d9::state_scope scope(device);
    profile_scope setup(profile_operation::draw_setup, profiled);
    scope.vertex_declaration(declaration);
    if(prepare_postprocess_draw(scope)) {
        scope.stream_source(0, vertices, offset, stride);
        scope.indices(indices);
        scope.stream_source(1, g_instance_stream.buffer.get(), 0, instance_stride);
        scope.stream_frequency(0, D3DSTREAMSOURCE_INDEXEDDATA | count);
        scope.stream_frequency(1, D3DSTREAMSOURCE_INSTANCEDATA | 1);
    }
    setup.finish();

    HRESULT result = E_FAIL;
    if(epoch != g_device_epoch || usable_device() != device) {
        result = D3DERR_DEVICELOST;
    } else if(scope.complete()) {
        const profile_scope submission(profile_operation::instance_submit, profiled);
        g_material_scope = &scope;
        result = draw.replay(device);
        g_material_scope = nullptr;
    }

    const profile_scope restore(profile_operation::draw_restore, profiled);
    scope.restore();
    return result;
}

HRESULT WINAPI draw_baked_primitive(IDirect3DDevice9* device, D3DPRIMITIVETYPE primitive, INT base, UINT min, UINT vertices,
    UINT start, UINT primitives) noexcept
{
    return device->DrawIndexedPrimitive(primitive, base, min, vertices, start, primitives);
}

d3d9::state_scope& frame_scope() noexcept
{
    return g_target_pass ? g_target_pass->scope : *g_context->scope;
}

d3d9::state_scope* scope_for(std::uint64_t token) noexcept
{
    if(!valid_token(token) || !g_context->scope) {
        return nullptr;
    }
    return &frame_scope();
}

bool target_access(int owner) noexcept
{
    return tw::lua::api::tw_dx_access(owner) && tw::lua::registry::find(owner)->api >= tw::lua::k_direct3d_targets_api;
}

bool mesh_access(int owner) noexcept
{
    return tw::lua::api::tw_dx_access(owner) && tw::lua::registry::find(owner)->api >= tw::lua::k_direct3d_mesh_api;
}

d3d9::state_scope* target_scope(std::uint64_t token) noexcept
{
    auto* const scope = scope_for(token);
    return scope != nullptr && target_access(g_context->owner) ? scope : nullptr;
}

shader::binding& frame_shaders() noexcept
{
    return g_target_pass ? g_target_pass->bound_shaders : g_context->bound_shaders;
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

UINT shader_register_limit(bool vertex) noexcept
{
    if(vertex) {
        return std::min<UINT>(g_caps.MaxVertexShaderConst, k_vertex_registers);
    }
    const auto major = D3DSHADER_VERSION_MAJOR(g_caps.PixelShaderVersion);
    return major >= 3 ? k_pixel_registers : major >= 2 ? 32u : 0u;
}

bool valid_shader_range(UINT first, UINT count, UINT limit) noexcept
{
    return first < limit && count <= limit - first;
}

bool overlaps(UINT first, UINT count, UINT other_first, UINT other_count) noexcept
{
    return count != 0 && first < other_first + other_count && other_first < first + count;
}
} // namespace

namespace tw::lua::api
{
int dx_set_postprocess_data(lua_State* lua) noexcept
{
    if(g_context == nullptr || !can_request_postprocess(g_context->token)) {
        lua_pushinteger(lua, E_HANDLE);
        return 1;
    }

    lua_pushvalue(lua, 1);
    g_context->pending_postprocess.data.emplace(luaL_ref(lua, LUA_REGISTRYINDEX));
    lua_pushinteger(lua, S_OK);
    return 1;
}

int dx_postprocess_data(lua_State* lua) noexcept
{
    const profile_scope timing(profile_operation::postprocess_data, profile_postprocess_callback());
    if(g_context != nullptr && valid_token(g_context->token) && g_context->postprocess != nullptr) {
        const auto* const request = current_postprocess_request();
        if(request != nullptr && request->data && request->data->value >= 0) {
            lua_rawgeti(lua, LUA_REGISTRYINDEX, request->data->value);
            return 1;
        }
    }

    lua_pushnil(lua);
    return 1;
}

int dx_captured_world(lua_State* lua) noexcept
{
    const profile_scope timing(profile_operation::captured_world, profile_postprocess_callback());
    if(g_context == nullptr || !valid_token(g_context->token) || g_context->postprocess == nullptr) {
        lua_pushnil(lua);
        lua_pushinteger(lua, E_HANDLE);
        return 2;
    }
    if(!has_postprocess_mesh()) {
        lua_pushnil(lua);
        lua_pushinteger(lua, D3DERR_NOTAVAILABLE);
        return 2;
    }

    if(lua_istable(lua, 1)) {
        lua_pushvalue(lua, 1);
    }
    else {
        lua_createtable(lua, k_matrix_values, 0);
    }

    const auto& transforms = g_context->postprocess->transforms;
    for(int i = 0; i < k_matrix_values; ++i) {
        lua_pushnumber(lua, transforms[i]);
        lua_rawseti(lua, -2, i + 1);
    }

    lua_pushinteger(lua, S_OK);
    return 2;
}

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

    if(g_context->object_settings == nullptr && g_context->postprocess == nullptr) {
        g_context->scope.emplace(g_context->device);
    }
    g_context->owner = owner;
    g_context->token = ++g_last_token;
    return g_context->token;
}

void tw_dx_end() noexcept
{
    if(g_context != nullptr) {
        const profile_scope timing(profile_operation::callback_cleanup, g_context->token != 0 && profile_postprocess_callback());
        close_callback(*g_context);
    }
}

void tw_dx_finish_draw(int keep) noexcept
{
    if(keep && g_context != nullptr && g_context->object_settings != nullptr
        && g_context->token != 0 && usable_device() == g_context->device) {
        g_context->object_settings->merge(g_context->pending);
        commit_postprocess_request(*g_context);
    }
}

int tw_dx_render_pass(std::uint64_t token) noexcept
{
    if(!valid_token(token) || (g_context->geometry == nullptr && g_context->postprocess == nullptr)) {
        return -1;
    }
    return static_cast<int>(g_context->postprocess != nullptr ? d3d_pass::kind::unknown : d3d_pass::current());
}

const char* tw_dx_geometry(std::uint64_t token, int* index) noexcept
{
    if(!valid_token(token) || index == nullptr) {
        return nullptr;
    }
    if(const auto* const postprocess = g_context->postprocess) {
        *index = postprocess->geometry_index;
        return postprocess->group.data();
    }
    return g_context->geometry != nullptr ? tw::engine::channels::address_of(g_context->geometry, *index) : nullptr;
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

int tw_dx_target_create(int owner, UINT width, UINT height, UINT scale, DWORD format) noexcept
{
    return g_context == nullptr && target_access(owner)
        ? targets::create(owner, width, height, scale, static_cast<D3DFORMAT>(format)) : -1;
}

int tw_dx_target_release(int owner, int id) noexcept
{
    return g_context == nullptr && target_access(owner) && targets::release(owner, id);
}

HRESULT tw_dx_target_info(std::uint64_t token, DWORD* values) noexcept
{
    return target_scope(token) != nullptr && values != nullptr ? targets::describe(g_context->device, values) : E_HANDLE;
}

HRESULT tw_dx_capture_mask(std::uint64_t token, int id, int scene_depth) noexcept
{
    if(!valid_token(token) || g_context->geometry == nullptr || !target_access(g_context->owner)) {
        return E_HANDLE;
    }
    if(!d3d_pass::allows_mask_capture()) {
        return D3DERR_NOTAVAILABLE;
    }
    if(!targets::is_mask(g_context->owner, id)) {
        return E_INVALIDARG;
    }

    const mask_request request { g_context->owner, id, scene_depth != 0 };
    auto combined = g_context->object_settings->masks;
    auto& pending = g_context->pending.masks;
    for(const auto& earlier : pending.active()) {
        combined.set(earlier);
    }
    if(!combined.set(request) || !pending.set(request)) {
        return E_OUTOFMEMORY;
    }
    return D3D_OK;
}

HRESULT tw_dx_mask_info(std::uint64_t token, int id, DWORD* values) noexcept
{
    if(target_scope(token) == nullptr || g_target_pass || values == nullptr) {
        return E_HANDLE;
    }
    return targets::mask_info(g_context->device, g_context->owner, id, tw::engine::frame::count(), values);
}

HRESULT tw_dx_target_begin(std::uint64_t token, int id, int scene_depth) noexcept
{
    auto* const scope = target_scope(token);
    if(scope == nullptr) {
        return E_HANDLE;
    }
    if(id <= 0 || !scope->complete() || g_target_pass
        || std::ranges::find(g_context->sampled_targets, id) != g_context->sampled_targets.end()) {
        return D3DERR_INVALIDCALL;
    }

    auto& pass = g_target_pass.emplace(g_context->device, id, g_context->diffuse);
    const HRESULT result = targets::bind(g_context->device, g_caps, g_context->owner, id, scene_depth != 0, pass.scope);
    if(FAILED(result)) {
        g_target_pass.reset();
        return result;
    }
    g_context->diffuse = false;
    return D3D_OK;
}

void tw_dx_target_end(std::uint64_t token) noexcept
{
    if(target_scope(token) != nullptr) {
        close_target_pass(*g_context);
    }
}

HRESULT tw_dx_target_clear(std::uint64_t token, DWORD color) noexcept
{
    auto* const scope = target_scope(token);
    if(scope == nullptr || !g_target_pass || !scope->complete()) {
        return D3DERR_INVALIDCALL;
    }
    return g_context->device->Clear(0, nullptr, D3DCLEAR_TARGET, color, 1.f, 0);
}

HRESULT tw_dx_bind_texture(std::uint64_t token, DWORD sampler, int id) noexcept
{
    auto* const scope = target_scope(token);
    if(scope == nullptr) {
        return E_HANDLE;
    }
    if(sampler >= k_pixel_samplers || id < 0 || (g_target_pass && g_target_pass->id == id)) {
        return D3DERR_INVALIDCALL;
    }
    auto* const texture = id != 0 ? targets::texture(g_context->owner, id) : nullptr;
    if(id != 0 && texture == nullptr) {
        return E_HANDLE;
    }
    scope->texture(sampler, texture);
    if(!scope->complete()) {
        return E_FAIL;
    }
    if(!g_target_pass) {
        g_context->sampled_targets[sampler] = id;
    }
    return D3D_OK;
}

HRESULT tw_dx_draw_fullscreen(std::uint64_t token) noexcept
{
    auto* const scope = target_scope(token);
    if(scope == nullptr || !scope->complete()) {
        return E_HANDLE;
    }
    return draw_fullscreen(g_context->device, frame_shaders().pixel != nullptr);
}

HRESULT tw_dx_render_state(std::uint64_t token, DWORD state, DWORD value) noexcept
{
    if(!valid_token(token)) {
        return E_HANDLE;
    }
    if(g_context->object_settings != nullptr) {
        return queue_render_state(state, value);
    }
    if(g_context->postprocess != nullptr) {
        switch(state) {
        case D3DRS_ALPHABLENDENABLE:
        case D3DRS_SRCBLEND:
        case D3DRS_DESTBLEND:
        case D3DRS_BLENDOP:
            return queue_render_state(state, value);
        case D3DRS_CULLMODE:
            if(value < D3DCULL_NONE || value > D3DCULL_CCW) {
                return E_INVALIDARG;
            }
            g_context->pending.set(k_render_slot, state, value);
            return D3D_OK;
        default:
            return E_NOTIMPL;
        }
    }
    if(state > D3DRS_BLENDOPALPHA) {
        return E_INVALIDARG;
    }
    if(g_target_pass && value != 0 && (state == D3DRS_ZWRITEENABLE || state == D3DRS_STENCILENABLE)) {
        return E_INVALIDARG;
    }

    return frame_scope().render_state(static_cast<D3DRENDERSTATETYPE>(state), value);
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
    if(g_context->postprocess != nullptr) {
        return E_NOTIMPL;
    }
    return frame_scope().sampler_state(sampler, static_cast<D3DSAMPLERSTATETYPE>(state), value);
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
    if(g_context->postprocess != nullptr) {
        return E_NOTIMPL;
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

    auto& scope = frame_scope();
    if(binding.vertex) {
        scope.vertex_shader(binding.vertex.get());
        frame_shaders().vertex = std::move(binding.vertex);
    }
    else {
        scope.pixel_shader(binding.pixel.get());
        frame_shaders().pixel = std::move(binding.pixel);
    }
    return scope.complete() ? D3D_OK : E_FAIL;
}

HRESULT tw_dx_shader_constants(std::uint64_t token, int vertex, UINT first, const float* values, UINT count) noexcept
{
    if(!valid_token(token) || registry::find(g_context->owner)->api < k_direct3d_shader_api) {
        return E_HANDLE;
    }
    if(g_context->postprocess != nullptr) {
        return E_NOTIMPL;
    }

    if(values == nullptr || count == 0 || !valid_shader_range(first, count, shader_register_limit(vertex != 0))) {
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

    auto& scope = frame_scope();
    if(vertex != 0) {
        scope.vertex_constants(first, data);
    }
    else {
        scope.pixel_constants(first, data);
    }
    return scope.complete() ? D3D_OK : E_FAIL;
}

HRESULT tw_dx_shader_pair(std::uint64_t token, int vertex_id, int pixel_id, int transform_first,
    UINT vertex_first, const float* vertex_values, UINT vertex_count,
    UINT pixel_first, const float* pixel_values, UINT pixel_count) noexcept
{
    if(!valid_token(token) || (g_context->geometry == nullptr && g_context->postprocess == nullptr)
        || registry::find(g_context->owner)->api < k_direct3d_material_api) {
        return E_HANDLE;
    }

    const profile_scope timing(profile_operation::shader_pair, profile_postprocess_callback());
    if(D3DSHADER_VERSION_MAJOR(g_caps.VertexShaderVersion) < 3 || D3DSHADER_VERSION_MAJOR(g_caps.PixelShaderVersion) < 3) {
        return D3DERR_NOTAVAILABLE;
    }

    const UINT vertex_limit = shader_register_limit(true);
    if((vertex_count != 0 && (vertex_values == nullptr || !valid_shader_range(vertex_first, vertex_count, vertex_limit)))
        || (pixel_count != 0 && (pixel_values == nullptr || !valid_shader_range(pixel_first, pixel_count, k_pixel_registers)))
        || transform_first < -1) {
        return E_INVALIDARG;
    }
    if(transform_first >= 0) {
        const auto first = static_cast<UINT>(transform_first);
        if(!valid_shader_range(first, k_scene_transform_registers, vertex_limit)
            || overlaps(vertex_first, vertex_count, first, k_scene_transform_registers)) {
            return E_INVALIDARG;
        }
    }

    shader::binding pair;
    const HRESULT prepared = shader::prepare_pair(g_context->owner, vertex_id, pixel_id, g_context->device, pair);
    if(FAILED(prepared)) {
        return prepared;
    }

    auto material = std::unique_ptr<geometry_material>(new(std::nothrow) geometry_material {});
    if(material == nullptr) {
        return E_OUTOFMEMORY;
    }
    material->shaders.binding = std::move(pair);
    material->transform_first = transform_first;
    if(vertex_count != 0) {
        material->shaders.vs.set(vertex_first, { vertex_values, vertex_count * 4 });
    }
    if(pixel_count != 0) {
        material->shaders.ps.set(pixel_first, { pixel_values, pixel_count * 4 });
    }
    g_context->pending.material = std::move(material);
    return D3D_OK;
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
    frame_shaders() = {};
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

    return draw_up(g_context->device, static_cast<D3DPRIMITIVETYPE>(primitive), count, vertices, sizeof(diffuse_vertex));
}

HRESULT tw_dx_draw_effect(std::uint64_t token, const void* vertices, UINT count) noexcept
{
    if(!valid_token(token) || g_context->postprocess == nullptr) {
        return E_HANDLE;
    }
    const auto& settings = g_context->pending;
    if(settings.material == nullptr || vertices == nullptr || count == 0 || count > k_max_effect_vertices || count % 3 != 0) {
        return E_INVALIDARG;
    }

    auto* const device = g_context->device;
    const bool profiled = profile_postprocess_callback();
    d3d9::state_scope scope(device);
    profile_scope setup(profile_operation::draw_setup, profiled);
    scope.fvf(k_effect_fvf);
    const bool prepared = prepare_postprocess_draw(scope);
    setup.finish();

    HRESULT result = E_FAIL;
    if(prepared) {
        const profile_scope submission(profile_operation::effect_submit, profiled);
        g_material_scope = &scope;
        result = draw_up(device, D3DPT_TRIANGLELIST, count / 3, vertices, sizeof(effect_vertex));
        g_material_scope = nullptr;
    }

    const profile_scope restore(profile_operation::draw_restore, profiled);
    scope.restore();
    return result;
}

HRESULT tw_dx_capture_mesh(std::uint64_t token, int replace) noexcept
{
    if(!can_request_postprocess(token)) {
        return E_HANDLE;
    }

    g_context->pending_postprocess.capture = replace != 0 ? mesh_capture::replace : mesh_capture::overlay;
    return S_OK;
}

int tw_dx_mesh_deferred(std::uint64_t token) noexcept
{
    return valid_token(token) && g_context->postprocess != nullptr && g_context->postprocess->replaced_by == g_context->owner;
}

HRESULT tw_dx_draw_captured(std::uint64_t token) noexcept
{
    if(!valid_token(token) || g_context->postprocess == nullptr) {
        return E_HANDLE;
    }

    if(!has_postprocess_mesh()) {
        return D3DERR_NOTAVAILABLE;
    }
    if(g_context->pending.material == nullptr) {
        return E_INVALIDARG;
    }

    auto& source = *g_context->postprocess;
    auto* const device = g_context->device;
    const bool profiled = profile_postprocess_callback();
    d3d9::state_scope scope(device);
    profile_scope setup(profile_operation::draw_setup, profiled);
    const bool prepared = prepare_captured_draw(scope, source.mesh);
    setup.finish();

    HRESULT result = E_FAIL;
    if(prepared) {
        const profile_scope submission(profile_operation::mesh_submit, profiled);
        const auto draw = source.mesh.draw;
        g_material_scope = &scope;
        result = draw.replay(device);
        g_material_scope = nullptr;
    }

    {
        const profile_scope restore(profile_operation::draw_restore, profiled);
        scope.restore();
    }
    if(SUCCEEDED(result) && tw_dx_mesh_deferred(token)) {
        source.replacement_drawn = true;
    }
    return result;
}

HRESULT tw_dx_draw_captured_batch(std::uint64_t token, UINT vertex_first, UINT vertex_count, UINT pixel_first, UINT pixel_count,
    const float* values, UINT count, UINT* submitted) noexcept
{
    constexpr UINT max_instances = 64;
    constexpr UINT register_values = 4;
    constexpr auto restore_constants = d3d9::state_scope::constant_restore::always;

    if(submitted == nullptr) {
        return E_INVALIDARG;
    }
    *submitted = 0;
    if(!valid_token(token) || g_context->postprocess == nullptr || registry::find(g_context->owner)->api < k_direct3d_batch_api) {
        return E_HANDLE;
    }

    const auto& source = *g_context->postprocess;
    if(!has_overlay_mesh()) {
        return D3DERR_NOTAVAILABLE;
    }

    const auto valid_instance_range = [](const auto& written, UINT first, UINT count, UINT limit) {
        if(count == 0) {
            return true;
        }
        if(!valid_shader_range(first, count, limit)) {
            return false;
        }
        for(UINT index = first; index < first + count; ++index) {
            if(written.test(index)) {
                return false;
            }
        }
        return true;
    };

    const auto* material = g_context->pending.material.get();
    if(material == nullptr || values == nullptr || count == 0 || count > max_instances || (vertex_count == 0 && pixel_count == 0)
        || !valid_instance_range(material->shaders.vs.written, vertex_first, vertex_count, shader_register_limit(true))
        || !valid_instance_range(material->shaders.ps.written, pixel_first, pixel_count, k_pixel_registers)
        || (material->transform_first >= 0
            && overlaps(vertex_first, vertex_count, static_cast<UINT>(material->transform_first), k_scene_transform_registers))) {
        return E_INVALIDARG;
    }

    const UINT vertex_values = vertex_count * register_values;
    const UINT pixel_values = pixel_count * register_values;
    const UINT instance_values = vertex_values + pixel_values;
    auto* const device = g_context->device;
    const auto epoch = g_device_epoch;
    const auto draw = source.mesh.draw;
    const bool profiled = profile_postprocess_callback();
    d3d9::state_scope scope(device);
    profile_scope setup(profile_operation::draw_setup, profiled);
    const bool prepared = prepare_captured_draw(scope, source.mesh);
    if(prepared) {
        scope.vertex_constants(vertex_first, { values, vertex_values }, restore_constants);
        scope.pixel_constants(pixel_first, { values + vertex_values, pixel_values }, restore_constants);
    }
    setup.finish();

    HRESULT result = prepared && scope.complete() ? S_OK : E_FAIL;
    for(UINT instance = 0; SUCCEEDED(result) && instance < count; ++instance) {
        if(epoch != g_device_epoch || usable_device() != device) {
            result = D3DERR_DEVICELOST;
            break;
        }

        if(instance != 0) {
            const profile_scope constants(profile_operation::batch_constants, profiled);
            const auto* const row = values + instance * instance_values;
            if(vertex_count != 0) {
                result = device->SetVertexShaderConstantF(vertex_first, row, vertex_count);
            }
            if(SUCCEEDED(result) && pixel_count != 0) {
                result = device->SetPixelShaderConstantF(pixel_first, row + vertex_values, pixel_count);
            }
            if(FAILED(result)) {
                break;
            }
        }

        const profile_scope submission(profile_operation::mesh_submit, profiled);
        g_material_scope = &scope;
        result = draw.replay(device);
        g_material_scope = nullptr;
        if(SUCCEEDED(result)) {
            ++*submitted;
        }
    }

    const profile_scope restore(profile_operation::draw_restore, profiled);
    scope.restore();
    return result;
}

HRESULT tw_dx_copy_mesh(int owner, const char* group, const char* name, int index, int* id) noexcept
{
    if(id == nullptr) {
        return E_INVALIDARG;
    }
    *id = 0;
    if(!mesh_access(owner)) {
        return E_ACCESSDENIED;
    }

    auto* const found = engine::channels::find_group(group);
    auto* const channel = name == nullptr ? engine::channels::find_channel_at(found, index) : engine::channels::find_channel(found, name);
    if(!engine::channels::is_concrete(channel)) {
        return E_HANDLE;
    }
    return d3d_bake::copy(owner, channel, *id);
}

HRESULT tw_dx_bake_mesh(int owner, const int* parts, const float* worlds, UINT count, UINT root, int* id) noexcept
{
    if(id == nullptr) {
        return E_INVALIDARG;
    }
    *id = 0;
    if(!mesh_access(owner)) {
        return E_ACCESSDENIED;
    }
    if(parts == nullptr || worlds == nullptr || count == 0 || count > d3d_bake::k_max_parts) {
        return E_INVALIDARG;
    }

    return d3d_bake::build(owner, { parts, count }, { worlds, count * k_matrix_values }, root, *id);
}

int tw_dx_mesh_info(int owner, int id, UINT* counts) noexcept
{
    return counts != nullptr && mesh_access(owner) && d3d_bake::info(owner, id, counts[0], counts[1]);
}

int tw_dx_mesh_release(int owner, int id) noexcept
{
    return mesh_access(owner) && d3d_bake::release(owner, id);
}

HRESULT tw_dx_draw_mesh(std::uint64_t token, int id) noexcept
{
    if(!valid_token(token) || g_context->postprocess == nullptr || !mesh_access(g_context->owner)) {
        return E_HANDLE;
    }
    if(g_context->pending.material == nullptr) {
        return E_INVALIDARG;
    }

    auto* const device = g_context->device;
    const auto epoch = g_device_epoch;
    d3d_bake::buffers mesh {};
    const HRESULT acquired = d3d_bake::acquire(g_context->owner, id, device, mesh);
    if(FAILED(acquired)) {
        return acquired;
    }

    IDirect3DVertexDeclaration9* declaration = nullptr;
    const HRESULT ready = d3d_bake::vertex_declaration(device, declaration);
    if(FAILED(ready)) {
        return ready;
    }

    const bool profiled = profile_postprocess_callback();
    d3d9::state_scope scope(device);
    profile_scope setup(profile_operation::draw_setup, profiled);
    scope.vertex_declaration(declaration);
    if(prepare_postprocess_draw(scope)) {
        scope.stream_source(0, mesh.vertices, 0, mesh.stride);
        scope.indices(mesh.indices);
    }
    setup.finish();

    HRESULT result = E_FAIL;
    if(epoch != g_device_epoch || usable_device() != device) {
        result = D3DERR_DEVICELOST;
    } else if(scope.complete()) {
        const profile_scope submission(profile_operation::mesh_submit, profiled);
        g_material_scope = &scope;
        result = device->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, mesh.vertex_count, 0, mesh.primitive_count);
        g_material_scope = nullptr;
    }

    const profile_scope restore(profile_operation::draw_restore, profiled);
    scope.restore();
    return result;
}

HRESULT tw_dx_draw_captured_instanced(std::uint64_t token, const UINT* layout, const float* values, UINT count) noexcept
{
    if(!valid_token(token) || g_context->postprocess == nullptr || registry::find(g_context->owner)->api < k_direct3d_instancing_api) {
        return E_HANDLE;
    }

    const auto& source = *g_context->postprocess;
    const auto* const material = g_context->pending.material.get();
    auto* const device = g_context->device;
    if(!has_overlay_mesh() || !can_draw_instances(device)) {
        return D3DERR_NOTAVAILABLE;
    }
    if(material == nullptr) {
        return E_INVALIDARG;
    }

    const auto& mesh = source.mesh;
    return submit_instanced_mesh(device, mesh.vertices.get(), mesh.indices.get(), mesh.offset, mesh.stride, mesh.draw,
        layout, values, count, false);
}

HRESULT tw_dx_draw_mesh_instanced(std::uint64_t token, int id, const UINT* layout, const float* values, UINT count) noexcept
{
    if(!valid_token(token) || g_context->postprocess == nullptr || registry::find(g_context->owner)->api < k_direct3d_instancing_api) {
        return E_HANDLE;
    }

    auto* const device = g_context->device;
    if(g_context->postprocess->replaced_by >= 0 || !can_draw_instances(device)) {
        return D3DERR_NOTAVAILABLE;
    }
    if(g_context->pending.material == nullptr) {
        return E_INVALIDARG;
    }

    d3d_bake::buffers mesh {};
    const HRESULT acquired = d3d_bake::acquire(g_context->owner, id, device, mesh);
    if(FAILED(acquired)) {
        return acquired;
    }

    const d3d9::indexed_draw draw { D3DPT_TRIANGLELIST, 0, 0, mesh.vertex_count, 0, mesh.primitive_count, &draw_baked_primitive };
    return submit_instanced_mesh(device, mesh.vertices, mesh.indices, 0, mesh.stride, draw, layout, values, count, true);
}
} // namespace tw::lua::api
