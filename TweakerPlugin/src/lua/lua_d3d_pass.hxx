#pragma once

class A3d_ChannelGroup;

namespace tw::lua::d3d_pass
{
enum class kind { unknown, main, radial, reflection, bloom };

void refresh(bool wanted) noexcept;
void forget_group(A3d_ChannelGroup* group) noexcept;
void clear() noexcept;
[[nodiscard]] kind current() noexcept;
} // namespace tw::lua::d3d_pass
