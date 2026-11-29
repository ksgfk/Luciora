#pragma once

#include <filesystem>
#include <span>
#include <string_view>

#include <radray/shader/client.h>
#include <raynium/shader/srp_shader_pack.h>

namespace raynium {
struct ShaderSourceInput {
    std::string_view Name;
    std::span<const radray::byte> Source;
};

struct ShaderPackCompileInput {
    std::span<const std::string_view> Descriptors;
    std::span<const ShaderSourceInput> Sources;
    std::span<const std::filesystem::path> IncludePaths;
    std::filesystem::path SourceRoot;
};

bool CompileShaderPack(const radray::shader::Client& compiler, const ShaderPackCompileInput& input, radray::vector<radray::byte>& output);
}  // namespace raynium
