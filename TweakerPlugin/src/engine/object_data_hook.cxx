#include "pch.hxx"

#include "engine/object_data_hook.hxx"

#include "engine/engine_control.hxx"

#include "framework/detour_transaction.hxx"

#include "plugin/diagnostics.hxx"

namespace
{
namespace hook = tw::engine::object_data_hook;
namespace detour = tw::framework::detour;

// Surface selects the geometry receiver at runtime, sometimes through a ChannelSwitch.
// Hook the slot 22 implementation shared by ObjectData and Tune_Wall so callers can scope
// rendering through the outer CallChannel shim without tracking each geometry receiver. See lua-dx-re-report.md §10.2.
constexpr wchar_t k_module_name[] = L"21A8923D-B908-4104-AE88-B6718D8A8678.dll";
constexpr char k_stream_export[] = "?StreamVertexData@Aco_DX8_ObjectDataChannel@@UAEXXZ";
constexpr unsigned k_retry_frames = 120;

HMODULE g_module = nullptr;
hook::stream_fn o_stream_vertex_data = nullptr;
hook::wrapper_fn g_wrapper = nullptr;
unsigned g_frames_until_retry = 0;
bool g_reported_failure = false;

void __fastcall hk_stream_vertex_data(A3d_Channel* channel, void* edx)
{
    if(g_wrapper != nullptr) {
        g_wrapper(channel, edx, o_stream_vertex_data);
    }
    else {
        o_stream_vertex_data(channel, edx);
    }
}

bool attach() noexcept
{
    HMODULE module = nullptr;
    if(!::GetModuleHandleExW(0, k_module_name, &module)) {
        return false;
    }

    o_stream_vertex_data = reinterpret_cast<hook::stream_fn>(::GetProcAddress(module, k_stream_export));
    if(o_stream_vertex_data == nullptr || !detour::attach({
            { reinterpret_cast<void**>(&o_stream_vertex_data), reinterpret_cast<void*>(&hk_stream_vertex_data) },
        })) {
        o_stream_vertex_data = nullptr;
        ::FreeLibrary(module);
        return false;
    }

    g_module = module;
    return true;
}

bool detach() noexcept
{
    if(!detour::detach({
            { reinterpret_cast<void**>(&o_stream_vertex_data), reinterpret_cast<void*>(&hk_stream_vertex_data) },
        })) {
        return false;
    }

    ::FreeLibrary(std::exchange(g_module, nullptr));
    o_stream_vertex_data = nullptr;
    return true;
}

void update() noexcept
{
    const bool requested = g_wrapper != nullptr;
    if(requested == (g_module != nullptr)) {
        return;
    }

    if(g_frames_until_retry > 0) {
        --g_frames_until_retry;
        return;
    }

    if(requested ? attach() : detach()) {
        g_reported_failure = false;
        return;
    }

    g_frames_until_retry = k_retry_frames;
    if(!std::exchange(g_reported_failure, true)) {
        TW_LOG_WARNING("object_data_hook: could not {} StreamVertexData, will retry", requested ? "attach" : "detach");
    }
}
} // namespace

namespace tw::engine::object_data_hook
{
void initialize() noexcept
{
    control::subscribe_pre(&update);
}

void request(wrapper_fn wrapper) noexcept
{
    if(g_wrapper != wrapper) {
        g_wrapper = wrapper;
        g_frames_until_retry = 0;
        g_reported_failure = false;
    }
}

bool retrying_attach() noexcept
{
    return g_wrapper != nullptr && g_module == nullptr && g_frames_until_retry > 0;
}
} // namespace tw::engine::object_data_hook
