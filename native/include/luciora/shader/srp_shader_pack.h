#pragma once

#include <span>

#include <radray/hash.h>
#include <radray/shader/shader_layout.h>
#include <radray/types.h>

namespace luciora {
inline constexpr uint32_t kShaderPackMaxSize = 64u << 20;

struct SrpShaderPass {
    radray::string LightMode;
    radray::string RenderState{"{}"};
    uint32_t Family{};
    uint64_t KeywordMask{};
    int32_t PixelLocalFamily{-1};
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
    // Remains immutable after upload. Pipeline registration may outlive the CPU bytecode.
    uint32_t ByteSize{};
    radray::Hash128 Digest{};
};

struct SrpShaderPack {
    radray::vector<SrpShaderRecord> Shaders;
    radray::vector<radray::shader::ShaderFamilyLayoutDesc> Families;
    radray::vector<SrpBytecode> Bytecode;
    radray::vector<SrpStageBinding> Stages;

    const SrpStageBinding* PixelLocalFragment(const SrpShaderPass& pass, uint32_t variant) const noexcept;
};

bool WriteSrpShaderPack(const SrpShaderPack& pack, radray::vector<radray::byte>& output);
// Inspection tools may request the verified byte ranges to examine SPIR-V without re-parsing LCSP.
bool ReadSrpShaderPack(std::span<const radray::byte> bytes, SrpShaderPack& output, radray::vector<uint32_t>* payloadOffsets = nullptr);
}  // namespace luciora
