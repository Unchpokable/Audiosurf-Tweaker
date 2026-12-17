#include "pch.hxx"

#include "lua/lua_config.hxx"

#include "framework/wire_text.hxx"

#include "lua/lua_script.hxx"

#include "plugin/diagnostics.hxx"
#include "plugin/paths.hxx"

namespace
{
constexpr std::string_view k_script_prefix = "script.";
constexpr std::string_view k_approval_prefix = "approval.";

std::filesystem::path g_path;
std::filesystem::path g_pending_path;
bool g_unsaved = false;

// Only the scripts that differ from the default. See the header: absence means enabled.
std::vector<std::string> g_disabled;
std::map<std::string, std::string, std::less<>> g_approvals;
std::vector<std::string> g_engine_lines;

// The order the user put the scripts in, top first, exactly as the `order=` lines gave it - including
// names with no file behind them, which are lua_registry's to skip. Empty until the user has reordered
// anything at all: then nobody chose an order, and the registry's default (by name) is the order.
std::vector<std::string> g_order;

// 0 means "not in the file", which is what engine::state reads as "use the default". Kept as the
// raw value rather than resolved here so that save() writes back exactly what was read, and a file
// with no such line stays a file with no such line.
int g_settle_frames = 0;
int g_settle_ms = 0;

int parse_int(std::string_view text) noexcept
{
    int value = 0;
    const auto* const end = text.data() + text.size();
    const std::from_chars_result result = std::from_chars(text.data(), end, value);

    return result.ec == std::errc {} && result.ptr == end ? value : 0;
}

std::string_view trim(std::string_view text) noexcept
{
    while(!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r')) {
        text.remove_prefix(1);
    }
    while(!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) {
        text.remove_suffix(1);
    }

    return text;
}

bool listed(std::string_view file) noexcept
{
    return std::ranges::find(g_disabled, file) != g_disabled.end();
}
} // namespace

namespace tw::lua::config
{
void load(const std::filesystem::path& path)
{
    g_path = path;
    g_pending_path = path;
    g_pending_path += L".pending";
    g_unsaved = false;
    g_disabled.clear();
    g_approvals.clear();
    g_engine_lines.clear();
    g_order.clear();
    g_settle_frames = 0;
    g_settle_ms = 0;

    std::ifstream file { g_pending_path };
    if(!file.is_open()) {
        std::error_code error;
        if(std::filesystem::exists(g_pending_path, error) || error) {
            return;
        }
        file.open(g_path);
    }
    if(!file.is_open()) {
        // No file is the normal first run, and unlike the skybox's config there is nothing useful to
        // write out: an empty disabled-set is exactly what "no file" already means.
        return;
    }

    std::string line;
    while(std::getline(file, line)) {
        const std::string_view trimmed = trim(line);
        if(trimmed.empty() || trimmed.front() == '#') {
            continue;
        }

        // A script file name can contain '='. All other keys use the first separator.
        const auto eq = trimmed.starts_with(k_script_prefix) ? trimmed.rfind('=') : trimmed.find('=');
        if(eq == std::string_view::npos) {
            continue;
        }

        const std::string_view key = trim(trimmed.substr(0, eq));
        const std::string_view value = trim(trimmed.substr(eq + 1));

        if(key.starts_with("engine.")) {
            // Keep engine settings verbatim, including keys this plugin version does not use.
            g_engine_lines.push_back(line);
            if(key == "engine.settle_frames") {
                g_settle_frames = parse_int(value);
            }
            else if(key == "engine.settle_ms") {
                g_settle_ms = parse_int(value);
            }
            continue;
        }

        // A name twice is a hand edit gone wrong; the first place wins, as it would reading top down.
        if(key == "order") {
            if(!value.empty() && std::ranges::find(g_order, value) == g_order.end()) {
                g_order.emplace_back(value);
            }
            continue;
        }

        if(key.starts_with(k_approval_prefix) && key.size() > k_approval_prefix.size()) {
            std::string name = tw::framework::wire::percent_decode(key.substr(k_approval_prefix.size()));
            const auto is_control = [](unsigned char ch) {
                return ch < 32;
            };
            if(!name.ends_with(".lua") || name.find_first_of("<>:\"/\\|?*") != std::string::npos
                || std::ranges::any_of(name, is_control)) {
                continue;
            }
            auto [entry, inserted] = g_approvals.try_emplace(std::move(name), tw::lua::valid_sha256(value) ? value : "");
            // Multiple hashes for one name make the approval ambiguous and force revocation.
            if(!inserted) {
                entry->second.clear();
            }
            continue;
        }

        if(!key.starts_with(k_script_prefix)) {
            continue;
        }

        const std::string_view name = key.substr(k_script_prefix.size());
        if(name.empty()) {
            continue;
        }

        if((value == "0" || value == "false" || value == "off") && !listed(name)) {
            g_disabled.emplace_back(name);
        }
    }

    TW_LOG_INFO("lua_config: loaded '{}' ({} script(s) disabled, {} in a set order)",
        tw::plugin::paths::to_utf8(g_path),
        g_disabled.size(),
        g_order.size());
}

bool save()
{
    g_unsaved = true;
    if(g_path.empty()) {
        return false;
    }

    auto temp = g_path;
    temp += std::format(L".{}.tmp", ::GetCurrentProcessId());
    std::ofstream file { temp, std::ios::trunc };
    if(!file.is_open()) {
        TW_LOG_WARNING("lua_config: cannot write '{}'", tw::plugin::paths::to_utf8(g_path));
        return false;
    }

    file << "# Disabled scripts and approvals for individual versions of scripts.\n";
    for(const std::string& name : g_disabled) {
        file << "script." << name << "=0\n";
    }
    for(const auto& [name, hash] : g_approvals) {
        file << k_approval_prefix << tw::framework::wire::percent_encode(name) << '=' << hash << '\n';
    }

    // Only once somebody chose an order. Before that the file says nothing about order, and the
    // default - by file name - is not written down as if it were a choice.
    if(!g_order.empty()) {
        file << "\n# The order scripts run in, top first. Set by dragging rows in the Scripts tab;\n";
        file << "# scripts not listed run after these, by file name.\n";
        for(const std::string& name : g_order) {
            file << "order=" << name << "\n";
        }
    }

    if(!g_engine_lines.empty()) {
        file << "\n# How long the set of loaded channel groups must stand still before scripts run.\n";
        file << "# Both settle conditions apply. Delete a settle line to go back to its built-in value.\n";
        for(const auto& line : g_engine_lines) {
            file << line << '\n';
        }
    }

    file.close();
    if(!file || !::MoveFileExW(temp.c_str(), g_pending_path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::error_code error;
        std::filesystem::remove(temp, error);
        TW_LOG_WARNING("lua_config: cannot replace '{}'", tw::plugin::paths::to_utf8(g_path));
        return false;
    }

    // Both readers prefer the committed snapshot while scripts.cfg is locked by another process.
    (void)::MoveFileExW(g_pending_path.c_str(), g_path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    g_unsaved = false;
    return true;
}

bool has_unsaved_changes() noexcept
{
    return g_unsaved;
}

int settle_frames() noexcept
{
    return g_settle_frames;
}

int settle_ms() noexcept
{
    return g_settle_ms;
}

bool enabled(std::string_view file) noexcept
{
    return !listed(file);
}

std::span<const std::string> order() noexcept
{
    return g_order;
}

void set_order(std::vector<std::string> files)
{
    g_order = std::move(files);
}

std::optional<std::string_view> approval(std::string_view file)
{
    const auto entry = g_approvals.find(file);
    return entry == g_approvals.end() ? std::nullopt : std::optional<std::string_view> { entry->second };
}

bool revoke_absent(std::span<const std::string> present)
{
    const auto removed = std::erase_if(g_approvals, [present](const auto& entry) {
        if(std::ranges::find(present, entry.first) != present.end()) {
            return false;
        }
        if(!listed(entry.first)) {
            g_disabled.push_back(entry.first);
        }
        return true;
    });

    return (removed == 0 && !g_unsaved) || save();
}

void set_enabled(std::string_view file, bool value, std::string_view approved_hash)
{
    if(value && tw::lua::valid_sha256(approved_hash)) {
        g_approvals.insert_or_assign(std::string { file }, approved_hash);
    }
    else {
        g_approvals.erase(std::string { file });
    }

    if(value) {
        std::erase(g_disabled, std::string { file });
    }
    else if(!listed(file)) {
        g_disabled.emplace_back(file);
    }
}
} // namespace tw::lua::config
