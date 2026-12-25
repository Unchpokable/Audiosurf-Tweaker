#pragma once

class A3d_Channel;
class A3d_ChannelGroup;

namespace tw::lua::d3d
{
void initialize() noexcept;
void shutdown() noexcept;
void drop_owner(int owner) noexcept;
[[nodiscard]] bool dispatching() noexcept;
[[nodiscard]] bool is_object(A3d_Channel* channel, int api_version) noexcept;
enum class draw_callback { object, geometry, postprocess };
bool subscribe_draw(A3d_Channel* channel, A3d_ChannelGroup* group, int id, std::uint64_t order, draw_callback kind, int owner) noexcept;
void unsubscribe_draw(A3d_Channel* channel, int id) noexcept;
void reorder_draw(A3d_Channel* channel, int id, std::uint64_t order) noexcept;

enum class profile_operation {
    shader_pair,
    postprocess_data,
    captured_world,
    draw_setup,
    batch_constants,
    instance_upload,
    instance_submit,
    mesh_submit,
    effect_submit,
    draw_restore,
    callback_cleanup,
    enqueue,
    mesh_capture,
    queue_cleanup,
    count,
};

struct profile_observer {
    int owner = -1;
    void (*finished)(profile_operation operation, std::int64_t ticks) noexcept = nullptr;
};

// Internal observer for late drawing. A null callback leaves timing off.
void set_profile_observer(profile_observer observer) noexcept;
} // namespace tw::lua::d3d

namespace tw::lua::api
{
int dx_set_postprocess_data(lua_State* lua) noexcept;
int dx_postprocess_data(lua_State* lua) noexcept;
int dx_captured_world(lua_State* lua) noexcept;

extern "C" {
int tw_dx_access(int owner) noexcept;
int tw_dx_object_access(int owner) noexcept;
int tw_dx_geometry_access(int owner) noexcept;
void tw_dx_listening(int listening) noexcept;
std::uint64_t tw_dx_begin() noexcept;
void tw_dx_end() noexcept;
void tw_dx_finish_draw(int keep) noexcept;
int tw_dx_render_pass(std::uint64_t token) noexcept;
const char* tw_dx_geometry(std::uint64_t token, int* index) noexcept;
HRESULT tw_dx_texture_stage(std::uint64_t token, DWORD stage, DWORD* values) noexcept;
int tw_dx_target_create(int owner, UINT width, UINT height, UINT scale, DWORD format) noexcept;
int tw_dx_target_release(int owner, int id) noexcept;
HRESULT tw_dx_target_info(std::uint64_t token, DWORD* values) noexcept;
HRESULT tw_dx_capture_mask(std::uint64_t token, int id, int scene_depth) noexcept;
HRESULT tw_dx_mask_info(std::uint64_t token, int id, DWORD* values) noexcept;
HRESULT tw_dx_target_begin(std::uint64_t token, int id, int scene_depth) noexcept;
void tw_dx_target_end(std::uint64_t token) noexcept;
HRESULT tw_dx_target_clear(std::uint64_t token, DWORD color) noexcept;
HRESULT tw_dx_bind_texture(std::uint64_t token, DWORD sampler, int id) noexcept;
HRESULT tw_dx_draw_fullscreen(std::uint64_t token) noexcept;
HRESULT tw_dx_render_state(std::uint64_t token, DWORD state, DWORD value) noexcept;
HRESULT tw_dx_sampler_state(std::uint64_t token, DWORD sampler, DWORD state, DWORD value) noexcept;
DWORD tw_dx_max_anisotropy(std::uint64_t token) noexcept;
HRESULT tw_dx_shader(std::uint64_t token, int id) noexcept;
HRESULT tw_dx_shader_constants(std::uint64_t token, int vertex, UINT first, const float* values, UINT count) noexcept;
HRESULT tw_dx_shader_pair(std::uint64_t token,
    int vertex_id,
    int pixel_id,
    int transform_first,
    UINT vertex_first,
    const float* vertex_values,
    UINT vertex_count,
    UINT pixel_first,
    const float* pixel_values,
    UINT pixel_count) noexcept;
HRESULT tw_dx_diffuse(std::uint64_t token) noexcept;
HRESULT tw_dx_draw_up(std::uint64_t token, DWORD primitive, UINT count, const void* vertices) noexcept;
HRESULT tw_dx_draw_effect(std::uint64_t token, const void* vertices, UINT count) noexcept;
HRESULT tw_dx_capture_mesh(std::uint64_t token, int replace) noexcept;
int tw_dx_mesh_deferred(std::uint64_t token) noexcept;
HRESULT tw_dx_draw_captured(std::uint64_t token) noexcept;
HRESULT tw_dx_draw_captured_batch(std::uint64_t token, UINT vertex_first, UINT vertex_count, UINT pixel_first, UINT pixel_count,
    const float* values, UINT count, UINT* submitted) noexcept;
HRESULT tw_dx_copy_mesh(int owner, const char* group, const char* name, int index, int* id) noexcept;
HRESULT tw_dx_bake_mesh(int owner, const int* parts, const float* worlds, UINT count, UINT root, int* id) noexcept;
int tw_dx_mesh_info(int owner, int id, UINT* counts) noexcept;
int tw_dx_mesh_release(int owner, int id) noexcept;
HRESULT tw_dx_draw_mesh(std::uint64_t token, int id) noexcept;
HRESULT tw_dx_draw_captured_instanced(std::uint64_t token, const UINT* layout, const float* values, UINT count) noexcept;
HRESULT tw_dx_draw_mesh_instanced(std::uint64_t token, int id, const UINT* layout, const float* values, UINT count) noexcept;
}
} // namespace tw::lua::api
