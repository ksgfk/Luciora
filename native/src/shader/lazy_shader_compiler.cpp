#include <raynium/shader/lazy_shader_compiler.h>

#include <filesystem>

#include <radray/logger.h>
#include <radray/text_encoding.h>

namespace raynium {
LazyShaderCompiler::LazyShaderCompiler(std::string_view path) : _path(path) {}

radray::unique_ptr<LazyShaderCompiler> LazyShaderCompiler::Create(std::string_view path) {
    auto wide = radray::ToWideChar(path);
    if (!wide || !std::filesystem::path(wide->c_str()).is_absolute()) {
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
