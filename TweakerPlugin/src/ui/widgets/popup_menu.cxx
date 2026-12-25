#include "ui/widgets/popup_menu.hxx"

#include "ui/backdrop.hxx"
#include "ui/kit/paint.hxx"
#include "ui/theme.hxx"

#include <algorithm>
#include <cassert>
#include <cmath>

namespace
{
constexpr float k_title_pad_x = 10.f;
constexpr float k_title_pad_y = 6.f;

// A title wider than the content may widen the popup this far and no further; past it the title is cut
// with an ellipsis (R7) - a track's name should not stretch its context menu across the screen.
constexpr float k_title_max_w = 320.f;

// Between an anchor (open_at) and the popup.
constexpr float k_anchor_gap = 4.f;

// Window names are global in ImGui: two popups built with the same id somewhere else would be one window.
// A creation number keeps every instance its own, and stays the same from run to run.
int g_popup_serial = 0;

ImVec2 snap_px(ImVec2 p) noexcept
{
    return ImVec2 { std::floor(p.x), std::floor(p.y) };
}
} // namespace

namespace tw::ui::widgets
{
popup_menu::popup_menu(const char* id, const char* title)
    : m_id(id ? id : "popup_menu"), m_window_name(std::string("##tw_popup_") + m_id + "#" + std::to_string(g_popup_serial++)),
      m_title(title ? title : "")
{
}

void popup_menu::set_title(std::string_view title)
{
    m_title.assign(title.begin(), title.end());
}

void popup_menu::set_rounding(float rounding) noexcept
{
    m_rounding = rounding;
}

void popup_menu::set_inner_padding(ImVec2 padding) noexcept
{
    m_inner_padding = padding;
}

void popup_menu::retarget_opacity(float target)
{
    // Always a fresh curve from where the opacity is, even toward the target it already has: a reopen
    // mid-fade-in restarts the fade. channel::set() would skip that, so this is restart().
    m_opacity.restart(m_opacity.value(), target);
}

void popup_menu::step_opacity()
{
    if(m_opacity.moving()) {
        m_opacity.step();
    }
    else {
        // Snap to endpoint — finished tweens can leave a tiny epsilon that keeps opened() true forever.
        m_opacity.snap(m_want_open ? 1.f : 0.f);
    }

    if(!m_want_open && m_opacity.value() <= 0.001f) {
        m_opacity.snap(0.f);
        m_interactive = false;
        m_had_focus = false;
        // Keep m_frame_size so the next open() can SetNextWindowSize and avoid ImGui's default 400x400 flash.
    }
}

bool popup_menu::opened() const noexcept
{
    // A host that stops drawing its popup (menu hidden, tab switched, owner removed) does not call
    // begin() any more, so the old state would otherwise survive until the next time that host is
    // opened and the popup would suddenly reappear. One missed frame is the whole grace period.
    if((m_want_open || m_opacity.value() > 0.001f) && m_last_begin_frame >= 0
        && ImGui::GetFrameCount() - m_last_begin_frame > 1) {
        close_now();
    }
    return m_want_open || m_opacity.value() > 0.001f;
}

void popup_menu::open()
{
    m_anchored = false;
    m_origin = snap_px(ImGui::GetMousePos());
    start_open();
}

void popup_menu::open_at(ImVec2 anchor_min, ImVec2 anchor_max)
{
    m_anchored = true;
    m_anchor_min = anchor_min;
    m_anchor_max = anchor_max;
    m_origin = snap_px(ImVec2 { anchor_min.x, anchor_max.y + k_anchor_gap });
    start_open();
}

void popup_menu::start_open()
{
    clamp_origin_to_viewport(m_frame_size.x > 1.f ? m_frame_size : ImVec2 { 1.f, 1.f });

    m_last_begin_frame = ImGui::GetFrameCount();
    m_want_open = true;
    m_interactive = true;
    m_had_focus = false;
    // Skip open frame + one more so the opening click (esp. RMB) does not dismiss immediately.
    m_skip_dismiss_frames = 2;
    // Pull the window to the front for the first couple of frames: the click that opens the popup
    // brings its host window forward, and a reappearing window keeps its old z-order otherwise, so
    // the reopened popup would render behind the host (looks like a one-frame flash then nothing).
    m_bring_to_front_frames = 2;

    if(m_opacity.value() <= 0.001f) {
        m_opacity.snap(0.f);
    }
    retarget_opacity(1.f);
}

void popup_menu::close()
{
    if(!m_want_open && m_opacity.value() <= 0.001f) {
        return;
    }

    m_want_open = false;
    m_interactive = false;
    retarget_opacity(0.f);
}

void popup_menu::close_now() const noexcept
{
    m_want_open = false;
    m_interactive = false;
    m_had_focus = false;
    m_skip_dismiss_frames = 0;
    m_bring_to_front_frames = 0;
    m_opacity.snap(0.f);
}

void popup_menu::clamp_origin_to_viewport(ImVec2 frame_size) noexcept
{
    const ImVec2 display = ImGui::GetIO().DisplaySize;

    frame_size.x = std::max(frame_size.x, 1.f);
    frame_size.y = std::max(frame_size.y, 1.f);

    // Anchored and out of room below: above the anchor instead, if that fits - sliding up over the anchor
    // would cover what the popup belongs to.
    if(m_anchored) {
        const float below = m_anchor_max.y + k_anchor_gap;
        const float above = m_anchor_min.y - k_anchor_gap - frame_size.y;
        m_origin.y = (below + frame_size.y > display.y && above >= 0.f) ? above : below;
    }

    if(m_origin.x + frame_size.x > display.x) {
        m_origin.x = display.x - frame_size.x;
    }
    if(m_origin.y + frame_size.y > display.y) {
        m_origin.y = display.y - frame_size.y;
    }
    if(m_origin.x < 0.f) {
        m_origin.x = 0.f;
    }
    if(m_origin.y < 0.f) {
        m_origin.y = 0.f;
    }

    m_origin = snap_px(m_origin);
}

void popup_menu::poll_dismiss()
{
    if(!m_interactive || !m_want_open) {
        return;
    }

    if(m_skip_dismiss_frames > 0) {
        --m_skip_dismiss_frames;
        return;
    }

    if(m_frame_size.x <= 1.f || m_frame_size.y <= 1.f) {
        return;
    }

    const bool clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right);
    // Plain geometry on purpose, not kit::interact/hovering: the question is "did this click land outside
    // the popup's own frame", and whatever window it landed on instead is exactly what does not matter.
    if(clicked && !ImGui::IsMouseHoveringRect(m_frame_min, m_frame_max, false)) {
        close();
    }
}

void popup_menu::paint_chrome(ImVec2 frame_min, ImVec2 frame_max) const
{
    // std::max on the upper bound first: a collapsed or inverted frame (max <= min, which the
    // caller does not rule out) would otherwise hand std::clamp a hi below its lo - undefined
    // behaviour, not a zero rounding.
    const float max_rounding = std::max(0.f, std::min(frame_max.x - frame_min.x, frame_max.y - frame_min.y) * 0.5f);
    const float rounding = std::clamp(m_rounding, 0.f, max_rounding);

    ImDrawList* draw = ImGui::GetWindowDrawList();

    // Body: muted surface (darker than elevated) so button/list_item press/hover accents stay readable.
    ImVec4 glass_tint = theme::surface;
    glass_tint.w = theme::material::popup_alpha;
    const backdrop::style material { theme::material::popup_blur_px, glass_tint, rounding, false };
    if(backdrop::add(draw, ImRect { frame_min, frame_max }, material, ImGui::GetStyle().Alpha)) {
        tw::ui::kit::paint::mark_glass_host();
    }
    else {
        draw->AddRectFilled(frame_min, frame_max, kit::paint::to_u32(theme::surface), rounding);
    }

    // The frame is the window's own rect, and the window clips to it - the glow lies wholly outside, so
    // it gets a clip of its own, not intersected with the window's.
    const ImVec2 reach { kit::paint::glow_reach, kit::paint::glow_reach };
    draw->PushClipRect(ImVec2 { frame_min.x - reach.x, frame_min.y - reach.y }, ImVec2 { frame_max.x + reach.x, frame_max.y + reach.y });
    kit::paint::add_rect_glow(draw, frame_min, frame_max, rounding, theme::accent_primary, 0.35f);
    draw->PopClipRect();
    draw->AddRect(frame_min, frame_max, kit::paint::to_u32(theme::accent_border), rounding);

    if(m_title_h <= 0.f || m_title.empty()) {
        return;
    }

    const ImVec2 title_max { frame_max.x, frame_min.y + m_title_h };
    // One fill: RoundCornersTop already leaves the bottom edge square. A second rect "flattening" it used to
    // overlap the first by the rounding's height, and accent_soft is translucent - the overlap showed as a
    // lighter strip, which at a window radius of 10 cut through the title text.
    draw->AddRectFilled(frame_min, title_max, kit::paint::to_u32(theme::accent_soft), rounding, ImDrawFlags_RoundCornersTop);
    draw->AddLine(
        ImVec2 { frame_min.x + 1.f, title_max.y }, ImVec2 { frame_max.x - 1.f, title_max.y }, kit::paint::to_u32(theme::accent_border));

    const ImVec2 title_pos = snap_px(ImVec2 {
        frame_min.x + k_title_pad_x,
        frame_min.y + (m_title_h - ImGui::GetFontSize()) * 0.5f,
    });
    kit::paint::add_text_ellipsis(draw, title_pos, frame_max.x - k_title_pad_x, kit::paint::to_u32(theme::accent_text), m_title.c_str());
}

void popup_menu::begin()
{
    assert(!m_active && "popup_menu::begin() called while already active");

    m_skipped = false;
    m_window_begun = false;
    m_alpha_pushed = false;

    if(!opened()) {
        m_skipped = true;
        return;
    }

    m_active = true;
    step_opacity();
    poll_dismiss();

    // NB: do not bail out here even if step_opacity()/poll_dismiss() just drove opacity to zero or
    // requested a close. The caller has already committed to submitting content between begin()/end()
    // (it only checks opened() once, before begin()); returning without ImGui::Begin() would leave
    // that content to spill into ImGui's implicit fallback "Debug" window - a stray default-styled
    // window that flashes for a frame. Instead we always open the window; a fully-faded frame simply
    // renders at alpha 0 (invisible) and the caller stops calling begin() next frame.

    m_title_h = 0.f;
    if(!m_title.empty()) {
        m_title_h = ImGui::CalcTextSize(m_title.c_str()).y + k_title_pad_y * 2.f;
    }

    if(m_frame_size.x > 1.f && m_frame_size.y > 1.f) {
        clamp_origin_to_viewport(m_frame_size);
    }

    ImGui::SetNextWindowPos(m_origin, ImGuiCond_Always);

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
                             | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoBackground
                             | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    if(m_frame_size.x > 1.f && m_frame_size.y > 1.f) {
        ImGui::SetNextWindowSize(m_frame_size, ImGuiCond_Always);
    }
    else {
        // First show (no measured size yet): auto-size to content — never fall through to ImGui's ~400x400 default.
        flags |= ImGuiWindowFlags_AlwaysAutoResize;
    }
    if(!m_interactive) {
        flags |= ImGuiWindowFlags_NoInputs;
    }

    // Bring the popup above its host for the first frames after open() (see m_bring_to_front_frames).
    // SetNextWindowFocus overrides NoFocusOnAppearing's "keep old z-order" behaviour for this frame.
    if(m_bring_to_front_frames > 0) {
        ImGui::SetNextWindowFocus();
        --m_bring_to_front_frames;
    }

    // Belt-and-suspenders with NoBackground: kill stock WindowBg/Border for the Begin() call itself.
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, m_rounding);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2 { 0.f, 0.f });
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4 { 0.f, 0.f, 0.f, 0.f });
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4 { 0.f, 0.f, 0.f, 0.f });
    ImGui::Begin(m_window_name.c_str(), nullptr, flags);
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
    m_window_begun = true;
    m_last_begin_frame = ImGui::GetFrameCount();

    // A popup_menu is an ordinary root window, not an ImGui popup. Its "above the host" state after
    // m_bring_to_front_frames has expired is therefore not guaranteed: a click on the host's empty
    // background can bring the host to the display front while the popup is fading out. Keep the
    // popup visibly above its host for its whole lifetime.
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());

    if(m_interactive && m_want_open && m_skip_dismiss_frames == 0) {
        if(ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
            m_had_focus = true;
        }
        else if(m_had_focus) {
            close();
        }
    }

    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * m_opacity.value());
    m_alpha_pushed = true;

    const ImVec2 win_pos = ImGui::GetWindowPos();

    // Escape closes the popup - unless something in it is being edited or dragged: an edit field and a
    // dragged slider each take Escape to cancel themselves, and one key press should not do both.
    if(m_interactive && m_want_open && !ImGui::IsAnyItemActive() && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)
        && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        close();
    }

    // Content first, into the upper channel; the chrome goes under it at end(), at this frame's size (R14).
    // Painting the chrome here, from the previous frame's size, put it on top of the content on the first
    // frame and a frame behind every change of size after that.
    m_splitter.Split(ImGui::GetWindowDrawList(), 2);
    m_splitter.SetCurrentChannel(ImGui::GetWindowDrawList(), 1);
    m_split = true;

    const float content_top = win_pos.y + m_title_h + m_inner_padding.y;
    ImGui::SetCursorScreenPos(ImVec2 { win_pos.x + m_inner_padding.x, content_top });
    ImGui::BeginGroup();
}

void popup_menu::end()
{
    if(m_skipped) {
        m_skipped = false;
        return;
    }

    assert(m_active && "popup_menu::end() called without matching begin()");

    ImGui::EndGroup();

    ImVec2 content_min = ImGui::GetItemRectMin();
    ImVec2 content_max = ImGui::GetItemRectMax();
    if(content_max.x < content_min.x || content_max.y < content_min.y) {
        const ImVec2 cursor = ImGui::GetCursorScreenPos();
        content_min = cursor;
        content_max = cursor;
    }

    const ImVec2 win_pos = ImGui::GetWindowPos();
    ImVec2 frame_min = win_pos;
    ImVec2 frame_max { content_max.x + m_inner_padding.x, content_max.y + m_inner_padding.y };

    // A title wider than the content widens the frame, up to k_title_max_w; past that it is cut (R7).
    if(m_title_h > 0.f && !m_title.empty()) {
        const float title_w = std::min(ImGui::CalcTextSize(m_title.c_str()).x, k_title_max_w);
        const float title_right = win_pos.x + k_title_pad_x + title_w + k_title_pad_x;
        if(title_right > frame_max.x) {
            frame_max.x = title_right;
        }
    }

    if(frame_max.x < frame_min.x + 1.f) {
        frame_max.x = frame_min.x + 1.f;
    }
    if(frame_max.y < frame_min.y + 1.f) {
        frame_max.y = frame_min.y + 1.f;
    }

    frame_min = snap_px(frame_min);
    frame_max = snap_px(frame_max);

    if(m_split) {
        ImDrawList* draw = ImGui::GetWindowDrawList();
        m_splitter.SetCurrentChannel(draw, 0);
        paint_chrome(frame_min, frame_max);
        m_splitter.Merge(draw);
        m_split = false;
    }

    m_frame_min = frame_min;
    m_frame_max = frame_max;
    m_frame_size = ImVec2 { frame_max.x - frame_min.x, frame_max.y - frame_min.y };
    clamp_origin_to_viewport(m_frame_size);

    // Claim exact content size for AlwaysAutoResize (no extra Dummy doubling).
    ImGui::SetCursorScreenPos(win_pos);
    ImGui::Dummy(ImVec2 { std::max(m_frame_size.x, 1.f), std::max(m_frame_size.y, 1.f) });

    if(m_alpha_pushed) {
        ImGui::PopStyleVar();
        m_alpha_pushed = false;
    }

    if(m_window_begun) {
        ImGui::End();
        m_window_begun = false;
    }

    m_active = false;
}
} // namespace tw::ui::widgets
