#pragma once

#include <span>

#include <radray/shader/shader_layout.h>
#include <radray/types.h>

namespace luciora {
inline constexpr uint32_t kShaderPackMaxSize = 64u << 20;

struct SrpShaderPass {
    radray::string LightMode;
    radray::string RenderState{"{}"};
    uint32_t Family{};
    uint64_t KeywordMask{};
};

struct SrpShaderRecord {
    radray::string Id;
    radray::map<radray::string, radray::string> Tags;
    radray::vector<SrpShaderPass> Passes;
};

struct SrpBytecode {
    radray::shader::ShaderTarget Target{};
    radray::vector<radray::byte> Bytes;
};

struct SrpStageBinding {
    uint32_t Family{};
    uint32_t Variant{};
    radray::shader::ShaderStage Stage{};
    radray::string Entry;
    uint32_t Bytecode{};
};

struct SrpShaderPack {
    radray::vector<SrpShaderRecord> Shaders;
    radray::vector<radray::shader::ShaderFamilyLayoutDesc> Families;
    radray::vector<SrpBytecode> Bytecode;
    radray::vector<SrpStageBinding> Stages;
};

bool WriteSrpShaderPack(const SrpShaderPack& pack, radray::vector<radray::byte>& output);
bool ReadSrpShaderPack(std::span<const radray::byte> bytes, SrpShaderPack& output);
}  // namespace luciora
