#pragma once

namespace tw::framework::d3d9
{
class state_scope;
struct indexed_draw;
}

namespace tw::lua::d3d_target
{
// Render target descriptors survive device Reset. Their GPU resources do not.
int create(int owner, UINT width, UINT height, UINT scale, D3DFORMAT format) noexcept;
bool release(int owner, int id) noexcept;
void drop_owner(int owner) noexcept;
void clear() noexcept;
void reset() noexcept;
void restore_capture() noexcept;

HRESULT describe(IDirect3DDevice9* device, DWORD* values) noexcept;
HRESULT bind(IDirect3DDevice9* device, const D3DCAPS9& caps, int owner, int id, bool scene_depth,
    tw::framework::d3d9::state_scope& scope) noexcept;
IDirect3DTexture9* texture(int owner, int id) noexcept;
bool is_mask(int owner, int id) noexcept;
void capture_mask(IDirect3DDevice9* device, const D3DCAPS9& caps, int owner, int id, std::uint32_t frame,
    bool scene_depth, const tw::framework::d3d9::indexed_draw& draw) noexcept;
HRESULT mask_info(IDirect3DDevice9* device, int owner, int id, std::uint32_t frame, DWORD* values) noexcept;
} // namespace tw::lua::d3d_target
