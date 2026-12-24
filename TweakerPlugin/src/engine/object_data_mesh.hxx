#pragma once

namespace tw::engine::object_data_mesh
{
struct geometry {
    std::span<const float> positions;
    std::span<const float> normals;
    std::span<const float> uv;
    std::span<const std::uint16_t> indices;
};

// Borrowed CPU arrays of a concrete 3D ObjectData. Consume synchronously on the engine thread.
HRESULT read(A3d_Channel* channel, UINT max_vertices, UINT max_indices, geometry& result) noexcept;
} // namespace tw::engine::object_data_mesh
