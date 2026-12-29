#include "luisa_rhi.h"

#include <luciora/platform.h>

#include "abi/device_info.h"
#include "compiler/luisa_compiler.h"
#include "compiler/luisa_dsl_compile.h"
#include "compiler/spirv_dxil_translator.h"
#include "compiler/spirv_reflection.h"
#include "graph/buffer_pool.h"
#include "graph/frame_upload.h"
#include "pipeline/luisa_pass.h"
#include "platform/capture_probe.h"
#include "program/luisa_program.h"
#include "session/renderer.h"
#include "shader/builtin_output_shaders.h"
#include "shader/builtin_terrain_shaders.h"
#include "shader/titan_ao_shaders.h"
#include "shader/titan_atmosphere_shaders.h"
#include "shader/titan_cull_shaders.h"
#include "shader/titan_lighting_shaders.h"
#include "shader/titan_pipeline_shaders.h"
#include "shader/titan_post_shaders.h"
#include "shader/titan_shadow_shaders.h"

#include <radray/logger.h>
#include <radray/runtime/frame_scheduler.h>
#include <radray/runtime/gpu_device.h>
#include <radray/runtime/gpu_env.h>
#include <radray/runtime/gpu_resource.h>
#include <radray/runtime/rdg.h>
#include <radray/runtime/render_graph_pipeline.h>

#include <luisa/dsl/sugar.h>

#if defined(LUCIORA_PLATFORM_WINDOWS)
#include <radray/win32_headers.h>
#else
#include <cstdlib>
#endif

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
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

class ScopedDisableGpuUploadEnv final {
public:
    ScopedDisableGpuUploadEnv() {
#if defined(LUCIORA_PLATFORM_WINDOWS)
        const DWORD needed = ::GetEnvironmentVariableW(L"LUCIORA_DISABLE_GPU_UPLOAD", nullptr, 0u);
        if (needed > 0u) {
            _hadOriginal = true;
            _original.resize(needed);
            const DWORD copied = ::GetEnvironmentVariableW(
                L"LUCIORA_DISABLE_GPU_UPLOAD",
                _original.data(),
                static_cast<DWORD>(_original.size()));
            _original.resize(copied);
        } else if (::GetLastError() != ERROR_ENVVAR_NOT_FOUND) {
            _hadOriginal = true;
            _original.clear();
        }
#else
        const char* prev = std::getenv("LUCIORA_DISABLE_GPU_UPLOAD");  // NOLINT(concurrency-mt-unsafe)
        if (prev != nullptr) {
            _hadOriginal = true;
            _original = prev;
        }
#endif
    }

    ~ScopedDisableGpuUploadEnv() {
#if defined(LUCIORA_PLATFORM_WINDOWS)
        if (_hadOriginal) {
            ::SetEnvironmentVariableW(L"LUCIORA_DISABLE_GPU_UPLOAD", _original.c_str());
        } else {
            ::SetEnvironmentVariableW(L"LUCIORA_DISABLE_GPU_UPLOAD", nullptr);
        }
#else
        if (_hadOriginal) {
            ::setenv("LUCIORA_DISABLE_GPU_UPLOAD", _original.c_str(), 1);  // NOLINT(concurrency-mt-unsafe)
        } else {
            ::unsetenv("LUCIORA_DISABLE_GPU_UPLOAD");  // NOLINT(concurrency-mt-unsafe)
        }
#endif
        (void)luciora::platform::RefreshCaptureProbe();
    }

    ScopedDisableGpuUploadEnv(const ScopedDisableGpuUploadEnv&) = delete;
    ScopedDisableGpuUploadEnv& operator=(const ScopedDisableGpuUploadEnv&) = delete;

    void SetWithoutRefresh(std::string_view value) const {
#if defined(LUCIORA_PLATFORM_WINDOWS)
        std::wstring wide(value.begin(), value.end());
        ::SetEnvironmentVariableW(L"LUCIORA_DISABLE_GPU_UPLOAD", wide.c_str());
#else
        std::string owned{value};
        ::setenv("LUCIORA_DISABLE_GPU_UPLOAD", owned.c_str(), 1);  // NOLINT(concurrency-mt-unsafe)
#endif
    }

    void UnsetWithoutRefresh() const {
#if defined(LUCIORA_PLATFORM_WINDOWS)
        ::SetEnvironmentVariableW(L"LUCIORA_DISABLE_GPU_UPLOAD", nullptr);
#else
        ::unsetenv("LUCIORA_DISABLE_GPU_UPLOAD");  // NOLINT(concurrency-mt-unsafe)
#endif
    }

    void Set(std::string_view value) const {
        SetWithoutRefresh(value);
        (void)luciora::platform::RefreshCaptureProbe();
    }

    void Unset() const {
        UnsetWithoutRefresh();
        (void)luciora::platform::RefreshCaptureProbe();
    }

private:
    bool _hadOriginal{false};
#if defined(LUCIORA_PLATFORM_WINDOWS)
    std::wstring _original;
#else
    std::string _original;
#endif
};

bool TestCaptureProbeEnvAndPolicySelection() {
    using luciora::BufferPool;
    using luciora::ResolveDynamicBufferResidency;
    using luciora::StreamResidency;
    using luciora::platform::CachedGpuUploadDisableReason;
    using luciora::platform::GpuUploadDisableReason;
    using luciora::platform::GpuUploadDisableReasonName;
    using luciora::platform::IsGpuUploadDisabledByEnv;
    using luciora::platform::IsGpuUploadHeapDisabled;
    using luciora::platform::ProbeGpuUploadDisableReason;
    using luciora::platform::ProbeGraphicsCaptureLayer;
    using luciora::platform::RefreshCaptureProbe;
    using luciora::platform::RefreshCaptureProbeIfEnabled;
    using radray::DynamicBufferResidency;
    using radray::GpuBufferMemory;
    using radray::gpu::BufferUse;

    if (!Require(!GpuUploadDisableReasonName(GpuUploadDisableReason::None).empty() &&
                     GpuUploadDisableReasonName(GpuUploadDisableReason::EnvOverride) == "LUCIORA_DISABLE_GPU_UPLOAD" &&
                     GpuUploadDisableReasonName(GpuUploadDisableReason::NsightInterception) == "Nvda.Graphics.Interception.dll" &&
                     GpuUploadDisableReasonName(GpuUploadDisableReason::RenderDoc) == "renderdoc.dll" &&
                     GpuUploadDisableReasonName(GpuUploadDisableReason::WinPixGpuCapturer) == "WinPixGpuCapturer.dll",
                 "capture probe reason diagnostic names")) {
        return false;
    }

    ScopedDisableGpuUploadEnv envGuard;

    // 1. Validate env parser independently of any loaded capture DLL.
    envGuard.Unset();
    if (!Require(!IsGpuUploadDisabledByEnv(), "unset LUCIORA_DISABLE_GPU_UPLOAD is false")) return false;

    const std::string longPaddedZero = std::string(80u, ' ') + "0" + std::string(8u, '\t');
    const std::string longPaddedOne = std::string(80u, ' ') + "1" + std::string(8u, ' ');
    for (std::string_view falsy : {
             std::string_view{""},
             std::string_view{"   \t\r\n "},
             std::string_view{"0"},
             std::string_view{"false"},
             std::string_view{"FALSE"},
             std::string_view{"False"},
             std::string_view{"no"},
             std::string_view{"NO"},
             std::string_view{"off"},
             std::string_view{"OFF"},
             std::string_view{"2"},
             std::string_view{"flase"},
             std::string_view{"10"},
             std::string_view{longPaddedZero},
         }) {
        envGuard.Set(falsy);
        if (!Require(!IsGpuUploadDisabledByEnv(), "falsy LUCIORA_DISABLE_GPU_UPLOAD token")) {
            std::cerr << "  token='" << falsy << "'\n";
            return false;
        }
    }

    for (std::string_view truthy : {
             std::string_view{"1"},
             std::string_view{"true"},
             std::string_view{"TRUE"},
             std::string_view{"True"},
             std::string_view{"yes"},
             std::string_view{"YES"},
             std::string_view{"on"},
             std::string_view{"ON"},
             std::string_view{"  1  "},
             std::string_view{"\tTrUe\r\n"},
             std::string_view{" Yes "},
             std::string_view{longPaddedOne},
         }) {
        envGuard.Set(truthy);
        if (!Require(IsGpuUploadDisabledByEnv(), "truthy LUCIORA_DISABLE_GPU_UPLOAD token")) {
            std::cerr << "  token='" << truthy << "'\n";
            return false;
        }
    }

    constexpr size_t kStreamLimit = 64u << 10;
    const auto liveCapture = ProbeGraphicsCaptureLayer();
    if (liveCapture == GpuUploadDisableReason::None) {
        // 2. Normal path (env unset and "0"): DeviceUploadWithFallback + PreferDevice active.
        for (const bool setZero : {false, true}) {
            if (setZero) {
                envGuard.Set("0");
            } else {
                envGuard.Unset();
            }
            if (!Require(ProbeGpuUploadDisableReason() == GpuUploadDisableReason::None &&
                             RefreshCaptureProbe() == GpuUploadDisableReason::None &&
                             !IsGpuUploadHeapDisabled(),
                         "normal path reports GPU upload enabled")) {
                return false;
            }
            if (!Require(BufferPool::SelectFenceRotatedMemory(BufferUse::CopySource) == GpuBufferMemory::HostUpload &&
                             BufferPool::SelectFenceRotatedMemory(BufferUse::CBuffer) == GpuBufferMemory::DeviceUploadWithFallback &&
                             BufferPool::SelectFenceRotatedMemory(BufferUse::Vertex) == GpuBufferMemory::DeviceUploadWithFallback &&
                             BufferPool::SelectFenceRotatedMemory(BufferUse::Index) == GpuBufferMemory::DeviceUploadWithFallback &&
                             BufferPool::SelectFenceRotatedMemory(BufferUse::Indirect | BufferUse::CopySource) == GpuBufferMemory::DeviceUploadWithFallback,
                         "normal path BufferPool::SelectFenceRotatedMemory")) {
                return false;
            }
            if (!Require(StreamResidency(0u) == DynamicBufferResidency::PreferDevice &&
                             StreamResidency(kStreamLimit) == DynamicBufferResidency::PreferDevice &&
                             StreamResidency(kStreamLimit + 1u) == DynamicBufferResidency::HostOnly &&
                             ResolveDynamicBufferResidency(DynamicBufferResidency::PreferDevice) == DynamicBufferResidency::PreferDevice &&
                             ResolveDynamicBufferResidency(DynamicBufferResidency::HostOnly) == DynamicBufferResidency::HostOnly,
                         "normal path StreamResidency and ResolveDynamicBufferResidency")) {
                return false;
            }
        }

        // 3. Env override path ("1" and "true"): automatic fallback to HostUpload + HostOnly everywhere.
        for (std::string_view token : {std::string_view{"1"}, std::string_view{"true"}}) {
            envGuard.Set(token);
            if (!Require(ProbeGpuUploadDisableReason() == GpuUploadDisableReason::EnvOverride &&
                             RefreshCaptureProbe() == GpuUploadDisableReason::EnvOverride &&
                             IsGpuUploadHeapDisabled(),
                         "env override reports GPU upload disabled")) {
                return false;
            }
            if (!Require(BufferPool::SelectFenceRotatedMemory(BufferUse::CopySource) == GpuBufferMemory::HostUpload &&
                             BufferPool::SelectFenceRotatedMemory(BufferUse::CBuffer) == GpuBufferMemory::HostUpload &&
                             BufferPool::SelectFenceRotatedMemory(BufferUse::Vertex) == GpuBufferMemory::HostUpload &&
                             BufferPool::SelectFenceRotatedMemory(BufferUse::Index) == GpuBufferMemory::HostUpload &&
                             BufferPool::SelectFenceRotatedMemory(BufferUse::Indirect | BufferUse::CopySource) == GpuBufferMemory::HostUpload,
                         "fallback path BufferPool::SelectFenceRotatedMemory forces HostUpload")) {
                return false;
            }
            if (!Require(StreamResidency(0u) == DynamicBufferResidency::HostOnly &&
                             StreamResidency(1024u) == DynamicBufferResidency::HostOnly &&
                             StreamResidency(kStreamLimit) == DynamicBufferResidency::HostOnly &&
                             StreamResidency(kStreamLimit + 1u) == DynamicBufferResidency::HostOnly &&
                             ResolveDynamicBufferResidency(DynamicBufferResidency::PreferDevice) == DynamicBufferResidency::HostOnly &&
                             ResolveDynamicBufferResidency(DynamicBufferResidency::HostOnly) == DynamicBufferResidency::HostOnly,
                         "fallback path StreamResidency and ResolveDynamicBufferResidency force HostOnly")) {
                return false;
            }
        }

        // 4. RefreshCaptureProbeIfEnabled: refreshes None -> disabled once, remains sticky once disabled.
        envGuard.Unset();
        bool transitioned = true;
        if (!Require(RefreshCaptureProbeIfEnabled(&transitioned) == GpuUploadDisableReason::None && !transitioned,
                     "RefreshCaptureProbeIfEnabled stays None when enabled")) {
            return false;
        }
        envGuard.SetWithoutRefresh("1");
        if (!Require(CachedGpuUploadDisableReason() == GpuUploadDisableReason::None,
                     "cached policy stays stale None before runtime boundary refresh")) {
            return false;
        }
        if (!Require(RefreshCaptureProbeIfEnabled(&transitioned) == GpuUploadDisableReason::EnvOverride &&
                         transitioned && IsGpuUploadHeapDisabled(),
                     "RefreshCaptureProbeIfEnabled transitions None -> EnvOverride")) {
            return false;
        }
        if (!Require(RefreshCaptureProbeIfEnabled(&transitioned) == GpuUploadDisableReason::EnvOverride && !transitioned,
                     "RefreshCaptureProbeIfEnabled does not re-trigger transition once disabled")) {
            return false;
        }
        envGuard.UnsetWithoutRefresh();
        if (!Require(RefreshCaptureProbeIfEnabled(&transitioned) == GpuUploadDisableReason::EnvOverride && !transitioned,
                     "RefreshCaptureProbeIfEnabled keeps cached disabled state without repeating OS queries")) {
            return false;
        }
        if (!Require(RefreshCaptureProbe() == GpuUploadDisableReason::None && !IsGpuUploadHeapDisabled(),
                     "explicit RefreshCaptureProbe resets disabled state when env unset")) {
            return false;
        }
    } else {
        // Running inside an actual capture layer: capture DLL must keep GPU upload disabled even if env="0".
        envGuard.Set("0");
        if (!Require(ProbeGpuUploadDisableReason() == liveCapture &&
                         IsGpuUploadHeapDisabled() &&
                         BufferPool::SelectFenceRotatedMemory(BufferUse::CBuffer) == GpuBufferMemory::HostUpload &&
                         StreamResidency(1024u) == DynamicBufferResidency::HostOnly &&
                         ResolveDynamicBufferResidency(DynamicBufferResidency::PreferDevice) == DynamicBufferResidency::HostOnly,
                     "capture DLL forces HostUpload/HostOnly even with LUCIORA_DISABLE_GPU_UPLOAD=0")) {
            return false;
        }
    }

    return true;
}

#if defined(LUCIORA_PLATFORM_WINDOWS)
struct D3D12ValidationAudit {
    std::mutex Mutex;
    uint32_t Errors{0u};
    uint32_t Criticals{0u};
    uint32_t UnexpectedWarnings{0u};
    std::string FirstIssue;

    static void Callback(radray::LogLevel level, std::string_view message, void* userData) {
        auto* self = static_cast<D3D12ValidationAudit*>(userData);
        if (self == nullptr) return;
        std::lock_guard lock(self->Mutex);
        if (level == radray::LogLevel::Critical) {
            ++self->Criticals;
            if (self->FirstIssue.empty()) self->FirstIssue = std::string{message};
        } else if (level == radray::LogLevel::Err) {
            ++self->Errors;
            if (self->FirstIssue.empty()) self->FirstIssue = std::string{message};
        } else if (level == radray::LogLevel::Warn) {
            const bool isGraphicsValidation =
                message.find("d3d12") != std::string_view::npos ||
                message.find("dxgi") != std::string_view::npos;
            const bool isBenignWarning =
                message.find("id:971") != std::string_view::npos ||
                message.find("id:821") != std::string_view::npos;
            if (isGraphicsValidation && !isBenignWarning) {
                ++self->UnexpectedWarnings;
                if (self->FirstIssue.empty()) self->FirstIssue = std::string{message};
            }
        }
    }
};

class ScopedLogAudit final {
public:
    explicit ScopedLogAudit(D3D12ValidationAudit& audit) noexcept {
        radray::SetLogCallback(&D3D12ValidationAudit::Callback, &audit);
    }
    ~ScopedLogAudit() {
        radray::FlushLog();
        radray::ClearLogCallback();
    }
    ScopedLogAudit(const ScopedLogAudit&) = delete;
    ScopedLogAudit& operator=(const ScopedLogAudit&) = delete;
};

using CaptureProbeComputeSig = comp::LuisaComputeSignature<
    ComputeParams,
    comp::LuisaBufferTag<uint32_t>,
    comp::LuisaRWBufferTag<uint32_t>>;

class CaptureProbeFramePipeline final : public radray::RenderGraphFramePipeline {
public:
    struct FrameState {
        ComputeParams Params{16u, 1u, 0x5A3C19E7u, 0x11u};
        std::array<uint32_t, 16u> CbPattern{};
        std::array<uint32_t, 16u> ComputeSrcPattern{};
        std::array<uint32_t, 16u> StreamPattern{};
        std::array<uint32_t, 16u> IndirectPattern{};
        luciora::LuisaComputeProgram<CaptureProbeComputeSig> ComputeProgram{};
        radray::gpu::Buffer* ComputeDstBuffer{};
        radray::gpu::Buffer* ComputeReadback{};
        radray::gpu::Buffer* StreamReadback{};
        radray::gpu::Buffer* IndirectReadback{};
        radray::gpu::BufferMemoryProperties CbMem{};
        radray::gpu::BufferMemoryProperties ComputeSrcMem{};
        radray::gpu::BufferMemoryProperties StreamMem{};
        radray::gpu::BufferMemoryProperties IndirectMem{};
        radray::gpu::MemoryType CbMemType{radray::gpu::MemoryType::DeviceLocal};
        radray::gpu::MemoryType ComputeSrcMemType{radray::gpu::MemoryType::DeviceLocal};
        radray::gpu::MemoryType StreamMemType{radray::gpu::MemoryType::DeviceLocal};
        radray::gpu::MemoryType IndirectMemType{radray::gpu::MemoryType::DeviceLocal};
        bool ComputePrepared{false};
        bool ComputeDispatched{false};
        bool CopyPrepared{false};
    };

    explicit CaptureProbeFramePipeline(radray::DeviceContext& device)
        : radray::RenderGraphFramePipeline(device, 1u, 1u << 20) {}

    FrameState* Active{};

    void Wait(radray::FrameSlot& slot) noexcept override { slot.WaitCompletion(); }
    void ExtractFrameData(radray::FrameSlot&) noexcept override {}

    void SetupGraph(radray::RDGBuilder& graph, radray::FrameSlot&) noexcept override try {
        (void)luciora::platform::RefreshCaptureProbeIfEnabled();
        auto& st = *Active;
        st.ComputePrepared = false;
        st.ComputeDispatched = false;
        st.CopyPrepared = false;

        const auto cbHandle = luciora::FrameConstantBuffer(
            graph,
            std::as_bytes(std::span<const uint32_t>{st.CbPattern}));
        const auto computeSrcHandle = graph.CreateDynamicBuffer(
            {.MaxSize = st.ComputeSrcPattern.size() * sizeof(uint32_t),
             .Usage = radray::gpu::BufferUse::Resource,
             .Residency = luciora::ResolveDynamicBufferResidency()},
            radray::RDGUploadSource::BorrowedBytes(std::as_bytes(std::span<const uint32_t>{st.ComputeSrcPattern})));
        const auto streamHandle = graph.CreateDynamicBuffer(
            {.MaxSize = st.StreamPattern.size() * sizeof(uint32_t),
             .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::CopySource,
             .Residency = luciora::StreamResidency(st.StreamPattern.size() * sizeof(uint32_t))},
            radray::RDGUploadSource::BorrowedBytes(std::as_bytes(std::span<const uint32_t>{st.StreamPattern})));
        const auto indirectHandle = graph.CreateDynamicBuffer(
            {.MaxSize = st.IndirectPattern.size() * sizeof(uint32_t),
             .Usage = radray::gpu::BufferUse::Indirect | radray::gpu::BufferUse::CopySource,
             .Residency = luciora::ResolveDynamicBufferResidency()},
            radray::RDGUploadSource::BorrowedBytes(std::as_bytes(std::span<const uint32_t>{st.IndirectPattern})));

        const auto computeDstHandle = graph.ImportBuffer(
            st.ComputeDstBuffer,
            radray::gpu::BufferSyncState::Undefined(),
            radray::gpu::BufferSyncState::CopySource());
        const auto dstCompute = graph.ImportBuffer(
            st.ComputeReadback,
            radray::gpu::BufferSyncState::Undefined(),
            radray::gpu::BufferSyncState::HostRead());
        const auto dstStream = graph.ImportBuffer(
            st.StreamReadback,
            radray::gpu::BufferSyncState::Undefined(),
            radray::gpu::BufferSyncState::HostRead());
        const auto dstIndirect = graph.ImportBuffer(
            st.IndirectReadback,
            radray::gpu::BufferSyncState::Undefined(),
            radray::gpu::BufferSyncState::HostRead());

        auto* pso = st.ComputeProgram.Compute();
        if (pso == nullptr) return;
        auto boundArgs = luciora::BindLuisaArgs(
            st.ComputeProgram,
            st.Params,
            luciora::LuisaBufferInput{computeSrcHandle},
            luciora::LuisaBufferInput{computeDstHandle});
        const auto globals = luciora::AllocateLuisaGlobalBuffer(graph, *st.ComputeProgram.Object(), 1u);

        struct ComputeVerifyPass {
            luciora::LuisaBoundArgs Args;
            luciora::LuisaGlobalAllocation Globals;
            radray::RDGBufferHandle Cb;
            radray::RDGBufferHandle Src;
            radray::gpu::ComputePipelineState* Pso;
            luciora::LuisaPreparedBinding Prepared{};
            FrameState* State;
        };
        graph.AddComputePass(
                 "CaptureProbe.ComputeVerify",
                 ComputeVerifyPass{std::move(boundArgs), globals, cbHandle, computeSrcHandle, pso, {}, &st},
                 +[](radray::RDGComputePassBuilder& builder, ComputeVerifyPass& data) {
                     luciora::DeclareLuisaComputeResources(builder, data.Args, data.Globals);
                     builder.ReadBuffer(
                         data.Cb,
                         radray::gpu::BufferSyncState::CBuffer(radray::gpu::PipelineStage::ComputeShader));
                 },
                 +[](const ComputeVerifyPass& data, radray::RDGComputePassContext& ctx) noexcept {
                     auto& encoder = ctx.GetEncoder();
                     encoder.BindComputePipelineState(data.Pso);
                     if (!luciora::BindPreparedLuisa(encoder, data.Prepared)) return false;
                     encoder.Dispatch(1u, 1u, 1u);
                     if (!encoder.IsValid()) return false;
                     data.State->ComputeDispatched = true;
                     return true;
                 },
                 +[](ComputeVerifyPass& data, radray::RDGPrepareContext& ctx) noexcept {
                     if (!luciora::PrepareLuisaBinding(
                             ctx, data.Args, data.Globals, 0u, data.Prepared, {16u, 1u, 1u, 0u})) {
                         return false;
                     }
                     const auto cbSlice = ctx.ResolveBuffer(data.Cb);
                     const auto srcSlice = ctx.ResolveBuffer(data.Src);
                     if (!cbSlice.Buffer || !srcSlice.Buffer) return false;
                     data.State->CbMem = cbSlice.Buffer.Get()->GetMemoryProperties();
                     data.State->CbMemType = cbSlice.Buffer.Get()->GetDesc().Memory;
                     data.State->ComputeSrcMem = srcSlice.Buffer.Get()->GetMemoryProperties();
                     data.State->ComputeSrcMemType = srcSlice.Buffer.Get()->GetDesc().Memory;
                     data.State->ComputePrepared = true;
                     return true;
                 })
            .NeverCull();

        struct CopyDynamic {
            radray::RDGBufferHandle ComputeSrc;
            radray::RDGBufferHandle StreamSrc;
            radray::RDGBufferHandle IndirectSrc;
            radray::RDGBufferHandle ComputeDst;
            radray::RDGBufferHandle StreamDst;
            radray::RDGBufferHandle IndirectDst;
            FrameState* State;
        };
        graph.AddCopyPass(
                 "CaptureProbe.CopyDynamicToReadback",
                 CopyDynamic{computeDstHandle, streamHandle, indirectHandle, dstCompute, dstStream, dstIndirect, &st},
                 +[](const CopyDynamic& op, radray::RDGCopyPassContext& ctx) noexcept {
                     const auto cSrc = ctx.ResolveBuffer(op.ComputeSrc);
                     const auto sSrc = ctx.ResolveBuffer(op.StreamSrc);
                     const auto iSrc = ctx.ResolveBuffer(op.IndirectSrc);
                     const auto cDst = ctx.ResolveBuffer(op.ComputeDst);
                     const auto sDst = ctx.ResolveBuffer(op.StreamDst);
                     const auto iDst = ctx.ResolveBuffer(op.IndirectDst);
                     auto& cmd = ctx.GetCommandBuffer();
                     cmd.CopyBufferToBuffer(cDst.Buffer.Get(), cDst.Offset, cSrc.Buffer.Get(), cSrc.Offset, cSrc.Size);
                     cmd.CopyBufferToBuffer(sDst.Buffer.Get(), sDst.Offset, sSrc.Buffer.Get(), sSrc.Offset, sSrc.Size);
                     cmd.CopyBufferToBuffer(iDst.Buffer.Get(), iDst.Offset, iSrc.Buffer.Get(), iSrc.Offset, iSrc.Size);
                     return cmd.IsValid();
                 },
                 +[](CopyDynamic& op, radray::RDGPrepareContext& ctx) noexcept {
                     const auto sSrc = ctx.ResolveBuffer(op.StreamSrc);
                     const auto iSrc = ctx.ResolveBuffer(op.IndirectSrc);
                     if (!sSrc.Buffer || !iSrc.Buffer) return false;
                     op.State->StreamMem = sSrc.Buffer.Get()->GetMemoryProperties();
                     op.State->IndirectMem = iSrc.Buffer.Get()->GetMemoryProperties();
                     op.State->StreamMemType = sSrc.Buffer.Get()->GetDesc().Memory;
                     op.State->IndirectMemType = iSrc.Buffer.Get()->GetDesc().Memory;
                     op.State->CopyPrepared = true;
                     return true;
                 })
            .ReadBuffer(computeDstHandle)
            .ReadBuffer(streamHandle)
            .ReadBuffer(indirectHandle)
            .WriteBuffer(dstCompute)
            .WriteBuffer(dstStream)
            .WriteBuffer(dstIndirect);
        graph.MarkOutput(dstCompute);
        graph.MarkOutput(dstStream);
        graph.MarkOutput(dstIndirect);
    } catch (...) {
        if (Active != nullptr) {
            Active->ComputePrepared = false;
            Active->ComputeDispatched = false;
            Active->CopyPrepared = false;
        }
    }

    bool SubmitFrame(radray::FrameSlot& slot, radray::RDGSubmitPlan& plan) noexcept override {
        const auto signal = slot.ReserveCompletionSignal();
        if (!signal) return false;
        plan.AddSignalFence(signal->Target, signal->Value);
        return plan.Submit(slot.GetQueue());
    }
};

bool ValidateUploadResidency(
    const char* label,
    radray::gpu::MemoryType memType,
    const radray::gpu::BufferMemoryProperties& props,
    bool expectDisabled,
    bool discreteGpu,
    bool hwDeviceUpload,
    bool& observedDeviceUpload) {
    if (!Require(props.IsHostVisible, label)) return false;
    if (expectDisabled) {
        if (!Require(memType == radray::gpu::MemoryType::HostUpload, label)) return false;
        if (discreteGpu && !Require(!props.IsDeviceLocal, label)) return false;
        return true;
    }
    const bool validType =
        memType == radray::gpu::MemoryType::HostUpload ||
        (hwDeviceUpload && memType == radray::gpu::MemoryType::DeviceUpload);
    if (!Require(validType, label)) return false;
    if (memType == radray::gpu::MemoryType::DeviceUpload) {
        observedDeviceUpload = true;
        if (discreteGpu && !Require(props.IsDeviceLocal, label)) return false;
    } else if (discreteGpu) {
        if (!Require(!props.IsDeviceLocal, label)) return false;
    }
    return true;
}

bool TestGpuUploadFallbackLiveD3D12Validation() {
    using luciora::BufferPool;
    using luciora::platform::CachedGpuUploadDisableReason;
    using luciora::platform::GpuUploadDisableReason;
    using luciora::platform::IsGpuUploadHeapDisabled;
    using luciora::platform::ProbeGraphicsCaptureLayer;
    using luciora::platform::RefreshCaptureProbe;
    using radray::GpuBufferMemory;

    ScopedDisableGpuUploadEnv envGuard;
    D3D12ValidationAudit audit{};
    bool gbvEnabled = true;
    bool observedDiscrete = false;
    bool observedHwDeviceUpload = false;
    bool observedDeviceUploadPool = false;
    bool observedDeviceUploadDynamic = false;
    uint32_t computeDispatches = 0u;

    {
        ScopedLogAudit logScope{audit};
        auto env = radray::Environment::Create(
                       radray::gpu::GpuBackend::D3D12,
                       true,
                       "LucioraCaptureProbeD3D12GBV",
                       true)
                       .Release();
        if (!env) {
            // Fall back to standard D3D12 debug layer if GBV is unavailable on the host OS SDK.
            gbvEnabled = false;
            {
                std::lock_guard lock(audit.Mutex);
                audit.Errors = 0u;
                audit.Criticals = 0u;
                audit.UnexpectedWarnings = 0u;
                audit.FirstIssue.clear();
            }
            env = radray::Environment::Create(
                      radray::gpu::GpuBackend::D3D12,
                      true,
                      "LucioraCaptureProbeD3D12Debug",
                      false)
                      .Release();
        }
        if (!Require(env != nullptr, "create D3D12 validation environment")) return false;

        auto deviceCtx = radray::DeviceContext::Create(*env, radray::gpu::NativeSurfaceHandle{}).Release();
        if (!Require(deviceCtx != nullptr, "create D3D12 device context")) return false;
        auto& device = deviceCtx->GetDevice();
        const auto caps = luciora::QueryDeviceCaps(device);

        // Compile a real descriptor-backed DXIL compute kernel to exercise GBV shader descriptor access.
        auto luisaRuntime = luciora::LuisaShaderRuntime::Create(*deviceCtx, caps, "");
        if (!Require(luisaRuntime != nullptr, "create LuisaShaderRuntime for GBV compute dispatch")) return false;

        lc::Kernel1D probeKernel = [](lc::Var<ComputeParams> params,
                                      lc::BufferVar<uint32_t> srcBuf,
                                      lc::BufferVar<uint32_t> dstBuf) {
            lc::set_block_size(32u, 1u, 1u);
            const auto idx = lc::dispatch_id().x;
            lc::if_(idx < params.Width, [&] {
                dstBuf.write(idx, (srcBuf.read(idx) ^ params.Mode) + params.Bias);
            });
        };
        comp::LuisaCompiledArtifact computeArtifact{};
        std::string compileErr;
        if (!Require(comp::CompileLuisaComputeKernel<CaptureProbeComputeSig>(
                         luisaRuntime->TargetConfig(), probeKernel, computeArtifact, compileErr),
                     "compile DXIL compute kernel for GBV validation")) {
            std::cerr << "  compile error: " << compileErr << '\n';
            return false;
        }
        auto computeObj = luciora::LuisaProgramObject::Create(
            *luisaRuntime, "test.capture_probe.compute", std::move(computeArtifact));
        if (!Require(computeObj != nullptr && computeObj->Compute() != nullptr,
                     "create D3D12 ComputePipelineState for GBV validation")) {
            return false;
        }
        const luciora::LuisaComputeProgram<CaptureProbeComputeSig> computeProgram{computeObj.get()};

        // Reference HostUpload buffer distinguishes discrete GPUs from UMA where HostUpload is DeviceLocal.
        auto refHost = radray::GpuBuffer::Create(
                           device,
                           {.Size = 4096u, .Usage = radray::gpu::BufferUse::CopySource, .Memory = GpuBufferMemory::HostUpload})
                           .Release();
        if (!Require(refHost != nullptr, "create reference HostUpload buffer")) return false;
        const bool discreteGpu = !refHost->GetMemoryProperties().IsDeviceLocal;
        const bool hwDeviceUpload = device.GetCapabilities().Memory.HostVisibleDeviceLocalBytes != 0u;

        constexpr uint64_t kRbBytes = 16u * sizeof(uint32_t);
        auto executeFrame = [&](radray::FrameScheduler& scheduler,
                                CaptureProbeFramePipeline::FrameState& st,
                                radray::gpu::Buffer& computeRb,
                                radray::gpu::Buffer& streamRb,
                                radray::gpu::Buffer& indirectRb,
                                uint32_t frameIdx,
                                bool expectDisabled,
                                const char* label) -> bool {
            st.Params = {16u, 1u, 0x5A3C0000u | (frameIdx << 8u), 0x17u + frameIdx};
            for (uint32_t i = 0u; i < 16u; ++i) {
                st.CbPattern[i] = 0xA5000000u | (frameIdx << 8u) | i;
                st.ComputeSrcPattern[i] = 0x3C910000u | (frameIdx << 8u) | i;
                st.StreamPattern[i] = 0x13570000u | (frameIdx << 8u) | i;
                st.IndirectPattern[i] = 0x24680000u | (frameIdx << 8u) | i;
            }
            scheduler.BeginFrame();
            const auto run = scheduler.RunFrame();
            scheduler.WaitIdle();
            if (!Require(run != radray::FrameRunResult::DeviceLost &&
                             st.ComputePrepared && st.ComputeDispatched && st.CopyPrepared,
                         "RDG frame with compute dispatch and dynamic buffers executes without device loss")) {
                std::cerr << "  mode=" << label << " frame=" << frameIdx << '\n';
                return false;
            }
            ++computeDispatches;

            if (!ValidateUploadResidency("FrameConstantBuffer dynamic residency",
                                         st.CbMemType, st.CbMem, expectDisabled, discreteGpu, hwDeviceUpload,
                                         observedDeviceUploadDynamic) ||
                !ValidateUploadResidency("ComputeSrc dynamic residency",
                                         st.ComputeSrcMemType, st.ComputeSrcMem, expectDisabled, discreteGpu, hwDeviceUpload,
                                         observedDeviceUploadDynamic) ||
                !ValidateUploadResidency("StreamResidency dynamic residency",
                                         st.StreamMemType, st.StreamMem, expectDisabled, discreteGpu, hwDeviceUpload,
                                         observedDeviceUploadDynamic) ||
                !ValidateUploadResidency("Indirect dynamic residency",
                                         st.IndirectMemType, st.IndirectMem, expectDisabled, discreteGpu, hwDeviceUpload,
                                         observedDeviceUploadDynamic)) {
                std::cerr << "  mode=" << label << " frame=" << frameIdx << '\n';
                return false;
            }

            const auto* cMapped = static_cast<const uint32_t*>(computeRb.GetMappedData().Get());
            const auto* sMapped = static_cast<const uint32_t*>(streamRb.GetMappedData().Get());
            const auto* iMapped = static_cast<const uint32_t*>(indirectRb.GetMappedData().Get());
            if (!Require(cMapped != nullptr && sMapped != nullptr && iMapped != nullptr &&
                             std::memcmp(sMapped, st.StreamPattern.data(), kRbBytes) == 0 &&
                             std::memcmp(iMapped, st.IndirectPattern.data(), kRbBytes) == 0,
                         "GPU readback matches dynamic buffer upload payloads")) {
                return false;
            }
            for (uint32_t i = 0u; i < 16u; ++i) {
                const uint32_t expected = (st.ComputeSrcPattern[i] ^ st.Params.Mode) + st.Params.Bias;
                if (!Require(cMapped[i] == expected, "GBV compute shader readback matches expected output")) {
                    std::cerr << "  mode=" << label << " frame=" << frameIdx << " idx=" << i
                              << " got=" << cMapped[i] << " expected=" << expected << '\n';
                    return false;
                }
            }
            return true;
        };

        auto runMode = [&](bool forceDisable, const char* label) -> bool {
            if (forceDisable) {
                envGuard.Set("1");
            } else {
                envGuard.Unset();
            }
            const bool expectDisabled = forceDisable || (ProbeGraphicsCaptureLayer() != GpuUploadDisableReason::None);

            BufferPool pool;
            if (!Require(pool.Prewarm(device), "BufferPool::Prewarm succeeds under D3D12 validation")) return false;

            const auto uniformBuf = BufferPool::Allocate(
                device,
                LUCIORA_GPU_BUFFER_FENCE_ROTATED | LUCIORA_GPU_BUFFER_MAP_WRITE | LUCIORA_GPU_BUFFER_UNIFORM,
                4096u);
            const auto vertexBuf = BufferPool::Allocate(
                device,
                LUCIORA_GPU_BUFFER_FENCE_ROTATED | LUCIORA_GPU_BUFFER_MAP_WRITE | LUCIORA_GPU_BUFFER_VERTEX,
                4096u);
            const auto copyBuf = BufferPool::Allocate(
                device,
                LUCIORA_GPU_BUFFER_FENCE_ROTATED | LUCIORA_GPU_BUFFER_MAP_WRITE | LUCIORA_GPU_BUFFER_COPY_SRC,
                4096u);
            if (!Require(uniformBuf && uniformBuf->Gpu && uniformBuf->Mapped &&
                             vertexBuf && vertexBuf->Gpu && vertexBuf->Mapped &&
                             copyBuf && copyBuf->Gpu && copyBuf->Mapped,
                         "BufferPool::Allocate produces mapped GPU buffers")) {
                return false;
            }

            const auto expectedMem = expectDisabled ? GpuBufferMemory::HostUpload : GpuBufferMemory::DeviceUploadWithFallback;
            if (!Require(uniformBuf->Gpu->GetDesc().Memory == expectedMem &&
                             vertexBuf->Gpu->GetDesc().Memory == expectedMem &&
                             copyBuf->Gpu->GetDesc().Memory == GpuBufferMemory::HostUpload &&
                             copyBuf->Gpu->GetBuffer()->GetDesc().Memory == radray::gpu::MemoryType::HostUpload,
                         "BufferPool::Allocate selects expected GpuBufferMemory policy")) {
                std::cerr << "  mode=" << label << '\n';
                return false;
            }

            bool unusedCopyDeviceUpload = false;
            if (!ValidateUploadResidency("BufferPool uniform residency",
                                         uniformBuf->Gpu->GetBuffer()->GetDesc().Memory,
                                         uniformBuf->Gpu->GetMemoryProperties(),
                                         expectDisabled, discreteGpu, hwDeviceUpload, observedDeviceUploadPool) ||
                !ValidateUploadResidency("BufferPool vertex residency",
                                         vertexBuf->Gpu->GetBuffer()->GetDesc().Memory,
                                         vertexBuf->Gpu->GetMemoryProperties(),
                                         expectDisabled, discreteGpu, hwDeviceUpload, observedDeviceUploadPool) ||
                !ValidateUploadResidency("BufferPool CopySource staging residency",
                                         copyBuf->Gpu->GetBuffer()->GetDesc().Memory,
                                         copyBuf->Gpu->GetMemoryProperties(),
                                         true, discreteGpu, hwDeviceUpload, unusedCopyDeviceUpload)) {
                std::cerr << "  mode=" << label << '\n';
                return false;
            }

            auto pipe = radray::make_unique<CaptureProbeFramePipeline>(*deviceCtx);
            auto* pipePtr = pipe.get();
            auto scheduler = radray::FrameScheduler::Create(*deviceCtx, std::move(pipe), 1u).Release();
            if (!Require(scheduler != nullptr, "create FrameScheduler for capture probe test")) return false;

            auto computeDst = device
                                  .CreateBuffer({.Size = kRbBytes,
                                                 .Memory = radray::gpu::MemoryType::DeviceLocal,
                                                 .Usage = radray::gpu::BufferUse::UnorderedAccess | radray::gpu::BufferUse::CopySource})
                                  .Release();
            auto computeRb = device
                                 .CreateBuffer({.Size = kRbBytes,
                                                .Memory = radray::gpu::MemoryType::HostReadBack,
                                                .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead})
                                 .Release();
            auto streamRb = device
                                .CreateBuffer({.Size = kRbBytes,
                                               .Memory = radray::gpu::MemoryType::HostReadBack,
                                               .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead})
                                .Release();
            auto indirectRb = device
                                  .CreateBuffer({.Size = kRbBytes,
                                                 .Memory = radray::gpu::MemoryType::HostReadBack,
                                                 .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead})
                                  .Release();
            if (!Require(computeDst != nullptr && computeRb != nullptr &&
                             streamRb != nullptr && indirectRb != nullptr,
                         "create compute output and readback buffers")) {
                return false;
            }

            CaptureProbeFramePipeline::FrameState st{};
            st.ComputeProgram = computeProgram;
            st.ComputeDstBuffer = computeDst.get();
            st.ComputeReadback = computeRb.get();
            st.StreamReadback = streamRb.get();
            st.IndirectReadback = indirectRb.get();
            pipePtr->Active = &st;

            for (uint32_t frameIdx = 0u; frameIdx < 2u; ++frameIdx) {
                if (!executeFrame(*scheduler, st, *computeRb, *streamRb, *indirectRb, frameIdx, expectDisabled, label)) {
                    pipePtr->Active = nullptr;
                    return false;
                }
            }

            pipePtr->Active = nullptr;
            scheduler->WaitIdle();
            return true;
        };

        auto runRuntimeTransition = [&]() -> bool {
            if (ProbeGraphicsCaptureLayer() != GpuUploadDisableReason::None) {
                return true;
            }

            // 1. Single Renderer + ModularFramePipeline + BufferPool lifetime: enabled -> disabled without manual refresh.
            envGuard.Unset();
            radray::unique_ptr<luciora::Renderer> renderer;
            if (!Require(luciora::Renderer::Create(*deviceCtx, caps, "", 0u, renderer) && renderer != nullptr,
                         "Renderer::Create succeeds for enabled->disabled transition test")) {
                return false;
            }
            luciora_gpu_extraction_profile profile{};
            if (!Require(renderer->LockWorldRenderer("luciora:vanilla", profile),
                         "Renderer::LockWorldRenderer(luciora:vanilla) succeeds")) {
                return false;
            }
            if (!Require(!IsGpuUploadHeapDisabled(), "Renderer starts with GPU upload enabled")) return false;

            auto uploadTarget = radray::GpuBuffer::Create(
                                    device,
                                    {.Size = 64u,
                                     .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::Resource,
                                     .Memory = GpuBufferMemory::DeviceLocal})
                                    .Release();
            if (!Require(uploadTarget != nullptr, "create upload target buffer for Renderer transition test")) return false;

            const auto submitUploadFrame = [&](uint64_t seq) -> bool {
                luciora::BatchEnvelope envelope{};
                envelope.Batch.struct_size = sizeof(envelope.Batch);
                envelope.Sequence = seq;
                radray::vector<radray::byte> payload(64u, radray::byte{static_cast<uint8_t>(seq & 0xFFu)});
                envelope.Resources.BufferUploads.push_back({uploadTarget, std::move(payload), 0u});
                luciora::FrameExecution execution{};
                const bool ok = renderer->SubmitFrame(
                    nullptr, envelope, execution, [] { return true; }, [] {});
                renderer->Finish();
                return ok;
            };

            if (!Require(submitUploadFrame(1u) && !IsGpuUploadHeapDisabled(),
                         "Renderer frame 1 runs with GPU upload enabled")) {
                return false;
            }

            constexpr uint32_t kUniformUsage =
                LUCIORA_GPU_BUFFER_FENCE_ROTATED | LUCIORA_GPU_BUFFER_MAP_WRITE | LUCIORA_GPU_BUFFER_UNIFORM;
            constexpr uint32_t kVertexUsage =
                LUCIORA_GPU_BUFFER_FENCE_ROTATED | LUCIORA_GPU_BUFFER_MAP_WRITE | LUCIORA_GPU_BUFFER_VERTEX;
            constexpr uint32_t kCopyUsage =
                LUCIORA_GPU_BUFFER_FENCE_ROTATED | LUCIORA_GPU_BUFFER_MAP_WRITE | LUCIORA_GPU_BUFFER_COPY_SRC;

            // Populate renderer's BufferPool with enabled-mode DeviceUploadWithFallback entries covering
            // completed, future-fence, in-flight refcounted, and live-across-transition cases.
            auto completedUniform = BufferPool::Allocate(device, kUniformUsage, 4096u);
            auto futureUniform = BufferPool::Allocate(device, kUniformUsage, 4096u);
            auto inFlightVertex = BufferPool::Allocate(device, kVertexUsage, 4096u);
            auto liveDeviceUniform = BufferPool::Allocate(device, kUniformUsage, 4096u);
            if (!Require(completedUniform && futureUniform && inFlightVertex && liveDeviceUniform &&
                             completedUniform->Gpu->GetDesc().Memory == GpuBufferMemory::DeviceUploadWithFallback &&
                             futureUniform->Gpu->GetDesc().Memory == GpuBufferMemory::DeviceUploadWithFallback &&
                             inFlightVertex->Gpu->GetDesc().Memory == GpuBufferMemory::DeviceUploadWithFallback &&
                             liveDeviceUniform->Gpu->GetDesc().Memory == GpuBufferMemory::DeviceUploadWithFallback,
                         "allocate enabled-mode BufferPool entries before transition")) {
                return false;
            }
            auto inFlightOwner = inFlightVertex->Gpu;
            renderer->Buffers().Retire(std::move(completedUniform), 1u);
            renderer->Buffers().Retire(std::move(futureUniform), 5u);
            renderer->Buffers().Retire(std::move(inFlightVertex), 2u);

            // Simulate late-loaded capture layer / runtime disable without manually refreshing the cache.
            envGuard.SetWithoutRefresh("1");
            if (!Require(CachedGpuUploadDisableReason() == GpuUploadDisableReason::None,
                         "cache remains None prior to Renderer frame 2 boundary")) {
                return false;
            }
            if (!Require(submitUploadFrame(2u) &&
                             CachedGpuUploadDisableReason() == GpuUploadDisableReason::EnvOverride &&
                             IsGpuUploadHeapDisabled(),
                         "Renderer frame 2 ModularFramePipeline::SetupGraph detects runtime disable")) {
                return false;
            }

            // Prewarmed 512 KiB UNIFORM DeviceUpload entry must not be reused; prewarmed COPY_SRC HostUpload remains reusable.
            if (!Require(renderer->Buffers().Take(kUniformUsage, 512u << 10, 3u) == nullptr,
                         "BufferPool::Take refuses and evicts prewarmed DeviceUpload uniform entry after disable")) {
                return false;
            }
            auto prewarmedCopy = renderer->Buffers().Take(kCopyUsage, 512u << 10, 3u);
            if (!Require(prewarmedCopy != nullptr &&
                             prewarmedCopy->Gpu->GetDesc().Memory == GpuBufferMemory::HostUpload &&
                             prewarmedCopy->Gpu->GetBuffer()->GetDesc().Memory == radray::gpu::MemoryType::HostUpload,
                         "BufferPool::Take keeps reusing HostUpload CopySource entry after disable")) {
                return false;
            }

            // Completed DeviceUpload entry (seq 1 <= 3) is evicted; future-fence (seq 5 > 3) and refcounted (UseCount 2) stay alive.
            if (!Require(renderer->Buffers().Take(kUniformUsage, 4096u, 3u) == nullptr,
                         "BufferPool::Take rejects DeviceUpload 4 KiB uniform entries at completed=3")) {
                return false;
            }
            if (!Require(renderer->Buffers().Take(kVertexUsage, 4096u, 3u) == nullptr &&
                             inFlightOwner->UseCount() == 2,
                         "BufferPool::Take preserves in-flight refcounted pooled entry without premature drop")) {
                return false;
            }
            inFlightOwner.Reset();
            if (!Require(renderer->Buffers().Take(kUniformUsage, 4096u, 5u) == nullptr &&
                             renderer->Buffers().Take(kVertexUsage, 4096u, 5u) == nullptr,
                         "BufferPool::Take evicts remaining DeviceUpload entries once fence completes and UseCount==1")) {
                return false;
            }

            // Retiring a previously-live DeviceUpload entry while disabled must not re-pool it.
            renderer->Buffers().Retire(std::move(liveDeviceUniform), 6u);
            if (!Require(renderer->Buffers().Take(kUniformUsage, 4096u, 6u) == nullptr,
                         "BufferPool::Retire does not re-pool DeviceUpload entry while disabled")) {
                return false;
            }

            // Fresh allocation after transition lands in HostUpload and pools/reuses cleanly.
            auto freshHost = BufferPool::Allocate(device, kUniformUsage, 4096u);
            if (!Require(freshHost != nullptr &&
                             freshHost->Gpu->GetDesc().Memory == GpuBufferMemory::HostUpload &&
                             freshHost->Gpu->GetBuffer()->GetDesc().Memory == radray::gpu::MemoryType::HostUpload,
                         "BufferPool::Allocate produces HostUpload after transition")) {
                return false;
            }
            auto* expectedRawBuf = freshHost->Gpu->GetBuffer();
            renderer->Buffers().Retire(std::move(freshHost), 7u);
            auto reusedHost = renderer->Buffers().Take(kUniformUsage, 4096u, 7u);
            if (!Require(reusedHost != nullptr && reusedHost->Gpu->GetBuffer() == expectedRawBuf,
                         "BufferPool reuses HostUpload entry cleanly while disabled")) {
                return false;
            }
            renderer->Finish();
            renderer.reset();

            // 2. Direct BufferPool::Take, BufferPool::Allocate, and BufferPool::Advance stale-None refresh checks.
            envGuard.Unset();
            BufferPool directPool;
            if (!Require(directPool.Prewarm(device) && !IsGpuUploadHeapDisabled(),
                         "direct BufferPool::Prewarm starts enabled")) {
                return false;
            }
            envGuard.SetWithoutRefresh("1");
            if (!Require(directPool.Take(kUniformUsage, 512u << 10, 0u) == nullptr && IsGpuUploadHeapDisabled(),
                         "BufferPool::Take independently refreshes stale None cache and refuses DeviceUpload entry")) {
                return false;
            }

            envGuard.Unset();
            envGuard.SetWithoutRefresh("1");
            auto directAlloc = BufferPool::Allocate(device, kUniformUsage, 4096u);
            if (!Require(directAlloc != nullptr && IsGpuUploadHeapDisabled() &&
                             directAlloc->Gpu->GetDesc().Memory == GpuBufferMemory::HostUpload &&
                             directAlloc->Gpu->GetBuffer()->GetDesc().Memory == radray::gpu::MemoryType::HostUpload,
                         "BufferPool::Allocate independently refreshes stale None cache and allocates HostUpload")) {
                return false;
            }

            envGuard.Unset();
            envGuard.SetWithoutRefresh("1");
            directPool.Advance(1u);
            if (!Require(IsGpuUploadHeapDisabled(),
                         "BufferPool::Advance independently refreshes stale None cache")) {
                return false;
            }

            // 3. Single FrameScheduler / DynamicBufferArena lifetime: enabled frame 0 -> disabled frame 1 under GBV.
            envGuard.Unset();
            auto pipe = radray::make_unique<CaptureProbeFramePipeline>(*deviceCtx);
            auto* pipePtr = pipe.get();
            auto scheduler = radray::FrameScheduler::Create(*deviceCtx, std::move(pipe), 1u).Release();
            if (!Require(scheduler != nullptr, "create FrameScheduler for runtime transition test")) return false;

            auto computeDst = device
                                  .CreateBuffer({.Size = kRbBytes,
                                                 .Memory = radray::gpu::MemoryType::DeviceLocal,
                                                 .Usage = radray::gpu::BufferUse::UnorderedAccess | radray::gpu::BufferUse::CopySource})
                                  .Release();
            auto computeRb = device
                                 .CreateBuffer({.Size = kRbBytes,
                                                .Memory = radray::gpu::MemoryType::HostReadBack,
                                                .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead})
                                 .Release();
            auto streamRb = device
                                .CreateBuffer({.Size = kRbBytes,
                                               .Memory = radray::gpu::MemoryType::HostReadBack,
                                               .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead})
                                .Release();
            auto indirectRb = device
                                  .CreateBuffer({.Size = kRbBytes,
                                                 .Memory = radray::gpu::MemoryType::HostReadBack,
                                                 .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead})
                                  .Release();
            if (!Require(computeDst != nullptr && computeRb != nullptr &&
                             streamRb != nullptr && indirectRb != nullptr,
                         "create buffers for FrameScheduler transition test")) {
                return false;
            }

            CaptureProbeFramePipeline::FrameState st{};
            st.ComputeProgram = computeProgram;
            st.ComputeDstBuffer = computeDst.get();
            st.ComputeReadback = computeRb.get();
            st.StreamReadback = streamRb.get();
            st.IndirectReadback = indirectRb.get();
            pipePtr->Active = &st;

            if (!executeFrame(*scheduler, st, *computeRb, *streamRb, *indirectRb, 0u, false, "transition-before")) {
                pipePtr->Active = nullptr;
                return false;
            }
            envGuard.SetWithoutRefresh("1");
            if (!Require(CachedGpuUploadDisableReason() == GpuUploadDisableReason::None,
                         "cache stays None prior to FrameScheduler transition frame")) {
                pipePtr->Active = nullptr;
                return false;
            }
            if (!executeFrame(*scheduler, st, *computeRb, *streamRb, *indirectRb, 1u, true, "transition-after")) {
                pipePtr->Active = nullptr;
                return false;
            }
            if (!Require(IsGpuUploadHeapDisabled(),
                         "FrameScheduler transition frame updated cached disable policy")) {
                pipePtr->Active = nullptr;
                return false;
            }

            pipePtr->Active = nullptr;
            scheduler->WaitIdle();
            return true;
        };

        if (!runMode(false, "normal")) return false;
        if (!runMode(true, "LUCIORA_DISABLE_GPU_UPLOAD=1")) return false;
        if (!runRuntimeTransition()) return false;
        observedDiscrete = discreteGpu;
        observedHwDeviceUpload = hwDeviceUpload;
    }

    std::cout << "gpu.luisa_rhi: D3D12 live validation passed (gbv=" << (gbvEnabled ? 1 : 0)
              << ", discrete=" << (observedDiscrete ? 1 : 0)
              << ", hwDeviceUpload=" << (observedHwDeviceUpload ? 1 : 0)
              << ", observedDeviceUploadPool=" << (observedDeviceUploadPool ? 1 : 0)
              << ", observedDeviceUploadDynamic=" << (observedDeviceUploadDynamic ? 1 : 0)
              << ", computeDispatches=" << computeDispatches
              << ", errors=" << audit.Errors
              << ", criticals=" << audit.Criticals
              << ", unexpectedWarnings=" << audit.UnexpectedWarnings << ")\n";

    if (!Require(audit.Errors == 0u && audit.Criticals == 0u && audit.UnexpectedWarnings == 0u,
                 "zero D3D12 Debug/GBV errors, criticals, or unexpected warnings")) {
        std::cerr << "  first validation issue: " << audit.FirstIssue << '\n';
        return false;
    }
    return true;
}
#endif

}  // namespace

int RunLuisaRhiTests() {
    comp::SetLuisaLogLevel(comp::LuisaLogLevel::Warn);
    if (!TestCaptureProbeEnvAndPolicySelection()) return 1;
#if defined(LUCIORA_PLATFORM_WINDOWS)
    if (!TestGpuUploadFallbackLiveD3D12Validation()) return 1;
#endif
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
