#pragma once

#include <string>
#include <string_view>

// The percent-codec L3 string tokens travel in (Docs/Internal/overlay-protocol.md, L3): tokens are
// space-separated with no quoting, so anything carrying spaces or punctuation - skin names, song
// titles, artists, playlist names - is percent-encoded UTF-8.
//
// The same codec serves overlay IPC and the script approval keys in scripts.cfg.
// The encoding matches C#'s Uri.EscapeDataString on the host.
namespace tw::framework::wire
{
// Escapes everything outside RFC 3986's unreserved set (A-Z a-z 0-9 - _ . ~), which is the same set
// Uri.EscapeDataString leaves alone. Uppercase hex, matching it too.
[[nodiscard]] std::string percent_encode(std::string_view text);

// Tolerant by design: a stray '%' that is not followed by two hex digits is passed through as a
// literal rather than dropped, so a malformed token degrades to slightly wrong text instead of
// truncating the message.
[[nodiscard]] std::string percent_decode(std::string_view text);

// First diagnostic line, clipped before encoding without splitting a UTF-8 sequence.
[[nodiscard]] std::string_view first_line(std::string_view text, std::size_t limit = 400) noexcept;
} // namespace tw::framework::wire
