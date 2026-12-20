#pragma once

class A3d_ChannelGroup;

namespace tw::lua::d3d_pass
{
enum class kind { unknown, main, radial, reflection, bloom };

using road_callback = void (*)() noexcept;
void refresh(bool wanted, road_callback after_road = nullptr) noexcept;
void forget_group(A3d_ChannelGroup* group) noexcept;
void clear() noexcept;
[[nodiscard]] kind current() noexcept;
[[nodiscard]] bool allows_mask_capture() noexcept;
[[nodiscard]] bool allows_postprocess() noexcept;
} // namespace tw::lua::d3d_pass
