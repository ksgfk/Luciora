#include <raynium/shader/lazy_shader_compiler.h>

#include <filesystem>

#include <radray/logger.h>
#include <radray/file.h>
#include <raynium/build_info.h>

namespace raynium {
LazyShaderCompiler::LazyShaderCompiler(std::filesystem::path worker) : _worker(std::move(worker)) {}

radray::unique_ptr<LazyShaderCompiler> LazyShaderCompiler::Create(std::string_view path) {
    auto worker = radray::Utf8ToPath(path);
    if (!worker || !worker->is_absolute()) {
        RADRAY_ERR_LOG("Shader compiler requires an absolute UTF-8 worker path");
        return nullptr;
    }
    return radray::unique_ptr<LazyShaderCompiler>(new LazyShaderCompiler(std::move(*worker)));
}

const radray::shader::Client* LazyShaderCompiler::Get() {
    std::call_once(_load, [this] {
        _client.emplace(radray::shader::ClientOptions{.WorkerExecutablePath = _worker,
                                                      .CompilerLibraryPath = _worker.parent_path() / RAYNIUM_COMPILER_LIBRARY_NAME});
    });
    return _client->IsAvailable() ? &*_client : nullptr;
}
}  // namespace raynium
