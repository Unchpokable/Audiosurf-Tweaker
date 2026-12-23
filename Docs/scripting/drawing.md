# Drawing

[← back to the index](../scripting.md)

For drawing in the game world, changing materials, or rendering under the stock HUD, see
[Direct3D 9 scripting](direct3d.md).

Everything a script draws happens inside `tw.on_frame`, in immediate mode: there are no objects to
create and nothing persists. What you draw this frame is what is on screen this frame.

```lua
tw.on_frame(function()
    tw.hud.text(100, 100, "hello")
end)
```

**Drawing only works from `on_frame`.** A `tw.hud.*` call from a channel hook silently does nothing —
those run inside the game's own logic, where there is no frame open to draw into. It is ignored
rather than raising an error, because an error there would fire from inside the game's graph walk and
disable a script whose only mistake was drawing from the wrong callback.

The pattern is: accumulate in the hook, draw in `on_frame`.

## Coordinates

Pixels, origin top-left, `y` growing downward.

**Never hardcode positions.** The player picked the resolution, not you.

```lua
local w, h = tw.hud.size()                  -- the whole viewport
```

**Where a widget goes: ask what is taken, not where the "free area" is.** Everything already on screen — the
overlay's notification feed, pins, watermark and menu, and the boxes of every script drawn before yours — is a
rectangle, and the API hands you those rectangles ([Sharing the screen](#sharing-the-screen)):

- a widget that can live in a corner — **`tw.hud.place(w, h, corner)`** finds the nearest free spot and takes it;
- a widget with a place of its own — top centre, where the game's score was; above the song title — is positioned
  from the viewport, checked against **`tw.hud.occupied()`**, and held with **`tw.hud.claim`**.

```lua
-- Top centre, from the viewport: the overlay's widgets live in the corners, so this is normally free -
-- but it is checked, not assumed.
local function taken(x0, y0, x1, y1)
    for _, r in ipairs(tw.hud.occupied()) do
        if x0 < r.x1 and r.x0 < x1 and y0 < r.y1 and r.y0 < y1 then
            return r.by
        end
    end
end

local sw = tw.hud.size()
local x0, y0 = (sw - 400) / 2, 8
local x1, y1 = x0 + 400, y0 + 90
if taken(x0, y0, x1, y1) == nil then
    tw.hud.claim(x0, y0, x1, y1)
    -- ... draw the strip
end
```

**`tw.hud.safe()` is the old, coarse answer** — kept, but not for layout. It is the viewport minus one full-width band
as tall as the overlay's top chrome, the notification column included: everything under the feed's height counts as
taken across the whole screen. A widget measured from it lands far down, over the track and the oncoming blocks,
even where nothing is above it. PuzzlePRO HUD's score strip landed there first, and so did the first HUD an AI agent
built from these manuals; `occupied()` and `place()` exist for exactly this. `safe()` still answers "somewhere
nothing of the overlay can ever be", for a debug readout that must not move.

**Text over the game needs something behind it.** The sky behind the HUD can be white, and a skybox pack can make it
anything; white text on it is not text. The game puts a solid bar behind its own score for this reason. A soft
backdrop — full strength behind the content, fading out to the sides — reads as the screen getting darker rather
than as a panel; keep it symmetric, or it changes shape every time the content does.

### Exact widget geometry

For lining up against a specific piece of the overlay:

```lua
local x0, y0, x1, y1 = tw.hud.widget("notefeed")
```

Valid names: `"notefeed"`, `"pins"`, `"watermark"`, `"menu"`. Returns `nil` when that widget is not
on screen — no toast is up, no pins are showing, the menu is closed. An unknown name is an error, so a
typo is loud.

These are **this frame's** rectangles. Scripts draw after the overlay has laid itself out, so you can
sit flush against the toast column, or beside an open menu and follow it while it is dragged.

The notification feed is the one that moves on its own: its rectangle is the toasts showing right now,
and it grows, slides and vanishes with them. A widget that steps aside for it should glide rather than
jump — ease its position towards where it wants to be instead of setting it — or ignore the feed and
accept that it will draw over a toast now and then. `occupied()` and `place()` below see the feed the
same way.

Note the direction of the relationship: scripts draw **last**, so script output goes *on top of*
overlay chrome. The geometry is for lining yourself up, not for the overlay's benefit. Staying tidy
is your script's job.

### Sharing the screen

A player runs your HUD next to somebody else's, and two widgets in the same corner draw over each
other. Three calls (API 2 — put `-- @api 2` in the header, or let `twllink` do it) let a script see
what is already on screen and find room:

```lua
-- Somewhere near the top-right corner that nothing else is using.
local w, h = 260, 64
local x, y = tw.hud.place(w, h, "top_right")
if x then
    tw.hud.rect(x, y, x + w, y + h, tw.alpha(tw.theme("surface"), 0.9), 8)
    tw.hud.text(x + 12, y + 12, "my widget")
end
```

What makes it work is that **everything you draw is measured** — every `tw.hud.*` call is recorded
against your script, with nothing to declare — and that **scripts draw in the run order** the player
set in the Scripts tab ([Getting started](getting-started.md#the-order-scripts-run-in)). A script sees
the overlay's chrome and whatever the scripts above it drew this frame; the scripts below it have not
drawn yet, and it is their turn to make room. If every HUD finds its place with `tw.hud.place`, they
stack up in a corner in the order the player chose, instead of on top of each other.

- **`tw.hud.place(w, h, corner, margin)`** returns the top-left of the free spot nearest to the corner,
  or `nil` when nothing fits, and takes that spot for you. It keeps `margin` (8 by default) from the
  screen edges and from everything taken — your own earlier boxes this frame too, so two widgets placed
  at one corner stack. It ignores the menu: a HUD that jumped every time the player opened it would be
  worse than one the menu covers.
- **`tw.hud.occupied()`** is the raw list, `{ x0, y0, x1, y1, by }` each — `by` is a chrome name
  (`"notefeed"`, `"menu"`, …) or another script's file name. For a layout `place` does not cover: a
  strip along an edge, a widget that docks to whatever is there.
- **`tw.hud.claim(x0, y0, x1, y1)`** takes a box without drawing in it. Without it, a widget that is
  fading out, blinking, or skipped for a frame frees its spot for that frame, and every script below
  jumps into it and back.

All three are about **this frame**: positions are worked out again every frame, so call `place` every
frame rather than once at load. If a script above stops drawing — its run ended, the player turned it
off — yours moves into the space it left. Smooth the move yourself if it matters (`tw.ease`), or have
the script above `claim` its spot.

What none of this sees: the game's own HUD — score, combo, the progress bar. The game draws it itself,
past the overlay, so keep away from it the same way you always have.

## Text

```lua
tw.hud.text(x, y, text, colour, size, font)
```

`colour`, `size` and `font` are optional — omitted, you get opaque white at the overlay's own text
size in its default face. `(x, y)` is the top-left corner of the text.

```lua
local w, h = tw.hud.measure(text, size, font)   -- what it will occupy
local base = tw.hud.font_size()                 -- the overlay's default text height
local faces = tw.hud.fonts()                    -- { "regular", "semibold" }
```

Faces are **weights, not sizes**: `size` and `font` are independent axes, and any face draws crisply
at any size. Use `semibold` for numbers a player reads at a glance and `regular` for labels — that is
what the built-in tracker does.

> **Measure with the face you draw with.** `tw.hud.measure(text, size)` and
> `tw.hud.measure(text, size, "semibold")` give different answers, and using one to position the
> other is a few pixels of drift that looks like nothing in a screenshot and like a misaligned
> column on screen.

`tw.hud.measure` measures with the same engine that draws, so alignment is exact rather than
approximate. This is what makes centring and right-alignment possible at all:

```lua
local function centred(x, width, y, text, colour, size)
    local w = tw.hud.measure(text, size)
    tw.hud.text(x + (width - w) * 0.5, y, text, colour, size)
end
```

Scale your layout off `tw.hud.font_size()` rather than assuming pixel sizes — it follows the
overlay's font, which is not the same on every machine.

## Shapes

```lua
tw.hud.rect(x0, y0, x1, y1, colour, rounding, thickness)
tw.hud.line(x0, y0, x1, y1, colour, thickness)
```

For `rect`, `thickness` of `0` or less (the default) fills it; anything positive strokes an outline of
that width. `rounding` is the corner radius.

A panel with a border is the two together:

```lua
tw.hud.rect(x0, y0, x1, y1, panel_colour, 8)        -- fill
tw.hud.rect(x0, y0, x1, y1, border_colour, 8, 1)    -- outline
```

### Choosing which corners round

`tw.hud.rect` takes an eighth argument selecting which corners the radius applies to:

```lua
local C = tw.hud.corners
tw.hud.rect(x0, y0, mid, y1, colour, 4, 0, C.left)      -- rounded left end, square right
tw.hud.rect(mid, y0, x1, y1, other, 4, 0, C.right)
```

Masks are plain bits and add: `C.top_left + C.bottom_right`. `C.none` really means none.

This exists for bars built out of several abutting rectangles, and it matters more than it sounds.
Round all four corners of each segment and the joins between them show a notch of whatever is
behind; leave them all square and the last segment's corner escapes from under the rounded outline
drawn over it. Both look like rendering glitches and neither is.

### Glow

```lua
tw.hud.glow_rect(x0, y0, x1, y1, colour, rounding, strength)
tw.hud.glow_text(x, y, text, colour, glow, size, font, strength)
```

The overlay's own glow, so a script's highlights look like the overlay's rather than like a script's.
`strength` is `0..1`.

`glow_rect` draws only the glow — fill first, then glow, which is also how you get a shape that
glows in a different colour than it is filled with. `glow_text` draws the text too, because the glow
is offset copies of the same glyphs and doing it in two calls would rasterize them twice.

```lua
tw.hud.rect(x0, y0, x1, y1, colour, 3)
tw.hud.glow_rect(x0, y0, x1, y1, colour, 3, 0.6)
```

### Gradients

```lua
tw.hud.gradient_rect(x0, y0, x1, y1, from, to, vertical)
```

Two stops, left to right — or top to bottom with `vertical`. Both colours carry their own alpha.

The reason this exists is backdrops. A HUD drawn over gameplay needs something behind its text or a
bright frame erases it, and a hard-edged panel is a heavy thing to put on top of a game. A band that
is solid under the text and falls away to nothing on either side reads as the screen getting darker
rather than as a panel:

```lua
local clear = tw.alpha(back, 0)
tw.hud.gradient_rect(x0 - falloff, y0, x0, y1, clear, back)
tw.hud.rect(x0, y0, x1, y1, back)
tw.hud.gradient_rect(x1, y0, x1 + falloff, y1, back, clear)
```

Put the stops past the ends of the text, not at them: anything inside the falloff is the thing the
backdrop was supposed to be helping. There is no rounding — the primitive is a single quad with
per-corner colours, and a gradient that wants a soft end gets it from the gradient.

### Lines through many points

```lua
tw.hud.polyline(xs, ys, colour, thickness, closed)
tw.hud.gradient_polyline(xs, ys, colours, thickness, closed)
```

A graph, a track profile, an outline: one line through every point, in order. `xs` and `ys` are arrays
of the same length, at most 4096 points; `closed` joins the last point back to the first. API 4 — put
`-- @api 4` in the header, or let `twllink` do it.

Why not `tw.hud.line` in a loop: a polyline is **one stroke**. Thick segments laid end to end overlap
at every corner, and where the line is translucent each overlap shows as a darker blot; a polyline
joins its corners the way a pen would. It is also one call instead of hundreds.

`gradient_polyline` takes a colour per point and blends between neighbours along each segment, so the
colour follows the line rather than an axis — a profile coloured by what is on each stretch of it.
Colours carry their own alpha, which makes "the part already passed is dimmer" one more array:

```lua
-- xs, ys: the shape, built once. colours: rebuilt when what it shows changes.
for i = 1, #xs do
    colours[i] = (i <= here) and tw.alpha(base[i], 0.35) or base[i]
end
tw.hud.gradient_polyline(xs, ys, colours, 2)
```

Build the arrays once and refill them, rather than making new tables every frame: the points are
copied into buffers the plugin keeps, so the call itself allocates nothing, and the only garbage is
whatever your script makes. A point that is not a number is an error on your line; a point that is NaN
or infinite makes the plugin skip the whole line, because ImGui would draw it as triangles across
the screen.

### Icons

```lua
tw.hud.icon("feat_stealth", x, y, size, colour)
```

One of the icons packed into the plugin, in a square box, tinted. `name` is a bare stem; it reaches
`icons/<name>.svg` inside the plugin and nothing else. They are monochrome by design — the colour is
yours.

A script cannot supply images of its own. There is no circle and no filled polygon either. If you need
one, say so — the surface is small because it grew from what scripts actually asked for.

## Colours

A colour is a packed integer, `0xAABBGGRR`. Note the byte order: **alpha, blue, green, red**. Writing
them by hand is error-prone, so mostly you should not.

### From the overlay's theme

This is the one that matters for anything that should look like it belongs:

```lua
tw.theme("surface")
tw.theme("text_primary")
tw.theme("border")
```

`tw.theme` reads the overlay's **live** palette. If the user changes the theme, or edits a colour in
the Settings tab, your widget follows — because the value is read at call time, not cached.

A script that invents its own greys looks foreign in the overlay and drifts further out of place with
every theme change. Backgrounds, borders, muted text: take them from the theme. Keep literals for
colours that carry *meaning* — a medal is bronze regardless of the theme.

`tw.theme_names()` returns every valid name, sorted. An unknown name is an error rather than a silent
black. The useful ones:

| | |
|---|---|
| `surface`, `surface_muted`, `surface_elevated` | panel backgrounds |
| `border`, `border_subtle`, `border_strong` | outlines and rules |
| `text_primary`, `text_secondary`, `text_muted`, `text_faint` | text, in descending prominence |
| `accent_primary`, `accent_text`, `accent_border` | highlights |
| `text_error`, `text_warning` | problems |
| `control_track_off` | the empty part of a slider or bar |

### From the game

Vector channels hold the player's own block colours:

```lua
local purple = tw.vector_ch("StartGroup", 1542)

local r, g, b = purple:get()
local packed = r and tw.rgb(r, g, b) or 0xFFE08CC8
```

`tw.rgb(r, g, b, a)` takes 0..1 floats — exactly what a vector channel gives you — so
`tw.rgb(colour_ch:get())` is the whole path from the game's live palette to a drawing call. Alpha
defaults to opaque.

### Adjusting

```lua
tw.alpha(colour, 0.5)     -- set alpha to exactly 0.5
tw.fade(colour, 0.3)      -- scale the alpha it already has by 0.3
```

`tw.fade` is the one you want for fading a whole widget in and out: every colour keeps its relative
weight, which does not happen if you force them all to the same absolute alpha.

```lua
local shown = 0
local FADE_SECONDS = 0.18

tw.on_frame(function()
    local target = should_be_visible() and 1 or 0
    local step = tw.dt() / FADE_SECONDS
    shown = shown + math.max(-step, math.min(step, target - shown))
    if shown <= 0 then return end        -- nothing to draw, and nothing below costs anything

    tw.hud.rect(x0, y0, x1, y1, tw.fade(tw.theme("surface"), tw.ease("cubicOut", shown)), 8)
end)
```

Note `tw.dt()` rather than a fixed step per frame. The game's frame rate is not fixed and can be very
high, so a constant per-frame step is a fade whose duration depends on the machine. `tw.ease` then
shapes the result — see [the API reference](api-reference.md#tweasecurve-t--number).

## A worked layout

Putting it together — a panel in the bottom-right, sized to its content, themed, aligned:

```lua
tw.on_frame(function()
    local base = tw.hud.font_size()
    local pad = 10

    local title = "Run"
    local value = string.format("%.0f", points:get() or 0)

    local tw_, th = tw.hud.measure(title)
    local vw, vh = tw.hud.measure(value, base * 2)

    local panel_w = math.max(tw_, vw) + pad * 2
    local panel_h = th + vh + pad * 2 + 4

    local x0, y0 = tw.hud.place(panel_w, panel_h, "bottom_right", 16)
    if x0 == nil then
        return -- no room this frame
    end
    local x1, y1 = x0 + panel_w, y0 + panel_h

    tw.hud.rect(x0, y0, x1, y1, tw.alpha(tw.theme("surface"), 0.88), 8)
    tw.hud.rect(x0, y0, x1, y1, tw.theme("border"), 8, 1)

    tw.hud.text(x0 + pad, y0 + pad, title, tw.theme("text_muted"))
    tw.hud.text(x0 + pad, y0 + pad + th + 4, value, tw.theme("text_primary"), base * 2)
end)
```

Nothing is hardcoded except the padding: it sizes to its text, sits in the corner at any resolution,
moves up past whatever the overlay or another script already has there, and matches whatever theme the user is
running.

## Notifications

For things that are events rather than state, use the overlay's toast strip instead of drawing:

```lua
tw.notify("New personal best")
```

Do not call this every frame. It is a notification, not a display.

## Next

[Menu tabs](menus.md) — controls of your own in the overlay menu, for the player to set what you draw. Or
straight to the [API reference](api-reference.md), or [Limits, safety and performance](limits.md).
