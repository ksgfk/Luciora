#include <raynium/shader/lazy_shader_compiler.h>

#include <filesystem>

#include <radray/logger.h>
#include <raynium/platform/utf8_path.h>

namespace raynium {
LazyShaderCompiler::LazyShaderCompiler(std::string_view path) : _path(path) {}

radray::unique_ptr<LazyShaderCompiler> LazyShaderCompiler::Create(std::string_view path) {
    if (!platform::AbsoluteUtf8Path(path)) {
        RADRAY_ERR_LOG("Shader compiler requires an absolute UTF-8 library path");
        return nullptr;
    }
    return radray::unique_ptr<LazyShaderCompiler>(new LazyShaderCompiler(path));
}

const radray::shader::Client* LazyShaderCompiler::Get() {
    std::call_once(_load, [this] { _client.emplace(_path); });
    return _client->IsAvailable() ? &*_client : nullptr;
}
}  // namespace raynium
