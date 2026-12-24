# Direct3D 9 scripting

[← Back to the scripting manual](../scripting.md) · [API reference](api-reference.md#direct3d-9)

Use Direct3D scripting to change a game's material, draw triangles in the world, or build an effect before the stock HUD. The examples use the Steam game's channel IDs. Start with Lua API 10 and use API 11 for captured-mesh batches.

## Setup and approval

For a standalone script, put these lines at the top and place the file in `engine/TweakerStuff/Scripts/` inside your Audiosurf installation.

```lua
-- @name        My Direct3D Experiment
-- @api         10
-- @requires    direct3d
```

For a [Script Dev project](authoring.md), set `"api": 10` and `"requires": ["direct3d"]` in `twproject.json`. Put the example in `src/main.lua`, then **Build and install**. The linker emits the corresponding header in the bundle. You can also run `twllink --project . --install` from the project directory when `AUDIOSURF_DIR` is configured.

The script starts disabled and asks for approval when you enable it. Approval is tied to the SHA-256 of the installed Lua file. Disabling the script clears its approval. After a rebuild changes the file, enable and approve the new bundle again. The plugin must support the requested API version. Open **Scripts** in the game to see load and approval status.

## Choose a callback

| Goal | Callback | When and how often |
|---|---|---|
| Update settings, poll shader jobs | `tw.on_tick(fn)` | Once per engine frame before the graph. |
| Change filtering on a whole Quest3D object | `object:on_draw(fn)` | Starts at the first supported geometry stream for each execution of the object. A reflection or preview can execute it again. |
| Replace one surface's material, read its color, request a mask or late draw | `object:on_geometry(fn)` | At the supported geometry stream, after Quest3D has set up the material and before it submits the draw. |
| Add geometry to an object at a supported point in the world, or replay a captured mesh | `object:on_postprocess(fn)` | After the successful source draw, at the route's destination. Receives `state`. |
| Draw a scene-wide effect or compose a texture under the stock HUD | `tw.dx.on_frame(fn)` | After the gameplay world and before the stock HUD. Receives `device, state`. |
| Draw text and widgets over the game using the HUD API | `tw.on_frame(fn)` | At the Tweaker overlay. See [Drawing](drawing.md). |

Register render callbacks at script load or in `tw.on_ready`. Object handles wait for groups to load and reattach when a group is recreated. `on_geometry` requests override defaults from `on_draw`. Several scripts can affect the same draw, so disable other material mods when testing a change.

The `device` argument is a borrowed `IDirect3DDevice9*` for the duration of that callback. `state`, the StateStack, has the same lifetime. Keep copies of values and script-owned handles such as shader jobs and targets. Use StateStack methods for rendering and scoped state changes. Direct COM drawing leaves device-side effects to the caller. The full list of available COM methods is in the [reference](api-reference.md#twdxon_framefn).

## First draw under the HUD

Copy this after the standalone header. It draws a pink bar across the gameplay camera 24 pixels from the top of its viewport. The example uses D3D9 pretransformed vertices, with coordinates in pixels and color in `0xAARRGGBB`.

```lua
local dx = tw.dx
local viewport = dx.structs.viewport()
local bar = dx.structs.vertices(4)

dx.on_frame(function(device, state)
    if device.lpVtbl.GetViewport(device, viewport) ~= 0 then return end
    local view = viewport[0]
    local left, top = view.X, view.Y + 24
    local right, bottom = left + view.Width, top + 6

    for i = 0, 3 do
        local v = bar[i]
        v.x = i % 2 == 0 and left or right
        v.y = i < 2 and top or bottom
        v.z, v.rhw, v.color = 0, 1, 0xFFFF30C0
    end

    state:diffuse()
    state:draw_primitive_up(dx.constants.TRIANGLESTRIP, 2, bar)
end)
```

The array has four vertices and the call submits two triangles. Start a run to see the bar. Resize the game to verify that it follows the viewport.

## Find a draw and change its filtering

A Quest3D **3D Object** is the channel to subscribe to. It can draw multiple surfaces and invoke a geometry renderer for each. The geometry channel returned by `state:geometry()` identifies the input used for that draw. Its group can be a full path. The channel index is zero-based within that group. Match the group as well as the index when a callback reports geometry from several groups.

For example, `RenderCommon #4141` is a grid tile batch object and `#4247` is one of its geometry channels. You can start with `cgrpy query dec RenderCommon 4141` and `cgrpy render chain RenderCommon 4141` to follow the object and its callers. Use `cgrpy query parents` or `cgrpy query users` when several passes share a mesh. The [game model](game-model.md) explains channel groups and imports.

This example sharpens the four known tile batches. It reads the card's anisotropy limit and uses at most 8× filtering. Switch the script off to compare with the game's filtering.

```lua
local dx = tw.dx
local c = dx.constants

local function filter_tiles(_, state)
    local level = math.min(8, state:max_anisotropy())
    if level < 2 then return end

    state:sampler_state(0, c.MINFILTER, c.FILTER_ANISOTROPIC)
    state:sampler_state(0, c.MAGFILTER, c.FILTER_LINEAR)
    state:sampler_state(0, c.MIPFILTER, c.FILTER_LINEAR)
    state:sampler_state(0, c.MAXANISOTROPY, level)
end

for _, index in ipairs({ 3573, 3692, 3970, 4141 }) do
    dx.object3d_ch("RenderCommon", index):on_draw(filter_tiles)
end
```

For point filtering use `FILTER_POINT` for minification and magnification. For bilinear use `FILTER_LINEAR` for both with `FILTER_POINT` for the mip filter. Trilinear uses `FILTER_LINEAR` for all three. Check the target's sampler usage before editing any stage beyond sampler 0.

To diagnose one part, log `state:geometry()` and `state:render_pass()` from `on_geometry` once per new pair of values. `"main"`, `"reflection"`, `"radial"` and `"bloom"` describe recognized player render contexts. `"unknown"` includes main-world traffic, road and grid draws. It is also the label returned in `on_postprocess`. Select an object and geometry by ID and use the pass label where it distinguishes the variants you care about. For a textured material, inspect `state:texture_stage(0)`. Some surfaces subtract the texture color from lit diffuse, so treating the texture as a plain albedo changes the stock look.

## Compile HLSL and apply a material

Submit shader jobs once, outside render callbacks. They compile in the background with entry point `main`. Supported profiles are `ps_2_0`, `ps_3_0` and `vs_3_0`. Keep the handle and poll it from `tw.on_tick` until `ready`, `failed` or `cancelled`. The first bind creates the actual shader on the current device. Reset can recreate that device-side shader from the same job.

A script can retain eight jobs, including compiled jobs. Cancel jobs you have replaced with `job:cancel()`. Active compilation has its own shared limit, so a submission can fail even when your script has room. For file-based shaders, `compile_shader_file` reads a file in this script's [storage folder](storage.md). Both forms compile a single source unit. Put shared definitions in the source you submit.

Use a `ps_2_0` pixel shader with the fixed-function vertex path for simple experiments. Use `shader_pair` in `on_geometry` when both shader stages must be replaced together. Match the game stream and the shader semantics, including vertex-to-pixel interpolators. The pair requires an indexed triangle draw with an `XYZ | NORMAL` FVF. Additional fields such as texture coordinates vary by mesh. `options.transforms = 0` supplies world, view and projection matrices to vertex registers `c0` through `c11`. Declare them `row_major` and multiply the row-vector position by World, then View, then Projection. Keep your other vertex constants outside that range. Pass each constant block as a flat array of four floats per register.

The next example supplies a solid custom material for the main traffic mesh. `StartGroup #1536` holds the current block's RGB while its geometry callback runs. The example has a switch between a solid material in the original pass and transparent replacement after the road. It also demonstrates how to keep state that belongs to a single draw.

### Traffic material with captured geometry

Copy this after the header into a separate script. In its menu tab, enable **Translucent after road** to switch modes. Look at a straight stretch with several colored blocks.

```lua
local dx = tw.dx
local c = dx.constants
local object = dx.object3d_ch("RenderCommon", 4339)
local color = tw.vector_ch("StartGroup", 1536)
local tab = tw.ui.tab { label = "Traffic material example" }
local translucent = tab:toggle { label = "Translucent after road", value = false }
local opacity = tab:slider { label = "Opacity", min = 0.05, max = 1, value = 0.5 }

local vertex, vertex_error = dx.compile_shader([[
    row_major float4x4 World : register(c0);
    row_major float4x4 View : register(c4);
    row_major float4x4 Projection : register(c8);

    float4 main(float3 position : POSITION0) : POSITION0
    {
        return mul(mul(mul(float4(position, 1), World), View), Projection);
    }
]], { profile = "vs_3_0" })
local pixel, pixel_error = dx.compile_shader([[
    float4 Material : register(c0);
    float4 main() : COLOR0 { return Material; }
]], { profile = "ps_3_0" })
if not vertex or not pixel then
    tw.warn(vertex_error or pixel_error)
    return
end

local ready, failed = false, false
local in_late_pass, alpha = false, 1
local options = { transforms = 0, pixel = { first = 0 } }
local reported = {}

local function check(hr, action)
    if hr == 0 then return true end
    if not reported[action] then
        reported[action] = true
        tw.warn(string.format("%s failed (0x%08X)", action, hr % 4294967296))
    end
    return false
end

tw.on_tick(function()
    in_late_pass, alpha = translucent:get(), opacity:get()
    if ready or failed then return end

    local v, vd = vertex:poll()
    local p, pd = pixel:poll()
    ready = v == "ready" and p == "ready"
    failed = v == "failed" or v == "cancelled" or p == "failed" or p == "cancelled"
    if failed then tw.warn(vd or pd or "Traffic shader compilation failed") end
end)

object:on_geometry(function(_, state)
    if not ready then return end
    local _, geometry = state:geometry()
    if geometry ~= 4368 or state:render_pass() ~= "unknown" then return end
    local r, g, b = color:get()
    if r == nil then return end

    if in_late_pass then
        if check(state:set_postprocess_data({ r, g, b, alpha }), "Keep block color") then
            check(state:capture_mesh("replace"), "Queue late block")
        end
    else
        options.pixel.values = { r, g, b, 1 }
        check(state:shader_pair(vertex, pixel, options), "Queue solid pair")
    end
end)

object:on_postprocess(function(state)
    if not ready or not state:mesh_deferred() then return end
    options.pixel.values = state:postprocess_data()
    if options.pixel.values
        and check(state:shader_pair(vertex, pixel, options), "Bind late pair")
        and check(state:render_state(c.CULLMODE, c.CULL_CCW), "Set block culling") then
        check(state:draw_captured(), "Draw translucent block")
    end
end)
```

`shader_pair` returning zero in `on_geometry` means the request was queued. The game can still cull the geometry, and the host validates the actual input at submission. Test a new pair first with an obvious color. Keep unrelated blend/depth overrides separate when diagnosing a material fallback, since they can apply to the stock draw even when the pair fails.

The game draws traffic before it draws the road. In the original pass, ordinary alpha blending sees the color already present at that point. With `"replace"`, Tweaker can defer the stock draw until the road and its own effect have been drawn. The late block tests the current scene depth, blends with the finished road color and leaves depth unchanged. Always check `mesh_deferred()`, since capture may fall back to the stock draw. A table passed through `set_postprocess_data` is retained by reference, so give each draw its own data or share an immutable table. Reusing the shader-constant options is fine because the request copies their numeric values.

## Object postprocessing and depth

A route ties a source draw to a destination in the game graph. Use `state:geometry()` to see which input triggered the callback. A route can call you several times per frame, even for one object. **The API reference's [route table](api-reference.md#objecton_postprocessfn) lists the supported objects and when each effect draws.**

- **Draw your own geometry.** In `on_postprocess`, request a pair with `transforms = 0`, fill a reusable `dx.structs.effect_vertices(count)` array and pass it to `state:draw_effect`. A vertex exposes `x, y, z`, `nx, ny, nz` and `u, v`. Supply a multiple of three vertices in local coordinates for the captured world matrix, or have the shader project your own coordinates. The default draw uses straight alpha, depth testing with read-only depth, and no culling. It can extend beyond the original mesh.
- **Draw the same mesh again.** Request `capture_mesh("overlay")` in `on_geometry` and call `draw_captured()` after choosing a pair in `on_postprocess`. The game's original draw stays in the scene. Capture covers the main traffic mesh and compatible `3D ObjectData` meshes in the main player route. [Mesh capture reference](api-reference.md#statecapture_meshmode--hresult)
- **Move an existing draw.** Request `"replace"` as in the traffic example. Keep the original callback free of state overrides and mask requests when requesting replacement. If multiple scripts request replacement, the first eligible script has control. A missed late destination can leave the mesh absent for one frame before the host resumes the stock draw.

### Repeat a mesh with shared state

With API 11, prepare one batch when instance parameters change and reuse it for each matching
captured mesh. For example, a vertex shader can read a view-space offset in `c12`, and the pixel
shader can read tint and gain in `c0`. Keep those registers free when calling `shader_pair`.
The original World, View and Projection can still be supplied with `transforms = 0`.
Here `object` is the subscribed Object3DChannel, and `vertex` and `pixel` are ready shader jobs
with those inputs. Declare `@api 11` in the script header.

```lua
local copies = tw.dx.prepare_captured_batch(2, {
    vertex = { first = 12, registers = 1 },
    pixel = { first = 0, registers = 1 },
}, {
    -0.5, 0, 0, 0,  0.3, 0.8, 1, 0.5,
     0.5, 0, 0, 0,  0.3, 0.8, 1, 0.3,
})

object:on_geometry(function(_, state)
    state:capture_mesh("overlay")
end)

object:on_postprocess(function(state)
    if state:shader_pair(vertex, pixel, { transforms = 0 }) ~= 0 then return end
    local result, submitted = state:draw_captured_batch(copies)
    if result < 0 then
        tw.warn(("Mesh batch stopped after %d copies (%d)"):format(submitted, result))
    end
end)
```

Batching shares device state across the repeats. The driver still receives one indexed draw per
instance, and the final blending follows the supplied instance order.

### Keep a mesh across frames

Use `copy_mesh` when you need geometry independently of the game's draw and
`bake_mesh` when several parts should render as one mesh. Take each part's World
matrix in the same scene pass if relative pose matters. `state:captured_world()`
provides that matrix when you have requested a mesh capture for that draw. After
building the persistent mesh, draw it from the root part's `on_postprocess`.
You can stop requesting mesh captures after the build succeeds.

The example assumes `parts` is a list of geometry channel indices and their
World matrices in the same `group`. `object` is the render object for the root
part and `vertex` and `pixel` are ready shader jobs.

```lua
local dx = tw.dx
local baked

local function build_once(group, parts, root)
    if baked then return 0 end
    local inputs = {}
    local status
    for i, part in ipairs(parts) do
        local mesh
        mesh, status = dx.copy_mesh(group, part.index)
        if not mesh then break end
        inputs[i] = { mesh = mesh, world = part.world }
    end

    if #inputs == #parts then
        baked, status = dx.bake_mesh(inputs, root)
    end
    for _, part in ipairs(inputs) do part.mesh:release() end
    return status
end

object:on_postprocess(function(state)
    if not baked then return end
    if state:shader_pair(vertex, pixel, { transforms = 0 }) == 0 then
        local hr = state:draw_mesh(baked)
        if hr < 0 then tw.warn(("Mesh draw failed (%d)"):format(hr)) end
    end
end)
```

Call `build_once` when the selected channels and poses are available. For a
single part, `copy_mesh` already produces a drawable handle. A handle stays
valid when the source CGR group unloads. Release stored handles when replacing
the mesh or when the effect no longer needs it. See the [mesh API reference](api-reference.md#twdxcopy_meshgroup-name_or_index--mesh-or-nil-hresult) for the shader inputs and limits.

### Draw many copies with hardware instancing

Choose the instance fields your vertex shader reads and pass the same
layout to `prepare_instances`. The vertex shader can forward instance
fields to the pixel shader through its output semantics. Here the instance
record has a view-space offset and a tint with opacity.

```hlsl
struct InstanceVertex
{
    float3 position : POSITION0;
    float3 normal : NORMAL0;
    float2 uv : TEXCOORD0;
    float3 offset : TEXCOORD3;
    float4 tint : TEXCOORD5;
};
```

```lua
local dx = tw.dx
local copies = dx.prepare_instances(2, { [3] = 3, [5] = 4 }, {
    -0.5, 0, 0,   0.3, 0.8, 1, 0.5,
     0.5, 0, 0,   0.3, 0.8, 1, 0.3,
})

object:on_postprocess(function(state)
    if state:shader_pair(vertex, pixel, { transforms = 0 }) ~= 0 then return end
    local hr = state:draw_mesh_instanced(baked, copies)
    if hr < 0 then tw.warn(("Instanced draw failed (%d)"):format(hr)) end
end)
```

This example uses the stored `baked` mesh and the subscribed root `object`
from the previous section. For an overlay capture instead, request
`capture_mesh("overlay")` on the source draw and call
`state:draw_captured_instanced(copies)` at its destination. Both paths reuse
the batch when you render multiple parts with the same instance rows.
Scene depth and blending still apply to every resulting fragment. GPU cost
depends on the mesh, shader, and how much the copies overlap.
[Direct3D 9 hardware instancing](https://learn.microsoft.com/en-us/windows/win32/direct3d9/efficiently-drawing-multiple-instances-of-geometry)

Depth describes the scene **at the route's destination**. Later game passes can still draw over your effect. When checking occlusion, put a bright world-space effect partly behind another object. A screen-space marker can confirm that a callback ran, but its depth says little about an actual surface. For transparent traffic, compare the same effect with stock blocks and with deferred transparent blocks.

To try your own geometry, leave **Translucent after road** off and replace the traffic example's `on_postprocess` handler with this one. It submits a triangle in block-local coordinates using the same two shaders. Adjust the vertices to place it where you want relative to the block.

```lua
local marker = dx.structs.effect_vertices(3)
local points = { { -1, 1, 0 }, { 1, 1, 0 }, { 0, 3, 0 } }
for i, point in ipairs(points) do
    local v = marker[i - 1]
    v.x, v.y, v.z = point[1], point[2], point[3]
end
local marker_options = { transforms = 0, pixel = { first = 0, values = { 1, 0.1, 0.7, 0.7 } } }

object:on_postprocess(function(state)
    if not ready then return end
    local _, geometry = state:geometry()
    if geometry == 4368 and check(state:shader_pair(vertex, pixel, marker_options), "Marker pair") then
        check(state:draw_effect(marker), "Draw marker")
    end
end)
```

## Replay the player model at an earlier pose

An object can submit several geometry draws. Subscribe to each object that belongs to the model you want to replay. The example uses the ten objects of `PlayerCar_Sword2` (Pointman Elite) and the thirteen objects of `PlayerCar_Rocket2` (the Rocket2 model used by several vehicles). Keep a short history of **World matrices per geometry**, since the fins and turbines can animate independently. Every `on_postprocess` uses the freshly captured mesh and the current View and Projection. A copied World matrix is an ordinary Lua table and can outlive the callback.

This standalone script draws a translucent copy beside the ship. Turn off **Draw beside player** to replay the pose from two engine ticks earlier. On fast sections an exact delayed pose can fall behind the camera. For a fixed distance along the road, choose the longitudinal position and delayed lateral offset in Lua when building the replay matrix. The example uses a single vertex constant block for the saved World and the optional side offset.

```lua
local dx = tw.dx
local tab = tw.ui.tab { label = "Player Ghost" }
local beside = tab:toggle { label = "Draw beside player", value = true }
local vertex = dx.compile_shader([[
    row_major float4x4 View : register(c4);
    row_major float4x4 Projection : register(c8);
    row_major float4x4 ReplayWorld : register(c12);
    float4 Placement : register(c16);

    float4 main(float3 position : POSITION0) : POSITION0
    {
        float4 view = mul(mul(float4(position, 1.0), ReplayWorld), View);
        view.x += Placement.x;
        return mul(view, Projection);
    }
]], { profile = "vs_3_0" })
local pixel = dx.compile_shader([[
    float4 main() : COLOR0 { return float4(0.15, 0.9, 1.0, 0.35); }
]], { profile = "ps_3_0" })
if not vertex or not pixel then return end

local ready = false
local delay = 2
local history = {}
local constants = {}
local options = { transforms = 0, vertex = { first = 12, values = constants } }

tw.on_tick(function()
    if not ready then ready = vertex:poll() == "ready" and pixel:poll() == "ready" end
end)
tw.on_state(function(state)
    if state == "busy" then history = {} end
end)

local function capture(_, state)
    if ready and state:render_pass() == "main" then state:capture_mesh("overlay") end
end

local function replay(state)
    if not ready then return end
    local group, geometry = state:geometry()
    if not geometry then return end

    local tick = tw.frame
    local meshes = history[group] or {}
    history[group] = meshes
    local poses = meshes[geometry] or {}
    meshes[geometry] = poses
    local slot = tick % (delay + 1) + 1
    local current = poses[slot] or { world = {} }
    if current.tick == tick then return end
    if not state:captured_world(current.world) then return end
    current.tick, poses[slot] = tick, current

    local control = beside:get()
    local source_tick = control and tick or tick - delay
    local source = poses[source_tick % (delay + 1) + 1]
    if not source or source.tick ~= source_tick then return end

    for i = 1, 16 do constants[i] = source.world[i] end
    constants[17], constants[18], constants[19], constants[20] = control and 0.55 or 0, 0, 0, 0
    if state:shader_pair(vertex, pixel, options) == 0 then state:draw_captured() end
end

local models = {
    PlayerCar_Sword2 = { 281, 218, 30, 60, 90, 0, 135, 165, 191, 2 },
    PlayerCar_Rocket2 = { 1, 63, 93, 95, 123, 153, 202, 228, 254, 282, 312, 338, 364 },
}
for group, objects in pairs(models) do
    for _, index in ipairs(objects) do
        local object = dx.object3d_ch(group, index)
        object:on_geometry(capture)
        object:on_postprocess(replay)
    end
end
```

An exact delay also replays hover and beat-driven deformation. Sword2 adds `Player::HoverHeight` and a model-local offset to its height, and separately uses the music spectrum to scale its vertical axis. For steady track-relative motion, store the model parent pose alongside each frame. In row-vector order, extract the animated part's local pose as `part_world * inverse(model_parent)` and apply it to a new parent pose with the road basis, a steady ride height and unit vertical scale. This preserves independent part animation. Build that new pose in Lua using the current road section and the delayed lateral offset.

The shader sets opacity and can add a rim highlight from the mesh normals. An image-space halo beyond the silhouette uses a separate mask and composite pass. The stock `capture_mask` path described below uses the game's original draw and pose. A halo around the displaced ghost needs a mask rendered at the ghost pose.

## Silhouette and fullscreen composition

A mask captures the pixels of a successful compatible indexed draw. It is useful for image-space effects, including a glow beyond the mesh's visible pixels. Start with a raw mask before adding blur. Use a full-size target and request `capture_mask` from `on_geometry` on the recognized main player or main traffic branch. Use `mask_info` in `tw.dx.on_frame` to check what arrived this frame. `nil, 1` means there was no capture. A negative HRESULT means the capture or its validation failed.

Run this example on its own. It shows a translucent green silhouette of the main traffic blocks over the scene. The shader accounts for a viewport that occupies only part of the render target. It samples the **red** channel of the mask. A separate render pass can blur that same channel.

```lua
local dx = tw.dx
local c = dx.constants
local viewport = dx.structs.viewport()
local mask, target_error = dx.create_render_target { scale = 100 }
local preview, shader_error = dx.compile_shader([[
    sampler2D Mask : register(s0);
    float4 ViewportUV : register(c0);

    float4 main(float2 uv : TEXCOORD0) : COLOR0
    {
        uv = uv * ViewportUV.xy + ViewportUV.zw;
        return float4(0.1, 1, 0.25, 0.7 * tex2D(Mask, uv).r);
    }
]], { profile = "ps_2_0" })
if not mask or not preview then
    tw.warn(target_error or shader_error)
    return
end

local ready, failed = false, false
local mapping = { 1, 1, 0, 0 }

tw.on_tick(function()
    if ready or failed then return end
    local status, message = preview:poll()
    ready = status == "ready"
    failed = status == "failed" or status == "cancelled"
    if failed then tw.warn(message or "Mask preview shader compilation failed") end
end)

dx.object3d_ch("RenderCommon", 4339):on_geometry(function(_, state)
    if not ready then return end
    local _, index = state:geometry()
    if index == 4368 then
        state:capture_mask(mask, "scene")
    end
end)

dx.on_frame(function(device, state)
    if not ready then return end
    local info = state:mask_info(mask)
    if not info or device.lpVtbl.GetViewport(device, viewport) ~= 0 then return end

    local view = viewport[0]
    mapping[1], mapping[2] = view.Width / info.width, view.Height / info.height
    mapping[3], mapping[4] = view.X / info.width, view.Y / info.height
    if state:bind_texture(0, mask) ~= 0
        or state:sampler_state(0, c.ADDRESSU, c.ADDRESS_CLAMP) ~= 0
        or state:sampler_state(0, c.ADDRESSV, c.ADDRESS_CLAMP) ~= 0
        or state:render_state(c.ALPHABLENDENABLE, 1) ~= 0
        or state:render_state(c.SRCBLEND, c.BLEND_SRCALPHA) ~= 0
        or state:render_state(c.DESTBLEND, c.BLEND_INVSRCALPHA) ~= 0
        or state:render_state(c.BLENDOP, c.BLENDOP_ADD) ~= 0
        or state:shader(preview) ~= 0
        or state:shader_constants("pixel", 0, mapping) ~= 0 then return end

    state:draw_fullscreen()
end)
```

`"scene"` tests the depth available at capture time. Traffic is captured before the road, so a later road draw can hide the block without removing it from the mask. `"none"` can help you diagnose missing pixels by skipping the Z-test during capture. Both modes still require a compatible bound depth surface, if one is present. For an effect that must respect depth after the road, use the [object postprocess route](#object-postprocessing-and-depth).

### Add an offscreen pass

Declare an additional target once with `dx.create_render_target { scale = 50 }`. Call `with_target(blurred, fn)` inside the frame callback after `mask_info` succeeds. The scope restores the scene target, depth, viewport and scoped state on exit. Inside it, bind the original mask, turn alpha blending off, and fully overwrite the target with your horizontal blur shader. Sample at offsets measured in texels, using the **source** dimensions. Outside the scope, bind `blurred` and apply a vertical blur in the composite shader. Subtract the source silhouette from the blurred alpha to keep the glow outside the silhouette.

For example, compile this shader as `ps_2_0` for the intermediate pass. Use `{ 2 / info.width, 0, 0, 0 }` for two horizontal source texels in the first register.

```hlsl
sampler2D Source : register(s0);
float4 Step : register(c0);

float4 main(float2 uv : TEXCOORD0) : COLOR0
{
    float coverage = 0.5 * tex2D(Source, uv).r;
    coverage += 0.25 * tex2D(Source, uv - Step.xy).r;
    coverage += 0.25 * tex2D(Source, uv + Step.xy).r;
    return float4(coverage, coverage, coverage, 1);
}
```

In the frame callback, `horizontal` is that ready shader job and `kernel` is its four-float constant block.

```lua
local wrote_blur = false
local hr = state:with_target(blurred, function(pass)
    wrote_blur = pass:bind_texture(0, mask) == 0
        and pass:sampler_state(0, c.ADDRESSU, c.ADDRESS_CLAMP) == 0
        and pass:sampler_state(0, c.ADDRESSV, c.ADDRESS_CLAMP) == 0
        and pass:sampler_state(0, c.MINFILTER, c.FILTER_LINEAR) == 0
        and pass:sampler_state(0, c.MAGFILTER, c.FILTER_LINEAR) == 0
        and pass:render_state(c.ALPHABLENDENABLE, 0) == 0
        and pass:shader(horizontal) == 0
        and pass:shader_constants("pixel", 0, kernel) == 0
        and pass:draw_fullscreen() == 0
end)
if hr ~= 0 or not wrote_blur then return end
```

The outer HRESULT reports whether the scope opened. Track whether the inner draw succeeded before using its output. No two scopes can nest, and a texture must be unbound from its samplers before writing to it. `with_target` defaults to no depth. Use `"scene"` only when a pass needs to depth-test and its color target is compatible with the bound depth surface. A half-size blur is a color-only pass. Query `target_info()` inside an offscreen scope if the shader needs its exact dimensions.

Targets allocate lazily, use a single sample and can be recreated after a resolution change or Reset. Clear or fully overwrite new contents before sampling. The renderer allows four live targets and 64 MiB of color pixels per script, with a shared pool of 32 handles and 128 MiB. Release targets you've stopped using outside render callbacks.

## Troubleshooting

| Symptom | First check |
|---|---|
| The script builds but the tab or effect never appears | Check the in-game Scripts tab for approval, an incompatible API version or a load error. Reapprove after installing a changed bundle. |
| The script runs but the callback never fires | Start a run. Verify the group and object index with CgrPy. For postprocess, check the route table and whether the source actually submitted an indexed triangle draw. |
| A material request succeeds but the game keeps its old material | Check that both jobs are ready and have matching profiles and semantics. Check the source mesh's FVF and active pass. Try an unmistakable shader color and disable competing mods. |
| An effect shows through a nearer object | Check which draws have already written depth at the callback's point. Test a world-space effect on both sides of a visible occluder. |
| A replacement block is missing | Check for a warning about a missed late draw. Keep shaders ready before requesting replacement, read `mesh_deferred()` and keep source overrides off. |
| The mask is empty or misplaced | Query `mask_info` before binding its texture. Check target dimensions, sample compatibility, the source pass and the output viewport mapping. |
| It works until Alt-Tab or fullscreen | Keep logical shader jobs and target handles, use the device pointer from each callback, and regenerate each target's contents before using them. |
| The effect costs more than expected | Check the number of callback invocations, repeated draws, target sizes and fullscreen passes. The in-game `on_draw` badge measures time in Lua object callbacks. GPU time needs a separate measurement. |

Most render operations return signed HRESULTs, with zero for success unless the reference describes another result. Log failures once per operation with `tw.warn` and check `engine/TweakerStuff/Logs/scripts-*.log` in the game. `tw.log` is stripped from release builds. Use a repeatable scene and compare script on/off, then try changing window mode and starting a new run.

The [API reference](api-reference.md#direct3d-9) gives individual signatures and state allowlists. The [project guide](authoring.md) covers the bundle, source maps and tool diagnostics.
