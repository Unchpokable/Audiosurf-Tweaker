#include "pch.hxx"

#include "framework/hlsl.hxx"

#include "plugin/diagnostics.hxx"

namespace
{
// The SDK's D3DCompile signature, with the unused macro list passed as null.
using compile_fn = HRESULT(WINAPI*)(
    LPCVOID, SIZE_T, LPCSTR, const void*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT, ID3D10Blob**, ID3D10Blob**);
constexpr UINT k_optimization_level3 = 1 << 15;
std::once_flag g_load_once;
compile_fn g_compile = nullptr;
std::string_view g_backend;

void load_compiler()
{
    for(const char* name : { "d3dcompiler_47.dll", "d3dcompiler_43.dll" }) {
        const auto module = ::LoadLibraryA(name);
        if(module == nullptr) {
            continue;
        }
        g_compile = reinterpret_cast<compile_fn>(::GetProcAddress(module, "D3DCompile"));
        if(g_compile != nullptr) {
            g_backend = name;
            TW_LOG_INFO("hlsl: using {}", name);
            return;
        }
        ::FreeLibrary(module);
    }
    TW_LOG_WARNING("hlsl: d3dcompiler_47.dll and d3dcompiler_43.dll are unavailable");
}
} // namespace

namespace tw::framework::hlsl
{
const char* profile_name(profile target) noexcept
{
    switch(target) {
    case profile::pixel_3:
        return "ps_3_0";
    case profile::vertex_3:
        return "vs_3_0";
    case profile::pixel_2:
        return "ps_2_0";
    }
    return nullptr;
}

bool available() noexcept
{
    std::call_once(g_load_once, &load_compiler);
    return g_compile != nullptr;
}

std::string_view backend_name() noexcept
{
    return available() ? g_backend : std::string_view {};
}

result compile(std::string_view source, const char* label, profile target, ID3DInclude* includes)
{
    if(source.empty()) {
        return { .diagnostics = "the source is empty" };
    }
    const auto* name = profile_name(target);
    if(name == nullptr) {
        return { .diagnostics = "unknown shader profile" };
    }
    if(!available()) {
        return { .diagnostics = "d3dcompiler_47.dll and d3dcompiler_43.dll are unavailable" };
    }

    ID3D10Blob* code = nullptr;
    ID3D10Blob* errors = nullptr;
    const HRESULT hr = g_compile(source.data(),
        source.size(),
        label,
        nullptr,
        includes,
        "main",
        name,
        k_optimization_level3,
        0,
        &code,
        &errors);
    const auto release = [](ID3D10Blob* blob) {
        blob->Release();
    };
    const std::unique_ptr<ID3D10Blob, decltype(release)> compiled { code, release };
    const std::unique_ptr<ID3D10Blob, decltype(release)> messages { errors, release };
    result out;
    if(errors != nullptr) {
        out.diagnostics.assign(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
        while(!out.diagnostics.empty()
              && (out.diagnostics.back() == '\0' || out.diagnostics.back() == '\r' || out.diagnostics.back() == '\n')) {
            out.diagnostics.pop_back();
        }
    }
    if(SUCCEEDED(hr) && code != nullptr) {
        const auto* bytes = static_cast<const std::byte*>(code->GetBufferPointer());
        out.bytecode.assign(bytes, bytes + code->GetBufferSize());
    }
    else if(out.diagnostics.empty()) {
        out.diagnostics = std::format("D3DCompile failed, hr=0x{:08X}", static_cast<unsigned long>(hr));
    }
    return out;
}
} // namespace tw::framework::hlsl
