// GL reference implementation of tw::ui::backdrop::backend for the snapshot stand and the interactive
// smoke window. The D3D9 backend in the plugin (framework/overlay_glass) is the production one; this
// one exists so the draw order, rounded mask, tint/opacity composite and popup-over-menu cases can be
// checked on the GL stand without a D3D device.
//
// The callback runs inside ImGui_ImplOpenGL3_RenderDrawData, between its own draw commands. It reads
// the current framebuffer (the background draw list and every window already below this one are in
// it), blurs the region under `rect` on the CPU, builds an RGBA texture with the rounded-SDF
// coverage, tint mix and opacity, and draws it as one quad with a small GLSL program. Everything it
// changes in GL state is saved and restored: ImGui's GL3 backend keeps drawing with its own program,
// VAO, buffers, texture, blend and scissor right after the callback returns.
#include "gl_backdrop.hxx"

#include "ui/backdrop.hxx"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <GL/gl.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

namespace
{
// Constants newer than the Windows SDK's GL 1.1 header. The k_ prefix keeps them out of the way of
// whatever the platform header happens to define.
constexpr GLenum k_array_buffer = 0x8892;
constexpr GLenum k_array_buffer_binding = 0x8894;
constexpr GLenum k_vertex_array_binding = 0x85B5;
constexpr GLenum k_sampler_binding = 0x8919;
constexpr GLenum k_texture0 = 0x84C0;
constexpr GLenum k_active_texture = 0x84E0;
constexpr GLenum k_current_program = 0x8B8D;
constexpr GLenum k_texture_binding_2d = 0x8069;
constexpr GLenum k_clamp_to_edge = 0x812F;
constexpr GLenum k_rgba8 = 0x8058;
constexpr GLenum k_pixel_pack_buffer = 0x88EB;
constexpr GLenum k_pixel_unpack_buffer = 0x88EC;
constexpr GLenum k_pixel_pack_buffer_binding = 0x88ED;
constexpr GLenum k_pixel_unpack_buffer_binding = 0x88EF;
constexpr GLenum k_pack_alignment = 0x0D05;
constexpr GLenum k_unpack_alignment = 0x0CF5;
constexpr GLenum k_pack_row_length = 0x0D02;
constexpr GLenum k_unpack_row_length = 0x0CF2;
constexpr GLenum k_blend_src_rgb = 0x80C9;
constexpr GLenum k_blend_dst_rgb = 0x80C8;
constexpr GLenum k_blend_src_alpha = 0x80CB;
constexpr GLenum k_blend_dst_alpha = 0x80CA;
constexpr GLenum k_blend_equation_rgb = 0x8009;
constexpr GLenum k_blend_equation_alpha = 0x883D;
constexpr GLenum k_func_add = 0x8006;
constexpr GLenum k_vertex_shader = 0x8B31;
constexpr GLenum k_fragment_shader = 0x8B30;
constexpr GLenum k_compile_status = 0x8B81;
constexpr GLenum k_link_status = 0x8B82;
constexpr GLenum k_stream_draw = 0x88E0;

using active_texture_fn = void(APIENTRY*)(GLenum);
using blend_func_separate_fn = void(APIENTRY*)(GLenum, GLenum, GLenum, GLenum);
using blend_equation_separate_fn = void(APIENTRY*)(GLenum, GLenum);
using bind_buffer_fn = void(APIENTRY*)(GLenum, GLuint);
using gen_buffers_fn = void(APIENTRY*)(GLsizei, GLuint*);
using delete_buffers_fn = void(APIENTRY*)(GLsizei, const GLuint*);
using buffer_data_fn = void(APIENTRY*)(GLenum, std::ptrdiff_t, const void*, GLenum);
using bind_vertex_array_fn = void(APIENTRY*)(GLuint);
using gen_vertex_arrays_fn = void(APIENTRY*)(GLsizei, GLuint*);
using delete_vertex_arrays_fn = void(APIENTRY*)(GLsizei, const GLuint*);
using enable_vertex_attrib_array_fn = void(APIENTRY*)(GLuint);
using vertex_attrib_pointer_fn = void(APIENTRY*)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void*);
using create_shader_fn = GLuint(APIENTRY*)(GLenum);
using shader_source_fn = void(APIENTRY*)(GLuint, GLsizei, const char* const*, const GLint*);
using compile_shader_fn = void(APIENTRY*)(GLuint);
using get_shader_iv_fn = void(APIENTRY*)(GLuint, GLenum, GLint*);
using get_shader_info_log_fn = void(APIENTRY*)(GLuint, GLsizei, GLsizei*, char*);
using delete_shader_fn = void(APIENTRY*)(GLuint);
using create_program_fn = GLuint(APIENTRY*)();
using attach_shader_fn = void(APIENTRY*)(GLuint, GLuint);
using link_program_fn = void(APIENTRY*)(GLuint);
using get_program_iv_fn = void(APIENTRY*)(GLuint, GLenum, GLint*);
using get_program_info_log_fn = void(APIENTRY*)(GLuint, GLsizei, GLsizei*, char*);
using delete_program_fn = void(APIENTRY*)(GLuint);
using use_program_fn = void(APIENTRY*)(GLuint);
using get_uniform_location_fn = GLint(APIENTRY*)(GLuint, const char*);
using uniform1i_fn = void(APIENTRY*)(GLint, GLint);
using bind_attrib_location_fn = void(APIENTRY*)(GLuint, GLuint, const char*);
using bind_frag_data_location_fn = void(APIENTRY*)(GLuint, GLuint, const char*);
using bind_sampler_fn = void(APIENTRY*)(GLuint, GLuint);

template<typename TFn>
bool get_gl_proc(TFn& fn, const char* name)
{
    fn = reinterpret_cast<TFn>(::wglGetProcAddress(name));
    return fn != nullptr;
}

struct gl_api {
    bool ok = false;

    active_texture_fn active_texture = nullptr;
    blend_func_separate_fn blend_func_separate = nullptr;
    blend_equation_separate_fn blend_equation_separate = nullptr;
    bind_buffer_fn bind_buffer = nullptr;
    gen_buffers_fn gen_buffers = nullptr;
    delete_buffers_fn delete_buffers = nullptr;
    buffer_data_fn buffer_data = nullptr;
    bind_vertex_array_fn bind_vertex_array = nullptr;
    gen_vertex_arrays_fn gen_vertex_arrays = nullptr;
    delete_vertex_arrays_fn delete_vertex_arrays = nullptr;
    enable_vertex_attrib_array_fn enable_vertex_attrib_array = nullptr;
    vertex_attrib_pointer_fn vertex_attrib_pointer = nullptr;
    create_shader_fn create_shader = nullptr;
    shader_source_fn shader_source = nullptr;
    compile_shader_fn compile_shader = nullptr;
    get_shader_iv_fn get_shader_iv = nullptr;
    get_shader_info_log_fn get_shader_info_log = nullptr;
    delete_shader_fn delete_shader = nullptr;
    create_program_fn create_program = nullptr;
    attach_shader_fn attach_shader = nullptr;
    link_program_fn link_program = nullptr;
    get_program_iv_fn get_program_iv = nullptr;
    get_program_info_log_fn get_program_info_log = nullptr;
    delete_program_fn delete_program = nullptr;
    use_program_fn use_program = nullptr;
    get_uniform_location_fn get_uniform_location = nullptr;
    uniform1i_fn uniform1i = nullptr;
    bind_attrib_location_fn bind_attrib_location = nullptr;
    bind_frag_data_location_fn bind_frag_data_location = nullptr;
    bind_sampler_fn bind_sampler = nullptr; // optional, GL 3.3+

    bool load()
    {
        const bool loaded =
            get_gl_proc(active_texture, "glActiveTexture") && get_gl_proc(blend_func_separate, "glBlendFuncSeparate")
            && get_gl_proc(blend_equation_separate, "glBlendEquationSeparate") && get_gl_proc(bind_buffer, "glBindBuffer")
            && get_gl_proc(gen_buffers, "glGenBuffers") && get_gl_proc(delete_buffers, "glDeleteBuffers")
            && get_gl_proc(buffer_data, "glBufferData") && get_gl_proc(bind_vertex_array, "glBindVertexArray")
            && get_gl_proc(gen_vertex_arrays, "glGenVertexArrays") && get_gl_proc(delete_vertex_arrays, "glDeleteVertexArrays")
            && get_gl_proc(enable_vertex_attrib_array, "glEnableVertexAttribArray")
            && get_gl_proc(vertex_attrib_pointer, "glVertexAttribPointer") && get_gl_proc(create_shader, "glCreateShader")
            && get_gl_proc(shader_source, "glShaderSource") && get_gl_proc(compile_shader, "glCompileShader")
            && get_gl_proc(get_shader_iv, "glGetShaderiv") && get_gl_proc(get_shader_info_log, "glGetShaderInfoLog")
            && get_gl_proc(delete_shader, "glDeleteShader") && get_gl_proc(create_program, "glCreateProgram")
            && get_gl_proc(attach_shader, "glAttachShader") && get_gl_proc(link_program, "glLinkProgram")
            && get_gl_proc(get_program_iv, "glGetProgramiv") && get_gl_proc(get_program_info_log, "glGetProgramInfoLog")
            && get_gl_proc(delete_program, "glDeleteProgram") && get_gl_proc(use_program, "glUseProgram")
            && get_gl_proc(get_uniform_location, "glGetUniformLocation") && get_gl_proc(uniform1i, "glUniform1i")
            && get_gl_proc(bind_attrib_location, "glBindAttribLocation") && get_gl_proc(bind_frag_data_location, "glBindFragDataLocation");
        if(!loaded) {
            return false;
        }
        // Optional: a sampler object bound on unit 0 would override the texture's own filter/wrap.
        (void)get_gl_proc(bind_sampler, "glBindSampler");
        return true;
    }
};

const gl_api& api()
{
    static gl_api table;
    static bool loaded = false;
    if(!loaded) {
        loaded = true;
        table.ok = table.load();
        if(!table.ok) {
            std::fprintf(stderr, "gl_backdrop: cannot load the GL 3.x entry points\n");
        }
    }
    return table;
}

int query_gl_version()
{
    const char* version = reinterpret_cast<const char*>(::glGetString(GL_VERSION));
    if(version == nullptr) {
        return 0;
    }

    int major = 0;
    while(*version >= '0' && *version <= '9') {
        major = major * 10 + (*version - '0');
        ++version;
    }
    int minor = 0;
    if(*version == '.') {
        ++version;
        while(*version >= '0' && *version <= '9') {
            minor = minor * 10 + (*version - '0');
            ++version;
        }
    }
    return major * 10 + minor;
}

// One quad: NDC position and texture coordinates, uploaded to the VBO before every draw.
struct vertex {
    float x;
    float y;
    float u;
    float v;
};

// ---------------------------------------------------------------------------------------------
// The state ImGui's GL3 backend relies on after a callback: its program, temp VAO, array buffer,
// texture on unit 0, blend equation/factors and enables, scissor and viewport, pixel-store state.
// Everything this backend changes goes through here and is put back when the guard dies.
// ---------------------------------------------------------------------------------------------
struct state_guard {
    const gl_api* gl = nullptr;
    bool has_sampler = false;

    GLint active_texture = 0;
    GLint program = 0;
    GLint texture = 0;
    GLint sampler = 0;
    GLint array_buffer = 0;
    GLint vertex_array = 0;
    GLint viewport[4] {};
    GLint scissor[4] {};
    GLint blend_src_rgb = 0;
    GLint blend_dst_rgb = 0;
    GLint blend_src_alpha = 0;
    GLint blend_dst_alpha = 0;
    GLint blend_equation_rgb = 0;
    GLint blend_equation_alpha = 0;
    GLboolean enable_blend = 0;
    GLboolean enable_cull = 0;
    GLboolean enable_depth = 0;
    GLboolean enable_stencil = 0;
    GLboolean enable_scissor = 0;
    GLint pack_alignment = 4;
    GLint unpack_alignment = 4;
    GLint pack_row_length = 0;
    GLint unpack_row_length = 0;
    GLint pack_buffer = 0;
    GLint unpack_buffer = 0;

    state_guard(const gl_api& table, int gl_version) : gl(&table)
    {
        ::glGetIntegerv(k_active_texture, &active_texture);
        ::glGetIntegerv(k_current_program, &program);
        gl->active_texture(k_texture0);
        ::glGetIntegerv(k_texture_binding_2d, &texture);
        has_sampler = gl_version >= 33 && gl->bind_sampler != nullptr;
        if(has_sampler) {
            ::glGetIntegerv(k_sampler_binding, &sampler);
        }
        ::glGetIntegerv(k_array_buffer_binding, &array_buffer);
        ::glGetIntegerv(k_vertex_array_binding, &vertex_array);
        ::glGetIntegerv(GL_VIEWPORT, viewport);
        ::glGetIntegerv(GL_SCISSOR_BOX, scissor);
        ::glGetIntegerv(k_blend_src_rgb, &blend_src_rgb);
        ::glGetIntegerv(k_blend_dst_rgb, &blend_dst_rgb);
        ::glGetIntegerv(k_blend_src_alpha, &blend_src_alpha);
        ::glGetIntegerv(k_blend_dst_alpha, &blend_dst_alpha);
        ::glGetIntegerv(k_blend_equation_rgb, &blend_equation_rgb);
        ::glGetIntegerv(k_blend_equation_alpha, &blend_equation_alpha);
        enable_blend = ::glIsEnabled(GL_BLEND);
        enable_cull = ::glIsEnabled(GL_CULL_FACE);
        enable_depth = ::glIsEnabled(GL_DEPTH_TEST);
        enable_stencil = ::glIsEnabled(GL_STENCIL_TEST);
        enable_scissor = ::glIsEnabled(GL_SCISSOR_TEST);
        ::glGetIntegerv(k_pack_alignment, &pack_alignment);
        ::glGetIntegerv(k_unpack_alignment, &unpack_alignment);
        ::glGetIntegerv(k_pack_row_length, &pack_row_length);
        ::glGetIntegerv(k_unpack_row_length, &unpack_row_length);
        ::glGetIntegerv(k_pixel_pack_buffer_binding, &pack_buffer);
        ::glGetIntegerv(k_pixel_unpack_buffer_binding, &unpack_buffer);
    }

    state_guard(const state_guard&) = delete;
    state_guard& operator=(const state_guard&) = delete;

    ~state_guard()
    {
        restore();
    }

    static void set_enabled(GLenum cap, GLboolean value)
    {
        if(value != 0) {
            ::glEnable(cap);
        }
        else {
            ::glDisable(cap);
        }
    }

    void restore()
    {
        if(gl == nullptr) {
            return;
        }
        gl->use_program(static_cast<GLuint>(program));
        gl->bind_vertex_array(static_cast<GLuint>(vertex_array));
        gl->bind_buffer(k_array_buffer, static_cast<GLuint>(array_buffer));
        gl->bind_buffer(k_pixel_pack_buffer, static_cast<GLuint>(pack_buffer));
        gl->bind_buffer(k_pixel_unpack_buffer, static_cast<GLuint>(unpack_buffer));
        gl->active_texture(k_texture0);
        ::glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(texture));
        if(has_sampler) {
            gl->bind_sampler(0, static_cast<GLuint>(sampler));
        }
        gl->active_texture(static_cast<GLenum>(active_texture));
        gl->blend_equation_separate(static_cast<GLenum>(blend_equation_rgb), static_cast<GLenum>(blend_equation_alpha));
        gl->blend_func_separate(static_cast<GLenum>(blend_src_rgb),
            static_cast<GLenum>(blend_dst_rgb),
            static_cast<GLenum>(blend_src_alpha),
            static_cast<GLenum>(blend_dst_alpha));
        set_enabled(GL_BLEND, enable_blend);
        set_enabled(GL_CULL_FACE, enable_cull);
        set_enabled(GL_DEPTH_TEST, enable_depth);
        set_enabled(GL_STENCIL_TEST, enable_stencil);
        set_enabled(GL_SCISSOR_TEST, enable_scissor);
        ::glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        ::glScissor(scissor[0], scissor[1], scissor[2], scissor[3]);
        ::glPixelStorei(k_pack_alignment, pack_alignment);
        ::glPixelStorei(k_unpack_alignment, unpack_alignment);
        ::glPixelStorei(k_pack_row_length, pack_row_length);
        ::glPixelStorei(k_unpack_row_length, unpack_row_length);
        gl = nullptr;
    }
};

// ---------------------------------------------------------------------------------------------
// Cached GL objects (one context per process; reset if the current context changes). The shader
// version matches what ImGui's GL3 backend picked for the context: 410 on GL 4.1+, 330 on 3.3+,
// 130 otherwise. The texture storage is reused while its size is unchanged; the program/VAO/VBO/name stay.
// ---------------------------------------------------------------------------------------------
struct resources {
    HGLRC context = nullptr;
    GLuint program = 0;
    GLuint vertex_array = 0;
    GLuint vertex_buffer = 0;
    GLuint texture = 0;
    GLint texture_uniform = -1;
    int texture_width = 0;
    int texture_height = 0;
    int gl_version = 0;
    bool failed = false;
};

resources g_resources;

void release_resources()
{
    if(g_resources.context != nullptr && ::wglGetCurrentContext() == g_resources.context) {
        const gl_api& gl = api();
        if(gl.ok) {
            if(g_resources.texture != 0) {
                ::glDeleteTextures(1, &g_resources.texture);
            }
            if(g_resources.vertex_buffer != 0) {
                gl.delete_buffers(1, &g_resources.vertex_buffer);
            }
            if(g_resources.vertex_array != 0) {
                gl.delete_vertex_arrays(1, &g_resources.vertex_array);
            }
            if(g_resources.program != 0) {
                gl.delete_program(g_resources.program);
            }
        }
    }
    g_resources = {};
}

bool ensure_resources(const gl_api& gl, int gl_version)
{
    const HGLRC context = ::wglGetCurrentContext();
    if(context == nullptr) {
        return false;
    }
    if(g_resources.context != context) {
        g_resources = {};
        g_resources.context = context;
    }
    if(g_resources.program != 0) {
        return true;
    }
    if(g_resources.failed) {
        return false;
    }

    const char* header = gl_version >= 41 ? "#version 410\n" : (gl_version >= 33 ? "#version 330\n" : "#version 130\n");
    const std::string vertex_source = std::string { header }
                                      + "in vec2 a_pos;\n"
                                        "in vec2 a_uv;\n"
                                        "out vec2 v_uv;\n"
                                        "void main()\n"
                                        "{\n"
                                        "    v_uv = a_uv;\n"
                                        "    gl_Position = vec4(a_pos, 0.0, 1.0);\n"
                                        "}\n";
    const std::string fragment_source = std::string { header }
                                        + "uniform sampler2D u_tex;\n"
                                          "in vec2 v_uv;\n"
                                          "out vec4 o_color;\n"
                                          "void main()\n"
                                          "{\n"
                                          "    o_color = texture(u_tex, v_uv);\n"
                                          "}\n";

    const auto compile = [&gl](GLenum type, const std::string& source) -> GLuint {
        const GLuint shader = gl.create_shader(type);
        if(shader == 0) {
            return 0;
        }
        const char* text = source.c_str();
        gl.shader_source(shader, 1, &text, nullptr);
        gl.compile_shader(shader);
        GLint compiled = 0;
        gl.get_shader_iv(shader, k_compile_status, &compiled);
        if(compiled == 0) {
            char log[1024] {};
            GLsizei written = 0;
            gl.get_shader_info_log(shader, static_cast<GLsizei>(sizeof(log) - 1), &written, log);
            std::fprintf(stderr, "gl_backdrop: shader compile failed: %s\n", log);
            gl.delete_shader(shader);
            return 0;
        }
        return shader;
    };

    const GLuint vertex_shader = compile(k_vertex_shader, vertex_source);
    const GLuint fragment_shader = vertex_shader != 0 ? compile(k_fragment_shader, fragment_source) : 0;
    GLuint program = 0;
    if(vertex_shader != 0 && fragment_shader != 0) {
        program = gl.create_program();
        if(program != 0) {
            gl.attach_shader(program, vertex_shader);
            gl.attach_shader(program, fragment_shader);
            gl.bind_attrib_location(program, 0, "a_pos");
            gl.bind_attrib_location(program, 1, "a_uv");
            gl.bind_frag_data_location(program, 0, "o_color");
            gl.link_program(program);
            GLint linked = 0;
            gl.get_program_iv(program, k_link_status, &linked);
            if(linked == 0) {
                char log[1024] {};
                GLsizei written = 0;
                gl.get_program_info_log(program, static_cast<GLsizei>(sizeof(log) - 1), &written, log);
                std::fprintf(stderr, "gl_backdrop: shader link failed: %s\n", log);
                gl.delete_program(program);
                program = 0;
            }
        }
    }
    if(vertex_shader != 0) {
        gl.delete_shader(vertex_shader);
    }
    if(fragment_shader != 0) {
        gl.delete_shader(fragment_shader);
    }
    if(program == 0) {
        g_resources.failed = true;
        return false;
    }

    const GLint texture_uniform = gl.get_uniform_location(program, "u_tex");

    GLuint vertex_array = 0;
    GLuint vertex_buffer = 0;
    gl.gen_vertex_arrays(1, &vertex_array);
    gl.bind_vertex_array(vertex_array);
    gl.gen_buffers(1, &vertex_buffer);
    gl.bind_buffer(k_array_buffer, vertex_buffer);
    gl.buffer_data(k_array_buffer, static_cast<std::ptrdiff_t>(sizeof(vertex) * 4), nullptr, k_stream_draw);
    gl.enable_vertex_attrib_array(0);
    gl.enable_vertex_attrib_array(1);
    const GLsizei vertex_stride = static_cast<GLsizei>(sizeof(vertex));
    gl.vertex_attrib_pointer(0, 2, GL_FLOAT, GL_FALSE, vertex_stride, reinterpret_cast<const void*>(offsetof(vertex, x)));
    gl.vertex_attrib_pointer(1, 2, GL_FLOAT, GL_FALSE, vertex_stride, reinterpret_cast<const void*>(offsetof(vertex, u)));

    GLuint texture = 0;
    ::glGenTextures(1, &texture);
    ::glBindTexture(GL_TEXTURE_2D, texture);
    ::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    ::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    ::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, static_cast<GLint>(k_clamp_to_edge));
    ::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, static_cast<GLint>(k_clamp_to_edge));

    g_resources.program = program;
    g_resources.vertex_array = vertex_array;
    g_resources.vertex_buffer = vertex_buffer;
    g_resources.texture = texture;
    g_resources.texture_uniform = texture_uniform;
    g_resources.gl_version = gl_version;
    return true;
}

// Scratch buffers reused across callbacks. Single-threaded: the stand and the interactive loop both
// call paint from the render thread.
std::vector<unsigned char> g_readback;
std::vector<float> g_source;
std::vector<float> g_horizontal;
std::vector<float> g_blurred;
std::vector<float> g_weights;
std::vector<unsigned char> g_tex_rgba;

unsigned char to_byte(float value)
{
    return static_cast<unsigned char>(std::clamp(value, 0.f, 255.f) + 0.5f);
}

// Separable Gaussian over the top-down RGB region `region` (rw x rh). Returns the blurred region in
// g_blurred. `sigma` is in pixels; `radius` is its 3-sigma cutoff. Outside the region the edge pixel
// is replicated, which is also what happens at the viewport boundary because the region is clamped
// there.
void blur_region(int rw, int rh, float sigma, int radius)
{
    g_horizontal.resize(g_source.size());
    if(radius <= 0) {
        g_blurred.assign(g_source.begin(), g_source.end());
        return;
    }

    g_weights.resize(static_cast<std::size_t>(radius) * 2 + 1);
    const float inv = 1.f / (2.f * sigma * sigma);
    float sum = 0.f;
    for(int k = -radius; k <= radius; ++k) {
        const float weight = std::exp(-static_cast<float>(k * k) * inv);
        g_weights[static_cast<std::size_t>(k + radius)] = weight;
        sum += weight;
    }
    for(float& weight : g_weights) {
        weight /= sum;
    }

    // Horizontal pass.
    for(int y = 0; y < rh; ++y) {
        const float* in = g_source.data() + static_cast<std::size_t>(y) * rw * 3;
        float* out = g_horizontal.data() + static_cast<std::size_t>(y) * rw * 3;
        for(int x = 0; x < rw; ++x) {
            float r = 0.f;
            float g = 0.f;
            float b = 0.f;
            for(int k = -radius; k <= radius; ++k) {
                const int sx = std::clamp(x + k, 0, rw - 1);
                const float weight = g_weights[static_cast<std::size_t>(k + radius)];
                const float* p = in + static_cast<std::size_t>(sx) * 3;
                r += p[0] * weight;
                g += p[1] * weight;
                b += p[2] * weight;
            }
            float* q = out + static_cast<std::size_t>(x) * 3;
            q[0] = r;
            q[1] = g;
            q[2] = b;
        }
    }

    // Vertical pass, row by row so each source row is walked contiguously.
    g_blurred.resize(g_source.size());
    const std::size_t row_values = static_cast<std::size_t>(rw) * 3;
    for(int y = 0; y < rh; ++y) {
        float* out = g_blurred.data() + static_cast<std::size_t>(y) * row_values;
        std::fill(out, out + row_values, 0.f);
        for(int k = -radius; k <= radius; ++k) {
            const int sy = std::clamp(y + k, 0, rh - 1);
            const float* in = g_horizontal.data() + static_cast<std::size_t>(sy) * row_values;
            const float weight = g_weights[static_cast<std::size_t>(k + radius)];
            for(std::size_t i = 0; i < row_values; ++i) {
                out[i] += in[i] * weight;
            }
        }
    }
}

// Rounded-rect signed distance, antialiased over one pixel: coverage is 1 inside the shape, 0 outside
// and 0.5 on the boundary. Same geometry and radius as ImGui's AddRectFilled, so the glass fill
// covers exactly what the solid fallback would.
float rounded_coverage(float px, float py, const ImRect& rect, float rounding)
{
    const float center_x = (rect.Min.x + rect.Max.x) * 0.5f;
    const float center_y = (rect.Min.y + rect.Max.y) * 0.5f;
    const float half_w = (rect.Max.x - rect.Min.x) * 0.5f;
    const float half_h = (rect.Max.y - rect.Min.y) * 0.5f;
    const float qx = std::fabs(px - center_x) - (half_w - rounding);
    const float qy = std::fabs(py - center_y) - (half_h - rounding);
    const float ox = std::max(qx, 0.f);
    const float oy = std::max(qy, 0.f);
    const float distance = std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.f) - rounding;
    return std::clamp(0.5f - distance, 0.f, 1.f);
}

void paint(ImDrawList* /*draw*/, const ImRect& rect, const tw::ui::backdrop::style& material, float opacity) noexcept
{
    if(opacity <= 0.001f || rect.GetWidth() <= 0.f || rect.GetHeight() <= 0.f) {
        return;
    }

    const gl_api& gl = api();
    if(!gl.ok || ::wglGetCurrentContext() == nullptr) {
        return;
    }

    const int gl_version = query_gl_version();
    state_guard saved(gl, gl_version);
    if(!ensure_resources(gl, gl_version)) {
        return;
    }

    // The stand and the interactive window render with glViewport(0, 0, width, height), so ImGui's
    // screen coordinates are framebuffer pixels (top-left origin, y down).
    const int vw = saved.viewport[2];
    const int vh = saved.viewport[3];
    if(vw <= 0 || vh <= 0) {
        return;
    }

    int x0 = std::clamp(static_cast<int>(std::floor(rect.Min.x)), 0, vw);
    int y0 = std::clamp(static_cast<int>(std::floor(rect.Min.y)), 0, vh);
    int x1 = std::clamp(static_cast<int>(std::ceil(rect.Max.x)), 0, vw);
    int y1 = std::clamp(static_cast<int>(std::ceil(rect.Max.y)), 0, vh);
    if(x1 <= x0 || y1 <= y0) {
        return;
    }

    const int width = x1 - x0;
    const int height = y1 - y0;
    const float tint_alpha = std::clamp(material.tint.w, 0.f, 1.f);
    const float sigma = std::max(0.f, material.blur_px * 0.5f);
    const int radius = sigma > 0.01f ? static_cast<int>(std::ceil(sigma * 3.f)) : 0;
    // The stand reference is CPU-side on purpose, but a full-resolution 3-sigma Gaussian on every
    // callback made 100-frame UI scenes take tens of seconds. Blur on a coarser grid - the same kind
    // of reduction the D3D backend gets from its half-resolution chain - and let GL's bilinear
    // sampling upsample the result. The SDF mask and tint are still computed per full-resolution
    // pixel, so only the blur is approximate here.
    const int filter_down = sigma >= 8.f ? 4 : sigma >= 3.f ? 2 : 1;

    // ---- capture ----------------------------------------------------------------------------
    bool captured = false;
    const int rx0 = std::max(0, x0 - radius);
    const int ry0 = std::max(0, y0 - radius);
    const int rx1 = std::min(vw, x1 + radius);
    const int ry1 = std::min(vh, y1 + radius);
    const int rw = rx1 - rx0;
    const int rh = ry1 - ry0;

    g_readback.resize(static_cast<std::size_t>(rw) * static_cast<std::size_t>(rh) * 4);
    while(::glGetError() != GL_NO_ERROR) {
    }
    gl.bind_buffer(k_pixel_pack_buffer, 0);
    ::glPixelStorei(k_pack_alignment, 1);
    ::glPixelStorei(k_pack_row_length, 0);
    // Only the region the blur can see, not the whole 1280x800 framebuffer on every callback.
    ::glReadPixels(rx0, vh - ry1, rw, rh, GL_RGBA, GL_UNSIGNED_BYTE, g_readback.data());
    captured = ::glGetError() == GL_NO_ERROR;

    const int blur_w = (rw + filter_down - 1) / filter_down;
    const int blur_h = (rh + filter_down - 1) / filter_down;
    if(captured) {
        // glReadPixels rows are bottom-up; the blur works top-down like the screen. Box-filter the
        // full-resolution region down to the blur grid in the same pass.
        g_source.assign(static_cast<std::size_t>(blur_w) * static_cast<std::size_t>(blur_h) * 3, 0.f);
        for(int by = 0; by < blur_h; ++by) {
            const int fy0 = by * filter_down;
            const int fy1 = std::min(rh, fy0 + filter_down);
            for(int bx = 0; bx < blur_w; ++bx) {
                const int fx0 = bx * filter_down;
                const int fx1 = std::min(rw, fx0 + filter_down);
                float r = 0.f;
                float g = 0.f;
                float b = 0.f;
                for(int y = fy0; y < fy1; ++y) {
                    const unsigned char* row = g_readback.data() + static_cast<std::size_t>(rh - 1 - y) * rw * 4;
                    for(int x = fx0; x < fx1; ++x) {
                        r += static_cast<float>(row[x * 4 + 0]);
                        g += static_cast<float>(row[x * 4 + 1]);
                        b += static_cast<float>(row[x * 4 + 2]);
                    }
                }
                const float count = static_cast<float>((fy1 - fy0) * (fx1 - fx0));
                float* out = g_source.data() + (static_cast<std::size_t>(by) * blur_w + bx) * 3;
                out[0] = r / count;
                out[1] = g / count;
                out[2] = b / count;
            }
        }

        const int blur_radius = filter_down == 1 ? radius : std::max(1, (radius + filter_down - 1) / filter_down);
        blur_region(blur_w, blur_h, sigma / static_cast<float>(filter_down), blur_radius);
    }

    // Rounded-SDF mask + tint composite into texture RGBA. When capture failed the same loop leaves
    // the flat tint: the contract asks for a solid fallback so the window never loses its body.
    const float max_rounding = std::min((rect.Max.x - rect.Min.x) * 0.5f, (rect.Max.y - rect.Min.y) * 0.5f);
    const float rounding = std::clamp(material.rounding, 0.f, max_rounding);
    const float tint_r = std::clamp(material.tint.x, 0.f, 1.f) * 255.f;
    const float tint_g = std::clamp(material.tint.y, 0.f, 1.f) * 255.f;
    const float tint_b = std::clamp(material.tint.z, 0.f, 1.f) * 255.f;
    const float background_weight = 1.f - tint_alpha;

    g_tex_rgba.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);
    for(int y = 0; y < height; ++y) {
        const int screen_y = y0 + y;
        const int local_y = screen_y - ry0;
        for(int x = 0; x < width; ++x) {
            const int screen_x = x0 + x;
            const float coverage =
                rounded_coverage(static_cast<float>(screen_x) + 0.5f, static_cast<float>(screen_y) + 0.5f, rect, rounding);

            float r = tint_r;
            float g = tint_g;
            float b = tint_b;
            if(captured) {
                // Bilinear upsample from the blur grid. Coarser grids land at pixel centres, so the
                // half-pixel subtraction keeps the same edge behaviour as the full-resolution path.
                const float bx = std::clamp((static_cast<float>(screen_x - rx0) + 0.5f) / filter_down - 0.5f,
                    0.f,
                    static_cast<float>(blur_w - 1));
                const float by = std::clamp((static_cast<float>(local_y) + 0.5f) / filter_down - 0.5f,
                    0.f,
                    static_cast<float>(blur_h - 1));
                const int bx0 = static_cast<int>(bx);
                const int by0 = static_cast<int>(by);
                const int bx1 = std::min(bx0 + 1, blur_w - 1);
                const int by1 = std::min(by0 + 1, blur_h - 1);
                const float tx = bx - static_cast<float>(bx0);
                const float ty = by - static_cast<float>(by0);
                const float* p00 = g_blurred.data() + (static_cast<std::size_t>(by0) * blur_w + bx0) * 3;
                const float* p10 = g_blurred.data() + (static_cast<std::size_t>(by0) * blur_w + bx1) * 3;
                const float* p01 = g_blurred.data() + (static_cast<std::size_t>(by1) * blur_w + bx0) * 3;
                const float* p11 = g_blurred.data() + (static_cast<std::size_t>(by1) * blur_w + bx1) * 3;
                const float w00 = (1.f - tx) * (1.f - ty);
                const float w10 = tx * (1.f - ty);
                const float w01 = (1.f - tx) * ty;
                const float w11 = tx * ty;
                r = (p00[0] * w00 + p10[0] * w10 + p01[0] * w01 + p11[0] * w11) * background_weight + tint_r * tint_alpha;
                g = (p00[1] * w00 + p10[1] * w10 + p01[1] * w01 + p11[1] * w11) * background_weight + tint_g * tint_alpha;
                b = (p00[2] * w00 + p10[2] * w10 + p01[2] * w01 + p11[2] * w11) * background_weight + tint_b * tint_alpha;
            }

            unsigned char* out = g_tex_rgba.data() + (static_cast<std::size_t>(y) * width + x) * 4;
            out[0] = to_byte(r);
            out[1] = to_byte(g);
            out[2] = to_byte(b);
            out[3] = to_byte(coverage * opacity * 255.f);
        }
    }

    // ---- upload the texture -----------------------------------------------------------------
    gl.active_texture(k_texture0);
    ::glBindTexture(GL_TEXTURE_2D, g_resources.texture);
    gl.bind_buffer(k_pixel_unpack_buffer, 0);
    ::glPixelStorei(k_unpack_alignment, 1);
    ::glPixelStorei(k_unpack_row_length, 0);
    if(g_resources.texture_width != width || g_resources.texture_height != height) {
        ::glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(k_rgba8), width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, g_tex_rgba.data());
        g_resources.texture_width = width;
        g_resources.texture_height = height;
    }
    else {
        ::glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, g_tex_rgba.data());
    }

    // ---- draw one textured quad over the captured region ------------------------------------
    ::glEnable(GL_BLEND);
    gl.blend_equation_separate(k_func_add, k_func_add);
    gl.blend_func_separate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    ::glDisable(GL_CULL_FACE);
    ::glDisable(GL_DEPTH_TEST);
    ::glDisable(GL_STENCIL_TEST);
    ::glEnable(GL_SCISSOR_TEST);
    ::glScissor(x0, vh - y1, width, height);

    if(saved.has_sampler) {
        gl.bind_sampler(0, 0);
    }
    gl.use_program(g_resources.program);
    if(g_resources.texture_uniform >= 0) {
        gl.uniform1i(g_resources.texture_uniform, 0);
    }
    gl.bind_vertex_array(g_resources.vertex_array);
    gl.bind_buffer(k_array_buffer, g_resources.vertex_buffer);

    const float left = 2.f * static_cast<float>(x0) / static_cast<float>(vw) - 1.f;
    const float right = 2.f * static_cast<float>(x1) / static_cast<float>(vw) - 1.f;
    const float top = 1.f - 2.f * static_cast<float>(y0) / static_cast<float>(vh);
    const float bottom = 1.f - 2.f * static_cast<float>(y1) / static_cast<float>(vh);
    const vertex vertices[4] = {
        { left, top, 0.f, 0.f },
        { right, top, 1.f, 0.f },
        { left, bottom, 0.f, 1.f },
        { right, bottom, 1.f, 1.f },
    };
    gl.buffer_data(k_array_buffer, static_cast<std::ptrdiff_t>(sizeof(vertices)), vertices, k_stream_draw);
    ::glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

const tw::ui::backdrop::backend g_backend { &paint };
} // namespace

namespace tw::smoke::gl_backdrop
{
void install() noexcept
{
    tw::ui::backdrop::set_backend(&g_backend);
}

void uninstall() noexcept
{
    release_resources();
    tw::ui::backdrop::set_backend(nullptr);
}
} // namespace tw::smoke::gl_backdrop
