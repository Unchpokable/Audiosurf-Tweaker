#include "pch.hxx"

#include "lua/lua_shader.hxx"

#include "framework/hlsl.hxx"

#include "lua/lua_d3d.hxx"
#include "lua/lua_registry.hxx"
#include "lua/lua_storage.hxx"

#include "plugin/bg_work.hxx"

namespace
{
namespace hlsl = tw::framework::hlsl;
namespace bg_work = tw::plugin::bg_work;
namespace storage = tw::lua::storage;

// FFI status values are shared with lua/prelude/direct3d.lua.
enum class status : int { pending = 0, ready = 1, failed = 2, cancelled = 3 };

enum class submission_error : int {
    access_denied = -1,
    invalid_input = -2,
    job_limit = -3,
    invalid_storage_name = -4,
    compiler_busy = -5,
    dispatch_failed = -6,
};

struct job {
    int owner;
    hlsl::profile profile;
    bg_work::task<hlsl::result> task;
    std::vector<DWORD> words;
    std::string diagnostics;
    status state = status::pending;
    bool discarded = false;
    tw::lua::shader::binding shader;
    std::optional<HRESULT> upload;

    void release() noexcept
    {
        shader = {};
        upload.reset();
    }
};

constexpr std::size_t k_max_jobs = 64;
constexpr int k_max_owner_jobs = 8;
constexpr int k_max_running = 8;

int g_last_id = 0;
std::atomic<int> g_running = 0;
bool g_discarded = false;
std::unordered_map<int, std::unique_ptr<job>> g_jobs;

bool has_access(int owner) noexcept
{
    return tw::lua::api::tw_dx_access(owner) && tw::lua::registry::find(owner)->api >= tw::lua::k_direct3d_shader_api;
}

job* find(int owner, int id) noexcept
{
    const auto it = g_jobs.find(id);
    return it != g_jobs.end() && !it->second->discarded && it->second->owner == owner ? it->second.get() : nullptr;
}

void collect(job& entry)
{
    auto result = entry.task.take();
    if(!result) {
        return;
    }

    entry.diagnostics = std::move(result->diagnostics);
    if(result->bytecode.empty() || result->bytecode.size() % sizeof(DWORD) != 0) {
        if(entry.diagnostics.empty()) {
            entry.diagnostics = "D3DCompile returned no valid bytecode";
        }
        entry.state = status::failed;
        return;
    }

    entry.words.resize(result->bytecode.size() / sizeof(DWORD));
    std::memcpy(entry.words.data(), result->bytecode.data(), result->bytecode.size());
    entry.state = status::ready;
}

HRESULT upload(job& entry, IDirect3DDevice9* device, tw::lua::shader::binding& result) noexcept
{
    if(entry.state != status::ready) {
        return entry.state == status::pending ? E_PENDING : E_FAIL;
    }

    if(!entry.upload.has_value()) {
        const auto release = [](auto* shader) {
            if(shader != nullptr) {
                shader->Release();
            }
        };
        try {
            if(entry.profile == hlsl::profile::vertex_3) {
                IDirect3DVertexShader9* shader = nullptr;
                entry.upload = device->CreateVertexShader(entry.words.data(), &shader);
                if(SUCCEEDED(*entry.upload)) {
                    entry.shader.vertex = { shader, release };
                }
            }
            else {
                IDirect3DPixelShader9* shader = nullptr;
                entry.upload = device->CreatePixelShader(entry.words.data(), &shader);
                if(SUCCEEDED(*entry.upload)) {
                    entry.shader.pixel = { shader, release };
                }
            }
        }
        catch(const std::bad_alloc&) {
            entry.upload = E_OUTOFMEMORY;
        }
    }
    result = entry.shader;
    return *entry.upload;
}
} // namespace

namespace tw::lua::shader
{
void drop_owner(int owner) noexcept
{
    std::erase_if(g_jobs, [owner](const auto& pair) {
        return pair.second->owner == owner;
    });
}

void clear() noexcept
{
    g_jobs.clear();
}

void purge_discarded() noexcept
{
    if(std::exchange(g_discarded, false)) {
        std::erase_if(g_jobs, [](const auto& entry) {
            return entry.second->discarded;
        });
    }
}

void unbind_device() noexcept
{
    for(auto& pair : g_jobs) {
        pair.second->release();
    }
}

void device_reset() noexcept
{
    for(auto& pair : g_jobs) {
        auto& entry = *pair.second;
        if(entry.upload && FAILED(*entry.upload)) {
            entry.release();
        }
    }
}

HRESULT prepare(int owner, int id, IDirect3DDevice9* device, binding& result) noexcept
{
    auto* const entry = has_access(owner) ? find(owner, id) : nullptr;
    return entry != nullptr ? upload(*entry, device, result) : E_HANDLE;
}

HRESULT prepare_pair(int owner, int vertex_id, int pixel_id, IDirect3DDevice9* device, binding& result) noexcept
{
    if(!has_access(owner)) {
        return E_HANDLE;
    }
    auto* const vertex = find(owner, vertex_id);
    auto* const pixel = find(owner, pixel_id);
    if(vertex == nullptr || pixel == nullptr) {
        return E_HANDLE;
    }
    if(vertex->profile != hlsl::profile::vertex_3 || pixel->profile != hlsl::profile::pixel_3) {
        return E_INVALIDARG;
    }

    binding vs;
    const HRESULT vertex_result = upload(*vertex, device, vs);
    if(FAILED(vertex_result)) {
        return vertex_result;
    }
    binding ps;
    const HRESULT pixel_result = upload(*pixel, device, ps);
    if(FAILED(pixel_result)) {
        return pixel_result;
    }
    if(vs.vertex == nullptr || ps.pixel == nullptr) {
        return E_FAIL;
    }

    result = { std::move(vs.vertex), std::move(ps.pixel) };
    return D3D_OK;
}
} // namespace tw::lua::shader

namespace tw::lua::api
{
int tw_dx_compile_shader(int owner, const char* text, int length, int target, int from_file) noexcept
try {
    if(!has_access(owner)) {
        return static_cast<int>(submission_error::access_denied);
    }
    const auto profile = static_cast<hlsl::profile>(target);
    if(text == nullptr || length <= 0 || static_cast<std::size_t>(length) > storage::k_max_file || hlsl::profile_name(profile) == nullptr) {
        return static_cast<int>(submission_error::invalid_input);
    }
    shader::purge_discarded();
    if(g_jobs.size() >= k_max_jobs || g_last_id == INT_MAX || std::ranges::count_if(g_jobs, [owner](const auto& pair) {
           return pair.second->owner == owner;
       }) >= k_max_owner_jobs) {
        return static_cast<int>(submission_error::job_limit);
    }

    const std::string_view input { text, static_cast<std::size_t>(length) };
    if(from_file != 0 && !storage::valid_name(input)) {
        return static_cast<int>(submission_error::invalid_storage_name);
    }
    std::string error;
    auto request = from_file != 0 ? storage::snapshot_read(owner, input, error) : storage::read_request { .bytes = std::string { input } };
    auto entry = std::make_unique<job>();
    entry->owner = owner;
    entry->profile = profile;
    if(!error.empty()) {
        entry->state = status::failed;
        entry->diagnostics = std::move(error);
    }
    else {
        if(g_running.load(std::memory_order_relaxed) >= k_max_running) {
            return static_cast<int>(submission_error::compiler_busy);
        }
        // Reserve the registry entry before dispatching work. The worker's counter belongs to
        // the compile itself and outlives Lua cancellation once D3DCompile has started.
        const int id = ++g_last_id;
        const auto position = g_jobs.emplace(id, std::move(entry)).first;
        auto& pending = *position->second;
        g_running.fetch_add(1, std::memory_order_relaxed);
        try {
            pending.task = bg_work::run<hlsl::result>(
                [request = std::move(request), label = from_file != 0 ? std::string { input } : std::string { "Lua HLSL" }, profile](
                    const bg_work::stop_flag& stop) mutable -> hlsl::result {
                    struct running {
                        ~running()
                        {
                            g_running.fetch_sub(1, std::memory_order_relaxed);
                        }
                    } counted;
                    if(stop.stop_requested()) {
                        return {};
                    }
                    std::string detail;
                    if(!storage::read_snapshot(request, detail)) {
                        return { .diagnostics = label + ": " + detail };
                    }
                    if(stop.stop_requested()) {
                        return {};
                    }
                    return hlsl::compile(request.bytes, label.c_str(), profile, nullptr);
                });
        }
        catch(...) {
            g_running.fetch_sub(1, std::memory_order_relaxed);
            g_jobs.erase(id);
            throw;
        }
        return id;
    }

    const int id = ++g_last_id;
    g_jobs.emplace(id, std::move(entry));
    return id;
}
catch(...) {
    return static_cast<int>(submission_error::dispatch_failed);
}

int tw_dx_shader_poll(int owner, int id, const char** diagnostics) noexcept
{
    if(diagnostics != nullptr) {
        *diagnostics = nullptr;
    }
    if(!has_access(owner)) {
        return static_cast<int>(submission_error::access_denied);
    }
    auto* entry = find(owner, id);
    if(entry == nullptr) {
        return static_cast<int>(status::cancelled);
    }
    try {
        collect(*entry);
    }
    catch(...) {
        entry->state = status::failed;
    }
    if(diagnostics != nullptr) {
        if(!entry->diagnostics.empty()) {
            *diagnostics = entry->diagnostics.c_str();
        }
        else if(entry->state == status::failed) {
            *diagnostics = "Could not complete the shader compile.";
        }
    }
    return static_cast<int>(entry->state);
}

int tw_dx_shader_cancel(int owner, int id) noexcept
{
    if(!has_access(owner) || find(owner, id) == nullptr) {
        return 0;
    }
    g_jobs.erase(id);
    return 1;
}

void tw_dx_shader_discard(int id) noexcept
{
    if(const auto entry = g_jobs.find(id); entry != g_jobs.end()) {
        entry->second->discarded = true;
        g_discarded = true;
    }
}
} // namespace tw::lua::api
