#pragma once

class A3d_Channel;
class A3d_ChannelGroup;

namespace tw::lua::d3d
{
void initialize() noexcept;
void shutdown() noexcept;
[[nodiscard]] bool dispatching() noexcept;
[[nodiscard]] bool is_object(A3d_Channel* channel, int api_version) noexcept;
bool subscribe_draw(A3d_Channel* channel, A3d_ChannelGroup* group, int id, std::uint64_t order, bool per_geometry = false) noexcept;
void unsubscribe_draw(A3d_Channel* channel, int id) noexcept;
void reorder_draw(A3d_Channel* channel, int id, std::uint64_t order) noexcept;
} // namespace tw::lua::d3d

namespace tw::lua::api
{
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
HRESULT tw_dx_render_state(std::uint64_t token, DWORD state, DWORD value) noexcept;
HRESULT tw_dx_sampler_state(std::uint64_t token, DWORD sampler, DWORD state, DWORD value) noexcept;
DWORD tw_dx_max_anisotropy(std::uint64_t token) noexcept;
HRESULT tw_dx_shader(std::uint64_t token, int id) noexcept;
HRESULT tw_dx_shader_constants(std::uint64_t token, int vertex, UINT first, const float* values, UINT count) noexcept;
HRESULT tw_dx_diffuse(std::uint64_t token) noexcept;
HRESULT tw_dx_draw_up(std::uint64_t token, DWORD primitive, UINT count, const void* vertices) noexcept;
}
} // namespace tw::lua::api
