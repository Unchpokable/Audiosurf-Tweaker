// No TweakerPlugin PCH here - part of tweaker_ui, shared with smoke_test.
#include "ui/backdrop.hxx"

#include <cstddef>
#include <cstring>

namespace
{
const tw::ui::backdrop::backend* g_backend = nullptr;
bool g_enabled = true;

// A plain copyable request: ImDrawList::AddCallback copies it into the draw list's callback buffer;
// the callback reads it back with memcpy because that buffer is not promised to be aligned.
struct request {
    ImRect rect;
    tw::ui::backdrop::style material;
    float opacity;
};

void paint_callback(const ImDrawList* parent_list, const ImDrawCmd* cmd)
{
    if(parent_list == nullptr || cmd == nullptr || cmd->UserCallbackData == nullptr
        || static_cast<std::size_t>(cmd->UserCallbackDataSize) != sizeof(request) || g_backend == nullptr || g_backend->paint == nullptr) {
        return;
    }

    request decoded {};
    std::memcpy(&decoded, cmd->UserCallbackData, sizeof(decoded));
    g_backend->paint(const_cast<ImDrawList*>(parent_list), decoded.rect, decoded.material, decoded.opacity);
}
} // namespace

namespace tw::ui::backdrop
{
void set_backend(const backend* value) noexcept
{
    g_backend = value;
}

void set_enabled(bool value) noexcept
{
    g_enabled = value;
}

bool enabled() noexcept
{
    return g_enabled;
}

bool available() noexcept
{
    return g_enabled && g_backend != nullptr && g_backend->paint != nullptr;
}

bool add(ImDrawList* draw, const ImRect& rect, const style& material, float opacity)
{
    if(draw == nullptr || !available() || opacity <= 0.001f || rect.GetWidth() <= 0.f || rect.GetHeight() <= 0.f) {
        return false;
    }

    const request value { rect, material, opacity };
    draw->AddCallback(&paint_callback, const_cast<request*>(&value), sizeof(value));
    return true;
}
} // namespace tw::ui::backdrop
