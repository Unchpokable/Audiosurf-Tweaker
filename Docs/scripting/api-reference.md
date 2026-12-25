# API reference

[← back to the index](../scripting.md)

Everything lives in the global table `tw`. It is already there; there is no `require`.

Throughout: `group` is a group name (string), `name` is a channel name (string) **or** a channel
index (number).

The same list, for your editor: [`tw.def.lua`](tw.def.lua) gives Lua Language Server every name
here with its parameters and its description, so `tw.*` completes as you type and a misspelt name is
underlined. A project made with `twllink --new` is already set up for it — see
[Projects § Your editor](authoring.md#your-editor). Both files are generated from what the plugin
really contains, and checked against each other whenever the Tweaker is built.

---

## Lifecycle

**Nothing you register runs until the game has finished loading.** Your script's chunk is executed
the moment the plugin finds it — which, with the plugin loaded by the game itself, is before the game
has loaded a single channel group — but `on_tick`, `on_post_tick` and `on_frame` are all held back
until the graph is up. So the top level of your script is for *declaring* things (handles, hooks,
constants) and never for reading them.

This is why you no longer need a "has it loaded yet" guard of your own. See
[`tw.state()`](#twstate--string) for what the layer is doing while you wait, and
[`tw.on_ready(fn)`](#twon_readyfn) for the one callback that fires when it stops waiting.

There are two frames, and which one your handler runs on matters.

| | Runs on | For |
|---|---|---|
| `tw.on_tick` / `tw.on_post_tick` | the **engine** frame — one per evaluation of the game's channel graph | reading channels, computing, keeping state |
| `tw.on_frame` | the **overlay** frame — one per drawn frame of the overlay | drawing, and nothing else |

They are not the same rate. The overlay's frame does not happen while the window is minimised, does
not happen before the game has a device, and runs as fast as the machine allows. The engine's frame
is when the values you are reading actually change.

**Rule of thumb: compute in `on_tick`, draw in `on_frame`.**

**Register at the top level of your script, or inside `tw.on_ready` — nowhere else.** Every `tw.on_*`
call and `tw.mute` made from inside some other callback is refused and reported once in the Scripts
tab. Registering from a callback that runs every frame would be a list that grows every frame. Passing
something that is not a function is an error on the spot, at your line.

**Scripts run in the order the user set.** Every kind of handler — `on_frame`, `on_tick`, `on_call` on
a shared channel, all of them — runs script by script, top to bottom as the Scripts tab lists them; the
user changes that order by dragging rows
([Getting started § The order scripts run in](getting-started.md#the-order-scripts-run-in)). Your own
handlers run in the order you registered them. Reload and switching off and on keep your script's
place. You cannot set or read the order from a
script: if two parts of yours must run in a fixed order, make them one script
([projects](authoring.md)), or say in your documentation which order to put them in.

**Each script fails on its own.** Every handler runs under its own error guard: when yours throws,
you lose that one call, and every other script — and every other handler of yours — runs as if
nothing happened. A script that keeps failing, or keeps taking too long, is *suspended* rather than
left to drag everything down. See [Limits § Failure containment](limits.md#failure-containment).

### `tw.on_ready(fn)`

Registers `fn` to run **once**, on the first frame where everything is allowed: the graph is up,
channels resolve, writes land.

It also fires for a script enabled in the middle of a session, on that script's next frame — the
contract is "once, when it can", not "once, at startup". That is the whole point: a script switched
on mid-run needs the same setup a script loaded at boot needs, and neither has to detect which case
it is in.

```lua
local points = tw.float_ch("StatCollector", "Points")   -- declare at the top level

tw.on_ready(function()
    -- everything works from here
    tw.notify("score tracker armed at " .. tostring(points:get()))
end)
```

### `tw.on_state(fn)`

Registers `fn(state)` to run on every change of [`tw.state()`](#twstate--string), with the new state
as a string. Unlike everything else here, **this runs in all states**, including while the game is
still loading — it is how the layer reports what it is doing.

### `tw.on_group(name, fn)`

Registers `fn(loaded)` to run when that channel group appears or disappears. `name` is a pool name
(`"Renderer"`) or a bare file name (`"Puzzle"`), the same two spellings every other call accepts.

This is the event a script that lives inside a run actually wants. The game destroys and rebuilds
whole groups as you play — the renderer pool goes on *every* run — and before this there was no way
to know.

```lua
tw.on_group("Renderer", function(loaded)
    if loaded then reset_my_caches() end
end)
```

Like `on_state`, it runs in all states.

### `tw.on_tick(fn)`

Registers `fn` to run once per engine frame, immediately **before** the game evaluates its channel
graph. Call at the top level; several handlers per script are allowed and run in registration order.

Drawing from here does nothing — there is no frame open around it, and the `tw.hud.*` calls quietly
refuse rather than corrupting anything.

### `tw.on_post_tick(fn)`

The same, immediately **after** the graph has been evaluated. This is where the results of the frame
that just happened are readable.

### `tw.on_frame(fn)`
### `tw.on_frame(fn, { before_ready = true })`

Registers `fn` to run once per drawn overlay frame, for as long as the script is enabled. Call at the
top level. Several handlers per script are allowed; they run in registration order.

This is the only place drawing works.

Like everything else, it does not run until the game has loaded. For the rare script that really
does want to draw over the loading screen, pass `{ before_ready = true }`: that handler, and only that
one, runs from the first frame. Channels may not resolve yet and writes are refused while the game
loads, so draw with what you have.

### `tw.on_unload(fn)`

Registers `fn` to run when the script is switched off or reloaded — before its hooks are taken out,
so it can still reach the channels it held. The place to put back whatever the script changed.

Every `on_unload` handler runs, even if an earlier one throws. It does **not** run when the game
itself exits: there is nothing left to put back by then. Writes follow the usual rule and are refused
while the game is loading.

### `tw.frame`

The **engine** frame number: one per evaluation of the game's channel graph. Read-only in practice,
and monotonic. Useful for throttling:

```lua
if tw.frame % 30 == 0 then refresh_something_expensive() end
```

> **Changed.** This used to count overlay frames. A script written against the old meaning still
> works, but `% 60` now means "about once a second" on every machine instead of "once a second on a
> 60 Hz one" — which is what it was always meant to mean.

### `tw.draw_frame_count`

Overlay frames drawn since the VM started, for the rare thing that really is about drawing rate.
Almost always the wrong number to throttle on; `tw.frame` is the right one.

### `tw.dt()` → number

Seconds since the previous frame. Anything that moves over time should be driven by this rather than
by a fixed step per frame — the game does not run at a fixed frame rate, and a constant per-frame
step animates at whatever speed the machine happens to reach.

### `tw.ease(curve, t)` → number

One of the bundled easing curves evaluated at `t`. `t` is clamped to `0..1` and the result is in
`0..1`. A pure function: your script keeps the progress, this shapes it.

```lua
local t = 0
tw.on_frame(function()
    t = math.min(1, t + tw.dt() / 0.25)      -- 250 ms
    local k = tw.ease("cubicOut", t)
end)
```

There is deliberately no tween object to create or destroy. An unknown curve name raises an error.

### `tw.ease_names()` → table

Every valid name for `tw.ease`, sorted. Currently: `linear`, `quadIn/Out/InOut`,
`cubicIn/Out/InOut`, `sineIn/Out/InOut`, `expoIn/Out/InOut`, `backIn/Out/InOut`, `elasticOut`,
`bounceOut`.

---

## Channels

### `tw.float_ch(group, name)` → handle
### `tw.string_ch(group, name)` → handle
### `tw.vector_ch(group, name)` → handle
### `tw.matrix_ch(group, name)` → handle

Create a handle for a numeric, text, vector or matrix channel. Cheap; never fails; does not touch the game.
Resolution happens on first use and is retried until it succeeds.

### `tw.channel(group, name)` → handle *(deprecated)*

The old name of `tw.float_ch`, kept so scripts written before the typed accessors still run. New code
should say `tw.float_ch`.

### `handle:get()`

- float → number, or `nil`
- text → string, or `nil`
- vector → three numbers, or `nil`
- matrix → sixteen numbers, row-major (`_11 _12 _13 _14 _21 … _44`), or `nil`

`nil` means "not available" — the group is not loaded, the engine is not reachable yet, or the
channel does not exist. Always handle it.

### `handle:set(value)` → boolean *(float handles)*

Writes a number. Returns `false` if the channel could not be resolved. See
[Limits](limits.md#writing-to-the-game) before using this.

### `handle:set(x, y, z)` → boolean *(vector handles)*

Writes a vector channel. Returns `false` if it could not be resolved.

Wider effect than the numeric setter: the engine also writes each component into the numeric channel
wired to that component, where one is wired. See
[Reading and writing the game § Writing a vector](channels.md#writing-a-vector).

### `handle:set(m11, m12, …, m44)` → boolean *(matrix handles)*
### `handle:set(table)` → boolean *(matrix handles)*

Writes all sixteen elements, either as sixteen arguments or as one table of sixteen numbers in the
same row-major order. Returns `false` if it could not be resolved. Subject to the same rules as any
other write — see [Limits](limits.md#writing-to-the-game).

### `handle:live()` → boolean *or* `nil`

Whether the game evaluated this channel **in the current frame**: `true`, `false`, or `nil` when that
cannot be known — some channels are never cached by the engine, and for those nothing records when
they were last computed.

"The current frame" is literal. From `on_post_tick`, right after the game evaluated its graph, it
tells you whether a part of the game is running right now as opposed to merely loaded. From
`on_tick`, which runs *before* the graph, it is `false` for everything, because nothing has been
evaluated yet this frame.

It does not tell you whether the value is "real" — a channel you have just read yourself counts as
evaluated, because reading it is what evaluates it.

### `handle:valid()` → boolean

Whether this handle has resolved yet. Does not attempt a resolve.

### `handle:dead_end()` → boolean

Whether this handle has **given up**, which is a different thing from not having resolved yet.

A handle retires when the group it names is loaded and has no channel by that name — a group's
channel list is fixed once it loads, so no amount of waiting will produce one. That is a typo, it is
reported once, and the handle stops looking. A handle that is merely waiting for its group (the
groups of a run, asked for from the menu) is not a dead end and never becomes one.

### `tw.array(group, column, cursor)` → array handle

An `Array Value` column plus its cursor channel. Both are numeric.

### `tw.array_vec(group, column, cursor)` → array handle

An `Array Vector` column plus its cursor. The column is a vector channel, the cursor numeric.

### `array:get(index)`

The value at row `index`. Number for `tw.array`, three numbers for `tw.array_vec`, `nil` if either
channel is unresolved. The game's cursor is saved and restored around the read.

### `array:set(index, value)` → boolean *(`tw.array`)*
### `array:set(index, x, y, z)` → boolean *(`tw.array_vec`)*

Writes one row. Same cursor handling as `get`.

`false` means the write did not happen, and **"there is no such row" is one of the reasons** — unlike
every other write in this API, an out-of-range index is refused rather than attempted. It has to be:
the engine's write path creates a missing row instead of rejecting it, which would lengthen a table
the rest of the game reads. See [Writing a table row](channels.md#writing-a-table-row).

Subject to the same rules as any other write — see [Limits](limits.md#writing-to-the-game).

### `array:rows()` → number *or* `nil`

How many rows the underlying table has; valid indices are `0 .. rows()-1`. `nil` when the column
cannot be resolved or its table is not connected.

---

## Hooks

### `tw.on_call(group, name, when, fn)`
### `tw.on_call(group, name, fn)`

Runs `fn` when that channel is called by the game. `when` is `"after"` (default) or `"before"`.

`fn` takes no arguments. From a `"before"` handler, returning `false` cancels the game's own handler;
any other return proceeds — and so does a handler that throws, and one whose script is suspended. A
script can never take a piece of the game away by failing. Returning `false` from `"after"` does
nothing.

**A group that is not loaded is not a problem.** The subscription is accepted immediately and
attached to the real channel whenever that group turns up — and attached again, by itself, if the
group is destroyed and rebuilt, which is what happens to the renderer pool on every run. You hook a
channel once, at the top level, and never think about it again.

A name that will never resolve is the other case, and it is loud: if the group is loaded and has no
such channel, you are told once and the subscription is dropped.

**`name` may be a channel index instead of a string**, and for hooks this matters more than it does
for reading. The handlers worth hooking are often generic-named — a group can contain dozens of
channels called `Set Vector` or `Do` — and a lookup by name finds whichever comes first, which is
almost never the one you meant. When you have identified a specific channel by index, pass the
number:

```lua
tw.on_call("Debris.cgr", 48, "after", function() ... end)
```

### `tw.mute(group, name)` → mute handle

Suppresses a channel: the game keeps calling it and it does nothing. Starts active.

Takes an index in place of a name for the same reason as `tw.on_call`, and waits for its group the
same way.

A mute belongs to its script: while the script is suspended, the game gets the channel back. A HUD
script that mutes the game's own HUD and then breaks leaves the player with the game's HUD, not with
nothing.

### `mute:on()` / `mute:off()` / `mute:set(bool)`

Turn suppression on or off without re-hooking. All return the handle, so they chain.

### `mute:active()` → boolean

Whether it is registered *and* currently suppressing.

---

## Drawing

**All of these are ignored outside an `on_frame` handler** — silently, so that drawing from a
channel hook by mistake does not disable the script.

### `tw.hud.text(x, y, text, colour, size, font)`

Draws text with its top-left corner at `(x, y)`. `colour` defaults to opaque white, `size` to the
overlay's own text height, `font` to the default face.

### `tw.hud.measure(text, size, font)` → width, height

What that text would occupy. Measured by the same engine that draws it. **Pass the same `font` you
will draw with** — measuring one face and drawing another is off by enough to be visible in anything
centred or right-aligned, and nothing can catch that for you.

### `tw.hud.font_size()` → number

The overlay's default text height, in pixels. Scale layouts off this.

### `tw.hud.fonts()` → table

Every face name `tw.hud.text` accepts, sorted. Currently `regular` and `semibold`. Faces are weights,
not sizes — `size` and `font` are independent. An unknown name raises an error.

### `tw.hud.rect(x0, y0, x1, y1, colour, rounding, thickness, corners)`

`rounding` is the corner radius (default 0). `thickness` ≤ 0 (the default) fills; positive strokes an
outline of that width. `corners` selects which corners the radius applies to and defaults to all of
them; see [`tw.hud.corners`](#twhudcorners).

### `tw.hud.corners`

A table of corner masks for `tw.hud.rect`: `none`, `top_left`, `top_right`, `bottom_left`,
`bottom_right`, `top`, `bottom`, `left`, `right`, `all`. They are plain bits, so they add:
`tw.hud.corners.top_left + tw.hud.corners.bottom_right`.

This is what a bar built from several abutting rectangles needs — round the outer ends, leave the
internal joins square.

### `tw.hud.line(x0, y0, x1, y1, colour, thickness)`

`thickness` defaults to 1.

### `tw.hud.polyline(xs, ys, colour, thickness, closed)`

One line through every point (`xs[i]`, `ys[i]`) in order, as a single stroke with joined corners (API 4).
`xs` and `ys` are arrays of numbers of the same length, at most 4096; fewer than two points draw nothing.
`colour` defaults to opaque white, `thickness` to 1; `closed` joins the last point back to the first.

Arrays of different lengths, a point that is not a number, or more than 4096 points raise an error.
A point that is NaN or infinite draws nothing. See [Drawing § Lines through many points](drawing.md#lines-through-many-points).

### `tw.hud.gradient_polyline(xs, ys, colours, thickness, closed)`

`tw.hud.polyline` with a colour per point: `colours[i]` belongs to point `i`, and the colour blends
between neighbouring points along each segment (API 4). `colours` is required and has as many entries
as there are points. Same limits and errors as `tw.hud.polyline`.

### `tw.hud.glow_rect(x0, y0, x1, y1, colour, rounding, strength)`

A soft glow around a rounded rectangle, in the overlay's own style. `strength` is `0..1` and defaults
to 1.

Draws **only** the glow — fill first with `tw.hud.rect`, then glow. That order is also what lets a
shape glow in a different colour than it is filled with.

### `tw.hud.gradient_rect(x0, y0, x1, y1, from, to, vertical)`

A rectangle filled with a two-stop linear gradient: `from` at the left edge and `to` at the right,
or top and bottom when `vertical` is true. Both colours carry their own alpha, so a backdrop that
fades out to nothing is the same call as one colour fading into another.

No rounding — the primitive underneath is one quad with per-corner colours and has no rounded form.
A gradient that wants a soft end gets it from the gradient.

Three of these make the usual shape: a plain `rect` for the part that has to be solid, and one
gradient either side of it fading to `tw.alpha(colour, 0)`.

### `tw.hud.glow_text(x, y, text, colour, glow, size, font, strength)`

Text with a glow behind it. Draws the text as well, unlike the rect version — the glow is offset
copies of the same glyphs, so splitting it in two would rasterize them twice. `glow` defaults to the
text colour.

### `tw.hud.icon(name, x, y, size, colour)`

One of the plugin's built-in SVG icons, in a square box of `size` pixels. `name` is a bare stem —
`"feat_stealth"` — and reaches `icons/feat_stealth.svg` inside the plugin. Icons are monochrome and
take their colour from `colour`.

Scripts cannot load images of their own; see [Limits](limits.md#what-is-deliberately-absent).

---

## Geometry

### `tw.hud.size()` → width, height

The viewport, in pixels.

### `tw.hud.safe()` → x0, y0, x1, y1

The viewport minus the overlay's always-on top band. Full width. Coarse: the band is as tall as the
notification column and spans the whole screen, so it is not for layout — position widgets with
`tw.hud.place`, or check a position of your own against `tw.hud.occupied` (below and
[Drawing § Coordinates](drawing.md#coordinates)).

### `tw.hud.widget(name)` → x0, y0, x1, y1 *or* `nil`

Exact rectangle of one overlay widget this frame. `name` is `"notefeed"`, `"pins"`, `"watermark"` or
`"menu"`. `nil` when that widget is not on screen. An unknown name raises an error.

`"notefeed"` is the toasts actually showing, as they slide and fade — `nil` when there are none, which is
most of the time. It grows and shrinks as toasts come and go; see
[Drawing § Exact widget geometry](drawing.md#exact-widget-geometry).

The next three share the screen with other scripts (API 2). Every `tw.hud.*` drawing call is measured
and recorded against the script that made it — nothing to declare. A script sees what the scripts
**above** it in the run order drew this frame; the ones below have not drawn yet, and make room for it.
See [Drawing § Sharing the screen](drawing.md#sharing-the-screen).

### `tw.hud.occupied()` → list

What is already on screen this frame, as a list of `{ x0, y0, x1, y1, by }`: first the overlay's
chrome (`by` is `"notefeed"`, `"pins"`, `"watermark"` or `"menu"`, only those on screen), then the boxes
of everything the scripts above this one drew or claimed (`by` is the script's file name). Pieces of one
script closer than a few pixels are merged into one box, so a block of text lines is one box. Never this
script's own. A new list on every call — call it once per frame.

### `tw.hud.claim(x0, y0, x1, y1)`

Takes a box for this frame without drawing in it, as if something were drawn there. For a widget that
fades out, blinks, or is not drawn every frame: without it, the scripts below move into its place on the
frames it is not drawn and back out after. Call it every frame the box should stay taken, from
`on_frame` — it does nothing anywhere else.

### `tw.hud.place(w, h, corner, margin)` → x0, y0 *or* `nil`

The free spot nearest to `corner` for a `w` × `h` box, and takes it as if drawn. `corner` is
`"top_left"` (default), `"top_right"`, `"bottom_left"` or `"bottom_right"`; `margin` (default 8) is
kept from the screen edges and from everything taken. It stays clear of the overlay's chrome — except
the menu, which comes and goes — of what the scripts above drew, and of what this script itself drew or
placed earlier this frame, so two boxes placed at one corner stack. `nil` when nothing fits. An unknown
corner raises an error. Only from `on_frame`.

---

## Colours

A colour is a packed integer, `0xAABBGGRR` — alpha, blue, green, red.

### `tw.theme(name)` → colour

A colour from the overlay's live palette. Read at call time, so it follows theme changes. An unknown
name raises an error.

### `tw.theme_names()` → table

Every valid name for `tw.theme`, sorted.

### `tw.rgb(r, g, b, a)` → colour

Packs 0..1 floats. `a` defaults to 1. Designed to take a vector channel's output directly:
`tw.rgb(colour_ch:get())`.

### `tw.alpha(colour, a)` → colour

The same colour with alpha set to exactly `a` (0..1).

### `tw.fade(colour, k)` → colour

The same colour with its existing alpha *scaled* by `k` (0..1). This is the one for fading a whole
widget.

---

## Menu tabs

A script's own tab in the overlay menu, and the controls on it (API 3). The whole story — where tabs go,
what happens on Reload, saving the values — is [Menu tabs](menus.md); this is every name.

Declaring a tab or a control is a registration: in the script's body or `tw.on_ready`, nowhere else.
Everything else here works from anywhere, any time. Handles are named below by what they are: `tab`, a
`parent` (a tab or a group — what controls are declared on), any `control`, and the kinds with methods of
their own — `choice`, `list`, `button`, `paragraph`. Every method that changes something returns the
handle, so calls chain.

### `tw.ui.tab(opts)` → tab

A new tab in the menu, after the overlay's own and after the tabs of scripts that run before yours.
`opts` is `{ label = ... }`, or the label as a bare string; no label names the tab after your script. A
label that clashes with another tab's is shown as `<your script's name> - <label>`. Declared outside the
registration window, it returns an inert tab whose controls are inert too.

### `tab:label(text)` → tab

Changes the tab's label, from the next frame. Clashes are worked out again.

### `tab:visible()` → boolean

Whether the tab was on screen this frame or the last. For deciding whether a status text is worth
building; reading values never needs it.

### `parent:group(opts)` → group

A framed section across the page, titled by `opts.label` (or the bare string). Takes every constructor a
tab takes; groups nest two deep at most.

### `parent:toggle(opts)` → control

A switch; its value is `true` or `false`. `opts.value` — the initial value, default `false`.

### `parent:slider(opts)` → control

A number in a range, dragged. `opts.min` (0), `opts.max` (1), `opts.value` (default `min`, clamped into
the range). While it is being dragged, `on_change` hears the values with `committed = false`.

### `parent:number(opts)` → control

A whole number in a range. `opts.min` (0), `opts.max` (100), `opts.value` (default `min`, rounded and
clamped).

### `parent:choice(opts)` → choice

One of several options, as a strip of chips. `opts.options` — the options, a list of strings (required).
`opts.value` — the initial option, by its text or its number; default the first, and the first, with a
warning, for one that is not there.

### `parent:color(opts)` → control

A colour, with a picker. Its value is packed the way [`tw.rgb`](#twrgbr-g-b-a--colour) returns colours
and every `tw.hud.*` call takes them. `opts.value` — default white.

### `parent:button(opts)` → button

A button labelled `opts.label`. It has no value; clicks go to [`button:on_click`](#buttonon_clickfn--button).

### `parent:text(opts)` → paragraph

A paragraph of text, wrapped to the page, in the overlay's secondary text colour. `opts.text`, or the text
as a bare string.

### `parent:separator()` → separator

A line across the page.

### `parent:list(opts)` → list

A list of rows, one of which the player can select. `opts.items` — the rows: strings, or
`{ text = ..., sub = ... }` for a row with a smaller second line. `opts.value` — the selected row, from 1;
none by default. `opts.height` — in pixels, 160 by default.

Every constructor also takes `label`, `tooltip`, `enabled = false` (shown, but takes no input) and
`visible = false` (takes no room).

### `control:get()` → value

The control's current value: `true`/`false` for a toggle, a number for a slider or a number, a packed colour for a colour.
Cheap enough for every frame, and available before the game has loaded. A handle that was refused, or
whose script has been unloaded, answers with its initial value.

### `control:set(value)` → control

Sets the value from your script. Clamped and rounded like the initial value; nothing happens when it is
the same; **never** calls `on_change`. Ignored while the player is dragging that control — the player
wins.

### `control:on_change(fn)` → control

`fn(value, committed)` whenever the player changes the control — `value` as `:get()` returns it,
`committed` true once the change is final (always, except while a slider or a colour is still being
dragged). Runs in the same overlay frame, before `on_frame`, and only once the game has loaded; several
changes before it can run come as one, with the last value. A registration: body or `tw.on_ready` only.

### `control:enable(on)` → control

Switches the control (or a whole group) on, or off with `false`: a switched-off control shows its value
and takes no input.

### `control:show(on)` → control

Shows the control (or a whole group), or hides it with `false`: a hidden one takes no room.

### `control:label(text)` → control

Changes the label - a control's, a group's title, a paragraph's text.

### `control:tooltip(text)` → control

Changes the tooltip shown when the pointer rests on the row; `nil` or `""` for none.

### `choice:get()` → `{ text, index }`

The selected option, as `{ text = "Right", index = 2 }`, indices from 1. One table per option, the same
table on every call — compare `.text` or `.index`, and do not change it.

### `choice:set(option)` → choice

Selects an option by its text or its number. One that is not there leaves the choice as it was, with a
warning in the Scripts tab.

### `choice:options(labels)` → choice

Replaces the options. The selection keeps its number, clamped into the new count; option tables you
held from before are no longer the choice's.

### `list:get()` → number *or* `nil`

The selected row's number, from 1, or `nil` when no row is selected.

### `list:set(row)` → list

Selects a row by its number, or none with `nil`.

### `list:items(rows)` → list

Replaces the rows - strings, or `{ text = ..., sub = ... }`. A selection past the new end is dropped.

### `button:on_click(fn)` → button

`fn()` on every click, in the same overlay frame. A registration, like `on_change`.

### `paragraph:set(text)` → paragraph

Replaces the paragraph's text. Setting the same text every frame costs a comparison.

---

## Storage

A script's own files, in `engine\TweakerStuff\ScriptData\<script file without .lua>\` (API 3). Where,
which names, how much, and when a write reaches the disk: [Saving data](storage.md).

Every function returns `nil` and a one-line reason when it fails — a missing file is the usual first-run
case, not an error. A `name` is letters, digits, `_`, `.` and `-`, up to 64, not starting with a dot; one
that is not a string is a Lua error at your line.

### `tw.storage.read_text(name)` → string *or* `nil`, reason

The file's contents, byte for byte. The first read of a file on disk reads it; after that it comes from
memory.

### `tw.storage.write_text(name, text)` → `true` *or* `nil`, reason

Replaces the file's contents. Returns at once: the plugin writes it to disk within a tenth of a second,
through a temporary file. Up to 1 MiB a file, 64 files and 8 MiB a script.

### `tw.storage.read_json(name)` → value *or* `nil`, reason

The file as Lua values: objects become tables with string keys, arrays sequences from 1, `null` a missing
key. A file that is not JSON is `nil` and why.

### `tw.storage.write_json(name, value)` → `true` *or* `nil`, reason

Writes a table as indented JSON, keys sorted. Refuses, with the reason, what JSON cannot hold: NaN and
infinities, mixed or non-sequential keys, functions, a table inside itself, nesting deeper than 64.

### `tw.storage.exists(name)` → boolean

Whether the file is there - on disk, or written and not yet saved.

### `tw.storage.remove(name)` → `true` *or* `nil`, reason

Deletes the file.

### `tw.storage.list()` → table of strings

The names of the script's files, sorted.

---

## Direct3D 9

See [Direct3D 9 scripting](direct3d.md) for callback selection and worked examples.

### `tw.dx`

Available to approved scripts with `@api 6` or later and `@requires direct3d`.
The device pointer is borrowed for one callback. Copy any values you need
later and keep the pointer within the callback.

### `tw.dx.on_frame(fn)`

Registers `fn(device, state)` for the main gameplay render pass. It runs
after the world and before the stock HUD. Register during script load or
in `tw.on_ready`. The plugin skips frames while the device is unavailable.
Use `tw.on_frame` for ImGui HUD drawing.

`device` is a typed Win32 `IDirect3DDevice9*`. The exposed COM methods are
`device.lpVtbl.GetViewport(device, viewport)`,
`GetRenderState(device, state, value)`,
`GetSamplerState(device, sampler, state, value)` and
`DrawPrimitiveUP(device, primitive, count, vertices, stride)`.
They return a signed HRESULT. Direct COM drawing leaves its side effects
to the caller. The scoped draw below preserves stream 0.
API 9 also describes `device.lpVtbl.GetTransform(device, kind, matrix)`
for copying the current world, view or projection matrix.

### `tw.dx.object3d_ch(group, name_or_index)` → Object3DChannel

API 7. Addresses a concrete Quest3D **3D Object** by group and channel name
or by the zero-based index of the channel within that group. Use an index
when names repeat. A subscription waits for its group to load and
reattaches when that group is recreated.
API 8 also accepts concrete **ImportObject** channels whose surfaces draw
through the same geometry renderer.

### `object:on_draw(fn)`

Registers `fn(device, state)` during script load or in `tw.on_ready`.
The callback runs at the first call to the supported geometry renderer in each execution
of the object. Its settings apply to that object's geometry drawn through
`ObjectData::StreamVertexData`, including subclasses that call the same
method. The renderer can still cull geometry after the callback. A separate
pass such as a reflection or a preview can invoke the same object again.

Object StateStack accepts `FILLMODE` (solid or wireframe) and pixel
sampler `MINFILTER`, `MAGFILTER`, and `MAXANISOTROPY`. API 8 adds
`MIPFILTER` for point or linear mip filtering, or 0 to disable mip filtering.
API 10 adds object overrides for `ALPHABLENDENABLE`, `SRCBLEND`,
`DESTBLEND`, `BLENDOP`, `ZWRITEENABLE` and `ZENABLE`. Declare
`@api 10` to use these states in an object callback.

The StateStack validates each request and applies it before the game's draw after the callback returns
successfully. COM getters inside the callback read the current device state,
so queued settings become visible to the game's draw later. With several
subscribers, the last successful request for each state wins in script
run order. An error drops that handler's requests. The game gets its
previous values back after each draw. If the device rejects a queued
change, the plugin restores any earlier changes and draws with the game's state.

For translucent material on a stock object, bind a pixel shader that
writes an alpha value and enable blending around the object draw. To
keep the game's depth test and draw order, leave `ZENABLE` unchanged.
Set `ZWRITEENABLE` to 0 if the transparent surface should leave the
depth buffer as it was. Layers still blend in the order Quest3D draws them.

An object callback has a borrowed device pointer for queries.
`state:diffuse()` and `state:draw_primitive_up(...)` are frame operations.
The game's original draw proceeds regardless of the Lua return value.

### `object:on_geometry(fn)`

API 10. Registers `fn(device, state)` at script load or in `tw.on_ready`.
The callback runs for each supported geometry stream inside the object.
Quest3D has set up the material and texture stages by this point.
It can still cull the geometry, and it sets the FVF and vertex streams
inside the geometry renderer.

An `on_draw` callback still runs once per object execution. Its queued
settings are the defaults for all the geometry in that execution.
Successful `on_geometry` requests override those defaults for their
own geometry, in script run order. Both scopes restore the original
device settings at the end of each draw. The script timing badge
includes both callbacks.

### `object:on_postprocess(fn)`

API 10. Registers `fn(state)` at script load or in `tw.on_ready`.
The callback runs for successful indexed triangle draws of this object in
supported main-world branches for traffic, road, lane lines, shoulders,
the player model and puzzle tiles.

| Source | Late point | Notes |
|---|---|---|
| Traffic `RenderCommon #4339` | exit of `Render_IndustrialTunnel #523 Do_RenderRoad` | Main traffic only. Mesh capture supports `#4339 / #4368` in overlay and replace modes. |
| Road `Render_IndustrialTunnel #7477 ZZRoadSurfaceWhite` | exit of `#523 Do_RenderRoad` | All three `Tune_Wall` LODs through `#144 Do_RenderRoadSurface`; overlay only. |
| Lane lines `#1240 / #7486 / #1191 / #1353 / #1036` | exit of `#1027 Do_LaneLines` | Includes the optional four-lane branch; the effect runs beside the stock lane draws. |
| Shoulder lines `#5713 / #6423` | exit of `#967 Do_ShoulderLines` | The effect runs beside the stock shoulder draws; Normal and Minimalist order them differently around the road. |
| Player car main model: every `PlayerCarType` branch (`Rocket2`, `Skinny`, `Beatmobile`, `Ovol`, `Sword`, `Rocket`, `DragWarp`, `Sword2`, `Sword3`, `Ovol2`, `Boomer`, `Vegas`, `Boomer2`, `RocketPro`, `EraserElite`) and Portal Mode | exit of `RenderCommon #1 Do_RenderPlayer` | Main player branch only. Overlay capture accepts compatible `3D ObjectData` draws selected by the script. The callback also covers transparent hull panels and in-branch `Tune_Thruster` draws on supported branches. |
| Puzzle tile grid and transition blocks (`RenderCommon #3573 / #3692 / #3970 / #4141`, `#2608`) | exit of `Render_IndustrialTunnel #1920 Do_RenderPuzzleBlocks` | Both presets, main world only; the Normal bloom pre-pass is excluded. Overlay only. |

Road reflections and other secondary passes are skipped for the traffic route.
At the shared road exit, road effects run before deferred traffic so
translucent block draws blend with the finished road color.
The host skips a queued callback if the color target, depth surface or
viewport changed. Up to 256 source draws per frame share one queue budget
across all routes. Set the base material in `on_draw` or `on_geometry`.

Inside this callback, `state:geometry()` identifies the original geometry
(the selected `Tune_Wall` LOD, tile batch, or `3D ObjectData`). Use
`state:shader_pair` with `transforms` to bind the captured matrices, then
`state:draw_effect` to draw your own geometry. A matching `capture_mesh`
request from `on_geometry` lets you read the mesh's World matrix and replay
the indexed draw. All routes can pass per-draw Lua values through
`set_postprocess_data` and `postprocess_data`. See [the capture table](#statecapture_meshmode--hresult)
for the supported game meshes.

### `state:render_pass()` → string or nil

API 10, inside `object:on_geometry`. Returns `"main"`, `"radial"`,
`"reflection"`, or `"bloom"` for known game passes. Returns
`"unknown"` when the call falls outside a recognized pass.
Use it to select a pass even when several passes draw the same geometry
into the same render target. Returns nil outside the owning geometry callback.
The road, lane, shoulder and puzzle routes do not change the global
classification: their `on_geometry` calls still report `"unknown"`, and every
main player model keeps `"main"`. Inside `on_postprocess`, every route reports
the source draw's `"unknown"` label.

### `state:geometry()` → string, integer or nil

API 10, inside `object:on_geometry` or `object:on_postprocess`. Returns the geometry channel's
group file name and its zero-based channel index. Surfaces which share a
geometry channel report the same pair. Returns nil when the geometry
has no resolved group slot or outside the owning callback.

### `state:texture_stage(stage)` → table or nil

API 10, inside `object:on_geometry`. Reads the current fixed-function
texture stage before this draw's queued overrides are applied.
`stage` is an integer from 0 to 7. The result contains numeric
`color_op`, `color_arg1`, `color_arg2`, `alpha_op` and boolean
`texture_bound`. A disabled stage can still have a texture bound.
Returns nil if the state cannot be read or the callback has ended.

### `tw.dx.create_render_target(options)` → RenderTarget or nil, reason

API 10. Declares a script-owned, sampleable 2D color target. Use
`{width = 320, height = 180}` for absolute pixels or `{scale = 50}` for a
percentage from 1 to 100 of the current render target's dimensions. Dimensions
are checked against device caps and capped at 8192 per axis. `format` is
`"rgba8"` by default, or `"rgbx8"` for a target without stored alpha.
Each target has one mip level and one sample per pixel.

Declare targets outside render callbacks. The first successful `with_target`
allocates the GPU resource. A size change or a device Reset can require fresh
allocation. In each case the script must initialize its contents before sampling.
The host allows four live handles and 64 MiB of color pixels per script, with 32
handles and 128 MiB of pixels shared by all scripts. A handle limit returns a
reason at declaration. A device, format or memory failure returns an HRESULT
from `with_target`.

### `target:release()`

API 10. Releases the underlying allocation and invalidates the handle.
Returns true on success and false if already released or called in a render
callback. Script disable, reload, and unload release all of the script's targets.

### `state:target_info()` → table or nil, HRESULT

API 10, inside `tw.dx.on_frame`. Reads the active color target, including
inside `with_target`. Returns `width`, `height`, numeric D3D9
`format`, `multisample_type`, `multisample_quality`, `samples` and boolean
`depth`. `samples` is 1 without MSAA and nil for a nonmaskable MSAA mode
whose sample count D3D9 cannot report here.

### `state:with_target(target, fn, depth)` → HRESULT

API 10, inside `tw.dx.on_frame`. Binds the script's target, gives it a
viewport covering the texture, and calls `fn(state)`. An omitted `depth` or
`"none"` detaches depth for the pass. `"scene"` shares the current depth surface
for testing. The host checks its size, format and sample compatibility with the
target, disables depth and stencil writes, and rejects attempts to enable them
inside the pass. Color, depth, extra render targets, viewport, and state/binding
changes made through `state` are restored on exit.

Returns zero when the pass was entered successfully. A failed setup restores
the previous bindings and returns a failing HRESULT without calling `fn`.
Lua errors propagate after restoration. Target scopes cannot nest. A target
that is still bound to a sampler must be unbound before entering its scope.

### `state:clear_target(color)` → HRESULT

API 10, inside `with_target`. Clears just the color of the script's current
target to a packed `0xAARRGGBB` value. The game's target and depth are never
cleared by this method.

### `state:bind_texture(sampler, target)` → HRESULT

API 10, inside `tw.dx.on_frame`. Binds a script-owned target already allocated
by `with_target` to pixel sampler 0–15. Pass nil to unbind. Sampling the target
currently being written is rejected. Settings such as minification and addressing
can be selected with `sampler_state`. The binding is restored when the scope ends.

### `state:draw_fullscreen()` → HRESULT

API 10, inside `tw.dx.on_frame`. Draws a quad over the current viewport with
UVs from 0 to 1. Uses the pixel shader selected by `state:shader` in the current
scope, or a fixed-function copy from sampler 0. Depth, stencil, alpha testing,
scissor, fog and culling are disabled for the quad. Blend and sampler settings
come from the current scope. The helper restores its vertex input and other
temporary state before returning.

### `state:capture_mask(target, depth)` → HRESULT

API 10. From `object:on_geometry` in the recognized `main` pass or main
traffic branch, queues a white silhouette of the game's indexed triangle
draw into the script's target. The traffic branch still reports `"unknown"`
from `render_pass()`. The game can draw the same mesh for a block and its
road reflection. Select the block's object channel when subscribing. Capture
is rejected in the road reflection branch and in other unrecognized passes.
The target must match the full size of the active game target, for example
`tw.dx.create_render_target { scale = 100 }`. The game draws first, then the
mask uses the same buffers and draw arguments while they are still bound. This
supports fixed-function `XYZ` geometry without alpha testing. A successful Lua
callback can request up to four distinct masks together with other callbacks
on the same geometry. Drawing is skipped if the game culls it.

The default `"scene"` depth tests against compatible game depth at the time of
the draw and leaves it read-only. `"none"` records the projected silhouette
without testing depth. Any attached scene depth must still be compatible with
the mask target, because both modes keep that surface bound. The mask is cleared
for its first capture each engine frame. Additional accepted draws into the same mask accumulate. The call
returns zero when queued. Use `state:mask_info` for the result of the capture.

### `state:mask_info(target)` → table or nil, HRESULT

API 10, inside `tw.dx.on_frame` before opening a `with_target` pass. Returns
`width`, `height`, and `draws` for a mask captured this frame whose dimensions
match the output. Returns `nil, 1` if no draw was captured this frame, or
`nil` and a failing HRESULT if the capture or output validation failed. A
regular `with_target` write to the same texture invalidates the mask status.
Use the target as a texture after a successful result. Its UVs follow the full
render target, including when the game draws in an offset viewport.

```lua
local dx = tw.dx
local c = dx.constants
dx.object3d_ch("RenderCommon", 3573):on_draw(function(device, state)
    state:render_state(c.FILLMODE, c.FILL_WIREFRAME)
end)
```

### `tw.dx.structs`

FFI constructors for the views and vertex data used by this API.

### `tw.dx.structs.viewport()`

Returns a `D3DVIEWPORT9[1]`. Read its fields from index 0 after a
successful `GetViewport`.

### `tw.dx.structs.dword()`

Returns a `uint32_t[1]` output buffer for `GetRenderState` and
`GetSamplerState`. Read the result at index 0.

### `tw.dx.structs.vertices(count)`

Creates a zero-initialized array with `count` pretransformed vertices.
The indices start at zero. Each vertex has `x`, `y`, `z`, `rhw`
and `color` fields. The color uses D3D9 ARGB byte order.

### `tw.dx.structs.matrix()`

API 9. Creates a `D3DMATRIX[1]` output buffer for `GetTransform`.
After a successful call, read `matrix[0].m[row][column]` with zero-based
indices.

### `tw.dx.structs.effect_vertices(count)`

API 10. Creates a zero-initialized array with up to 3072 object-space vertices
for `state:draw_effect`. Indices start at zero. Each vertex has the fields
`x`, `y`, `z`, `nx`, `ny`, `nz`, `u` and `v`, corresponding to
`POSITION0`, `NORMAL0` and `TEXCOORD0`.

### `state:render_state(state, value)` / `state:sampler_state(sampler, state, value)`

Temporarily changes one render state or a sampler state on pixel sampler
0–15. In `tw.dx.on_frame` the change takes effect immediately and the
StateStack restores saved values before the next callback, including on
a Lua error. In `object:on_draw` success means the request was queued for
the object's draw. These methods return a signed HRESULT and return a
negative value after the StateStack has expired.

With API 10, object `render_state` accepts 0 or 1 for the blend and
depth-write switches, and `ZB_FALSE` or `ZB_TRUE` for `ZENABLE`.
`SRCBLEND` and `DESTBLEND` accept the listed blend factors, with
`BLEND_SRCALPHASAT` available for the source only. Non-additive blend
operations require device support. Unsupported object selectors return
`E_NOTIMPL`, and invalid values return `E_INVALIDARG`.

### `state:max_anisotropy()`

API 8. Returns the device's maximum anisotropy for 2D texture minification.
Returns 1 if anisotropic minification is unavailable, or 0 if the StateStack
has expired. Use it to cap a value for `MAXANISOTROPY`.

### `state:diffuse()`

Temporarily switches to fixed-function rendering for pretransformed
diffuse vertices. It saves the shader bindings, vertex declaration and
touched texture-stage state. Returns 0 on success.

### `tw.dx.compile_shader(source, options)` → ShaderJob or nil, reason
### `tw.dx.compile_shader_file(name, options)` → ShaderJob or nil, reason

API 9. Starts background HLSL compilation with entry point `main`.
Set `options.profile` to `"ps_3_0"`, `"vs_3_0"`, or `"ps_2_0"`.
Source is limited to 1 MiB. Keep shader definitions in a single source
file or string. Lua shaders have no `#include` resolver. Each script can
retain eight jobs, including ready jobs.

The file form accepts a name in this script's `tw.storage` folder. A
cached value is copied when the job is submitted, including writes that
are still pending. For an uncached file, the snapshot starts when the worker
opens it. An edit made externally before that open can be picked up. A
script's `tw.storage` write or removal before the read completes fails
the request. Submit the source string to compile bytes you already hold.
A submission can fail immediately if the inputs or job limits prevent
queueing it. Active compilation has a separate shared limit. Cancel
obsolete jobs when recompiling.

### `job:poll()` → status, diagnostics

API 9. Checks the job without waiting. Status is `"pending"`, `"ready"`,
`"failed"` or `"cancelled"`. Diagnostics are a string if the compiler
reported an error or warning, or `nil`. `"ready"` means bytecode is
available. Pass the same job to `state:shader(job)` to use it.

### `job:cancel()` → boolean

API 9. Discards an in-flight job or a compiled shader. Returns true if
the job was still held. An active compiler call can finish in the
background and keeps occupying a compiler slot until it exits. Keep the
job handle while using it. The plugin releases jobs whose handles are
collected and clears a script's outstanding jobs when it unloads.

### `state:shader(job)` → HRESULT

API 9. Binds the job's pixel or vertex shader for the current callback or
object draw. The first call for each device creates the actual D3D9 shader
on the render thread. A negative HRESULT means the shader is unavailable
or the device rejected it. In `object:on_draw`, success queues the
shader change to apply after the callback returns successfully.
That draw holds its own shader reference until it finishes, even if the
job is cancelled after queuing the binding.

Match the shader inputs to the game's geometry and the other shader stage.
On the hardware pipeline, pair `ps_3_0` with `vs_3_0` and matching
semantics. A `ps_2_0` shader can be used to try a pixel effect with the
game's fixed-function vertex processing.

### `state:shader_constants(stage, first, values)` → HRESULT

API 9. Temporarily writes one or more successive float4 registers to
`"vertex"` or `"pixel"`, starting at register `first` (0 for `c0`).
Pass a flat Lua array of four finite numbers per register. The script
assigns register numbers in its HLSL. StateStack restores saved registers
and shader bindings after the callback or the object's draw.
Available registers depend on device caps. A request outside that range
returns a negative HRESULT. An object callback's constants apply to the
stage for which that callback also queues a shader. The last successful
subscriber for each stage supplies both its binding and its constants.

### `state:shader_pair(vertex, pixel, options)` → HRESULT

API 10. Inside `object:on_geometry`, queues a `vs_3_0` and a `ps_3_0`
ShaderJob as a single replacement for an indexed triangle draw. The host
checks the actual FVF at the draw and supports `XYZ | NORMAL`, with optional
additional FVF fields. The shader must declare matching inputs and compatible
vertex-to-pixel semantics. The last successful pair request for this geometry
supplies both shaders. A Lua error discards that callback's request.

Optional `options.vertex` and `options.pixel` each accept a block
`{first = register, values = {…}}` containing consecutive float4 registers.
`options.transforms` is the first of twelve vertex registers for the live
`WORLD`, `VIEW`, and `PROJECTION` matrices, in that order. Each matrix occupies
four registers in row-major order. Declare `row_major float4x4` in HLSL and
multiply a row vector by the matrices in order. The transform register block
cannot overlap `options.vertex`.

Returns zero when both jobs and constant ranges are ready to queue. A job that
is unavailable or has the wrong profile returns a failing HRESULT before any
new pair is queued. If the device cannot read the inputs or apply the pair at
draw time, it draws with the previous shaders and constants. It restores
shader bindings and changed registers after submission.

In `object:on_postprocess`, the pair and constants apply to subsequent
`state:draw_effect` calls inside this callback. The transform block uses
the matrices captured from the originating draw. The callback can choose
a different valid pair for another effect draw.

### `state:draw_effect(vertices)` → HRESULT

API 10, inside `object:on_postprocess`. Draws the whole
`tw.dx.structs.effect_vertices` array as a non-empty triangle list.
Select a shader pair first. The call submits immediately with depth testing
and read-only depth, then restores the device state. It defaults to
straight alpha blending, no culling and RGB writes. Use `state:render_state`
to change the blend factors, blend operation, blend enable or culling for
the effect. Other state changes are refused in this callback.

### `state:set_postprocess_data(value)` → HRESULT

API 10, inside `object:on_geometry`. Stores a Lua value for that script's
`on_postprocess` callbacks on the same object. Read transient graph values
here and attach the values you need later. Each accepted source draw
receives the value, including when one geometry callback submits multiple
draws. The value is retained by reference until the queue is processed or
cleared. Changes to a table are visible when the late callback reads it.
Pass `nil` to clear the value. Supports data without a mesh capture request.

### `state:postprocess_data()` → value or nil

API 10, inside `object:on_postprocess`. Gets the value the current script
attached to this source draw. Returns `nil` when no value is available.

### `state:capture_mesh(mode)` → HRESULT

API 10, inside `object:on_geometry`, with an `on_postprocess` callback
registered by the same script on that object. Request `"overlay"` (the
default) to retain the source mesh for additional draws. Request
`"replace"` to move the source draw to the late phase. Both modes reuse
the source vertex and index buffers. The host checks the expected vertex
layout, 16-bit indices and the bounds of non-dynamic D3D9 buffers.

| Source draws | Layout | Capture modes |
|---|---|---|
| Main traffic `RenderCommon #4339 / #4368` | `XYZ + NORMAL + TEX1` (32 bytes) | `"overlay"`, `"replace"` |
| Main player model, ordinary `3D ObjectData` | `XYZ + NORMAL + TEX1` (32 bytes) or `XYZ + NORMAL + TEX3` (48 bytes) | `"overlay"` |

Subscribe to the objects you want to capture. Player-model capture uses
the exact channel class and the buffers bound for that draw. Procedural
subclasses such as `Tune_Thruster` can rewrite their buffers during the
frame, so they are excluded. This includes the procedural Beatmobile
hull. The independent exhaust, reflections, radial blur and menu preview
are outside the player route. Custom geometry and per-draw Lua data are
available on the other postprocess routes.

`S_OK` accepts the request for the upcoming draw. The host checks the
actual buffers, compatible scene targets and queue space at submission.
An unsupported request leaves the original draw in place and retains no
mesh for that script. `mesh_deferred()` stays false.
`"replace"` keeps the stock draw when the capture fails, the preceding
frame missed the late phase, or a script requested draw state or a mask
on the original draw. If multiple scripts request replacement, the
first eligible script in run order owns it. If the late phase is lost
after a replacement has already been accepted, the object may be absent
for that frame. The host logs the missed draw and resumes stock rendering
until the route reaches a valid late phase again.

### `state:captured_world(out)` → matrix or nil, HRESULT

API 10, inside `object:on_postprocess`, after a successful mesh capture
for this script. Returns 16 numbers in row-major order (`_11` through
`_44`), copied from the World matrix at the source indexed draw. Pass an
optional `number[]` to reuse it. The method writes positions 1 through
16 and returns that same table with `S_OK`. The values remain usable
after the callback, including on later frames.

Returns `nil, D3DERR_NOTAVAILABLE` if this script has no captured mesh for
the draw. A stale state or the wrong callback returns `nil, E_HANDLE`.
For a delayed replay, pass a saved World to your vertex shader through
`shader_pair` constants and use the fresh mesh, View and Projection from
the current draw.

### `state:mesh_deferred()` → boolean

API 10, inside `object:on_postprocess`. Returns `true` when the game draw
was deferred for this script. In a replacement-only material, branch on
this result before calling `state:draw_captured()` so that a stock fallback
does not get a second surface drawn over it.

### `state:draw_captured()` → HRESULT

API 10, inside `object:on_postprocess`. Select a shader pair first. Replays
the captured indexed mesh, with the depth, blend and state restoration
rules of `state:draw_effect`. Use `shader_pair`'s `transforms` option to
bind the original world, view and projection matrices. Returns
`D3DERR_NOTAVAILABLE` if this script did not obtain a mesh for this draw.
The host releases the mesh and attached data when the queue is consumed
or invalidated, including on device Reset. `captured_world()` returns a
copy of the matrix that can be saved independently of the mesh.

### `tw.dx.prepare_captured_batch(count, layout, values)` → CapturedBatch

API 11. Packs constants for 1 to 64 repeats of a captured mesh. Supply
`layout.vertex`, `layout.pixel`, or both. Each stage specifies its first
register and the number of consecutive float4 registers, for example
`{ first = 12, registers = 1 }`. Put the vertex values first and then
the pixel values for each instance in one flat table. The function copies
the required values in order. You can reuse the resulting script-owned
batch across callbacks and frames. It holds constants and layout only.

### `state:draw_captured_batch(batch)` → HRESULT, submitted

API 11, inside `object:on_postprocess`. Select a shader pair and pass
a batch made by `tw.dx.prepare_captured_batch()`. Requires a successful
`capture_mesh("overlay")` by this script and a source draw still owned
by the game. Batch registers must fit the device limits and stay clear
of constants supplied by the shader pair, including its transform range.

The host binds the mesh, shaders, and draw state once. Each instance sets
its constants and submits an indexed draw in the order supplied. The host
restores the original device state when the call ends. On error, `submitted`
is the number of successfully submitted instances. A partial batch can
already be visible when the call returns a negative HRESULT.

### `tw.dx.copy_mesh(group, name_or_index)` → Mesh or nil, HRESULT

API 11. Copies CPU-side geometry from a loaded `3D ObjectData` channel.
Pass the geometry channel returned by `state:geometry()` or obtained from
the graph.
Use the numeric channel index when names repeat. Call this from an
approved Direct3D script on demand while the group is loaded. It keeps
positions, normals, UV0 and 16-bit triangle indices. If the source has
no UV set, UV0 is zero. It copies geometry only. Set up shaders and
materials separately.

Each mesh supports up to 8192 vertices and 16 384 triangles. A script can
hold 32 meshes, with 64 slots shared among scripts. A missing channel or
unloaded group returns `nil, E_HANDLE`. An unsupported channel or format
returns `nil, D3DERR_NOTAVAILABLE`.

### `tw.dx.bake_mesh(parts, root)` → Mesh or nil, HRESULT

API 11. Combines 1 to 24 parts supplied as `{ mesh = mesh, world = matrix }`.
Each matrix is a flat 16-number, row-major affine transform into the same
coordinate space. `root` is a one-based index into `parts`, with a default
of 1. The result uses the root part's local space. The plugin transforms
positions and normals, rebases indices, and keeps each vertex's original
part-local position as a shader attribute. The result owns a separate
copy. The input handles can be released immediately after this call.

### `mesh:info()` → table or nil

API 11. Returns `{ vertices = integer, triangles = integer }` for a live
mesh, or nil after release.

### `mesh:release()` → boolean

API 11. Frees this script's mesh. The first call returns true and subsequent
calls return false. Unloading the script releases its remaining meshes.

### `state:draw_mesh(mesh)` → HRESULT

API 11, inside `object:on_postprocess`. Select a shader pair with
`state:shader_pair()` first. This submits the mesh as an indexed triangle
list at the callback's existing destination with read-only scene depth by
default. As with other postprocess draws, the optional `transforms` range
receives the triggering draw's World, View and Projection. For a baked
mesh, select the callback of the root part or supply your own transforms.

Vertex shader inputs are `POSITION0` (`float3`), `NORMAL0` (`float3`),
`TEXCOORD0` (`float2` UV0) and `TEXCOORD1` (`float3` original part-local
position). The first draw uploads the GPU buffers. Device Reset frees the
GPU buffers and the next draw recreates them from the owned CPU copy.

### `tw.dx.prepare_instances(count, layout, values)` → InstanceBatch

API 11. Packs 1 to 256 copies for one hardware-instanced draw. `layout`
maps vertex shader `TEXCOORD` indices 3 through 7 to widths of 1 through
4 floats. For example `{ [3] = 3, [5] = 4 }` packs a `float3 TEXCOORD3`
and a `float4 TEXCOORD5` in each instance row. Supply one flat table with
exactly `count` rows. Within each row, put fields in ascending semantic
order. Skipped semantics take no space. Every value must be finite and
fit in a float32. The function copies the data. A script can reuse its
batch across draws and frames while keeping a reference to the handle.

### `state:draw_captured_instanced(batch)` → HRESULT

API 11, inside `object:on_postprocess`. Select a shader pair and pass
an `InstanceBatch`. Requires a successful `capture_mesh("overlay")`
requested by this script for the current source draw. The stock draw must
remain owned by the game. The captured mesh supplies `POSITION0`,
`NORMAL0` and `TEXCOORD0` (UV0). Instance values arrive at the vertex
shader inputs specified by the batch layout.

### `state:draw_mesh_instanced(mesh, batch)` → HRESULT

API 11, inside `object:on_postprocess`. Draws a script-owned `Mesh` and
an `InstanceBatch` after selecting a shader pair. The mesh supplies the
same vertex inputs as `draw_mesh`, including original part-local position
in `TEXCOORD1`. Use the callback of your root part for automatic scene
transforms, or supply your own transforms in the shader pair.

Each instanced call submits one indexed draw using the active `vs_3_0`
and `ps_3_0` pair. The device needs hardware vertex processing and two
vertex streams that support the declared stride. Unsupported device or
capture configurations return `D3DERR_NOTAVAILABLE`. Both methods restore
the original declaration, stream bindings and frequencies along with the
draw state. For a captured-mesh fallback, select a compatible shader pair
and call `draw_captured_batch` with its corresponding register layout.

### `state:draw_primitive_up(primitive, count, vertices)`

Draws a triangle list or strip from a `tw.dx.structs.vertices` array
after `state:diffuse()`. `count` is the number of primitives. Returns a
signed HRESULT and restores stream 0.

Every StateStack is valid only for the owning callback. After that scope
ends, methods with HRESULT results return a negative value.
`state:max_anisotropy()` returns 0.

### `tw.dx.constants`

Numeric values for the Direct3D operations exposed in this release.

### `tw.dx.constants.ZENABLE` / `tw.dx.constants.ZWRITEENABLE` / `tw.dx.constants.STENCILENABLE`
### `tw.dx.constants.ALPHABLENDENABLE` / `tw.dx.constants.ALPHATESTENABLE` / `tw.dx.constants.FOGENABLE`
### `tw.dx.constants.SCISSORTESTENABLE` / `tw.dx.constants.MULTISAMPLEANTIALIAS`

Render state selectors. Use 0 and 1 for the corresponding off and on
values. Multisample antialiasing needs a multisampled render target.

### `tw.dx.constants.ZB_FALSE` / `tw.dx.constants.ZB_TRUE`

API 10. Off and on values for `ZENABLE`.

### `tw.dx.constants.SRCBLEND` / `tw.dx.constants.DESTBLEND` / `tw.dx.constants.BLENDOP`

API 10. Select the source factor, destination factor and operation used
when `ALPHABLENDENABLE` is set.

### `tw.dx.constants.BLEND_ZERO` / `tw.dx.constants.BLEND_ONE` / `tw.dx.constants.BLEND_SRCCOLOR` / `tw.dx.constants.BLEND_INVSRCCOLOR`
### `tw.dx.constants.BLEND_SRCALPHA` / `tw.dx.constants.BLEND_INVSRCALPHA` / `tw.dx.constants.BLEND_DESTALPHA` / `tw.dx.constants.BLEND_INVDESTALPHA`
### `tw.dx.constants.BLEND_DESTCOLOR` / `tw.dx.constants.BLEND_INVDESTCOLOR` / `tw.dx.constants.BLEND_SRCALPHASAT`

API 10. Blend factors. Use `BLEND_SRCALPHA` with `BLEND_INVSRCALPHA`
for standard alpha blending. Use `BLEND_SRCALPHASAT` only with `SRCBLEND`.

### `tw.dx.constants.BLENDOP_ADD` / `tw.dx.constants.BLENDOP_SUBTRACT` / `tw.dx.constants.BLENDOP_REVSUBTRACT` / `tw.dx.constants.BLENDOP_MIN` / `tw.dx.constants.BLENDOP_MAX`

API 10. Operations that combine the source and destination colors.
Operations other than `BLENDOP_ADD` depend on the device.

### `tw.dx.constants.TOP_DISABLE` / `tw.dx.constants.TOP_MODULATE` / `tw.dx.constants.TOP_MODULATE2X` / `tw.dx.constants.TOP_SUBTRACT`
### `tw.dx.constants.TA_DIFFUSE` / `tw.dx.constants.TA_TEXTURE`

API 10. Fixed-function texture-stage operations and arguments used
when examining `state:texture_stage(stage)`.

### `tw.dx.constants.CULLMODE` / `tw.dx.constants.FILLMODE` / `tw.dx.constants.COLORWRITEENABLE`
### `tw.dx.constants.CULL_NONE` / `tw.dx.constants.FILL_SOLID` / `tw.dx.constants.FILL_WIREFRAME` / `tw.dx.constants.COLORWRITE_RGBA`

Render state selectors and their matching values for drawing without
culling, filling solid or wireframe triangles, and writing all RGBA channels.
The wireframe constant was added in API 7.

### `tw.dx.constants.CULL_CW` / `tw.dx.constants.CULL_CCW`

API 10. Culls clockwise or counterclockwise triangles when setting
`CULLMODE` for `state:draw_effect`.

### `tw.dx.constants.MAGFILTER` / `tw.dx.constants.MINFILTER` / `tw.dx.constants.MIPFILTER` / `tw.dx.constants.MAXANISOTROPY`
### `tw.dx.constants.FILTER_POINT` / `tw.dx.constants.FILTER_LINEAR` / `tw.dx.constants.FILTER_ANISOTROPIC`

Sampler selectors and values. The supported filter modes and maximum
anisotropy depend on the device. The point filter constant was added in API 7.
`MIPFILTER` was added in API 8. Linear MIN and MAG with point MIP give
bilinear filtering with nearest mip selection, and linear MIP blends the
two nearest mip levels for trilinear filtering on textures with mipmaps.

### `tw.dx.constants.ADDRESSU` / `tw.dx.constants.ADDRESSV` / `tw.dx.constants.ADDRESS_CLAMP` / `tw.dx.constants.FILTER_NONE`

API 10. Sampler selectors and values for clamped texture coordinates
and no mip filtering on a one-level texture.

### `tw.dx.constants.FMT_A8R8G8B8` / `tw.dx.constants.FMT_X8R8G8B8`

API 10. Numeric D3D9 format values for comparing with `state:target_info().format`.

### `tw.dx.constants.TRIANGLELIST` / `tw.dx.constants.TRIANGLESTRIP`

Primitive types for `state:draw_primitive_up`.

### `tw.dx.constants.TRANSFORM_WORLD` / `tw.dx.constants.TRANSFORM_VIEW` / `tw.dx.constants.TRANSFORM_PROJECTION`

API 9. Selects a transform for `GetTransform`. Use these values when
copying fixed-function transforms into vertex shader registers.

## Output and diagnostics

### `tw.notify(message)`

Raises a toast in the overlay's notification strip. For events, not for state — do not call it every
frame. Capped per script: a handful a minute, then one line saying so, and the rest are collected in
the script's messages in the Scripts tab.

### `tw.log(message)`

Writes to the plugin's debug log. **Stripped from release builds**, so it is a development tool only —
and it does not go to the [script log](getting-started.md#the-script-log) either. For a message you need
to see in a normal install, use `tw.warn`.

`print` is an alias for this.

### `tw.warn(message)`
### `tw.error(message)`
### `tw.pending(message)`

Messages for the script's author, filed in the script's row in the Scripts tab and in the
[script log](getting-started.md#the-script-log) — which, unlike `tw.log`, exist in a normal install. All three remember where they were said from (`myhud.lua:88`), and
saying the same thing from the same place again only increases a counter next to it: calling one of
these every frame is one line, not thousands.

| | Scripts tab | Notification strip |
|---|---|---|
| `tw.warn` | yes, with a count | never |
| `tw.error` | yes, with a count | once per message, and only once the game has loaded |
| `tw.pending` | shows the script as **waiting** | never |

`tw.error` reports; it does not raise. Use Lua's own `error()` to stop.

`tw.pending` is a statement about *now*: the script shows as waiting for as long as it keeps saying
it, and stops showing as waiting a couple of seconds after it stops. Say it every frame you are
waiting — "waiting for a run to start" — and the row reads correctly by itself.

> **Changed.** `tw.warn` used to show a toast as well. It no longer does: the notification strip is
> for things the *player* should see, and those are `tw.notify` and `tw.error`.

### `tw.state()` → string

Where the game is, as one of:

| | Meaning |
|---|---|
| `"detached"` | the plugin has not seen the game run a frame yet |
| `"booting"` | the game is starting — its own loader is still in charge |
| `"starting"` | the game has handed over, and is still assembling itself |
| `"ready"` | everything works |
| `"busy"` | was ready, and the game is loading content again — starting a run, for instance |

`"busy"` is not a fault. It happens on every single run, and your callbacks keep running through it.

### `tw.ready()` → boolean

True in `"ready"` and `"busy"`: the graph is up and reading, writing and hooking all work.

You rarely need to call it. Your handlers do not run in any other state, so inside `on_tick`,
`on_post_tick` and `on_frame` it is always true. It is there for `on_state` and `on_group`, which do
run in every state.

### `tw.can_write()` → boolean

An alias for `tw.ready()`, kept for scripts written before it. Writes used to have a gate of their
own; they do not any more, because "has the game finished loading" turned out to be one question with
one answer.

### `tw.engine_ready()` → boolean

Whether the game's channel graph is **reachable** — a weaker thing than `tw.ready()`, and a different
question. It goes true about a second into the process, as soon as the game has run its first frame,
which is long before the game has finished loading.

Use `tw.ready()` to decide whether to act. This is here for diagnostics.

### `tw.groups()` → table of strings

Every channel group currently loaded, as `"<pool name> | <file>"`. The answer to "why will my group
not resolve".

### `tw.api_version` → number

The current version is `11`. API 11 adds batched repeats of captured meshes.
API 10 adds object blend and depth state overrides,
per-geometry callbacks and render pass context.
API 9 adds HLSL jobs and shader bindings. API 8 adds mip filtering,
anisotropy limits and ImportObject draw channels. API 7 adds individual object draw callbacks.
API 6 adds [`tw.dx`](#twdx). API 5 adds approval for scripts
that declare `@requires direct3d`. API 4 added [`tw.hud.polyline`](#twhudpolylinexs-ys-colour-thickness-closed)
and [`tw.hud.gradient_polyline`](#twhudgradient_polylinexs-ys-colours-thickness-closed).
API 3 added [menu tabs](#menu-tabs) and [storage](#storage). A
script can use it to adapt to an older Tweaker. A script built with `twllink` also records the version
it was written against in its header (`-- @api`), and a Tweaker older than that refuses to run it
rather than let it fail on a missing name — see
[Projects § Checks at build time](authoring.md#checks-at-build-time).

---

## Script header annotations

Read from the first comment block **without running the file**. All optional.

```lua
-- @name        Display name (defaults to the file name)
-- @author      Who wrote it
-- @version     Any string
-- @description One line, shown in the Scripts tab
-- @api         The tw.api_version the script needs (written by twllink)
-- @requires    direct3d (only for projects requesting Direct3D approval)
```

Scanning stops at the first line that is neither blank nor a comment. A script whose `@api` is higher
than this Tweaker's `tw.api_version` is not run: its row in the Scripts tab says which version it
needs.

---

## Standard library

The usual Lua 5.1 / LuaJIT library is present, minus what is listed in
[Limits § What is not in the environment](limits.md#what-is-not-in-the-environment). In particular
`string`, `table`, `math` and `os.clock` / `os.time` / `os.date` all work normally.
