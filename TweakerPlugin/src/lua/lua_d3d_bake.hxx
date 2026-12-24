#pragma once

class A3d_Channel;

namespace tw::lua::d3d_bake
{
struct buffers {
    IDirect3DVertexBuffer9* vertices;
    IDirect3DIndexBuffer9* indices;
    UINT vertex_count;
    UINT primitive_count;
    UINT stride;
};

inline constexpr UINT k_max_parts = 24;

HRESULT copy(int owner, A3d_Channel* source, int& id) noexcept;
HRESULT build(int owner, std::span<const int> parts, std::span<const float> worlds, UINT root, int& id) noexcept;
bool info(int owner, int id, UINT& vertices, UINT& triangles) noexcept;
bool release(int owner, int id) noexcept;
HRESULT acquire(int owner, int id, IDirect3DDevice9* device, buffers& result) noexcept;
HRESULT vertex_declaration(IDirect3DDevice9* device, IDirect3DVertexDeclaration9*& result) noexcept;
void release_device() noexcept;
void drop_owner(int owner) noexcept;
void clear() noexcept;
} // namespace tw::lua::d3d_bake
