#include "pch.hxx"

#include "skybox/sky_compile.hxx"

#include "framework/hlsl.hxx"

#include "plugin/diagnostics.hxx"

#include "resource/resource.hxx"

namespace
{
// Where an #include is looked for before the filesystem. The bundled sky_common.hlsli is packed as
// text under this prefix, which is what lets a user's shader include it without a copy on disk.
constexpr std::string_view k_packed_prefix = "shaders/";

// Resolves #include for the compiler: the DLL's packed headers first, then whatever the caller's
// reader answers with - a file beside the shader, or an entry of the package it came out of.
//
// Always hands back a copy, even for a packed header that is already in memory and will outlive the
// compile. One allocation per include is nothing next to a compile, and the alternative is a Close()
// that has to remember which pointers it owns.
struct include_handler : public ID3DInclude {
    const tw::skybox::compile::include_reader* reader = nullptr;

    HRESULT STDMETHODCALLTYPE Open(
        D3D_INCLUDE_TYPE /*type*/, LPCSTR file_name, LPCVOID /*parent_data*/, LPCVOID* out_data, UINT* out_bytes) override
    {
        if(file_name == nullptr || out_data == nullptr || out_bytes == nullptr) {
            return E_INVALIDARG;
        }

        *out_data = nullptr;
        *out_bytes = 0;

        std::string contents;
        if(!read_packed(file_name, contents) && !read_local(file_name, contents)) {
            TW_LOG_WARNING("sky_compile: #include \"{}\" not found (looked in the DLL's packed headers and beside the shader)",
                file_name);
            return E_FAIL;
        }

        char* copy = new(std::nothrow) char[contents.size()];
        if(copy == nullptr) {
            return E_OUTOFMEMORY;
        }

        std::memcpy(copy, contents.data(), contents.size());
        *out_data = copy;
        *out_bytes = static_cast<UINT>(contents.size());

        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Close(LPCVOID data) override
    {
        delete[] static_cast<const char*>(data);
        return S_OK;
    }

private:
    static bool read_packed(std::string_view file_name, std::string& out)
    {
        const std::string key = std::string { k_packed_prefix } + std::string { file_name };

        const auto packed = tw::resource::get_resource(tw::resource::type::text, key);
        if(!packed.has_value()) {
            return false;
        }

        out.assign(packed->text());
        return true;
    }

    bool read_local(std::string_view file_name, std::string& out) const
    {
        return reader != nullptr && *reader && (*reader)(file_name, out);
    }
};

// The reader a shader on disk gets: the directory it sits in, and nothing above it.
tw::skybox::compile::include_reader directory_includes(std::filesystem::path base)
{
    if(base.empty()) {
        return {};
    }

    return [base = std::move(base)](std::string_view file_name, std::string& out) {
        std::error_code ec;
        const std::filesystem::path path = base / std::filesystem::path { file_name };
        if(!std::filesystem::is_regular_file(path, ec)) {
            return false;
        }

        std::ifstream file { path, std::ios::binary };
        if(!file.is_open()) {
            return false;
        }

        out.assign(std::istreambuf_iterator<char> { file }, std::istreambuf_iterator<char> {});

        return true;
    };
}

} // namespace

namespace tw::skybox::compile
{
bool available() noexcept
{
    return framework::hlsl::available();
}

std::string_view backend_name() noexcept
{
    return framework::hlsl::backend_name();
}

result shader(std::string_view source, const std::filesystem::path& source_path, stage target)
{
    const include_reader reader = directory_includes(source_path.parent_path());

    return shader(source, source_path.filename().string(), reader, target);
}

result shader(std::string_view source, std::string_view label, const include_reader& reader, stage target)
{
    if(!available()) {
        return result { .diagnostics = "no d3dcompiler_47.dll on this machine - only the built-in skies can run" };
    }

    if(source.empty()) {
        return result { .diagnostics = "the file is empty" };
    }

    include_handler includes;
    includes.reader = &reader;

    const std::string name { label };

    const auto profile = target == stage::vertex ? framework::hlsl::profile::vertex_3 : framework::hlsl::profile::pixel_3;
    auto compiled = framework::hlsl::compile(source, name.c_str(), profile, &includes);
    return { .bytecode = std::move(compiled.bytecode), .diagnostics = std::move(compiled.diagnostics) };
}

result shader_file(const std::filesystem::path& path, stage target)
{
    std::ifstream file { path, std::ios::binary };
    if(!file.is_open()) {
        return result { .diagnostics = "could not open " + path.string() };
    }

    std::string source { std::istreambuf_iterator<char> { file }, std::istreambuf_iterator<char> {} };

    result out = shader(source, path, target);
    out.source = std::move(source);

    return out;
}

tw::plugin::bg_work::task<result> shader_file_async(std::filesystem::path path, stage target)
{
    // Not serialised against other compiles. D3DCompile can be called concurrently, so the two
    // stages of one layer - or every layer of a sky - build at the same time, and how many actually
    // run at once is the OS thread pool's decision rather than a number written here.
    return tw::plugin::bg_work::run<result>([path = std::move(path), target] {
        return shader_file(path, target);
    });
}

tw::plugin::bg_work::task<result> shader_source_async(std::string source, std::string label, include_reader includes, stage target)
{
    return tw::plugin::bg_work::run<result>(
        [source = std::move(source), label = std::move(label), includes = std::move(includes), target] {
            result out = shader(source, label, includes, target);

            // Carried back like shader_file does, and for the same reason: apply_compile reads the
            // `@sky` annotations out of it once the bytecode exists to name registers with. The copy
            // is one per compile of a file measured in kilobytes.
            out.source = source;

            return out;
        });
}
} // namespace tw::skybox::compile
