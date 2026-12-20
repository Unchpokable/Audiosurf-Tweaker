#include "pch.hxx"

#include "lua/lua_script.hxx"

#include "plugin/paths.hxx"

namespace
{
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
} // namespace

namespace tw::lua
{
const char* callback_name(callback kind) noexcept
{
    switch(kind) {
    case callback::frame:
        return "on_frame";
    case callback::tick:
        return "on_tick";
    case callback::post_tick:
        return "on_post_tick";
    case callback::call:
        return "on_call";
    case callback::ready:
        return "on_ready";
    case callback::state:
        return "on_state";
    case callback::group:
        return "on_group";
    case callback::unload:
        return "on_unload";
    case callback::ui:
        return "on_change";
    case callback::dx_frame:
        return "tw.dx.on_frame";
    case callback::dx_draw:
        return "tw.dx.object3d_ch:on_draw";
    case callback::dx_geometry:
        return "tw.dx.object3d_ch:on_geometry";
    case callback::dx_postprocess:
        return "tw.dx.object3d_ch:on_postprocess";
    }

    return "callback";
}

const char* state_name(script_state state) noexcept
{
    switch(state) {
    case script_state::off:
        return "off";
    case script_state::failed:
        return "failed";
    case script_state::suspended:
        return "suspended";
    case script_state::waiting:
        return "waiting";
    case script_state::running:
        return "running";
    case script_state::missing:
        return "missing";
    }

    return "";
}

// Scanning stops at the first line that is neither blank nor a comment - the header is a header, and
// a stray `@author` in a comment three hundred lines down is not metadata.
bool read_source(const std::filesystem::path& path, std::string& source) noexcept
{
    std::ifstream file { path, std::ios::binary | std::ios::ate };
    const std::streamoff size = file.tellg();
    if(size < 0 || static_cast<std::uintmax_t>(size) > source.max_size() || !file.seekg(0)) {
        source.clear();
        return false;
    }

    source.resize(static_cast<std::size_t>(size));
    if(!file.read(source.data(), size) || file.peek() != std::char_traits<char>::eof() || file.bad()) {
        source.clear();
        return false;
    }

    return true;
}

std::string sha256(std::string_view source)
{
    if(source.size() > ULONG_MAX) {
        return {};
    }

    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
        return {};
    }

    std::array<unsigned char, 32> digest {};
    const NTSTATUS result = BCryptHash(algorithm, nullptr, 0,
        reinterpret_cast<PUCHAR>(const_cast<char*>(source.data())), static_cast<ULONG>(source.size()),
        digest.data(), static_cast<ULONG>(digest.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if(result < 0) {
        return {};
    }

    constexpr std::string_view digits = "0123456789abcdef";
    std::string hash;
    hash.reserve(digest.size() * 2);
    for(unsigned char byte : digest) {
        hash.push_back(digits[byte >> 4]);
        hash.push_back(digits[byte & 15]);
    }

    return hash;
}

bool valid_sha256(std::string_view hash) noexcept
{
    return hash.size() == 64 && hash.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

void read_header(script& entry) noexcept
{
    std::string source;
    (void)read_source(entry.path, source);
    read_header(entry, source);
}

void read_header(script& entry, std::string_view source) noexcept
{
    entry.name = tw::plugin::paths::to_utf8(entry.path.stem());
    entry.author.clear();
    entry.version.clear();
    entry.description.clear();
    entry.api = 0;
    entry.requirements = script_requirement::none;
    entry.requirement_error.clear();

    if(source.starts_with("\xEF\xBB\xBF")) {
        source.remove_prefix(3);
    }

    while(!source.empty()) {
        const auto newline = source.find_first_of("\r\n");
        std::string_view text = trim(source.substr(0, newline));
        source.remove_prefix(newline == std::string_view::npos ? source.size() : newline + 1);

        if(text.empty()) {
            continue;
        }
        if(!text.starts_with("--")) {
            break;
        }

        text.remove_prefix(2);
        while(!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '-')) {
            text.remove_prefix(1);
        }

        if(text.empty() || text.front() != '@') {
            continue;
        }
        text.remove_prefix(1);

        const auto space = text.find_first_of(" \t");
        const std::string_view key = text.substr(0, space);
        const std::string_view value = space == std::string_view::npos ? std::string_view {} : trim(text.substr(space + 1));
        if(key == "requires") {
            if(value == k_direct3d_requirement) {
                entry.requirements = script_requirement::direct3d;
            }
            else if(entry.requirement_error.empty()) {
                entry.requirement_error = value.empty() ? "@requires must name a capability"
                                                        : std::format("Unknown script capability '{}'", value);
            }
            continue;
        }

        if(value.empty()) {
            continue;
        }

        if(key == "name") {
            entry.name.assign(value);
        }
        else if(key == "author") {
            entry.author.assign(value);
        }
        else if(key == "version") {
            entry.version.assign(value);
        }
        else if(key == "description") {
            entry.description.assign(value);
        }
        else if(key == "api") {
            // Written by twllink from the project's "api" (lua-engine-fix-roadmap.md §9.4). Anything
            // that is not a whole number is ignored rather than refused: a hand-written header is free
            // text, and a typo in it should not stop a script that would otherwise run.
            int api = 0;
            const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), api);
            if(ec == std::errc {} && end == value.data() + value.size() && api > 0) {
                entry.api = api;
            }
        }
    }
}

void reset_health(script& entry) noexcept
{
    entry.health = script_health {};
}
} // namespace tw::lua
