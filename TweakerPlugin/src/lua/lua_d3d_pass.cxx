#include "pch.hxx"

#include "lua/lua_d3d_pass.hxx"

#include "engine/channel_ref.hxx"
#include "engine/channel_vtable.hxx"

#include "framework/channel_shim.hxx"

namespace
{
namespace channels = tw::engine::channels;
namespace channel_kind = tw::engine::channel_kind;
namespace groups = tw::engine::groups;
namespace shim = tw::framework::channel_shim;
using tw::lua::d3d_pass::k_no_route;
using tw::lua::d3d_pass::kind;
using tw::lua::d3d_pass::postprocess_callbacks;
using tw::lua::d3d_pass::route_id;

enum scope_bit : unsigned {
    world_scope = 1u << 0,
    player_scope = 1u << 1,
    radial_scope = 1u << 2,
    player_reflection_scope = 1u << 3,
    bloom_scope = 1u << 4,
    traffic_scope = 1u << 5,
    traffic_reflection_scope = 1u << 6,
};

struct scope_rule {
    unsigned required;
    unsigned excluded;
};

struct channel_marker {
    const char* group_name;
    int channel_index;
    const char* channel_name;
    unsigned enters = 0;
    kind pass = kind::unknown;
    const GUID& type = channel_kind::k_channel_caller;
    A3d_ChannelGroup* group = nullptr;
    A3d_Channel* channel = nullptr;
    bool route_destination = false;
};

struct mesh_source {
    std::string_view group;
    int object;
    int geometry;
};

struct postprocess_route {
    scope_rule capture;
    unsigned required_markers;
    channel_marker& destination;
    scope_rule execute;
    std::span<const mesh_source> meshes;
};

struct render_scope {
    unsigned active = 0;
    kind pass = kind::unknown;
    route_id route = k_no_route;
    bool allow_postprocess = false;
};

constexpr GUID k_if_channel { 0x83783433, 0x179C, 0x4997, { 0xA4, 0xA5, 0xC6, 0xF8, 0x20, 0xCB, 0xFD, 0xB6 } };
constexpr unsigned k_secondary_scopes = radial_scope | player_reflection_scope | bloom_scope;
constexpr unsigned k_traffic_exclusions = player_scope | k_secondary_scopes | traffic_reflection_scope;
constexpr scope_rule k_main_traffic { world_scope | traffic_scope, k_traffic_exclusions };

// Render markers and traffic/reflection: lua-dx-re-report.md §§11.3, 11.10.
channel_marker g_scope_markers[] {
    { "XX_StartHere", 45, "Do_RenderGameWorld", world_scope },
    { "RenderCommon", 1, "Do_RenderPlayer", player_scope, kind::main },
    { "Render_IndustrialTunnel", 3907, "Do_RadialBlurRender", radial_scope, kind::radial },
    { "Render_IndustrialTunnel", 6949, "Do_RenderPlayerCarReflection", player_reflection_scope, kind::reflection },
    { "Render_IndustrialTunnel", 1600, "Do_RenderBloomPass", bloom_scope, kind::bloom },
    { "Render_IndustrialTunnel", 6434, "RenderTraffic", traffic_scope },
    { "RenderCommon", 152, "If", traffic_reflection_scope, kind::unknown, k_if_channel },
};
channel_marker g_road { "Render_IndustrialTunnel", 523, "Do_RenderRoad" };

// Only retain mutable D3D resources for meshes whose lifetime and writes were checked on this route.
constexpr mesh_source k_traffic_meshes[] { { "RenderCommon.cgr", 4339, 4368 } };

constexpr postprocess_route k_postprocess_routes[] {
    // The road writes the depth that occludes traffic. A verified reflection marker is mandatory
    // because that branch can draw the same traffic geometry.
    {
        .capture = k_main_traffic,
        .required_markers = traffic_reflection_scope,
        .destination = g_road,
        .execute = { world_scope, k_traffic_exclusions | traffic_scope },
        .meshes = k_traffic_meshes,
    },
};

std::optional<std::uint32_t> g_revision;
unsigned g_attached_scopes = 0;
postprocess_callbacks g_postprocess;
thread_local render_scope g_scope;

bool matches(scope_rule rule, unsigned scopes) noexcept
{
    return (scopes & rule.required) == rule.required && (scopes & rule.excluded) == 0;
}

bool route_ready(const postprocess_route& route) noexcept
{
    return route.destination.channel != nullptr && (g_attached_scopes & route.required_markers) == route.required_markers;
}

route_id select_route() noexcept
{
    if(!g_scope.allow_postprocess || g_postprocess.dispatch == nullptr) {
        return k_no_route;
    }

    route_id selected = k_no_route;
    for(route_id id = 0; id < std::size(k_postprocess_routes); ++id) {
        const auto& route = k_postprocess_routes[id];
        if(route_ready(route) && matches(route.capture, g_scope.active)) {
            if(selected != k_no_route) {
                return k_no_route;
            }

            selected = id;
        }
    }

    return selected;
}

void dispatch_at(const channel_marker& marker) noexcept
{
    if(!marker.route_destination || !g_scope.allow_postprocess || g_postprocess.dispatch == nullptr) {
        return;
    }

    for(route_id id = 0; id < std::size(k_postprocess_routes); ++id) {
        const auto& route = k_postprocess_routes[id];
        if(&route.destination == &marker && route_ready(route) && matches(route.execute, g_scope.active)) {
            g_postprocess.dispatch(id);
        }
    }
}

void wrap_marker(A3d_Channel* channel, void* edx, void* user, shim::original_call_fn original) noexcept
{
    const auto& marker = *static_cast<const channel_marker*>(user);
    const auto previous = g_scope;
    const bool enters_world = marker.enters == world_scope;
    const bool outer_world = enters_world && (previous.active & world_scope) == 0;

    if(enters_world) {
        g_scope = { world_scope, kind::unknown, k_no_route, outer_world };
        g_scope.route = select_route();
    }
    else if(marker.enters != 0 && (g_scope.active & world_scope) != 0) {
        g_scope.active |= marker.enters;
        if(marker.pass != kind::unknown && (marker.pass != kind::main || g_scope.pass == kind::unknown)) {
            g_scope.pass = marker.pass;
        }

        g_scope.route = select_route();
    }

    original(channel, edx);
    if(enters_world) {
        dispatch_at(marker);
        if(outer_world && g_postprocess.finish_world != nullptr) {
            g_postprocess.finish_world();
        }

        g_scope = previous;
        return;
    }

    g_scope = previous;
    dispatch_at(marker);
}

void attach(channel_marker& marker) noexcept
{
    if(marker.channel != nullptr) {
        return;
    }

    auto* const group = channels::find_group(marker.group_name);
    auto* const channel = channels::find_channel_at(group, marker.channel_index);
    const char* const name = channels::name_of(channel);
    if(name == nullptr || std::strcmp(name, marker.channel_name) != 0 || !channels::is_concrete(channel)
        || !channel_kind::is_type(channel, marker.type)
        || !tw::engine::vtable::slot_is_code(channel, sizeof(void*))
        || !shim::subscribe_wrapper(channel, group, &wrap_marker, &marker)) {
        return;
    }

    marker.group = group;
    marker.channel = channel;
    g_attached_scopes |= marker.enters;
}

void forget_marker(channel_marker& marker) noexcept
{
    marker.channel = nullptr;
    marker.group = nullptr;
    g_attached_scopes &= ~marker.enters;
}

void detach(channel_marker& marker) noexcept
{
    if(marker.channel != nullptr) {
        shim::unsubscribe(marker.channel, &marker);
        forget_marker(marker);
    }
}
} // namespace

namespace tw::lua::d3d_pass
{
void refresh(bool wanted, postprocess_callbacks postprocess) noexcept
{
    if(!wanted) {
        if(g_revision) {
            clear();
        }
        return;
    }

    const auto revision = groups::revision();
    const bool revision_changed = g_revision != revision;
    const bool routes_changed = (g_postprocess.dispatch == nullptr) != (postprocess.dispatch == nullptr);
    g_postprocess = postprocess;
    if(revision_changed) {
        g_revision = revision;
        for(auto& marker : g_scope_markers) {
            attach(marker);
        }
    }

    if(revision_changed || routes_changed) {
        for(const auto& route : k_postprocess_routes) {
            auto& destination = route.destination;
            destination.route_destination = postprocess.dispatch != nullptr;
            if(destination.route_destination) {
                attach(destination);
            }
            else if(destination.enters == 0) {
                detach(destination);
            }
        }
    }
}

void forget_group(A3d_ChannelGroup* group) noexcept
{
    // Group unload has already retired the shims.
    for(auto& marker : g_scope_markers) {
        if(marker.group == group) {
            forget_marker(marker);
        }
    }
    for(const auto& route : k_postprocess_routes) {
        if(route.destination.group == group) {
            forget_marker(route.destination);
        }
    }
}

void clear() noexcept
{
    for(auto& marker : g_scope_markers) {
        detach(marker);
    }
    for(const auto& route : k_postprocess_routes) {
        detach(route.destination);
        route.destination.route_destination = false;
    }

    g_postprocess = {};
    g_revision.reset();
}

kind current() noexcept
{
    return g_scope.pass;
}

bool allows_mask_capture() noexcept
{
    if(!matches({ world_scope, traffic_reflection_scope }, g_scope.active)) {
        return false;
    }

    return g_scope.pass == kind::main
        || ((g_attached_scopes & traffic_reflection_scope) != 0 && matches(k_main_traffic, g_scope.active));
}

std::size_t postprocess_route_count() noexcept
{
    return std::size(k_postprocess_routes);
}

route_id current_postprocess_route() noexcept
{
    const auto id = g_scope.route;
    return id != k_no_route && route_ready(k_postprocess_routes[id]) ? id : k_no_route;
}

bool supports_mesh_capture(route_id route, A3d_Channel* object, std::string_view geometry_group, int geometry) noexcept
{
    if(route >= std::size(k_postprocess_routes) || object == nullptr) {
        return false;
    }

    int object_index = -1;
    const char* const object_group = channels::address_of(object, object_index);
    if(object_group == nullptr) {
        return false;
    }

    const auto basename_matches = [](std::string_view path, std::string_view name) {
        const auto basename = path.substr(path.find_last_of("/\\") + 1);
        return basename.size() == name.size() && _strnicmp(basename.data(), name.data(), name.size()) == 0;
    };
    return std::ranges::any_of(k_postprocess_routes[route].meshes, [&](const mesh_source& source) {
        return source.geometry == geometry && source.object == object_index && basename_matches(geometry_group, source.group)
            && basename_matches(object_group, source.group);
    });
}
} // namespace tw::lua::d3d_pass
