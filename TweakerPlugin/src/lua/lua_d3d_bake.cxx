#include "pch.hxx"

#include "lua/lua_d3d_bake.hxx"

#include "engine/object_data_mesh.hxx"

#include <DirectXMath.h>

namespace
{
namespace dx = DirectX;

constexpr UINT k_max_vertices = 8192;
constexpr UINT k_max_indices = 49152;
constexpr UINT k_matrix_values = 16;
constexpr int k_mesh_slots = 64;
constexpr int k_meshes_per_script = 32;
constexpr D3DVERTEXELEMENT9 k_mesh_elements[] {
    { 0, 0, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
    { 0, 12, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_NORMAL, 0 },
    { 0, 24, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
    { 0, 32, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 1 },
    D3DDECL_END(),
};

struct source_vertex {
    dx::XMFLOAT3 position;
    dx::XMFLOAT3 normal;
    dx::XMFLOAT2 uv;
};

struct baked_vertex {
    source_vertex in_root_space;
    dx::XMFLOAT3 local_position;
};

static_assert(sizeof(source_vertex) == 32 && sizeof(baked_vertex) == 44);

struct release_buffer {
    void operator()(IUnknown* buffer) const noexcept { buffer->Release(); }
};

struct baked_mesh {
    std::unique_ptr<baked_vertex[]> vertices;
    std::unique_ptr<std::uint16_t[]> indices;
    std::unique_ptr<IDirect3DVertexBuffer9, release_buffer> vertex_buffer;
    std::unique_ptr<IDirect3DIndexBuffer9, release_buffer> index_buffer;
    UINT vertex_count = 0;
    UINT index_count = 0;
    int owner = -1;
    int id = 0;
};

std::array<baked_mesh, k_mesh_slots> g_meshes;
std::unique_ptr<IDirect3DVertexDeclaration9, release_buffer> g_mesh_declaration;
int g_serial = 0;

baked_mesh* find(int owner, int id) noexcept
{
    if(owner < 0 || id <= 0) {
        return nullptr;
    }

    auto& mesh = g_meshes[(id - 1) % k_mesh_slots];
    return mesh.id == id && mesh.owner == owner ? &mesh : nullptr;
}

baked_mesh* free_slot(int owner) noexcept
{
    if(g_serial >= std::numeric_limits<int>::max() / k_mesh_slots
        || std::ranges::count(g_meshes, owner, &baked_mesh::owner) >= k_meshes_per_script) {
        return nullptr;
    }

    const auto at = std::ranges::find(g_meshes, 0, &baked_mesh::id);
    return at == g_meshes.end() ? nullptr : &*at;
}

void publish(baked_mesh& slot, baked_mesh mesh, int owner, int& id) noexcept
{
    // The slot is encoded in the low part of the id; the serial invalidates every released handle.
    id = g_serial++ * k_mesh_slots + static_cast<int>(&slot - g_meshes.data()) + 1;
    mesh.owner = owner;
    mesh.id = id;
    slot = std::move(mesh);
}

bool allocate(baked_mesh& mesh, UINT vertices, UINT indices) noexcept
{
    mesh.vertices.reset(new(std::nothrow) baked_vertex[vertices]);
    mesh.indices.reset(new(std::nothrow) std::uint16_t[indices]);
    mesh.vertex_count = vertices;
    mesh.index_count = indices;
    return mesh.vertices && mesh.indices;
}

dx::XMMATRIX matrix_at(std::span<const float> worlds, UINT part) noexcept
{
    dx::XMFLOAT4X4 matrix;
    std::memcpy(&matrix, worlds.data() + part * k_matrix_values, sizeof(matrix));
    return dx::XMLoadFloat4x4(&matrix);
}

bool finite_affine(const dx::XMMATRIX& matrix) noexcept
{
    constexpr float epsilon = 0.0001f;
    return !dx::XMMatrixIsNaN(matrix) && !dx::XMMatrixIsInfinite(matrix)
        && std::abs(dx::XMVectorGetW(matrix.r[0])) < epsilon
        && std::abs(dx::XMVectorGetW(matrix.r[1])) < epsilon
        && std::abs(dx::XMVectorGetW(matrix.r[2])) < epsilon
        && std::abs(dx::XMVectorGetW(matrix.r[3]) - 1.f) < epsilon;
}

bool bake_part(baked_vertex* output, const baked_mesh& source, const dx::XMMATRIX& to_root) noexcept
{
    if(!finite_affine(to_root)) {
        return false;
    }

    const auto normal_transform = dx::XMMatrixTranspose(dx::XMMatrixInverse(nullptr, to_root));
    if(dx::XMMatrixIsNaN(normal_transform) || dx::XMMatrixIsInfinite(normal_transform)) {
        return false;
    }

    for(UINT index = 0; index < source.vertex_count; ++index) {
        const auto& original = source.vertices[index];
        const auto& vertex = original.in_root_space;
        const auto position = dx::XMVector3TransformCoord(dx::XMLoadFloat3(&vertex.position), to_root);
        const auto normal = dx::XMVector3TransformNormal(dx::XMLoadFloat3(&vertex.normal), normal_transform);
        if(dx::XMVector3IsNaN(position) || dx::XMVector3IsInfinite(position)
            || dx::XMVector3IsNaN(normal) || dx::XMVector3IsInfinite(normal)) {
            return false;
        }

        auto& baked = output[index];
        dx::XMStoreFloat3(&baked.in_root_space.position, position);
        dx::XMStoreFloat3(&baked.in_root_space.normal, normal);
        baked.in_root_space.uv = vertex.uv;
        baked.local_position = original.local_position;
    }
    return true;
}

template<typename Buffer>
HRESULT upload(Buffer* buffer, const void* values, UINT bytes) noexcept
{
    void* memory = nullptr;
    const HRESULT locked = buffer->Lock(0, bytes, &memory, 0);
    if(FAILED(locked)) {
        return locked;
    }

    std::memcpy(memory, values, bytes);
    return buffer->Unlock();
}

HRESULT create_buffers(IDirect3DDevice9* device, baked_mesh& mesh) noexcept
{
    const auto vertex_bytes = static_cast<UINT>(mesh.vertex_count * sizeof(baked_vertex));
    const auto index_bytes = static_cast<UINT>(mesh.index_count * sizeof(std::uint16_t));
    IDirect3DVertexBuffer9* vertex_buffer = nullptr;
    IDirect3DIndexBuffer9* index_buffer = nullptr;
    HRESULT result = device->CreateVertexBuffer(vertex_bytes, D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &vertex_buffer, nullptr);
    std::unique_ptr<IDirect3DVertexBuffer9, release_buffer> vertices(vertex_buffer);
    if(FAILED(result)) {
        return result;
    }

    result = device->CreateIndexBuffer(index_bytes, D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &index_buffer, nullptr);
    std::unique_ptr<IDirect3DIndexBuffer9, release_buffer> indices(index_buffer);
    if(FAILED(result)) {
        return result;
    }

    result = upload(vertices.get(), mesh.vertices.get(), vertex_bytes);
    if(SUCCEEDED(result)) {
        result = upload(indices.get(), mesh.indices.get(), index_bytes);
    }
    if(SUCCEEDED(result)) {
        mesh.vertex_buffer = std::move(vertices);
        mesh.index_buffer = std::move(indices);
    }
    return result;
}
} // namespace

namespace tw::lua::d3d_bake
{
HRESULT copy(int owner, A3d_Channel* source, int& id) noexcept
{
    id = 0;
    if(owner < 0) {
        return E_INVALIDARG;
    }

    engine::object_data_mesh::geometry data;
    const HRESULT read = engine::object_data_mesh::read(source, k_max_vertices, k_max_indices, data);
    if(FAILED(read)) {
        return read;
    }

    const auto vertices = static_cast<UINT>(data.positions.size() / 3);
    if(std::ranges::any_of(data.indices, [vertices](auto index) { return index >= vertices; })) {
        return E_INVALIDARG;
    }

    auto* const slot = free_slot(owner);
    baked_mesh mesh;
    if(slot == nullptr || !allocate(mesh, vertices, static_cast<UINT>(data.indices.size()))) {
        return E_OUTOFMEMORY;
    }

    for(UINT index = 0; index < vertices; ++index) {
        const auto position = data.positions.subspan(index * 3u, 3);
        const auto normal = data.normals.subspan(index * 3u, 3);
        const auto is_finite = [](float value) { return std::isfinite(value); };
        if(!std::ranges::all_of(position, is_finite) || !std::ranges::all_of(normal, is_finite)) {
            return E_INVALIDARG;
        }

        auto& vertex = mesh.vertices[index];
        vertex.in_root_space.position = { position[0], position[1], position[2] };
        vertex.in_root_space.normal = { normal[0], normal[1], normal[2] };
        vertex.in_root_space.uv = { 0.f, 0.f };
        if(!data.uv.empty()) {
            const auto uv = data.uv.subspan(index * 2u, 2);
            if(!std::ranges::all_of(uv, is_finite)) {
                return E_INVALIDARG;
            }
            vertex.in_root_space.uv = { uv[0], uv[1] };
        }
        vertex.local_position = vertex.in_root_space.position;
    }

    std::ranges::copy(data.indices, mesh.indices.get());
    publish(*slot, std::move(mesh), owner, id);
    return S_OK;
}

HRESULT build(int owner, std::span<const int> parts, std::span<const float> worlds, UINT root, int& id) noexcept
{
    id = 0;
    if(owner < 0 || parts.size() > k_max_parts || root >= parts.size() || worlds.size() != parts.size() * k_matrix_values) {
        return E_INVALIDARG;
    }

    std::array<const baked_mesh*, k_max_parts> inputs;
    UINT vertices = 0;
    UINT indices = 0;
    for(std::size_t part = 0; part < parts.size(); ++part) {
        const auto* const mesh = find(owner, parts[part]);
        if(mesh == nullptr) {
            return E_HANDLE;
        }
        inputs[part] = mesh;
        vertices += mesh->vertex_count;
        indices += mesh->index_count;
    }
    if(vertices > k_max_vertices || indices > k_max_indices) {
        return E_INVALIDARG;
    }

    const auto root_world = matrix_at(worlds, root);
    if(!finite_affine(root_world)) {
        return E_INVALIDARG;
    }
    const auto from_world = dx::XMMatrixInverse(nullptr, root_world);
    if(dx::XMMatrixIsNaN(from_world) || dx::XMMatrixIsInfinite(from_world)) {
        return E_INVALIDARG;
    }

    auto* const slot = free_slot(owner);
    baked_mesh mesh;
    if(slot == nullptr || !allocate(mesh, vertices, indices)) {
        return E_OUTOFMEMORY;
    }

    UINT vertex_offset = 0;
    UINT index_offset = 0;
    for(UINT part = 0; part < parts.size(); ++part) {
        const auto& input = *inputs[part];
        const auto relative = part == root ? dx::XMMatrixIdentity() : dx::XMMatrixMultiply(matrix_at(worlds, part), from_world);
        if(!bake_part(mesh.vertices.get() + vertex_offset, input, relative)) {
            return E_INVALIDARG;
        }

        for(UINT index = 0; index < input.index_count; ++index) {
            mesh.indices[index_offset + index] = static_cast<std::uint16_t>(input.indices[index] + vertex_offset);
        }
        vertex_offset += input.vertex_count;
        index_offset += input.index_count;
    }

    publish(*slot, std::move(mesh), owner, id);
    return S_OK;
}

bool info(int owner, int id, UINT& vertices, UINT& triangles) noexcept
{
    const auto* const mesh = find(owner, id);
    if(mesh == nullptr) {
        return false;
    }

    vertices = mesh->vertex_count;
    triangles = mesh->index_count / 3;
    return true;
}

bool release(int owner, int id) noexcept
{
    auto* const mesh = find(owner, id);
    if(mesh == nullptr) {
        return false;
    }

    *mesh = {};
    return true;
}

HRESULT acquire(int owner, int id, IDirect3DDevice9* device, buffers& result) noexcept
{
    auto* const mesh = find(owner, id);
    if(mesh == nullptr) {
        return E_HANDLE;
    }
    if(!mesh->vertex_buffer) {
        const HRESULT created = create_buffers(device, *mesh);
        if(FAILED(created)) {
            return created;
        }
    }

    result = { mesh->vertex_buffer.get(), mesh->index_buffer.get(), mesh->vertex_count, mesh->index_count / 3, sizeof(baked_vertex) };
    return S_OK;
}

HRESULT vertex_declaration(IDirect3DDevice9* device, IDirect3DVertexDeclaration9*& result) noexcept
{
    if(!g_mesh_declaration) {
        const HRESULT created = device->CreateVertexDeclaration(k_mesh_elements, &result);
        if(FAILED(created)) {
            return created;
        }
        g_mesh_declaration.reset(result);
    }

    result = g_mesh_declaration.get();
    return S_OK;
}

void release_device() noexcept
{
    for(auto& mesh : g_meshes) {
        mesh.vertex_buffer.reset();
        mesh.index_buffer.reset();
    }
    g_mesh_declaration.reset();
}

void drop_owner(int owner) noexcept
{
    for(auto& mesh : g_meshes) {
        if(owner == mesh.owner) {
            mesh = {};
        }
    }
}

void clear() noexcept
{
    g_meshes = {};
    g_mesh_declaration.reset();
}
} // namespace tw::lua::d3d_bake
