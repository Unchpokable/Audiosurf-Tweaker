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

struct pass_marker {
    const char* group_name;
    int channel_index;
    const char* channel_name;
    kind pass;
    A3d_ChannelGroup* group = nullptr;
    A3d_Channel* channel = nullptr;
};

// The world marker only limits the scope. Unknown children of this branch stay unknown.
// Docs/Internal/Plans/Features/LuaD3D/lua-dx-re-report.md §11.3.
pass_marker g_markers[] {
    { "XX_StartHere", 45, "Do_RenderGameWorld", kind::unknown },
    { "RenderCommon", 1, "Do_RenderPlayer", kind::main },
    { "Render_IndustrialTunnel", 3907, "Do_RadialBlurRender", kind::radial },
    { "Render_IndustrialTunnel", 6949, "Do_RenderPlayerCarReflection", kind::reflection },
    { "Render_IndustrialTunnel", 1600, "Do_RenderBloomPass", kind::bloom },
};

std::optional<std::uint32_t> g_revision;
thread_local bool g_in_world = false;
thread_local kind g_pass = kind::unknown;

void wrap_pass(A3d_Channel* channel, void* edx, void* user, shim::original_call_fn original) noexcept
{
    const auto pass = static_cast<const pass_marker*>(user)->pass;
    const bool previous_world = g_in_world;
    const auto previous_pass = g_pass;

    if(pass == kind::unknown) {
        g_in_world = true;
        g_pass = kind::unknown;
    }
    else if(g_in_world && (pass != kind::main || g_pass == kind::unknown)) {
        g_pass = pass;
    }

    original(channel, edx);
    g_pass = previous_pass;
    g_in_world = previous_world;
}

void attach(pass_marker& marker) noexcept
{
    if(marker.channel != nullptr) {
        return;
    }

    auto* const group = channels::find_group(marker.group_name);
    auto* const channel = channels::find_channel_at(group, marker.channel_index);
    const char* const name = channels::name_of(channel);
    if(name == nullptr || std::strcmp(name, marker.channel_name) != 0 || !channels::is_concrete(channel)
        || !channel_kind::is_type(channel, channel_kind::k_channel_caller)
        || !tw::engine::vtable::slot_is_code(channel, sizeof(void*))
        || !shim::subscribe_wrapper(channel, group, &wrap_pass, &marker)) {
        return;
    }

    marker.group = group;
    marker.channel = channel;
}
} // namespace

namespace tw::lua::d3d_pass
{
void refresh(bool wanted) noexcept
{
    if(!wanted) {
        if(g_revision) {
            clear();
        }
        return;
    }

    const auto revision = groups::revision();
    if(g_revision == revision) {
        return;
    }
    g_revision = revision;

    for(auto& marker : g_markers) {
        attach(marker);
    }
}

void forget_group(A3d_ChannelGroup* group) noexcept
{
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
        if(marker.channel != nullptr) {
            shim::unsubscribe(marker.channel, &marker);
            marker.channel = nullptr;
            marker.group = nullptr;
        }
    }
    g_revision.reset();
}

kind current() noexcept
{
    return g_pass;
}
} // namespace tw::lua::d3d_pass
