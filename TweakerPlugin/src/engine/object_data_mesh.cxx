#include "pch.hxx"

#include "engine/object_data_mesh.hxx"

#include "engine/channel_field.hxx"
#include "engine/channel_kind.hxx"

namespace
{
// The LoadChannel layout of the exact 3D ObjectData class. See reversing-journal-geometry.md, sections 2 and 3.
constexpr std::size_t k_indices = 0x8c;
constexpr std::size_t k_index_count = 0x94;
constexpr std::size_t k_vertex_count = 0x98;
constexpr std::size_t k_positions = 0x9c;
constexpr std::size_t k_normals = 0xa0;
constexpr std::size_t k_uv = 0xa4;
constexpr std::size_t k_fvf = 0xb8;
constexpr std::size_t k_primitive = 0xc0;
constexpr DWORD k_required_fvf = D3DFVF_XYZ | D3DFVF_NORMAL;
constexpr DWORD k_allowed_fvf = k_required_fvf | D3DFVF_DIFFUSE | D3DFVF_TEXCOUNT_MASK;
} // namespace

namespace tw::engine::object_data_mesh
{
HRESULT read(A3d_Channel* channel, UINT max_vertices, UINT max_indices, geometry& result) noexcept
{
    result = {};
    if(channel == nullptr) {
        return E_HANDLE;
    }
    if(!channel_kind::is_type(channel, OBJECTDATA_CHANNEL_GUID)) {
        return D3DERR_NOTAVAILABLE;
    }

    const UINT vertices = channel_field<UINT>(channel, k_vertex_count);
    const UINT indices = channel_field<UINT>(channel, k_index_count);
    const DWORD fvf = channel_field<DWORD>(channel, k_fvf);
    const DWORD texture_count = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
    if((fvf & k_required_fvf) != k_required_fvf || (fvf & ~k_allowed_fvf) != 0 || texture_count > 3
        || channel_field<DWORD>(channel, k_primitive) != D3DPT_TRIANGLELIST) {
        return D3DERR_NOTAVAILABLE;
    }
    if(vertices == 0 || vertices > max_vertices || vertices > UINT16_MAX || indices == 0 || indices > max_indices || indices % 3 != 0) {
        return E_INVALIDARG;
    }

    const auto* const positions = channel_field<const float*>(channel, k_positions);
    const auto* const normals = channel_field<const float*>(channel, k_normals);
    const auto* const uv = channel_field<const float*>(channel, k_uv);
    const auto* const elements = channel_field<const std::uint16_t*>(channel, k_indices);
    if(positions == nullptr || normals == nullptr || elements == nullptr || (texture_count != 0 && uv == nullptr)) {
        return D3DERR_NOTAVAILABLE;
    }

    result = { { positions, vertices * 3u }, { normals, vertices * 3u },
        texture_count == 0 ? std::span<const float> {} : std::span(uv, vertices * 2u), { elements, indices } };
    return S_OK;
}
} // namespace tw::engine::object_data_mesh
