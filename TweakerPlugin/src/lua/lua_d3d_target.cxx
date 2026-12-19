#include "pch.hxx"

#include "lua/lua_d3d_target.hxx"

#include "framework/d3d9_hooks.hxx"
#include "framework/d3d9_state.hxx"

namespace
{
using tw::framework::d3d9::state_scope;

constexpr UINT k_max_dimension = 8192;
constexpr std::size_t k_targets_per_script = 4;
constexpr std::size_t k_target_slots = 32;
constexpr std::uint64_t k_bytes_per_script = 64ull * 1024 * 1024;
constexpr std::uint64_t k_total_bytes = 128ull * 1024 * 1024;

struct release_com {
    void operator()(IUnknown* object) const noexcept { object->Release(); }
};

template<typename T>
using com_ref = std::unique_ptr<T, release_com>;

struct extent {
    UINT width = 0;
    UINT height = 0;

    bool operator==(const extent&) const noexcept = default;
};

enum class depth_use { detached, tested, ignored };

struct mask_capture {
    std::optional<std::uint32_t> frame;
    extent size;
    HRESULT result = E_PENDING;
    DWORD draws = 0;
    bool scene_depth = false;
};

struct target {
    int id = 0;
    int owner = -1;
    extent requested;
    UINT scale = 0;
    D3DFORMAT format = D3DFMT_UNKNOWN;
    extent allocated_size;
    HRESULT allocation = E_PENDING;
    com_ref<IDirect3DTexture9> texture;
    com_ref<IDirect3DSurface9> surface;
    D3DFORMAT last_depth_format = D3DFMT_UNKNOWN;
    HRESULT depth_match = E_PENDING;
    mask_capture mask;
};

std::array<target, k_target_slots> g_targets;
int g_last_id = 0;
state_scope* g_active_mask_scope = nullptr;

target* find_target(int owner, int id) noexcept
{
    if(id <= 0) {
        return nullptr;
    }
    const auto at = std::ranges::find(g_targets, id, &target::id);
    return at != g_targets.end() && at->owner == owner ? &*at : nullptr;
}

void reset_allocation(target& entry) noexcept
{
    entry.surface.reset();
    entry.texture.reset();
    entry.allocated_size = {};
    entry.allocation = E_PENDING;
    entry.last_depth_format = D3DFMT_UNKNOWN;
    entry.depth_match = E_PENDING;
}

std::uint64_t bytes(extent size) noexcept
{
    return static_cast<std::uint64_t>(size.width) * size.height * 4;
}

HRESULT describe_color(IDirect3DDevice9* device, D3DSURFACE_DESC& desc) noexcept
{
    IDirect3DSurface9* raw = nullptr;
    const HRESULT read = device->GetRenderTarget(0, &raw);
    const com_ref<IDirect3DSurface9> surface(raw);
    if(FAILED(read) || surface == nullptr) {
        return FAILED(read) ? read : E_FAIL;
    }
    return surface->GetDesc(&desc);
}

HRESULT check_format(IDirect3DDevice9* device, D3DFORMAT color, D3DFORMAT depth = D3DFMT_UNKNOWN) noexcept
{
    IDirect3D9* raw = nullptr;
    HRESULT result = device->GetDirect3D(&raw);
    const com_ref<IDirect3D9> d3d(raw);
    if(FAILED(result) || d3d == nullptr) {
        return FAILED(result) ? result : E_FAIL;
    }
    D3DDEVICE_CREATION_PARAMETERS parameters {};
    result = device->GetCreationParameters(&parameters);
    if(FAILED(result)) {
        return result;
    }
    D3DDISPLAYMODE mode {};
    result = d3d->GetAdapterDisplayMode(parameters.AdapterOrdinal, &mode);
    if(FAILED(result)) {
        return result;
    }
    if(depth != D3DFMT_UNKNOWN) {
        return d3d->CheckDepthStencilMatch(parameters.AdapterOrdinal, parameters.DeviceType, mode.Format, color, depth);
    }
    return d3d->CheckDeviceFormat(parameters.AdapterOrdinal, parameters.DeviceType, mode.Format,
        D3DUSAGE_RENDERTARGET, D3DRTYPE_TEXTURE, color);
}

HRESULT allocate(IDirect3DDevice9* device, const D3DCAPS9& caps, target& entry, extent size) noexcept
{
    if(entry.allocated_size == size && entry.allocation != E_PENDING) {
        return entry.allocation;
    }
    reset_allocation(entry);
    if(size.width == 0 || size.height == 0 || size.width > caps.MaxTextureWidth || size.height > caps.MaxTextureHeight
        || size.width > k_max_dimension || size.height > k_max_dimension) {
        return D3DERR_NOTAVAILABLE;
    }

    std::uint64_t owner_bytes = bytes(size);
    std::uint64_t all_bytes = owner_bytes;
    for(const auto& current : g_targets) {
        if(current.texture != nullptr) {
            const auto used = bytes(current.allocated_size);
            all_bytes += used;
            if(current.owner == entry.owner) {
                owner_bytes += used;
            }
        }
    }
    if(owner_bytes > k_bytes_per_script || all_bytes > k_total_bytes) {
        return E_OUTOFMEMORY;
    }

    entry.allocated_size = size;
    entry.allocation = check_format(device, entry.format);
    if(FAILED(entry.allocation)) {
        return entry.allocation;
    }

    IDirect3DTexture9* raw_texture = nullptr;
    entry.allocation = device->CreateTexture(size.width, size.height, 1, D3DUSAGE_RENDERTARGET, entry.format,
        D3DPOOL_DEFAULT, &raw_texture, nullptr);
    com_ref<IDirect3DTexture9> texture(raw_texture);
    if(FAILED(entry.allocation) || texture == nullptr) {
        if(SUCCEEDED(entry.allocation)) {
            entry.allocation = E_FAIL;
        }
        return entry.allocation;
    }

    IDirect3DSurface9* raw_surface = nullptr;
    entry.allocation = texture->GetSurfaceLevel(0, &raw_surface);
    com_ref<IDirect3DSurface9> surface(raw_surface);
    if(FAILED(entry.allocation) || surface == nullptr) {
        if(SUCCEEDED(entry.allocation)) {
            entry.allocation = E_FAIL;
        }
        return entry.allocation;
    }

    entry.texture = std::move(texture);
    entry.surface = std::move(surface);
    return D3D_OK;
}

HRESULT check_depth(IDirect3DDevice9* device, target& entry, IDirect3DSurface9* surface, extent size) noexcept
{
    D3DSURFACE_DESC depth {};
    const HRESULT read = surface->GetDesc(&depth);
    if(FAILED(read)) {
        return read;
    }
    if(depth.Width < size.width || depth.Height < size.height || depth.MultiSampleType != D3DMULTISAMPLE_NONE
        || depth.MultiSampleQuality != 0) {
        return D3DERR_NOTAVAILABLE;
    }
    if(entry.last_depth_format != depth.Format || entry.depth_match == E_PENDING) {
        entry.last_depth_format = depth.Format;
        entry.depth_match = check_format(device, entry.format, depth.Format);
    }
    return entry.depth_match;
}

HRESULT bind_target(IDirect3DDevice9* device, const D3DCAPS9& caps, target& entry, extent size, depth_use depth_mode, state_scope& scope) noexcept
{
    const HRESULT allocated = allocate(device, caps, entry, size);
    if(FAILED(allocated)) {
        return allocated;
    }

    if(depth_mode != depth_use::detached) {
        IDirect3DSurface9* raw_depth = nullptr;
        const HRESULT read = device->GetDepthStencilSurface(&raw_depth);
        const com_ref<IDirect3DSurface9> depth(raw_depth);
        if(FAILED(read) && read != D3DERR_NOTFOUND) {
            return read;
        }
        if(depth != nullptr) {
            const HRESULT compatible = check_depth(device, entry, depth.get(), size);
            if(FAILED(compatible)) {
                return compatible;
            }
        }
        else if(depth_mode == depth_use::tested) {
            return D3DERR_NOTAVAILABLE;
        }
    }

    // SetRenderTarget resets the viewport. Save it before any RT changes and restore it last.
    scope.save_viewport();
    if(!scope.complete()) {
        return E_FAIL;
    }
    // Detaching a discardable depth surface can destroy its contents before it is rebound.
    if(depth_mode == depth_use::detached) {
        scope.depth_stencil(nullptr);
    }
    for(DWORD slot = caps.NumSimultaneousRTs; slot > 1 && scope.complete(); --slot) {
        scope.render_target(slot - 1, nullptr);
    }
    if(scope.complete()) {
        scope.render_target(0, entry.surface.get());
    }
    if(scope.complete()) {
        scope.render_state(D3DRS_ZWRITEENABLE, FALSE);
        scope.render_state(D3DRS_STENCILENABLE, FALSE);
        if(depth_mode != depth_use::tested) {
            scope.render_state(D3DRS_ZENABLE, D3DZB_FALSE);
        }
    }
    return scope.complete() ? D3D_OK : E_FAIL;
}

bool supports_mask_geometry(IDirect3DDevice9* device, const tw::framework::d3d9::indexed_draw& draw) noexcept
{
    if(draw.primitive != D3DPT_TRIANGLELIST || draw.primitive_count == 0) {
        return false;
    }

    IDirect3DVertexShader9* raw_shader = nullptr;
    const HRESULT shader_result = device->GetVertexShader(&raw_shader);
    const com_ref<IDirect3DVertexShader9> shader(raw_shader);
    DWORD fvf = 0;
    DWORD alpha_test = FALSE;
    return SUCCEEDED(shader_result) && shader == nullptr && SUCCEEDED(device->GetFVF(&fvf))
        && (fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZ
        && SUCCEEDED(device->GetRenderState(D3DRS_ALPHATESTENABLE, &alpha_test)) && alpha_test == FALSE;
}

HRESULT draw_mask(IDirect3DDevice9* device, const D3DCAPS9& caps, target& entry, bool scene_depth,
    const tw::framework::d3d9::indexed_draw& draw) noexcept
{
    if(!supports_mask_geometry(device, draw)) {
        return E_NOTIMPL;
    }

    D3DSURFACE_DESC source {};
    D3DVIEWPORT9 viewport {};
    if(FAILED(describe_color(device, source)) || FAILED(device->GetViewport(&viewport))) {
        return E_FAIL;
    }
    const extent size { source.Width, source.Height };
    const auto& mask = entry.mask;
    if((entry.scale != 100 && entry.requested != size)
        || (mask.draws != 0 && (mask.size != size || mask.scene_depth != scene_depth))) {
        return D3DERR_NOTAVAILABLE;
    }

    state_scope scope(device);
    const auto depth_mode = scene_depth ? depth_use::tested : depth_use::ignored;
    const HRESULT bound = bind_target(device, caps, entry, size, depth_mode, scope);
    if(FAILED(bound)) {
        return bound;
    }
    if(mask.draws == 0) {
        const HRESULT cleared = device->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1.f, 0);
        if(FAILED(cleared)) {
            return cleared;
        }
    }
    scope.viewport(viewport);
    scope.pixel_shader(nullptr);
    scope.render_state(D3DRS_ZENABLE, scene_depth ? D3DZB_TRUE : D3DZB_FALSE);
    if(scene_depth) {
        // The game just wrote this surface's depth. The mask must also pass at equality.
        scope.render_state(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    }
    scope.render_state(D3DRS_ALPHABLENDENABLE, FALSE);
    scope.render_state(D3DRS_FOGENABLE, FALSE);
    scope.render_state(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN
        | D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);
    scope.render_state(D3DRS_TEXTUREFACTOR, 0xFFFFFFFFu);
    scope.stage_state(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    scope.stage_state(0, D3DTSS_COLORARG1, D3DTA_TFACTOR);
    scope.stage_state(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    scope.stage_state(0, D3DTSS_ALPHAARG1, D3DTA_TFACTOR);
    scope.stage_state(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    scope.stage_state(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    if(!scope.complete()) {
        return E_FAIL;
    }
    g_active_mask_scope = &scope;
    const HRESULT result = draw.replay(device);
    if(g_active_mask_scope == nullptr) {
        return D3DERR_DEVICELOST;
    }
    g_active_mask_scope = nullptr;
    if(SUCCEEDED(result)) {
        entry.mask.size = size;
        entry.mask.scene_depth = scene_depth;
        ++entry.mask.draws;
    }
    return result;
}
} // namespace

namespace tw::lua::d3d_target
{
int create(int owner, UINT width, UINT height, UINT scale, D3DFORMAT format) noexcept
{
    const bool valid_size = scale == 0
        ? width > 0 && width <= k_max_dimension && height > 0 && height <= k_max_dimension
        : width == 0 && height == 0 && scale <= 100;
    if(!valid_size || (format != D3DFMT_A8R8G8B8 && format != D3DFMT_X8R8G8B8)) {
        return -2;
    }
    const auto owned = std::ranges::count(g_targets, owner, &target::owner);
    const auto at = std::ranges::find(g_targets, 0, &target::id);
    if(owned >= static_cast<std::ptrdiff_t>(k_targets_per_script) || at == g_targets.end() || g_last_id == INT_MAX) {
        return -3;
    }
    *at = target { ++g_last_id, owner, { width, height }, scale, format };
    return at->id;
}

bool release(int owner, int id) noexcept
{
    auto* const entry = find_target(owner, id);
    if(entry == nullptr) {
        return false;
    }
    reset_allocation(*entry);
    *entry = {};
    return true;
}

void drop_owner(int owner) noexcept
{
    for(auto& entry : g_targets) {
        if(entry.owner == owner) {
            release(owner, entry.id);
        }
    }
}

void reset() noexcept
{
    restore_capture();
    for(auto& entry : g_targets) {
        reset_allocation(entry);
        entry.mask = {};
    }
}

void restore_capture() noexcept
{
    if(auto* const scope = std::exchange(g_active_mask_scope, nullptr)) {
        scope->restore();
    }
}

void clear() noexcept
{
    reset();
    g_targets = {};
}

HRESULT describe(IDirect3DDevice9* device, DWORD* values) noexcept
{
    D3DSURFACE_DESC color {};
    const HRESULT result = describe_color(device, color);
    if(FAILED(result)) {
        return result;
    }
    IDirect3DSurface9* raw_depth = nullptr;
    const HRESULT read = device->GetDepthStencilSurface(&raw_depth);
    const com_ref<IDirect3DSurface9> depth(raw_depth);
    if(FAILED(read) && read != D3DERR_NOTFOUND) {
        return read;
    }
    values[0] = color.Width;
    values[1] = color.Height;
    values[2] = color.Format;
    values[3] = color.MultiSampleType;
    values[4] = color.MultiSampleQuality;
    values[5] = depth != nullptr;
    return D3D_OK;
}

HRESULT bind(IDirect3DDevice9* device, const D3DCAPS9& caps, int owner, int id, bool scene_depth, state_scope& scope) noexcept
{
    auto* const entry = find_target(owner, id);
    if(entry == nullptr) {
        return E_HANDLE;
    }

    auto size = entry->requested;
    if(entry->scale != 0) {
        D3DSURFACE_DESC color {};
        const HRESULT read = describe_color(device, color);
        if(FAILED(read)) {
            return read;
        }
        size = {
            static_cast<UINT>(std::max<std::uint64_t>(1, static_cast<std::uint64_t>(color.Width) * entry->scale / 100)),
            static_cast<UINT>(std::max<std::uint64_t>(1, static_cast<std::uint64_t>(color.Height) * entry->scale / 100)),
        };
    }

    entry->mask = {};
    return bind_target(device, caps, *entry, size, scene_depth ? depth_use::tested : depth_use::detached, scope);
}

IDirect3DTexture9* texture(int owner, int id) noexcept
{
    const auto* const entry = find_target(owner, id);
    return entry != nullptr ? entry->texture.get() : nullptr;
}

bool is_mask(int owner, int id) noexcept
{
    const auto* const entry = find_target(owner, id);
    return entry != nullptr && (entry->scale == 0 || entry->scale == 100);
}

void capture_mask(IDirect3DDevice9* device, const D3DCAPS9& caps, int owner, int id, std::uint32_t frame,
    bool scene_depth, const tw::framework::d3d9::indexed_draw& draw) noexcept
{
    auto* const entry = find_target(owner, id);
    if(entry == nullptr) {
        return;
    }
    if(entry->mask.frame != frame) {
        entry->mask = { frame };
    }
    else if(entry->mask.result != E_PENDING && FAILED(entry->mask.result)) {
        return;
    }
    const HRESULT result = draw_mask(device, caps, *entry, scene_depth, draw);
    if(entry->mask.frame == frame) {
        entry->mask.result = result;
    }
}

HRESULT mask_info(IDirect3DDevice9* device, int owner, int id, std::uint32_t frame, DWORD* values) noexcept
{
    const auto* const entry = find_target(owner, id);
    if(entry == nullptr) {
        return E_HANDLE;
    }
    const auto& mask = entry->mask;
    if(mask.frame != frame) {
        return S_FALSE;
    }
    if(FAILED(mask.result)) {
        return mask.result;
    }
    D3DSURFACE_DESC output {};
    const HRESULT read = describe_color(device, output);
    if(FAILED(read)) {
        return read;
    }
    if(mask.size != extent { output.Width, output.Height }) {
        return D3DERR_NOTAVAILABLE;
    }
    values[0] = mask.size.width;
    values[1] = mask.size.height;
    values[2] = mask.draws;
    return D3D_OK;
}
} // namespace tw::lua::d3d_target
