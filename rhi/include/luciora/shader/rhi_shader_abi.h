#pragma once
#include <luciora/shader/xir_rhi_compiler.h>
#include <array>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace luisa::compute {
class Function;
namespace xir {
class Argument;
class FunctionDefinition;
class Module;
}  // namespace xir
}  // namespace luisa::compute

namespace luciora::compiler {

constexpr uint32_t Position = 100, VertexIndex = 101, FragCoord = 102, InstanceIndex = 103, FrontFacing = 104;

enum class Interpolation {
    Linear,
    LinearNoperspective,
    Constant
};

enum class RhiStageKind {
    Vertex,
    Pixel,
    Compute
};

enum class RhiDepthMode {
    None,
    Any,
    GreaterEqual,
    LessEqual
};

struct BindingKey {
    uint32_t Set{};
    uint32_t Slot{};
    friend auto operator<=>(const BindingKey&, const BindingKey&) = default;
};

struct Varying {
    uint32_t Location{}, Width{};
    Scalar Component{Scalar::Float};
    Interpolation Mode{Interpolation::Linear};
};

struct RhiProperty {
    Binding Desc{};
    uint32_t Index{};
    bool Used{};
    bool Read{};
    bool Written{};
    bool Atomic{};
    bool Volatile{};
    bool NonUniformIndexed{};
    bool TypedBufferLayoutValid{true};
    size_t TypedBaseAlignment{};
    size_t TypedByteOffset{};
    bool GloballyCoherent{};
    bool RequiresWordStorageLayout{};
};

struct RhiStageAbiPlan {
    RhiStageKind Kind{RhiStageKind::Vertex};
    bool PreciseMath{true};
    std::array<uint32_t, 3> BlockSize{1, 1, 1};
    std::vector<Varying> Inputs;
    std::vector<Varying> Outputs;
    std::vector<RhiProperty> Properties;
    std::map<const luisa::compute::xir::Argument*, uint32_t> ArgBindings;
    std::map<BindingKey, uint32_t> ExtBindings;
    std::map<uint32_t, uint32_t> InputMemberToLocation;
    std::map<uint32_t, uint32_t> OutputMemberToLocation;
    const luisa::compute::xir::Argument* StageInputArg{};
    bool NeedGlobalInvocation{};
    bool NeedLocalInvocation{};
    bool NeedWorkgroupId{};
    bool NeedSubgroupSize{};
    bool NeedSubgroupInvocation{};
    bool NeedFrontFace{};
    bool NeedBaseInstance{};
    bool NeedPrimitiveId{};
    bool NeedBarycentrics{};
    bool UsesDiscard{};
    bool UsesSharedMemory{};
    bool UsesSharedAtomics{};
    bool UsesBarrier{};
    bool UsesWaveOps{};
    bool UsesInt64Atomics{};
    bool UsesFloat64{};
    bool UsesFloat16{};
    bool UsesInt16{};
    bool UsesInt64{};
    bool UsesStorageImageReadWithoutFormat{};
    bool UsesStorageImageWriteWithoutFormat{};
    bool HasQuadOperations{};
    bool ProtectQuadOperations{};
    RhiDepthMode DepthMode{RhiDepthMode::None};
    bool AllPathsWriteDepth{};

    [[nodiscard]] constexpr bool IsPixel() const noexcept { return Kind == RhiStageKind::Pixel; }
    [[nodiscard]] constexpr bool IsCompute() const noexcept { return Kind == RhiStageKind::Compute; }
    [[nodiscard]] bool HasUavResources() const noexcept;
    [[nodiscard]] Reflection BuildReflection() const;
};

struct RhiRasterAbiPlan {
    RhiStageAbiPlan Vertex;
    RhiStageAbiPlan Pixel;
    std::vector<RhiProperty> MergedBindings;
};

struct RhiComputeAbiPlan {
    RhiStageAbiPlan Compute;
};

struct RhiDxilSignatureElement {
    uint32_t Location{};
    uint32_t Width{};
    Scalar Component{Scalar::Float};
    Interpolation Mode{Interpolation::Linear};
    bool IsOutput{};
    bool IsSystemValue{};
    uint32_t SemanticIndex{};
    std::string SemanticName;
};

struct RhiDxilRootParameter {
    uint32_t PropertyIndex{};
    uint32_t Set{};
    uint32_t Slot{};
    uint32_t Count{1};
    uint32_t Num32BitValues{};
    Resource Kind{};
    bool Writable{};
    bool IsRootConstants{};
};

struct RhiDxilBindingPlan {
    uint32_t ShaderModelMajor{6};
    uint32_t ShaderModelMinor{5};
    bool ResourcesMayAlias{};
    bool DisableMathRefactoring{};
    bool PreserveDenorms{};
    std::vector<RhiDxilRootParameter> RootParameters;
    std::vector<RhiDxilSignatureElement> Inputs;
    std::vector<RhiDxilSignatureElement> Outputs;
};

enum class RhiSpirvExecutionModel : uint32_t {
    Vertex = 0,
    Fragment = 4,
    GLCompute = 5
};

enum class RhiSpirvExecutionMode : uint32_t {
    OriginUpperLeft,
    LocalSize,
    DepthReplacing,
    DepthGreater,
    DepthLess
};

enum class RhiSpirvBuiltIn : uint32_t {
    Position,
    VertexIndex,
    InstanceIndex,
    FragCoord,
    FrontFacing,
    PrimitiveId,
    BaryCoordKHR,
    GlobalInvocationId,
    LocalInvocationId,
    WorkgroupId,
    SubgroupSize,
    SubgroupLocalInvocationId
};

struct RhiSpirvBufferLayoutPlan {
    uint32_t PropertyIndex{};
    bool TypedCompatible{true};
    size_t BaseAlignment{};
    size_t ByteOffset{};
    bool NonWritable{};
    bool Coherent{};
};

struct RhiSpirvOptimizerConfig {
    int Level{2};
    std::string Preset;
    bool ProtectQuadOperations{};
    bool EnableFastMath{};
};

struct RhiSpirvBindingPlan {
    RhiSpirvExecutionModel ExecutionModel{RhiSpirvExecutionModel::Vertex};
    std::vector<RhiSpirvExecutionMode> ExecutionModes;
    std::vector<RhiSpirvBuiltIn> BuiltIns;
    std::vector<RhiSpirvBufferLayoutPlan> BufferLayouts;
    RhiSpirvOptimizerConfig Optimizer;
};

RhiStageAbiPlan PlanRhiStageAbi(
    RhiStageKind kind,
    bool d3d,
    bool preciseMath,
    std::span<const Binding> reservedBindings,
    const luisa::compute::Function& astFunction,
    const luisa::compute::xir::Module& module);

RhiRasterAbiPlan PlanRhiRasterAbi(
    bool d3d,
    bool vsPreciseMath,
    bool psPreciseMath,
    std::span<const Binding> vsReserved,
    std::span<const Binding> psReserved,
    const luisa::compute::Function& vsAst,
    const luisa::compute::xir::Module& vsModule,
    const luisa::compute::Function& psAst,
    const luisa::compute::xir::Module& psModule);

RhiComputeAbiPlan PlanRhiComputeAbi(
    bool d3d,
    bool preciseMath,
    std::span<const Binding> reservedBindings,
    const luisa::compute::Function& astFunction,
    const luisa::compute::xir::Module& module);

RhiDxilBindingPlan BuildDxilBindingPlan(const RhiStageAbiPlan& stage);
RhiSpirvBindingPlan BuildSpirvBindingPlan(const RhiStageAbiPlan& stage);

}  // namespace luciora::compiler
