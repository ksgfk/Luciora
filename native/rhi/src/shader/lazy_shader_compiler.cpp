#include <luciora/shader/lazy_shader_compiler.h>

#include <utility>

#include <radray/logger.h>
#include <radray/file.h>
#include <luciora/build_info.h>

namespace luciora {
LazyShaderCompiler::LazyShaderCompiler(radray::shader::ClientOptions options) : _options(std::move(options)) {}

radray::unique_ptr<LazyShaderCompiler> LazyShaderCompiler::Create(std::string_view path) {
    auto compiler = radray::Utf8ToPath(path);
    if (!compiler || !compiler->is_absolute()) {
        RADRAY_ERR_LOG("Shader compiler requires an absolute UTF-8 path");
        return nullptr;
    }
    radray::shader::ClientOptions options{.CompilerLibraryPath = compiler->parent_path() / LUCIORA_COMPILER_LIBRARY_NAME};
    if (*compiler != options.CompilerLibraryPath) options.WorkerExecutablePath = std::move(*compiler);
    return radray::unique_ptr<LazyShaderCompiler>(new LazyShaderCompiler(std::move(options)));
}

const radray::shader::Client* LazyShaderCompiler::Get() {
    std::call_once(_load, [this] {
        _client.emplace(_options);
    });
    return _client->IsAvailable() ? &*_client : nullptr;
}
}  // namespace luciora
