#include "ui/widgets/confirm_dialog.hxx"

#include <algorithm>
#include <string_view>

#include "ui/fonts.hxx"
#include "ui/kit/interact.hxx"
#include "ui/kit/paint.hxx"
#include "ui/theme.hxx"

namespace tw::ui::widgets
{
namespace
{
namespace kit = ui::kit;
namespace paint = ui::kit::paint;
namespace theme = ui::theme;

constexpr const char* k_popup_id = "##confirm_dialog";
constexpr float k_padding = 24.f;
constexpr float k_icon_size = 44.f;
constexpr float k_icon_gap = 14.f;
constexpr float k_close_size = 28.f;
constexpr float k_well_pad_x = 10.f;
constexpr float k_well_pad_y = 10.f;
constexpr float k_button_h = 36.f;
constexpr int k_copy_feedback_frames = 75;

ImFont* regular() noexcept
{
    return fonts::at(0);
}

ImFont* semibold() noexcept
{
    return fonts::at(1);
}

ImVec2 measure(ImFont* font, float px, std::string_view text, float wrap_w) noexcept
{
    if(text.empty()) {
        return ImVec2 { 0.f, px };
    }
    ImGui::PushFont(font, px);
    const ImVec2 size = wrap_w > 0.f ? ImGui::CalcTextSize(text.data(), text.data() + text.size(), false, wrap_w)
                                     : ImGui::CalcTextSize(text.data(), text.data() + text.size());
    ImGui::PopFont();
    return size;
}

void draw_text(ImDrawList* draw, ImFont* font, float px, ImVec2 pos, const ImVec4& colour, std::string_view text, float wrap_w = 0.f)
{
    if(text.empty()) {
        return;
    }
    ImGui::PushFont(font, px);
    draw->AddText(font, px, pos, paint::to_u32(colour), text.data(), text.data() + text.size(), wrap_w);
    ImGui::PopFont();
}

constexpr float k_well_rounding = theme::radius::field;
constexpr float k_icon_rounding = theme::radius::control + 4.f;

// A read-only well for a filename or hash: a sunk field on surface_input, quiet enough that the
// warning stays in the header and the action. Kept local to the dialog while it has one caller.
void draw_well(ImDrawList* draw, const ImVec2& min, const ImVec2& max) noexcept
{
    draw->AddRectFilled(min, max, paint::to_u32(theme::surface_input), k_well_rounding);
    draw->AddRect(min, max, paint::to_u32(theme::border_subtle), k_well_rounding);
}

std::string_view or_default(std::string_view value, std::string_view fallback) noexcept
{
    return value.empty() ? fallback : value;
}

// Split a hash into visual lines of at most this many characters. It is never truncated: a longer
// hash simply gets another line. For SHA-256 this gives the two 32-character rows the design asks
// for; a shorter value stays on one row.
constexpr std::size_t k_hash_chars_per_line = 32;
} // namespace

confirm_dialog::confirm_dialog(const char* id)
    : m_id(id != nullptr ? id : "confirm")
    , m_copy((m_id + "_copy").c_str(), ImVec2 { 68.f, 26.f })
    , m_cancel((m_id + "_cancel").c_str(), ImVec2 { 96.f, k_button_h })
    , m_confirm((m_id + "_confirm").c_str(), ImVec2 { 164.f, k_button_h })
    , m_close_hover { theme::motion::hover }
{
    m_confirm.set_tone(button_tone::warning);
}

void confirm_dialog::open() noexcept
{
    m_visible = true;
    m_open_requested = true;
    m_copied_frame = -1;
}

void confirm_dialog::close() noexcept
{
    m_visible = false;
    m_open_requested = false;
    m_copied_frame = -1;
}

bool confirm_dialog::opened() const noexcept
{
    return m_visible;
}

confirm_dialog::result confirm_dialog::update(const confirm_content& content)
{
    if(!m_visible) {
        return result::none;
    }

    const int frame = ImGui::GetFrameCount();
    const bool copied = m_copied_frame >= 0 && frame < m_copied_frame + k_copy_feedback_frames;
    if(m_copied_frame >= 0 && !copied) {
        m_copied_frame = -1;
    }

    if(content.hash.empty()) {
        m_hash.clear();
    }
    else {
        m_hash.assign(content.hash.data(), content.hash.size());
    }

    const ImVec2 viewport = ImGui::GetMainViewport()->Size;
    const float width = std::max(320.f, std::min(540.f, viewport.x - 48.f));
    const float inner = width - k_padding * 2.f;
    const float close_slot_y = k_padding + (k_icon_size - k_close_size) * 0.5f;
    const float header_text_w = std::max(120.f, inner - k_icon_size - k_icon_gap - k_close_size - 10.f);

    const std::string_view eyebrow = content.eyebrow;
    const std::string_view title = or_default(content.title, "Confirm");
    const std::string_view message = content.message;
    const std::string_view note = content.note;
    const std::string_view detail_label = content.detail_label;
    const std::string_view detail = content.detail;
    const std::string_view hash_label = content.hash_label;
    const std::string_view confirm_label = or_default(content.confirm_label, "Confirm");
    const std::string_view cancel_label = or_default(content.cancel_label, "Cancel");

    const ImVec2 eyebrow_size = eyebrow.empty() ? ImVec2 { 0.f, 0.f } : measure(semibold(), 11.f, eyebrow, header_text_w);
    const ImVec2 title_size = measure(semibold(), 21.f, title, header_text_w);
    const float eyebrow_gap = eyebrow.empty() ? 0.f : 3.f;
    const float header_text_h = eyebrow.empty() ? title_size.y : eyebrow_size.y + eyebrow_gap + title_size.y;
    const float header_h = std::max(k_icon_size, header_text_h);
    const float header_text_y = k_padding + (header_h - header_text_h) * 0.5f;

    float y = k_padding + header_h + 18.f;

    const float detail_label_h = detail_label.empty() ? 0.f : measure(regular(), 12.f, detail_label, inner).y;
    const float detail_label_y = y;
    if(!detail_label.empty()) {
        y += detail_label_h + 6.f;
    }
    const float detail_wrap = std::max(40.f, inner - k_well_pad_x * 2.f);
    const ImVec2 detail_size = detail.empty() ? ImVec2 { 0.f, 0.f } : measure(regular(), 14.f, detail, detail_wrap);
    const float detail_well_h = std::max(36.f, detail_size.y + k_well_pad_y * 2.f);
    const float detail_well_y = y;
    y += detail_well_h + 16.f;

    const float body_wrap = std::max(40.f, inner);
    const ImVec2 message_size = message.empty() ? ImVec2 { 0.f, 0.f } : measure(regular(), 15.f, message, body_wrap);
    const float message_y = y;
    y += message_size.y;
    const float note_gap = (!message.empty() && !note.empty()) ? 4.f : 0.f;
    const ImVec2 note_size = note.empty() ? ImVec2 { 0.f, 0.f } : measure(regular(), 15.f, note, body_wrap);
    const float note_y = y + note_gap;
    y = note_y + note_size.y + 16.f;

    const float hash_row_h = 26.f;
    const float hash_label_px = 12.f;
    const float hash_label_h = hash_label.empty() ? 0.f : measure(regular(), hash_label_px, hash_label, inner).y;
    const float hash_label_y = y;
    y += hash_row_h + 6.f;

    const float hash_px = 14.f;
    const float hash_line_h = measure(regular(), hash_px, "0", 0.f).y;
    const std::size_t hash_len = content.hash.size();
    const int hash_lines = hash_len == 0 ? 1 : static_cast<int>((hash_len + k_hash_chars_per_line - 1) / k_hash_chars_per_line);
    const float hash_well_h = std::max(36.f, static_cast<float>(hash_lines) * hash_line_h + k_well_pad_y * 2.f);
    const float hash_well_y = y;
    y += hash_well_h + 18.f;

    const float cancel_w = std::max(96.f, measure(regular(), 14.f, cancel_label, 0.f).x + 36.f);
    const float confirm_w = std::max(120.f, measure(regular(), 14.f, confirm_label, 0.f).x + 36.f);
    const float buttons_x = k_padding + inner - confirm_w - 12.f - cancel_w;
    const float buttons_y = y;
    const float height = buttons_y + k_button_h + k_padding;

    // The modal is a hidden-chrome ImGui popup: ImGui owns input blocking, focus and popup
    // ordering; the scrim and every pixel of the card are ours.
    const float scrim_alpha = 0.58f;
    ImVec2 center = ImGui::GetMainViewport()->Pos;
    center.x += viewport.x * 0.5f;
    center.y += viewport.y * 0.5f;

    ImGui::PushID(m_id.c_str());
    if(m_open_requested) {
        ImGui::OpenPopup(k_popup_id);
        m_open_requested = false;
    }

    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2 { 0.5f, 0.5f });
    ImGui::SetNextWindowSize(ImVec2 { width, height }, ImGuiCond_Always);
    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4 { 0.f, 0.f, 0.f, scrim_alpha });
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2 { 0.f, 0.f });
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.f);
    constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
        | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoBackground;
    const bool begun = ImGui::BeginPopupModal(k_popup_id, nullptr, flags);
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor();

    if(!begun) {
        ImGui::PopID();
        m_visible = false;
        return result::cancel;
    }

    const ImVec2 card_min = ImGui::GetWindowPos();
    const ImVec2 card_max { card_min.x + width, card_min.y + height };
    const ImVec2 origin { card_min.x + k_padding, card_min.y + k_padding };
    ImDrawList* const draw = ImGui::GetWindowDrawList();
    const float rounding = theme::radius::window;

    // Soft depth under the card. ImGui's window clip ends at the card, so the shadow gets its own,
    // expanded clip; every layer is a rounded rect offset down, four steps make the falloff read soft
    // at the 540-px scale.
    const ImVec2 shadow_pad { 28.f, 40.f };
    draw->PushClipRect(ImVec2 { card_min.x - shadow_pad.x, card_min.y - shadow_pad.y }, ImVec2 { card_max.x + shadow_pad.x, card_max.y + shadow_pad.y }, false);
    for(int layer = 0; layer < 4; ++layer) {
        const float grow = 2.f + static_cast<float>(layer) * 3.f;
        const float down = 6.f + static_cast<float>(layer) * 4.f;
        const int alpha = 34 - layer * 6;
        draw->AddRectFilled(ImVec2 { card_min.x - grow, card_min.y + down - grow }, ImVec2 { card_max.x + grow, card_max.y + down + grow },
            IM_COL32(0, 0, 0, alpha), rounding + grow);
    }
    draw->PopClipRect();

    draw->AddRectFilled(card_min, card_max, paint::to_u32(theme::surface_elevated), rounding);
    draw->AddRect(card_min, card_max, paint::to_u32(theme::border_strong), rounding);

    // Header: warning tile, eyebrow + title, close button.
    const ImVec2 icon_min { origin.x, origin.y };
    const ImVec2 icon_max { icon_min.x + k_icon_size, icon_min.y + k_icon_size };
    draw->AddRectFilled(icon_min, icon_max, paint::to_u32(paint::lerp(theme::surface_soft, theme::text_warning, 0.12f)), k_icon_rounding);
    draw->AddRect(icon_min, icon_max, paint::to_u32(paint::lerp(theme::border, theme::text_warning, 0.55f)), k_icon_rounding);
    const ImVec2 bang_size = measure(semibold(), 26.f, "!", 0.f);
    draw_text(draw, semibold(), 26.f, ImVec2 { icon_min.x + k_icon_size * 0.5f - bang_size.x * 0.5f, icon_min.y + k_icon_size * 0.5f - bang_size.y * 0.5f - 1.f },
        theme::text_warning, "!");

    float text_y = card_min.y + header_text_y;
    if(!eyebrow.empty()) {
        draw_text(draw, semibold(), 11.f, ImVec2 { origin.x + k_icon_size + k_icon_gap, text_y }, theme::text_warning, eyebrow, header_text_w);
        text_y += eyebrow_size.y + eyebrow_gap;
    }
    draw_text(draw, semibold(), 21.f, ImVec2 { origin.x + k_icon_size + k_icon_gap, text_y }, theme::text_primary, title, header_text_w);

    const ImRect close_slot {
        ImVec2 { origin.x + inner - k_close_size, card_min.y + close_slot_y },
        ImVec2 { origin.x + inner, card_min.y + close_slot_y + k_close_size },
    };
    const kit::interaction close_pointer = kit::interact(close_slot, ImGui::GetID("##close"));
    m_close_hover.set(close_pointer.hovered);
    paint::close_button(draw, close_slot, m_close_hover.step());

    // Detail well: the full name, wrapped rather than shortened.
    if(!detail_label.empty()) {
        draw_text(draw, regular(), 12.f, ImVec2 { origin.x, card_min.y + detail_label_y }, theme::text_muted, detail_label, inner);
    }
    const float detail_y = card_min.y + detail_well_y;
    draw_well(draw, ImVec2 { origin.x, detail_y }, ImVec2 { origin.x + inner, detail_y + detail_well_h });
    if(!detail.empty()) {
        const float text_y_detail = detail_y + std::max(k_well_pad_y, (detail_well_h - detail_size.y) * 0.5f);
        draw_text(draw, regular(), 14.f, ImVec2 { origin.x + k_well_pad_x, text_y_detail }, theme::text_primary, detail, detail_wrap);
    }

    // Warning copy: the first sentence is the claim, the second the consequence.
    draw_text(draw, regular(), 15.f, ImVec2 { origin.x, card_min.y + message_y }, theme::text_primary, message, body_wrap);
    if(!note.empty()) {
        draw_text(draw, regular(), 15.f, ImVec2 { origin.x, card_min.y + note_y }, theme::text_secondary, note, body_wrap);
    }

    // SHA-256 row: full hash, grouped into readable rows, with an explicit copy action.
    if(!hash_label.empty()) {
        draw_text(draw, regular(), hash_label_px, ImVec2 { origin.x, card_min.y + hash_label_y + (hash_row_h - hash_label_h) * 0.5f }, theme::text_muted, hash_label, inner);
    }
    m_copy.set_label(copied ? "Copied" : "Copy");
    ImGui::PushFont(regular(), 12.f);
    ImGui::SetCursorScreenPos(ImVec2 { origin.x + inner - 68.f, card_min.y + hash_label_y });
    m_copy.update();
    ImGui::PopFont();
    if(m_copy.clicked()) {
        ImGui::SetClipboardText(m_hash.c_str());
        m_copied_frame = frame;
    }

    const float hash_y = card_min.y + hash_well_y;
    draw_well(draw, ImVec2 { origin.x, hash_y }, ImVec2 { origin.x + inner, hash_y + hash_well_h });
    if(hash_len == 0) {
        draw_text(draw, regular(), hash_px, ImVec2 { origin.x + k_well_pad_x, hash_y + k_well_pad_y }, theme::text_muted, "No hash available");
    }
    else {
        for(std::size_t offset = 0; offset < hash_len; offset += k_hash_chars_per_line) {
            const std::size_t count = std::min(k_hash_chars_per_line, hash_len - offset);
            const ImVec2 at { origin.x + k_well_pad_x, hash_y + k_well_pad_y + static_cast<float>(offset / k_hash_chars_per_line) * hash_line_h };
            ImGui::PushFont(regular(), hash_px);
            draw->AddText(regular(), hash_px, at, paint::to_u32(theme::text_secondary), content.hash.data() + offset, content.hash.data() + offset + count);
            ImGui::PopFont();
        }
    }

    // Actions: Cancel is quiet, Enable is the one warning-toned action.
    m_cancel.set_label(cancel_label);
    m_cancel.set_size(ImVec2 { cancel_w, k_button_h });
    m_confirm.set_label(confirm_label);
    m_confirm.set_size(ImVec2 { confirm_w, k_button_h });
    ImGui::PushFont(regular(), 14.f);
    ImGui::SetCursorScreenPos(ImVec2 { card_min.x + buttons_x, card_min.y + buttons_y });
    m_cancel.update();
    ImGui::SetCursorScreenPos(ImVec2 { card_min.x + buttons_x + cancel_w + 12.f, card_min.y + buttons_y });
    m_confirm.update();
    ImGui::PopFont();

    bool finished = false;
    result outcome = result::none;
    if(ImGui::IsKeyPressed(ImGuiKey_Escape, false) || close_pointer.clicked || m_cancel.clicked()) {
        finished = true;
        outcome = result::cancel;
    }
    else if(m_confirm.clicked()) {
        finished = true;
        outcome = result::confirm;
    }

    if(finished) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
    ImGui::PopID();

    if(finished) {
        m_visible = false;
        m_open_requested = false;
        m_copied_frame = -1;
        return outcome;
    }
    return result::none;
}
} // namespace tw::ui::widgets
