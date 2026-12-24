#pragma once

namespace tw::engine
{
// The caller must know the concrete channel layout and ensure the field is readable.
// Copying its bytes also permits fields at unaligned offsets.
template<typename T>
    requires std::is_trivial_v<T>
[[nodiscard]] T channel_field(const A3d_Channel* channel, std::size_t offset) noexcept
{
    T value;
    std::memcpy(&value, reinterpret_cast<const std::byte*>(channel) + offset, sizeof(value));
    return value;
}
} // namespace tw::engine
