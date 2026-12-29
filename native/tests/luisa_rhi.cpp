#include "luisa_rhi.h"

#include "compiler/luisa_compiler.h"
#include "compiler/luisa_dsl_compile.h"
#include "compiler/spirv_dxil_translator.h"
#include "compiler/spirv_reflection.h"
#include "shader/builtin_output_shaders.h"
#include "shader/builtin_terrain_shaders.h"
#include "shader/titan_ao_shaders.h"
#include "shader/titan_atmosphere_shaders.h"
#include "shader/titan_cull_shaders.h"
#include "shader/titan_lighting_shaders.h"
#include "shader/titan_pipeline_shaders.h"
#include "shader/titan_post_shaders.h"
#include "shader/titan_shadow_shaders.h"

#include <luisa/dsl/sugar.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
#include <string>
#include <vector>

namespace luciora::test {
namespace {

struct TestVertexIn {
    luisa::float3 Position;
    uint32_t VertexId;
    [[nodiscard]] static auto luisa_compute_member_attributes() {
        return std::array{luisa::compute::Attribute{"position", ""},
                          luisa::compute::Attribute{"vertex_id", ""}};
    }
};

struct LayoutBlockA {
    float Scale;
    uint32_t Mode;
};

struct LayoutBlockB {
    luisa::float4 Tint;
    uint32_t Flags;
    uint32_t Pad[3];
};

struct ComputeParams {
    uint32_t Width;
    uint32_t Height;
    uint32_t Mode;
    uint32_t Bias;
};

struct TestParams {
    uint32_t Width;
    uint32_t Height;
    uint32_t Slice;
    uint32_t Mask;
};

}  // namespace
}  // namespace luciora::test

LUISA_STRUCT(luciora::test::TestVertexIn, Position, VertexId){};
LUISA_STRUCT(luciora::test::LayoutBlockA, Scale, Mode){};
LUISA_STRUCT(luciora::test::LayoutBlockB, Tint, Flags, Pad){};
LUISA_STRUCT(luciora::test::ComputeParams, Width, Height, Mode, Bias){};
LUISA_STRUCT(luciora::test::TestParams, Width, Height, Slice, Mask){};

namespace luciora::test {
namespace {

namespace lc = luisa::compute;
namespace comp = luciora::compiler;
namespace sh = luciora::shaders;

bool Require(bool cond, const char* label) {
    if (cond) return true;
    std::cerr << "FAIL: " << label << '\n';
    return false;
}

bool SpirvHasDiscard(std::span<const std::byte> bytes) noexcept {
    if (bytes.size() < 20u || (bytes.size() % 4u) != 0u) return false;
    const size_t wordCount = bytes.size() / 4u;
    size_t idx = 5u;
    while (idx < wordCount) {
        uint32_t header = 0u;
        std::memcpy(&header, bytes.data() + idx * 4u, 4u);
        const uint32_t op = header & 0xFFFFu;
        const uint32_t len = header >> 16u;
        if (len == 0u || idx + len > wordCount) return false;
        // SPIR-V OpKill (252), OpTerminateInvocation (4416), OpDemoteToHelperInvocation (5380)
        if (op == 252u || op == 4416u || op == 5380u) return true;
        idx += len;
    }
    return false;
}

comp::LuisaTargetConfig MakeD3D12Target() noexcept {
    comp::LuisaTargetConfig cfg{};
    cfg.D3D12 = true;
    cfg.MaxShaderModel = 0x66u;
    cfg.MinWaveLanes = 32u;
    cfg.MaxWaveLanes = 32u;
    cfg.SamplerAnisotropy = true;
    cfg.ShaderDemoteToHelperInvocation = true;
    cfg.ShaderFloat16 = true;
    cfg.ShaderInt16 = true;
    cfg.ShaderInt64 = true;
    cfg.StorageBuffer16BitAccess = true;
    cfg.ShaderBufferInt64Atomics = true;
    cfg.ShaderSharedInt64Atomics = true;
    cfg.SubgroupBasic = true;
    cfg.SubgroupVote = true;
    cfg.SubgroupArithmetic = true;
    cfg.SubgroupBallot = true;
    cfg.SubgroupShuffle = true;
    cfg.DescriptorIndexing = true;
    cfg.WaveOps = true;
    cfg.VertexStoresAndAtomics = true;
    cfg.FragmentStoresAndAtomics = true;
    cfg.StorageImageWriteWithoutFormat = true;
    return cfg;
}

comp::LuisaTargetConfig MakeVulkanTarget() noexcept {
    comp::LuisaTargetConfig cfg{};
    cfg.D3D12 = false;
    cfg.MaxShaderModel = 0u;
    cfg.MinWaveLanes = 32u;
    cfg.MaxWaveLanes = 32u;
    cfg.SamplerAnisotropy = true;
    cfg.ShaderDemoteToHelperInvocation = true;
    cfg.ShaderFloat16 = true;
    cfg.ShaderInt16 = true;
    cfg.ShaderInt8 = true;
    cfg.ShaderInt64 = true;
    cfg.StorageBuffer16BitAccess = true;
    cfg.StorageBuffer8BitAccess = true;
    cfg.ShaderBufferInt64Atomics = true;
    cfg.ShaderSharedInt64Atomics = true;
    cfg.SubgroupBasic = true;
    cfg.SubgroupVote = true;
    cfg.SubgroupArithmetic = true;
    cfg.SubgroupBallot = true;
    cfg.SubgroupShuffle = true;
    cfg.DescriptorIndexing = true;
    cfg.WaveOps = true;
    cfg.VertexStoresAndAtomics = true;
    cfg.FragmentStoresAndAtomics = true;
    cfg.StorageImageWriteWithoutFormat = true;
    return cfg;
}

bool ValidateBytecode(const comp::LuisaCompiledArtifact& artifact, std::string_view id) {
    auto checkBlob = [&](std::span<const std::byte> bytes, const char* stage) -> bool {
        if (bytes.empty()) {
            std::cerr << "FAIL: empty " << stage << " bytecode for " << id << '\n';
            return false;
        }
        if (artifact.D3D12) {
            if (!comp::ValidateDxil(bytes)) {
                std::cerr << "FAIL: DXIL validation failed for " << id << " (" << stage << ")\n";
                return false;
            }
            return true;
        }
        if ((bytes.size() % 4u) != 0u) {
            std::cerr << "FAIL: unaligned SPIR-V for " << id << " (" << stage << ")\n";
            return false;
        }
        std::vector<uint32_t> words(bytes.size() / 4u);
        std::memcpy(words.data(), bytes.data(), bytes.size());
        if (!comp::ValidateSpirv(words)) {
            std::cerr << "FAIL: SPIR-V validation failed for " << id << " (" << stage << ")\n";
            return false;
        }
        return true;
    };
    if (!checkBlob(artifact.PrimaryCode, artifact.Kind == comp::LuisaArtifactKind::Compute ? "CS" : "VS")) {
        return false;
    }
    if (artifact.Kind == comp::LuisaArtifactKind::Raster && !checkBlob(artifact.SecondaryCode, "PS")) {
        return false;
    }
    return true;
}

bool TestAllBuiltinShaders() {
    struct Entry {
        std::string_view Id;
        comp::LuisaCompileFn Compile;
        uint8_t ExpectedColors;
    };
    const std::array<Entry, 50> shaders{{
        {sh::ImmediateOutputShaderDesc().Id, sh::ImmediateOutputShaderDesc().Compile, 1u},
        {sh::LayeredHdrOutputShaderDesc().Id, sh::LayeredHdrOutputShaderDesc().Compile, 1u},
        {sh::UiMirrorShaderDesc().Id, sh::UiMirrorShaderDesc().Compile, 1u},
        {sh::RigidDepthShaderDesc().Id, sh::RigidDepthShaderDesc().Compile, 0u},
        {sh::TerrainDepthShaderDesc().Id, sh::TerrainDepthShaderDesc().Compile, 0u},
        {sh::TerrainSolidShaderDesc().Id, sh::TerrainSolidShaderDesc().Compile, 1u},
        {sh::TerrainCutoutShaderDesc().Id, sh::TerrainCutoutShaderDesc().Compile, 1u},
        {sh::TerrainSolidHdrShaderDesc().Id, sh::TerrainSolidHdrShaderDesc().Compile, 2u},
        {sh::TerrainCutoutHdrShaderDesc().Id, sh::TerrainCutoutHdrShaderDesc().Compile, 2u},
        {sh::TerrainTranslucentShaderDesc().Id, sh::TerrainTranslucentShaderDesc().Compile, 1u},
        {sh::TerrainTranslucentHdrShaderDesc().Id, sh::TerrainTranslucentHdrShaderDesc().Compile, 2u},
        {sh::TerrainSlimDepthShaderDesc().Id, sh::TerrainSlimDepthShaderDesc().Compile, 0u},
        {sh::TerrainSlimSolidShaderDesc().Id, sh::TerrainSlimSolidShaderDesc().Compile, 1u},
        {sh::TerrainSlimCutoutShaderDesc().Id, sh::TerrainSlimCutoutShaderDesc().Compile, 1u},
        {sh::TerrainSlimSolidHdrShaderDesc().Id, sh::TerrainSlimSolidHdrShaderDesc().Compile, 2u},
        {sh::TerrainSlimCutoutHdrShaderDesc().Id, sh::TerrainSlimCutoutHdrShaderDesc().Compile, 2u},
        {sh::TerrainSlimTranslucentShaderDesc().Id, sh::TerrainSlimTranslucentShaderDesc().Compile, 1u},
        {sh::TerrainSlimTranslucentHdrShaderDesc().Id, sh::TerrainSlimTranslucentHdrShaderDesc().Compile, 2u},
        {sh::TerrainBindlessDepthShaderDesc().Id, sh::TerrainBindlessDepthShaderDesc().Compile, 0u},
        {sh::TerrainBindlessSolidShaderDesc().Id, sh::TerrainBindlessSolidShaderDesc().Compile, 1u},
        {sh::TerrainBindlessCutoutShaderDesc().Id, sh::TerrainBindlessCutoutShaderDesc().Compile, 1u},
        {sh::TerrainBindlessSolidHdrShaderDesc().Id, sh::TerrainBindlessSolidHdrShaderDesc().Compile, 2u},
        {sh::TerrainBindlessCutoutHdrShaderDesc().Id, sh::TerrainBindlessCutoutHdrShaderDesc().Compile, 2u},
        {sh::TerrainBindlessTranslucentShaderDesc().Id, sh::TerrainBindlessTranslucentShaderDesc().Compile, 1u},
        {sh::TerrainBindlessTranslucentHdrShaderDesc().Id, sh::TerrainBindlessTranslucentHdrShaderDesc().Compile, 2u},
        {sh::TerrainSlimBindlessDepthShaderDesc().Id, sh::TerrainSlimBindlessDepthShaderDesc().Compile, 0u},
        {sh::TerrainSlimBindlessSolidShaderDesc().Id, sh::TerrainSlimBindlessSolidShaderDesc().Compile, 1u},
        {sh::TerrainSlimBindlessCutoutShaderDesc().Id, sh::TerrainSlimBindlessCutoutShaderDesc().Compile, 1u},
        {sh::TerrainSlimBindlessSolidHdrShaderDesc().Id, sh::TerrainSlimBindlessSolidHdrShaderDesc().Compile, 2u},
        {sh::TerrainSlimBindlessCutoutHdrShaderDesc().Id, sh::TerrainSlimBindlessCutoutHdrShaderDesc().Compile, 2u},
        {sh::TerrainSlimBindlessTranslucentShaderDesc().Id, sh::TerrainSlimBindlessTranslucentShaderDesc().Compile, 1u},
        {sh::TerrainSlimBindlessTranslucentHdrShaderDesc().Id, sh::TerrainSlimBindlessTranslucentHdrShaderDesc().Compile, 2u},
        {sh::WorldCanvasShaderDesc().Id, sh::WorldCanvasShaderDesc().Compile, 1u},
        {sh::TitanVisBufferSolidShaderDesc().Id, sh::TitanVisBufferSolidShaderDesc().Compile, 1u},
        {sh::TitanVisBufferCutoutShaderDesc().Id, sh::TitanVisBufferCutoutShaderDesc().Compile, 1u},
        {sh::TitanVisBufferResolveShaderDesc().Id, sh::TitanVisBufferResolveShaderDesc().Compile, 0u},
        {sh::TitanRigidGBufferShaderDesc(false, false).Id, sh::TitanRigidGBufferShaderDesc(false, false).Compile, 5u},
        {sh::TitanRigidGBufferShaderDesc(true, false).Id, sh::TitanRigidGBufferShaderDesc(true, false).Compile, 5u},
        {sh::TitanTileClassifyShaderDesc().Id, sh::TitanTileClassifyShaderDesc().Compile, 0u},
        {sh::TitanTranslucentShaderDesc().Id, sh::TitanTranslucentShaderDesc().Compile, 2u},
        {sh::TitanDepthShaderDesc().Id, sh::TitanDepthShaderDesc().Compile, 0u},
        {sh::TurquinMultiScatterLutShaderDesc().Id, sh::TurquinMultiScatterLutShaderDesc().Compile, 0u},
        {sh::AtmosphereTransmittanceShaderDesc().Id, sh::AtmosphereTransmittanceShaderDesc().Compile, 0u},
        {sh::AtmosphereMultiScatterShaderDesc().Id, sh::AtmosphereMultiScatterShaderDesc().Compile, 0u},
        {sh::AtmosphereSkyViewShaderDesc().Id, sh::AtmosphereSkyViewShaderDesc().Compile, 0u},
        {sh::AtmosphereAerialPerspectiveShaderDesc().Id, sh::AtmosphereAerialPerspectiveShaderDesc().Compile, 0u},
        {sh::TitanDeferredLightingShaderDesc().Id, sh::TitanDeferredLightingShaderDesc().Compile, 0u},
        {sh::TitanLuminanceHistogramShaderDesc().Id, sh::TitanLuminanceHistogramShaderDesc().Compile, 0u},
        {sh::TitanAdaptExposureShaderDesc().Id, sh::TitanAdaptExposureShaderDesc().Compile, 0u},
        {sh::TitanBloomDownsampleShaderDesc().Id, sh::TitanBloomDownsampleShaderDesc().Compile, 0u},
    }};
    const std::array<Entry, 53> extraPostShaders{{
        {sh::TerrainCutoutDepthShaderDesc().Id, sh::TerrainCutoutDepthShaderDesc().Compile, 0u},
        {sh::TerrainSlimCutoutDepthShaderDesc().Id, sh::TerrainSlimCutoutDepthShaderDesc().Compile, 0u},
        {sh::TerrainBindlessCutoutDepthShaderDesc().Id, sh::TerrainBindlessCutoutDepthShaderDesc().Compile, 0u},
        {sh::TerrainSlimBindlessCutoutDepthShaderDesc().Id, sh::TerrainSlimBindlessCutoutDepthShaderDesc().Compile, 0u},
        {sh::TitanCutoutDepthShaderDesc().Id, sh::TitanCutoutDepthShaderDesc().Compile, 0u},
        {sh::TitanRigidGBufferShaderDesc(false, true).Id, sh::TitanRigidGBufferShaderDesc(false, true).Compile, 5u},
        {sh::TitanRigidGBufferShaderDesc(true, true).Id, sh::TitanRigidGBufferShaderDesc(true, true).Compile, 5u},
        {sh::TitanResolve0AShaderDesc().Id, sh::TitanResolve0AShaderDesc().Compile, 0u},
        {sh::TitanTranslucentLdrShaderDesc().Id, sh::TitanTranslucentLdrShaderDesc().Compile, 1u},
        {sh::TitanLdrForwardShaderDesc(false).Id, sh::TitanLdrForwardShaderDesc(false).Compile, 1u},
        {sh::TitanLdrForwardShaderDesc(true).Id, sh::TitanLdrForwardShaderDesc(true).Compile, 1u},
        {sh::TitanHdrForwardShaderDesc(false).Id, sh::TitanHdrForwardShaderDesc(false).Compile, 2u},
        {sh::TitanHdrForwardShaderDesc(true).Id, sh::TitanHdrForwardShaderDesc(true).Compile, 2u},
        {sh::TitanBloomUpsampleShaderDesc().Id, sh::TitanBloomUpsampleShaderDesc().Compile, 0u},
        {sh::TitanDisplayResolveShaderDesc().Id, sh::TitanDisplayResolveShaderDesc().Compile, 1u},
        {sh::TitanClusterCullP1ShaderDesc().Id, sh::TitanClusterCullP1ShaderDesc().Compile, 0u},
        {sh::TitanClusterCullP2ShaderDesc().Id, sh::TitanClusterCullP2ShaderDesc().Compile, 0u},
        {sh::TitanCullScanBlocksShaderDesc().Id, sh::TitanCullScanBlocksShaderDesc().Compile, 0u},
        {sh::TitanCullScanAddShaderDesc().Id, sh::TitanCullScanAddShaderDesc().Compile, 0u},
        {sh::TitanClusterCullScatterShaderDesc().Id, sh::TitanClusterCullScatterShaderDesc().Compile, 0u},
        {sh::TitanHiZMip0ShaderDesc().Id, sh::TitanHiZMip0ShaderDesc().Compile, 0u},
        {sh::TitanHiZMipShaderDesc().Id, sh::TitanHiZMipShaderDesc().Compile, 0u},
        {sh::TitanVisBufferMergeP2ShaderDesc().Id, sh::TitanVisBufferMergeP2ShaderDesc().Compile, 0u},
        {sh::TitanVsmInvalidateShaderDesc().Id, sh::TitanVsmInvalidateShaderDesc().Compile, 0u},
        {sh::TitanVsmMarkPagesShaderDesc().Id, sh::TitanVsmMarkPagesShaderDesc().Compile, 0u},
        {sh::TitanVsmMarkRigidShaderDesc().Id, sh::TitanVsmMarkRigidShaderDesc().Compile, 0u},
        {sh::TitanVsmAllocShaderDesc().Id, sh::TitanVsmAllocShaderDesc().Compile, 0u},
        {sh::TitanVsmClearShaderDesc().Id, sh::TitanVsmClearShaderDesc().Compile, 0u},
        {sh::TitanVsmCull360ShaderDesc().Id, sh::TitanVsmCull360ShaderDesc().Compile, 0u},
        {sh::TitanVsmStaticSolidShaderDesc().Id, sh::TitanVsmStaticSolidShaderDesc().Compile, 0u},
        {sh::TitanVsmStaticCutoutShaderDesc(0u).Id, sh::TitanVsmStaticCutoutShaderDesc(0u).Compile, 0u},
        {sh::TitanVsmStaticCutoutShaderDesc(1u).Id, sh::TitanVsmStaticCutoutShaderDesc(1u).Compile, 0u},
        {sh::TitanVsmStaticCutoutShaderDesc(2u).Id, sh::TitanVsmStaticCutoutShaderDesc(2u).Compile, 0u},
        {sh::TitanVsmStaticCutoutShaderDesc(3u).Id, sh::TitanVsmStaticCutoutShaderDesc(3u).Compile, 0u},
        {sh::TitanVsmCullDynamicShaderDesc().Id, sh::TitanVsmCullDynamicShaderDesc().Compile, 0u},
        {sh::TitanVsmDynamicSolidShaderDesc().Id, sh::TitanVsmDynamicSolidShaderDesc().Compile, 0u},
        {sh::TitanVsmDynamicCutoutShaderDesc(false).Id, sh::TitanVsmDynamicCutoutShaderDesc(false).Compile, 0u},
        {sh::TitanVsmDynamicCutoutShaderDesc(true).Id, sh::TitanVsmDynamicCutoutShaderDesc(true).Compile, 0u},
        {sh::TitanVsmClampUintShaderDesc().Id, sh::TitanVsmClampUintShaderDesc().Compile, 0u},
        {sh::TitanVsmZeroIndirectShaderDesc().Id, sh::TitanVsmZeroIndirectShaderDesc().Compile, 0u},
        {sh::TitanVsmProbeShaderDesc().Id, sh::TitanVsmProbeShaderDesc().Compile, 0u},
        {sh::TitanHmapClearShaderDesc().Id, sh::TitanHmapClearShaderDesc().Compile, 0u},
        {sh::TitanHmapSplatShaderDesc().Id, sh::TitanHmapSplatShaderDesc().Compile, 0u},
        {sh::TitanHmapResolveShaderDesc().Id, sh::TitanHmapResolveShaderDesc().Compile, 0u},
        {sh::TitanShadowResolveShaderDesc().Id, sh::TitanShadowResolveShaderDesc().Compile, 0u},
        {sh::TitanCortaoLutShaderDesc().Id, sh::TitanCortaoLutShaderDesc().Compile, 0u},
        {sh::TitanCortaoPrepassShaderDesc().Id, sh::TitanCortaoPrepassShaderDesc().Compile, 0u},
        {sh::TitanCortaoMipShaderDesc().Id, sh::TitanCortaoMipShaderDesc().Compile, 0u},
        {sh::TitanCortaoMainShaderDesc(8u).Id, sh::TitanCortaoMainShaderDesc(8u).Compile, 0u},
        {sh::TitanCortaoMainShaderDesc(12u).Id, sh::TitanCortaoMainShaderDesc(12u).Compile, 0u},
        {sh::TitanCortaoMainShaderDesc(16u).Id, sh::TitanCortaoMainShaderDesc(16u).Compile, 0u},
        {sh::TitanCortaoFilterShaderDesc().Id, sh::TitanCortaoFilterShaderDesc().Compile, 0u},
        {sh::TitanCortaoTemporalShaderDesc().Id, sh::TitanCortaoTemporalShaderDesc().Compile, 0u},
    }};
    std::vector<Entry> allShaders(shaders.begin(), shaders.end());
    allShaders.insert(allShaders.end(), extraPostShaders.begin(), extraPostShaders.end());

    const std::array targets{MakeD3D12Target(), MakeVulkanTarget()};
    for (const auto& target : targets) {
        for (const auto& shader : allShaders) {
            comp::LuisaCompiledArtifact artifact{};
            std::string error;
            if (!shader.Compile(target, artifact, error)) {
                std::cerr << "FAIL: compile " << shader.Id << " (" << (target.D3D12 ? "D3D12" : "Vulkan")
                          << "): " << error << '\n';
                return false;
            }
            std::string layoutErr;
            if (!artifact.ValidateLayout(&layoutErr)) {
                std::cerr << "FAIL: layout " << shader.Id << ": " << layoutErr << '\n';
                return false;
            }
            if (artifact.ColorCount != shader.ExpectedColors) {
                std::cerr << "FAIL: color count mismatch for " << shader.Id << '\n';
                return false;
            }
            if (!ValidateBytecode(artifact, shader.Id)) return false;
            if (shader.Id.starts_with("luciora:titan/")) {
                for (size_t pi = 0; pi < artifact.Params.size(); ++pi) {
                    const auto& param = artifact.Params[pi];
                    if (param.Kind == comp::LuisaParamKind::RWImage2D ||
                        param.Kind == comp::LuisaParamKind::RWVolume3D) {
                        if (!Require(!param.ShaderReads && param.ShaderWrites,
                                     "Titan write-only texture must not be marked ShaderReads")) {
                            std::cerr << "  shader=" << shader.Id << " param=" << pi << '\n';
                            return false;
                        }
                    }
                }
            }
            if (shader.Id == sh::RigidDepthShaderDesc().Id || shader.Id == sh::TerrainDepthShaderDesc().Id ||
                shader.Id == sh::TerrainSlimDepthShaderDesc().Id ||
                shader.Id == sh::TerrainBindlessDepthShaderDesc().Id ||
                shader.Id == sh::TerrainSlimBindlessDepthShaderDesc().Id) {
                if (!Require(artifact.Params[0].ByteSize == 160u && artifact.TrailerOffsetBytes == 160u,
                             "depth shader uses 160B TerrainVertexParameters")) {
                    return false;
                }
                if (!target.D3D12 && !Require(!SpirvHasDiscard(artifact.SecondaryCode),
                                              "solid depth shader has no alpha discard")) {
                    return false;
                }
            } else if (shader.Id.find("cutout_depth") != std::string_view::npos) {
                if (!Require(artifact.Params.size() == 4u &&
                                 artifact.Params[3].Kind == comp::LuisaParamKind::Image2D,
                             "cutout depth shader binds block atlas image")) {
                    return false;
                }
                if ((shader.Id.starts_with("luciora:terrain/packed") || shader.Id.starts_with("luciora:terrain/slim")) &&
                    !Require(artifact.Params[0].GlobalByteOffset == 0u &&
                                 artifact.Params[0].ByteSize == 160u &&
                                 artifact.Params[2].GlobalByteOffset == 160u &&
                                 artifact.Params[2].ByteSize == 56u &&
                                 artifact.TrailerOffsetBytes == 216u,
                             "terrain cutout depth splits 160B VS + 56B PS = 216B globals")) {
                    return false;
                }
                if (!target.D3D12 && !Require(SpirvHasDiscard(artifact.SecondaryCode),
                                              "cutout depth shader emits SPIR-V alpha discard")) {
                    return false;
                }
            } else if (shader.Id.starts_with("luciora:terrain/packed") || shader.Id.starts_with("luciora:terrain/slim")) {
                if (!Require(artifact.Params.size() == 9u &&
                                 artifact.Params[0].GlobalByteOffset == 0u &&
                                 artifact.Params[0].ByteSize == 160u &&
                                 artifact.Params[3].GlobalByteOffset == 160u &&
                                 artifact.Params[3].ByteSize == 56u &&
                                 artifact.TrailerOffsetBytes == 216u,
                             "terrain forward splits 160B VS + 56B PS = 216B globals")) {
                    return false;
                }
            }
            if (shader.Id.find("bindless") != std::string_view::npos) {
                const uint32_t expectedSpace = target.D3D12 ? 1u : 2u;
                if (!Require(artifact.BindlessBufferHeapSpace == expectedSpace &&
                                 artifact.Params[1].Kind == comp::LuisaParamKind::BindlessArray &&
                                 artifact.Params[1].ReadBindingId != comp::kLuisaInvalidIndex &&
                                 (target.D3D12 || artifact.Params[1].MetadataBindingId != comp::kLuisaInvalidIndex),
                             "bindless terrain shader exposes buffer heap space and slot-table/metadata bindings")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanClusterCullP1ShaderDesc().Id) {
                const uint32_t expectedSpace = target.D3D12 ? 1u : 2u;
                if (!Require(artifact.Params.size() == 6u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanClusterCullParams) &&
                                 artifact.Params[1].Kind == comp::LuisaParamKind::BindlessArray &&
                                 artifact.Params[2].Kind == comp::LuisaParamKind::Buffer &&
                                 artifact.Params[3].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[4].Kind == comp::LuisaParamKind::RWBuffer &&
                                 artifact.Params[5].Kind == comp::LuisaParamKind::RWBuffer &&
                                 artifact.BindlessBufferHeapSpace == expectedSpace,
                             "TitanClusterCullP1 signature layout and bindless buffer heap space")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanClusterCullP2ShaderDesc().Id) {
                const uint32_t expectedSpace = target.D3D12 ? 1u : 2u;
                if (!Require(artifact.Params.size() == 8u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanClusterCullP2Params) &&
                                 artifact.Params[1].Kind == comp::LuisaParamKind::BindlessArray &&
                                 artifact.Params[2].Kind == comp::LuisaParamKind::Buffer &&
                                 artifact.Params[3].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[4].Kind == comp::LuisaParamKind::Buffer &&
                                 artifact.Params[5].Kind == comp::LuisaParamKind::Buffer &&
                                 artifact.Params[6].Kind == comp::LuisaParamKind::RWBuffer &&
                                 artifact.Params[7].Kind == comp::LuisaParamKind::RWBuffer &&
                                 artifact.BindlessBufferHeapSpace == expectedSpace,
                             "TitanClusterCullP2 signature layout and bindless buffer heap space")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanCullScanBlocksShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 5u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanCullScanParams) &&
                                 artifact.Params[1].Kind == comp::LuisaParamKind::Buffer &&
                                 artifact.Params[2].Kind == comp::LuisaParamKind::RWBuffer &&
                                 artifact.Params[3].Kind == comp::LuisaParamKind::RWBuffer &&
                                 artifact.Params[4].Kind == comp::LuisaParamKind::RWBuffer,
                             "TitanCullScanBlocks signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanCullScanAddShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 3u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanCullScanParams) &&
                                 artifact.Params[1].Kind == comp::LuisaParamKind::Buffer &&
                                 artifact.Params[2].Kind == comp::LuisaParamKind::RWBuffer,
                             "TitanCullScanAdd signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanClusterCullScatterShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 9u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanCullScatterParams) &&
                                 artifact.Params[1].Kind == comp::LuisaParamKind::Buffer &&
                                 artifact.Params[2].Kind == comp::LuisaParamKind::Buffer &&
                                 artifact.Params[3].Kind == comp::LuisaParamKind::Buffer &&
                                 artifact.Params[4].Kind == comp::LuisaParamKind::Buffer &&
                                 artifact.Params[5].Kind == comp::LuisaParamKind::Buffer &&
                                 artifact.Params[6].Kind == comp::LuisaParamKind::RWBuffer &&
                                 artifact.Params[7].Kind == comp::LuisaParamKind::RWBuffer &&
                                 artifact.Params[8].Kind == comp::LuisaParamKind::RWBuffer,
                             "TitanClusterCullScatter signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanHiZMip0ShaderDesc().Id ||
                       shader.Id == sh::TitanHiZMipShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 3u &&
                                 artifact.Params[0].ByteSize == 16u &&
                                 artifact.Params[1].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[2].Kind == comp::LuisaParamKind::RWImage2D,
                             "TitanHiZ signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanVisBufferMergeP2ShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 6u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanHiZMip0Params) &&
                                 artifact.Params[1].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[2].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[3].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[4].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[5].Kind == comp::LuisaParamKind::RWImage2D,
                             "TitanVisBufferMergeP2 signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanVsmInvalidateShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 7u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanVsmParams) &&
                                 artifact.Params[1].Kind == comp::LuisaParamKind::Buffer &&
                                 artifact.Params[2].Kind == comp::LuisaParamKind::RWBuffer &&
                                 artifact.Params[3].Kind == comp::LuisaParamKind::RWBuffer &&
                                 artifact.Params[4].Kind == comp::LuisaParamKind::RWBuffer &&
                                 artifact.Params[5].Kind == comp::LuisaParamKind::RWBuffer &&
                                 artifact.Params[6].Kind == comp::LuisaParamKind::RWBuffer,
                             "TitanVsmInvalidate signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanVsmMarkPagesShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 3u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanVsmParams) &&
                                 artifact.Params[1].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[2].Kind == comp::LuisaParamKind::RWBuffer,
                             "TitanVsmMarkPages signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanVsmMarkRigidShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 4u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanVsmParams) &&
                                 artifact.Params[1].ByteSize == sizeof(sh::TitanVsmDynamicBatchParams) &&
                                 artifact.Params[2].Kind == comp::LuisaParamKind::ByteBuffer &&
                                 artifact.Params[3].Kind == comp::LuisaParamKind::RWBuffer,
                             "TitanVsmMarkRigid signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanVsmAllocShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 9u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanVsmParams) &&
                                 artifact.BlockSize == std::array<uint32_t, 3>{256u, 1u, 1u},
                             "TitanVsmAlloc signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanVsmClearShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 2u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanVsmParams) &&
                                 artifact.Params[1].Kind == comp::LuisaParamKind::Buffer,
                             "TitanVsmClear signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanVsmCull360ShaderDesc().Id) {
                const uint32_t expectedSpace = target.D3D12 ? 1u : 2u;
                if (!Require(artifact.Params.size() == 10u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanVsmParams) &&
                                 artifact.Params[1].ByteSize == sizeof(sh::TitanVsmCullBatchParams) &&
                                 artifact.Params[2].Kind == comp::LuisaParamKind::BindlessArray &&
                                 artifact.Params[4].Kind == comp::LuisaParamKind::RWBuffer &&
                                 artifact.BindlessBufferHeapSpace == expectedSpace,
                             "TitanVsmCull360 signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanVsmStaticSolidShaderDesc().Id ||
                       shader.Id.starts_with("luciora:titan/vsm_static_cutout")) {
                const uint32_t expectedSpace = target.D3D12 ? 1u : 2u;
                if (!Require(artifact.Params[0].ByteSize == sizeof(sh::TitanVsmParams) &&
                                 artifact.Params[1].Kind == comp::LuisaParamKind::BindlessArray &&
                                 artifact.BindlessBufferHeapSpace == expectedSpace,
                             "TitanVsmStatic signature layout")) {
                    return false;
                }
                if (!target.D3D12 && !Require(SpirvHasDiscard(artifact.SecondaryCode),
                                              "TitanVsmStatic emits SPIR-V tile discard")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanVsmCullDynamicShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 7u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanVsmParams) &&
                                 artifact.Params[1].ByteSize == sizeof(sh::TitanVsmDynamicBatchParams),
                             "TitanVsmCullDynamic signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanVsmDynamicSolidShaderDesc().Id ||
                       shader.Id.starts_with("luciora:titan/vsm_dynamic_cutout")) {
                if (!Require(artifact.Params[0].ByteSize == sizeof(sh::TitanVsmParams) &&
                                 artifact.Params[1].ByteSize == sizeof(sh::TitanVsmDynamicBatchParams),
                             "TitanVsmDynamic signature layout")) {
                    return false;
                }
                if (!target.D3D12 && !Require(SpirvHasDiscard(artifact.SecondaryCode),
                                              "TitanVsmDynamic emits SPIR-V tile discard")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanVsmClampUintShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 2u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanVsmClampParams) &&
                                 artifact.Params[1].Kind == comp::LuisaParamKind::RWBuffer &&
                                 artifact.BlockSize == std::array<uint32_t, 3>{32u, 1u, 1u},
                             "TitanVsmClampUint signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanVsmZeroIndirectShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 4u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanVsmZeroIndirectParams) &&
                                 artifact.Params[1].Kind == comp::LuisaParamKind::Buffer &&
                                 artifact.Params[2].Kind == comp::LuisaParamKind::Buffer &&
                                 artifact.Params[3].Kind == comp::LuisaParamKind::RWBuffer &&
                                 artifact.BlockSize == std::array<uint32_t, 3>{64u, 1u, 1u},
                             "TitanVsmZeroIndirect signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanVsmProbeShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 7u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanVsmParams) &&
                                 artifact.Params[1].ByteSize == sizeof(sh::TitanVsmProbeParams) &&
                                 artifact.Params[6].Kind == comp::LuisaParamKind::RWBuffer,
                             "TitanVsmProbe signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanHmapClearShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 3u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanHmapParams) &&
                                 artifact.Params[1].Kind == comp::LuisaParamKind::Buffer &&
                                 artifact.Params[2].Kind == comp::LuisaParamKind::RWBuffer &&
                                 artifact.BlockSize == std::array<uint32_t, 3>{8u, 8u, 1u},
                             "TitanHmapClear signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanHmapSplatShaderDesc().Id) {
                const uint32_t expectedSpace = target.D3D12 ? 1u : 2u;
                if (!Require(artifact.Params.size() == 5u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanHmapParams) &&
                                 artifact.Params[1].Kind == comp::LuisaParamKind::BindlessArray &&
                                 artifact.Params[2].Kind == comp::LuisaParamKind::Buffer &&
                                 artifact.Params[3].Kind == comp::LuisaParamKind::Buffer &&
                                 artifact.Params[4].Kind == comp::LuisaParamKind::RWBuffer &&
                                 artifact.BindlessBufferHeapSpace == expectedSpace &&
                                 artifact.BlockSize == std::array<uint32_t, 3>{64u, 1u, 1u},
                             "TitanHmapSplat signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanHmapResolveShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 4u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanHmapParams) &&
                                 artifact.Params[1].Kind == comp::LuisaParamKind::Buffer &&
                                 artifact.Params[2].Kind == comp::LuisaParamKind::Buffer &&
                                 artifact.Params[3].Kind == comp::LuisaParamKind::RWImage2D &&
                                 artifact.BlockSize == std::array<uint32_t, 3>{8u, 8u, 1u},
                             "TitanHmapResolve signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanShadowResolveShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 11u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanVsmParams) &&
                                 artifact.Params[1].ByteSize == sizeof(sh::TitanShadowResolveParams) &&
                                 artifact.Params[6].Kind == comp::LuisaParamKind::Buffer &&
                                 artifact.Params[9].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[10].Kind == comp::LuisaParamKind::RWImage2D &&
                                 artifact.BlockSize == std::array<uint32_t, 3>{8u, 8u, 1u},
                             "TitanShadowResolve signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanCortaoLutShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 1u &&
                                 artifact.Params[0].Kind == comp::LuisaParamKind::RWVolume3D &&
                                 artifact.BlockSize == std::array<uint32_t, 3>{8u, 8u, 1u},
                             "TitanCortaoLut signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanCortaoPrepassShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 5u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanCortaoPrepassParams) &&
                                 artifact.Params[1].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[2].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[3].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[4].Kind == comp::LuisaParamKind::RWImage2D &&
                                 artifact.BlockSize == std::array<uint32_t, 3>{8u, 8u, 1u},
                             "TitanCortaoPrepass signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanCortaoMipShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 3u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanCortaoMipParams) &&
                                 artifact.Params[1].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[2].Kind == comp::LuisaParamKind::RWImage2D &&
                                 artifact.BlockSize == std::array<uint32_t, 3>{8u, 8u, 1u},
                             "TitanCortaoMip signature layout")) {
                    return false;
                }
            } else if (shader.Id.starts_with("luciora:titan/cortao_main_")) {
                if (!Require(artifact.Params.size() == 12u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanCortaoMainParams) &&
                                 artifact.Params[10].Kind == comp::LuisaParamKind::Volume3D &&
                                 artifact.Params[11].Kind == comp::LuisaParamKind::RWImage2D &&
                                 artifact.BlockSize == std::array<uint32_t, 3>{8u, 8u, 1u},
                             "TitanCortaoMain signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanCortaoFilterShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 4u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanCortaoFilterParams) &&
                                 artifact.Params[1].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[2].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[3].Kind == comp::LuisaParamKind::RWImage2D &&
                                 artifact.BlockSize == std::array<uint32_t, 3>{16u, 16u, 1u},
                             "TitanCortaoFilter signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanCortaoTemporalShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 8u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanCortaoTemporalParams) &&
                                 artifact.Params[1].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[5].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[6].Kind == comp::LuisaParamKind::RWImage2D &&
                                 artifact.Params[7].Kind == comp::LuisaParamKind::RWImage2D &&
                                 artifact.BlockSize == std::array<uint32_t, 3>{8u, 8u, 1u},
                             "TitanCortaoTemporal signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanDeferredLightingShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 14u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanLightingParams) &&
                                 artifact.Params[11].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[12].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[13].Kind == comp::LuisaParamKind::RWImage2D,
                             "TitanDeferredLighting signature layout")) {
                    return false;
                }
            } else if (shader.Id == sh::TitanDisplayResolveShaderDesc().Id) {
                if (!Require(artifact.Params.size() == 20u &&
                                 artifact.Params[0].ByteSize == sizeof(sh::TitanDisplayResolveParams) &&
                                 artifact.Params[1].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[2].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[3].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[4].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[5].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[6].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[7].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[8].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[9].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[10].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[11].Kind == comp::LuisaParamKind::Volume3D &&
                                 artifact.Params[12].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[13].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[14].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[15].Kind == comp::LuisaParamKind::Image2D &&
                                 artifact.Params[16].Kind == comp::LuisaParamKind::Buffer &&
                                 artifact.Params[17].Kind == comp::LuisaParamKind::Buffer &&
                                 artifact.Params[18].Kind == comp::LuisaParamKind::Buffer &&
                                 artifact.Params[19].Kind == comp::LuisaParamKind::Buffer,
                             "TitanDisplayResolve signature layout")) {
                    return false;
                }
            }
        }
    }
    return true;
}

bool TestRasterInterfaceAndExplicitReadView() {
    const auto target = MakeVulkanTarget();
    comp::LuisaCompiledArtifact terrain{};
    std::string err;
    if (!Require(sh::TerrainSolidShaderDesc().Compile(target, terrain, err), "compile terrain for interface test")) {
        return false;
    }
    const std::array<uint8_t, 1> floatColor{0u};
    const std::array<uint8_t, 1> sintColor{1u};
    const std::array<uint8_t, 2> twoColors{0u, 0u};
    const std::array validAttrs{
        comp::LuisaVertexInputAttr{0u, comp::LuisaChannelKind::Int, 3u},
        comp::LuisaVertexInputAttr{1u, comp::LuisaChannelKind::Float, 1u},
        comp::LuisaVertexInputAttr{2u, comp::LuisaChannelKind::Uint, 3u},
    };
    if (!Require(terrain.ValidateRasterInterface(floatColor, validAttrs, &err),
                 "matching terrain raster interface accepted")) {
        std::cerr << err << '\n';
        return false;
    }
    if (!Require(!terrain.ValidateRasterInterface(twoColors, validAttrs, &err),
                 "color target count mismatch rejected")) {
        return false;
    }
    if (!Require(!terrain.ValidateRasterInterface(sintColor, validAttrs, &err),
                 "color numeric class mismatch rejected")) {
        return false;
    }
    const std::array<comp::LuisaVertexInputAttr, 2> missingLoc{validAttrs[0], validAttrs[1]};
    if (!Require(!terrain.ValidateRasterInterface(floatColor, missingLoc, &err),
                 "missing vertex input location rejected")) {
        return false;
    }
    const std::array wrongKind{
        comp::LuisaVertexInputAttr{0u, comp::LuisaChannelKind::Float, 3u},
        validAttrs[1],
        validAttrs[2],
    };
    if (!Require(!terrain.ValidateRasterInterface(floatColor, wrongKind, &err),
                 "vertex input component kind mismatch rejected")) {
        return false;
    }
    const std::array tooNarrow{
        comp::LuisaVertexInputAttr{0u, comp::LuisaChannelKind::Int, 2u},
        validAttrs[1],
        validAttrs[2],
    };
    if (!Require(!terrain.ValidateRasterInterface(floatColor, tooNarrow, &err),
                 "vertex input component width too narrow rejected")) {
        return false;
    }

    comp::LuisaParamPlacement readOnlyImg{};
    readOnlyImg.Kind = comp::LuisaParamKind::Image2D;
    readOnlyImg.ReadBindingId = 1u;
    readOnlyImg.WriteBindingId = comp::kLuisaInvalidIndex;
    comp::LuisaParamPlacement writableImg{};
    writableImg.Kind = comp::LuisaParamKind::RWImage2D;
    writableImg.ReadBindingId = 1u;
    writableImg.WriteBindingId = 2u;
    comp::LuisaParamPlacement valueParam{};
    valueParam.Kind = comp::LuisaParamKind::Value;
    if (!Require(readOnlyImg.CanUseExplicitReadView(), "read-only Image2D accepts ExplicitReadView")) return false;
    if (!Require(!writableImg.CanUseExplicitReadView(), "writable RWImage2D rejects ExplicitReadView")) return false;
    if (!Require(!valueParam.CanUseExplicitReadView(), "non-image parameter rejects ExplicitReadView")) return false;
    return true;
}

bool TestGlobalAndTrailerLayout() {
    using LayoutSig = comp::LuisaRasterSignature<
        LayoutBlockA,
        comp::LuisaByteBufferTag,
        comp::LuisaBufferTag<uint32_t>,
        LayoutBlockB,
        comp::LuisaImage2DTag<float>,
        comp::LuisaImage2DTag<uint32_t>>;

    lc::RasterStageKernel<luisa::float4(TestVertexIn, LayoutBlockA, lc::ByteBuffer, lc::Buffer<uint32_t>)> vs =
        [](const lc::Var<TestVertexIn>& in, const lc::Var<LayoutBlockA>& a,
           lc::ByteBufferVar raw, lc::BufferVar<uint32_t> typed) {
            auto w0 = raw.read<uint32_t>(in.VertexId * 4u);
            auto w1 = typed.read(in.VertexId);
            auto scale = a.Scale + lc::cast<float>((w0 + w1 + a.Mode) & 7u) * 0.01f;
            return lc::make_float4(in.Position * scale, 1.f);
        };
    lc::RasterStageKernel<luisa::float4(luisa::float4, LayoutBlockB, lc::Image<float>, lc::Image<uint32_t>)> ps =
        [](const lc::Var<luisa::float4>& pos, const lc::Var<LayoutBlockB>& b,
           lc::ImageVar<float> colorTex, lc::ImageVar<uint32_t> idTex) {
            auto uv = pos.xy() * 0.01f;
            auto dx = lc::ddx(uv);
            auto dy = lc::ddy(uv);
            auto sampled = colorTex.sample(uv, dx, dy, lc::SamplerFilter::LINEAR_LINEAR, lc::SamplerAddress::EDGE);
            auto sz = idTex.size();
            auto coord = lc::make_uint2(lc::cast<uint32_t>(pos.x) % lc::max(sz.x, 1u),
                                        lc::cast<uint32_t>(pos.y) % lc::max(sz.y, 1u));
            auto mat = idTex.read(coord).x;
            return sampled * b.Tint + lc::make_float4(lc::cast<float>(mat & 255u) / 255.f, 0.f, 0.f, 0.f);
        };

    // Vulkan SPIR-V layout check.
    {
        comp::LuisaCompiledArtifact spv{};
        std::string err;
        if (!Require(comp::CompileLuisaRasterKernel<LayoutSig>(MakeVulkanTarget(), vs, ps, spv, err),
                     "SPIR-V multi-param raster compile")) {
            std::cerr << err << '\n';
            return false;
        }
        if (!ValidateBytecode(spv, "test.layout.spirv")) return false;
        if (!Require(spv.Params.size() == 6u, "SPIR-V param count")) return false;
        if (!Require(spv.Params[0].GlobalByteOffset == 0u && spv.Params[0].ByteSize == sizeof(LayoutBlockA),
                     "SPIR-V LayoutBlockA offset")) return false;
        if (!Require(spv.Params[3].GlobalByteOffset == 16u && spv.Params[3].ByteSize == sizeof(LayoutBlockB),
                     "SPIR-V LayoutBlockB aligned offset")) return false;
        if (!Require(spv.MetadataCount == 4u, "SPIR-V 4 metadata trailers")) return false;
        if (!Require(spv.TrailerOffsetBytes == 48u, "SPIR-V trailer offset")) return false;
        if (!Require(spv.GlobalBlockBytes == 48u + 4u * 32u, "SPIR-V total _Global bytes")) return false;
        if (!Require(spv.GlobalIsRawBuffer, "SPIR-V _Global is RawBuffer")) return false;
        if (!Require(spv.Params[1].TrailerIndex == 0u && spv.Params[2].TrailerIndex == 1u &&
                         spv.Params[4].TrailerIndex == 2u && spv.Params[5].TrailerIndex == 3u,
                     "SPIR-V sequential trailer indices")) return false;
    }

    // D3D12 DXIL layout check (SampleGrad triggers validation trailer).
    {
        comp::LuisaCompiledArtifact dxil{};
        std::string err;
        if (!Require(comp::CompileLuisaRasterKernel<LayoutSig>(MakeD3D12Target(), vs, ps, dxil, err),
                     "DXIL multi-param raster compile")) {
            std::cerr << err << '\n';
            return false;
        }
        if (!ValidateBytecode(dxil, "test.layout.dxil")) return false;
        if (!Require(dxil.Params.size() == 6u, "DXIL param count")) return false;
        if (!Require(dxil.Params[0].GlobalByteOffset == 0u, "DXIL LayoutBlockA offset")) return false;
        if (!Require(dxil.Params[3].GlobalByteOffset == 16u, "DXIL LayoutBlockB offset")) return false;
        if (!Require(dxil.ValidationWordCount == 4u, "DXIL SampleGrad triggers 4 validation words")) return false;
        if (!Require(dxil.TrailerOffsetBytes == 48u, "DXIL trailer offset")) return false;
        if (!Require(dxil.GlobalBlockBytes == 48u + 4u * 4u, "DXIL total _Global bytes")) return false;
        if (!Require(dxil.GlobalIsRawBuffer, "DXIL raster _Global is RawBuffer")) return false;
        if (!Require(dxil.Params[1].TrailerIndex == 0u && dxil.Params[2].TrailerIndex == 1u &&
                         dxil.Params[4].TrailerIndex == 2u && dxil.Params[5].TrailerIndex == 3u,
                     "DXIL sequential trailer indices")) return false;
    }

    // Negative check: shader writes to buffer declared read-only in signature.
    {
        using BadSig = comp::LuisaComputeSignature<comp::LuisaBufferTag<uint32_t>>;
        lc::Kernel1D badKernel = [](lc::BufferVar<uint32_t> buf) {
            lc::set_block_size(64u);
            buf.write(lc::dispatch_id().x, 42u);
        };
        comp::LuisaCompiledArtifact bad{};
        std::string err;
        if (!Require(!comp::CompileLuisaComputeKernel<BadSig>(MakeVulkanTarget(), badKernel, bad, err),
                     "read-only buffer write rejected")) {
            return false;
        }
    }
    return true;
}

bool TestComputeAdvancedPrimitives() {
    using AdvancedSig = comp::LuisaComputeSignature<
        ComputeParams,
        comp::LuisaBufferTag<uint32_t>,
        comp::LuisaRWBufferTag<uint32_t>,
        comp::LuisaImage2DTag<float>,
        comp::LuisaRWImage2DTag<float>>;

    lc::Callable mixHash = [](const lc::UInt& a, const lc::UInt& b) noexcept {
        lc::UInt acc = a ^ (b * 2654435761u);
        for (const auto& step : lc::dynamic_range(3u)) {
            acc = ((acc << 5u) ^ (acc >> 3u)) + step + b;
        }
        return acc;
    };

    lc::Kernel2D kernel = [&](const lc::Var<ComputeParams>& params,
                              lc::BufferVar<uint32_t> inputBuf,
                              lc::BufferVar<uint32_t> atomicOut,
                              lc::ImageVar<float> srcImg,
                              lc::ImageVar<float> dstImg) {
        lc::set_block_size(8u, 8u, 1u);
        lc::Shared<uint32_t> tile{64u};
        auto tid = lc::thread_id();
        auto linearLocal = tid.y * 8u + tid.x;
        auto gid = lc::dispatch_id().xy();
        auto seed = inputBuf.read(linearLocal) + params.Bias;

        lc::UInt transformed = 0u;
        lc::switch_(params.Mode)
            .case_(0u, [&] {
                transformed = mixHash(seed, gid.x);
            })
            .case_(1u, [&] {
                lc::UInt sum = seed;
                for (const auto& outer : lc::dynamic_range(2u)) {
                    for (const auto& inner : lc::dynamic_range(2u)) {
                        sum += mixHash(outer, inner);
                    }
                }
                transformed = sum;
            })
            .default_([&] {
                transformed = seed ^ 0xa5a55a5au;
            });

        tile[linearLocal] = transformed;
        lc::sync_block();

        auto partner = tile[linearLocal ^ 1u];
        auto prev = atomicOut.atomic(0u).fetch_add(partner & 15u);
        lc::if_((gid.x < params.Width) & (gid.y < params.Height), [&] {
            auto px = srcImg.read(gid);
            auto scale = lc::cast<float>((prev + partner) & 255u) / 255.f;
            dstImg.write(gid, lc::make_float4(px.x * scale, px.y, px.z, 1.f));
        });
    };

    for (const auto& target : {MakeD3D12Target(), MakeVulkanTarget()}) {
        comp::LuisaCompiledArtifact artifact{};
        std::string err;
        if (!comp::CompileLuisaComputeKernel<AdvancedSig>(target, kernel, artifact, err)) {
            std::cerr << "FAIL: compute compile (" << (target.D3D12 ? "D3D12" : "Vulkan") << "): " << err << '\n';
            return false;
        }
        if (!ValidateBytecode(artifact, target.D3D12 ? "test.compute.dxil" : "test.compute.spirv")) return false;
        if (!Require(artifact.Kind == comp::LuisaArtifactKind::Compute, "compute artifact kind")) return false;
        if (!Require(artifact.BlockSize == std::array<uint32_t, 3>{8u, 8u, 1u}, "compute block size 8x8x1")) {
            return false;
        }
        if (target.D3D12) {
            if (!Require(!artifact.GlobalIsRawBuffer, "DXIL compute _Global is StructuredBuffer")) return false;
            if (!Require(artifact.PushConstantBytes == 16u, "DXIL compute push constants 16B")) return false;
        } else {
            if (!Require(artifact.GlobalIsRawBuffer, "SPIR-V compute _Global is RawBuffer")) return false;
            if (!Require(artifact.MetadataCount == 4u, "SPIR-V compute 4 metadata trailers")) return false;
            if (!Require(artifact.PushConstantBytes == 32u + 4u * 4u, "SPIR-V compute V2 push bias size")) return false;
            if (!Require(artifact.PushBiasWordOffset == 32u && artifact.PushBiasWordCount == 4u,
                         "SPIR-V compute V2 push bias layout")) return false;
        }
    }
    return true;
}

bool TestDiskCacheRoundTripAndTampering() {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto tempDir = std::filesystem::temp_directory_path() / ("luciora_luisa_cache_" + std::to_string(stamp));
    struct Cleanup {
        std::filesystem::path Dir;
        ~Cleanup() noexcept {
            try {
                std::error_code ec;
                std::filesystem::remove_all(Dir, ec);
            } catch (...) {
                std::fputs("WARN: temp cache directory cleanup failed\n", stderr);
            }
        }
    } cleanup{tempDir};

    const auto u8Dir = tempDir.u8string();
    const std::string cacheDir(reinterpret_cast<const char*>(u8Dir.data()), u8Dir.size());

    const auto target = MakeVulkanTarget();
    const auto desc = sh::TerrainCutoutShaderDesc();
    const auto key = comp::ComputeLuisaCacheKey(desc.Id, target);

    comp::LuisaCompiledArtifact compiled{};
    std::string err;
    if (!Require(desc.Compile(target, compiled, err), "compile shader for cache test")) return false;

    comp::LuisaCompiledArtifact loaded{};
    if (!Require(!comp::LoadLuisaArtifactFromDisk(cacheDir, key, loaded, &err), "cold cache miss")) return false;
    if (!Require(comp::SaveLuisaArtifactToDisk(cacheDir, key, compiled, &err), "save artifact to disk")) return false;
    if (!Require(comp::LoadLuisaArtifactFromDisk(cacheDir, key, loaded, &err), "warm cache hit")) return false;
    if (!Require(loaded == compiled, "deserialized artifact byte-identical")) return false;

    // Different policy hash must produce a distinct cache key and miss.
    auto alteredTarget = target;
    alteredTarget.SamplerAnisotropy = !alteredTarget.SamplerAnisotropy;
    const auto alteredKey = comp::ComputeLuisaCacheKey(desc.Id, alteredTarget);
    if (!Require(alteredKey != key, "policy change invalidates cache key")) return false;
    if (!Require(!comp::LoadLuisaArtifactFromDisk(cacheDir, alteredKey, loaded, &err),
                 "altered policy key misses cache")) return false;

    // Tamper tests directly on serialized container.
    std::vector<std::byte> wire;
    if (!Require(comp::SerializeLuisaArtifact(key, compiled, wire), "serialize artifact")) return false;

    // 1. Corrupt magic.
    {
        auto badMagic = wire;
        badMagic[0] ^= std::byte{0xff};
        if (!Require(!comp::DeserializeLuisaArtifact(badMagic, key, loaded, &err), "corrupt magic rejected")) {
            return false;
        }
    }
    // 2. Bit-flip payload (SHA-256 mismatch).
    {
        auto badPayload = wire;
        badPayload[badPayload.size() - 1u] ^= std::byte{0x01};
        if (!Require(!comp::DeserializeLuisaArtifact(badPayload, key, loaded, &err), "corrupt payload rejected")) {
            return false;
        }
    }
    // 3. Truncated file on disk.
    {
        const auto filePath = tempDir / (comp::FormatLuisaCacheKeyHex(key) + ".lcsa");
        std::ofstream trunc(filePath, std::ios::binary | std::ios::trunc);
        trunc.write(reinterpret_cast<const char*>(wire.data()), 40);
        trunc.close();
        if (!Require(!comp::LoadLuisaArtifactFromDisk(cacheDir, key, loaded, &err), "truncated disk cache rejected")) {
            return false;
        }
        // Re-save cleanly over corrupted file.
        if (!Require(comp::SaveLuisaArtifactToDisk(cacheDir, key, compiled, &err), "overwrite corrupted cache")) {
            return false;
        }
        if (!Require(comp::LoadLuisaArtifactFromDisk(cacheDir, key, loaded, &err) && loaded == compiled,
                     "recovered cache hit")) {
            return false;
        }
    }
    return true;
}

bool TestSamplerHeapSlotOrder() {
    constexpr std::array kAddresses{
        std::pair{lc::SamplerAddress::EDGE, comp::LuisaSamplerAddress::Edge},
        std::pair{lc::SamplerAddress::REPEAT, comp::LuisaSamplerAddress::Repeat},
        std::pair{lc::SamplerAddress::MIRROR, comp::LuisaSamplerAddress::Mirror},
        std::pair{lc::SamplerAddress::ZERO, comp::LuisaSamplerAddress::Zero},
    };
    constexpr std::array kFilters{
        std::pair{lc::SamplerFilter::POINT, comp::LuisaSamplerFilter::Point},
        std::pair{lc::SamplerFilter::LINEAR_POINT, comp::LuisaSamplerFilter::LinearPoint},
        std::pair{lc::SamplerFilter::LINEAR_LINEAR, comp::LuisaSamplerFilter::LinearLinear},
        std::pair{lc::SamplerFilter::ANISOTROPIC, comp::LuisaSamplerFilter::Anisotropic},
    };
    for (const auto& [lcAddr, expAddr] : kAddresses) {
        for (const auto& [lcFilter, expFilter] : kFilters) {
            const uint32_t slot = static_cast<uint32_t>(lcAddr) * 4u + static_cast<uint32_t>(lcFilter);
            const auto decoded = comp::DecodeLuisaSamplerHeapSlot(slot);
            if (!Require(decoded.Address == expAddr && decoded.Filter == expFilter,
                         "address-major filter-minor sampler heap slot decode")) {
                return false;
            }
        }
    }
    return true;
}

bool TestTerrainFilterVariantsAndNoAnisoFallback() {
    auto vkNoAniso = MakeVulkanTarget();
    vkNoAniso.SamplerAnisotropy = false;
    auto dxNoAniso = MakeD3D12Target();
    dxNoAniso.SamplerAnisotropy = false;

    for (uint32_t mode = 0u; mode < 4u; ++mode) {
        const auto desc = sh::TerrainCutoutShaderDesc(mode);
        for (const auto& target : {MakeVulkanTarget(), vkNoAniso, dxNoAniso}) {
            comp::LuisaCompiledArtifact artifact{};
            std::string err;
            if (!desc.Compile(target, artifact, err)) {
                std::cerr << "FAIL: terrain filterMode=" << mode << " aniso=" << target.SamplerAnisotropy
                          << " (" << (target.D3D12 ? "D3D12" : "Vulkan") << "): " << err << '\n';
                return false;
            }
            if (!ValidateBytecode(artifact, desc.Id)) return false;
        }
    }
    return true;
}

bool TestBufferBindingRangePlanning() {
    comp::LuisaBufferRangePlan plan{};
    std::string err;

    // Vulkan typed 24-byte struct with 16-byte storage alignment -> lcm(16, 24) = 48.
    // RawOffset = 24 -> alignedOffset = 0, biasBytes = 24 (exact 1 element!), boundSize = 72.
    {
        const comp::LuisaBufferRangeRequest req{
            .D3D12 = false,
            .RawOffset = 24u,
            .LogicalSize = 48u,
            .TotalBufferBytes = 128u,
            .ElementStride = 24u,
            .D3D12StructStride = 0u,
            .StorageOffsetAlignment = 16u,
            .MaxStorageBufferRange = 128u * 1024u * 1024u};
        if (!Require(comp::PlanLuisaBufferBindingRange(req, plan, &err), "Vulkan 24B typed subslice succeeds")) {
            return false;
        }
        if (!Require(plan.BoundOffset == 0u && plan.BiasBytes == 24u && plan.BoundSize == 72u &&
                         (plan.BiasBytes % 24u) == 0u,
                     "Vulkan 24B subslice uses lcm(16,24)=48 alignment")) {
            return false;
        }
    }
    // Vulkan typed 12-byte struct at offset 60 with 16B storageAlign -> lcm(16, 12) = 48.
    // alignedOffset = 48, biasBytes = 12 (exact 1 element!), boundSize = 36.
    {
        const comp::LuisaBufferRangeRequest req{
            .D3D12 = false,
            .RawOffset = 60u,
            .LogicalSize = 24u,
            .TotalBufferBytes = 128u,
            .ElementStride = 12u,
            .StorageOffsetAlignment = 16u,
            .MaxStorageBufferRange = 4096u};
        if (!Require(comp::PlanLuisaBufferBindingRange(req, plan, &err), "Vulkan 12B typed subslice succeeds")) {
            return false;
        }
        if (!Require(plan.BoundOffset == 48u && plan.BiasBytes == 12u && plan.BoundSize == 36u,
                     "Vulkan 12B subslice uses lcm(16,12)=48 alignment")) {
            return false;
        }
    }
    // Vulkan unaligned typed offset / size / MaxStorageBufferRange / empty rejected.
    {
        const comp::LuisaBufferRangeRequest badOffset{
            .D3D12 = false, .RawOffset = 16u, .LogicalSize = 24u, .TotalBufferBytes = 128u, .ElementStride = 24u, .StorageOffsetAlignment = 16u};
        if (!Require(!comp::PlanLuisaBufferBindingRange(badOffset, plan, &err), "Vulkan unaligned typed offset rejected")) {
            return false;
        }
        const comp::LuisaBufferRangeRequest badSize{
            .D3D12 = false, .RawOffset = 0u, .LogicalSize = 20u, .TotalBufferBytes = 128u, .ElementStride = 24u, .StorageOffsetAlignment = 16u};
        if (!Require(!comp::PlanLuisaBufferBindingRange(badSize, plan, &err), "Vulkan unaligned typed size rejected")) {
            return false;
        }
        const comp::LuisaBufferRangeRequest overLimit{
            .D3D12 = false, .RawOffset = 0u, .LogicalSize = 256u, .TotalBufferBytes = 256u, .ElementStride = 16u, .StorageOffsetAlignment = 16u, .MaxStorageBufferRange = 128u};
        if (!Require(!comp::PlanLuisaBufferBindingRange(overLimit, plan, &err), "Vulkan over MaxStorageBufferRange rejected")) {
            return false;
        }
    }
    // D3D12 structured & raw buffer offset/size alignment and empty rejection.
    {
        const comp::LuisaBufferRangeRequest goodStruct{
            .D3D12 = true, .RawOffset = 48u, .LogicalSize = 72u, .TotalBufferBytes = 256u, .ElementStride = 24u, .D3D12StructStride = 24u};
        if (!Require(comp::PlanLuisaBufferBindingRange(goodStruct, plan, &err) &&
                         plan.BoundOffset == 48u && plan.BoundSize == 72u && plan.D3D12Stride == 24u,
                     "D3D12 aligned structured slice succeeds")) {
            return false;
        }
        const comp::LuisaBufferRangeRequest badStructOffset{
            .D3D12 = true, .RawOffset = 16u, .LogicalSize = 24u, .TotalBufferBytes = 256u, .ElementStride = 24u, .D3D12StructStride = 24u};
        if (!Require(!comp::PlanLuisaBufferBindingRange(badStructOffset, plan, &err),
                     "D3D12 unaligned structured offset rejected")) {
            return false;
        }
        const comp::LuisaBufferRangeRequest badRawOffset{
            .D3D12 = true, .RawOffset = 2u, .LogicalSize = 16u, .TotalBufferBytes = 256u, .ElementStride = 0u, .D3D12StructStride = 0u};
        if (!Require(!comp::PlanLuisaBufferBindingRange(badRawOffset, plan, &err),
                     "D3D12 unaligned raw offset rejected")) {
            return false;
        }
        const comp::LuisaBufferRangeRequest emptySlice{
            .D3D12 = true, .RawOffset = 0u, .LogicalSize = 0u, .TotalBufferBytes = 256u, .ElementStride = 0u, .D3D12StructStride = 0u};
        if (!Require(!comp::PlanLuisaBufferBindingRange(emptySlice, plan, &err),
                     "D3D12 empty slice rejected")) {
            return false;
        }
    }
    return true;
}

bool TestBindlessComputeBufferAndTex2D() {
    using Sig = comp::LuisaComputeSignature<comp::LuisaBindlessArrayTag, comp::LuisaRWBufferTag<uint32_t>>;
    lc::Kernel1D kernel = [](lc::BindlessVar heap, lc::BufferUInt out) {
        using namespace luisa::compute;  // NOLINT(google-build-using-namespace)
        $uint id = dispatch_id().x;
        $uint4 word = heap.buffer<uint4>(id & 7u).read(id);
        $float4 tex = heap.tex2d(id & 3u).sample(make_float2(0.5f, 0.5f));
        out.write(id, word.x + cast<uint32_t>(tex.x * 255.f));
    };
    for (const auto& target : {MakeD3D12Target(), MakeVulkanTarget()}) {
        comp::LuisaCompiledArtifact artifact{};
        std::string err;
        if (!Require(comp::CompileLuisaComputeKernel<Sig>(target, kernel, artifact, err),
                     "compile bindless buffer + tex2d compute kernel")) {
            std::cerr << "Error (" << (target.D3D12 ? "D3D12" : "Vulkan") << "): " << err << '\n';
            return false;
        }
        const uint32_t expectedBufSpace = target.D3D12 ? 1u : 2u;
        const uint32_t expectedTexSpace = target.D3D12 ? 2u : 3u;
        if (!Require(artifact.BindlessBufferHeapSpace == expectedBufSpace &&
                         artifact.BindlessTex2DHeapSpace == expectedTexSpace &&
                         artifact.BindlessTex3DHeapSpace == comp::kLuisaInvalidIndex &&
                         artifact.Params[0].Kind == comp::LuisaParamKind::BindlessArray &&
                         artifact.Params[0].ReadBindingId != comp::kLuisaInvalidIndex &&
                         (target.D3D12 || artifact.Params[0].MetadataBindingId != comp::kLuisaInvalidIndex),
                     "bindless compute kernel exposes buffer + tex2d heap spaces and slot/metadata bindings")) {
            return false;
        }
        if (!ValidateBytecode(artifact, "test:bindless_compute")) return false;
    }
    return true;
}

bool TestVolume3DCompute() {
    using Sig = comp::LuisaComputeSignature<comp::LuisaVolume3DTag<float>, comp::LuisaRWVolume3DTag<float>>;
    lc::Kernel3D kernel = [](lc::VolumeVar<float> src, lc::VolumeVar<float> dst) {
        using namespace luisa::compute;  // NOLINT(google-build-using-namespace)
        set_block_size(4u, 4u, 4u);
        $uint3 coord = dispatch_id();
        $uint3 sz = dispatch_size();
        $if((coord.x < sz.x) & (coord.y < sz.y) & (coord.z < sz.z)) {
            $float3 uvw = (make_float3(coord) + 0.5f) / make_float3(max(sz, make_uint3(1u)));
            $float4 sampled = src.sample(uvw, SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE);
            dst.write(coord, sampled * 0.5f + make_float4(uvw, 1.f));
        };
    };
    for (const auto& target : {MakeD3D12Target(), MakeVulkanTarget()}) {
        comp::LuisaCompiledArtifact artifact{};
        std::string err;
        if (!Require(comp::CompileLuisaComputeKernel<Sig>(target, kernel, artifact, err),
                     "compile Volume3D read/write compute kernel")) {
            std::cerr << "Error (" << (target.D3D12 ? "D3D12" : "Vulkan") << "): " << err << '\n';
            return false;
        }
        if (!Require(artifact.Params.size() == 2u &&
                         artifact.Params[0].Kind == comp::LuisaParamKind::Volume3D &&
                         artifact.Params[1].Kind == comp::LuisaParamKind::RWVolume3D &&
                         !artifact.Params[1].ShaderReads && artifact.Params[1].ShaderWrites &&
                         artifact.Group0Bindings[artifact.Params[0].ReadBindingId].Role == comp::LuisaBindingRole::Texture3D &&
                         artifact.Group0Bindings[artifact.Params[1].WriteBindingId].Role == comp::LuisaBindingRole::RWTexture3D,
                     "Volume3D/RWVolume3D roles emitted properly")) {
            return false;
        }
        if (!ValidateBytecode(artifact, "test:volume3d_compute")) return false;
    }
    return true;
}

bool TestVolume3DUintLutAndBitOps() {
    using Sig = comp::LuisaComputeSignature<
        TestParams,
        comp::LuisaVolume3DTag<uint32_t>,
        comp::LuisaImage2DTag<uint32_t>,
        comp::LuisaRWImage2DTag<float>>;

    lc::Kernel2D kernel = [](const lc::Var<TestParams>& params,
                             lc::VolumeVar<uint32_t> lut3d,
                             lc::ImageVar<uint32_t> maskImg,
                             lc::ImageVar<float> outAo) {
        using namespace luisa::compute;  // NOLINT(google-build-using-namespace)
        set_block_size(8u, 8u, 1u);
        $uint2 px = dispatch_id().xy();
        $if((px.x < params.Width) & (px.y < params.Height)) {
            $uint3 coord3 = make_uint3(px.x & 7u, px.y & 7u, params.Slice & 7u);
            $uint lutBits = lut3d.read(coord3).x;
            $uint texBits = maskImg.read(px).x;
            $uint combined = (lutBits & params.Mask) | texBits;
            $uint ones = popcount(combined);
            $uint leadZeros = clz(combined | 1u);
            $float ao = 1.f - cast<float>(ones) / 32.f;
            $uint aoBits = as<uint32_t>(ao);
            $uint mixedBits = aoBits ^ (leadZeros << 1u) ^ (combined & 1u);
            $float mixedFloat = as<float>(mixedBits);
            $float normLz = cast<float>(leadZeros) / 32.f;
            outAo.write(px, make_float4(ao, normLz, mixedFloat, cast<float>(aoBits & 0xffu) / 255.f));
        };
    };

    for (const auto& target : {MakeD3D12Target(), MakeVulkanTarget()}) {
        comp::LuisaCompiledArtifact artifact{};
        std::string err;
        if (!Require(comp::CompileLuisaComputeKernel<Sig>(target, kernel, artifact, err),
                     "compile Volume3D uint32 LUT + bit-ops compute kernel")) {
            std::cerr << "Error (" << (target.D3D12 ? "D3D12" : "Vulkan") << "): " << err << '\n';
            return false;
        }
        std::string layoutErr;
        if (!Require(artifact.ValidateLayout(&layoutErr), "Volume3D uint32 LUT layout valid")) {
            std::cerr << "Layout (" << (target.D3D12 ? "D3D12" : "Vulkan") << "): " << layoutErr << '\n';
            return false;
        }
        if (!Require(artifact.Params.size() == 4u &&
                         artifact.Params[0].Kind == comp::LuisaParamKind::Value &&
                         artifact.Params[0].ByteSize == sizeof(TestParams) &&
                         artifact.Params[1].Kind == comp::LuisaParamKind::Volume3D &&
                         artifact.Params[1].Channel == comp::LuisaChannelKind::Uint &&
                         artifact.Params[1].ShaderReads && !artifact.Params[1].ShaderWrites &&
                         artifact.Params[2].Kind == comp::LuisaParamKind::Image2D &&
                         artifact.Params[2].Channel == comp::LuisaChannelKind::Uint &&
                         artifact.Params[2].ShaderReads && !artifact.Params[2].ShaderWrites &&
                         artifact.Params[3].Kind == comp::LuisaParamKind::RWImage2D &&
                         artifact.Params[3].Channel == comp::LuisaChannelKind::Float &&
                         !artifact.Params[3].ShaderReads && artifact.Params[3].ShaderWrites &&
                         artifact.Group0Bindings[artifact.Params[1].ReadBindingId].Role == comp::LuisaBindingRole::Texture3D &&
                         artifact.Group0Bindings[artifact.Params[2].ReadBindingId].Role == comp::LuisaBindingRole::Texture2D &&
                         artifact.Group0Bindings[artifact.Params[3].WriteBindingId].Role == comp::LuisaBindingRole::RWTexture2D,
                     "Volume3D uint32 LUT param placement and binding roles")) {
            return false;
        }
        if (!ValidateBytecode(artifact, target.D3D12 ? "test:tier2_volume3d_uint_lut.dxil"
                                                     : "test:tier2_volume3d_uint_lut.spirv")) {
            return false;
        }
    }
    return true;
}

bool TestMipChainUintAndBufferAtomics() {
    using Sig = comp::LuisaComputeSignature<
        uint32_t,
        comp::LuisaImage2DTag<uint32_t>,
        comp::LuisaRWImage2DTag<uint32_t>,
        comp::LuisaRWBufferTag<uint32_t>>;

    lc::Kernel2D kernel = [](const lc::UInt& width,
                             lc::ImageVar<uint32_t> srcMip,
                             lc::ImageVar<uint32_t> dstMip,
                             lc::BufferVar<uint32_t> stats) {
        using namespace luisa::compute;  // NOLINT(google-build-using-namespace)
        set_block_size(8u, 8u, 1u);
        $uint2 px = dispatch_id().xy();
        $uint2 srcBase = px * 2u;
        $uint d00 = srcMip.read(srcBase).x;
        $uint d10 = srcMip.read(srcBase + make_uint2(1u, 0u)).x;
        $uint d01 = srcMip.read(srcBase + make_uint2(0u, 1u)).x;
        $uint d11 = srcMip.read(srcBase + make_uint2(1u, 1u)).x;
        $uint minD = min(min(d00, d10), min(d01, d11));
        $uint maxD = max(max(d00, d10), max(d01, d11));
        $uint reduced = minD ^ (maxD & 0xffu);
        $if(px.x < width) {
            dstMip.write(px, make_uint4(reduced, maxD, minD, 0u));
        };

        $uint prevAdd = stats.atomic(0u).fetch_add(1u);
        $uint prevOr = stats.atomic(1u).fetch_or(1u << (px.x & 31u));
        $uint prevMax = stats.atomic(2u).fetch_max(maxD);
        $uint prevMin = stats.atomic(3u).fetch_min(minD);
        $uint prevCas = stats.atomic(4u).compare_exchange(0u, prevAdd + 1u);
        $if((prevOr == 0u) & (prevMax == 0u) & (prevMin == 0xffffffffu) & (prevCas == 0u)) {
            dstMip.write(px, make_uint4(reduced | 1u, maxD, minD, 1u));
        };
    };

    for (const auto& target : {MakeD3D12Target(), MakeVulkanTarget()}) {
        comp::LuisaCompiledArtifact artifact{};
        std::string err;
        if (!Require(comp::CompileLuisaComputeKernel<Sig>(target, kernel, artifact, err),
                     "compile R32_UINT mip chain + buffer atomics compute kernel")) {
            std::cerr << "Error (" << (target.D3D12 ? "D3D12" : "Vulkan") << "): " << err << '\n';
            return false;
        }
        std::string layoutErr;
        if (!Require(artifact.ValidateLayout(&layoutErr), "R32_UINT mip chain + atomics layout valid")) {
            std::cerr << "Layout (" << (target.D3D12 ? "D3D12" : "Vulkan") << "): " << layoutErr << '\n';
            return false;
        }
        if (!Require(artifact.Params.size() == 4u &&
                         artifact.Params[0].Kind == comp::LuisaParamKind::Value &&
                         artifact.Params[0].ByteSize == sizeof(uint32_t) &&
                         artifact.Params[1].Kind == comp::LuisaParamKind::Image2D &&
                         artifact.Params[1].Channel == comp::LuisaChannelKind::Uint &&
                         artifact.Params[1].ShaderReads && !artifact.Params[1].ShaderWrites &&
                         artifact.Params[2].Kind == comp::LuisaParamKind::RWImage2D &&
                         artifact.Params[2].Channel == comp::LuisaChannelKind::Uint &&
                         !artifact.Params[2].ShaderReads && artifact.Params[2].ShaderWrites &&
                         artifact.Params[3].Kind == comp::LuisaParamKind::RWBuffer &&
                         artifact.Params[3].ShaderWrites &&
                         artifact.Group0Bindings[artifact.Params[1].ReadBindingId].Role == comp::LuisaBindingRole::Texture2D &&
                         artifact.Group0Bindings[artifact.Params[2].WriteBindingId].Role == comp::LuisaBindingRole::RWTexture2D,
                     "R32_UINT mip chain subresource read/write separation and buffer atomic placement")) {
            return false;
        }
        if (!ValidateBytecode(artifact, target.D3D12 ? "test:tier2_mip_atomics.dxil"
                                                     : "test:tier2_mip_atomics.spirv")) {
            return false;
        }
    }
    return true;
}

bool TestWaveStreamCompactionAndSharedFallback() {
    using Sig = comp::LuisaComputeSignature<
        uint32_t,
        comp::LuisaBufferTag<uint32_t>,
        comp::LuisaRWBufferTag<uint32_t>,
        comp::LuisaRWBufferTag<uint32_t>>;

    auto makeNoWaveTarget = [](comp::LuisaTargetConfig cfg) noexcept {
        cfg.WaveOps = false;
        cfg.SubgroupBasic = false;
        cfg.SubgroupVote = false;
        cfg.SubgroupArithmetic = false;
        cfg.SubgroupBallot = false;
        cfg.SubgroupShuffle = false;
        return cfg;
    };

    auto compileVariant = [](const comp::LuisaTargetConfig& target, bool expectWave, const char* id) -> bool {
        const bool useWave = target.WaveOps && target.SubgroupBallot && target.SubgroupArithmetic;
        if (!Require(useWave == expectWave, "wave compaction branch matches target capabilities")) {
            return false;
        }
        lc::Kernel1D kernel = [useWave](const lc::UInt& count,
                                        lc::BufferVar<uint32_t> visibilityFlags,
                                        lc::BufferVar<uint32_t> compactedOut,
                                        lc::BufferVar<uint32_t> globalCounter) {
            using namespace luisa::compute;  // NOLINT(google-build-using-namespace)
            set_block_size(64u);
            $uint tid = thread_id().x;
            $uint gid = dispatch_id().x;
            $bool alive = (gid < count) & (visibilityFlags.read(gid) != 0u);

            if (useWave) {
                $uint activeCount = warp_active_count_bits(alive);
                $uint laneOffset = warp_prefix_count_bits(alive);
                $uint waveBase = 0u;
                $if(activeCount > 0u) {
                    $if(warp_is_first_active_lane()) {
                        waveBase = globalCounter.atomic(0u).fetch_add(activeCount);
                    };
                    waveBase = warp_read_first_active_lane(waveBase);
                    $if(alive) {
                        compactedOut.write(waveBase + laneOffset, gid);
                    };
                };
            } else {
                Shared<uint32_t> groupCount{1u};
                Shared<uint32_t> groupBase{1u};
                $if(tid == 0u) {
                    groupCount[0u] = 0u;
                    groupBase[0u] = 0u;
                };
                sync_block();
                $uint localOffset = 0u;
                $if(alive) {
                    localOffset = groupCount.atomic(0u).fetch_add(1u);
                };
                sync_block();
                $if(tid == 0u) {
                    $uint total = groupCount[0u];
                    $if(total > 0u) {
                        groupBase[0u] = globalCounter.atomic(0u).fetch_add(total);
                    };
                };
                sync_block();
                $if(alive) {
                    compactedOut.write(groupBase[0u] + localOffset, gid);
                };
            }
        };

        comp::LuisaCompiledArtifact artifact{};
        std::string err;
        if (!Require(comp::CompileLuisaComputeKernel<Sig>(target, kernel, artifact, err),
                     "compile stream compaction compute kernel")) {
            std::cerr << "Error (" << id << "): " << err << '\n';
            return false;
        }
        std::string layoutErr;
        if (!Require(artifact.ValidateLayout(&layoutErr), "stream compaction layout valid")) {
            std::cerr << "Layout (" << id << "): " << layoutErr << '\n';
            return false;
        }
        if (!Require(artifact.Params.size() == 4u &&
                         artifact.Params[1].Kind == comp::LuisaParamKind::Buffer &&
                         artifact.Params[1].ShaderReads && !artifact.Params[1].ShaderWrites &&
                         artifact.Params[2].Kind == comp::LuisaParamKind::RWBuffer &&
                         !artifact.Params[2].ShaderReads && artifact.Params[2].ShaderWrites &&
                         artifact.Params[3].Kind == comp::LuisaParamKind::RWBuffer &&
                         artifact.Params[3].ShaderWrites,
                     "stream compaction buffer read/write placement")) {
            return false;
        }
        return ValidateBytecode(artifact, id);
    };

    const auto dxWave = MakeD3D12Target();
    const auto vkWave = MakeVulkanTarget();
    const auto dxFallback = makeNoWaveTarget(dxWave);
    const auto vkFallback = makeNoWaveTarget(vkWave);

    if (!compileVariant(dxWave, true, "test:tier2_compact_wave.dxil")) return false;
    if (!compileVariant(vkWave, true, "test:tier2_compact_wave.spirv")) return false;
    if (!compileVariant(dxFallback, false, "test:tier2_compact_shared.dxil")) return false;
    if (!compileVariant(vkFallback, false, "test:tier2_compact_shared.spirv")) return false;
    return true;
}

}  // namespace

int RunLuisaRhiTests() {
    comp::SetLuisaLogLevel(comp::LuisaLogLevel::Warn);
    if (!TestSamplerHeapSlotOrder()) return 1;
    if (!TestBufferBindingRangePlanning()) return 1;
    if (!TestAllBuiltinShaders()) return 1;
    if (!TestBindlessComputeBufferAndTex2D()) return 1;
    if (!TestVolume3DCompute()) return 1;
    if (!TestVolume3DUintLutAndBitOps()) return 1;
    if (!TestMipChainUintAndBufferAtomics()) return 1;
    if (!TestWaveStreamCompactionAndSharedFallback()) return 1;
    if (!TestRasterInterfaceAndExplicitReadView()) return 1;
    if (!TestTerrainFilterVariantsAndNoAnisoFallback()) return 1;
    if (!TestGlobalAndTrailerLayout()) return 1;
    if (!TestComputeAdvancedPrimitives()) return 1;
    if (!TestDiskCacheRoundTripAndTampering()) return 1;
    std::cout << "gpu.luisa_rhi: all checks passed\n";
    return 0;
}

}  // namespace luciora::test

int main() {
    try {
        return luciora::test::RunLuisaRhiTests();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL: uncaught exception: %s\n", e.what());
        return 1;
    } catch (...) {
        std::fputs("FAIL: unknown uncaught exception\n", stderr);
        return 1;
    }
}
