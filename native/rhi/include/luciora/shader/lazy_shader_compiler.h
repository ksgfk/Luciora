#pragma once

#include <mutex>
#include <optional>
#include <string_view>

#include <radray/shader/client.h>
#include <radray/types.h>

namespace luciora {
class LazyShaderCompiler final {
public:
    static radray::unique_ptr<LazyShaderCompiler> Create(std::string_view path);
    const radray::shader::Client* Get();

private:
    explicit LazyShaderCompiler(radray::shader::ClientOptions options);
    radray::shader::ClientOptions _options;
    std::once_flag _load;
    std::optional<radray::shader::Client> _client;
};
}  // namespace luciora
