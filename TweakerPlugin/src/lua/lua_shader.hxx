#pragma once

namespace tw::lua::shader
{
// A queued draw owns its shader independently of the Lua job that uploaded it.
struct binding {
    std::shared_ptr<IDirect3DVertexShader9> vertex;
    std::shared_ptr<IDirect3DPixelShader9> pixel;
};

void drop_owner(int owner) noexcept;
void clear() noexcept;
void unbind_device() noexcept;
void device_reset() noexcept;
void purge_discarded() noexcept;
HRESULT prepare(int owner, int id, IDirect3DDevice9* device, binding& result) noexcept;
HRESULT prepare_pair(int owner, int vertex_id, int pixel_id, IDirect3DDevice9* device, binding& result) noexcept;
} // namespace tw::lua::shader

namespace tw::lua::api
{
extern "C" {
int tw_dx_compile_shader(int owner, const char* text, int length, int target, int from_file) noexcept;
int tw_dx_shader_poll(int owner, int id, const char** diagnostics) noexcept;
int tw_dx_shader_cancel(int owner, int id) noexcept;
void tw_dx_shader_discard(int id) noexcept;
}
} // namespace tw::lua::api
