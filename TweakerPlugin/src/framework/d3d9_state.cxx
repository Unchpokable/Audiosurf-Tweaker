#include "pch.hxx"

#include "framework/d3d9_state.hxx"

#include "plugin/diagnostics.hxx"

namespace
{
void release_object(IUnknown* object) noexcept
{
    if(object != nullptr) {
        object->Release();
    }
}
} // namespace

namespace tw::framework::d3d9
{
state_scope::state_scope(IDirect3DDevice9* device) noexcept
    : m_device(device)
    , m_count(0)
    , m_blob_used(0)
    , m_complete(true)
    , m_viewport_saved(false)
    , m_scissor_saved(false)
{
}

state_scope::~state_scope() noexcept
{
    restore();
}

state_scope::entry* state_scope::push(kind entry_kind) noexcept
{
    if(m_count >= k_max_entries) {
        m_complete = false;
        TW_LOG_ERROR("d3d9_state: scope full at {} entries - state not set because it could not be undone", k_max_entries);
        return nullptr;
    }

    entry* pushed = &m_entries[m_count++];

    pushed->entry_kind = entry_kind;
    pushed->index = 0;
    pushed->token = 0;
    pushed->count = 0;
    pushed->blob = 0;
    pushed->object = nullptr;

    return pushed;
}

void* state_scope::reserve(std::size_t bytes, std::uint16_t& offset) noexcept
{
    // Four-byte alignment is all any payload here needs (DWORDs, floats, matrices), and every size
    // that reaches this is already a multiple of four - the rounding is here so that stays true if
    // one ever is not.
    const std::size_t aligned = (m_blob_used + 3u) & ~static_cast<std::size_t>(3u);

    if(aligned + bytes > k_blob_bytes) {
        m_complete = false;
        TW_LOG_ERROR("d3d9_state: value arena full ({} of {} bytes used, wanted {})", m_blob_used, k_blob_bytes, bytes);
        return nullptr;
    }

    offset = static_cast<std::uint16_t>(aligned);
    m_blob_used = aligned + bytes;

    return m_blob.data() + aligned;
}

void state_scope::apply_object(kind entry_kind, DWORD index, IUnknown* object) noexcept
{
    switch(entry_kind) {
    case kind::texture:
        if(FAILED(m_device->SetTexture(index, reinterpret_cast<IDirect3DBaseTexture9*>(object)))) {
            m_complete = false;
        }
        break;
    case kind::vertex_shader:
        if(FAILED(m_device->SetVertexShader(reinterpret_cast<IDirect3DVertexShader9*>(object)))) {
            m_complete = false;
        }
        break;
    case kind::pixel_shader:
        if(FAILED(m_device->SetPixelShader(reinterpret_cast<IDirect3DPixelShader9*>(object)))) {
            m_complete = false;
        }
        break;
    case kind::vertex_declaration:
        if(FAILED(m_device->SetVertexDeclaration(reinterpret_cast<IDirect3DVertexDeclaration9*>(object)))) {
            m_complete = false;
        }
        break;
    case kind::indices:
        if(FAILED(m_device->SetIndices(reinterpret_cast<IDirect3DIndexBuffer9*>(object)))) {
            m_complete = false;
        }
        break;
    case kind::render_target:
        // D3D9 refuses to unbind render target zero, so a null there is never put back - and never
        // has to be, because a device that had nothing bound to it could not have been drawn into
        // in the first place.
        if(object != nullptr || index != 0) {
            if(FAILED(m_device->SetRenderTarget(index, reinterpret_cast<IDirect3DSurface9*>(object)))) {
                m_complete = false;
            }
        }
        break;
    case kind::depth_stencil:
        if(FAILED(m_device->SetDepthStencilSurface(reinterpret_cast<IDirect3DSurface9*>(object)))) {
            m_complete = false;
        }
        break;
    default:
        break;
    }
}

void state_scope::bind_object(kind entry_kind, DWORD index, IUnknown* current, IUnknown* wanted) noexcept
{
    // `current` arrives with a reference this function owns: either it becomes the entry's, or it is
    // dropped here.
    if(current == wanted) {
        release_object(current);
        return;
    }

    entry* pushed = push(entry_kind);
    if(pushed == nullptr) {
        release_object(current);
        return;
    }

    pushed->index = static_cast<std::uint8_t>(index);
    pushed->object = current;

    apply_object(entry_kind, index, wanted);
}

HRESULT state_scope::render_state(D3DRENDERSTATETYPE state, DWORD value) noexcept
{
    if(m_device == nullptr) {
        return D3DERR_INVALIDCALL;
    }

    DWORD previous = 0;
    const HRESULT read = m_device->GetRenderState(state, &previous);
    if(FAILED(read)) {
        m_complete = false;
        return read;
    }

    if(previous == value) {
        return D3D_OK;
    }

    entry* pushed = push(kind::render_state);
    if(pushed == nullptr) {
        return E_OUTOFMEMORY;
    }

    pushed->token = static_cast<std::uint16_t>(state);
    pushed->value = previous;

    const HRESULT result = m_device->SetRenderState(state, value);
    m_complete = m_complete && SUCCEEDED(result);
    return result;
}

void state_scope::stage_state(DWORD stage, D3DTEXTURESTAGESTATETYPE state, DWORD value) noexcept
{
    if(m_device == nullptr) {
        return;
    }

    DWORD previous = 0;
    if(FAILED(m_device->GetTextureStageState(stage, state, &previous))) {
        m_complete = false;
        return;
    }

    if(previous == value) {
        return;
    }

    entry* pushed = push(kind::stage_state);
    if(pushed == nullptr) {
        return;
    }

    pushed->index = static_cast<std::uint8_t>(stage);
    pushed->token = static_cast<std::uint16_t>(state);
    pushed->value = previous;

    if(FAILED(m_device->SetTextureStageState(stage, state, value))) {
        m_complete = false;
    }
}

HRESULT state_scope::sampler_state(DWORD sampler, D3DSAMPLERSTATETYPE state, DWORD value) noexcept
{
    if(m_device == nullptr) {
        return D3DERR_INVALIDCALL;
    }

    DWORD previous = 0;
    const HRESULT read = m_device->GetSamplerState(sampler, state, &previous);
    if(FAILED(read)) {
        m_complete = false;
        return read;
    }

    if(previous == value) {
        return D3D_OK;
    }

    entry* pushed = push(kind::sampler_state);
    if(pushed == nullptr) {
        return E_OUTOFMEMORY;
    }

    pushed->index = static_cast<std::uint8_t>(sampler);
    pushed->token = static_cast<std::uint16_t>(state);
    pushed->value = previous;

    const HRESULT result = m_device->SetSamplerState(sampler, state, value);
    m_complete = m_complete && SUCCEEDED(result);
    return result;
}

void state_scope::texture(DWORD stage, IDirect3DBaseTexture9* texture) noexcept
{
    if(m_device == nullptr) {
        return;
    }

    IDirect3DBaseTexture9* current = nullptr;
    if(FAILED(m_device->GetTexture(stage, &current))) {
        m_complete = false;
        return;
    }

    bind_object(kind::texture, stage, current, texture);
}

void state_scope::transform(D3DTRANSFORMSTATETYPE which, const D3DMATRIX& matrix) noexcept
{
    if(m_device == nullptr) {
        return;
    }

    std::uint16_t offset = 0;
    void* saved = reserve(sizeof(D3DMATRIX), offset);
    if(saved == nullptr) {
        return;
    }

    if(FAILED(m_device->GetTransform(which, static_cast<D3DMATRIX*>(saved)))) {
        m_complete = false;
        m_blob_used = offset;
        return;
    }

    if(std::memcmp(saved, &matrix, sizeof(D3DMATRIX)) == 0) {
        m_blob_used = offset;
        return;
    }

    entry* pushed = push(kind::transform);
    if(pushed == nullptr) {
        m_blob_used = offset;
        return;
    }

    pushed->token = static_cast<std::uint16_t>(which);
    pushed->blob = offset;

    m_device->SetTransform(which, &matrix);
}

void state_scope::vertex_shader(IDirect3DVertexShader9* shader) noexcept
{
    if(m_device == nullptr) {
        return;
    }

    IDirect3DVertexShader9* current = nullptr;
    if(FAILED(m_device->GetVertexShader(&current))) {
        m_complete = false;
        return;
    }

    bind_object(kind::vertex_shader, 0, current, shader);
}

void state_scope::pixel_shader(IDirect3DPixelShader9* shader) noexcept
{
    if(m_device == nullptr) {
        return;
    }

    IDirect3DPixelShader9* current = nullptr;
    if(FAILED(m_device->GetPixelShader(&current))) {
        m_complete = false;
        return;
    }

    bind_object(kind::pixel_shader, 0, current, shader);
}

void state_scope::vertex_declaration(IDirect3DVertexDeclaration9* declaration) noexcept
{
    if(m_device == nullptr) {
        return;
    }

    IDirect3DVertexDeclaration9* current = nullptr;
    if(FAILED(m_device->GetVertexDeclaration(&current))) {
        m_complete = false;
        return;
    }

    bind_object(kind::vertex_declaration, 0, current, declaration);
}

void state_scope::fvf(DWORD fvf) noexcept
{
    if(m_device == nullptr) {
        return;
    }

    // The cheap test first: an FVF that already matches means the declaration behind it matches too,
    // and neither has to be read or written.
    DWORD current_fvf = 0;
    if(fvf != 0 && SUCCEEDED(m_device->GetFVF(&current_fvf)) && current_fvf == fvf) {
        return;
    }

    IDirect3DVertexDeclaration9* current = nullptr;
    if(FAILED(m_device->GetVertexDeclaration(&current))) {
        m_complete = false;
        return;
    }

    entry* pushed = push(kind::vertex_declaration);
    if(pushed == nullptr) {
        release_object(current);
        return;
    }

    pushed->object = current;

    if(FAILED(m_device->SetFVF(fvf))) {
        m_complete = false;
    }
}

void state_scope::stream_source(UINT stream, IDirect3DVertexBuffer9* buffer, UINT offset, UINT stride) noexcept
{
    if(m_device == nullptr) {
        return;
    }

    IDirect3DVertexBuffer9* current = nullptr;
    UINT current_offset = 0;
    UINT current_stride = 0;

    if(FAILED(m_device->GetStreamSource(stream, &current, &current_offset, &current_stride))) {
        m_complete = false;
        return;
    }

    if(current == buffer && current_offset == offset && current_stride == stride) {
        release_object(current);
        return;
    }

    std::uint16_t blob = 0;
    auto* saved = static_cast<UINT*>(reserve(2 * sizeof(UINT), blob));
    if(saved == nullptr) {
        release_object(current);
        return;
    }

    saved[0] = current_offset;
    saved[1] = current_stride;

    entry* pushed = push(kind::stream_source);
    if(pushed == nullptr) {
        m_blob_used = blob;
        release_object(current);
        return;
    }

    pushed->index = static_cast<std::uint8_t>(stream);
    pushed->blob = blob;
    pushed->object = current;

    if(FAILED(m_device->SetStreamSource(stream, buffer, offset, stride))) {
        m_complete = false;
    }
}

void state_scope::stream_frequency(UINT stream, UINT frequency) noexcept
{
    if(m_device == nullptr) {
        return;
    }

    UINT previous = 0;
    if(FAILED(m_device->GetStreamSourceFreq(stream, &previous))) {
        m_complete = false;
        return;
    }
    if(previous == frequency) {
        return;
    }

    entry* pushed = push(kind::stream_frequency);
    if(pushed == nullptr) {
        return;
    }

    pushed->index = static_cast<std::uint8_t>(stream);
    pushed->value = previous;
    if(FAILED(m_device->SetStreamSourceFreq(stream, frequency))) {
        m_complete = false;
    }
}

void state_scope::indices(IDirect3DIndexBuffer9* buffer) noexcept
{
    if(m_device == nullptr) {
        return;
    }

    IDirect3DIndexBuffer9* current = nullptr;
    if(FAILED(m_device->GetIndices(&current))) {
        m_complete = false;
        return;
    }

    bind_object(kind::indices, 0, current, buffer);
}

bool state_scope::capture_viewport() noexcept
{
    if(m_viewport_saved) {
        return true;
    }

    if(m_device == nullptr) {
        m_complete = false;
        return false;
    }

    // Unconditional, unlike viewport(): the target change this precedes is about to replace the
    // viewport, so an equal value is not a no-op. Being ahead of the targets in the entry list is
    // what makes reverse restore put the original back after them.
    return save_viewport_if_changed(nullptr);
}

bool state_scope::capture_scissor() noexcept
{
    if(m_scissor_saved) {
        return true;
    }

    if(m_device == nullptr) {
        m_complete = false;
        return false;
    }

    // Unconditional, like capture_viewport(): SetRenderTarget resets the scissor rectangle to the
    // new surface, so the current one has to be in the entry list before the target write.
    std::uint16_t offset = 0;
    void* saved = reserve(sizeof(RECT), offset);
    if(saved == nullptr) {
        return false;
    }

    if(FAILED(m_device->GetScissorRect(static_cast<RECT*>(saved)))) {
        m_complete = false;
        m_blob_used = offset;
        return false;
    }

    entry* pushed = push(kind::scissor_rect);
    if(pushed == nullptr) {
        m_blob_used = offset;
        return false;
    }

    pushed->blob = offset;
    m_scissor_saved = true;

    return true;
}

void state_scope::viewport(const D3DVIEWPORT9& viewport) noexcept
{
    if(m_device == nullptr) {
        return;
    }

    if(m_viewport_saved) {
        // The original viewport is already recorded ahead of every target change, so this call has
        // nothing to save: it only changes what the pass draws with, and restore() still ends with
        // the recorded original. Reading the current value keeps an equal request free.
        D3DVIEWPORT9 current {};
        if(FAILED(m_device->GetViewport(&current))) {
            m_complete = false;
            return;
        }
        if(std::memcmp(&current, &viewport, sizeof(D3DVIEWPORT9)) == 0) {
            return;
        }
    }
    else if(!save_viewport_if_changed(&viewport)) {
        return;
    }

    if(FAILED(m_device->SetViewport(&viewport))) {
        m_complete = false;
    }
}

void state_scope::save_viewport() noexcept
{
    if(m_device != nullptr) {
        capture_viewport();
    }
}

bool state_scope::save_viewport_if_changed(const D3DVIEWPORT9* wanted) noexcept
{
    std::uint16_t offset = 0;
    void* saved = reserve(sizeof(D3DVIEWPORT9), offset);
    if(saved == nullptr) {
        return false;
    }

    if(FAILED(m_device->GetViewport(static_cast<D3DVIEWPORT9*>(saved)))) {
        m_complete = false;
        m_blob_used = offset;
        return false;
    }

    if(wanted != nullptr && std::memcmp(saved, wanted, sizeof(D3DVIEWPORT9)) == 0) {
        m_blob_used = offset;
        return false;
    }

    entry* pushed = push(kind::viewport);
    if(pushed == nullptr) {
        m_blob_used = offset;
        return false;
    }

    pushed->blob = offset;
    m_viewport_saved = true;

    return true;
}

void state_scope::scissor_rect(const RECT& rect) noexcept
{
    if(m_device == nullptr) {
        return;
    }

    if(m_scissor_saved) {
        // As with the viewport, the original scissor rectangle is already recorded ahead of every
        // target change, so this call has nothing to save.
        RECT current {};
        if(FAILED(m_device->GetScissorRect(&current))) {
            m_complete = false;
            return;
        }
        if(std::memcmp(&current, &rect, sizeof(RECT)) != 0) {
            if(FAILED(m_device->SetScissorRect(&rect))) {
                m_complete = false;
            }
        }
        return;
    }

    std::uint16_t offset = 0;
    void* saved = reserve(sizeof(RECT), offset);
    if(saved == nullptr) {
        return;
    }

    if(FAILED(m_device->GetScissorRect(static_cast<RECT*>(saved)))) {
        m_complete = false;
        m_blob_used = offset;
        return;
    }

    if(std::memcmp(saved, &rect, sizeof(RECT)) == 0) {
        m_blob_used = offset;
        return;
    }

    entry* pushed = push(kind::scissor_rect);
    if(pushed == nullptr) {
        m_blob_used = offset;
        return;
    }

    pushed->blob = offset;
    m_scissor_saved = true;

    if(FAILED(m_device->SetScissorRect(&rect))) {
        m_complete = false;
    }
}

void state_scope::constants(kind entry_kind, UINT first_register, std::span<const float> values, constant_restore restore) noexcept
{
    if(m_device == nullptr) {
        return;
    }

    const auto registers = static_cast<UINT>(values.size() / 4);
    if(registers == 0) {
        return;
    }

    const std::size_t bytes = static_cast<std::size_t>(registers) * 4 * sizeof(float);

    std::uint16_t offset = 0;
    void* saved = reserve(bytes, offset);
    if(saved == nullptr) {
        return;
    }

    auto* floats = static_cast<float*>(saved);

    const bool pixel = entry_kind == kind::pixel_constants;
    const HRESULT hr = pixel ? m_device->GetPixelShaderConstantF(first_register, floats, registers)
                             : m_device->GetVertexShaderConstantF(first_register, floats, registers);

    if(FAILED(hr)) {
        // Past the device's register count, most likely. Nothing is uploaded either, so the program
        // draws with whatever was there rather than the frame leaving registers nobody restores.
        m_complete = false;
        m_blob_used = offset;
        return;
    }

    const bool unchanged = std::memcmp(floats, values.data(), bytes) == 0;
    if(unchanged && restore == constant_restore::when_changed) {
        m_blob_used = offset;
        return;
    }

    entry* pushed = push(entry_kind);
    if(pushed == nullptr) {
        m_blob_used = offset;
        return;
    }

    pushed->token = static_cast<std::uint16_t>(first_register);
    pushed->count = static_cast<std::uint16_t>(registers);
    pushed->blob = offset;

    if(!unchanged) {
        const HRESULT set = pixel ? m_device->SetPixelShaderConstantF(first_register, values.data(), registers)
                                  : m_device->SetVertexShaderConstantF(first_register, values.data(), registers);
        m_complete = m_complete && SUCCEEDED(set);
    }
}

void state_scope::vertex_constants(UINT first_register, std::span<const float> values, constant_restore restore) noexcept
{
    constants(kind::vertex_constants, first_register, values, restore);
}

void state_scope::pixel_constants(UINT first_register, std::span<const float> values, constant_restore restore) noexcept
{
    constants(kind::pixel_constants, first_register, values, restore);
}

void state_scope::render_target(DWORD index, IDirect3DSurface9* surface) noexcept
{
    if(m_device == nullptr) {
        return;
    }

    // An unbound secondary slot is reported as D3DERR_NOTFOUND and is restored as null.
    IDirect3DSurface9* current = nullptr;
    const HRESULT read = m_device->GetRenderTarget(index, &current);
    if((FAILED(read) && (index == 0 || read != D3DERR_NOTFOUND)) || (index == 0 && current == nullptr)) {
        release_object(current);
        m_complete = false;
        return;
    }

    if(current == surface) {
        release_object(current);
        return;
    }

    // SetRenderTarget resets the viewport and the scissor rectangle to the new surface, so the
    // game's are captured before the write loses them. An unchanged target returns above and
    // records nothing.
    if(!capture_viewport() || !capture_scissor()) {
        release_object(current);
        return;
    }

    bind_object(kind::render_target, index, current, surface);
}

void state_scope::depth_stencil(IDirect3DSurface9* surface) noexcept
{
    if(m_device == nullptr) {
        return;
    }

    // A device created without a depth buffer fails here rather than returning null, and that is not
    // an error - it means there is nothing to put back.
    IDirect3DSurface9* current = nullptr;
    const HRESULT read = m_device->GetDepthStencilSurface(&current);
    if(FAILED(read) && read != D3DERR_NOTFOUND) {
        release_object(current);
        m_complete = false;
        return;
    }

    if(current == surface) {
        release_object(current);
        return;
    }

    // A depth change is a target change too: capture both rectangles before it.
    if(!capture_viewport() || !capture_scissor()) {
        release_object(current);
        return;
    }

    bind_object(kind::depth_stencil, 0, current, surface);
}

void state_scope::software_vertex_processing(BOOL enabled) noexcept
{
    if(m_device == nullptr) {
        return;
    }

    const BOOL current = m_device->GetSoftwareVertexProcessing();
    if(current == enabled) {
        return;
    }

    entry* pushed = push(kind::software_vertex_processing);
    if(pushed == nullptr) {
        return;
    }

    pushed->value = static_cast<DWORD>(current);

    m_device->SetSoftwareVertexProcessing(enabled);
}

void state_scope::restore() noexcept
{
    if(m_device == nullptr) {
        m_count = 0;
        m_blob_used = 0;
        m_viewport_saved = false;
        m_scissor_saved = false;
        return;
    }

    // Reverse order, so a state set twice inside one scope ends up holding what it held before the
    // first of the two.
    for(std::size_t i = m_count; i > 0; --i) {
        const entry& one = m_entries[i - 1];

        switch(one.entry_kind) {
        case kind::render_state:
            m_device->SetRenderState(static_cast<D3DRENDERSTATETYPE>(one.token), one.value);
            break;

        case kind::stage_state:
            m_device->SetTextureStageState(one.index, static_cast<D3DTEXTURESTAGESTATETYPE>(one.token), one.value);
            break;

        case kind::sampler_state:
            m_device->SetSamplerState(one.index, static_cast<D3DSAMPLERSTATETYPE>(one.token), one.value);
            break;

        case kind::transform:
            m_device->SetTransform(static_cast<D3DTRANSFORMSTATETYPE>(one.token), reinterpret_cast<const D3DMATRIX*>(&m_blob[one.blob]));
            break;

        case kind::viewport:
            m_device->SetViewport(reinterpret_cast<const D3DVIEWPORT9*>(&m_blob[one.blob]));
            break;

        case kind::scissor_rect:
            m_device->SetScissorRect(reinterpret_cast<const RECT*>(&m_blob[one.blob]));
            break;

        case kind::stream_source: {
            const auto* saved = reinterpret_cast<const UINT*>(&m_blob[one.blob]);
            m_device->SetStreamSource(one.index, reinterpret_cast<IDirect3DVertexBuffer9*>(one.object), saved[0], saved[1]);
            release_object(one.object);
            break;
        }
        case kind::stream_frequency:
            m_device->SetStreamSourceFreq(one.index, one.value);
            break;

        case kind::vertex_constants:
            m_device->SetVertexShaderConstantF(one.token, reinterpret_cast<const float*>(&m_blob[one.blob]), one.count);
            break;

        case kind::pixel_constants:
            m_device->SetPixelShaderConstantF(one.token, reinterpret_cast<const float*>(&m_blob[one.blob]), one.count);
            break;

        case kind::software_vertex_processing:
            m_device->SetSoftwareVertexProcessing(static_cast<BOOL>(one.value));
            break;

        default:
            apply_object(one.entry_kind, one.index, one.object);
            release_object(one.object);
            break;
        }
    }

    m_count = 0;
    m_blob_used = 0;
    m_viewport_saved = false;
    m_scissor_saved = false;
}
} // namespace tw::framework::d3d9
