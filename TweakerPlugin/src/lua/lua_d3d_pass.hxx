#pragma once

#include <cstddef>
#include <string_view>

class A3d_Channel;
class A3d_ChannelGroup;

namespace tw::lua::d3d_pass
{
enum class kind { unknown, main, radial, reflection, bloom };

using route_id = std::size_t;
inline constexpr route_id k_no_route = static_cast<route_id>(-1);

struct postprocess_callbacks {
    void (*dispatch)(route_id) noexcept = nullptr;
    void (*finish_world)() noexcept = nullptr;
};

enum class mesh_capture_policy { none, overlay, replace };

void refresh(bool wanted, postprocess_callbacks postprocess = {}) noexcept;
void forget_group(A3d_ChannelGroup* group) noexcept;
void clear() noexcept;
[[nodiscard]] kind current() noexcept;
[[nodiscard]] bool allows_mask_capture() noexcept;
[[nodiscard]] std::size_t postprocess_route_count() noexcept;
[[nodiscard]] route_id current_postprocess_route() noexcept;
[[nodiscard]] mesh_capture_policy mesh_policy(route_id route, A3d_Channel* object, A3d_Channel* geometry,
    std::string_view geometry_group, int geometry_index) noexcept;
} // namespace tw::lua::d3d_pass
