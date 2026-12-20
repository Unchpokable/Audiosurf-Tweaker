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
using tw::lua::d3d_pass::kind;

enum class traffic_branch { outside, traffic, reflection };

struct pass_marker {
    const char* group_name;
    int channel_index;
    const char* channel_name;
    kind pass;
    traffic_branch traffic = traffic_branch::outside;
    const GUID& type = channel_kind::k_channel_caller;
    A3d_ChannelGroup* group = nullptr;
    A3d_Channel* channel = nullptr;
};

constexpr GUID k_if_channel { 0x83783433, 0x179C, 0x4997, { 0xA4, 0xA5, 0xC6, 0xF8, 0x20, 0xCB, 0xFD, 0xB6 } };

// The world marker only limits the scope. Unknown children of this branch stay unknown.
// The traffic markers distinguish mask eligibility without changing the public pass labels.
// Docs/Internal/Plans/Features/LuaD3D/lua-dx-re-report.md §§11.3, 11.10.
pass_marker g_markers[] {
    { "XX_StartHere", 45, "Do_RenderGameWorld", kind::unknown },
    { "RenderCommon", 1, "Do_RenderPlayer", kind::main },
    { "Render_IndustrialTunnel", 3907, "Do_RadialBlurRender", kind::radial },
    { "Render_IndustrialTunnel", 6949, "Do_RenderPlayerCarReflection", kind::reflection },
    { "Render_IndustrialTunnel", 1600, "Do_RenderBloomPass", kind::bloom },
    { "Render_IndustrialTunnel", 6434, "RenderTraffic", kind::unknown, traffic_branch::traffic },
    { "RenderCommon", 152, "If", kind::unknown, traffic_branch::reflection, k_if_channel },
};
pass_marker g_road { "Render_IndustrialTunnel", 523, "Do_RenderRoad", kind::unknown };

std::optional<std::uint32_t> g_revision;
tw::lua::d3d_pass::road_callback g_after_road = nullptr;
thread_local bool g_in_world = false;
thread_local kind g_pass = kind::unknown;
thread_local traffic_branch g_traffic = traffic_branch::outside;

void wrap_pass(A3d_Channel* channel, void* edx, void* user, shim::original_call_fn original) noexcept
{
    const auto& marker = *static_cast<const pass_marker*>(user);
    const bool previous_world = g_in_world;
    const auto previous_pass = g_pass;
    const auto previous_traffic = g_traffic;

    if(marker.traffic != traffic_branch::outside) {
        if(g_in_world && g_traffic != traffic_branch::reflection) {
            g_traffic = marker.traffic;
        }
    }
    else if(marker.pass == kind::unknown) {
        g_in_world = true;
        g_pass = kind::unknown;
        g_traffic = traffic_branch::outside;
    }
    else if(g_in_world && (marker.pass != kind::main || g_pass == kind::unknown)) {
        g_pass = marker.pass;
    }

    original(channel, edx);
    g_traffic = previous_traffic;
    g_pass = previous_pass;
    g_in_world = previous_world;
}

void wrap_road(A3d_Channel* channel, void* edx, void*, shim::original_call_fn original) noexcept
{
    original(channel, edx);
    if(g_in_world && g_pass == kind::unknown && g_traffic == traffic_branch::outside && g_after_road != nullptr) {
        g_after_road();
    }
}

void attach(pass_marker& marker, shim::call_wrapper_fn wrapper = &wrap_pass) noexcept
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
        || !shim::subscribe_wrapper(channel, group, wrapper, &marker)) {
        return;
    }

    marker.group = group;
    marker.channel = channel;
}

void detach(pass_marker& marker) noexcept
{
    if(marker.channel != nullptr) {
        shim::unsubscribe(marker.channel, &marker);
        marker.channel = nullptr;
        marker.group = nullptr;
    }
}
} // namespace

namespace tw::lua::d3d_pass
{
void refresh(bool wanted, road_callback after_road) noexcept
{
    if(!wanted) {
        if(g_revision) {
            clear();
        }
        return;
    }

    const auto revision = groups::revision();
    const bool revision_changed = g_revision != revision;
    if(revision_changed) {
        g_revision = revision;
        for(auto& marker : g_markers) {
            attach(marker);
        }
    }
    if(after_road == nullptr) {
        detach(g_road);
    }
    else if(revision_changed || g_after_road != after_road) {
        attach(g_road, &wrap_road);
    }
    g_after_road = after_road;
}

void forget_group(A3d_ChannelGroup* group) noexcept
{
    if(g_road.group == group) {
        g_road.channel = nullptr;
        g_road.group = nullptr;
    }
    for(auto& marker : g_markers) {
        if(marker.group == group) {
            // The group unload already removed the shim before notifying us.
            marker.group = nullptr;
            marker.channel = nullptr;
        }
    }
}

void clear() noexcept
{
    for(auto& marker : g_markers) {
        detach(marker);
    }
    detach(g_road);
    g_after_road = nullptr;
    g_revision.reset();
}

kind current() noexcept
{
    return g_pass;
}

bool allows_mask_capture() noexcept
{
    if(!g_in_world || g_traffic == traffic_branch::reflection) {
        return false;
    }
    if(g_pass == kind::main) {
        return true;
    }
    if(g_pass != kind::unknown || g_traffic != traffic_branch::traffic) {
        return false;
    }

    // Both branches draw the same geometry. Leave traffic disabled if its exclusion hook is missing.
    return std::ranges::any_of(g_markers, [](const auto& marker) {
        return marker.traffic == traffic_branch::reflection && marker.channel != nullptr;
    });
}

bool allows_postprocess() noexcept
{
    return g_after_road != nullptr && g_road.channel != nullptr && g_pass == kind::unknown && allows_mask_capture();
}
} // namespace tw::lua::d3d_pass
