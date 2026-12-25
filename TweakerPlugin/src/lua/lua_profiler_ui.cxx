#include "pch.hxx"

#include "lua/lua_profiler_ui.hxx"

#include "engine/engine_frame.hxx"

#include "lua/lua_profiler.hxx"
#include "lua/lua_registry.hxx"

#include "ui/kit/interact.hxx"
#include "ui/kit/paint.hxx"
#include "ui/theme.hxx"
#include "ui/widgets/button.hxx"
#include "ui/widgets/list_view.hxx"
#include "ui/widgets/popup_menu.hxx"
#include "ui/widgets/slider.hxx"

namespace
{
namespace profiler = tw::lua::profiler;
namespace kit = tw::ui::kit;
namespace theme = tw::ui::theme;
namespace paint = tw::ui::kit::paint;
using tw::lua::d3d::profile_operation;
using tw::ui::widgets::button;
using tw::ui::widgets::list_item_content;
using tw::ui::widgets::list_view;
using tw::ui::widgets::popup_menu;
using tw::ui::widgets::slider;

struct chart_column {
    int peak_index;
    std::optional<float> engine_interval;
    float lua_ms = 0.f;
};

struct operation_row {
    profile_operation operation;
    const char* label;
};

constexpr float k_chart_height = 76.f;
constexpr float k_min_chart_scale_ms = 8.f;
constexpr float k_control_height = 22.f;
constexpr float k_d3d_width = 240.f;
constexpr operation_row k_callback_operations[] {
    { profile_operation::shader_pair, "Native shader pair" },
    { profile_operation::postprocess_data, "Read postprocess data" },
    { profile_operation::captured_world, "Read captured World" },
    { profile_operation::draw_setup, "Set draw state" },
    { profile_operation::batch_constants, "Set instance constants" },
    { profile_operation::instance_upload, "Upload instance stream" },
    { profile_operation::instance_submit, "Submit instanced mesh" },
    { profile_operation::mesh_submit, "Submit captured mesh" },
    { profile_operation::effect_submit, "Submit effect vertices" },
    { profile_operation::draw_restore, "Restore draw state" },
};
constexpr operation_row k_shared_operations[] {
    { profile_operation::enqueue, "Queue draws (incl. capture)" },
    { profile_operation::mesh_capture, "  Capture VB / IB" },
    { profile_operation::queue_cleanup, "Release queued draws" },
};

int g_selected_frame = 0;
int g_selected_script = -1;
int g_d3d_owner = -1;
bool g_start_failed = false;
std::vector<const profiler::script_sample*> g_sorted_scripts;
std::vector<int> g_d3d_choices;
std::string g_d3d_choice_name;
std::string g_d3d_choice_label;

button g_record { "profiler_record", { 72.f, k_control_height } };
button g_slowest { "profiler_slowest", { 112.f, k_control_height } };
button g_peak_lua { "profiler_peak_lua", { 82.f, k_control_height } };
button g_d3d_choice { "profiler_d3d_choice", { 150.f, k_control_height } };
popup_menu g_d3d_popup { "profiler_d3d_popup" };
list_view g_d3d_list { "profiler_d3d_list", { k_d3d_width, 160.f } };
slider g_frame_slider { "profiler_frame" };

chart_column column_sample(int column, int columns, int count) noexcept
{
    const int first = column * count / columns;
    const int end = (column + 1) * count / columns;
    chart_column sample { first };
    for(int index = first; index < end; ++index) {
        const auto frame = profiler::frame_at(index);
        if(frame.engine_interval_ms && *frame.engine_interval_ms >= sample.engine_interval.value_or(0.f)) {
            sample.peak_index = index;
            sample.engine_interval = frame.engine_interval_ms;
        }
        else if(!sample.engine_interval && frame.script_ms >= sample.lua_ms) {
            sample.peak_index = index;
        }
        sample.lua_ms = std::max(sample.lua_ms, frame.script_ms);
    }

    return sample;
}

void draw_chart(int count, int selected)
{
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = std::max(ImGui::GetContentRegionAvail().x, 1.f);
    const float end_y = origin.y + k_chart_height;
    const ImVec2 end { origin.x + width, end_y };
    const auto pointer = kit::interact(ImRect { origin, end }, ImGui::GetID("##profiler_frames"));
    if(!pointer.visible) {
        return;
    }

    const float pad = std::min(theme::space::strip_pad, width * 0.25f);
    const float plot_width = width - 2.f * pad;
    const int columns = std::clamp(static_cast<int>(plot_width), 1, count);
    const float step = plot_width / static_cast<float>(std::max(columns - 1, 1));
    const ImU32 interval_color = paint::to_u32(theme::text_secondary);
    const ImU32 script_color = paint::to_u32(theme::accent_primary);
    auto* const draw = ImGui::GetWindowDrawList();
    paint::row_background(draw, origin, end, 0.f, 0.f);

    float scale = k_min_chart_scale_ms;
    for(int index = 0; index < count; ++index) {
        const auto frame = profiler::frame_at(index);
        scale = std::max({ scale, frame.script_ms, frame.engine_interval_ms.value_or(0.f) });
    }

    const auto point = [=](int index, float ms) {
        const float y_pad = theme::space::strip_pad;
        return ImVec2 { origin.x + pad + static_cast<float>(index) * step, end_y - y_pad - (k_chart_height - 2.f * y_pad) * ms / scale };
    };

    auto previous = column_sample(0, columns, count);
    if(columns == 1) {
        draw->AddCircleFilled(point(0, previous.lua_ms), 2.f, script_color);
    }
    for(int column = 1; column < columns; ++column) {
        const auto sample = column_sample(column, columns, count);
        if(previous.engine_interval && sample.engine_interval) {
            draw->AddLine(point(column - 1, *previous.engine_interval), point(column, *sample.engine_interval), interval_color);
        }
        draw->AddLine(point(column - 1, previous.lua_ms), point(column, sample.lua_ms), script_color);
        previous = sample;
    }

    const int selected_column = ((selected + 1) * columns - 1) / count;
    const float selected_x = point(selected_column, 0.f).x;
    draw->AddLine(ImVec2 { selected_x, origin.y }, ImVec2 { selected_x, end_y }, paint::to_u32(theme::text_muted));

    if(pointer.hovered) {
        const float offset = (ImGui::GetMousePos().x - origin.x - pad) / step;
        const int column = std::clamp(static_cast<int>(std::round(offset)), 0, columns - 1);
        const int index = column_sample(column, columns, count).peak_index;
        const auto frame = profiler::frame_at(index);
        ImGui::BeginTooltip();
        ImGui::Text("Frame %u", frame.number);
        if(frame.engine_interval_ms) {
            ImGui::Text("Engine frame %.2f ms", *frame.engine_interval_ms);
        }
        ImGui::Text("Lua callbacks %.3f ms", frame.script_ms);
        ImGui::EndTooltip();
        if(pointer.left_down) {
            profiler::stop();
            g_selected_frame = index;
        }
    }
}

void draw_frame_slider(int count)
{
    g_frame_slider.set_range(0.f, static_cast<float>(count - 1));
    g_frame_slider.set_value(static_cast<float>(g_selected_frame));
    g_frame_slider.update();
    if(g_frame_slider.changed()) {
        g_selected_frame = static_cast<int>(std::round(g_frame_slider.value()));
    }
}

void draw_frame_times(const profiler::frame_sample& frame)
{
    ImGui::Text("Frame %u", frame.number);
    ImGui::SameLine();
    if(frame.engine_interval_ms) {
        ImGui::Text("Engine %.2f ms", *frame.engine_interval_ms);
        ImGui::SameLine();
    }
    ImGui::TextColored(theme::accent_primary, "Lua %.3f ms", frame.script_ms);

    if(frame.present_interval_ms) {
        ImGui::Text("Present interval %.2f ms", *frame.present_interval_ms);
    }
    else {
        ImGui::TextDisabled("Present interval unavailable");
    }
    ImGui::SameLine();
    if(frame.present_call_ms) {
        ImGui::Text("Present call %.2f ms", *frame.present_call_ms);
    }
    else {
        ImGui::TextDisabled("Present unavailable");
    }
}

bool begin_metrics(const char* id, const char* label, bool mean)
{
    const int columns = mean ? 4 : 3;
    if(!ImGui::BeginTable(id, columns)) {
        return false;
    }

    ImGui::TableSetupColumn(label, ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Calls", ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn("Total (ms)", ImGuiTableColumnFlags_WidthFixed);
    if(mean) {
        ImGui::TableSetupColumn("Mean (ms)", ImGuiTableColumnFlags_WidthFixed);
    }
    ImGui::TableNextRow();
    ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, paint::to_u32(theme::surface_soft));
    for(int col = 0; col < columns; ++col) {
        ImGui::TableSetColumnIndex(col);
        ImGui::TextColored(theme::text_secondary, "%s", ImGui::TableGetColumnName(col));
    }
    return true;
}

void draw_metric(const char* label, profiler::callback_sample sample)
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::TextUnformatted(label);
    ImGui::TableSetColumnIndex(1);
    ImGui::Text("%u", sample.calls);
    ImGui::TableSetColumnIndex(2);
    ImGui::Text("%.3f", sample.ms);
}

void draw_callbacks(const profiler::script_sample& script)
{
    if(!begin_metrics("##profiler_callbacks", "Callback", true)) {
        return;
    }
    for(int kind = 0; kind < tw::lua::k_callback_count; ++kind) {
        const auto& sample = script.callbacks[kind];
        if(sample.calls == 0) {
            continue;
        }

        draw_metric(tw::lua::callback_name(static_cast<tw::lua::callback>(kind)), sample);
        ImGui::TableSetColumnIndex(3);
        ImGui::Text("%.4f", sample.ms / static_cast<float>(sample.calls));
    }
    ImGui::EndTable();
}

void draw_script_row(const profiler::script_sample& script, float value_width, bool selected)
{
    const auto* entry = tw::lua::registry::find(script.owner);
    const char* name = entry != nullptr ? entry->name.c_str() : "Unavailable script";
    const auto pos = ImGui::GetCursorScreenPos();
    const float row_height = ImGui::GetTextLineHeight() + theme::space::strip_pad * 2.f;
    const ImRect bounds { pos, { pos.x + ImGui::GetContentRegionAvail().x, pos.y + row_height } };

    ImGui::PushID(script.owner);
    const auto pointer = kit::interact(bounds, ImGui::GetID("##profiler_script"));
    ImGui::PopID();
    if(!pointer.visible) {
        return;
    }
    if(pointer.clicked) {
        g_selected_script = script.owner;
    }
    if(entry != nullptr && pointer.hovered) {
        ImGui::SetTooltip("%s", entry->file.c_str());
    }

    auto* const draw = ImGui::GetWindowDrawList();
    paint::row_background(draw, bounds.Min, bounds.Max, pointer.hovered ? 1.f : 0.f, selected || pointer.clicked ? 1.f : 0.f);
    const float text_y = pos.y + theme::space::strip_pad;
    const float left = pos.x + theme::space::list_pad;
    const float value_x = std::max(left, bounds.Max.x - value_width - theme::space::list_pad);
    const auto fg = paint::to_u32(theme::text_primary);
    paint::add_text_ellipsis(draw, { left, text_y }, value_x - theme::space::list_pad, fg, name);
    char value[32];
    std::snprintf(value, sizeof(value), "%.3f", script.total_ms);
    paint::add_text_ellipsis(draw, { value_x, text_y }, bounds.Max.x - theme::space::list_pad, fg, value);
}

void draw_scripts(std::span<const profiler::script_sample> scripts)
{
    if(scripts.empty()) {
        ImGui::TextDisabled("No Lua callbacks in this frame.");
        return;
    }

    g_sorted_scripts.clear();
    for(const auto& script : scripts) {
        g_sorted_scripts.push_back(&script);
    }
    std::ranges::sort(g_sorted_scripts, std::greater {}, &profiler::script_sample::total_ms);

    const auto chosen = std::ranges::find(scripts, g_selected_script, &profiler::script_sample::owner);
    const auto& selected = chosen != scripts.end() ? *chosen : *g_sorted_scripts.front();
    constexpr char k_total_label[] = "Total (ms)";
    const float value_width = ImGui::CalcTextSize(k_total_label).x;
    paint::label_row("Script", { value_width + theme::space::list_pad, ImGui::GetTextLineHeight() });
    ImGui::TextColored(theme::text_secondary, "%s", k_total_label);
    for(const auto* script : g_sorted_scripts) {
        draw_script_row(*script, value_width, script->owner == selected.owner);
    }

    const auto updated = std::ranges::find(scripts, g_selected_script, &profiler::script_sample::owner);
    draw_callbacks(updated != scripts.end() ? *updated : selected);
}

void open_d3d_options()
{
    g_d3d_choices.assign(1, -1);
    std::vector<list_item_content> items { { "Off" } };
    const int count = tw::lua::registry::count();
    for(int owner = 0; owner < count; ++owner) {
        const auto* script = tw::lua::registry::find(owner);
        if(script != nullptr && script->enabled && script->requires_direct3d()) {
            g_d3d_choices.push_back(owner);
            items.push_back({ script->name });
        }
    }
    const auto selected = std::ranges::find(g_d3d_choices, g_d3d_owner);
    g_d3d_list.set_items(items);
    g_d3d_list.set_selected(selected != g_d3d_choices.end() ? static_cast<int>(selected - g_d3d_choices.begin()) : 0);
    g_d3d_popup.open_at(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
}

void draw_d3d_options()
{
    const auto* entry = tw::lua::registry::find(g_d3d_owner);
    const char* name = entry != nullptr ? entry->name.c_str() : "Off";
    if(g_d3d_choice_name != name) {
        g_d3d_choice_name = name;
        g_d3d_choice_label = paint::fit_text(name, g_d3d_choice.size().x - 2.f * theme::space::list_pad);
    }

    g_d3d_choice.set_enabled(!profiler::recording());
    paint::label_row("D3D details", g_d3d_choice.size());
    g_d3d_choice.update(g_d3d_choice_label.c_str());
    if(g_d3d_choice.hovered() && g_d3d_choice_label != g_d3d_choice_name) {
        ImGui::SetTooltip("%s", name);
    }
    if(g_d3d_choice.clicked()) {
        open_d3d_options();
    }
    if(g_d3d_popup.opened()) {
        g_d3d_popup.begin();
        g_d3d_list.set_enabled(!profiler::recording());
        g_d3d_list.update();
        if(g_d3d_list.selection_changed()) {
            g_d3d_owner = g_d3d_choices[g_d3d_list.selected_index()];
            g_d3d_popup.close();
        }
        g_d3d_popup.end();
    }
}

void draw_d3d_details(const profiler::d3d_sample& details, std::span<const profiler::script_sample> scripts)
{
    const auto* script = tw::lua::registry::find(details.owner);
    ImGui::Spacing();
    ImGui::Text("Direct3D - %s", script != nullptr ? script->name.c_str() : "Unavailable script");

    if(!begin_metrics("##profiler_d3d", "Operation", false)) {
        return;
    }

    const auto sample_for = [&details](profile_operation operation) {
        return details.operations[static_cast<std::size_t>(operation)];
    };

    float measured_ms = 0.f;
    for(const auto& row : k_callback_operations) {
        const auto sample = sample_for(row.operation);
        if((row.operation == profile_operation::batch_constants || row.operation == profile_operation::instance_upload
               || row.operation == profile_operation::instance_submit)
            && sample.calls == 0) {
            continue;
        }
        measured_ms += sample.ms;
        draw_metric(row.label, sample);
    }
    const auto script_sample = std::ranges::find(scripts, details.owner, &profiler::script_sample::owner);
    if(script_sample != scripts.end()) {
        const auto postprocess = script_sample->callbacks[static_cast<std::size_t>(tw::lua::callback::dx_postprocess)];
        draw_metric("Other on_postprocess time", { std::max(postprocess.ms - measured_ms, 0.f), postprocess.calls });
    }
    draw_metric("After Lua - callback cleanup", sample_for(profile_operation::callback_cleanup));

    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::TextColored(theme::text_secondary, "Shared postprocess queue");
    for(const auto& row : k_shared_operations) {
        draw_metric(row.label, sample_for(row.operation));
    }

    ImGui::EndTable();
}
} // namespace

namespace tw::lua::profiler
{
void draw() noexcept
{
    const int count = frame_count();
    const bool running = recording();
    const bool available = running || tw::engine::frame::started();
    g_record.set_enabled(available);
    g_record.update(running ? "Stop" : "Record");
    if(g_record.clicked()) {
        if(running) {
            stop();
            g_selected_frame = slowest_frame();
        }
        else {
            g_d3d_popup.close();
            g_start_failed = !start(tw::lua::registry::count(), g_d3d_owner);
            if(!g_start_failed) {
                g_selected_frame = 0;
                g_frame_slider.set_label("Sample");
                return;
            }
        }
    }
    if(count > 0) {
        if(!recording()) {
            ImGui::SameLine();
            g_slowest.update("Slowest frame");
            if(g_slowest.clicked()) {
                g_selected_frame = slowest_frame();
            }
            ImGui::SameLine();
            g_peak_lua.update("Peak Lua");
            if(g_peak_lua.clicked()) {
                g_selected_frame = peak_lua_frame();
            }
        }
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(theme::text_muted, "%.1f s", history_seconds());
        if(ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%d recorded frames", count);
        }
    }

    if(!available) {
        paint::paragraph("Waiting for the engine frame clock.", theme::text_muted);
    }
    if(g_start_failed) {
        paint::paragraph("Could not allocate profiler history.", theme::text_error);
    }
    draw_d3d_options();
    if(count == 0) {
        paint::paragraph(recording() ? "Waiting for a completed gameplay or menu frame." : "Record to inspect recent Lua timings.",
            theme::text_muted);
        return;
    }

    draw_chart(count, recording() ? count - 1 : g_selected_frame);
    ImGui::TextColored(theme::text_secondary, "Engine frame");
    ImGui::SameLine();
    ImGui::TextColored(theme::accent_primary, "Lua callbacks");
    if(!recording() && count > 1) {
        draw_frame_slider(count);
    }

    const int selected = recording() ? count - 1 : g_selected_frame;
    const auto frame = frame_at(selected);
    draw_frame_times(frame);
    if(frame.untracked_scripts != 0) {
        ImGui::TextColored(theme::text_warning, "%d script slots outside recording capacity.", frame.untracked_scripts);
    }
    draw_scripts(frame.scripts);
    if(const auto* details = d3d_at(selected); details != nullptr) {
        draw_d3d_details(*details, frame.scripts);
    }
}
} // namespace tw::lua::profiler
