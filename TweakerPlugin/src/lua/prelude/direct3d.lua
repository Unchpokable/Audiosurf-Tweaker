local S = ...
local C = S.C
local ffi = require("ffi")
local caller_owner = S.caller_owner
local set_postprocess_data, postprocess_data = S.dx_set_postprocess_data, S.dx_postprocess_data
local captured_world = S.dx_captured_world

local device_type, viewport_type, vertices_type, effect_vertices_type, dword_type, matrix_type

local function declare_types()
    if device_type ~= nil then return end

    -- Win32 IDirect3DDevice9 vtable. Reserved slots preserve SDK offsets without
    -- publishing the scene, lifetime or device-management methods.
    ffi.cdef[[
        typedef struct IDirect3DDevice9 IDirect3DDevice9;
        typedef struct {
            uint32_t X, Y, Width, Height;
            float MinZ, MaxZ;
        } D3DVIEWPORT9;
        typedef struct { float m[4][4]; } D3DMATRIX;
        typedef struct {
            float x, y, z, rhw;
            uint32_t color;
        } TW_D3D_DIFFUSE_VERTEX;
        typedef struct {
            float x, y, z;
            float nx, ny, nz;
            float u, v;
        } TW_D3D_EFFECT_VERTEX;
        typedef struct {
            void* reserved_before_get_transform[45];
            int32_t (__stdcall *GetTransform)(IDirect3DDevice9*, uint32_t, D3DMATRIX*);
            void* reserved_before_viewport[2];
            int32_t (__stdcall *GetViewport)(IDirect3DDevice9*, D3DVIEWPORT9*);
            void* reserved_before_render_state[9];
            int32_t (__stdcall *GetRenderState)(IDirect3DDevice9*, uint32_t, uint32_t*);
            void* reserved_before_sampler_state[9];
            int32_t (__stdcall *GetSamplerState)(IDirect3DDevice9*, uint32_t, uint32_t, uint32_t*);
            void* reserved_before_draw_up[14];
            int32_t (__stdcall *DrawPrimitiveUP)(IDirect3DDevice9*, uint32_t, uint32_t, const void*, uint32_t);
            void* reserved_after_draw_up[35];
        } TW_IDirect3DDevice9Vtbl;
        struct IDirect3DDevice9 {
            const TW_IDirect3DDevice9Vtbl* lpVtbl;
        };
    ]]

    device_type = ffi.typeof("IDirect3DDevice9*")
    viewport_type = ffi.typeof("D3DVIEWPORT9[1]")
    vertices_type = ffi.typeof("TW_D3D_DIFFUSE_VERTEX[?]")
    effect_vertices_type = ffi.typeof("TW_D3D_EFFECT_VERTEX[?]")
    dword_type = ffi.typeof("uint32_t[1]")
    matrix_type = ffi.typeof("D3DMATRIX[1]")
end

local function uint(value, label, limit, error_level)
    if type(value) ~= "number" or value < 0 or value > limit or value ~= math.floor(value) then
        error(label .. " must be an integer in [0, " .. limit .. "]", error_level or 3)
    end
    return value
end

local constants = {
    ZENABLE = 7, FILLMODE = 8, ZWRITEENABLE = 14, ALPHATESTENABLE = 15,
    SRCBLEND = 19, DESTBLEND = 20, BLENDOP = 171,
    CULLMODE = 22, ALPHABLENDENABLE = 27, FOGENABLE = 28, STENCILENABLE = 52,
    COLORWRITEENABLE = 168, SCISSORTESTENABLE = 174, MULTISAMPLEANTIALIAS = 161,
    ZB_FALSE = 0, ZB_TRUE = 1,
    BLEND_ZERO = 1, BLEND_ONE = 2,
    BLEND_SRCCOLOR = 3, BLEND_INVSRCCOLOR = 4, BLEND_SRCALPHA = 5, BLEND_INVSRCALPHA = 6,
    BLEND_DESTALPHA = 7, BLEND_INVDESTALPHA = 8, BLEND_DESTCOLOR = 9, BLEND_INVDESTCOLOR = 10,
    BLEND_SRCALPHASAT = 11,
    BLENDOP_ADD = 1, BLENDOP_SUBTRACT = 2, BLENDOP_REVSUBTRACT = 3, BLENDOP_MIN = 4, BLENDOP_MAX = 5,
    TOP_DISABLE = 1, TOP_MODULATE = 4, TOP_MODULATE2X = 5, TOP_SUBTRACT = 10,
    TA_DIFFUSE = 0, TA_TEXTURE = 2,
    CULL_NONE = 1, CULL_CW = 2, CULL_CCW = 3,
    FILL_WIREFRAME = 2, FILL_SOLID = 3, COLORWRITE_RGBA = 15,
    MAGFILTER = 5, MINFILTER = 6, MIPFILTER = 7, MAXANISOTROPY = 10,
    ADDRESSU = 1, ADDRESSV = 2, ADDRESS_CLAMP = 3,
    FILTER_NONE = 0, FILTER_POINT = 1, FILTER_LINEAR = 2, FILTER_ANISOTROPIC = 3,
    FMT_A8R8G8B8 = 21, FMT_X8R8G8B8 = 22,
    TRIANGLELIST = 4, TRIANGLESTRIP = 5,
    TRANSFORM_WORLD = 256, TRANSFORM_VIEW = 2, TRANSFORM_PROJECTION = 3,
}

local methods = {}
local tokens = setmetatable({}, { __mode = "k" })
local state_metatable = { __index = methods, __metatable = false }
local U32 = 4294967295
local max_effect_vertices = 3072
-- Matches d3d_pass::kind. -1 denotes a callback without geometry context.
local render_passes = { [0] = "unknown", "main", "radial", "reflection", "bloom" }

local render_targets = setmetatable({}, { __mode = "k" })
local target_methods = {}
local target_metatable = { __index = target_methods, __metatable = false }
local formats = { rgba8 = constants.FMT_A8R8G8B8, rgbx8 = constants.FMT_X8R8G8B8 }
local target_errors = {
    [-1] = "render targets require approved Direct3D API 10 and creation outside render callbacks",
    [-2] = "invalid render target size or format",
    [-3] = "render target handle limit reached",
}

local function owned_target(handle, owner)
    local target = render_targets[handle]
    if target == nil or target.owner ~= owner then
        error("expected this script's RenderTarget", 3)
    end
    return target
end

local function create_render_target(options)
    if type(options) ~= "table" then error("expected render target options", 2) end
    local format = formats[options.format or "rgba8"]
    if format == nil then error("options.format must be rgba8 or rgbx8", 2) end
    local width, height, scale = 0, 0, 0
    if options.scale ~= nil then
        if options.width ~= nil or options.height ~= nil then error("use scale or width and height", 2) end
        scale = uint(options.scale, "scale", 100)
        if scale == 0 then error("scale must be at least 1 percent", 2) end
    else
        width = uint(options.width, "width", 8192)
        height = uint(options.height, "height", 8192)
        if width == 0 or height == 0 then error("width and height must be positive", 2) end
    end
    local owner = caller_owner()
    local id = C.tw_dx_target_create(owner, width, height, scale, format)
    if id < 0 then return nil, target_errors[id] end
    local handle = setmetatable({}, target_metatable)
    render_targets[handle] = { owner = owner, id = id }
    return handle
end

function target_methods:release()
    local target = owned_target(self, caller_owner())
    return C.tw_dx_target_release(target.owner, target.id) ~= 0
end

local jobs = setmetatable({}, { __mode = "k" })
local job_methods = {}
local job_metatable = { __index = job_methods, __metatable = false }
-- Keep the FFI values in sync with framework/hlsl.hxx and lua/lua_shader.cxx.
local profiles = { ps_3_0 = 0, vs_3_0 = 1, ps_2_0 = 2 }
local job_states = { [0] = "pending", "ready", "failed", "cancelled" }
local shader_access_denied = -1
local submission_errors = {
    [shader_access_denied] = "shader compilation requires an approved Direct3D script with shader API access",
    [-2] = "shader source must contain 1 to 1048576 bytes",
    [-3] = "too many live shader jobs, cancel an unused job and try again",
    [-4] = "invalid script storage name",
    [-5] = "all background compiler slots are busy, retry after a compile finishes",
    [-6] = "could not start the background shader compile",
}

local function owned_job(handle, owner)
    local job = jobs[handle]
    if job == nil or job.owner ~= owner then
        error("expected this script's ShaderJob", 3)
    end
    return job
end

function job_methods:poll()
    local job = owned_job(self, caller_owner())
    local diagnostics = ffi.new("const char*[1]")
    local state = C.tw_dx_shader_poll(job.owner, job.id, diagnostics)
    if state < 0 then error(submission_errors[shader_access_denied], 2) end
    return job_states[state], diagnostics[0] ~= nil and ffi.string(diagnostics[0]) or nil
end

function job_methods:cancel()
    local job = owned_job(self, caller_owner())
    return C.tw_dx_shader_cancel(job.owner, job.id) ~= 0
end

local function submit(owner, source, options, from_file)
    if type(source) ~= "string" then error("expected a shader source or storage name", 3) end
    local profile
    if type(options) == "table" then
        profile = profiles[options.profile]
    end
    if profile == nil then
        error("options.profile must be ps_3_0, vs_3_0 or ps_2_0", 3)
    end
    local id = C.tw_dx_compile_shader(owner, source, #source, profile, from_file)
    if id < 0 then return nil, submission_errors[id] end

    local handle = setmetatable({}, job_metatable)
    jobs[handle] = { owner = owner, id = id, lifetime = ffi.gc(ffi.new("int[1]", id), function(value)
        C.tw_dx_shader_discard(value[0])
    end) }
    return handle
end

local function compile_shader(source, options)
    return submit(caller_owner(), source, options, 0)
end

local function compile_shader_file(name, options)
    return submit(caller_owner(), name, options, 1)
end

function methods:shader(job)
    return C.tw_dx_shader(tokens[self] or 0, owned_job(job, caller_owner()).id)
end

local function pack_constants(first, values)
    first = uint(first, "first register", 255, 4)
    local count = type(values) == "table" and #values or 0
    if count == 0 or count % 4 ~= 0 or first + count / 4 > 256 then
        error("values must contain complete float4 registers within the D3D9 register range", 3)
    end

    local data = ffi.new("float[?]", count)
    for i = 1, count do
        local value = values[i]
        if type(value) ~= "number" or value ~= value or math.abs(value) > 3.402823466e38 then
            error("values must be finite float32 numbers", 3)
        end
        data[i - 1] = value
    end
    return first, data, count / 4
end

function methods:shader_constants(stage, first, values)
    local vertex
    if stage == "vertex" then
        vertex = 1
    elseif stage == "pixel" then
        vertex = 0
    else
        error("stage must be vertex or pixel", 2)
    end
    local register, data, count = pack_constants(first, values)
    return C.tw_dx_shader_constants(tokens[self] or 0, vertex, register, data, count)
end

local function optional_constants(block)
    if block == nil then return 0, nil, 0 end
    if type(block) ~= "table" then error("expected a shader constant block with first and values", 3) end
    return pack_constants(block.first, block.values)
end

function methods:shader_pair(vertex, pixel, options)
    local owner = caller_owner()
    local vertex_id = owned_job(vertex, owner).id
    local pixel_id = owned_job(pixel, owner).id
    if options ~= nil and type(options) ~= "table" then error("expected shader pair options", 2) end
    local transform_first = -1
    if options and options.transforms ~= nil then
        transform_first = uint(options.transforms, "first transform register", 255)
    end
    local vertex_first, vertex_values, vertex_count = optional_constants(options and options.vertex)
    local pixel_first, pixel_values, pixel_count = optional_constants(options and options.pixel)
    return C.tw_dx_shader_pair(tokens[self] or 0, vertex_id, pixel_id, transform_first,
        vertex_first, vertex_values, vertex_count, pixel_first, pixel_values, pixel_count)
end

function methods:render_state(state, value)
    return C.tw_dx_render_state(tokens[self] or 0, uint(state, "state", U32), uint(value, "value", U32))
end

function methods:render_pass()
    return render_passes[C.tw_dx_render_pass(tokens[self] or 0)]
end

function methods:geometry()
    local index = ffi.new("int[1]")
    local file = C.tw_dx_geometry(tokens[self] or 0, index)
    if file == nil then return nil end
    return ffi.string(file), tonumber(index[0])
end

function methods:texture_stage(stage)
    stage = uint(stage, "texture stage", 7)
    local values = ffi.new("uint32_t[5]")
    if C.tw_dx_texture_stage(tokens[self] or 0, stage, values) ~= 0 then return nil end
    return {
        color_op = tonumber(values[0]),
        color_arg1 = tonumber(values[1]),
        color_arg2 = tonumber(values[2]),
        alpha_op = tonumber(values[3]),
        texture_bound = values[4] ~= 0,
    }
end

function methods:target_info()
    local values = ffi.new("uint32_t[6]")
    local result = C.tw_dx_target_info(tokens[self] or 0, values)
    if result ~= 0 then return nil, result end
    local multisample = tonumber(values[3])
    return {
        width = tonumber(values[0]), height = tonumber(values[1]), format = tonumber(values[2]),
        multisample_type = multisample, multisample_quality = tonumber(values[4]),
        samples = multisample == 0 and 1 or (multisample > 1 and multisample or nil),
        depth = values[5] ~= 0,
    }
end

function methods:capture_mask(target, depth)
    local id = owned_target(target, caller_owner()).id
    if depth ~= nil and depth ~= "scene" and depth ~= "none" then error("depth must be scene or none", 2) end
    return C.tw_dx_capture_mask(tokens[self] or 0, id, depth == "none" and 0 or 1)
end

function methods:mask_info(target)
    local id = owned_target(target, caller_owner()).id
    local values = ffi.new("uint32_t[3]")
    local result = C.tw_dx_mask_info(tokens[self] or 0, id, values)
    if result ~= 0 then return nil, result end
    return { width = tonumber(values[0]), height = tonumber(values[1]), draws = tonumber(values[2]) }
end

function methods:with_target(target, fn, depth)
    local id = owned_target(target, caller_owner()).id
    if type(fn) ~= "function" then error("expected a render pass function", 2) end
    if depth ~= nil and depth ~= "none" and depth ~= "scene" then error("depth must be none or scene", 2) end
    local token = tokens[self] or 0
    local result = C.tw_dx_target_begin(token, id, depth == "scene" and 1 or 0)
    if result ~= 0 then return result end
    local ok, err = xpcall(fn, S.traceback, self)
    C.tw_dx_target_end(token)
    if not ok then error(err, 0) end
    return 0
end

function methods:clear_target(color)
    return C.tw_dx_target_clear(tokens[self] or 0, uint(color, "ARGB color", U32))
end

function methods:bind_texture(sampler, target)
    local id = target == nil and 0 or owned_target(target, caller_owner()).id
    return C.tw_dx_bind_texture(tokens[self] or 0, uint(sampler, "sampler", 15), id)
end

function methods:draw_fullscreen()
    return C.tw_dx_draw_fullscreen(tokens[self] or 0)
end

function methods:sampler_state(sampler, state, value)
    return C.tw_dx_sampler_state(tokens[self] or 0, uint(sampler, "sampler", 15),
        uint(state, "state", U32), uint(value, "value", U32))
end

function methods:max_anisotropy()
    return C.tw_dx_max_anisotropy(tokens[self] or 0)
end

function methods:diffuse()
    return C.tw_dx_diffuse(tokens[self] or 0)
end

function methods:draw_primitive_up(primitive, count, vertices)
    uint(count, "primitive count", U32)
    local required
    if primitive == constants.TRIANGLELIST then
        required = count * 3
    elseif primitive == constants.TRIANGLESTRIP then
        required = count + 2
    else
        error("draw_primitive_up expects TRIANGLELIST or TRIANGLESTRIP", 2)
    end

    if not ffi.istype(vertices_type, vertices) or ffi.sizeof(vertices) < required * ffi.sizeof("TW_D3D_DIFFUSE_VERTEX") then
        error("draw_primitive_up expects a vertex array large enough for the draw", 2)
    end

    return C.tw_dx_draw_up(tokens[self] or 0, primitive, count, vertices)
end

function methods:draw_effect(vertices)
    if not ffi.istype(effect_vertices_type, vertices) then
        error("draw_effect expects an array from tw.dx.structs.effect_vertices", 2)
    end
    local count = ffi.sizeof(vertices) / ffi.sizeof("TW_D3D_EFFECT_VERTEX")
    if count == 0 or count > max_effect_vertices or count % 3 ~= 0 then
        error("draw_effect expects a non-empty triangle list of at most 3072 vertices", 2)
    end
    return C.tw_dx_draw_effect(tokens[self] or 0, vertices, count)
end

function methods:set_postprocess_data(value)
    if C.tw_dx_render_pass(tokens[self] or 0) < 0 then return -2147024890 end -- E_HANDLE
    return set_postprocess_data(value)
end

function methods:postprocess_data()
    if C.tw_dx_render_pass(tokens[self] or 0) < 0 then return nil end
    return postprocess_data()
end

function methods:capture_mesh(mode)
    if mode ~= nil and mode ~= "overlay" and mode ~= "replace" then
        error("capture_mesh expects 'overlay' or 'replace'", 2)
    end
    return C.tw_dx_capture_mesh(tokens[self] or 0, mode == "replace" and 1 or 0)
end

function methods:captured_world(out)
    if out ~= nil and type(out) ~= "table" then
        error("captured_world expects an optional matrix table", 2)
    end
    if C.tw_dx_render_pass(tokens[self] or 0) < 0 then return nil, -2147024890 end -- E_HANDLE
    return captured_world(out)
end

function methods:mesh_deferred()
    return C.tw_dx_mesh_deferred(tokens[self] or 0) ~= 0
end

function methods:draw_captured()
    return C.tw_dx_draw_captured(tokens[self] or 0)
end

local function on_frame(fn)
    local owner = caller_owner()
    if C.tw_dx_access(owner) == 0 then
        error("tw.dx.on_frame requires an approved Direct3D script", 2)
    end
    S.enlist_dx(owner, fn)
end

local objects = setmetatable({}, { __mode = "k" })
local object_methods = {}
local object_metatable = { __index = object_methods, __metatable = false }

function object_methods:on_draw(fn)
    local owner = caller_owner()
    local object = objects[self]
    if not object or object.owner ~= owner or C.tw_dx_object_access(owner) == 0 then
        error("on_draw requires this script's approved Direct3D object handle", 2)
    end
    S.enlist_dx_draw(owner, object.group, object.name, object.index, 0, fn)
end

function object_methods:on_geometry(fn)
    local owner = caller_owner()
    local object = objects[self]
    if not object or object.owner ~= owner or C.tw_dx_geometry_access(owner) == 0 then
        error("on_geometry requires this script's approved Direct3D object handle and API 10", 2)
    end
    S.enlist_dx_draw(owner, object.group, object.name, object.index, 1, fn)
end

function object_methods:on_postprocess(fn)
    local owner = caller_owner()
    local object = objects[self]
    if not object or object.owner ~= owner or C.tw_dx_geometry_access(owner) == 0 then
        error("on_postprocess requires this script's approved Direct3D object handle and API 10", 2)
    end
    S.enlist_dx_draw(owner, object.group, object.name, object.index, 2, fn)
end

local function object3d_ch(group, name_or_index)
    local owner = caller_owner()
    if C.tw_dx_object_access(owner) == 0 then
        error("tw.dx.object3d_ch requires an approved Direct3D script with object API access", 2)
    end
    if type(group) ~= "string" or group == "" or group:find("\0", 1, true) then
        error("object3d_ch expects a non-empty group name", 2)
    end
    local object = { owner = owner, group = group }
    if type(name_or_index) == "string" then
        if name_or_index == "" or name_or_index:find("\0", 1, true) then
            error("object3d_ch expects a non-empty channel name", 2)
        end
        object.name = name_or_index
        object.index = -1
    else
        object.index = uint(name_or_index, "channel index", 2147483647)
    end
    local handle = setmetatable({}, object_metatable)
    objects[handle] = object
    return handle
end

local function viewport()
    return viewport_type()
end

local function dword()
    return dword_type()
end

local function matrix()
    return matrix_type()
end

local function vertices(count)
    return vertices_type(uint(count, "vertex count", U32))
end

local function effect_vertices(count)
    return effect_vertices_type(uint(count, "vertex count", max_effect_vertices))
end

-- Each script gets its own facade. The original tw stays available to the
-- shared prelude and to ordinary scripts.
function S.make_dx_tw()
    declare_types()
    local values = {}
    for key, value in pairs(constants) do values[key] = value end
    return setmetatable({
        dx = {
            on_frame = on_frame,
            object3d_ch = object3d_ch,
            compile_shader = compile_shader,
            compile_shader_file = compile_shader_file,
            create_render_target = create_render_target,
            structs = { viewport = viewport, vertices = vertices, effect_vertices = effect_vertices, dword = dword, matrix = matrix },
            constants = values,
        },
    }, { __index = S.tw, __metatable = false })
end

function S.dx_device(pointer)
    return ffi.cast(device_type, pointer)
end

function S.call_dx(fn, device)
    local token = C.tw_dx_begin()
    if token == 0 then return end

    local state = setmetatable({}, state_metatable)
    tokens[state] = token
    if device == nil then
        fn(state)
    else
        fn(device, state)
    end
end

S.handle_types.StateStack = methods
S.handle_types.Object3DChannel = object_methods
S.handle_types.ShaderJob = job_methods
S.handle_types.RenderTarget = target_methods
S.constructors["dx.object3d_ch"] = "Object3DChannel"
S.constructors["dx.compile_shader"] = "ShaderJob"
S.constructors["dx.compile_shader_file"] = "ShaderJob"
S.constructors["dx.create_render_target"] = "RenderTarget"
S.api_param_types = {
    ["tw.dx.on_frame"] = { fn = "fun(device: any, state: tw.StateStack)" },
    ["tw.dx.object3d_ch"] = { group = "string", name_or_index = "string|integer" },
    ["tw.dx.compile_shader"] = { source = "string", options = "{ profile: 'ps_3_0'|'vs_3_0'|'ps_2_0' }" },
    ["tw.dx.compile_shader_file"] = { name = "string", options = "{ profile: 'ps_3_0'|'vs_3_0'|'ps_2_0' }" },
    ["tw.dx.create_render_target"] = { options = "{ width: integer?, height: integer?, scale: integer?, format: 'rgba8'|'rgbx8'|nil }" },
    ["Object3DChannel:on_draw"] = { fn = "fun(device: any, state: tw.StateStack)" },
    ["Object3DChannel:on_geometry"] = { fn = "fun(device: any, state: tw.StateStack)" },
    ["Object3DChannel:on_postprocess"] = { fn = "fun(state: tw.StateStack)" },
    ["StateStack:texture_stage"] = { stage = "integer" },
    ["StateStack:shader"] = { job = "tw.ShaderJob" },
    ["StateStack:shader_constants"] = { stage = "'vertex'|'pixel'", first = "integer", values = "number[]" },
    ["StateStack:shader_pair"] = { vertex = "tw.ShaderJob", pixel = "tw.ShaderJob",
        options = "{ transforms: integer?, vertex: { first: integer, values: number[] }?, pixel: { first: integer, values: number[] }? }|nil" },
    ["StateStack:with_target"] = { target = "tw.RenderTarget", fn = "fun(state: tw.StateStack)", depth = "'none'|'scene'|nil" },
    ["StateStack:capture_mask"] = { target = "tw.RenderTarget", depth = "'scene'|'none'|nil" },
    ["StateStack:mask_info"] = { target = "tw.RenderTarget" },
    ["StateStack:clear_target"] = { color = "integer" },
    ["StateStack:bind_texture"] = { sampler = "integer", target = "tw.RenderTarget|nil" },
    ["StateStack:set_postprocess_data"] = { value = "any" },
    ["StateStack:capture_mesh"] = { mode = "'overlay'|'replace'|nil" },
    ["StateStack:captured_world"] = { out = "number[]|nil" },
}
