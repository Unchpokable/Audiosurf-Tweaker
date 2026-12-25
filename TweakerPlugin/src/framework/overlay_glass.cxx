#include "pch.hxx"

#include "framework/overlay_glass.hxx"

#include "framework/d3d9_state.hxx"

#include "plugin/diagnostics.hxx"

#include "resource/resource.hxx"

#include "ui/backdrop.hxx"

#include <imgui.h>

namespace
{
using tw::framework::d3d9::state_scope;

// Position only (z unused) plus one texture coordinate: the FVF the shared vertex shader expects.
// Pixel coordinates are already in the destination target's pixels for every pass.
constexpr DWORD k_quad_fvf = D3DFVF_XYZ | D3DFVF_TEX1;

// Half-resolution targets are rounded up to this many pixels per axis, so a drag-resize crosses an
// allocation bucket only once per 128 target pixels. The high-water rule in ensure_pool() then means
// shrinking never allocates at all.
constexpr UINT k_pool_quantum = 64;
constexpr UINT k_resolve_quantum = 128;

// One tap spacing of the 9-tap kernel, as a fraction of the blur radius: four steps either side
// cover exactly blur_px target pixels, which is also how far the capture region is expanded.
constexpr float k_blur_step_fraction = 0.25f;

// Beyond this the blur is not worth its cost (and the capture margin would eat the screen).
constexpr float k_max_blur_px = 128.f;

constexpr std::string_view k_vertex_shader_key = "shaders/ui_backdrop.vs.fxo";
constexpr std::string_view k_blur_shader_key = "shaders/ui_backdrop_blur.ps.fxo";
constexpr std::string_view k_composite_shader_key = "shaders/ui_backdrop_composite.ps.fxo";

struct backdrop_vertex {
    float x;
    float y;
    float z;
    float u;
    float v;
};

struct target_pair {
    IDirect3DTexture9* texture = nullptr;
    IDirect3DSurface9* surface = nullptr;
};

struct pool {
    target_pair capture;
    target_pair blur_a;
    target_pair blur_b;
    UINT width = 0;
    UINT height = 0;
};

struct resolve_target {
    IDirect3DTexture9* texture = nullptr;
    IDirect3DSurface9* surface = nullptr;
    UINT width = 0;
    UINT height = 0;
};

// Where the captured image sits on the target and how big each of its two resolutions is. The
// half-resolution textures always cover the whole capture region: the region is grown to a quantized
// size rather than the texture being padded with unused border, so a clamped blur tap never reads
// stale texels outside the captured area.
struct capture_region {
    LONG left = 0;
    LONG top = 0;
    UINT full_width = 0;
    UINT full_height = 0;
    UINT half_width = 0;
    UINT half_height = 0;
};

struct capture_result {
    IDirect3DTexture9* texture = nullptr;
    capture_region region;
};

struct composite_input {
    LONG clip_l = 0;
    LONG clip_t = 0;
    LONG clip_r = 0;
    LONG clip_b = 0;
    float rect_l = 0.f;
    float rect_t = 0.f;
    float rect_w = 0.f;
    float rect_h = 0.f;
    float rounding = 0.f;
    float opacity = 0.f;
    bool noise = false;
    bool use_texture = false;
    IDirect3DTexture9* texture = nullptr;
    capture_region capture;
    UINT target_w = 0;
    UINT target_h = 0;
    ImVec4 tint {};
};

// Owns the AddRef that GetRenderTarget(0) returned for exactly the length of one callback.
class surface_ref {
public:
    surface_ref() noexcept = default;

    ~surface_ref() noexcept
    {
        reset();
    }

    surface_ref(const surface_ref&) = delete;
    surface_ref& operator=(const surface_ref&) = delete;

    IDirect3DSurface9** out() noexcept
    {
        return &m_value;
    }

    [[nodiscard]] IDirect3DSurface9* get() const noexcept
    {
        return m_value;
    }

    void reset() noexcept
    {
        if(m_value != nullptr) {
            m_value->Release();
            m_value = nullptr;
        }
    }

private:
    IDirect3DSurface9* m_value = nullptr;
};

IDirect3DDevice9* g_device = nullptr;
bool g_bound = false;
bool g_permanent_failure = false;
bool g_transient_failure = false;
bool g_warned_transient = false;
bool g_logged_first_pass = false;

IDirect3DVertexShader9* g_vertex_shader = nullptr;
IDirect3DPixelShader9* g_blur_shader = nullptr;
IDirect3DPixelShader9* g_composite_shader = nullptr;

pool g_pool;
resolve_target g_resolve;

void release_surface_and_texture(IDirect3DSurface9*& surface, IDirect3DTexture9*& texture) noexcept
{
    if(surface != nullptr) {
        surface->Release();
        surface = nullptr;
    }

    if(texture != nullptr) {
        texture->Release();
        texture = nullptr;
    }
}

bool pool_ready() noexcept
{
    return g_pool.width != 0 && g_pool.height != 0 && g_pool.capture.texture != nullptr && g_pool.capture.surface != nullptr
           && g_pool.blur_a.texture != nullptr && g_pool.blur_a.surface != nullptr && g_pool.blur_b.texture != nullptr
           && g_pool.blur_b.surface != nullptr;
}

bool shaders_ready() noexcept
{
    return g_vertex_shader != nullptr && g_blur_shader != nullptr && g_composite_shader != nullptr;
}

void release_pool() noexcept
{
    release_surface_and_texture(g_pool.capture.surface, g_pool.capture.texture);
    release_surface_and_texture(g_pool.blur_a.surface, g_pool.blur_a.texture);
    release_surface_and_texture(g_pool.blur_b.surface, g_pool.blur_b.texture);
    g_pool.width = 0;
    g_pool.height = 0;
}

void release_resolve() noexcept
{
    release_surface_and_texture(g_resolve.surface, g_resolve.texture);
    g_resolve.width = 0;
    g_resolve.height = 0;
}

void release_shaders() noexcept
{
    if(g_vertex_shader != nullptr) {
        g_vertex_shader->Release();
        g_vertex_shader = nullptr;
    }
    if(g_blur_shader != nullptr) {
        g_blur_shader->Release();
        g_blur_shader = nullptr;
    }
    if(g_composite_shader != nullptr) {
        g_composite_shader->Release();
        g_composite_shader = nullptr;
    }
}

// Drops every pointer without releasing anything. Only for the defensive path where a different
// device arrived without an unbind: whatever the old pointers referenced went with that device.
void forget_device_resources() noexcept
{
    g_pool = {};
    g_resolve = {};
    g_vertex_shader = nullptr;
    g_blur_shader = nullptr;
    g_composite_shader = nullptr;
}

UINT quantize_up(UINT value, UINT quantum) noexcept
{
    return value == 0 ? 0 : ((value + quantum - 1) / quantum) * quantum;
}

bool create_target(IDirect3DDevice9* device, UINT width, UINT height, target_pair& out, HRESULT& failure)
{
    HRESULT hr = device->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &out.texture, nullptr);
    if(FAILED(hr) || out.texture == nullptr) {
        failure = FAILED(hr) ? hr : E_FAIL;
        return false;
    }

    hr = out.texture->GetSurfaceLevel(0, &out.surface);
    if(FAILED(hr) || out.surface == nullptr) {
        failure = FAILED(hr) ? hr : E_FAIL;
        out.texture->Release();
        out.texture = nullptr;
        return false;
    }

    return true;
}

bool create_pool(IDirect3DDevice9* device, UINT width, UINT height, HRESULT& failure)
{
    release_pool();

    if(!create_target(device, width, height, g_pool.capture, failure) || !create_target(device, width, height, g_pool.blur_a, failure)
        || !create_target(device, width, height, g_pool.blur_b, failure)) {
        release_pool();
        return false;
    }

    g_pool.width = width;
    g_pool.height = height;

    return true;
}

bool ensure_pool(IDirect3DDevice9* device,
    UINT target_width,
    UINT target_height,
    LONG want_l,
    LONG want_t,
    LONG want_r,
    LONG want_b,
    capture_region& region,
    HRESULT& failure)
{
    const UINT want_w = static_cast<UINT>(want_r - want_l);
    const UINT want_h = static_cast<UINT>(want_b - want_t);
    if(want_w == 0 || want_h == 0 || target_width == 0 || target_height == 0) {
        failure = E_INVALIDARG;
        return false;
    }

    UINT alloc_w = quantize_up((want_w + 1u) / 2u, k_pool_quantum);
    UINT alloc_h = quantize_up((want_h + 1u) / 2u, k_pool_quantum);
    if(alloc_w * 2u > target_width) {
        alloc_w = (target_width + 1u) / 2u;
    }
    if(alloc_h * 2u > target_height) {
        alloc_h = (target_height + 1u) / 2u;
    }
    if(alloc_w == 0 || alloc_h == 0) {
        failure = E_INVALIDARG;
        return false;
    }

    UINT use_w = alloc_w;
    UINT use_h = alloc_h;

    if(pool_ready() && g_pool.width >= alloc_w && g_pool.height >= alloc_h) {
        // High-water: an older, larger target already fits; keep it and capture a larger region
        // around the rect rather than allocating again as the window shrinks.
        use_w = g_pool.width;
        use_h = g_pool.height;
    }
    else {
        // Grow only. A previous target that still fits is kept so a resize oscillating inside one
        // bucket does not allocate at all.
        if(pool_ready()) {
            if(g_pool.width > use_w && g_pool.width * 2u <= target_width + 1u) {
                use_w = g_pool.width;
            }
            if(g_pool.height > use_h && g_pool.height * 2u <= target_height + 1u) {
                use_h = g_pool.height;
            }
        }

        if(!create_pool(device, use_w, use_h, failure)) {
            return false;
        }
    }

    region.full_width = (std::min)(target_width, use_w * 2u);
    region.full_height = (std::min)(target_height, use_h * 2u);
    region.half_width = use_w;
    region.half_height = use_h;

    // The capture region always covers what was asked for (the quantized target is no smaller than
    // the requested one, and the target itself bounds both). Centring the extra room on the rect
    // keeps the blur margin symmetric.
    if(region.full_width < want_w || region.full_height < want_h) {
        failure = E_FAIL;
        return false;
    }

    const LONG extra_w = static_cast<LONG>(region.full_width - want_w);
    const LONG extra_h = static_cast<LONG>(region.full_height - want_h);
    const LONG max_left = static_cast<LONG>(target_width - region.full_width);
    const LONG max_top = static_cast<LONG>(target_height - region.full_height);

    region.left = std::clamp<LONG>(want_l - extra_w / 2, 0, max_left);
    region.top = std::clamp<LONG>(want_t - extra_h / 2, 0, max_top);

    return true;
}

bool ensure_resolve(IDirect3DDevice9* device, UINT width, UINT height, HRESULT& failure)
{
    if(g_resolve.texture != nullptr && g_resolve.surface != nullptr && g_resolve.width >= width && g_resolve.height >= height) {
        return true;
    }

    const UINT alloc_w = quantize_up((std::max)(width, g_resolve.width), k_resolve_quantum);
    const UINT alloc_h = quantize_up((std::max)(height, g_resolve.height), k_resolve_quantum);
    if(alloc_w == 0 || alloc_h == 0) {
        failure = E_INVALIDARG;
        return false;
    }

    release_resolve();

    target_pair made {};
    if(!create_target(device, alloc_w, alloc_h, made, failure)) {
        return false;
    }

    g_resolve.texture = made.texture;
    g_resolve.surface = made.surface;
    g_resolve.width = alloc_w;
    g_resolve.height = alloc_h;

    return true;
}

const DWORD* as_bytecode(std::span<const std::byte> bytes) noexcept
{
    if(bytes.size() < 4 || (bytes.size() % 4) != 0) {
        return nullptr;
    }
    if((reinterpret_cast<std::uintptr_t>(bytes.data()) % alignof(DWORD)) != 0) {
        return nullptr;
    }

    return reinterpret_cast<const DWORD*>(bytes.data());
}

bool create_shaders(IDirect3DDevice9* device) noexcept
{
    const auto vertex = tw::resource::get_resource(tw::resource::type::shader, k_vertex_shader_key);
    const auto blur = tw::resource::get_resource(tw::resource::type::shader, k_blur_shader_key);
    const auto composite = tw::resource::get_resource(tw::resource::type::shader, k_composite_shader_key);

    if(!vertex.has_value() || !blur.has_value() || !composite.has_value()) {
        TW_LOG_WARNING("overlay_glass: embedded backdrop shader resource missing - glass disabled until the device changes");
        return false;
    }

    const DWORD* vertex_code = as_bytecode(vertex->bytes);
    const DWORD* blur_code = as_bytecode(blur->bytes);
    const DWORD* composite_code = as_bytecode(composite->bytes);
    if(vertex_code == nullptr || blur_code == nullptr || composite_code == nullptr) {
        TW_LOG_WARNING(
            "overlay_glass: a backdrop shader resource is not valid compiled bytecode - glass disabled until the device changes");
        return false;
    }

    HRESULT hr = device->CreateVertexShader(vertex_code, &g_vertex_shader);
    if(FAILED(hr) || g_vertex_shader == nullptr) {
        TW_LOG_WARNING("overlay_glass: CreateVertexShader(vs_3_0) failed, hr=0x{:08X} - glass disabled until the device changes",
            static_cast<unsigned long>(hr));
        release_shaders();
        return false;
    }

    hr = device->CreatePixelShader(blur_code, &g_blur_shader);
    if(FAILED(hr) || g_blur_shader == nullptr) {
        TW_LOG_WARNING("overlay_glass: CreatePixelShader(blur ps_3_0) failed, hr=0x{:08X} - glass disabled until the device changes",
            static_cast<unsigned long>(hr));
        release_shaders();
        return false;
    }

    hr = device->CreatePixelShader(composite_code, &g_composite_shader);
    if(FAILED(hr) || g_composite_shader == nullptr) {
        TW_LOG_WARNING("overlay_glass: CreatePixelShader(composite ps_3_0) failed, hr=0x{:08X} - glass disabled until the device changes",
            static_cast<unsigned long>(hr));
        release_shaders();
        return false;
    }

    return true;
}

void note_transient_failure(const char* what, HRESULT hr = D3D_OK) noexcept
{
    g_transient_failure = true;
    if(g_warned_transient) {
        return;
    }
    g_warned_transient = true;

    if(hr != D3D_OK) {
        TW_LOG_WARNING("overlay_glass: {} (hr=0x{:08X}) - drawing the solid tint and retrying after the device resets",
            what,
            static_cast<unsigned long>(hr));
    }
    else {
        TW_LOG_WARNING("overlay_glass: {} - drawing the solid tint and retrying after the device resets", what);
    }
}

void apply_common_pass_states(state_scope& scope) noexcept
{
    scope.render_state(D3DRS_ZENABLE, D3DZB_FALSE);
    scope.render_state(D3DRS_ZWRITEENABLE, FALSE);
    scope.render_state(D3DRS_CULLMODE, D3DCULL_NONE);
    scope.render_state(D3DRS_LIGHTING, FALSE);
    scope.render_state(D3DRS_ALPHATESTENABLE, FALSE);
    scope.render_state(D3DRS_FOGENABLE, FALSE);
    scope.render_state(D3DRS_STENCILENABLE, FALSE);
    scope.render_state(D3DRS_CLIPPING, TRUE);
    scope.render_state(D3DRS_CLIPPLANEENABLE, 0);
    scope.render_state(D3DRS_VERTEXBLEND, D3DVBF_DISABLE);
    scope.render_state(D3DRS_INDEXEDVERTEXBLENDENABLE, FALSE);
    scope.render_state(D3DRS_SHADEMODE, D3DSHADE_GOURAUD);
    scope.render_state(D3DRS_SRGBWRITEENABLE, FALSE);
    scope.render_state(
        D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);
    scope.render_state(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
    scope.render_state(D3DRS_BLENDOP, D3DBLENDOP_ADD);
    scope.render_state(D3DRS_BLENDOPALPHA, D3DBLENDOP_ADD);
    scope.render_state(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    scope.render_state(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    scope.render_state(D3DRS_DITHERENABLE, FALSE);
}

void apply_linear_sampler(state_scope& scope) noexcept
{
    scope.sampler_state(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    scope.sampler_state(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    scope.sampler_state(0, D3DSAMP_ADDRESSW, D3DTADDRESS_CLAMP);
    scope.sampler_state(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    scope.sampler_state(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    scope.sampler_state(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    scope.sampler_state(0, D3DSAMP_SRGBTEXTURE, FALSE);
}

// A quad covering the whole half-resolution target: pixels 0..width, 0..height with UV 0..1. Every
// blur pass writes the full texture, so there is no unused border.
void make_full_quad(std::array<backdrop_vertex, 6>& out, UINT width, UINT height) noexcept
{
    const float w = static_cast<float>(width);
    const float h = static_cast<float>(height);

    const backdrop_vertex top_left { 0.f, 0.f, 0.f, 0.f, 0.f };
    const backdrop_vertex top_right { w, 0.f, 0.f, 1.f, 0.f };
    const backdrop_vertex bottom_left { 0.f, h, 0.f, 0.f, 1.f };
    const backdrop_vertex bottom_right { w, h, 0.f, 1.f, 1.f };

    out = { top_left, top_right, bottom_left, bottom_left, top_right, bottom_right };
}

// The visible rect in target pixels, UV spanning the blurred capture region it sits inside.
void make_textured_quad(
    std::array<backdrop_vertex, 6>& out, LONG left, LONG top, LONG right, LONG bottom, const capture_region& region) noexcept
{
    const float l = static_cast<float>(left);
    const float t = static_cast<float>(top);
    const float r = static_cast<float>(right);
    const float b = static_cast<float>(bottom);

    const float u_left = (l - static_cast<float>(region.left)) / static_cast<float>(region.full_width);
    const float u_right = (r - static_cast<float>(region.left)) / static_cast<float>(region.full_width);
    const float v_top = (t - static_cast<float>(region.top)) / static_cast<float>(region.full_height);
    const float v_bottom = (b - static_cast<float>(region.top)) / static_cast<float>(region.full_height);

    const backdrop_vertex top_left { l, t, 0.f, u_left, v_top };
    const backdrop_vertex top_right { r, t, 0.f, u_right, v_top };
    const backdrop_vertex bottom_left { l, b, 0.f, u_left, v_bottom };
    const backdrop_vertex bottom_right { r, b, 0.f, u_right, v_bottom };

    out = { top_left, top_right, bottom_left, bottom_left, top_right, bottom_right };
}

// Solid-fallback geometry: the visible rect only; UV is unused because has_texture = 0.
void make_clipped_quad(std::array<backdrop_vertex, 6>& out, LONG left, LONG top, LONG right, LONG bottom) noexcept
{
    const float l = static_cast<float>(left);
    const float t = static_cast<float>(top);
    const float r = static_cast<float>(right);
    const float b = static_cast<float>(bottom);

    const backdrop_vertex top_left { l, t, 0.f, 0.f, 0.f };
    const backdrop_vertex top_right { r, t, 0.f, 1.f, 0.f };
    const backdrop_vertex bottom_left { l, b, 0.f, 0.f, 1.f };
    const backdrop_vertex bottom_right { r, b, 0.f, 1.f, 1.f };

    out = { top_left, top_right, bottom_left, bottom_left, top_right, bottom_right };
}

void draw_quad(IDirect3DDevice9* device, const std::array<backdrop_vertex, 6>& quad) noexcept
{
    device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, quad.data(), sizeof(backdrop_vertex));
}

// DrawPrimitiveUP leaves stream 0 unbound (and its stride zero) after the draw, even on success. ImGui
// sets its own vertex stream once in ImGui_ImplDX9_RenderDrawData and does not rebind it before each
// command, so an unguarded DrawPrimitiveUP here empties the rest of the overlay: text and controls
// vanish in Debug and the AMD D3D9 driver faults in Release. Recording stream 0 in the pass's scope
// before every UP draw makes restore() put ImGui's vertex buffer back when the callback returns.
void prepare_draw_primitive_up(state_scope& scope) noexcept
{
    scope.stream_source(0, nullptr, 0, 0);
}

// The capture + blur half of one backdrop. Everything drawn here goes through one state_scope, which
// restores render targets, depth, viewport and scissor before it returns - the composite opens its
// own scope against whatever it put back.
bool capture_backdrop(IDirect3DDevice9* device,
    IDirect3DSurface9* target,
    const D3DSURFACE_DESC& target_desc,
    LONG want_l,
    LONG want_t,
    LONG want_r,
    LONG want_b,
    float blur_target,
    capture_result& out) noexcept
{
    const UINT target_width = target_desc.Width;
    const UINT target_height = target_desc.Height;
    const bool msaa = target_desc.MultiSampleType != D3DMULTISAMPLE_NONE;
    const bool use_blur = blur_target > 0.5f;

    HRESULT failure_hr = D3D_OK;
    capture_region region {};
    if(!ensure_pool(device, target_width, target_height, want_l, want_t, want_r, want_b, region, failure_hr)) {
        note_transient_failure("could not allocate the half-resolution backdrop targets", failure_hr);
        return false;
    }

    if(msaa && !ensure_resolve(device, target_width, target_height, failure_hr)) {
        note_transient_failure("could not allocate the MSAA resolve target", failure_hr);
        return false;
    }

    const RECT capture_src {
        region.left, region.top, region.left + static_cast<LONG>(region.full_width), region.top + static_cast<LONG>(region.full_height)
    };
    const RECT capture_dst { 0, 0, static_cast<LONG>(region.half_width), static_cast<LONG>(region.half_height) };
    const RECT full_target { 0, 0, static_cast<LONG>(target_width), static_cast<LONG>(target_height) };
    const D3DVIEWPORT9 pass_viewport { 0, 0, region.half_width, region.half_height, 0.f, 1.f };

    const char* failure = nullptr;
    bool ok = true;

    {
        state_scope scope(device);

        // Depth goes first (the scope records the viewport and scissor the target switch resets),
        // then the render target leaves the game's surface so StretchRect reads an unbound source.
        scope.depth_stencil(nullptr);
        scope.render_state(D3DRS_SCISSORTESTENABLE, FALSE);

        if(!scope.complete()) {
            failure = "state_scope could not save the device state for the capture pass";
            ok = false;
        }

        if(ok) {
            if(msaa) {
                scope.render_target(0, g_resolve.surface);
                if(!scope.complete()) {
                    failure = "state_scope could not bind the MSAA resolve target";
                    ok = false;
                }
                if(ok) {
                    const HRESULT hr = device->StretchRect(target, &full_target, g_resolve.surface, &full_target, D3DTEXF_NONE);
                    if(FAILED(hr)) {
                        failure = "MSAA resolve StretchRect failed";
                        failure_hr = hr;
                        ok = false;
                    }
                }

                if(ok) {
                    scope.render_target(0, g_pool.capture.surface);
                    if(!scope.complete()) {
                        failure = "state_scope could not bind the capture target";
                        ok = false;
                    }
                }

                if(ok) {
                    const HRESULT hr =
                        device->StretchRect(g_resolve.surface, &capture_src, g_pool.capture.surface, &capture_dst, D3DTEXF_LINEAR);
                    if(FAILED(hr)) {
                        failure = "capture StretchRect from the resolved target failed";
                        failure_hr = hr;
                        ok = false;
                    }
                }
            }
            else {
                scope.render_target(0, g_pool.capture.surface);
                if(!scope.complete()) {
                    failure = "state_scope could not bind the capture target";
                    ok = false;
                }
                if(ok) {
                    const HRESULT hr = device->StretchRect(target, &capture_src, g_pool.capture.surface, &capture_dst, D3DTEXF_LINEAR);
                    if(FAILED(hr)) {
                        failure = "capture StretchRect failed";
                        failure_hr = hr;
                        ok = false;
                    }
                }
            }
        }

        if(ok && use_blur) {
            apply_common_pass_states(scope);
            scope.render_state(D3DRS_ALPHABLENDENABLE, FALSE);
            scope.vertex_shader(g_vertex_shader);
            scope.pixel_shader(g_blur_shader);
            scope.fvf(k_quad_fvf);
            apply_linear_sampler(scope);

            const float vertex_constants[4] { static_cast<float>(region.half_width), static_cast<float>(region.half_height), 0.f, 0.f };
            scope.vertex_constants(0, std::span<const float>(vertex_constants, 4));

            std::array<backdrop_vertex, 6> quad {};
            make_full_quad(quad, region.half_width, region.half_height);

            const float step_u = blur_target * k_blur_step_fraction / static_cast<float>(region.full_width);
            const float step_v = blur_target * k_blur_step_fraction / static_cast<float>(region.full_height);

            // Horizontal: capture -> blur_a.
            scope.render_target(0, g_pool.blur_a.surface);
            scope.viewport(pass_viewport);
            scope.texture(0, g_pool.capture.texture);
            prepare_draw_primitive_up(scope);
            const float horizontal_step[4] { step_u, 0.f, 0.f, 0.f };
            scope.pixel_constants(0, std::span<const float>(horizontal_step, 4));

            if(!scope.complete()) {
                failure = "state_scope could not set the horizontal blur pass state";
                ok = false;
            }
            else {
                draw_quad(device, quad);
            }

            // Vertical: blur_a -> blur_b. The same quad covers the second target in its own pixels.
            if(ok) {
                scope.render_target(0, g_pool.blur_b.surface);
                scope.viewport(pass_viewport);
                scope.texture(0, g_pool.blur_a.texture);
                prepare_draw_primitive_up(scope);
                const float vertical_step[4] { 0.f, step_v, 0.f, 0.f };
                scope.pixel_constants(0, std::span<const float>(vertical_step, 4));

                if(!scope.complete()) {
                    failure = "state_scope could not set the vertical blur pass state";
                    ok = false;
                }
                else {
                    draw_quad(device, quad);
                }
            }
        }
    } // state_scope restores RT/depth/viewport/scissor here, before the composite opens its own.

    if(!ok) {
        note_transient_failure(failure != nullptr ? failure : "capture pass state could not be installed", failure_hr);
        return false;
    }

    out.texture = use_blur ? g_pool.blur_b.texture : g_pool.capture.texture;
    out.region = region;

    return true;
}

// The final composite (or the solid fallback: has_texture = 0). Draws into whatever render target is
// bound when called - the capture scope has already restored the game's target.
bool composite_pass(IDirect3DDevice9* device, const composite_input& input) noexcept
{
    bool drawn = false;

    {
        state_scope scope(device);

        apply_common_pass_states(scope);
        scope.render_state(D3DRS_ALPHABLENDENABLE, TRUE);
        scope.render_state(D3DRS_SCISSORTESTENABLE, TRUE);

        const RECT clip_rect { input.clip_l, input.clip_t, input.clip_r, input.clip_b };
        scope.scissor_rect(clip_rect);

        const D3DVIEWPORT9 viewport { 0, 0, input.target_w, input.target_h, 0.f, 1.f };
        scope.viewport(viewport);

        scope.vertex_shader(g_vertex_shader);
        scope.pixel_shader(g_composite_shader);
        scope.fvf(k_quad_fvf);
        apply_linear_sampler(scope);

        const float vertex_constants[4] { static_cast<float>(input.target_w), static_cast<float>(input.target_h), 0.f, 0.f };
        const float geometry[4] { input.rect_l, input.rect_t, input.rect_w, input.rect_h };
        const float tint[4] { input.tint.x, input.tint.y, input.tint.z, input.tint.w };
        const float parameters[4] { input.rounding, input.opacity, input.use_texture ? 1.f : 0.f, input.noise ? 1.f : 0.f };

        scope.vertex_constants(0, std::span<const float>(vertex_constants, 4));
        scope.pixel_constants(0, std::span<const float>(geometry, 4));
        scope.pixel_constants(1, std::span<const float>(tint, 4));
        scope.pixel_constants(2, std::span<const float>(parameters, 4));
        scope.texture(0, input.use_texture ? input.texture : nullptr);
        prepare_draw_primitive_up(scope);

        if(scope.complete()) {
            std::array<backdrop_vertex, 6> quad {};
            if(input.use_texture) {
                make_textured_quad(quad, input.clip_l, input.clip_t, input.clip_r, input.clip_b, input.capture);
            }
            else {
                make_clipped_quad(quad, input.clip_l, input.clip_t, input.clip_r, input.clip_b);
            }

            draw_quad(device, quad);
            drawn = true;
        }
    }

    return drawn;
}

struct solid_vertex {
    float x;
    float y;
    float z;
    float rhw;
    D3DCOLOR color;
};

constexpr DWORD k_solid_fvf = D3DFVF_XYZRHW | D3DFVF_DIFFUSE;

// Last resort when the composite pass itself could not install its state: a plain fixed-function
// quad in tint.rgb at opacity, through the same scissor. No shader, no texture, square corners - but
// a window whose callback was already recorded does not lose its whole background for the frame.
bool paint_fixed_solid(IDirect3DDevice9* device,
    UINT target_width,
    UINT target_height,
    LONG clip_l,
    LONG clip_t,
    LONG clip_r,
    LONG clip_b,
    const ImVec4& tint,
    float opacity) noexcept
{
    const auto channel = [](float value) -> DWORD {
        return static_cast<DWORD>(std::lround(std::clamp(value, 0.f, 1.f) * 255.f));
    };
    const D3DCOLOR color = D3DCOLOR_ARGB(channel(opacity), channel(tint.x), channel(tint.y), channel(tint.z));

    // Pre-transformed coordinates address pixel corners; the half-pixel shift is the same correction
    // sky_target's blit makes so the quad lands on the intended integer pixel range.
    const float left = static_cast<float>(clip_l) - 0.5f;
    const float top = static_cast<float>(clip_t) - 0.5f;
    const float right = static_cast<float>(clip_r) - 0.5f;
    const float bottom = static_cast<float>(clip_b) - 0.5f;

    const solid_vertex vertices[6] {
        { left, top, 0.f, 1.f, color },
        { right, top, 0.f, 1.f, color },
        { left, bottom, 0.f, 1.f, color },
        { left, bottom, 0.f, 1.f, color },
        { right, top, 0.f, 1.f, color },
        { right, bottom, 0.f, 1.f, color },
    };

    bool drawn = false;

    {
        state_scope scope(device);

        apply_common_pass_states(scope);
        scope.render_state(D3DRS_ALPHABLENDENABLE, TRUE);
        scope.render_state(D3DRS_SCISSORTESTENABLE, TRUE);

        const RECT clip_rect { clip_l, clip_t, clip_r, clip_b };
        scope.scissor_rect(clip_rect);

        const D3DVIEWPORT9 viewport { 0, 0, target_width, target_height, 0.f, 1.f };
        scope.viewport(viewport);

        scope.vertex_shader(nullptr);
        scope.pixel_shader(nullptr);
        scope.fvf(k_solid_fvf);
        scope.texture(0, nullptr);
        prepare_draw_primitive_up(scope);

        scope.stage_state(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        scope.stage_state(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
        scope.stage_state(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
        scope.stage_state(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);

        for(DWORD stage = 1; stage < 8; ++stage) {
            scope.stage_state(stage, D3DTSS_COLOROP, D3DTOP_DISABLE);
            scope.stage_state(stage, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
        }

        if(scope.complete()) {
            device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, vertices, sizeof(solid_vertex));
            drawn = true;
        }
    }

    return drawn;
}

ImVec4 sanitize_tint(const ImVec4& value) noexcept
{
    const auto channel = [](float v, float fallback) noexcept {
        return std::isfinite(v) ? std::clamp(v, 0.f, 1.f) : fallback;
    };

    return ImVec4 { channel(value.x, 0.f), channel(value.y, 0.f), channel(value.z, 0.f), channel(value.w, 1.f) };
}

void paint_backdrop(ImDrawList* /*draw*/, const ImRect& rect, const tw::ui::backdrop::style& material, float opacity) noexcept
{
    if(g_device == nullptr || !g_bound || g_permanent_failure) {
        return;
    }
    if(!(opacity > 0.001f) || !(rect.Max.x > rect.Min.x) || !(rect.Max.y > rect.Min.y)) {
        return;
    }

    IDirect3DDevice9* const device = g_device;

    // The DX9 backend builds its viewport from DrawData's DisplayPos/DisplaySize (DisplaySize equals
    // io.DisplaySize for the single-viewport overlay), and the rect arrives in those same logical
    // screen coordinates.
    const ImDrawData* const draw_data = ImGui::GetDrawData();
    const ImVec2 display_pos = draw_data != nullptr ? draw_data->DisplayPos : ImVec2 { 0.f, 0.f };
    const ImVec2 display_size = draw_data != nullptr ? draw_data->DisplaySize : ImGui::GetIO().DisplaySize;
    if(!(display_size.x > 0.f) || !(display_size.y > 0.f)) {
        return;
    }

    surface_ref target;
    if(FAILED(device->GetRenderTarget(0, target.out())) || target.get() == nullptr) {
        return;
    }

    D3DSURFACE_DESC target_desc {};
    if(FAILED(target.get()->GetDesc(&target_desc)) || target_desc.Width == 0 || target_desc.Height == 0) {
        return;
    }

    const float target_w = static_cast<float>(target_desc.Width);
    const float target_h = static_cast<float>(target_desc.Height);
    const float scale_x = target_w / display_size.x;
    const float scale_y = target_h / display_size.y;
    if(!(scale_x > 0.f) || !(scale_y > 0.f)) {
        return;
    }

    // The authored rect in target pixels. Left unclamped: the SDF mask must still see the real
    // corners of a window hanging off the target edge, while the quad and scissor are the visible
    // part (rect ∩ target). The callback contract carries no ImDrawCmd, so there is no separate
    // draw-list clip rectangle to intersect with; for the windows and popups this backend serves,
    // the rect is the window rect and clamping to the target is the clip.
    const float rect_l = (rect.Min.x - display_pos.x) * scale_x;
    const float rect_t = (rect.Min.y - display_pos.y) * scale_y;
    const float rect_r = (rect.Max.x - display_pos.x) * scale_x;
    const float rect_b = (rect.Max.y - display_pos.y) * scale_y;
    if(!std::isfinite(rect_l) || !std::isfinite(rect_t) || !std::isfinite(rect_r) || !std::isfinite(rect_b)) {
        return;
    }

    const LONG clip_l = static_cast<LONG>(std::floor(std::clamp(rect_l, 0.f, target_w)));
    const LONG clip_t = static_cast<LONG>(std::floor(std::clamp(rect_t, 0.f, target_h)));
    const LONG clip_r = static_cast<LONG>(std::ceil(std::clamp(rect_r, 0.f, target_w)));
    const LONG clip_b = static_cast<LONG>(std::ceil(std::clamp(rect_b, 0.f, target_h)));
    if(clip_r <= clip_l || clip_b <= clip_t) {
        return;
    }

    const float effective_opacity = (std::min)(opacity, 1.f);

    float blur_target = std::isfinite(material.blur_px) ? material.blur_px * scale_x : 0.f;
    blur_target = std::clamp(blur_target, 0.f, k_max_blur_px);
    const bool use_blur = blur_target > 0.5f;
    const LONG margin = use_blur ? static_cast<LONG>(std::ceil(blur_target)) : 0;

    const LONG want_l = static_cast<LONG>(std::clamp(std::floor(rect_l) - static_cast<float>(margin), 0.f, target_w));
    const LONG want_t = static_cast<LONG>(std::clamp(std::floor(rect_t) - static_cast<float>(margin), 0.f, target_h));
    const LONG want_r = static_cast<LONG>(std::clamp(std::ceil(rect_r) + static_cast<float>(margin), 0.f, target_w));
    const LONG want_b = static_cast<LONG>(std::clamp(std::ceil(rect_b) + static_cast<float>(margin), 0.f, target_h));

    capture_result capture {};
    bool captured = false;
    if(!g_transient_failure && want_r > want_l && want_b > want_t) {
        captured = capture_backdrop(device, target.get(), target_desc, want_l, want_t, want_r, want_b, blur_target, capture);
    }

    const ImVec4 tint = sanitize_tint(material.tint);
    const float rounding_target = std::isfinite(material.rounding) ? (std::max)(material.rounding, 0.f) * scale_x : 0.f;

    composite_input composite {};
    composite.clip_l = clip_l;
    composite.clip_t = clip_t;
    composite.clip_r = clip_r;
    composite.clip_b = clip_b;
    composite.rect_l = rect_l;
    composite.rect_t = rect_t;
    composite.rect_w = rect_r - rect_l;
    composite.rect_h = rect_b - rect_t;
    composite.rounding = rounding_target;
    composite.opacity = effective_opacity;
    composite.noise = material.noise;
    composite.use_texture = captured;
    composite.texture = captured ? capture.texture : nullptr;
    composite.capture = capture.region;
    composite.target_w = target_desc.Width;
    composite.target_h = target_desc.Height;
    composite.tint = tint;

    bool composited = false;
    if(shaders_ready()) {
        composited = composite_pass(device, composite);

        if(composited && captured && !g_logged_first_pass) {
            g_logged_first_pass = true;
            TW_LOG_INFO("overlay_glass: first backdrop pass: target={}x{} format=0x{:08X} msaa={} scale={:.3f} blur={:.1f}px capture={}x{} "
                        "-> {}x{}",
                target_desc.Width,
                target_desc.Height,
                static_cast<unsigned long>(target_desc.Format),
                static_cast<unsigned long>(target_desc.MultiSampleType),
                scale_x,
                blur_target,
                capture.region.full_width,
                capture.region.full_height,
                capture.region.half_width,
                capture.region.half_height);
        }
    }

    if(!composited) {
        // The composite state could not be installed (or the shaders are gone, which should be
        // impossible while the backend is registered). Latch the transient failure once, then fall
        // back to a plain fixed-function quad so a window whose callback was already recorded does
        // not lose its background for the frame.
        note_transient_failure("the backdrop composite state could not be installed");
        paint_fixed_solid(device, target_desc.Width, target_desc.Height, clip_l, clip_t, clip_r, clip_b, tint, effective_opacity);
    }
}

const tw::ui::backdrop::backend g_backend { &paint_backdrop };
} // namespace

namespace tw::framework::overlay_glass
{
bool initialize(IDirect3DDevice9* device) noexcept
{
    if(device == nullptr) {
        return false;
    }

    if(g_device == device) {
        // Idempotent while bound; after a permanent shader failure this is the latch that keeps the
        // backend off until a different device arrives.
        return g_bound;
    }

    tw::ui::backdrop::set_backend(nullptr);

    if(g_device != nullptr) {
        // A different device without a preceding unbind: its children may already be gone, so the
        // pointers are dropped instead of released through a device that might be dead.
        forget_device_resources();
    }

    g_device = device;
    g_bound = false;
    g_permanent_failure = false;
    g_transient_failure = false;
    g_warned_transient = false;
    g_logged_first_pass = false;

    if(!create_shaders(device)) {
        // Permanent for this device: no backend is registered, so paint::window_begin and popup_menu
        // take their own solid-fill branch and record no callback at all. Retried on a new device.
        g_permanent_failure = true;
        return false;
    }

    g_bound = true;
    tw::ui::backdrop::set_backend(&g_backend);

    TW_LOG_INFO("overlay_glass: bound to device={}", static_cast<const void*>(device));

    return true;
}

void on_device_lost() noexcept
{
    if(g_device == nullptr) {
        return;
    }

    // Render targets are D3DPOOL_DEFAULT: every one of them has to be gone before Reset succeeds.
    // The shaders and the backend registration survive - shaders are not affected by Reset.
    release_pool();
    release_resolve();
    g_transient_failure = false;
    g_warned_transient = false;
}

void on_device_reset() noexcept
{
    // Targets are created lazily on the next backdrop, so there is nothing to rebuild here - only
    // the transient-failure latch is re-armed.
    g_transient_failure = false;
    g_warned_transient = false;
}

void shutdown() noexcept
{
    tw::ui::backdrop::set_backend(nullptr);

    if(g_device != nullptr) {
        release_pool();
        release_resolve();
        release_shaders();
    }

    forget_device_resources();

    g_device = nullptr;
    g_bound = false;
    g_permanent_failure = false;
    g_transient_failure = false;
    g_warned_transient = false;
    g_logged_first_pass = false;
}

bool is_ready() noexcept
{
    return g_device != nullptr && g_bound && !g_permanent_failure && shaders_ready();
}
} // namespace tw::framework::overlay_glass
