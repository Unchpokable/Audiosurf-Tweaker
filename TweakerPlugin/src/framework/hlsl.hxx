#pragma once

namespace tw::framework::hlsl
{
// Numeric values are shared with the shader FFI in lua/prelude/direct3d.lua.
enum class profile { pixel_3 = 0, vertex_3 = 1, pixel_2 = 2 };

struct result {
    std::vector<std::byte> bytecode;
    std::string diagnostics;
};

[[nodiscard]] const char* profile_name(profile target) noexcept;
[[nodiscard]] bool available() noexcept;
[[nodiscard]] std::string_view backend_name() noexcept;
[[nodiscard]] result compile(std::string_view source, const char* label, profile target, ID3DInclude* includes);
} // namespace tw::framework::hlsl
