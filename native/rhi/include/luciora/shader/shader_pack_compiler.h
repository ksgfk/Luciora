#pragma once

#include <filesystem>
#include <span>
#include <string_view>

#include <radray/shader/client.h>
#include <luciora/shader/srp_shader_pack.h>

namespace luciora {
struct ShaderSourceInput {
    std::string_view Name;
    std::span<const radray::byte> Source;
};

struct ShaderPackCompileInput {
    std::span<const std::string_view> Descriptors;
    std::span<const ShaderSourceInput> Sources;
    std::span<const std::filesystem::path> IncludePaths;
    std::filesystem::path SourceRoot;
    // Only the offline packer supplies extra compiler clients. Each client serializes its own exchanges.
    std::span<const radray::unique_ptr<radray::shader::Client>> Workers{};
};

bool CompileShaderPack(const radray::shader::Client& compiler, const ShaderPackCompileInput& input, radray::vector<radray::byte>& output);
}  // namespace luciora
