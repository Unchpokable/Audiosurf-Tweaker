#include "pch.hxx"

#include "lua/lua_vm.hxx"

#include "lua/api/api_channels.hxx"
#include "lua/api/api_core.hxx"
#include "lua/api/api_hooks.hxx"
#include "lua/api/api_hud.hxx"
#include "lua/api/api_storage.hxx"
#include "lua/api/api_ui.hxx"
#include "lua/lua_d3d.hxx"
#include "lua/lua_prelude.hxx"
#include "lua/lua_shader.hxx"

#include "plugin/diagnostics.hxx"
#include "plugin/paths.hxx"

namespace
{
struct entry_point {
    const char* name;
    void* address;
};

// Registry references to the prelude's exports, indexed by vm::fn.
constexpr const char* k_export_names[] = {
    "dispatch_frame",
    "dispatch_tick",
    "dispatch_post_tick",
    "dispatch_call",
    "dispatch_state",
    "dispatch_graph",
    "unload_owner",
    "run_script",
    "reorder",
    "dispatch_ui",
    "dispatch_dx_frame",
    "dispatch_dx_draw",
};

// **The C side of the ABI, and the only list of it.** Every function a script can reach, by the name
// the prelude binds it under (tw.abi, prelude/abi.lua), which is its C name.
//
// Keyed by name rather than by position, and checked in both directions when the prelude starts: a
// name here that the prelude has no signature for, or one the prelude binds that is missing here,
// stops the VM from starting, with the name in the error. What used to break silently - inserting an
// entry mid-list shifted everything after it onto the wrong signature - now cannot. Order is free;
// entries are grouped by the module that defines them.
#define TW_LUA_ENTRY(function) { #function, reinterpret_cast<void*>(&tw::lua::api::function) }

const entry_point k_entry_points[] = {
    TW_LUA_ENTRY(tw_dx_access),
    TW_LUA_ENTRY(tw_dx_object_access),
    TW_LUA_ENTRY(tw_dx_geometry_access),
    TW_LUA_ENTRY(tw_dx_on_draw),
    TW_LUA_ENTRY(tw_dx_listening),
    TW_LUA_ENTRY(tw_dx_begin),
    TW_LUA_ENTRY(tw_dx_end),
    TW_LUA_ENTRY(tw_dx_finish_draw),
    TW_LUA_ENTRY(tw_dx_render_pass),
    TW_LUA_ENTRY(tw_dx_geometry),
    TW_LUA_ENTRY(tw_dx_texture_stage),
    TW_LUA_ENTRY(tw_dx_target_create),
    TW_LUA_ENTRY(tw_dx_target_release),
    TW_LUA_ENTRY(tw_dx_target_info),
    TW_LUA_ENTRY(tw_dx_capture_mask),
    TW_LUA_ENTRY(tw_dx_mask_info),
    TW_LUA_ENTRY(tw_dx_target_begin),
    TW_LUA_ENTRY(tw_dx_target_end),
    TW_LUA_ENTRY(tw_dx_target_clear),
    TW_LUA_ENTRY(tw_dx_bind_texture),
    TW_LUA_ENTRY(tw_dx_draw_fullscreen),
    TW_LUA_ENTRY(tw_dx_render_state),
    TW_LUA_ENTRY(tw_dx_sampler_state),
    TW_LUA_ENTRY(tw_dx_max_anisotropy),
    TW_LUA_ENTRY(tw_dx_compile_shader),
    TW_LUA_ENTRY(tw_dx_shader_poll),
    TW_LUA_ENTRY(tw_dx_shader_cancel),
    TW_LUA_ENTRY(tw_dx_shader_discard),
    TW_LUA_ENTRY(tw_dx_shader),
    TW_LUA_ENTRY(tw_dx_shader_constants),
    TW_LUA_ENTRY(tw_dx_shader_pair),
    TW_LUA_ENTRY(tw_dx_diffuse),
    TW_LUA_ENTRY(tw_dx_draw_up),
    TW_LUA_ENTRY(tw_dx_draw_effect),
    TW_LUA_ENTRY(tw_dx_capture_mesh),
    TW_LUA_ENTRY(tw_dx_mesh_deferred),
    TW_LUA_ENTRY(tw_dx_draw_captured),
    TW_LUA_ENTRY(tw_dx_draw_captured_batch),
    TW_LUA_ENTRY(tw_dx_copy_mesh),
    TW_LUA_ENTRY(tw_dx_bake_mesh),
    TW_LUA_ENTRY(tw_dx_mesh_info),
    TW_LUA_ENTRY(tw_dx_mesh_release),
    TW_LUA_ENTRY(tw_dx_draw_mesh),
    TW_LUA_ENTRY(tw_dx_draw_captured_instanced),
    TW_LUA_ENTRY(tw_dx_draw_mesh_instanced),

    // api_core
    TW_LUA_ENTRY(tw_script_enter),
    TW_LUA_ENTRY(tw_script_leave),
    TW_LUA_ENTRY(tw_script_order),
    TW_LUA_ENTRY(tw_script_file),
    TW_LUA_ENTRY(tw_diag),
    TW_LUA_ENTRY(tw_log),
    TW_LUA_ENTRY(tw_notify),
    TW_LUA_ENTRY(tw_engine_ready),
    TW_LUA_ENTRY(tw_can_write),
    TW_LUA_ENTRY(tw_state),
    TW_LUA_ENTRY(tw_state_name),
    TW_LUA_ENTRY(tw_ready),
    TW_LUA_ENTRY(tw_graph_revision),
    TW_LUA_ENTRY(tw_group_count),
    TW_LUA_ENTRY(tw_group_name),
    TW_LUA_ENTRY(tw_group_loaded),
    TW_LUA_ENTRY(tw_frame),
    TW_LUA_ENTRY(tw_dt),
    TW_LUA_ENTRY(tw_ease),
    TW_LUA_ENTRY(tw_ease_count),
    TW_LUA_ENTRY(tw_ease_name),

    // api_channels
    TW_LUA_ENTRY(tw_channel_resolve),
    TW_LUA_ENTRY(tw_channel_resolve_at),
    TW_LUA_ENTRY(tw_ref_free),
    TW_LUA_ENTRY(tw_kind_name),
    TW_LUA_ENTRY(tw_channel_get),
    TW_LUA_ENTRY(tw_channel_set),
    TW_LUA_ENTRY(tw_channel_text),
    TW_LUA_ENTRY(tw_channel_vector),
    TW_LUA_ENTRY(tw_channel_set_vector),
    TW_LUA_ENTRY(tw_channel_matrix),
    TW_LUA_ENTRY(tw_channel_set_matrix),
    TW_LUA_ENTRY(tw_channel_live),
    TW_LUA_ENTRY(tw_array_read),
    TW_LUA_ENTRY(tw_array_read_vector),
    TW_LUA_ENTRY(tw_array_write),
    TW_LUA_ENTRY(tw_array_write_vector),
    TW_LUA_ENTRY(tw_array_rows),

    // api_hooks
    TW_LUA_ENTRY(tw_on_call),
    TW_LUA_ENTRY(tw_on_call_at),
    TW_LUA_ENTRY(tw_mute),
    TW_LUA_ENTRY(tw_mute_at),
    TW_LUA_ENTRY(tw_mute_set),

    // api_hud
    TW_LUA_ENTRY(tw_theme_count),
    TW_LUA_ENTRY(tw_theme_name),
    TW_LUA_ENTRY(tw_theme_color),
    TW_LUA_ENTRY(tw_font_count),
    TW_LUA_ENTRY(tw_font_name),
    TW_LUA_ENTRY(tw_hud_text),
    TW_LUA_ENTRY(tw_hud_text_sized),
    TW_LUA_ENTRY(tw_hud_text_font),
    TW_LUA_ENTRY(tw_hud_text_glow),
    TW_LUA_ENTRY(tw_hud_measure),
    TW_LUA_ENTRY(tw_hud_measure_font),
    TW_LUA_ENTRY(tw_hud_rect),
    TW_LUA_ENTRY(tw_hud_rect_corners),
    TW_LUA_ENTRY(tw_hud_rect_glow),
    TW_LUA_ENTRY(tw_hud_rect_gradient),
    TW_LUA_ENTRY(tw_hud_line),
    TW_LUA_ENTRY(tw_hud_polyline),
    TW_LUA_ENTRY(tw_hud_gradient_polyline),
    TW_LUA_ENTRY(tw_hud_icon),
    TW_LUA_ENTRY(tw_hud_metric),
    TW_LUA_ENTRY(tw_hud_widget_rect),
    TW_LUA_ENTRY(tw_hud_occupied),
    TW_LUA_ENTRY(tw_hud_claim),
    TW_LUA_ENTRY(tw_hud_place),

    // api_ui
    TW_LUA_ENTRY(tw_ui_tab),
    TW_LUA_ENTRY(tw_ui_add),
    TW_LUA_ENTRY(tw_ui_range),
    TW_LUA_ENTRY(tw_ui_options),
    TW_LUA_ENTRY(tw_ui_items),
    TW_LUA_ENTRY(tw_ui_height),
    TW_LUA_ENTRY(tw_ui_get),
    TW_LUA_ENTRY(tw_ui_set),
    TW_LUA_ENTRY(tw_ui_text),
    TW_LUA_ENTRY(tw_ui_flags),
    TW_LUA_ENTRY(tw_ui_tab_visible),
    TW_LUA_ENTRY(tw_ui_next_event),

    // api_storage
    TW_LUA_ENTRY(tw_storage_read),
    TW_LUA_ENTRY(tw_storage_write),
    TW_LUA_ENTRY(tw_storage_read_json),
    TW_LUA_ENTRY(tw_storage_write_json),
    TW_LUA_ENTRY(tw_storage_exists),
    TW_LUA_ENTRY(tw_storage_remove),
    TW_LUA_ENTRY(tw_storage_list),
    TW_LUA_ENTRY(tw_storage_error),
};

#undef TW_LUA_ENTRY

lua_State* g_lua = nullptr;
int g_traceback_ref = LUA_NOREF;
int g_loading_owner = -1;

// tw.api_version, read once the prelude has run (it is the only place the number is written down).
int g_api_version = 0;
std::string g_last_error;

std::array<int, std::size(k_export_names)> g_exports = [] {
    std::array<int, std::size(k_export_names)> refs {};
    refs.fill(LUA_NOREF);
    return refs;
}();

// Runs every prelude section against one private table, which arrives holding the entry points and
// leaves holding the exports. Leaves nothing on the stack either way.
bool run_prelude(lua_State* lua) noexcept
{
    lua_newtable(lua); // S
    const int shared = lua_gettop(lua);

    lua_createtable(lua, 0, static_cast<int>(std::size(k_entry_points)));
    for(const entry_point& entry : k_entry_points) {
        lua_pushlightuserdata(lua, entry.address);
        lua_setfield(lua, -2, entry.name);
    }
    lua_setfield(lua, shared, "ptrs");

    // These accept or return a Lua value on the stack, which cannot cross the numeric FFI ABI.
    lua_pushcfunction(lua, tw::lua::api::dx_set_postprocess_data);
    lua_setfield(lua, shared, "dx_set_postprocess_data");
    lua_pushcfunction(lua, tw::lua::api::dx_postprocess_data);
    lua_setfield(lua, shared, "dx_postprocess_data");
    lua_pushcfunction(lua, tw::lua::api::dx_captured_world);
    lua_setfield(lua, shared, "dx_captured_world");

    for(const tw::lua::prelude::section& section : tw::lua::prelude::sections()) {
        if(luaL_loadbuffer(lua, section.source.data(), section.source.size(), section.chunk_name) != 0) {
            tw::lua::vm::set_error("prelude", lua_tostring(lua, -1));
            lua_settop(lua, shared - 1);
            return false;
        }

        lua_pushvalue(lua, shared);
        if(lua_pcall(lua, 1, 0, 0) != 0) {
            tw::lua::vm::set_error("prelude", lua_tostring(lua, -1));
            lua_settop(lua, shared - 1);
            return false;
        }
    }

    lua_getfield(lua, shared, "exports");
    if(!lua_istable(lua, -1)) {
        tw::lua::vm::set_error("prelude", "no exports table");
        lua_settop(lua, shared - 1);
        return false;
    }

    for(std::size_t i = 0; i < std::size(k_export_names); ++i) {
        lua_getfield(lua, -1, k_export_names[i]);
        if(!lua_isfunction(lua, -1)) {
            tw::lua::vm::set_error("prelude", (std::string("export missing: ") + k_export_names[i]).c_str());
            lua_settop(lua, shared - 1);
            return false;
        }
        g_exports[i] = luaL_ref(lua, LUA_REGISTRYINDEX);
    }

    lua_settop(lua, shared - 1);
    return true;
}

// The whole file, read through the wide path. luaL_loadfile would have been one call, but it opens the
// file with fopen and a narrow name - which cannot spell a path the ANSI code page does not cover, and
// the scripts folder now sits under the game's install, wherever that is.
} // namespace

namespace tw::lua::vm
{
bool initialize() noexcept
{
    if(g_lua != nullptr) {
        return true;
    }

    lua_State* lua = luaL_newstate();
    if(lua == nullptr) {
        set_error("luaL_newstate", "out of memory");
        return false;
    }

    luaL_openlibs(lua);

    // Capture debug.traceback before the prelude's sandbox section removes the table it lives in - error reports
    // without a traceback are much harder to act on, and the script never needs the capability.
    lua_getglobal(lua, "debug");
    if(lua_istable(lua, -1)) {
        lua_getfield(lua, -1, "traceback");
        if(lua_isfunction(lua, -1)) {
            g_traceback_ref = luaL_ref(lua, LUA_REGISTRYINDEX);
        }
        else {
            lua_pop(lua, 1);
        }
    }
    lua_pop(lua, 1);

    if(!run_prelude(lua)) {
        lua_close(lua);
        g_traceback_ref = LUA_NOREF;
        g_exports.fill(LUA_NOREF);
        return false;
    }

    // The sandbox is the prelude's last section now (tw.sandbox, prelude/sandbox.lua), so it has already
    // run. What is left to take from the prelude is the version it declares - its only definition.
    lua_getglobal(lua, "tw");
    lua_getfield(lua, -1, "api_version");
    g_api_version = static_cast<int>(lua_tointeger(lua, -1));
    lua_pop(lua, 2);

    g_lua = lua;
    return true;
}

void shutdown() noexcept
{
    if(g_lua == nullptr) {
        return;
    }

    lua_close(g_lua);
    g_lua = nullptr;
    g_traceback_ref = LUA_NOREF;
    g_exports.fill(LUA_NOREF);
}

lua_State* state() noexcept
{
    return g_lua;
}

int api_version() noexcept
{
    return g_lua != nullptr ? g_api_version : 0;
}

bool push(fn which) noexcept
{
    const int ref = g_exports[static_cast<std::size_t>(which)];
    if(g_lua == nullptr || ref == LUA_NOREF) [[unlikely]] {
        return false;
    }

    lua_rawgeti(g_lua, LUA_REGISTRYINDEX, ref);
    return true;
}

int push_traceback() noexcept
{
    if(g_lua == nullptr || g_traceback_ref == LUA_NOREF) {
        return 0;
    }

    lua_rawgeti(g_lua, LUA_REGISTRYINDEX, g_traceback_ref);
    return lua_gettop(g_lua);
}

// Each script gets its own globals table chained to _G, so two scripts declaring the same global do
// not overwrite each other; reads still fall through to the shared `tw`.
//
// `owner` is stamped into that environment as __tw_owner, which is how every registration the script
// makes - now or from a callback minutes later - is attributed back to it. See caller_owner in the
// prelude's tw.core.
int loading_owner() noexcept
{
    return g_loading_owner;
}

bool run_source(const std::filesystem::path& path, std::string_view source, int owner, bool direct3d, std::string& error) noexcept
{
    if(g_lua == nullptr) {
        error = "the VM is not running";
        return false;
    }

    // "@name" is what luaL_loadfile would have used, minus the directory: every script lives in the same
    // folder, and an error line that repeats the whole install path in the Scripts tab is noise.
    const std::string chunk_name = "@" + tw::plugin::paths::to_utf8(path.filename());

    lua_State* const lua = g_lua;
    const int base = lua_gettop(lua);

    // The prelude runs the body (registration window open, its own traceback), so what is pushed here
    // is run_script and the chunk as its argument. The outer pcall only catches the prelude failing.
    if(!push(fn::run_script)) {
        error = "the prelude has no run_script";
        return false;
    }

    if(luaL_loadbuffer(lua, source.data(), source.size(), chunk_name.c_str()) != 0) {
        error = lua_tostring(lua, -1);
        lua_settop(lua, base);
        return false;
    }

    // Per-script globals chained to _G: writes stay local to the script, reads still find `tw`.
    lua_newtable(lua); // env
    lua_pushinteger(lua, owner);
    lua_setfield(lua, -2, "__tw_owner");
    lua_newtable(lua); // metatable
    lua_pushvalue(lua, LUA_GLOBALSINDEX);
    lua_setfield(lua, -2, "__index");
    lua_setmetatable(lua, -2);
    lua_setfenv(lua, -2);

    lua_pushboolean(lua, direct3d);
    const int previous_owner = std::exchange(g_loading_owner, owner);
    const int result = lua_pcall(lua, 2, 1, 0);
    g_loading_owner = previous_owner;
    if(result != 0) {
        error = lua_tostring(lua, -1);
        lua_settop(lua, base);
        return false;
    }

    const bool ok = lua_isnil(lua, -1);
    if(!ok) {
        const char* const message = lua_tostring(lua, -1);
        error = message != nullptr ? message : "error";
    }

    lua_settop(lua, base);
    return ok;
}

void set_error(std::string_view where, const char* detail) noexcept
{
    g_last_error.assign(where);
    if(detail != nullptr) {
        g_last_error.append(": ");
        g_last_error.append(detail);
    }

    TW_LOG_ERROR("lua_vm: {}", g_last_error);
}

std::string_view last_error() noexcept
{
    return g_last_error;
}
} // namespace tw::lua::vm
