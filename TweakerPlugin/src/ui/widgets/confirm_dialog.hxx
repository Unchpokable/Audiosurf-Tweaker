#pragma once

#include <imgui.h>

#include <string>
#include <string_view>

#include "ui/kit/anim.hxx"
#include "ui/widgets/button.hxx"

namespace tw::ui::widgets
{
// Content of one confirmation prompt. The caller owns the strings for the duration of update(); the
// dialog copies only the hash it needs for its Copy button.
struct confirm_content {
    std::string_view eyebrow;
    std::string_view title;
    std::string_view message;
    std::string_view note;
    std::string_view detail_label;
    std::string_view detail;
    std::string_view hash_label;
    std::string_view hash;
    std::string_view confirm_label;
    std::string_view cancel_label;
};

// A modal confirmation dialog with the overlay's own chrome instead of a stock ImGui modal. The
// caller decides what "confirm" means - this widget only presents the information, blocks the
// overlay behind it, and reports the choice through update(). open() arms the next update(); after a
// result update() returns to result::none and the dialog is closed.
//
// The popup is a hidden-chrome ImGui modal: ImGui keeps input blocking and popup ordering, while the
// scrim, card, typography and buttons are the overlay's. Cancel and Close are the safe ways out;
// clicking outside the card does not dismiss it and Enter is not a confirmation.
class confirm_dialog {
public:
    enum class result {
        none,
        confirm,
        cancel,
    };

    explicit confirm_dialog(const char* id);

    void open() noexcept;
    void close() noexcept;
    [[nodiscard]] bool opened() const noexcept;

    result update(const confirm_content& content);

private:
    std::string m_id;
    std::string m_hash;
    button m_copy;
    button m_cancel;
    button m_confirm;

    kit::anim::channel m_close_hover;

    bool m_visible = false;
    bool m_open_requested = false;
    int m_copied_frame = -1;
};
} // namespace tw::ui::widgets
