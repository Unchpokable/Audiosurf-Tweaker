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
using tw::lua::d3d_pass::mesh_capture_policy;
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
    road_surface_scope = 1u << 7,
    lane_lines_scope = 1u << 8,
    shoulder_lines_scope = 1u << 9,
    puzzle_blocks_scope = 1u << 10,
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
    bool capture_object_data = false;
    const mesh_source* replacement_mesh = nullptr;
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
constexpr unsigned k_world_stage_exclusions = k_secondary_scopes | traffic_reflection_scope | traffic_scope;
constexpr scope_rule k_main_traffic { world_scope | traffic_scope, k_traffic_exclusions };
constexpr scope_rule k_world_execute { world_scope, k_world_stage_exclusions };

// Render markers and traffic/reflection: lua-dx-re-report.md §§11.3, 11.10, 11.12.
// Road surface, lane, shoulder and puzzle entries are scoped by their own branches. Every
// PlayerCarType main model branch and Portal Mode are reached through the main player marker.
channel_marker g_world_marker { "XX_StartHere", 45, "Do_RenderGameWorld", world_scope };
channel_marker g_player_marker { "RenderCommon", 1, "Do_RenderPlayer", player_scope, kind::main };
channel_marker g_radial_marker { "Render_IndustrialTunnel", 3907, "Do_RadialBlurRender", radial_scope, kind::radial };
channel_marker g_player_reflection_marker {
    "Render_IndustrialTunnel", 6949, "Do_RenderPlayerCarReflection", player_reflection_scope, kind::reflection
};
channel_marker g_bloom_marker { "Render_IndustrialTunnel", 1600, "Do_RenderBloomPass", bloom_scope, kind::bloom };
channel_marker g_traffic_marker { "Render_IndustrialTunnel", 6434, "RenderTraffic", traffic_scope };
channel_marker g_traffic_reflection_marker { "RenderCommon", 152, "If", traffic_reflection_scope, kind::unknown, k_if_channel };
channel_marker g_road_surface { "Render_IndustrialTunnel", 144, "Do_RenderRoadSurface", road_surface_scope };
channel_marker g_lane_lines { "Render_IndustrialTunnel", 1027, "Do_LaneLines", lane_lines_scope };
channel_marker g_shoulder_lines { "Render_IndustrialTunnel", 967, "Do_ShoulderLines", shoulder_lines_scope };
channel_marker g_puzzle_blocks { "Render_IndustrialTunnel", 1920, "Do_RenderPuzzleBlocks", puzzle_blocks_scope };
channel_marker g_road { "Render_IndustrialTunnel", 523, "Do_RenderRoad" };

channel_marker* g_scope_markers[] {
    &g_world_marker,
    &g_player_marker,
    &g_radial_marker,
    &g_player_reflection_marker,
    &g_bloom_marker,
    &g_traffic_marker,
    &g_traffic_reflection_marker,
    &g_road_surface,
    &g_lane_lines,
    &g_shoulder_lines,
    &g_puzzle_blocks,
};

// Replacing the original draw changes scene composition. Only the traffic pair was checked for this.
constexpr mesh_source k_traffic_replacement { "RenderCommon.cgr", 4339, 4368 };

constexpr postprocess_route k_postprocess_routes[] {
    // At the shared Do_RenderRoad exit, finish the road color before blending deferred traffic.
    // Tune_Wall geometry is streamed and is not included in the capture/replace mesh list.
    {
        .capture = { world_scope | road_surface_scope, k_world_stage_exclusions },
        .required_markers = road_surface_scope,
        .destination = g_road,
        .execute = k_world_execute,
    },
    // The road writes the depth that occludes traffic. A verified reflection marker is mandatory
    // because that branch can draw the same traffic geometry.
    {
        .capture = k_main_traffic,
        .required_markers = traffic_reflection_scope,
        .destination = g_road,
        .execute = { world_scope, k_traffic_exclusions | traffic_scope },
        .replacement_mesh = &k_traffic_replacement,
    },
    // Lane and shoulder line objects are isolated by their Do_LaneLines / Do_ShoulderLines calls.
    {
        .capture = { world_scope | lane_lines_scope, k_world_stage_exclusions },
        .required_markers = lane_lines_scope,
        .destination = g_lane_lines,
        .execute = k_world_execute,
    },
    {
        .capture = { world_scope | shoulder_lines_scope, k_world_stage_exclusions },
        .required_markers = shoulder_lines_scope,
        .destination = g_shoulder_lines,
        .execute = k_world_execute,
    },
    // Player main model: all PlayerCarType branches and Portal Mode are under the main player
    // marker; reflection and radial blur use separate entries. The marker exit is after the car
    // and before thrusters, blocks and tiles.
    {
        .capture = { world_scope | player_scope, k_world_stage_exclusions },
        .required_markers = player_scope,
        .destination = g_player_marker,
        .execute = k_world_execute,
        .capture_object_data = true,
    },
    // Puzzle tile grid and transition blocks: #1920 covers all four Tune_Forest batch objects and
    // RenderCommon::Do_RenderTransitionBlocks in both presets; the bloom pre-pass is outside it.
    // Tune_Forest geometry is dynamic and is not included in the capture/replace mesh list.
    {
        .capture = { world_scope | puzzle_blocks_scope, k_world_stage_exclusions },
        .required_markers = puzzle_blocks_scope,
        .destination = g_puzzle_blocks,
        .execute = k_world_execute,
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
        for(auto* marker : g_scope_markers) {
            attach(*marker);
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
    for(auto* marker : g_scope_markers) {
        if(marker->group == group) {
            forget_marker(*marker);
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
    for(auto* marker : g_scope_markers) {
        detach(*marker);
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

mesh_capture_policy mesh_policy(route_id route, A3d_Channel* object, A3d_Channel* geometry,
    std::string_view geometry_group, int geometry_index) noexcept
{
    if(route >= std::size(k_postprocess_routes)) {
        return mesh_capture_policy::none;
    }

    const auto& definition = k_postprocess_routes[route];
    if(definition.capture_object_data) {
        // Procedural subclasses can rewrite the same buffers even when the vertex format matches.
        return channel_kind::is_type(geometry, OBJECTDATA_CHANNEL_GUID) ? mesh_capture_policy::overlay : mesh_capture_policy::none;
    }

    const auto* const source = definition.replacement_mesh;
    if(source == nullptr || object == nullptr || geometry_index != source->geometry) {
        return mesh_capture_policy::none;
    }

    int object_index = -1;
    const char* const object_group = channels::address_of(object, object_index);
    if(object_group == nullptr || object_index != source->object) {
        return mesh_capture_policy::none;
    }

    const auto basename_matches = [](std::string_view path, std::string_view name) {
        const auto basename = path.substr(path.find_last_of("/\\") + 1);
        return basename.size() == name.size() && _strnicmp(basename.data(), name.data(), name.size()) == 0;
    };
    return basename_matches(geometry_group, source->group) && basename_matches(object_group, source->group)
        ? mesh_capture_policy::replace : mesh_capture_policy::none;
}
} // namespace tw::lua::d3d_pass
