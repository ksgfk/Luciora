#include <luciora/shader/xir_spirv_emitter.h>
#include <luciora/shader/dsl_rhi_intrinsics.h>
#include <luisa/xir/constant.h>
#include <luisa/xir/instructions/alloca.h>
#include <luisa/xir/instructions/arithmetic.h>
#include <luisa/xir/instructions/atomic.h>
#include <luisa/xir/instructions/branch.h>
#include <luisa/xir/instructions/break.h>
#include <luisa/xir/instructions/call.h>
#include <luisa/xir/instructions/cast.h>
#include <luisa/xir/instructions/continue.h>
#include <luisa/xir/instructions/gep.h>
#include <luisa/xir/instructions/if.h>
#include <luisa/xir/instructions/load.h>
#include <luisa/xir/instructions/loop.h>
#include <luisa/xir/instructions/phi.h>
#include <luisa/xir/instructions/raster_discard.h>
#include <luisa/xir/instructions/resource.h>
#include <luisa/xir/instructions/return.h>
#include <luisa/xir/instructions/store.h>
#include <luisa/xir/instructions/switch.h>
#include <luisa/xir/instructions/thread_group.h>
#include <luisa/xir/passes/uniformity_analysis.h>
#include <luisa/xir/special_register.h>
#include <luisa/xir/undefined.h>
#include <luisa_codegen/spirv/spirv_codegen/aggregate_index.h>
#include <luisa_codegen/spirv/spirv_codegen/call_graph_validation.h>
#include <luisa_codegen/spirv/spirv_codegen/control_flow_optimization.h>
#include <luisa_codegen/spirv/spirv_codegen/control_flow_plan.h>
#include <luisa_codegen/spirv/spirv_codegen/instruction_layout.h>
#include <luisa_codegen/spirv/spirv_codegen/memory_access_plan.h>
#include <luisa_codegen/spirv/spirv_codegen/optimizer.h>
#include <luisa_codegen/xir/raster_stage.h>
#include <luisa_codegen/xir/read_only_projection.h>
#include <SPIRV/SpvBuilder.h>
#include <spirv/unified1/GLSL.std.450.h>
#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace luciora::compiler {
namespace {
namespace xir = lc::xir;
using Id = spv::Id;
using Vec = std::vector<Id>;
using O = spv::Op;
using D = spv::Decoration;
using Sc = spv::StorageClass;
using Args = std::vector<Id>;
using CFPlan = ::lc::spirv::ControlFlowPlan;
using CFOptPlan = ::lc::spirv::ControlFlowOptimizationPlan;

constexpr size_t kInvalidPhiNode = std::numeric_limits<size_t>::max();
constexpr float kTwoPi = 6.2831853071795864769f;

uint32_t FlatCount(const lc::Type* t) {
    if (t->is_scalar()) return 1u;
    if (t->is_vector()) return t->dimension();
    if (t->is_matrix()) return t->dimension() * t->dimension();
    if (t->is_array()) return t->dimension() * FlatCount(t->element());
    if (t->is_structure()) {
        uint32_t total = 0;
        for (const auto* m : t->members()) total += FlatCount(m);
        return total;
    }
    throw std::invalid_argument("Unsupported XIR value type in SPIR-V emitter");
}

void FlatScalars(const lc::Type* t, std::vector<const lc::Type*>& out) {
    if (t->is_scalar()) {
        out.push_back(t);
        return;
    }
    if (t->is_vector() || t->is_array()) {
        for (uint32_t i = 0; i < t->dimension(); ++i) FlatScalars(t->element(), out);
        return;
    }
    if (t->is_matrix()) {
        const auto* col = lc::Type::vector(lc::Type::of<float>(), t->dimension());
        for (uint32_t i = 0; i < t->dimension(); ++i) FlatScalars(col, out);
        return;
    }
    if (t->is_structure()) {
        for (const auto* m : t->members()) FlatScalars(m, out);
        return;
    }
    throw std::invalid_argument("Unsupported XIR scalar flattening type");
}

uint32_t FlatMemberOffset(const lc::Type* structType, size_t index) {
    uint32_t offset = 0;
    for (size_t i = 0; i < index; ++i) offset += FlatCount(structType->members()[i]);
    return offset;
}

bool InstructionMaySplitPhysicalBlock(const xir::Instruction* inst) {
    if (!inst) return false;
    switch (inst->derived_instruction_tag()) {
        case xir::DerivedInstructionTag::ATOMIC:
        case xir::DerivedInstructionTag::RESOURCE_READ:
        case xir::DerivedInstructionTag::RESOURCE_WRITE:
        case xir::DerivedInstructionTag::CALL:
        case xir::DerivedInstructionTag::THREAD_GROUP:
            return true;
        case xir::DerivedInstructionTag::ARITHMETIC: {
            const auto op = static_cast<const xir::ArithmeticInst*>(inst)->op();
            return op == xir::ArithmeticOp::CLZ || op == xir::ArithmeticOp::CTZ;
        }
        default:
            return false;
    }
}

bool LoopPrepareRequiresHeaderSplit(const xir::BasicBlock* block) {
    if (!block) return false;
    for (const auto* inst : block->instructions()) {
        if (inst->is_terminator() || inst->isa<xir::PhiInst>()) continue;
        if (InstructionMaySplitPhysicalBlock(inst)) return true;
    }
    return false;
}

size_t AlignmentGcd(size_t a, size_t b) {
    if (a == 0u) return b;
    if (b == 0u) return a;
    return std::gcd(a, b);
}

struct PtrInfo {
    enum class Kind {
        Local,
        Shared,
        CBuffer,
        StageInput
    };
    Kind Storage{};
    Id Base{};
    uint32_t ResourceIndex{};
    uint32_t StaticByteOffset{};
    Id DynamicByteOffset{};
    size_t ProvenAlignment{16u};
    uint32_t FlatIndex{};
    Id DynamicFlatIndex{};
    uint32_t InputMember{UINT32_MAX};
    uint32_t InputComponent{};
    const lc::Type* Pointee{};
};

struct DeferredPhiNodeIncoming {
    size_t Order{};
    size_t ChildNodeIndex{kInvalidPhiNode};
    const xir::Value* LogicalValue{};
    const xir::BasicBlock* LogicalPredecessor{};
    Vec ResolvedValues;
    Id ResolvedPredecessor{spv::NoResult};
    bool Resolved{};
};

struct DeferredPhiNode {
    spv::Block* Block{};
    std::vector<spv::Instruction*> Instructions;
    std::vector<DeferredPhiNodeIncoming> Incomings;
};

struct DeferredPhi {
    std::vector<DeferredPhiNode> Nodes;
    std::map<size_t, size_t> ForwardingNodeIndices;
    size_t ResultNodeIndex{};
    std::vector<const lc::Type*> Scalars;
};

struct DeferredPhiIncomingRef {
    const xir::PhiInst* Phi{};
    size_t NodeIndex{};
    size_t IncomingIndex{};
};

struct SpirvWriter {
    const RhiStageAbiPlan& Plan;
    const RhiSpirvBindingPlan SpirvPlan;
    const xir::Module& ModuleRef;
    xir::UniformityAnalysis Uniformity;
    spv::SpvBuildLogger Log;
    spv::Builder B{spv::Spv_1_5, 0, &Log};
    Id F = B.makeFloatType(32);
    Id U = B.makeUintType(32);
    Id I = B.makeIntType(32);
    Id Z = B.makeBoolType();
    Id V4 = B.makeVectorType(F, 4);
    Id Glsl = B.import("GLSL.std.450");

    std::vector<Id> Resources;
    std::vector<Id> ResourceTypes;
    std::map<uint32_t, Id> Inputs;
    std::map<uint32_t, Id> Outputs;
    std::map<const xir::AllocaInst*, Id> SharedVars;
    std::map<const xir::Function*, spv::Function*> OutlinedFunctions;
    std::map<const xir::Function*, std::vector<const lc::Type*>> OutlinedRetScalars;

    Id GlobalInvocation{};
    Id LocalInvocation{};
    Id WorkgroupId{};
    Id SubgroupSizeVar{};
    Id SubgroupLocalIdVar{};
    Id FrontFaceVar{};
    Id BaseInstanceVar{};
    Id PrimitiveIdVar{};
    Id BaryCoordVar{};
    Id FragDepthVar{};
    Id HelperInvocationVar{};
    bool PreciseMath{};

    // Per-function state.
    const xir::FunctionDefinition* CurrentFn{};
    spv::Function* CurrentSpvFn{};
    Id DiscardedFlag{};
    std::set<const xir::Function*> DiscardHelpers;
    const xir::BasicBlock* CurrentBlock{};
    const xir::BasicBlock* PreemittedLoopMergePrepare{};
    std::unique_ptr<CFPlan> FlowPlan;
    std::unique_ptr<CFOptPlan> FlowOpt;
    std::map<const xir::BasicBlock*, spv::Block*> BlockEntry;
    std::map<const xir::BasicBlock*, spv::Block*> BlockTail;
    std::vector<spv::Block*> SyntheticBlocks;
    std::set<const xir::BasicBlock*> EmittedBlocks;
    std::map<const xir::PhiInst*, DeferredPhi> DeferredPhis;
    std::map<const xir::BasicBlock*, std::vector<DeferredPhiIncomingRef>> PhiRefsByPred;
    std::map<const xir::Value*, Vec> Values;
    std::map<const xir::Value*, PtrInfo> Pointers;

    SpirvWriter(const RhiStageAbiPlan& plan, const xir::Module& module)
        : Plan(plan),
          SpirvPlan(BuildSpirvBindingPlan(plan)),
          ModuleRef(module),
          PreciseMath(plan.PreciseMath && !plan.IsPixel() && !plan.IsCompute()) {
        Uniformity.analyze_module(&module);
    }

    Id AddU(Id a, Id b) { return a ? (b ? B.createBinOp(O::OpIAdd, U, a, b) : a) : b; }
    Id ScalarType(Scalar s);
    Id ScalarType(const lc::Type* t);
    Id CompositeType(const lc::Type* t);
    Id PackComposite(const lc::Type* t, const Vec& flat, size_t& cursor);
    void UnpackComposite(const lc::Type* t, Id composite, Vec& out);
    Id ToWord(Id value, const lc::Type* t);
    Id FromWord(Id word, const lc::Type* t);
    Id ToUint32(const xir::Value* v);
    Id ReadCBufferWord(uint32_t resourceIndex, Id byteOffset, size_t byteAlign);
    Vec LoadCBuffer(uint32_t resourceIndex, uint32_t staticByteOffset, Id dynamicByteOffset, size_t byteAlign, const lc::Type* type);
    Vec Constant(const lc::Type* type, const void* raw);
    Vec Special(const xir::SpecialRegister& reg);
    Vec Get(const xir::Value* v);
    Id GetScalar(const xir::Value* v, size_t lane = 0);
    PtrInfo DerivePointer(const PtrInfo& base, const lc::Type* baseType, const xir::Value* const* indices, size_t indexCount);
    Vec LoadPointer(const PtrInfo& ptr);
    void StorePointer(const PtrInfo& ptr, const Vec& value);
    Vec Cast(const xir::CastInst& inst);
    Vec Arithmetic(const xir::ArithmeticInst& inst);
    Vec ResourceRead(const xir::ResourceReadInst& inst);
    void ResourceWrite(const xir::ResourceWriteInst& inst);
    Vec ResourceQuery(const xir::ResourceQueryInst& inst);
    Vec Atomic(const xir::AtomicInst& inst);
    Vec ThreadGroup(const xir::ThreadGroupInst& inst);
    Vec Call(const xir::CallInst& inst);
    Id ResolveResource(const xir::Value* val, uint32_t& outIndex);
    Id EmitIsHelperInvocation();
    spv::Block* BeginRasterWrite();
    void EndRasterWrite(spv::Block* merge);
    void DeclareInterface(spv::Instruction* entry, const std::vector<const xir::Function*>& postOrder);
    void DeclareOutlinedFunction(const xir::CallableFunction* callable, size_t ordinal);
    spv::Block* PhysicalBlock(const CFPlan::Target& target) const;
    spv::Block* CreateBlock(spv::Function* fn);
    void PredeclarePhis(const xir::FunctionDefinition* def);
    void ResolvePhiIncomings(const xir::BasicBlock* pred);
    void FinalizePhis();
    void EmitLoopMerge(const CFPlan::LoopRegion& region);
    void EmitInstruction(const xir::Instruction* inst);
    void EmitFunctionBody(const xir::FunctionDefinition* def, spv::Function* spvFn, bool isEntry);
};

Id SpirvWriter::ScalarType(Scalar s) {
    if (s == Scalar::Boolean) return Z;
    if (s == Scalar::Float) return F;
    if (s == Scalar::Signed) return I;
    return U;
}

Id SpirvWriter::ScalarType(const lc::Type* t) {
    if (t->is_bool()) return Z;
    if (t->is_int32()) return I;
    if (t->is_uint32()) return U;
    if (t->is_float32()) return F;
    throw std::invalid_argument("Unsupported XIR scalar type in SPIR-V emitter");
}

Id SpirvWriter::CompositeType(const lc::Type* t) {
    if (t->is_scalar()) return ScalarType(t);
    if (t->is_vector()) return B.makeVectorType(ScalarType(t->element()), int(t->dimension()));
    if (t->is_matrix()) {
        return B.makeMatrixType(F, int(t->dimension()), int(t->dimension()));
    }
    if (t->is_array()) return B.makeArrayType(CompositeType(t->element()), B.makeUintConstant(t->dimension()), 0);
    if (t->is_structure()) {
        const auto layout = ::lc::spirv::plan_spirv_variadic_instruction("OpTypeStruct", 2u, t->members().size());
        if (!layout.succeeded()) throw std::invalid_argument(std::string(layout.diagnostic.data(), layout.diagnostic.size()));
        std::vector<Id> members;
        members.reserve(t->members().size());
        for (const auto* m : t->members()) members.push_back(CompositeType(m));
        return B.makeStructType(members, {}, nullptr);
    }
    throw std::invalid_argument("Unsupported composite type in SPIR-V emitter");
}

Id SpirvWriter::PackComposite(const lc::Type* t, const Vec& flat, size_t& cursor) {
    if (t->is_scalar()) return flat.at(cursor++);
    const Id ty = CompositeType(t);
    Args parts;
    if (t->is_vector() || t->is_array()) {
        parts.reserve(t->dimension());
        for (uint32_t i = 0; i < t->dimension(); ++i) parts.push_back(PackComposite(t->element(), flat, cursor));
    } else if (t->is_matrix()) {
        const auto* col = lc::Type::vector(lc::Type::of<float>(), t->dimension());
        parts.reserve(t->dimension());
        for (uint32_t c = 0; c < t->dimension(); ++c) parts.push_back(PackComposite(col, flat, cursor));
    } else if (t->is_structure()) {
        parts.reserve(t->members().size());
        for (const auto* m : t->members()) parts.push_back(PackComposite(m, flat, cursor));
    } else {
        throw std::invalid_argument("Cannot pack unsupported SPIR-V composite type");
    }
    const auto layout = ::lc::spirv::plan_spirv_variadic_instruction("OpCompositeConstruct", 3u, parts.size());
    if (!layout.succeeded()) throw std::invalid_argument(std::string(layout.diagnostic.data(), layout.diagnostic.size()));
    return B.createCompositeConstruct(ty, parts);
}

void SpirvWriter::UnpackComposite(const lc::Type* t, Id value, Vec& out) {
    if (t->is_scalar()) {
        out.push_back(value);
        return;
    }
    if (t->is_vector() || t->is_array()) {
        const Id elemTy = CompositeType(t->element());
        for (uint32_t i = 0; i < t->dimension(); ++i) {
            UnpackComposite(t->element(), B.createCompositeExtract(value, elemTy, i), out);
        }
        return;
    }
    if (t->is_matrix()) {
        const auto* col = lc::Type::vector(lc::Type::of<float>(), t->dimension());
        const Id colTy = CompositeType(col);
        for (uint32_t c = 0; c < t->dimension(); ++c) {
            UnpackComposite(col, B.createCompositeExtract(value, colTy, c), out);
        }
        return;
    }
    if (t->is_structure()) {
        for (uint32_t i = 0; i < t->members().size(); ++i) {
            const Id mTy = CompositeType(t->members()[i]);
            UnpackComposite(t->members()[i], B.createCompositeExtract(value, mTy, i), out);
        }
        return;
    }
    throw std::invalid_argument("Cannot unpack unsupported SPIR-V composite type");
}

Id SpirvWriter::ToWord(Id value, const lc::Type* t) {
    if (t->is_bool()) return B.createTriOp(O::OpSelect, U, value, B.makeUintConstant(1u), B.makeUintConstant(0u));
    if (t->is_uint32()) return value;
    return B.createUnaryOp(O::OpBitcast, U, value);
}

Id SpirvWriter::FromWord(Id word, const lc::Type* t) {
    if (t->is_bool()) return B.createBinOp(O::OpINotEqual, Z, word, B.makeUintConstant(0u));
    if (t->is_uint32()) return word;
    return B.createUnaryOp(O::OpBitcast, ScalarType(t), word);
}

Id SpirvWriter::ToUint32(const xir::Value* v) {
    Id id = GetScalar(v);
    if (v->type()->is_int32()) return B.createUnaryOp(O::OpBitcast, U, id);
    return id;
}

Id SpirvWriter::ReadCBufferWord(uint32_t resourceIndex, Id byteOffset, size_t byteAlign) {
    const auto& b = Plan.Properties[resourceIndex].Desc;
    const Sc sc = b.Kind == Resource::Push ? Sc::PushConstant : Sc::Uniform;
    const Id reg = B.createBinOp(O::OpShiftRightLogical, U, byteOffset, B.makeUintConstant(4u));
    const Id lane = B.createBinOp(O::OpBitwiseAnd, U, B.createBinOp(O::OpShiftRightLogical, U, byteOffset, B.makeUintConstant(2u)), B.makeUintConstant(3u));
    const Id ptr = B.createOp(O::OpAccessChain, B.makePointer(sc, U), Args{Resources[resourceIndex], B.makeIntConstant(0), reg, lane});
    const auto access = ::lc::spirv::plan_spirv_aligned_word_access(spv::MemoryAccessMask::MaskNone, byteAlign, 4u);
    return B.createLoad(ptr, spv::NoPrecision, access.mask, spv::Scope::Max, access.literal);
}

Vec SpirvWriter::LoadCBuffer(uint32_t resourceIndex, uint32_t staticByteOffset, Id dynamicByteOffset, size_t byteAlign, const lc::Type* type) {
    if (type->is_scalar()) {
        const auto& b = Plan.Properties[resourceIndex].Desc;
        const Sc sc = b.Kind == Resource::Push ? Sc::PushConstant : Sc::Uniform;
        const size_t effectiveAlign = dynamicByteOffset ? byteAlign : AlignmentGcd(byteAlign, staticByteOffset == 0u ? 16u : (staticByteOffset & (~staticByteOffset + 1u)));
        if (!dynamicByteOffset) {
            const Id ptr = B.createOp(O::OpAccessChain, B.makePointer(sc, U),
                                      Args{Resources[resourceIndex], B.makeIntConstant(0),
                                           B.makeIntConstant(int(staticByteOffset / 16u)),
                                           B.makeIntConstant(int((staticByteOffset / 4u) % 4u))});
            const auto access = ::lc::spirv::plan_spirv_aligned_word_access(spv::MemoryAccessMask::MaskNone, effectiveAlign, 4u);
            return {FromWord(B.createLoad(ptr, spv::NoPrecision, access.mask, spv::Scope::Max, access.literal), type)};
        }
        const Id addr = AddU(dynamicByteOffset, B.makeUintConstant(staticByteOffset));
        return {FromWord(ReadCBufferWord(resourceIndex, addr, effectiveAlign), type)};
    }
    Vec out;
    if (type->is_vector()) {
        const uint32_t stride = ScalarTypeSize(type->element());
        for (uint32_t i = 0; i < type->dimension(); ++i) {
            auto elem = LoadCBuffer(resourceIndex, staticByteOffset + i * stride, dynamicByteOffset, AlignmentGcd(byteAlign, stride), type->element());
            out.push_back(elem.front());
        }
        return out;
    }
    if (type->is_matrix()) {
        const auto* col = lc::Type::vector(lc::Type::of<float>(), type->dimension());
        const uint32_t colStride = uint32_t(col->size());
        for (uint32_t c = 0; c < type->dimension(); ++c) {
            auto colVals = LoadCBuffer(resourceIndex, staticByteOffset + c * colStride, dynamicByteOffset, AlignmentGcd(byteAlign, colStride), col);
            out.insert(out.end(), colVals.begin(), colVals.end());
        }
        return out;
    }
    if (type->is_array()) {
        const uint32_t stride = LayoutElementStride(type);
        for (uint32_t i = 0; i < type->dimension(); ++i) {
            auto elemVals = LoadCBuffer(resourceIndex, staticByteOffset + i * stride, dynamicByteOffset, AlignmentGcd(byteAlign, stride), type->element());
            out.insert(out.end(), elemVals.begin(), elemVals.end());
        }
        return out;
    }
    if (type->is_structure()) {
        for (size_t i = 0; i < type->members().size(); ++i) {
            const uint32_t off = LayoutMemberOffset(type, i);
            auto mVals = LoadCBuffer(resourceIndex, staticByteOffset + off, dynamicByteOffset, AlignmentGcd(byteAlign, off == 0u ? 16u : (off & (~off + 1u))), type->members()[i]);
            out.insert(out.end(), mVals.begin(), mVals.end());
        }
        return out;
    }
    throw std::invalid_argument("Unsupported CBuffer type in SPIR-V emitter");
}

Vec SpirvWriter::Constant(const lc::Type* t, const void* raw) {
    const auto* bytes = static_cast<const std::byte*>(raw);
    if (t->is_bool()) {
        bool v{};
        std::memcpy(&v, bytes, sizeof(v));
        return {B.makeBoolConstant(v)};
    }
    if (t->is_float32()) {
        float v{};
        std::memcpy(&v, bytes, sizeof(v));
        return {B.makeFloatConstant(v)};
    }
    if (t->is_int32()) {
        int32_t v{};
        std::memcpy(&v, bytes, sizeof(v));
        return {B.makeIntConstant(v)};
    }
    if (t->is_uint32()) {
        uint32_t v{};
        std::memcpy(&v, bytes, sizeof(v));
        return {B.makeUintConstant(v)};
    }
    Vec out;
    if (t->is_vector()) {
        const uint32_t stride = ScalarTypeSize(t->element());
        for (uint32_t i = 0; i < t->dimension(); ++i) {
            auto elem = Constant(t->element(), bytes + i * stride);
            out.insert(out.end(), elem.begin(), elem.end());
        }
        return out;
    }
    if (t->is_matrix()) {
        const uint32_t n = t->dimension();
        const auto* col = lc::Type::vector(lc::Type::of<float>(), n);
        const uint32_t colStride = uint32_t(col->size());
        for (uint32_t c = 0; c < n; ++c) {
            auto elem = Constant(col, bytes + c * colStride);
            out.insert(out.end(), elem.begin(), elem.end());
        }
        return out;
    }
    if (t->is_array()) {
        const uint32_t stride = LayoutElementStride(t);
        for (uint32_t i = 0; i < t->dimension(); ++i) {
            auto elem = Constant(t->element(), bytes + i * stride);
            out.insert(out.end(), elem.begin(), elem.end());
        }
        return out;
    }
    if (t->is_structure()) {
        for (size_t i = 0; i < t->members().size(); ++i) {
            auto elem = Constant(t->members()[i], bytes + LayoutMemberOffset(t, i));
            out.insert(out.end(), elem.begin(), elem.end());
        }
        return out;
    }
    throw std::invalid_argument("Unsupported SPIR-V constant type");
}

Vec SpirvWriter::Special(const xir::SpecialRegister& reg) {
    using Tag = xir::DerivedSpecialRegisterTag;
    auto loadVec3 = [&](Id var) {
        const Id v = B.createLoad(var, spv::NoPrecision);
        return Vec{B.createCompositeExtract(v, U, 0), B.createCompositeExtract(v, U, 1), B.createCompositeExtract(v, U, 2)};
    };
    switch (reg.derived_special_register_tag()) {
        case Tag::DISPATCH_ID: return loadVec3(GlobalInvocation);
        case Tag::THREAD_ID: return loadVec3(LocalInvocation);
        case Tag::BLOCK_ID: return loadVec3(WorkgroupId);
        case Tag::BLOCK_SIZE: return {B.makeUintConstant(Plan.BlockSize[0]), B.makeUintConstant(Plan.BlockSize[1]), B.makeUintConstant(Plan.BlockSize[2])};
        case Tag::WARP_SIZE: return {B.createLoad(SubgroupSizeVar, spv::NoPrecision)};
        case Tag::WARP_LANE_ID: return {B.createLoad(SubgroupLocalIdVar, spv::NoPrecision)};
        case Tag::RASTER_FRONT_FACING: return {B.createLoad(FrontFaceVar, spv::NoPrecision)};
        case Tag::RASTER_BASE_INSTANCE: return {B.createLoad(BaseInstanceVar, spv::NoPrecision)};
        case Tag::KERNEL_ID: return {B.createLoad(PrimitiveIdVar, spv::NoPrecision)};
        case Tag::RASTER_BARYCENTRICS: {
            const Id v = B.createLoad(BaryCoordVar, spv::NoPrecision);
            return {B.createCompositeExtract(v, F, 0), B.createCompositeExtract(v, F, 1), B.createCompositeExtract(v, F, 2)};
        }
        default: throw std::invalid_argument("Unsupported XIR special register in SPIR-V emitter");
    }
}

Vec SpirvWriter::Get(const xir::Value* v) {
    if (auto it = Values.find(v); it != Values.end()) return it->second;
    if (auto it = Pointers.find(v); it != Pointers.end() && it->second.Storage == PtrInfo::Kind::CBuffer) {
        return LoadPointer(it->second);
    }
    switch (v->derived_value_tag()) {
        case xir::DerivedValueTag::CONSTANT: {
            const auto& c = *static_cast<const xir::Constant*>(v);
            return Constant(c.type(), c.data());
        }
        case xir::DerivedValueTag::UNDEFINED: {
            std::vector<const lc::Type*> scalars;
            FlatScalars(v->type(), scalars);
            Vec out;
            out.reserve(scalars.size());
            for (const auto* s : scalars) out.push_back(B.makeNullConstant(ScalarType(s)));
            return out;
        }
        case xir::DerivedValueTag::SPECIAL_REGISTER:
            return Special(*static_cast<const xir::SpecialRegister*>(v));
        case xir::DerivedValueTag::ARGUMENT: {
            const auto* arg = static_cast<const xir::Argument*>(v);
            if (arg == Plan.StageInputArg) {
                PtrInfo ptr{.Storage = PtrInfo::Kind::StageInput, .Pointee = arg->type()};
                return LoadPointer(ptr);
            }
            throw std::invalid_argument("Cannot load XIR argument as value");
        }
        default: throw std::invalid_argument("Missing SPIR-V value for XIR operand");
    }
}

Id SpirvWriter::GetScalar(const xir::Value* v, size_t lane) {
    auto vals = Get(v);
    return vals.at(vals.size() == 1u ? 0u : lane);
}

PtrInfo SpirvWriter::DerivePointer(const PtrInfo& base, const lc::Type* baseType, const xir::Value* const* indices, size_t indexCount) {
    const auto plan = ::lc::spirv::plan_spirv_aggregate_indices(baseType, luisa::span<const xir::Value* const>{indices, indexCount});
    if (!plan.succeeded()) {
        throw std::invalid_argument(std::string(plan.diagnostic.data(), plan.diagnostic.size()));
    }
    PtrInfo ptr = base;
    for (const auto& step : plan.steps) {
        if (step.kind == ::lc::spirv::SpirvAggregateIndexKind::STRUCTURE_MEMBER) {
            const uint32_t m = uint32_t(step.constant_index);
            if (ptr.Storage == PtrInfo::Kind::StageInput) {
                ptr.InputMember = m;
                ptr.InputComponent = 0u;
            } else if (ptr.Storage == PtrInfo::Kind::CBuffer) {
                const uint32_t off = LayoutMemberOffset(step.aggregate_type, m);
                ptr.StaticByteOffset += off;
                ptr.ProvenAlignment = AlignmentGcd(ptr.ProvenAlignment, off == 0u ? 16u : (off & (~off + 1u)));
            } else {
                ptr.FlatIndex += FlatMemberOffset(step.aggregate_type, m);
            }
        } else {
            const auto* curr = step.aggregate_type;
            const auto* elem = step.indexed_type;
            if (ptr.Storage == PtrInfo::Kind::StageInput) {
                if (!step.is_constant) throw std::invalid_argument("Dynamic stage input component index unsupported");
                ptr.InputComponent += uint32_t(step.constant_index);
            } else if (ptr.Storage == PtrInfo::Kind::CBuffer) {
                const uint32_t stride = LayoutElementStride(curr);
                ptr.ProvenAlignment = AlignmentGcd(ptr.ProvenAlignment, stride & (~stride + 1u));
                if (step.is_constant) {
                    ptr.StaticByteOffset += uint32_t(step.constant_index) * stride;
                } else {
                    const Id delta = B.createBinOp(O::OpIMul, U, ToUint32(step.index), B.makeUintConstant(stride));
                    ptr.DynamicByteOffset = AddU(ptr.DynamicByteOffset, delta);
                }
            } else {
                const uint32_t stride = FlatCount(elem);
                if (step.is_constant) {
                    ptr.FlatIndex += uint32_t(step.constant_index) * stride;
                } else {
                    const Id delta = B.createBinOp(O::OpIMul, U, ToUint32(step.index), B.makeUintConstant(stride));
                    ptr.DynamicFlatIndex = AddU(ptr.DynamicFlatIndex, delta);
                }
            }
        }
    }
    ptr.Pointee = plan.indexed_type;
    return ptr;
}

Vec SpirvWriter::LoadPointer(const PtrInfo& ptr) {
    if (ptr.Storage == PtrInfo::Kind::CBuffer) {
        return LoadCBuffer(ptr.ResourceIndex, ptr.StaticByteOffset, ptr.DynamicByteOffset, ptr.ProvenAlignment, ptr.Pointee);
    }
    if (ptr.Storage == PtrInfo::Kind::StageInput) {
        if (ptr.InputMember == UINT32_MAX && ptr.Pointee->is_structure()) {
            Vec out;
            for (size_t i = 0; i < ptr.Pointee->members().size(); ++i) {
                PtrInfo m = ptr;
                m.InputMember = uint32_t(i);
                m.InputComponent = 0u;
                m.Pointee = ptr.Pointee->members()[i];
                auto sub = LoadPointer(m);
                out.insert(out.end(), sub.begin(), sub.end());
            }
            return out;
        }
        const uint32_t loc = Plan.InputMemberToLocation.at(ptr.InputMember);
        const Id val = B.createLoad(Inputs.at(loc), spv::NoPrecision);
        const uint32_t width = TypeWidth(ptr.Pointee);
        const Id elemType = ScalarType(ptr.Pointee->is_vector() ? ptr.Pointee->element() : ptr.Pointee);
        if (B.getTypeId(val) == elemType && width == 1u) return {val};
        Vec out;
        for (uint32_t c = 0; c < width; ++c) {
            out.push_back(B.createCompositeExtract(val, elemType, ptr.InputComponent + c));
        }
        return out;
    }
    const Sc sc = ptr.Storage == PtrInfo::Kind::Shared ? Sc::Workgroup : Sc::Function;
    std::vector<const lc::Type*> scalars;
    FlatScalars(ptr.Pointee, scalars);
    Vec out;
    out.reserve(scalars.size());
    for (uint32_t k = 0; k < scalars.size(); ++k) {
        const Id idx = ptr.DynamicFlatIndex ? AddU(ptr.DynamicFlatIndex, B.makeUintConstant(ptr.FlatIndex + k)) : B.makeUintConstant(ptr.FlatIndex + k);
        const Id chain = B.createOp(O::OpAccessChain, B.makePointer(sc, U), Args{ptr.Base, idx});
        out.push_back(FromWord(B.createLoad(chain, spv::NoPrecision), scalars[k]));
    }
    return out;
}

void SpirvWriter::StorePointer(const PtrInfo& ptr, const Vec& value) {
    if (ptr.Storage != PtrInfo::Kind::Local && ptr.Storage != PtrInfo::Kind::Shared) {
        throw std::invalid_argument("Cannot store to non-writable pointer storage");
    }
    const Sc sc = ptr.Storage == PtrInfo::Kind::Shared ? Sc::Workgroup : Sc::Function;
    std::vector<const lc::Type*> scalars;
    FlatScalars(ptr.Pointee, scalars);
    if (scalars.size() != value.size()) throw std::invalid_argument("Store scalar count mismatch");
    for (uint32_t k = 0; k < scalars.size(); ++k) {
        const Id idx = ptr.DynamicFlatIndex ? AddU(ptr.DynamicFlatIndex, B.makeUintConstant(ptr.FlatIndex + k)) : B.makeUintConstant(ptr.FlatIndex + k);
        const Id chain = B.createOp(O::OpAccessChain, B.makePointer(sc, U), Args{ptr.Base, idx});
        B.createStore(ToWord(value[k], scalars[k]), chain);
    }
}

Id SpirvWriter::ResolveResource(const xir::Value* val, uint32_t& outIndex) {
    if (!val || val->derived_value_tag() != xir::DerivedValueTag::ARGUMENT) {
        throw std::invalid_argument("Expected resource argument");
    }
    outIndex = Plan.ArgBindings.at(static_cast<const xir::Argument*>(val));
    return Resources.at(outIndex);
}

Vec SpirvWriter::Cast(const xir::CastInst& inst) {
    const auto* srcType = inst.value()->type();
    const auto* dstType = inst.type();
    const auto* srcElem = srcType->is_vector() ? srcType->element() : srcType;
    const auto* dstElem = dstType->is_vector() ? dstType->element() : dstType;
    const auto src = Get(inst.value());
    const Id srcId = ScalarType(srcElem);
    const Id dstId = ScalarType(dstElem);
    Vec out;
    out.reserve(src.size());
    for (Id v : src) {
        if (srcId == dstId) {
            out.push_back(v);
            continue;
        }
        if (inst.op() == xir::CastOp::STATIC_CAST) {
            if (dstElem->is_bool()) {
                out.push_back(srcElem->is_float32() ? B.createBinOp(O::OpFUnordNotEqual, Z, v, B.makeFloatConstant(0.f))
                                                    : B.createBinOp(O::OpINotEqual, Z, v, srcElem->is_int32() ? B.makeIntConstant(0) : B.makeUintConstant(0)));
                continue;
            }
            if (srcElem->is_bool()) {
                if (dstElem->is_float32()) {
                    out.push_back(B.createTriOp(O::OpSelect, F, v, B.makeFloatConstant(1.f), B.makeFloatConstant(0.f)));
                } else {
                    out.push_back(B.createTriOp(O::OpSelect, dstId, v, dstElem->is_int32() ? B.makeIntConstant(1) : B.makeUintConstant(1),
                                                dstElem->is_int32() ? B.makeIntConstant(0) : B.makeUintConstant(0)));
                }
                continue;
            }
            O op = O::OpBitcast;
            if (dstId == F)
                op = srcId == I ? O::OpConvertSToF : O::OpConvertUToF;
            else if (srcId == F)
                op = dstId == I ? O::OpConvertFToS : O::OpConvertFToU;
            out.push_back(B.createUnaryOp(op, dstId, v));
        } else {
            out.push_back(B.createUnaryOp(O::OpBitcast, dstId, v));
        }
    }
    return out;
}

Vec SpirvWriter::Arithmetic(const xir::ArithmeticInst& inst) {
    using A = xir::ArithmeticOp;
    const auto opCode = inst.op();
    if (opCode == A::AGGREGATE) {
        Vec out;
        for (size_t i = 0; i < inst.operand_count(); ++i) {
            auto sub = Get(inst.operand(i));
            out.insert(out.end(), sub.begin(), sub.end());
        }
        return out;
    }
    if (opCode == A::EXTRACT || opCode == A::INSERT) {
        const bool insert = opCode == A::INSERT;
        const auto* baseVal = inst.operand(0);
        const size_t idxStart = insert ? 2u : 1u;
        const size_t idxCount = inst.operand_count() - idxStart;
        std::vector<const xir::Value*> indices;
        indices.reserve(idxCount);
        for (size_t i = idxStart; i < inst.operand_count(); ++i) indices.push_back(inst.operand(i));

        // Zero-copy CBuffer projection when EXTRACT comes from an immutable CBuffer root.
        if (!insert) {
            if (auto it = Pointers.find(baseVal); it != Pointers.end() && it->second.Storage == PtrInfo::Kind::CBuffer) {
                PtrInfo derived = DerivePointer(it->second, baseVal->type(), indices.data(), indices.size());
                if (::lc::xir_codegen::extraction_only(&inst)) {
                    Pointers.emplace(&inst, derived);
                    return {};
                }
                return LoadPointer(derived);
            }
        }

        const auto idxPlan = ::lc::spirv::plan_spirv_aggregate_indices(baseVal->type(), luisa::span<const xir::Value* const>{indices.data(), indices.size()});
        if (!idxPlan.succeeded()) {
            throw std::invalid_argument(std::string(idxPlan.diagnostic.data(), idxPlan.diagnostic.size()));
        }
        auto base = Get(baseVal);
        if (idxPlan.all_constant()) {
            uint32_t offset = 0;
            for (const auto& step : idxPlan.steps) {
                if (step.kind == ::lc::spirv::SpirvAggregateIndexKind::STRUCTURE_MEMBER) {
                    offset += FlatMemberOffset(step.aggregate_type, size_t(step.constant_index));
                } else {
                    offset += uint32_t(step.constant_index) * FlatCount(step.indexed_type);
                }
            }
            const uint32_t width = FlatCount(idxPlan.indexed_type);
            if (insert) {
                const auto val = Get(inst.operand(1));
                std::copy_n(val.begin(), width, base.begin() + offset);
                return base;
            }
            return Vec(base.begin() + offset, base.begin() + offset + width);
        }
        // Single dynamic index on vector/array/matrix.
        if (idxPlan.steps.size() == 1u) {
            const auto& step = idxPlan.steps.front();
            const uint32_t elemCount = FlatCount(step.indexed_type);
            const Id dyn = ToUint32(step.index);
            if (insert) {
                const auto val = Get(inst.operand(1));
                for (uint32_t e = 0; e < step.aggregate_type->dimension(); ++e) {
                    const Id match = B.createBinOp(O::OpIEqual, Z, dyn, B.makeUintConstant(e));
                    for (uint32_t k = 0; k < elemCount; ++k) {
                        auto& slot = base[e * elemCount + k];
                        slot = B.createTriOp(O::OpSelect, B.getTypeId(slot), match, val[k], slot);
                    }
                }
                return base;
            }
            Vec out(base.begin(), base.begin() + elemCount);
            for (uint32_t e = 1; e < step.aggregate_type->dimension(); ++e) {
                const Id match = B.createBinOp(O::OpIEqual, Z, dyn, B.makeUintConstant(e));
                for (uint32_t k = 0; k < elemCount; ++k) {
                    out[k] = B.createTriOp(O::OpSelect, B.getTypeId(out[k]), match, base[e * elemCount + k], out[k]);
                }
            }
            return out;
        }
        throw std::invalid_argument("Multi-level dynamic extract/insert unsupported in SPIR-V emitter");
    }
    if (opCode == A::SHUFFLE) {
        const auto a = Get(inst.operand(0));
        Vec out;
        out.reserve(inst.operand_count() - 1);
        for (size_t i = 1; i < inst.operand_count(); ++i) {
            const auto* idxVal = inst.operand(i);
            if (idxVal->derived_value_tag() == xir::DerivedValueTag::CONSTANT) {
                const auto idx = ::lc::spirv::decode_spirv_aggregate_index_constant(idxVal);
                if (!idx.succeeded()) throw std::invalid_argument(std::string(idx.diagnostic.data(), idx.diagnostic.size()));
                out.push_back(a.at(size_t(idx.value)));
            } else {
                const Id dyn = ToUint32(idxVal);
                Id elem = a.at(0);
                for (uint32_t e = 1; e < a.size(); ++e) {
                    elem = B.createTriOp(O::OpSelect, B.getTypeId(elem), B.createBinOp(O::OpIEqual, Z, dyn, B.makeUintConstant(e)), a[e], elem);
                }
                out.push_back(elem);
            }
        }
        return out;
    }

    const auto* srcType = inst.operand(0)->type();
    const auto* srcElem = (srcType->is_vector() || srcType->is_matrix()) ? srcType->element() : srcType;
    const bool fp = srcElem->is_float32();
    const bool si = srcElem->is_int32();
    const uint32_t width = FlatCount(inst.type());
    const Id t = ScalarType((inst.type()->is_vector() || inst.type()->is_matrix()) ? inst.type()->element() : inst.type());

    if (opCode == A::ALL || opCode == A::ANY) {
        const auto a = Get(inst.operand(0));
        Id acc = a[0];
        for (size_t k = 1; k < a.size(); ++k) acc = B.createBinOp(opCode == A::ALL ? O::OpLogicalAnd : O::OpLogicalOr, Z, acc, a[k]);
        return {acc};
    }
    if (opCode == A::REDUCE_SUM || opCode == A::REDUCE_PRODUCT || opCode == A::REDUCE_MIN || opCode == A::REDUCE_MAX) {
        const auto a = Get(inst.operand(0));
        Id acc = a[0];
        for (size_t k = 1; k < a.size(); ++k) {
            if (opCode == A::REDUCE_SUM) acc = B.createBinOp(fp ? O::OpFAdd : O::OpIAdd, t, acc, a[k]);
            else if (opCode == A::REDUCE_PRODUCT) acc = B.createBinOp(fp ? O::OpFMul : O::OpIMul, t, acc, a[k]);
            else if (opCode == A::REDUCE_MIN) acc = B.createBuiltinCall(t, Glsl, fp ? GLSLstd450FMin : si ? GLSLstd450SMin : GLSLstd450UMin, {acc, a[k]});
            else acc = B.createBuiltinCall(t, Glsl, fp ? GLSLstd450FMax : si ? GLSLstd450SMax : GLSLstd450UMax, {acc, a[k]});
        }
        return {acc};
    }
    if (opCode == A::DOT || opCode == A::LENGTH || opCode == A::LENGTH_SQUARED || opCode == A::NORMALIZE) {
        const auto a = Get(inst.operand(0));
        const auto b = opCode == A::DOT ? Get(inst.operand(1)) : a;
        Id sum = B.makeFloatConstant(0.f);
        for (size_t k = 0; k < a.size(); ++k) sum = B.createBinOp(O::OpFAdd, F, sum, B.createBinOp(O::OpFMul, F, a[k], b[k]));
        if (opCode == A::DOT || opCode == A::LENGTH_SQUARED) return {sum};
        if (opCode == A::LENGTH) return {B.createBuiltinCall(F, Glsl, GLSLstd450Sqrt, {sum})};
        const Id inv = B.createBuiltinCall(F, Glsl, GLSLstd450InverseSqrt, {sum});
        Vec out;
        for (Id x : a) out.push_back(B.createBinOp(O::OpFMul, F, x, inv));
        return out;
    }
    if (opCode == A::CROSS) {
        const auto a = Get(inst.operand(0));
        const auto b = Get(inst.operand(1));
        Vec out(3);
        for (size_t k = 0; k < 3; ++k) {
            const size_t x = (k + 1) % 3, y = (k + 2) % 3;
            out[k] = B.createBinOp(O::OpFSub, F, B.createBinOp(O::OpFMul, F, a[x], b[y]), B.createBinOp(O::OpFMul, F, a[y], b[x]));
        }
        return out;
    }
    if (opCode == A::REFLECT) {
        const auto i = Get(inst.operand(0));
        const auto n = Get(inst.operand(1));
        Id d = B.makeFloatConstant(0.f);
        for (size_t k = 0; k < i.size(); ++k) d = B.createBinOp(O::OpFAdd, F, d, B.createBinOp(O::OpFMul, F, n[k], i[k]));
        const Id scale = B.createBinOp(O::OpFMul, F, B.makeFloatConstant(2.f), d);
        Vec out(i.size());
        for (size_t k = 0; k < i.size(); ++k) out[k] = B.createBinOp(O::OpFSub, F, i[k], B.createBinOp(O::OpFMul, F, scale, n[k]));
        return out;
    }
    if (opCode == A::FACEFORWARD) {
        const auto n = Get(inst.operand(0));
        const auto i = Get(inst.operand(1));
        const auto nref = Get(inst.operand(2));
        Id d = B.makeFloatConstant(0.f);
        for (size_t k = 0; k < n.size(); ++k) d = B.createBinOp(O::OpFAdd, F, d, B.createBinOp(O::OpFMul, F, nref[k], i[k]));
        const Id keep = B.createBinOp(O::OpFOrdLessThan, Z, d, B.makeFloatConstant(0.f));
        Vec out(n.size());
        for (size_t k = 0; k < n.size(); ++k) out[k] = B.createTriOp(O::OpSelect, F, keep, n[k], B.createUnaryOp(O::OpFNegate, F, n[k]));
        return out;
    }
    if (opCode == A::MATRIX_TRANSPOSE) {
        const uint32_t n = inst.operand(0)->type()->dimension();
        const auto a = Get(inst.operand(0));
        Vec out(n * n);
        for (uint32_t c = 0; c < n; ++c) {
            for (uint32_t r = 0; r < n; ++r) out[r * n + c] = a[c * n + r];
        }
        return out;
    }
    if (opCode == A::MATRIX_DETERMINANT || opCode == A::MATRIX_INVERSE) {
        const Id matTy = CompositeType(inst.operand(0)->type());
        size_t cursor = 0;
        const Id mat = PackComposite(inst.operand(0)->type(), Get(inst.operand(0)), cursor);
        if (opCode == A::MATRIX_DETERMINANT) {
            return {B.createBuiltinCall(F, Glsl, GLSLstd450Determinant, {mat})};
        }
        Vec out;
        UnpackComposite(inst.type(), B.createBuiltinCall(matTy, Glsl, GLSLstd450MatrixInverse, {mat}), out);
        return out;
    }
    if (opCode == A::OUTER_PRODUCT) {
        const auto a = Get(inst.operand(0));
        const auto b = Get(inst.operand(1));
        const uint32_t n = uint32_t(a.size());
        Vec out(n * n);
        for (uint32_t c = 0; c < n; ++c) {
            for (uint32_t r = 0; r < n; ++r) out[c * n + r] = B.createBinOp(O::OpFMul, F, a[r], b[c]);
        }
        return out;
    }
    if (opCode == A::MATRIX_LINALG_MUL) {
        const auto* lt = inst.operand(0)->type();
        const auto* rt = inst.operand(1)->type();
        const auto a = Get(inst.operand(0));
        const auto b = Get(inst.operand(1));
        if (lt->is_vector() && rt->is_matrix()) {
            const uint32_t n = rt->dimension();
            Vec out(n);
            for (uint32_t c = 0; c < n; ++c) {
                Id sum = B.makeFloatConstant(0.f);
                for (uint32_t r = 0; r < n; ++r) sum = B.createBinOp(O::OpFAdd, F, sum, B.createBinOp(O::OpFMul, F, a[r], b[c * n + r]));
                out[c] = sum;
            }
            return out;
        }
        const uint32_t n = lt->dimension();
        if (rt->is_vector()) {
            Vec out(n);
            for (uint32_t r = 0; r < n; ++r) {
                Id sum = B.makeFloatConstant(0.f);
                for (uint32_t c = 0; c < n; ++c) sum = B.createBinOp(O::OpFAdd, F, sum, B.createBinOp(O::OpFMul, F, a[c * n + r], b[c]));
                out[r] = sum;
            }
            return out;
        }
        Vec out(n * n);
        for (uint32_t c = 0; c < n; ++c) {
            for (uint32_t r = 0; r < n; ++r) {
                Id sum = B.makeFloatConstant(0.f);
                for (uint32_t k = 0; k < n; ++k) sum = B.createBinOp(O::OpFAdd, F, sum, B.createBinOp(O::OpFMul, F, a[k * n + r], b[c * n + k]));
                out[c * n + r] = sum;
            }
        }
        return out;
    }
    if (opCode == A::SINCOS_2PI) {
        const Id angle = B.createBinOp(O::OpFMul, F, GetScalar(inst.operand(0)), B.makeFloatConstant(kTwoPi));
        return {B.createBuiltinCall(F, Glsl, GLSLstd450Sin, {angle}),
                B.createBuiltinCall(F, Glsl, GLSLstd450Cos, {angle})};
    }

    const auto A0 = Get(inst.operand(0));
    const auto B0 = inst.operand_count() > 1 ? Get(inst.operand(1)) : Vec{};
    const auto C0 = inst.operand_count() > 2 ? Get(inst.operand(2)) : Vec{};
    Vec out;
    out.reserve(width);
    for (uint32_t k = 0; k < width; ++k) {
        const Id a = A0.at(A0.size() == 1 ? 0 : k);
        const Id b = B0.empty() ? 0 : B0.at(B0.size() == 1 ? 0 : k);
        const Id c = C0.empty() ? 0 : C0.at(C0.size() == 1 ? 0 : k);
        auto ext = [&](int code, Args args) { return B.createBuiltinCall(t, Glsl, code, args); };
        O op{};
        Args args = {a};
        if (b) args.push_back(b);
        if (c) args.push_back(c);
        switch (opCode) {
            case A::MATRIX_COMP_ADD:
            case A::BINARY_ADD: op = fp ? O::OpFAdd : O::OpIAdd; break;
            case A::MATRIX_COMP_SUB:
            case A::BINARY_SUB: op = fp ? O::OpFSub : O::OpISub; break;
            case A::MATRIX_COMP_MUL:
            case A::BINARY_MUL: op = fp ? O::OpFMul : O::OpIMul; break;
            case A::MATRIX_COMP_DIV:
            case A::BINARY_DIV: op = fp ? O::OpFDiv : si ? O::OpSDiv : O::OpUDiv; break;
            case A::BINARY_MOD: op = fp ? O::OpFMod : si ? O::OpSRem : O::OpUMod; break;
            case A::BINARY_BIT_AND: op = O::OpBitwiseAnd; break;
            case A::BINARY_BIT_OR: op = O::OpBitwiseOr; break;
            case A::BINARY_BIT_XOR: op = O::OpBitwiseXor; break;
            case A::BINARY_SHIFT_LEFT: op = O::OpShiftLeftLogical; break;
            case A::BINARY_SHIFT_RIGHT: op = fp ? O::OpShiftRightLogical : si ? O::OpShiftRightArithmetic : O::OpShiftRightLogical; break;
            case A::BINARY_ROTATE_LEFT: {
                const Id mask = B.makeUintConstant(31u);
                const Id sh = B.createBinOp(O::OpBitwiseAnd, U, b, mask);
                const Id inv = B.createBinOp(O::OpBitwiseAnd, U, B.createBinOp(O::OpISub, U, B.makeUintConstant(0u), sh), mask);
                out.push_back(B.createBinOp(O::OpBitwiseOr, t, B.createBinOp(O::OpShiftLeftLogical, t, a, sh),
                                            B.createBinOp(O::OpShiftRightLogical, t, a, inv)));
                continue;
            }
            case A::BINARY_ROTATE_RIGHT: {
                const Id mask = B.makeUintConstant(31u);
                const Id sh = B.createBinOp(O::OpBitwiseAnd, U, b, mask);
                const Id inv = B.createBinOp(O::OpBitwiseAnd, U, B.createBinOp(O::OpISub, U, B.makeUintConstant(0u), sh), mask);
                out.push_back(B.createBinOp(O::OpBitwiseOr, t, B.createBinOp(O::OpShiftRightLogical, t, a, sh),
                                            B.createBinOp(O::OpShiftLeftLogical, t, a, inv)));
                continue;
            }
            case A::BINARY_LESS: op = fp ? O::OpFOrdLessThan : si ? O::OpSLessThan : O::OpULessThan; break;
            case A::BINARY_LESS_EQUAL: op = fp ? O::OpFOrdLessThanEqual : si ? O::OpSLessThanEqual : O::OpULessThanEqual; break;
            case A::BINARY_GREATER: op = fp ? O::OpFOrdGreaterThan : si ? O::OpSGreaterThan : O::OpUGreaterThan; break;
            case A::BINARY_GREATER_EQUAL: op = fp ? O::OpFOrdGreaterThanEqual : si ? O::OpSGreaterThanEqual : O::OpUGreaterThanEqual; break;
            case A::BINARY_EQUAL: op = fp ? O::OpFOrdEqual : O::OpIEqual; break;
            case A::BINARY_NOT_EQUAL: op = fp ? O::OpFUnordNotEqual : O::OpINotEqual; break;
            case A::MATRIX_COMP_NEG:
            case A::UNARY_MINUS: op = fp ? O::OpFNegate : O::OpSNegate; break;
            case A::UNARY_BIT_NOT: op = srcElem->is_bool() ? O::OpLogicalNot : O::OpNot; break;
            case A::SELECT: out.push_back(B.createTriOp(O::OpSelect, t, c, b, a)); continue;
            case A::MAX: out.push_back(ext(fp ? GLSLstd450FMax : si ? GLSLstd450SMax : GLSLstd450UMax, {a, b})); continue;
            case A::MIN: out.push_back(ext(fp ? GLSLstd450FMin : si ? GLSLstd450SMin : GLSLstd450UMin, {a, b})); continue;
            case A::SATURATE: out.push_back(ext(GLSLstd450FClamp, {a, B.makeFloatConstant(0.f), B.makeFloatConstant(1.f)})); continue;
            case A::CLAMP: out.push_back(ext(fp ? GLSLstd450FClamp : si ? GLSLstd450SClamp : GLSLstd450UClamp, {a, b, c})); continue;
            case A::CLZ: {
                const Id msb = B.createBuiltinCall(U, Glsl, GLSLstd450FindUMsb, {a});
                const Id zero = B.createBinOp(O::OpIEqual, Z, a, B.makeUintConstant(0u));
                out.push_back(B.createTriOp(O::OpSelect, U, zero, B.makeUintConstant(32u), B.createBinOp(O::OpISub, U, B.makeUintConstant(31u), msb)));
                continue;
            }
            case A::CTZ: {
                const Id lsb = B.createBuiltinCall(U, Glsl, GLSLstd450FindILsb, {a});
                const Id zero = B.createBinOp(O::OpIEqual, Z, a, B.makeUintConstant(0u));
                out.push_back(B.createTriOp(O::OpSelect, U, zero, B.makeUintConstant(32u), lsb));
                continue;
            }
            case A::POPCOUNT: out.push_back(B.createUnaryOp(O::OpBitCount, t, a)); continue;
            case A::REVERSE: out.push_back(B.createUnaryOp(O::OpBitReverse, t, a)); continue;
            case A::POW_INT: out.push_back(ext(GLSLstd450Pow, {a, B.createUnaryOp(O::OpConvertSToF, F, b)})); continue;
            case A::POW: out.push_back(ext(GLSLstd450Pow, {a, b})); continue;
            case A::EXP: out.push_back(ext(GLSLstd450Exp, {a})); continue;
            case A::EXP2: out.push_back(ext(GLSLstd450Exp2, {a})); continue;
            case A::EXP10: out.push_back(ext(GLSLstd450Exp2, {B.createBinOp(O::OpFMul, F, a, B.makeFloatConstant(3.32192809f))})); continue;
            case A::EXPM1: out.push_back(B.createBinOp(O::OpFSub, F, ext(GLSLstd450Exp, {a}), B.makeFloatConstant(1.f))); continue;
            case A::LOG: out.push_back(ext(GLSLstd450Log, {a})); continue;
            case A::LOG2: out.push_back(ext(GLSLstd450Log2, {a})); continue;
            case A::LOG10: out.push_back(B.createBinOp(O::OpFMul, F, ext(GLSLstd450Log2, {a}), B.makeFloatConstant(0.301029996f))); continue;
            case A::LDEXP: out.push_back(ext(GLSLstd450Ldexp, {a, b})); continue;
            case A::COPYSIGN: {
                const Id mag = B.createBinOp(O::OpBitwiseAnd, U, B.createUnaryOp(O::OpBitcast, U, a), B.makeUintConstant(0x7fffffffu));
                const Id sgn = B.createBinOp(O::OpBitwiseAnd, U, B.createUnaryOp(O::OpBitcast, U, b), B.makeUintConstant(0x80000000u));
                out.push_back(B.createUnaryOp(O::OpBitcast, F, B.createBinOp(O::OpBitwiseOr, U, mag, sgn)));
                continue;
            }
            case A::ABS: out.push_back(ext(fp ? GLSLstd450FAbs : GLSLstd450SAbs, {a})); continue;
            case A::FLOOR: out.push_back(ext(GLSLstd450Floor, {a})); continue;
            case A::CEIL: out.push_back(ext(GLSLstd450Ceil, {a})); continue;
            case A::TRUNC: out.push_back(ext(GLSLstd450Trunc, {a})); continue;
            case A::FRACT: out.push_back(ext(GLSLstd450Fract, {a})); continue;
            case A::SQRT: out.push_back(ext(GLSLstd450Sqrt, {a})); continue;
            case A::RSQRT: out.push_back(ext(GLSLstd450InverseSqrt, {a})); continue;
            case A::SIN: out.push_back(ext(GLSLstd450Sin, {a})); continue;
            case A::COS: out.push_back(ext(GLSLstd450Cos, {a})); continue;
            case A::TAN: out.push_back(ext(GLSLstd450Tan, {a})); continue;
            case A::ASIN: out.push_back(ext(GLSLstd450Asin, {a})); continue;
            case A::ACOS: out.push_back(ext(GLSLstd450Acos, {a})); continue;
            case A::ATAN: out.push_back(ext(GLSLstd450Atan, {a})); continue;
            case A::ATAN2: out.push_back(ext(GLSLstd450Atan2, {a, b})); continue;
            case A::SINH: out.push_back(ext(GLSLstd450Sinh, {a})); continue;
            case A::COSH: out.push_back(ext(GLSLstd450Cosh, {a})); continue;
            case A::TANH: out.push_back(ext(GLSLstd450Tanh, {a})); continue;
            case A::ASINH: out.push_back(ext(GLSLstd450Asinh, {a})); continue;
            case A::ACOSH: out.push_back(ext(GLSLstd450Acosh, {a})); continue;
            case A::ATANH: out.push_back(ext(GLSLstd450Atanh, {a})); continue;
            case A::SIN_2PI: out.push_back(ext(GLSLstd450Sin, {B.createBinOp(O::OpFMul, F, a, B.makeFloatConstant(kTwoPi))})); continue;
            case A::COS_2PI: out.push_back(ext(GLSLstd450Cos, {B.createBinOp(O::OpFMul, F, a, B.makeFloatConstant(kTwoPi))})); continue;
            case A::ROUND:
            case A::RINT: out.push_back(ext(GLSLstd450RoundEven, {a})); continue;
            case A::FMA: out.push_back(ext(GLSLstd450Fma, {a, b, c})); continue;
            case A::LERP: out.push_back(ext(GLSLstd450FMix, {a, b, c})); continue;
            case A::SMOOTHSTEP: out.push_back(ext(GLSLstd450SmoothStep, {a, b, c})); continue;
            case A::STEP: out.push_back(ext(GLSLstd450Step, {a, b})); continue;
            case A::ISNAN: out.push_back(B.createUnaryOp(O::OpIsNan, Z, a)); continue;
            case A::ISINF: out.push_back(B.createUnaryOp(O::OpIsInf, Z, a)); continue;
            default: throw std::invalid_argument("Unsupported XIR arithmetic op in SPIR-V: " + std::to_string(int(opCode)));
        }
        if (srcElem->is_bool()) {
            if (op == O::OpBitwiseAnd) op = O::OpLogicalAnd;
            if (op == O::OpBitwiseOr) op = O::OpLogicalOr;
            if (op == O::OpIEqual) op = O::OpLogicalEqual;
            if (op == O::OpINotEqual) op = O::OpLogicalNotEqual;
        }
        const Id id = B.createOp(op, t, args);
        if (PreciseMath && fp && (op == O::OpFAdd || op == O::OpFMul || op == O::OpFSub || op == O::OpFDiv)) {
            B.addDecoration(id, D::NoContraction);
        }
        out.push_back(id);
    }
    return out;
}

Vec SpirvWriter::ResourceRead(const xir::ResourceReadInst& inst) {
    uint32_t resIdx = 0;
    const Id resVar = ResolveResource(inst.operand(0), resIdx);
    const auto& prop = Plan.Properties[resIdx];
    const auto& binding = prop.Desc;

    if (binding.Kind == Resource::Uniform || binding.Kind == Resource::Push) {
        PtrInfo ptr{
            .Storage = PtrInfo::Kind::CBuffer,
            .ResourceIndex = resIdx,
            .StaticByteOffset = 0u,
            .ProvenAlignment = 16u,
            .Pointee = inst.type(),
        };
        if (::lc::xir_codegen::extraction_only(&inst)) {
            Pointers.emplace(&inst, ptr);
            return {};
        }
        return LoadPointer(ptr);
    }

    switch (inst.op()) {
        case xir::ResourceReadOp::TEXTURE2D_READ: {
            const Id tex = B.createLoad(resVar, spv::NoPrecision);
            const auto coordVals = Get(inst.operand(1));
            const Id coordType = B.makeVectorType(I, 2);
            const Id c0 = inst.operand(1)->type()->element()->is_int32() ? coordVals[0] : B.createUnaryOp(O::OpBitcast, I, coordVals[0]);
            const Id c1 = inst.operand(1)->type()->element()->is_int32() ? coordVals[1] : B.createUnaryOp(O::OpBitcast, I, coordVals[1]);
            const Id coord = B.createCompositeConstruct(coordType, {c0, c1});
            const Id elemType = ScalarType(binding.Component);
            const Id vecType = B.makeVectorType(elemType, 4);
            Id loaded{};
            if (binding.Writable) {
                B.addCapability(spv::Capability::StorageImageReadWithoutFormat);
                loaded = B.createBinOp(O::OpImageRead, vecType, tex, coord);
            } else {
                loaded = B.createOp(O::OpImageFetch, vecType, std::vector<spv::IdImmediate>{{true, tex}, {true, coord}, {false, spv::ImageOperandsMask::Lod}, {true, B.makeIntConstant(0)}});
            }
            return {B.createCompositeExtract(loaded, elemType, 0), B.createCompositeExtract(loaded, elemType, 1),
                    B.createCompositeExtract(loaded, elemType, 2), B.createCompositeExtract(loaded, elemType, 3)};
        }
        case xir::ResourceReadOp::BYTE_BUFFER_READ:
        case xir::ResourceReadOp::BYTE_BUFFER_VOLATILE_READ:
        case xir::ResourceReadOp::BUFFER_READ:
        case xir::ResourceReadOp::BUFFER_VOLATILE_READ: {
            const bool isByte = inst.op() == xir::ResourceReadOp::BYTE_BUFFER_READ || inst.op() == xir::ResourceReadOp::BYTE_BUFFER_VOLATILE_READ;
            const bool isVol = inst.op() == xir::ResourceReadOp::BYTE_BUFFER_VOLATILE_READ || inst.op() == xir::ResourceReadOp::BUFFER_VOLATILE_READ;
            Id baseByte = ToUint32(inst.operand(1));
            if (!isByte) {
                baseByte = B.createBinOp(O::OpIMul, U, baseByte, B.makeUintConstant(binding.ElementStride ? binding.ElementStride : 4u));
            }
            spv::MemoryAccessMask baseMask = isVol ? spv::MemoryAccessMask::Volatile : spv::MemoryAccessMask::MaskNone;
            std::vector<const lc::Type*> scalars;
            FlatScalars(inst.type(), scalars);
            Vec out;
            out.reserve(scalars.size());
            for (size_t i = 0; i < scalars.size(); ++i) {
                const Id byteAddr = i ? B.createBinOp(O::OpIAdd, U, baseByte, B.makeUintConstant(uint32_t(i * 4u))) : baseByte;
                const Id wordIdx = B.createBinOp(O::OpShiftRightLogical, U, byteAddr, B.makeUintConstant(2u));
                const Id ptr = B.createOp(O::OpAccessChain, B.makePointer(Sc::StorageBuffer, U), Args{resVar, B.makeIntConstant(0), wordIdx});
                const auto access = ::lc::spirv::plan_spirv_aligned_word_access(baseMask, 4u, 4u);
                out.push_back(FromWord(B.createLoad(ptr, spv::NoPrecision, access.mask, spv::Scope::Max, access.literal), scalars[i]));
            }
            return out;
        }
        default: throw std::invalid_argument("Unsupported SPIR-V ResourceReadOp");
    }
}

void SpirvWriter::ResourceWrite(const xir::ResourceWriteInst& inst) {
    uint32_t resIdx = 0;
    const Id resVar = ResolveResource(inst.operand(0), resIdx);
    const auto& binding = Plan.Properties[resIdx].Desc;
    spv::Block* merge = (Plan.IsPixel() && Plan.UsesDiscard) ? BeginRasterWrite() : nullptr;
    switch (inst.op()) {
        case xir::ResourceWriteOp::TEXTURE2D_WRITE: {
            const Id tex = B.createLoad(resVar, spv::NoPrecision);
            const auto coordVals = Get(inst.operand(1));
            const Id c0 = inst.operand(1)->type()->element()->is_int32() ? coordVals[0] : B.createUnaryOp(O::OpBitcast, I, coordVals[0]);
            const Id c1 = inst.operand(1)->type()->element()->is_int32() ? coordVals[1] : B.createUnaryOp(O::OpBitcast, I, coordVals[1]);
            const Id coord = B.createCompositeConstruct(B.makeVectorType(I, 2), {c0, c1});
            const auto val = Get(inst.operand(2));
            const Id elemType = ScalarType(binding.Component);
            const Id vecVal = B.createCompositeConstruct(B.makeVectorType(elemType, 4), {val[0], val[1], val[2], val[3]});
            B.createNoResultOp(O::OpImageWrite, {tex, coord, vecVal});
            break;
        }
        case xir::ResourceWriteOp::BYTE_BUFFER_WRITE:
        case xir::ResourceWriteOp::BYTE_BUFFER_VOLATILE_WRITE:
        case xir::ResourceWriteOp::BUFFER_WRITE:
        case xir::ResourceWriteOp::BUFFER_VOLATILE_WRITE: {
            const bool isByte = inst.op() == xir::ResourceWriteOp::BYTE_BUFFER_WRITE || inst.op() == xir::ResourceWriteOp::BYTE_BUFFER_VOLATILE_WRITE;
            const bool isVol = inst.op() == xir::ResourceWriteOp::BYTE_BUFFER_VOLATILE_WRITE || inst.op() == xir::ResourceWriteOp::BUFFER_VOLATILE_WRITE;
            Id baseByte = ToUint32(inst.operand(1));
            if (!isByte) {
                baseByte = B.createBinOp(O::OpIMul, U, baseByte, B.makeUintConstant(binding.ElementStride ? binding.ElementStride : 4u));
            }
            spv::MemoryAccessMask baseMask = isVol ? spv::MemoryAccessMask::Volatile : spv::MemoryAccessMask::MaskNone;
            const auto access = ::lc::spirv::plan_spirv_aligned_word_access(baseMask, 4u, 4u);
            std::vector<const lc::Type*> scalars;
            FlatScalars(inst.operand(2)->type(), scalars);
            const auto val = Get(inst.operand(2));
            for (size_t i = 0; i < scalars.size(); ++i) {
                const Id byteAddr = i ? B.createBinOp(O::OpIAdd, U, baseByte, B.makeUintConstant(uint32_t(i * 4u))) : baseByte;
                const Id wordIdx = B.createBinOp(O::OpShiftRightLogical, U, byteAddr, B.makeUintConstant(2u));
                const Id ptr = B.createOp(O::OpAccessChain, B.makePointer(Sc::StorageBuffer, U), Args{resVar, B.makeIntConstant(0), wordIdx});
                B.createStore(ToWord(val[i], scalars[i]), ptr, access.mask, spv::Scope::Max, access.literal);
            }
            break;
        }
        default: throw std::invalid_argument("Unsupported SPIR-V ResourceWriteOp");
    }
    EndRasterWrite(merge);
}

Vec SpirvWriter::ResourceQuery(const xir::ResourceQueryInst& inst) {
    uint32_t resIdx = 0;
    const Id resVar = ResolveResource(inst.operand(0), resIdx);
    const auto& binding = Plan.Properties[resIdx].Desc;
    switch (inst.op()) {
        case xir::ResourceQueryOp::TEXTURE2D_SIZE: {
            B.addCapability(spv::Capability::ImageQuery);
            const Id tex = B.createLoad(resVar, spv::NoPrecision);
            const Id vecType = B.makeVectorType(U, 2);
            const Id sz = binding.Writable
                              ? B.createUnaryOp(O::OpImageQuerySize, vecType, tex)
                              : B.createBinOp(O::OpImageQuerySizeLod, vecType, tex, B.makeIntConstant(0));
            return {B.createCompositeExtract(sz, U, 0), B.createCompositeExtract(sz, U, 1)};
        }
        case xir::ResourceQueryOp::BYTE_BUFFER_SIZE: {
            const Id words = B.createOp(O::OpArrayLength, U, Args{resVar, B.makeIntConstant(0)});
            return {B.createBinOp(O::OpShiftLeftLogical, U, words, B.makeUintConstant(2u))};
        }
        case xir::ResourceQueryOp::BUFFER_SIZE: {
            const Id words = B.createOp(O::OpArrayLength, U, Args{resVar, B.makeIntConstant(0)});
            const uint32_t strideWords = std::max(1u, binding.ElementStride / 4u);
            return {strideWords == 1u ? words : B.createBinOp(O::OpUDiv, U, words, B.makeUintConstant(strideWords))};
        }
        default: throw std::invalid_argument("Unsupported SPIR-V ResourceQueryOp");
    }
}

Vec SpirvWriter::Atomic(const xir::AtomicInst& inst) {
    const bool isShared = inst.base() && inst.base()->isa<xir::AllocaInst>() &&
                          static_cast<const xir::AllocaInst*>(inst.base())->is_shared();
    const bool isSigned = inst.type()->is_int32();
    const Id sem = B.makeUintConstant(0u);
    const Id valWord = ToWord(GetScalar(inst.value_uses().front()->value()), inst.type());
    using AO = xir::AtomicOp;
    const Id desiredWord = inst.op() == AO::COMPARE_EXCHANGE ? ToWord(GetScalar(inst.value_uses()[1]->value()), inst.type()) : Id{};

    spv::Block* preBlock = B.getBuildPoint();
    spv::Block* merge = (!isShared && Plan.IsPixel() && Plan.UsesDiscard) ? BeginRasterWrite() : nullptr;

    // Backing arrays for Workgroup and StorageBuffer are always unsigned word arrays (`U[]`).
    Id ptr{};
    Id scope{};
    if (isShared) {
        const auto& info = Pointers.at(inst.base());
        std::vector<const xir::Value*> indices;
        for (size_t i = 0; i < inst.index_count(); ++i) indices.push_back(inst.index_uses()[i]->value());
        const auto derived = DerivePointer(info, info.Pointee, indices.data(), indices.size());
        const Id idx = derived.DynamicFlatIndex ? AddU(derived.DynamicFlatIndex, B.makeUintConstant(derived.FlatIndex)) : B.makeUintConstant(derived.FlatIndex);
        ptr = B.createOp(O::OpAccessChain, B.makePointer(Sc::Workgroup, U), Args{derived.Base, idx});
        scope = B.makeUintConstant(uint32_t(spv::Scope::Workgroup));
    } else {
        uint32_t resIdx = 0;
        const Id resVar = ResolveResource(inst.base(), resIdx);
        const auto& binding = Plan.Properties[resIdx].Desc;
        const Id idx = ToUint32(inst.index_uses().front()->value());
        const Id byteAddr = B.createBinOp(O::OpIMul, U, idx, B.makeUintConstant(binding.ElementStride ? binding.ElementStride : 4u));
        const Id wordIdx = B.createBinOp(O::OpShiftRightLogical, U, byteAddr, B.makeUintConstant(2u));
        ptr = B.createOp(O::OpAccessChain, B.makePointer(Sc::StorageBuffer, U), Args{resVar, B.makeIntConstant(0), wordIdx});
        scope = B.makeUintConstant(uint32_t(spv::Scope::Device));
    }

    Id wordResult{};
    if (inst.op() == AO::COMPARE_EXCHANGE) {
        wordResult = B.createOp(O::OpAtomicCompareExchange, U, Args{ptr, scope, sem, sem, desiredWord, valWord});
    } else {
        O op = O::OpAtomicIAdd;
        switch (inst.op()) {
            case AO::FETCH_ADD: op = O::OpAtomicIAdd; break;
            case AO::FETCH_SUB: op = O::OpAtomicISub; break;
            case AO::FETCH_AND: op = O::OpAtomicAnd; break;
            case AO::FETCH_OR: op = O::OpAtomicOr; break;
            case AO::FETCH_XOR: op = O::OpAtomicXor; break;
            case AO::FETCH_MIN: op = isSigned ? O::OpAtomicSMin : O::OpAtomicUMin; break;
            case AO::FETCH_MAX: op = isSigned ? O::OpAtomicSMax : O::OpAtomicUMax; break;
            case AO::EXCHANGE: op = O::OpAtomicExchange; break;
            default: throw std::invalid_argument("Unsupported SPIR-V atomic op");
        }
        wordResult = B.createOp(op, U, Args{ptr, scope, sem, valWord});
    }
    if (merge) {
        spv::Block* writeEnd = B.getBuildPoint();
        EndRasterWrite(merge);
        auto phi = std::make_unique<spv::Instruction>(B.getUniqueId(), U, O::OpPhi);
        phi->addIdOperand(wordResult);
        phi->addIdOperand(writeEnd->getId());
        phi->addIdOperand(B.makeNullConstant(U));
        phi->addIdOperand(preBlock->getId());
        wordResult = phi->getResultId();
        B.getBuildPoint()->addInstruction(std::move(phi));
    }
    return {FromWord(wordResult, inst.type())};
}

Vec SpirvWriter::ThreadGroup(const xir::ThreadGroupInst& inst) {
    using TG = xir::ThreadGroupOp;
    const auto op = inst.op();
    if (::lc::raster::depth_mode(op) != ::lc::raster::Depth::none) {
        if (!FragDepthVar) throw std::runtime_error("Missing FragDepth interface variable");
        const Id depth = GetScalar(inst.operand(0));
        spv::Block* merge = (Plan.IsPixel() && Plan.UsesDiscard) ? BeginRasterWrite() : nullptr;
        B.createStore(depth, FragDepthVar);
        EndRasterWrite(merge);
        return {};
    }
    const Id subgroup = B.makeUintConstant(uint32_t(spv::Scope::Subgroup));
    auto needBasic = [&] { B.addCapability(spv::Capability::GroupNonUniform); };
    auto needVote = [&] { needBasic(); B.addCapability(spv::Capability::GroupNonUniformVote); };
    auto needArith = [&] { needBasic(); B.addCapability(spv::Capability::GroupNonUniformArithmetic); };
    auto needBallot = [&] { needBasic(); B.addCapability(spv::Capability::GroupNonUniformBallot); };
    auto needShuffle = [&] { needBasic(); B.addCapability(spv::Capability::GroupNonUniformShuffle); };

    switch (op) {
        case TG::SHADER_EXECUTION_REORDER: return {};
        case TG::RASTER_QUAD_DDX:
        case TG::RASTER_QUAD_DDY: {
            B.addCapability(spv::Capability::DerivativeControl);
            const auto a = Get(inst.operand(0));
            const O spvOp = op == TG::RASTER_QUAD_DDX ? O::OpDPdxFine : O::OpDPdyFine;
            Vec out;
            for (Id x : a) out.push_back(B.createUnaryOp(spvOp, F, x));
            return out;
        }
        case TG::SYNCHRONIZE_BLOCK: {
            const uint32_t memMask = uint32_t(spv::MemorySemanticsMask::AcquireRelease) |
                                     uint32_t(spv::MemorySemanticsMask::WorkgroupMemory) |
                                     (Plan.HasUavResources() ? uint32_t(spv::MemorySemanticsMask::UniformMemory) : 0u);
            B.createNoResultOp(O::OpControlBarrier, {B.makeUintConstant(uint32_t(spv::Scope::Workgroup)),
                                                     B.makeUintConstant(uint32_t(spv::Scope::Workgroup)),
                                                     B.makeUintConstant(memMask)});
            return {};
        }
        case TG::WARP_IS_FIRST_ACTIVE_LANE:
            needBasic();
            return {B.createOp(O::OpGroupNonUniformElect, Z, Args{subgroup})};
        case TG::WARP_FIRST_ACTIVE_LANE: {
            needBallot();
            const Id ballot = B.createOp(O::OpGroupNonUniformBallot, B.makeVectorType(U, 4), Args{subgroup, B.makeBoolConstant(true)});
            Id res = B.makeUintConstant(0u);
            for (int w = 3; w >= 0; --w) {
                const Id word = B.createCompositeExtract(ballot, U, w);
                const Id bit = B.createBuiltinCall(U, Glsl, GLSLstd450FindILsb, {word});
                const Id idx = w ? B.createBinOp(O::OpIAdd, U, bit, B.makeUintConstant(uint32_t(w * 32))) : bit;
                if (w == 3) res = idx;
                else res = B.createTriOp(O::OpSelect, U, B.createBinOp(O::OpINotEqual, Z, word, B.makeUintConstant(0u)), idx, res);
            }
            return {res};
        }
        case TG::WARP_ACTIVE_ALL:
            needVote();
            return {B.createOp(O::OpGroupNonUniformAll, Z, Args{subgroup, GetScalar(inst.operand(0))})};
        case TG::WARP_ACTIVE_ANY:
            needVote();
            return {B.createOp(O::OpGroupNonUniformAny, Z, Args{subgroup, GetScalar(inst.operand(0))})};
        case TG::WARP_ACTIVE_ALL_EQUAL: {
            needVote();
            const auto a = Get(inst.operand(0));
            Vec out;
            for (Id x : a) out.push_back(B.createOp(O::OpGroupNonUniformAllEqual, Z, Args{subgroup, x}));
            return out;
        }
        case TG::WARP_ACTIVE_BIT_MASK: {
            needBallot();
            const Id ballot = B.createOp(O::OpGroupNonUniformBallot, B.makeVectorType(U, 4), Args{subgroup, GetScalar(inst.operand(0))});
            return {B.createCompositeExtract(ballot, U, 0), B.createCompositeExtract(ballot, U, 1),
                    B.createCompositeExtract(ballot, U, 2), B.createCompositeExtract(ballot, U, 3)};
        }
        case TG::WARP_ACTIVE_COUNT_BITS:
        case TG::WARP_PREFIX_COUNT_BITS: {
            needBallot();
            const Id ballot = B.createOp(O::OpGroupNonUniformBallot, B.makeVectorType(U, 4), Args{subgroup, GetScalar(inst.operand(0))});
            const auto groupOp = op == TG::WARP_ACTIVE_COUNT_BITS ? uint32_t(spv::GroupOperation::Reduce) : uint32_t(spv::GroupOperation::ExclusiveScan);
            return {B.createOp(O::OpGroupNonUniformBallotBitCount, U,
                               std::vector<spv::IdImmediate>{{true, subgroup}, {false, groupOp}, {true, ballot}})};
        }
        case TG::WARP_ACTIVE_BIT_AND:
        case TG::WARP_ACTIVE_BIT_OR:
        case TG::WARP_ACTIVE_BIT_XOR: {
            needArith();
            const auto a = Get(inst.operand(0));
            const Id ty = ScalarType(inst.operand(0)->type()->is_vector() ? inst.operand(0)->type()->element() : inst.operand(0)->type());
            const O spvOp = op == TG::WARP_ACTIVE_BIT_AND ? O::OpGroupNonUniformBitwiseAnd
                            : op == TG::WARP_ACTIVE_BIT_OR ? O::OpGroupNonUniformBitwiseOr
                                                           : O::OpGroupNonUniformBitwiseXor;
            Vec out;
            for (Id x : a) {
                out.push_back(B.createOp(spvOp, ty,
                                         std::vector<spv::IdImmediate>{{true, subgroup}, {false, uint32_t(spv::GroupOperation::Reduce)}, {true, x}}));
            }
            return out;
        }
        case TG::WARP_ACTIVE_SUM:
        case TG::WARP_ACTIVE_PRODUCT:
        case TG::WARP_ACTIVE_MIN:
        case TG::WARP_ACTIVE_MAX:
        case TG::WARP_PREFIX_SUM:
        case TG::WARP_PREFIX_PRODUCT: {
            needArith();
            const auto* elem = inst.operand(0)->type()->is_vector() ? inst.operand(0)->type()->element() : inst.operand(0)->type();
            const bool fp = elem->is_float32();
            const bool si = elem->is_int32();
            const Id ty = ScalarType(elem);
            const bool prefix = op == TG::WARP_PREFIX_SUM || op == TG::WARP_PREFIX_PRODUCT;
            const auto groupOp = prefix ? uint32_t(spv::GroupOperation::ExclusiveScan) : uint32_t(spv::GroupOperation::Reduce);
            O spvOp = O::OpGroupNonUniformIAdd;
            if (op == TG::WARP_ACTIVE_SUM || op == TG::WARP_PREFIX_SUM) spvOp = fp ? O::OpGroupNonUniformFAdd : O::OpGroupNonUniformIAdd;
            else if (op == TG::WARP_ACTIVE_PRODUCT || op == TG::WARP_PREFIX_PRODUCT) spvOp = fp ? O::OpGroupNonUniformFMul : O::OpGroupNonUniformIMul;
            else if (op == TG::WARP_ACTIVE_MIN) spvOp = fp ? O::OpGroupNonUniformFMin : si ? O::OpGroupNonUniformSMin : O::OpGroupNonUniformUMin;
            else spvOp = fp ? O::OpGroupNonUniformFMax : si ? O::OpGroupNonUniformSMax : O::OpGroupNonUniformUMax;
            const auto a = Get(inst.operand(0));
            Vec out;
            for (Id x : a) {
                out.push_back(B.createOp(spvOp, ty,
                                         std::vector<spv::IdImmediate>{{true, subgroup}, {false, groupOp}, {true, x}}));
            }
            return out;
        }
        case TG::WARP_READ_LANE: {
            needShuffle();
            const auto a = Get(inst.operand(0));
            const Id lane = ToUint32(inst.operand(1));
            const auto* elem = inst.operand(0)->type()->is_vector() ? inst.operand(0)->type()->element() : inst.operand(0)->type();
            const Id ty = ScalarType(elem);
            Vec out;
            for (Id x : a) out.push_back(B.createOp(O::OpGroupNonUniformShuffle, ty, Args{subgroup, x, lane}));
            return out;
        }
        case TG::WARP_READ_FIRST_ACTIVE_LANE: {
            needBallot();
            const auto a = Get(inst.operand(0));
            const auto* elem = inst.operand(0)->type()->is_vector() ? inst.operand(0)->type()->element() : inst.operand(0)->type();
            const Id ty = ScalarType(elem);
            Vec out;
            for (Id x : a) out.push_back(B.createOp(O::OpGroupNonUniformBroadcastFirst, ty, Args{subgroup, x}));
            return out;
        }
        default:
            throw std::invalid_argument("Unsupported SPIR-V ThreadGroupOp");
    }
}

Vec SpirvWriter::Call(const xir::CallInst& inst) {
    const auto* callee = inst.callee();
    if (!callee) throw std::invalid_argument("SPIR-V call with null callee");
    if (callee->derived_function_tag() == xir::DerivedFunctionTag::CALLABLE) {
        auto* spvFn = OutlinedFunctions.at(callee);
        Args args;
        std::vector<const xir::Argument*> formals;
        for (const auto* f : callee->arguments()) formals.push_back(f);
        for (size_t i = 0; i < formals.size(); ++i) {
            const auto* formal = formals[i];
            const auto* actual = inst.argument(i);
            if (formal->is_reference()) {
                args.push_back(Pointers.at(actual).Base);
            } else if (formal->is_value()) {
                size_t cursor = 0;
                args.push_back(PackComposite(formal->type(), Get(actual), cursor));
            } else {
                throw std::invalid_argument("Outlined SPIR-V callable received resource argument");
            }
        }
        if (DiscardHelpers.contains(callee) && DiscardedFlag) {
            args.push_back(DiscardedFlag);
        }
        const Id ret = B.createFunctionCall(spvFn, args);
        if (!callee->type()) return {};
        Vec out;
        UnpackComposite(callee->type(), ret, out);
        return out;
    }

    const auto sv = callee->name().value_or("");
    const std::string_view n{sv.data(), sv.size()};
    auto arg = [&](size_t k) { return GetScalar(inst.argument(k)); };
    auto unpack4 = [&](Id vec, Id elemType) {
        return Vec{B.createCompositeExtract(vec, elemType, 0), B.createCompositeExtract(vec, elemType, 1),
                   B.createCompositeExtract(vec, elemType, 2), B.createCompositeExtract(vec, elemType, 3)};
    };
    if (n.starts_with("luciora_load_texel")) {
        uint32_t idx = 0;
        const Id tex = B.createLoad(ResolveResource(inst.argument(0), idx), spv::NoPrecision);
        const Id elemType = ScalarType(Plan.Properties[idx].Desc.Component);
        return unpack4(B.createBinOp(O::OpImageFetch, B.makeVectorType(elemType, 4), tex, arg(1)), elemType);
    }
    if (n.starts_with("luciora_load_subpass")) {
        uint32_t idx = 0;
        const Id tex = B.createLoad(ResolveResource(inst.argument(0), idx), spv::NoPrecision);
        const Id elemType = ScalarType(Plan.Properties[idx].Desc.Component);
        const Id coord = B.makeNullConstant(B.makeVectorType(I, 2));
        return unpack4(B.createBinOp(O::OpImageRead, B.makeVectorType(elemType, 4), tex, coord), elemType);
    }
    if (n.starts_with("luciora_sample2d") || n.starts_with("luciora_samplecube")) {
        uint32_t texIdx = 0, smpIdx = 0;
        const Id image = B.createLoad(ResolveResource(inst.argument(0), texIdx), spv::NoPrecision);
        const Id sampler = B.createLoad(ResolveResource(inst.argument(1), smpIdx), spv::NoPrecision);
        const Id handle = B.createBinOp(O::OpSampledImage, B.makeSampledImageType(B.getTypeId(image), nullptr), image, sampler);
        if (n.starts_with("luciora_sample2d_cmp")) {
            const Id pos = B.createCompositeConstruct(B.makeVectorType(F, 3), {arg(2), arg(3), arg(4)});
            return {B.createTriOp(O::OpImageSampleDrefImplicitLod, F, handle, pos, arg(5))};
        }
        if (n.starts_with("luciora_samplecube")) {
            const Id dir = B.createCompositeConstruct(B.makeVectorType(F, 3), {arg(2), arg(3), arg(4)});
            std::vector<spv::IdImmediate> args{{true, handle}, {true, dir}};
            O op = O::OpImageSampleImplicitLod;
            if (n.starts_with("luciora_samplecube_level")) {
                op = O::OpImageSampleExplicitLod;
                args.emplace_back(false, spv::ImageOperandsMask::Lod);
                args.emplace_back(true, arg(5));
            }
            return unpack4(B.createOp(op, V4, args), F);
        }
        const Id uv = B.createCompositeConstruct(B.makeVectorType(F, 2), {arg(2), arg(3)});
        std::vector<spv::IdImmediate> args{{true, handle}, {true, uv}};
        O op = O::OpImageSampleImplicitLod;
        if (n.starts_with("luciora_sample2d_grad")) {
            op = O::OpImageSampleExplicitLod;
            args.emplace_back(false, spv::ImageOperandsMask::Grad);
            args.emplace_back(true, B.createCompositeConstruct(B.makeVectorType(F, 2), {arg(4), arg(5)}));
            args.emplace_back(true, B.createCompositeConstruct(B.makeVectorType(F, 2), {arg(6), arg(7)}));
        } else if (n.starts_with("luciora_sample2d_level")) {
            op = O::OpImageSampleExplicitLod;
            args.emplace_back(false, spv::ImageOperandsMask::Lod);
            args.emplace_back(true, arg(4));
        }
        return unpack4(B.createOp(op, V4, args), F);
    }
    throw std::invalid_argument("Unknown SPIR-V external callable: " + std::string(n));
}

Id SpirvWriter::EmitIsHelperInvocation() {
    // RadRay creates a Vulkan 1.2 device without VK_EXT_shader_demote_to_helper_invocation.
    // Emulate demote via core BuiltIn::HelperInvocation plus a per-invocation discarded flag.
    if (!HelperInvocationVar) throw std::runtime_error("Missing HelperInvocation interface variable");
    const Id edgeHelper = B.createLoad(HelperInvocationVar, spv::NoPrecision);
    if (!DiscardedFlag) return edgeHelper;
    const Id discarded = B.createBinOp(O::OpINotEqual, Z, B.createLoad(DiscardedFlag, spv::NoPrecision), B.makeUintConstant(0u));
    return B.createBinOp(O::OpLogicalOr, Z, edgeHelper, discarded);
}

spv::Block* SpirvWriter::BeginRasterWrite() {
    const Id helper = EmitIsHelperInvocation();
    auto* write = CreateBlock(CurrentSpvFn);
    auto* done = CreateBlock(CurrentSpvFn);
    auto merge = std::make_unique<spv::Instruction>(O::OpSelectionMerge);
    merge->reserveOperands(2);
    merge->addIdOperand(done->getId());
    merge->addImmediateOperand(spv::SelectionControlMask::MaskNone);
    B.getBuildPoint()->addInstruction(std::move(merge));
    B.createConditionalBranch(helper, done, write);
    B.setBuildPoint(write);
    return done;
}

void SpirvWriter::EndRasterWrite(spv::Block* merge) {
    if (!merge) return;
    B.createBranch(false, merge);
    B.setBuildPoint(merge);
}

void SpirvWriter::DeclareInterface(spv::Instruction* entry, const std::vector<const xir::Function*>& postOrder) {
    auto variable = [&](Id type, Sc sc, const char* name) {
        const Id id = B.createVariable(spv::NoPrecision, sc, type, name);
        entry->addIdOperand(id);
        return id;
    };

    for (const auto bi : SpirvPlan.BuiltIns) {
        switch (bi) {
            case RhiSpirvBuiltIn::GlobalInvocationId:
                GlobalInvocation = variable(B.makeVectorType(U, 3), Sc::Input, "GlobalInvocationId");
                B.addDecoration(GlobalInvocation, D::BuiltIn, int(spv::BuiltIn::GlobalInvocationId));
                break;
            case RhiSpirvBuiltIn::LocalInvocationId:
                LocalInvocation = variable(B.makeVectorType(U, 3), Sc::Input, "LocalInvocationId");
                B.addDecoration(LocalInvocation, D::BuiltIn, int(spv::BuiltIn::LocalInvocationId));
                break;
            case RhiSpirvBuiltIn::WorkgroupId:
                WorkgroupId = variable(B.makeVectorType(U, 3), Sc::Input, "WorkgroupId");
                B.addDecoration(WorkgroupId, D::BuiltIn, int(spv::BuiltIn::WorkgroupId));
                break;
            case RhiSpirvBuiltIn::SubgroupSize:
                B.addCapability(spv::Capability::GroupNonUniform);
                SubgroupSizeVar = variable(U, Sc::Input, "SubgroupSize");
                B.addDecoration(SubgroupSizeVar, D::BuiltIn, int(spv::BuiltIn::SubgroupSize));
                break;
            case RhiSpirvBuiltIn::SubgroupLocalInvocationId:
                B.addCapability(spv::Capability::GroupNonUniform);
                SubgroupLocalIdVar = variable(U, Sc::Input, "SubgroupLocalInvocationId");
                B.addDecoration(SubgroupLocalIdVar, D::BuiltIn, int(spv::BuiltIn::SubgroupLocalInvocationId));
                break;
            case RhiSpirvBuiltIn::FrontFacing:
                FrontFaceVar = variable(Z, Sc::Input, "FrontFacing");
                B.addDecoration(FrontFaceVar, D::BuiltIn, int(spv::BuiltIn::FrontFacing));
                break;
            case RhiSpirvBuiltIn::InstanceIndex:
                BaseInstanceVar = variable(I, Sc::Input, "InstanceIndex");
                B.addDecoration(BaseInstanceVar, D::BuiltIn, int(spv::BuiltIn::InstanceIndex));
                break;
            case RhiSpirvBuiltIn::PrimitiveId:
                PrimitiveIdVar = variable(I, Sc::Input, "PrimitiveId");
                B.addDecoration(PrimitiveIdVar, D::BuiltIn, int(spv::BuiltIn::PrimitiveId));
                break;
            case RhiSpirvBuiltIn::BaryCoordKHR:
                B.addExtension("SPV_KHR_fragment_shader_barycentric");
                B.addCapability(spv::Capability::FragmentBarycentricKHR);
                BaryCoordVar = variable(B.makeVectorType(F, 3), Sc::Input, "BaryCoordKHR");
                B.addDecoration(BaryCoordVar, D::BuiltIn, int(spv::BuiltIn::BaryCoordKHR));
                break;
            default: break;
        }
    }

    if (!Plan.IsCompute()) {
        for (bool input : {true, false}) {
            for (const auto& attr : input ? Plan.Inputs : Plan.Outputs) {
                if (input && attr.Location == FrontFacing && FrontFaceVar) {
                    Inputs[attr.Location] = FrontFaceVar;
                    continue;
                }
                if (input && attr.Location == InstanceIndex && BaseInstanceVar) {
                    Inputs[attr.Location] = BaseInstanceVar;
                    continue;
                }
                Id type = attr.Location == FrontFacing ? Z : ScalarType(attr.Component);
                if (attr.Width != 1u) type = B.makeVectorType(type, int(attr.Width));
                const Id id = variable(type, input ? Sc::Input : Sc::Output, nullptr);
                (input ? Inputs : Outputs)[attr.Location] = id;
                if (input && attr.Location == FrontFacing) FrontFaceVar = id;
                if (input && attr.Location == InstanceIndex) BaseInstanceVar = id;
                if (attr.Location < Position) {
                    B.addDecoration(id, D::Location, int(attr.Location));
                    if (Plan.IsPixel() && input) {
                        if (attr.Mode == Interpolation::Constant || attr.Component != Scalar::Float)
                            B.addDecoration(id, D::Flat);
                        else if (attr.Mode == Interpolation::LinearNoperspective)
                            B.addDecoration(id, D::NoPerspective);
                    }
                } else {
                    B.addDecoration(id, D::BuiltIn,
                                    int(attr.Location == Position        ? spv::BuiltIn::Position
                                        : attr.Location == VertexIndex   ? spv::BuiltIn::VertexIndex
                                        : attr.Location == InstanceIndex ? spv::BuiltIn::InstanceIndex
                                        : attr.Location == FrontFacing   ? spv::BuiltIn::FrontFacing
                                                                         : spv::BuiltIn::FragCoord));
                }
            }
        }
        if (Plan.IsPixel() && Plan.DepthMode != RhiDepthMode::None) {
            FragDepthVar = variable(F, Sc::Output, "FragDepth");
            B.addDecoration(FragDepthVar, D::BuiltIn, int(spv::BuiltIn::FragDepth));
        }
        if (Plan.IsPixel() && Plan.UsesDiscard) {
            HelperInvocationVar = variable(Z, Sc::Input, "HelperInvocation");
            B.addDecoration(HelperInvocationVar, D::BuiltIn, int(spv::BuiltIn::HelperInvocation));
        }
    }

    // Declare Workgroup shared memory globals across reachable functions.
    for (const auto* f : postOrder) {
        const auto* def = const_cast<xir::Function*>(f)->definition();
        if (!def) continue;
        def->traverse_instructions([&](const xir::Instruction* inst) {
            if (inst->derived_instruction_tag() != xir::DerivedInstructionTag::ALLOCA) return;
            const auto* allocaInst = static_cast<const xir::AllocaInst*>(inst);
            if (!allocaInst->is_shared()) return;
            const uint32_t count = FlatCount(allocaInst->type());
            const Id arrType = B.makeArrayType(U, B.makeUintConstant(count), 4);
            const Id var = variable(arrType, Sc::Workgroup, nullptr);
            SharedVars.emplace(allocaInst, var);
        });
    }

    std::map<uint32_t, const RhiSpirvBufferLayoutPlan*> bufLayouts;
    for (const auto& bl : SpirvPlan.BufferLayouts) bufLayouts.emplace(bl.PropertyIndex, &bl);

    Resources.resize(Plan.Properties.size());
    ResourceTypes.resize(Plan.Properties.size());
    for (size_t idx = 0; idx < Plan.Properties.size(); ++idx) {
        const auto& prop = Plan.Properties[idx];
        const auto& r = prop.Desc;
        Id id{};
        if (r.Kind == Resource::Texture || r.Kind == Resource::Texel) {
            const auto view = ViewType(r);
            const auto dim = view == lc::Type::custom("SubpassInputView") ? spv::Dim::SubpassData
                             : view == lc::Type::custom("TexelBufferView") ? spv::Dim::Buffer
                             : view == lc::Type::custom("TexCubeView")     ? spv::Dim::Cube
                                                                           : spv::Dim::Dim2D;
            if (r.Attachment) B.addCapability(spv::Capability::InputAttachment);
            if (r.Kind == Resource::Texel) B.addCapability(spv::Capability::SampledBuffer);
            if (r.Writable && (prop.Written || Plan.UsesStorageImageWriteWithoutFormat)) {
                B.addCapability(spv::Capability::StorageImageWriteWithoutFormat);
            }
            if (r.Writable && (prop.Read || Plan.UsesStorageImageReadWithoutFormat)) {
                B.addCapability(spv::Capability::StorageImageReadWithoutFormat);
            }
            const Id sampledType = ScalarType(r.Component);
            const int sampled = r.Attachment || r.Writable ? 2 : 1;
            Id type = B.makeImageType(sampledType, dim, r.Comparison, r.Shape == ImageShape::Array, false, sampled, spv::ImageFormat::Unknown, nullptr);
            ResourceTypes[idx] = type;
            id = variable(type, Sc::UniformConstant, r.Name.c_str());
            if (r.Attachment) B.addDecoration(id, D::InputAttachmentIndex, int(*r.Attachment));
        } else if (r.Kind == Resource::Sampler) {
            const Id type = B.makeSamplerType(nullptr);
            ResourceTypes[idx] = type;
            id = variable(type, Sc::UniformConstant, r.Name.c_str());
        } else {
            const bool uniform = r.Kind == Resource::Uniform || r.Kind == Resource::Push;
            const Id array = uniform ? B.makeArrayType(B.makeVectorType(U, 4), B.makeUintConstant((r.Bytes + 15u) / 16u), 16) : B.makeRuntimeArray(U);
            B.addDecoration(array, D::ArrayStride, uniform ? 16 : 4);
            Id block = B.makeStructType({array}, {}, r.Name.c_str());
            B.addDecoration(block, D::Block);
            B.addMemberDecoration(block, 0, D::Offset, 0);
            if (!uniform) {
                const auto it = bufLayouts.find(uint32_t(idx));
                if (it != bufLayouts.end()) {
                    if (it->second->NonWritable) B.addMemberDecoration(block, 0, D::NonWritable);
                    if (it->second->Coherent) B.addMemberDecoration(block, 0, D::Coherent);
                } else if (!r.Writable) {
                    B.addMemberDecoration(block, 0, D::NonWritable);
                }
            }
            const Sc sc = r.Kind == Resource::Push ? Sc::PushConstant : uniform ? Sc::Uniform : Sc::StorageBuffer;
            ResourceTypes[idx] = block;
            id = variable(block, sc, r.Name.c_str());
        }
        Resources[idx] = id;
        if (r.Kind != Resource::Push) {
            B.addDecoration(id, D::DescriptorSet, int(r.Set));
            B.addDecoration(id, D::Binding, int(r.Slot));
        }
    }
}

spv::Block* SpirvWriter::PhysicalBlock(const CFPlan::Target& target) const {
    if (target.kind == CFPlan::Target::Kind::XIR_BLOCK) return BlockEntry.at(target.xir_block);
    return SyntheticBlocks.at(target.synthetic_index);
}

spv::Block* SpirvWriter::CreateBlock(spv::Function* fn) {
    auto* block = new spv::Block(B.getUniqueId(), *fn);
    fn->addBlock(block);
    return block;
}

void SpirvWriter::PredeclarePhis(const xir::FunctionDefinition* def) {
    (void)def;
    for (const auto& phiPlan : FlowPlan->phi_plans()) {
        const auto* phi = phiPlan.instruction;
        DeferredPhi deferred{};
        FlatScalars(phi->type(), deferred.Scalars);
        for (const auto& incoming : phiPlan.incomings) {
            for (const size_t synIdx : incoming.forwarding_synthetic_indices) {
                if (deferred.ForwardingNodeIndices.contains(synIdx)) continue;
                const size_t nodeIdx = deferred.Nodes.size();
                deferred.ForwardingNodeIndices.emplace(synIdx, nodeIdx);
                DeferredPhiNode node{};
                node.Block = SyntheticBlocks.at(synIdx);
                deferred.Nodes.push_back(std::move(node));
            }
        }
        deferred.ResultNodeIndex = deferred.Nodes.size();
        {
            DeferredPhiNode node{};
            node.Block = PhysicalBlock(phiPlan.result_target);
            deferred.Nodes.push_back(std::move(node));
        }

        auto addForwarded = [&](size_t parentIdx, size_t childIdx, size_t order) {
            auto& parent = deferred.Nodes[parentIdx];
            for (const auto& inc : parent.Incomings) {
                if (inc.ChildNodeIndex == childIdx) return;
            }
            DeferredPhiNodeIncoming inc{};
            inc.Order = order;
            inc.ChildNodeIndex = childIdx;
            parent.Incomings.push_back(std::move(inc));
        };
        for (size_t incIdx = 0; incIdx < phiPlan.incomings.size(); ++incIdx) {
            const auto& incPlan = phiPlan.incomings[incIdx];
            size_t firstNode = deferred.ResultNodeIndex;
            if (!incPlan.forwarding_synthetic_indices.empty()) {
                firstNode = deferred.ForwardingNodeIndices.at(incPlan.forwarding_synthetic_indices.front());
            }
            DeferredPhiNodeIncoming inc{};
            inc.Order = incIdx;
            inc.LogicalValue = incPlan.value;
            inc.LogicalPredecessor = incPlan.predecessor;
            deferred.Nodes[firstNode].Incomings.push_back(std::move(inc));
            for (size_t p = 1; p < incPlan.forwarding_synthetic_indices.size(); ++p) {
                addForwarded(deferred.ForwardingNodeIndices.at(incPlan.forwarding_synthetic_indices[p]),
                             deferred.ForwardingNodeIndices.at(incPlan.forwarding_synthetic_indices[p - 1]),
                             incIdx);
            }
            if (!incPlan.forwarding_synthetic_indices.empty()) {
                addForwarded(deferred.ResultNodeIndex,
                             deferred.ForwardingNodeIndices.at(incPlan.forwarding_synthetic_indices.back()),
                             incIdx);
            }
        }

        Vec resultIds;
        resultIds.reserve(deferred.Scalars.size());
        for (auto& node : deferred.Nodes) {
            const auto layout = ::lc::spirv::plan_spirv_phi_instruction(node.Incomings.size());
            if (!layout.succeeded()) throw std::runtime_error(std::string(layout.diagnostic.data(), layout.diagnostic.size()));
            std::stable_sort(node.Incomings.begin(), node.Incomings.end(),
                             [](const auto& a, const auto& b) { return a.Order < b.Order; });
            node.Instructions.reserve(deferred.Scalars.size());
            for (const auto* s : deferred.Scalars) {
                auto inst = std::make_unique<spv::Instruction>(B.getUniqueId(), ScalarType(s), O::OpPhi);
                inst->reserveOperands(layout.operand_word_count);
                node.Instructions.push_back(inst.get());
                node.Block->addInstruction(std::move(inst));
            }
        }
        for (const auto* op : deferred.Nodes.at(deferred.ResultNodeIndex).Instructions) {
            resultIds.push_back(op->getResultId());
        }
        auto [it, inserted] = DeferredPhis.emplace(phi, std::move(deferred));
        if (!inserted) throw std::runtime_error("SPIR-V Phi predeclared twice");
        Values.emplace(phi, std::move(resultIds));

        for (size_t nodeIdx = 0; nodeIdx < it->second.Nodes.size(); ++nodeIdx) {
            const auto& node = it->second.Nodes[nodeIdx];
            for (size_t incIdx = 0; incIdx < node.Incomings.size(); ++incIdx) {
                const auto& inc = node.Incomings[incIdx];
                if (!inc.LogicalPredecessor) continue;
                PhiRefsByPred[inc.LogicalPredecessor].push_back({phi, nodeIdx, incIdx});
            }
        }
    }
}

void SpirvWriter::ResolvePhiIncomings(const xir::BasicBlock* pred) {
    auto it = PhiRefsByPred.find(pred);
    if (it == PhiRefsByPred.end()) return;
    for (const auto& ref : it->second) {
        auto& deferred = DeferredPhis.at(ref.Phi);
        auto& inc = deferred.Nodes.at(ref.NodeIndex).Incomings.at(ref.IncomingIndex);
        inc.ResolvedValues = Get(inc.LogicalValue);
        inc.ResolvedPredecessor = B.getBuildPoint()->getId();
        inc.Resolved = true;
    }
}

void SpirvWriter::FinalizePhis() {
    for (const auto& phiPlan : FlowPlan->phi_plans()) {
        auto& deferred = DeferredPhis.at(phiPlan.instruction);
        for (auto& node : deferred.Nodes) {
            const auto layout = ::lc::spirv::plan_spirv_phi_instruction(node.Incomings.size());
            if (!layout.succeeded()) throw std::runtime_error(std::string(layout.diagnostic.data(), layout.diagnostic.size()));
            for (size_t lane = 0; lane < deferred.Scalars.size(); ++lane) {
                auto* op = node.Instructions[lane];
                op->clearOperands();
                for (const auto& inc : node.Incomings) {
                    Id val{};
                    Id predId{};
                    if (inc.ChildNodeIndex != kInvalidPhiNode) {
                        const auto& child = deferred.Nodes.at(inc.ChildNodeIndex);
                        val = child.Instructions[lane]->getResultId();
                        predId = child.Block->getId();
                    } else {
                        if (!inc.Resolved) throw std::runtime_error("Unresolved SPIR-V Phi incoming edge");
                        val = inc.ResolvedValues.at(lane);
                        predId = inc.ResolvedPredecessor;
                    }
                    op->addIdOperand(val);
                    op->addIdOperand(predId);
                }
            }
        }
    }
}

void SpirvWriter::EmitLoopMerge(const CFPlan::LoopRegion& region) {
    auto* cont = PhysicalBlock(region.continue_target);
    auto* merge = PhysicalBlock(region.merge_target);
    const auto mask = FlowOpt ? FlowOpt->loop_control(region.instruction).mask : spv::LoopControlMask::MaskNone;
    B.createLoopMerge(merge, cont, mask, {});
}

void SpirvWriter::EmitInstruction(const xir::Instruction* inst) {
    using Tag = xir::DerivedInstructionTag;
    switch (inst->derived_instruction_tag()) {
        case Tag::ALLOCA:
        case Tag::PHI:
        case Tag::ASSUME:
            break;
        case Tag::GEP: {
            auto* gep = static_cast<const xir::GEPInst*>(inst);
            std::vector<const xir::Value*> indices;
            indices.reserve(gep->index_count());
            for (size_t i = 0; i < gep->index_count(); ++i) indices.push_back(gep->index(i));
            const auto& base = Pointers.at(gep->base());
            Pointers.emplace(gep, DerivePointer(base, base.Pointee, indices.data(), indices.size()));
            break;
        }
        case Tag::LOAD:
            Values.emplace(inst, LoadPointer(Pointers.at(static_cast<const xir::LoadInst*>(inst)->variable())));
            break;
        case Tag::STORE: {
            auto* st = static_cast<const xir::StoreInst*>(inst);
            StorePointer(Pointers.at(st->variable()), Get(st->value()));
            break;
        }
        case Tag::CALL: {
            auto vals = Call(*static_cast<const xir::CallInst*>(inst));
            if (inst->type()) Values.emplace(inst, std::move(vals));
            break;
        }
        case Tag::CAST:
            Values.emplace(inst, Cast(*static_cast<const xir::CastInst*>(inst)));
            break;
        case Tag::ARITHMETIC: {
            auto vals = Arithmetic(*static_cast<const xir::ArithmeticInst*>(inst));
            if (!Pointers.contains(inst)) Values.emplace(inst, std::move(vals));
            break;
        }
        case Tag::RESOURCE_READ: {
            auto vals = ResourceRead(*static_cast<const xir::ResourceReadInst*>(inst));
            if (!Pointers.contains(inst)) Values.emplace(inst, std::move(vals));
            break;
        }
        case Tag::RESOURCE_WRITE:
            ResourceWrite(*static_cast<const xir::ResourceWriteInst*>(inst));
            break;
        case Tag::RESOURCE_QUERY:
            Values.emplace(inst, ResourceQuery(*static_cast<const xir::ResourceQueryInst*>(inst)));
            break;
        case Tag::ATOMIC:
            Values.emplace(inst, Atomic(*static_cast<const xir::AtomicInst*>(inst)));
            break;
        case Tag::THREAD_GROUP: {
            auto vals = ThreadGroup(*static_cast<const xir::ThreadGroupInst*>(inst));
            if (inst->type()) Values.emplace(inst, std::move(vals));
            break;
        }
        case Tag::IF: {
            auto* branch = static_cast<const xir::IfInst*>(inst);
            const auto& region = FlowPlan->if_region(branch);
            const Id cond = GetScalar(branch->condition());
            auto* trueTarget = PhysicalBlock(region.true_target);
            auto* falseTarget = PhysicalBlock(region.false_target);
            auto* mergeTarget = PhysicalBlock(region.merge_target);
            if (region.emit_selection_merge) {
                auto merge = std::make_unique<spv::Instruction>(O::OpSelectionMerge);
                merge->reserveOperands(2);
                merge->addIdOperand(mergeTarget->getId());
                merge->addImmediateOperand(spv::SelectionControlMask::MaskNone);
                B.getBuildPoint()->addInstruction(std::move(merge));
            }
            B.createConditionalBranch(cond, trueTarget, falseTarget);
            break;
        }
        case Tag::LOOP: {
            auto* loop = static_cast<const xir::LoopInst*>(inst);
            const auto& region = FlowPlan->loop_region(loop);
            B.createBranch(false, PhysicalBlock(region.entry_target));
            break;
        }
        case Tag::SIMPLE_LOOP: {
            auto* loop = static_cast<const xir::SimpleLoopInst*>(inst);
            const auto& region = FlowPlan->simple_loop_region(loop);
            auto* header = SyntheticBlocks.at(region.header_synthetic_index);
            auto* cont = SyntheticBlocks.at(region.continue_synthetic_index);
            auto* body = BlockEntry.at(region.body);
            auto* merge = PhysicalBlock(region.merge_target);
            auto* ownerTail = B.getBuildPoint();
            B.createBranch(false, header);
            B.setBuildPoint(header);
            const auto mask = FlowOpt ? FlowOpt->loop_control(loop).mask : spv::LoopControlMask::MaskNone;
            B.createLoopMerge(merge, cont, mask, {});
            B.createBranch(false, body);
            B.setBuildPoint(cont);
            B.createBranch(false, header);
            B.setBuildPoint(ownerTail);
            break;
        }
        case Tag::SWITCH: {
            auto* sw = static_cast<const xir::SwitchInst*>(inst);
            const auto& region = FlowPlan->switch_region(sw);
            Id selector = GetScalar(sw->value());
            const auto* selectorType = sw->value()->type();
            const auto layout = ::lc::spirv::plan_spirv_switch_instruction(selectorType, sw->case_count());
            if (!layout.succeeded()) throw std::runtime_error(std::string(layout.diagnostic.data(), layout.diagnostic.size()));
            uint32_t selectorBits = layout.selector_bit_width;
            if (selectorType->is_bool()) {
                selector = B.createTriOp(O::OpSelect, U, selector, B.makeUintConstant(1u), B.makeUintConstant(0u));
                selectorBits = 32u;
            }
            auto* logicalHeader = B.getBuildPoint();
            auto* physicalHeader = logicalHeader;
            if (region.loop_wrapped) {
                auto* dispatch = SyntheticBlocks.at(region.dispatch_synthetic_index);
                auto* cont = SyntheticBlocks.at(region.continue_synthetic_index);
                auto* loopMerge = PhysicalBlock(region.loop_merge_target);
                B.createLoopMerge(loopMerge, cont, spv::LoopControlMask::MaskNone, {});
                B.createBranch(false, dispatch);
                B.setBuildPoint(dispatch);
                physicalHeader = dispatch;
            }
            auto* mergeTarget = PhysicalBlock(region.merge_target);
            auto* defaultTarget = PhysicalBlock(region.default_target);
            auto selMerge = std::make_unique<spv::Instruction>(O::OpSelectionMerge);
            selMerge->reserveOperands(2);
            selMerge->addIdOperand(mergeTarget->getId());
            selMerge->addImmediateOperand(spv::SelectionControlMask::MaskNone);
            B.getBuildPoint()->addInstruction(std::move(selMerge));

            auto swInst = std::make_unique<spv::Instruction>(O::OpSwitch);
            swInst->reserveOperands(layout.operand_word_count);
            swInst->addIdOperand(selector);
            swInst->addIdOperand(defaultTarget->getId());
            std::vector<spv::Block*> targets{defaultTarget};
            for (const size_t caseIdx : region.case_operand_order) {
                const uint64_t literal = sw->case_value(caseIdx);
                uint32_t lowWord = uint32_t(literal);
                if (selectorType->is_int() && selectorBits < 32u) {
                    const uint32_t signBit = 1u << (selectorBits - 1u);
                    lowWord = (lowWord ^ signBit) - signBit;
                }
                swInst->addImmediateOperand(lowWord);
                if (selectorBits == 64u) swInst->addImmediateOperand(uint32_t(literal >> 32u));
                auto* caseTarget = PhysicalBlock(region.case_targets[caseIdx]);
                swInst->addIdOperand(caseTarget->getId());
                if (std::find(targets.begin(), targets.end(), caseTarget) == targets.end()) targets.push_back(caseTarget);
            }
            physicalHeader->addInstruction(std::move(swInst));
            for (auto* target : targets) target->addPredecessor(physicalHeader);
            if (region.loop_wrapped) B.setBuildPoint(logicalHeader);
            break;
        }
        case Tag::BRANCH:
        case Tag::BREAK:
        case Tag::CONTINUE: {
            const auto target = FlowPlan->edge_target(inst);
            if (const auto* loop = FlowPlan->loop_with_prepare(inst->parent_block())) {
                if (PreemittedLoopMergePrepare != inst->parent_block()) EmitLoopMerge(*loop);
            }
            B.createBranch(false, PhysicalBlock(target));
            break;
        }
        case Tag::CONDITIONAL_BRANCH: {
            auto* br = static_cast<const xir::ConditionalBranchInst*>(inst);
            const auto& targets = FlowPlan->conditional_branch_targets(br);
            const Id cond = GetScalar(br->condition());
            if (const auto* loop = FlowPlan->loop_with_prepare(br->parent_block())) {
                if (PreemittedLoopMergePrepare != br->parent_block()) EmitLoopMerge(*loop);
            }
            B.createConditionalBranch(cond, PhysicalBlock(targets[0]), PhysicalBlock(targets[1]));
            break;
        }
        case Tag::RASTER_DISCARD:
            if (DiscardedFlag) B.createStore(B.makeUintConstant(1u), DiscardedFlag);
            if (CurrentFn->derived_function_tag() == xir::DerivedFunctionTag::CALLABLE) {
                // Return demoted lane to the quad merge so subsequent derivatives remain valid.
                if (!B.getBuildPoint()->isTerminated()) B.makeReturn(false);
            } else {
                if (!B.getBuildPoint()->isTerminated()) B.makeStatementTerminator(O::OpKill, "kill");
            }
            break;
        case Tag::RETURN: {
            auto* ret = static_cast<const xir::ReturnInst*>(inst);
            if (CurrentFn->derived_function_tag() == xir::DerivedFunctionTag::CALLABLE) {
                if (ret->return_value()) {
                    size_t cursor = 0;
                    const Id packed = PackComposite(CurrentFn->type(), Get(ret->return_value()), cursor);
                    if (!B.getBuildPoint()->isTerminated()) B.makeReturn(false, packed);
                } else {
                    if (!B.getBuildPoint()->isTerminated()) B.makeReturn(false);
                }
                break;
            }
            if (Plan.IsPixel() && Plan.UsesDiscard && DiscardedFlag) {
                // Defer OpKill until after all quad derivatives and helper-guarded writes complete.
                const Id isDiscarded = B.createBinOp(O::OpINotEqual, Z, B.createLoad(DiscardedFlag, spv::NoPrecision), B.makeUintConstant(0u));
                auto* killBlock = CreateBlock(CurrentSpvFn);
                auto* keepBlock = CreateBlock(CurrentSpvFn);
                auto merge = std::make_unique<spv::Instruction>(O::OpSelectionMerge);
                merge->reserveOperands(2);
                merge->addIdOperand(keepBlock->getId());
                merge->addImmediateOperand(spv::SelectionControlMask::MaskNone);
                B.getBuildPoint()->addInstruction(std::move(merge));
                B.createConditionalBranch(isDiscarded, killBlock, keepBlock);
                B.setBuildPoint(killBlock);
                B.makeStatementTerminator(O::OpKill, "kill");
                B.setBuildPoint(keepBlock);
            }
            if (!Plan.IsCompute() && ret->return_value()) {
                const auto retVals = Get(ret->return_value());
                const auto* retType = CurrentFn->type();
                auto storeOutput = [&](uint32_t loc, const lc::Type* mType, uint32_t offset) {
                    const uint32_t width = TypeWidth(mType);
                    const Id elem = ScalarType(mType->is_vector() ? mType->element() : mType);
                    Id value{};
                    if (width == 1u) {
                        value = retVals.at(offset);
                    } else {
                        Args lanes;
                        for (uint32_t c = 0; c < width; ++c) lanes.push_back(retVals.at(offset + c));
                        value = B.createCompositeConstruct(B.makeVectorType(elem, int(width)), lanes);
                    }
                    B.createStore(value, Outputs.at(loc));
                };
                if (retType->is_structure()) {
                    uint32_t offset = 0;
                    for (size_t i = 0; i < retType->members().size(); ++i) {
                        storeOutput(Plan.OutputMemberToLocation.at(uint32_t(i)), retType->members()[i], offset);
                        offset += TypeWidth(retType->members()[i]);
                    }
                } else {
                    storeOutput(Plan.OutputMemberToLocation.at(0u), retType, 0u);
                }
            }
            if (!B.getBuildPoint()->isTerminated()) B.makeStatementTerminator(O::OpReturn, "return");
            break;
        }
        case Tag::UNREACHABLE:
            if (!B.getBuildPoint()->isTerminated()) B.makeStatementTerminator(O::OpUnreachable, "unreachable");
            break;
        default:
            throw std::invalid_argument("Unsupported XIR instruction in SPIR-V: " + std::to_string(int(inst->derived_instruction_tag())));
    }
}

void SpirvWriter::EmitFunctionBody(const xir::FunctionDefinition* def, spv::Function* spvFn, bool isEntry) {
    CurrentFn = def;
    CurrentSpvFn = spvFn;
    DiscardedFlag = spv::NoResult;
    CurrentBlock = nullptr;
    PreemittedLoopMergePrepare = nullptr;
    BlockEntry.clear();
    BlockTail.clear();
    SyntheticBlocks.clear();
    EmittedBlocks.clear();
    DeferredPhis.clear();
    PhiRefsByPred.clear();
    Values.clear();
    Pointers.clear();

    spv::Block* entryBlock = spvFn->getEntryBlock();
    B.setBuildPoint(entryBlock);

    if (isEntry) {
        if (Plan.StageInputArg) {
            Pointers.emplace(Plan.StageInputArg, PtrInfo{.Storage = PtrInfo::Kind::StageInput, .Pointee = Plan.StageInputArg->type()});
        }
        for (const auto& [arg, idx] : Plan.ArgBindings) {
            if (Plan.Properties[idx].Desc.Kind == Resource::Uniform || Plan.Properties[idx].Desc.Kind == Resource::Push) {
                Pointers.emplace(arg, PtrInfo{.Storage = PtrInfo::Kind::CBuffer, .ResourceIndex = idx, .ProvenAlignment = 16u, .Pointee = arg->type()});
            }
        }
    } else {
        std::vector<const xir::Argument*> formals;
        for (const auto* f : def->arguments()) formals.push_back(f);
        for (size_t i = 0; i < formals.size(); ++i) {
            const auto* formal = formals[i];
            const Id param = spvFn->getParamId(int(i));
            if (formal->is_reference()) {
                Pointers.emplace(formal, PtrInfo{.Storage = PtrInfo::Kind::Local, .Base = param, .Pointee = formal->type()});
            } else if (formal->is_value()) {
                Vec flat;
                UnpackComposite(formal->type(), param, flat);
                Values.emplace(formal, std::move(flat));
            }
        }
        if (DiscardHelpers.contains(def)) {
            DiscardedFlag = spvFn->getParamId(int(formals.size()));
        }
    }

    for (const auto& [allocaInst, varId] : SharedVars) {
        Pointers.emplace(allocaInst, PtrInfo{.Storage = PtrInfo::Kind::Shared, .Base = varId, .Pointee = allocaInst->type()});
    }

    FlowPlan = std::make_unique<CFPlan>(CFPlan::create(def));
    FlowOpt = std::make_unique<CFOptPlan>(CFOptPlan::create(def));

    BlockEntry.emplace(def->body_block(), entryBlock);
    BlockTail.emplace(def->body_block(), entryBlock);
    for (const auto& bp : FlowPlan->blocks()) {
        if (bp.block == def->body_block()) continue;
        auto* physical = CreateBlock(spvFn);
        BlockEntry.emplace(bp.block, physical);
        BlockTail.emplace(bp.block, physical);
    }
    SyntheticBlocks.reserve(FlowPlan->synthetic_blocks().size());
    for (size_t i = 0; i < FlowPlan->synthetic_blocks().size(); ++i) {
        SyntheticBlocks.push_back(CreateBlock(spvFn));
    }

    // Hoist local function-scope allocas to the entry block for SPIR-V validity.
    B.setBuildPoint(entryBlock);
    for (const auto& bp : FlowPlan->blocks()) {
        for (auto* inst : bp.block->instructions()) {
            if (inst->derived_instruction_tag() != xir::DerivedInstructionTag::ALLOCA) continue;
            const auto* allocaInst = static_cast<const xir::AllocaInst*>(inst);
            if (allocaInst->is_shared()) continue;
            const uint32_t count = FlatCount(allocaInst->type());
            const Id arrType = B.makeArrayType(U, B.makeUintConstant(count), 4);
            const Id var = B.createVariable(spv::NoPrecision, Sc::Function, arrType, nullptr);
            Pointers.emplace(allocaInst, PtrInfo{.Storage = PtrInfo::Kind::Local, .Base = var, .Pointee = allocaInst->type()});
        }
    }
    if (isEntry && Plan.IsPixel() && Plan.UsesDiscard) {
        DiscardedFlag = B.createVariable(spv::NoPrecision, Sc::Function, U, "discarded");
        B.createStore(B.makeUintConstant(0u), DiscardedFlag);
    }

    PredeclarePhis(def);

    for (const auto& syn : FlowPlan->synthetic_blocks()) {
        if (syn.kind == CFPlan::SyntheticBlockKind::DEAD_SELECTION_MERGE) {
            B.setBuildPoint(SyntheticBlocks.at(syn.ordinal));
            B.createNoResultOp(O::OpUnreachable);
            continue;
        }
        if (syn.kind == CFPlan::SyntheticBlockKind::EDGE_TRAMPOLINE ||
            syn.kind == CFPlan::SyntheticBlockKind::SWITCH_CONTINUE) {
            B.setBuildPoint(SyntheticBlocks.at(syn.ordinal));
            B.createBranch(false, PhysicalBlock(syn.continuation));
        }
    }

    for (const auto& bp : FlowPlan->blocks()) {
        auto* bb = bp.block;
        if (!EmittedBlocks.insert(bb).second) continue;
        CurrentBlock = bb;
        B.setBuildPoint(BlockTail.at(bb));
        if (bp.physically_pruned) {
            B.createNoResultOp(O::OpUnreachable);
            continue;
        }
        if (const auto* loop = FlowPlan->loop_with_prepare(bb);
            loop && loop->prepare == bb && LoopPrepareRequiresHeaderSplit(bb)) {
            EmitLoopMerge(*loop);
            auto* continuation = CreateBlock(spvFn);
            B.createBranch(false, continuation);
            B.setBuildPoint(continuation);
            BlockTail[bb] = continuation;
            PreemittedLoopMergePrepare = bb;
        }
        for (auto* inst : bb->instructions()) {
            if (inst->is_terminator()) ResolvePhiIncomings(bb);
            EmitInstruction(inst);
            BlockTail[bb] = B.getBuildPoint();
        }
        PreemittedLoopMergePrepare = nullptr;
    }

    FinalizePhis();
    B.leaveFunction();
}

void SpirvWriter::DeclareOutlinedFunction(const xir::CallableFunction* callable, size_t ordinal) {
    const Id retType = callable->type() ? CompositeType(callable->type()) : B.makeVoidType();
    std::vector<Id> paramTypes;
    for (const auto* arg : callable->arguments()) {
        if (arg->is_reference()) {
            const uint32_t count = FlatCount(arg->type());
            paramTypes.push_back(B.makePointer(Sc::Function, B.makeArrayType(U, B.makeUintConstant(count), 4)));
        } else if (arg->is_value()) {
            paramTypes.push_back(CompositeType(arg->type()));
        } else {
            throw std::invalid_argument("Outlined SPIR-V callable cannot have resource parameters");
        }
    }
    bool hasDiscard = false;
    callable->traverse_instructions([&](const xir::Instruction* inst) {
        if (inst->derived_instruction_tag() == xir::DerivedInstructionTag::RASTER_DISCARD) hasDiscard = true;
    });
    if (hasDiscard) {
        paramTypes.push_back(B.makePointer(Sc::Function, U));
        DiscardHelpers.insert(callable);
    }
    std::vector<std::vector<spv::Decoration>> precisions(paramTypes.size());
    spv::Block* entryBlock = nullptr;
    const std::string name = "xir_callable" + std::to_string(ordinal);
    spv::Function* fn = B.makeFunctionEntry(spv::NoPrecision, retType, name.c_str(), spv::LinkageType::Max, paramTypes, precisions, &entryBlock);
    OutlinedFunctions.emplace(callable, fn);
}

}  // namespace

std::vector<uint32_t> EmitSpirv(const RhiStageAbiPlan& stage, xir::Module& module) {
    const auto cg = ::lc::spirv::validate_spirv_reachable_call_graph(&module);
    if (!cg.succeeded()) {
        std::string msg = "SPIR-V reachable call graph validation failed";
        if (!cg.diagnostics.empty()) {
            const auto& d = cg.diagnostics.front().message;
            msg += ": " + std::string(d.data(), d.size());
        }
        throw std::runtime_error(msg);
    }

    std::vector<const xir::Function*> postOrder;
    postOrder.reserve(cg.functions_post_order.size());
    for (const auto* f : cg.functions_post_order) postOrder.push_back(f);

    SpirvWriter w(stage, module);
    auto& b = w.B;
    b.addCapability(spv::Capability::Shader);
    b.setMemoryModel(spv::AddressingModel::Logical, spv::MemoryModel::GLSL450);

    const auto execModel = w.SpirvPlan.ExecutionModel == RhiSpirvExecutionModel::GLCompute ? spv::ExecutionModel::GLCompute
                           : w.SpirvPlan.ExecutionModel == RhiSpirvExecutionModel::Fragment ? spv::ExecutionModel::Fragment
                                                                                            : spv::ExecutionModel::Vertex;
    auto* entryFn = b.makeEntryPoint("main");
    auto* entryPoint = b.addEntryPoint(execModel, entryFn, "main");
    for (const auto mode : w.SpirvPlan.ExecutionModes) {
        switch (mode) {
            case RhiSpirvExecutionMode::OriginUpperLeft:
                b.addExecutionMode(entryFn, spv::ExecutionMode::OriginUpperLeft);
                break;
            case RhiSpirvExecutionMode::LocalSize:
                b.addExecutionMode(entryFn, spv::ExecutionMode::LocalSize,
                                   int(stage.BlockSize[0]), int(stage.BlockSize[1]), int(stage.BlockSize[2]));
                break;
            case RhiSpirvExecutionMode::DepthReplacing:
                b.addExecutionMode(entryFn, spv::ExecutionMode::DepthReplacing);
                break;
            case RhiSpirvExecutionMode::DepthGreater:
                b.addExecutionMode(entryFn, spv::ExecutionMode::DepthGreater);
                break;
            case RhiSpirvExecutionMode::DepthLess:
                b.addExecutionMode(entryFn, spv::ExecutionMode::DepthLess);
                break;
        }
    }

    w.DeclareInterface(entryPoint, postOrder);

    // Declare outlined callables first so forward/sibling calls resolve cleanly, then emit bodies in post-order.
    const xir::FunctionDefinition* entryDef = nullptr;
    std::vector<const xir::CallableFunction*> callables;
    for (const auto* f : postOrder) {
        if (f->derived_function_tag() == xir::DerivedFunctionTag::CALLABLE) {
            callables.push_back(static_cast<const xir::CallableFunction*>(f));
        } else {
            entryDef = static_cast<const xir::FunctionDefinition*>(f);
        }
    }
    if (!entryDef) throw std::runtime_error("Missing entry function for SPIR-V emission");

    for (size_t i = 0; i < callables.size(); ++i) w.DeclareOutlinedFunction(callables[i], i);
    for (const auto* callable : callables) w.EmitFunctionBody(callable, w.OutlinedFunctions.at(callable), false);
    w.EmitFunctionBody(entryDef, entryFn, true);

    std::vector<uint32_t> words;
    b.dump(words);

    const auto preVal = ::lc::spirv::validate_spirv(words.data(), words.size());
    if (!preVal.valid) {
        throw std::runtime_error("Invalid SPIR-V before optimization: " +
                                 std::string(preVal.diagnostics.data(), preVal.diagnostics.size()));
    }

    ::lc::spirv::SpirvOptimizerOptions optOptions{};
    optOptions.level = w.SpirvPlan.Optimizer.Level;
    optOptions.preset = luisa::string{w.SpirvPlan.Optimizer.Preset.c_str(), w.SpirvPlan.Optimizer.Preset.size()};
    optOptions.protect_quad_operations = w.SpirvPlan.Optimizer.ProtectQuadOperations;
    optOptions.enable_fast_math = w.SpirvPlan.Optimizer.EnableFastMath;
    const auto optReport = ::lc::spirv::optimize_spirv(words, optOptions);
    if (!optReport.succeeded || !optReport.output_validated) {
        throw std::runtime_error("SPIR-V optimization failed: " +
                                 std::string(optReport.diagnostics.data(), optReport.diagnostics.size()));
    }
    return words;
}

}  // namespace luciora::compiler
