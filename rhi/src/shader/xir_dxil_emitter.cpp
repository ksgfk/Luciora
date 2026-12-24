#include <luciora/shader/xir_dxil_emitter.h>
#include <luciora/shader/dsl_rhi_intrinsics.h>
#include <dxil_builder/dxil_builder.h>
#include <luisa/xir/constant.h>
#include <luisa/xir/instructions/alloca.h>
#include <luisa/xir/instructions/arithmetic.h>
#include <luisa/xir/instructions/atomic.h>
#include <luisa/xir/instructions/branch.h>
#include <luisa/xir/instructions/call.h>
#include <luisa/xir/instructions/cast.h>
#include <luisa/xir/instructions/gep.h>
#include <luisa/xir/instructions/load.h>
#include <luisa/xir/instructions/phi.h>
#include <luisa/xir/instructions/raster_discard.h>
#include <luisa/xir/instructions/resource.h>
#include <luisa/xir/instructions/return.h>
#include <luisa/xir/instructions/store.h>
#include <luisa/xir/instructions/thread_group.h>
#include <luisa/xir/passes/uniformity_analysis.h>
#include <luisa/xir/special_register.h>
#include <luisa/xir/undefined.h>
#include <luisa_codegen/dxil/dxil_codegen/aggregate_index.h>
#include <luisa_codegen/dxil/dxil_codegen/dialect.h>
#include <luisa_codegen/dxil/dxil_codegen/type.h>
#include <luisa_codegen/xir/raster_stage.h>
#include <luisa_codegen/xir/read_only_projection.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace luciora::compiler {
namespace {
namespace dx = luisa::dxil;
namespace xir = lc::xir;
using V = dx::ValueId;
using Vec = std::vector<V>;
using Bin = dx::BinaryOp;
using Op = dx::DxilOpCode;
using Pred = dx::CmpPred;

constexpr uint32_t kWaveOpSum = 0u;
constexpr uint32_t kWaveOpProduct = 1u;
constexpr uint32_t kWaveOpMin = 2u;
constexpr uint32_t kWaveOpMax = 3u;
constexpr uint32_t kWaveBitAnd = 0u;
constexpr uint32_t kWaveBitOr = 1u;
constexpr uint32_t kWaveBitXor = 2u;
constexpr uint32_t kSignedOpSigned = 0u;
constexpr uint32_t kSignedOpUnsigned = 1u;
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
    throw std::invalid_argument("Unsupported XIR value type in DXIL emitter");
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

dx::CompType ToCompType(Scalar s) {
    switch (s) {
        case Scalar::Float: return dx::CompType::F32;
        case Scalar::Signed: return dx::CompType::I32;
        case Scalar::Unsigned: return dx::CompType::U32;
        case Scalar::Boolean: return dx::CompType::I1;
    }
    return dx::CompType::F32;
}

dx::InterpolationMode ToInterpMode(Interpolation mode, Scalar comp, bool isPosition) {
    if (isPosition) return dx::InterpolationMode::LinearNoperspective;
    if (mode == Interpolation::Constant || comp != Scalar::Float) return dx::InterpolationMode::Constant;
    if (mode == Interpolation::LinearNoperspective) return dx::InterpolationMode::LinearNoperspective;
    return dx::InterpolationMode::Linear;
}

void CheckDxilOpSupport(const ::lc::dxil::DxilDialectClassification& cls, const char* what) {
    if (!cls.accepted()) {
        std::string msg = std::string{"DXIL dialect rejected "} + what;
        if (!cls.reason.empty()) msg += ": " + std::string(cls.reason.data(), cls.reason.size());
        throw std::invalid_argument(msg);
    }
}

void CollectPostOrder(const xir::FunctionDefinition* entry,
                      std::set<const xir::Function*>& visited,
                      std::vector<const xir::FunctionDefinition*>& out) {
    if (!entry) return;
    struct Frame {
        const xir::FunctionDefinition* def{};
        std::vector<const xir::CallableFunction*> callees;
        size_t next{};
    };
    auto gather = [](const xir::FunctionDefinition* def) {
        std::vector<const xir::CallableFunction*> list;
        def->traverse_instructions([&](const xir::Instruction* inst) {
            if (inst->derived_instruction_tag() != xir::DerivedInstructionTag::CALL) return;
            const auto* callee = static_cast<const xir::CallInst*>(inst)->callee();
            if (callee && callee->derived_function_tag() == xir::DerivedFunctionTag::CALLABLE) {
                list.push_back(static_cast<const xir::CallableFunction*>(callee));
            }
        });
        return list;
    };
    std::vector<Frame> stack;
    visited.insert(entry);
    stack.push_back({entry, gather(entry), 0u});
    while (!stack.empty()) {
        auto& frame = stack.back();
        if (frame.next < frame.callees.size()) {
            const auto* c = frame.callees[frame.next++];
            if (visited.insert(c).second) stack.push_back({c, gather(c), 0u});
            continue;
        }
        out.push_back(frame.def);
        stack.pop_back();
    }
}

struct PtrInfo {
    enum class Kind {
        Local,
        Shared,
        CBuffer,
        StageInput
    };
    Kind Storage{};
    V Base{};
    uint32_t ResourceIndex{};
    uint32_t StaticByteOffset{};
    V DynamicByteOffset{};
    uint32_t FlatIndex{};
    V DynamicFlatIndex{};
    uint32_t InputMember{UINT32_MAX};
    uint32_t InputComponent{};
    const lc::Type* Pointee{};
    dx::TypeId SharedArrayType{};
};

struct DxilWriter {
    const RhiStageAbiPlan& Plan;
    const RhiDxilBindingPlan DxilPlan;
    xir::UniformityAnalysis Uniformity;
    dx::Builder B;
    ::lc::dxil::DxilTypePlan Types;
    dx::TypeId I = B.make_int_type(32);
    dx::TypeId F = B.make_float_type(32);
    dx::TypeId Z = B.make_bool_type();

    std::vector<dx::ResourceId> Resources;
    std::map<uint32_t, uint32_t> Inputs;
    std::map<uint32_t, uint32_t> Outputs;
    std::map<const xir::AllocaInst*, std::pair<V, dx::TypeId>> SharedVars;
    std::map<const xir::Function*, dx::FunctionId> OutlinedFunctions;
    uint32_t FrontFaceSig{UINT32_MAX};
    uint32_t BaseInstanceSig{UINT32_MAX};
    uint32_t DepthSig{UINT32_MAX};
    V DepthAddress{};
    V DiscardedFlag{};
    std::set<const xir::Function*> DiscardHelpers;

    // Per-function state.
    dx::FunctionId CurrentFnId{};
    std::map<const xir::Value*, Vec> Values;
    std::map<const xir::Value*, PtrInfo> Pointers;

    bool UseNativeIsHelperLane() const noexcept {
        return DxilPlan.ShaderModelMajor > 6u || (DxilPlan.ShaderModelMajor == 6u && DxilPlan.ShaderModelMinor >= 6u);
    }

    DxilWriter(const RhiStageAbiPlan& plan, const xir::Module& module)
        : Plan(plan),
          DxilPlan(BuildDxilBindingPlan(plan)),
          B({plan.IsCompute() ? dx::ShaderKind::Compute : plan.IsPixel() ? dx::ShaderKind::Pixel : dx::ShaderKind::Vertex,
             DxilPlan.ShaderModelMajor,
             DxilPlan.ShaderModelMinor}),
          Types(B) {
        Uniformity.analyze_module(&module);
        if (plan.IsCompute()) B.set_compute_props(plan.BlockSize[0], plan.BlockSize[1], plan.BlockSize[2]);
        B.set_disable_math_refactoring(DxilPlan.DisableMathRefactoring);
        B.set_resources_may_alias(DxilPlan.ResourcesMayAlias);
        B.set_denorm_mode(DxilPlan.PreserveDenorms ? dx::DenormMode::Preserve : dx::DenormMode::Any);
    }

    V U(uint32_t value) { return B.make_int_constant(32, value); }
    V I8(uint32_t value) { return B.make_int_constant(8, value); }
    V AddU(V a, V b) { return a ? (b ? B.create_bin_op(Bin::Add, a, b) : a) : b; }
    V Extract(V v, uint32_t index) { return B.create_extract_value(v, {&index, 1}); }
    V Dx(Op op, dx::TypeId type, std::initializer_list<V> args) { return B.create_dxil_op(op, type, {args.begin(), args.size()}); }
    dx::TypeId ScalarType(const lc::Type* type);
    V ToWord(V value, const lc::Type* type);
    V FromWord(V word, const lc::Type* type);
    V ReadCBufferWord(uint32_t resourceIndex, V byteOffset);
    Vec LoadCBuffer(uint32_t resourceIndex, uint32_t staticByteOffset, V dynamicByteOffset, const lc::Type* type);
    Vec UnpackValueId(const lc::Type* type, V id);
    Vec Constant(const lc::Type* type, const void* raw);
    Vec Special(const xir::SpecialRegister& reg);
    Vec Get(const xir::Value* value);
    V GetScalar(const xir::Value* value, size_t lane = 0);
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
    dx::ResourceId ResolveResource(const xir::Value* arg, uint32_t& outIndex);
    bool NeedsHelperGuard() const noexcept { return Plan.IsPixel() && Plan.UsesDiscard; }
    dx::BlockId BeginPixelWrite();
    void EndPixelWrite(dx::BlockId done);
    void Declare(const std::vector<const xir::FunctionDefinition*>& postOrder);
    void DeclareOutlined(const xir::CallableFunction* callable, size_t ordinal);
    void EmitFunction(const xir::FunctionDefinition& fnDef, dx::FunctionId fnId, bool isEntry);
};

dx::TypeId DxilWriter::ScalarType(const lc::Type* t) {
    if (t->is_bool()) return Z;
    if (t->is_int32() || t->is_uint32()) return I;
    if (t->is_float32()) return F;
    throw std::invalid_argument("Unsupported DXIL scalar type");
}

V DxilWriter::ToWord(V value, const lc::Type* type) {
    if (type->is_bool()) return B.create_cast(dx::CastOp::ZExt, value, I);
    if (type->is_float32()) return B.create_cast(dx::CastOp::BitCast, value, I);
    return value;
}

V DxilWriter::FromWord(V word, const lc::Type* type) {
    if (type->is_bool()) return B.create_cmp(Pred::ICmpNE, word, U(0));
    if (type->is_float32()) return B.create_cast(dx::CastOp::BitCast, word, F);
    return word;
}

V DxilWriter::ReadCBufferWord(uint32_t resourceIndex, V byteOffset) {
    auto handle = B.create_resource_handle(Resources.at(resourceIndex));
    auto reg = B.create_bin_op(Bin::LShr, byteOffset, U(4));
    auto packed = B.create_cbuffer_load_legacy(handle, reg, I);
    auto lane = B.create_bin_op(Bin::And, B.create_bin_op(Bin::LShr, byteOffset, U(2)), U(3));
    V out = Extract(packed, 0);
    for (uint32_t c = 1; c < 4; ++c) {
        out = B.create_select(B.create_cmp(Pred::ICmpEQ, lane, U(c)), Extract(packed, c), out);
    }
    return out;
}

Vec DxilWriter::LoadCBuffer(uint32_t resourceIndex, uint32_t staticByteOffset, V dynamicByteOffset, const lc::Type* type) {
    if (type->is_scalar()) {
        if (!dynamicByteOffset) {
            auto handle = B.create_resource_handle(Resources.at(resourceIndex));
            auto packed = B.create_cbuffer_load_legacy(handle, U(staticByteOffset / 16u), I);
            return {FromWord(Extract(packed, (staticByteOffset / 4u) % 4u), type)};
        }
        const V addr = AddU(dynamicByteOffset, U(staticByteOffset));
        return {FromWord(ReadCBufferWord(resourceIndex, addr), type)};
    }
    Vec out;
    if (type->is_vector()) {
        const uint32_t stride = ScalarTypeSize(type->element());
        for (uint32_t i = 0; i < type->dimension(); ++i) {
            auto elem = LoadCBuffer(resourceIndex, staticByteOffset + i * stride, dynamicByteOffset, type->element());
            out.push_back(elem.front());
        }
        return out;
    }
    if (type->is_matrix()) {
        const auto* col = lc::Type::vector(lc::Type::of<float>(), type->dimension());
        const uint32_t colStride = uint32_t(col->size());
        for (uint32_t c = 0; c < type->dimension(); ++c) {
            auto colVals = LoadCBuffer(resourceIndex, staticByteOffset + c * colStride, dynamicByteOffset, col);
            out.insert(out.end(), colVals.begin(), colVals.end());
        }
        return out;
    }
    if (type->is_array()) {
        const uint32_t stride = LayoutElementStride(type);
        for (uint32_t i = 0; i < type->dimension(); ++i) {
            auto elemVals = LoadCBuffer(resourceIndex, staticByteOffset + i * stride, dynamicByteOffset, type->element());
            out.insert(out.end(), elemVals.begin(), elemVals.end());
        }
        return out;
    }
    if (type->is_structure()) {
        for (size_t i = 0; i < type->members().size(); ++i) {
            auto mVals = LoadCBuffer(resourceIndex, staticByteOffset + LayoutMemberOffset(type, i), dynamicByteOffset, type->members()[i]);
            out.insert(out.end(), mVals.begin(), mVals.end());
        }
        return out;
    }
    throw std::invalid_argument("Unsupported CBuffer type in DXIL emitter");
}

Vec DxilWriter::UnpackValueId(const lc::Type* t, V id) {
    if (t->is_scalar()) return {id};
    Vec out;
    if (t->is_vector()) {
        for (uint32_t i = 0; i < t->dimension(); ++i) out.push_back(B.create_extract_element(id, U(i)));
        return out;
    }
    if (t->is_matrix()) {
        const auto* col = lc::Type::vector(lc::Type::of<float>(), t->dimension());
        for (uint32_t c = 0; c < t->dimension(); ++c) {
            auto part = UnpackValueId(col, Extract(id, c));
            out.insert(out.end(), part.begin(), part.end());
        }
        return out;
    }
    if (t->is_array()) {
        for (uint32_t i = 0; i < t->dimension(); ++i) {
            auto part = UnpackValueId(t->element(), Extract(id, i));
            out.insert(out.end(), part.begin(), part.end());
        }
        return out;
    }
    if (t->is_structure()) {
        for (uint32_t i = 0; i < t->members().size(); ++i) {
            auto part = UnpackValueId(t->members()[i], Extract(id, i));
            out.insert(out.end(), part.begin(), part.end());
        }
        return out;
    }
    throw std::invalid_argument("Unsupported DXIL constant unpack type");
}

Vec DxilWriter::Constant(const lc::Type* t, const void* raw) {
    // Use upstream DxilTypePlan for bit-exact IEEE-754 constant emission (-0.0, NaN payloads, inf).
    const V emitted = Types.emit_constant(t, raw);
    if (emitted) return UnpackValueId(t, emitted);
    throw std::invalid_argument("DxilTypePlan failed to emit constant");
}

Vec DxilWriter::Special(const xir::SpecialRegister& reg) {
    using Tag = xir::DerivedSpecialRegisterTag;
    CheckDxilOpSupport(::lc::dxil::classify_special_register_tag(reg.derived_special_register_tag()), "special register");
    switch (reg.derived_special_register_tag()) {
        case Tag::DISPATCH_ID: return {B.create_thread_id(0), B.create_thread_id(1), B.create_thread_id(2)};
        case Tag::THREAD_ID: return {B.create_thread_id_in_group(0), B.create_thread_id_in_group(1), B.create_thread_id_in_group(2)};
        case Tag::BLOCK_ID: return {B.create_group_id(0), B.create_group_id(1), B.create_group_id(2)};
        case Tag::BLOCK_SIZE: return {U(Plan.BlockSize[0]), U(Plan.BlockSize[1]), U(Plan.BlockSize[2])};
        case Tag::WARP_SIZE: return {Dx(Op::WaveGetLaneCount, B.make_void_type(), {})};
        case Tag::WARP_LANE_ID: return {Dx(Op::WaveGetLaneIndex, B.make_void_type(), {})};
        case Tag::RASTER_FRONT_FACING: {
            auto v = B.create_load_input(FrontFaceSig, U(0), 0);
            return {B.create_cmp(Pred::ICmpNE, v, U(0))};
        }
        case Tag::RASTER_BASE_INSTANCE: return {B.create_load_input(BaseInstanceSig, U(0), 0)};
        default: throw std::invalid_argument("Unsupported XIR special register in DXIL emitter");
    }
}

Vec DxilWriter::Get(const xir::Value* v) {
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
            for (const auto* s : scalars) out.push_back(B.make_undef(ScalarType(s)));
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
        default: throw std::invalid_argument("Missing DXIL value for XIR operand");
    }
}

V DxilWriter::GetScalar(const xir::Value* v, size_t lane) {
    auto vals = Get(v);
    return vals.at(vals.size() == 1u ? 0u : lane);
}

PtrInfo DxilWriter::DerivePointer(const PtrInfo& base, const lc::Type* baseType, const xir::Value* const* indices, size_t indexCount) {
    ::lc::dxil::DxilAggregateWalk walk{};
    luisa::string diag;
    const auto kind = base.Storage == PtrInfo::Kind::CBuffer ? ::lc::dxil::DxilLayoutKind::Physical : ::lc::dxil::DxilLayoutKind::Memory;
    if (!::lc::dxil::plan_aggregate_index(baseType, luisa::span<const xir::Value* const>{indices, indexCount}, nullptr, kind, walk, diag)) {
        throw std::invalid_argument(std::string(diag.data(), diag.size()));
    }
    PtrInfo ptr = base;
    for (const auto& step : walk.steps) {
        using SK = ::lc::dxil::DxilAggregateStepKind;
        if (step.kind == SK::StructMember) {
            if (ptr.Storage == PtrInfo::Kind::StageInput) {
                ptr.InputMember = step.index;
                ptr.InputComponent = 0u;
            } else if (ptr.Storage == PtrInfo::Kind::CBuffer) {
                ptr.StaticByteOffset += LayoutMemberOffset(step.level, step.index);
            } else {
                ptr.FlatIndex += FlatMemberOffset(step.level, step.index);
            }
        } else {
            if (ptr.Storage == PtrInfo::Kind::StageInput) {
                if (step.dynamic) throw std::invalid_argument("Dynamic stage input component index unsupported");
                ptr.InputComponent += step.index;
            } else if (ptr.Storage == PtrInfo::Kind::CBuffer) {
                const uint32_t stride = LayoutElementStride(step.level);
                if (!step.dynamic) {
                    ptr.StaticByteOffset += step.index * stride;
                } else {
                    const V delta = B.create_bin_op(Bin::Mul, GetScalar(step.index_value), U(stride));
                    ptr.DynamicByteOffset = AddU(ptr.DynamicByteOffset, delta);
                }
            } else {
                const uint32_t stride = FlatCount(step.element);
                if (!step.dynamic) {
                    ptr.FlatIndex += step.index * stride;
                } else {
                    const V delta = B.create_bin_op(Bin::Mul, GetScalar(step.index_value), U(stride));
                    ptr.DynamicFlatIndex = AddU(ptr.DynamicFlatIndex, delta);
                }
            }
        }
    }
    ptr.Pointee = walk.pointee;
    return ptr;
}

Vec DxilWriter::LoadPointer(const PtrInfo& ptr) {
    if (ptr.Storage == PtrInfo::Kind::CBuffer) {
        return LoadCBuffer(ptr.ResourceIndex, ptr.StaticByteOffset, ptr.DynamicByteOffset, ptr.Pointee);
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
        const uint32_t sig = Inputs.at(loc);
        const uint32_t width = TypeWidth(ptr.Pointee);
        Vec out;
        for (uint32_t c = 0; c < width; ++c) {
            const uint32_t comp = ptr.InputComponent + c;
            V v = B.create_load_input(sig, U(0), uint8_t(comp));
            if (Plan.IsPixel() && (loc == Position || loc == FragCoord) && comp == 3u) {
                // DXIL loadInput(SV_Position, 3) returns homogeneous clip.w; FragCoord.w is 1/clip.w.
                v = B.create_bin_op(Bin::FDiv, B.make_float_constant(1.f), v);
            }
            if (ptr.Pointee->is_bool() || (ptr.Pointee->is_vector() && ptr.Pointee->element()->is_bool())) {
                v = B.create_cmp(Pred::ICmpNE, v, U(0));
            }
            out.push_back(v);
        }
        return out;
    }
    std::vector<const lc::Type*> scalars;
    FlatScalars(ptr.Pointee, scalars);
    Vec out;
    out.reserve(scalars.size());
    for (uint32_t k = 0; k < scalars.size(); ++k) {
        const V idx = ptr.DynamicFlatIndex ? AddU(ptr.DynamicFlatIndex, U(ptr.FlatIndex + k)) : U(ptr.FlatIndex + k);
        V gep{};
        if (ptr.Storage == PtrInfo::Kind::Shared) {
            const std::array<V, 2> idxs{U(0), idx};
            gep = B.create_gep(ptr.SharedArrayType, ptr.Base, idxs);
        } else {
            gep = B.create_gep(I, ptr.Base, {&idx, 1});
        }
        out.push_back(FromWord(B.create_load(gep), scalars[k]));
    }
    return out;
}

void DxilWriter::StorePointer(const PtrInfo& ptr, const Vec& value) {
    if (ptr.Storage != PtrInfo::Kind::Local && ptr.Storage != PtrInfo::Kind::Shared) {
        throw std::invalid_argument("Cannot store to non-writable pointer storage");
    }
    std::vector<const lc::Type*> scalars;
    FlatScalars(ptr.Pointee, scalars);
    if (scalars.size() != value.size()) throw std::invalid_argument("Store scalar count mismatch");
    for (uint32_t k = 0; k < scalars.size(); ++k) {
        const V idx = ptr.DynamicFlatIndex ? AddU(ptr.DynamicFlatIndex, U(ptr.FlatIndex + k)) : U(ptr.FlatIndex + k);
        V gep{};
        if (ptr.Storage == PtrInfo::Kind::Shared) {
            const std::array<V, 2> idxs{U(0), idx};
            gep = B.create_gep(ptr.SharedArrayType, ptr.Base, idxs);
        } else {
            gep = B.create_gep(I, ptr.Base, {&idx, 1});
        }
        B.create_store(ToWord(value[k], scalars[k]), gep);
    }
}

dx::ResourceId DxilWriter::ResolveResource(const xir::Value* val, uint32_t& outIndex) {
    if (!val || val->derived_value_tag() != xir::DerivedValueTag::ARGUMENT) {
        throw std::invalid_argument("Expected resource argument");
    }
    outIndex = Plan.ArgBindings.at(static_cast<const xir::Argument*>(val));
    return Resources.at(outIndex);
}

Vec DxilWriter::Cast(const xir::CastInst& inst) {
    CheckDxilOpSupport(::lc::dxil::classify_cast_op(inst.op()), "cast op");
    using C = dx::CastOp;
    const auto* srcType = inst.value()->type();
    const auto* dstType = inst.type();
    const auto* srcElem = srcType->is_vector() ? srcType->element() : srcType;
    const auto* dstElem = dstType->is_vector() ? dstType->element() : dstType;
    const auto src = Get(inst.value());
    const uint32_t n = uint32_t(src.size());
    const auto dstId = ScalarType(dstElem);
    const auto srcId = ScalarType(srcElem);
    Vec out;
    out.reserve(n);
    for (uint32_t k = 0; k < n; ++k) {
        const V v = src[k];
        if (srcId == dstId) {
            out.push_back(v);
            continue;
        }
        if (inst.op() == xir::CastOp::STATIC_CAST) {
            if (dstElem->is_bool()) {
                out.push_back(srcElem->is_float32() ? B.create_cmp(Pred::FCmpUNE, v, B.make_float_constant(0.f))
                                                    : B.create_cmp(Pred::ICmpNE, v, U(0)));
                continue;
            }
            if (srcElem->is_bool()) {
                const V i = B.create_cast(C::ZExt, v, I);
                out.push_back(dstElem->is_float32() ? B.create_cast(C::UIToFP, i, F) : i);
                continue;
            }
            C op = C::BitCast;
            if (dstId == F)
                op = srcElem->is_int32() ? C::SIToFP : C::UIToFP;
            else if (srcId == F)
                op = dstElem->is_int32() ? C::FPToSI : C::FPToUI;
            out.push_back(B.create_cast(op, v, dstId));
        } else {
            out.push_back(B.create_cast(C::BitCast, v, dstId));
        }
    }
    return out;
}

Vec DxilWriter::Arithmetic(const xir::ArithmeticInst& inst) {
    using A = xir::ArithmeticOp;
    const auto opCode = inst.op();
    CheckDxilOpSupport(::lc::dxil::classify_arithmetic_op(opCode), "arithmetic op");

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
        std::vector<const xir::Value*> indices;
        indices.reserve(inst.operand_count() - idxStart);
        for (size_t i = idxStart; i < inst.operand_count(); ++i) indices.push_back(inst.operand(i));

        // Zero-copy lazy CBuffer projection via upstream extraction_only.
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

        ::lc::dxil::DxilAggregateWalk walk{};
        luisa::string diag;
        if (!::lc::dxil::plan_aggregate_index(baseVal->type(), luisa::span<const xir::Value* const>{indices.data(), indices.size()},
                                            insert ? nullptr : inst.type(), ::lc::dxil::DxilLayoutKind::Memory, walk, diag)) {
            throw std::invalid_argument(std::string(diag.data(), diag.size()));
        }
        auto base = Get(baseVal);
        if (walk.all_constant) {
            uint32_t offset = 0;
            for (const auto& step : walk.steps) {
                if (step.kind == ::lc::dxil::DxilAggregateStepKind::StructMember) {
                    offset += FlatMemberOffset(step.level, step.index);
                } else {
                    offset += step.index * FlatCount(step.element);
                }
            }
            const uint32_t width = FlatCount(walk.pointee);
            if (insert) {
                const auto val = Get(inst.operand(1));
                std::copy_n(val.begin(), width, base.begin() + offset);
                return base;
            }
            return Vec(base.begin() + offset, base.begin() + offset + width);
        }
        if (walk.steps.size() == 1u) {
            const auto& step = walk.steps.front();
            const uint32_t elemCount = FlatCount(step.element);
            const V dyn = GetScalar(step.index_value);
            if (insert) {
                const auto val = Get(inst.operand(1));
                for (uint32_t e = 0; e < step.level->dimension(); ++e) {
                    const V match = B.create_cmp(Pred::ICmpEQ, dyn, U(e));
                    for (uint32_t k = 0; k < elemCount; ++k) {
                        auto& slot = base[e * elemCount + k];
                        slot = B.create_select(match, val[k], slot);
                    }
                }
                return base;
            }
            Vec out(base.begin(), base.begin() + elemCount);
            for (uint32_t e = 1; e < step.level->dimension(); ++e) {
                const V match = B.create_cmp(Pred::ICmpEQ, dyn, U(e));
                for (uint32_t k = 0; k < elemCount; ++k) {
                    out[k] = B.create_select(match, base[e * elemCount + k], out[k]);
                }
            }
            return out;
        }
        throw std::invalid_argument("Multi-level dynamic extract/insert unsupported in DXIL emitter");
    }
    if (opCode == A::SHUFFLE) {
        const auto a = Get(inst.operand(0));
        Vec out;
        out.reserve(inst.operand_count() - 1);
        for (size_t i = 1; i < inst.operand_count(); ++i) {
            uint32_t idx = 0;
            if (::lc::dxil::dxil_constant_index(inst.operand(i), idx)) {
                out.push_back(a.at(idx));
            } else {
                const V dyn = GetScalar(inst.operand(i));
                V elem = a.at(0);
                for (uint32_t e = 1; e < a.size(); ++e) {
                    elem = B.create_select(B.create_cmp(Pred::ICmpEQ, dyn, U(e)), a[e], elem);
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
    const auto outType = ScalarType((inst.type()->is_vector() || inst.type()->is_matrix()) ? inst.type()->element() : inst.type());
    const auto minOp = fp ? Op::FMin : si ? Op::IMin : Op::UMin;
    const auto maxOp = fp ? Op::FMax : si ? Op::IMax : Op::UMax;

    if (opCode == A::ALL || opCode == A::ANY) {
        const auto a = Get(inst.operand(0));
        V acc = a[0];
        for (size_t k = 1; k < a.size(); ++k) acc = B.create_bin_op(opCode == A::ALL ? Bin::And : Bin::Or, acc, a[k]);
        return {acc};
    }
    if (opCode == A::REDUCE_SUM || opCode == A::REDUCE_PRODUCT || opCode == A::REDUCE_MIN || opCode == A::REDUCE_MAX) {
        const auto a = Get(inst.operand(0));
        V acc = a[0];
        for (size_t k = 1; k < a.size(); ++k) {
            if (opCode == A::REDUCE_SUM) acc = B.create_bin_op(fp ? Bin::FAdd : Bin::Add, acc, a[k]);
            else if (opCode == A::REDUCE_PRODUCT) acc = B.create_bin_op(fp ? Bin::FMul : Bin::Mul, acc, a[k]);
            else if (opCode == A::REDUCE_MIN) acc = Dx(minOp, outType, {acc, a[k]});
            else acc = Dx(maxOp, outType, {acc, a[k]});
        }
        return {acc};
    }
    if (opCode == A::DOT || opCode == A::LENGTH || opCode == A::LENGTH_SQUARED || opCode == A::NORMALIZE) {
        const auto a = Get(inst.operand(0));
        const auto b = opCode == A::DOT ? Get(inst.operand(1)) : a;
        V sum = B.make_float_constant(0.f);
        for (size_t k = 0; k < a.size(); ++k) sum = B.create_bin_op(Bin::FAdd, sum, B.create_bin_op(Bin::FMul, a[k], b[k]));
        if (opCode == A::DOT || opCode == A::LENGTH_SQUARED) return {sum};
        if (opCode == A::LENGTH) return {Dx(Op::Sqrt, F, {sum})};
        const V inv = Dx(Op::Rsqrt, F, {sum});
        Vec out;
        for (V x : a) out.push_back(B.create_bin_op(Bin::FMul, x, inv));
        return out;
    }
    if (opCode == A::CROSS) {
        const auto a = Get(inst.operand(0));
        const auto b = Get(inst.operand(1));
        Vec out(3);
        for (size_t k = 0; k < 3; ++k) {
            const size_t x = (k + 1) % 3, y = (k + 2) % 3;
            out[k] = B.create_bin_op(Bin::FSub, B.create_bin_op(Bin::FMul, a[x], b[y]), B.create_bin_op(Bin::FMul, a[y], b[x]));
        }
        return out;
    }
    if (opCode == A::REFLECT) {
        const auto i = Get(inst.operand(0));
        const auto n = Get(inst.operand(1));
        V d = B.make_float_constant(0.f);
        for (size_t k = 0; k < i.size(); ++k) d = B.create_bin_op(Bin::FAdd, d, B.create_bin_op(Bin::FMul, n[k], i[k]));
        const V scale = B.create_bin_op(Bin::FMul, B.make_float_constant(2.f), d);
        Vec out(i.size());
        for (size_t k = 0; k < i.size(); ++k) out[k] = B.create_bin_op(Bin::FSub, i[k], B.create_bin_op(Bin::FMul, scale, n[k]));
        return out;
    }
    if (opCode == A::FACEFORWARD) {
        const auto n = Get(inst.operand(0));
        const auto i = Get(inst.operand(1));
        const auto nref = Get(inst.operand(2));
        V d = B.make_float_constant(0.f);
        for (size_t k = 0; k < n.size(); ++k) d = B.create_bin_op(Bin::FAdd, d, B.create_bin_op(Bin::FMul, nref[k], i[k]));
        const V keep = B.create_cmp(Pred::FCmpOLT, d, B.make_float_constant(0.f));
        Vec out(n.size());
        for (size_t k = 0; k < n.size(); ++k) out[k] = B.create_select(keep, n[k], B.create_unary_op(dx::UnaryOp::FNeg, n[k]));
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
    if (opCode == A::OUTER_PRODUCT) {
        const auto a = Get(inst.operand(0));
        const auto b = Get(inst.operand(1));
        const uint32_t n = uint32_t(a.size());
        Vec out(n * n);
        for (uint32_t c = 0; c < n; ++c) {
            for (uint32_t r = 0; r < n; ++r) out[c * n + r] = B.create_bin_op(Bin::FMul, a[r], b[c]);
        }
        return out;
    }
    if (opCode == A::MATRIX_DETERMINANT) {
        const uint32_t n = inst.operand(0)->type()->dimension();
        const auto m = Get(inst.operand(0));
        auto fmul = [&](V a, V b) { return B.create_bin_op(Bin::FMul, a, b); };
        auto fsub = [&](V a, V b) { return B.create_bin_op(Bin::FSub, a, b); };
        auto fadd = [&](V a, V b) { return B.create_bin_op(Bin::FAdd, a, b); };
        auto at = [&](uint32_t r, uint32_t c) { return m[c * n + r]; };
        if (n == 2u) return {fsub(fmul(at(0, 0), at(1, 1)), fmul(at(0, 1), at(1, 0)))};
        if (n == 3u) {
            const V c0 = fsub(fmul(at(1, 1), at(2, 2)), fmul(at(1, 2), at(2, 1)));
            const V c1 = fsub(fmul(at(1, 0), at(2, 2)), fmul(at(1, 2), at(2, 0)));
            const V c2 = fsub(fmul(at(1, 0), at(2, 1)), fmul(at(1, 1), at(2, 0)));
            return {fadd(fsub(fmul(at(0, 0), c0), fmul(at(0, 1), c1)), fmul(at(0, 2), c2))};
        }
        if (n == 4u) {
            auto minor3 = [&](uint32_t r0, uint32_t r1, uint32_t r2, uint32_t c0, uint32_t c1, uint32_t c2) {
                const V m0 = fsub(fmul(at(r1, c1), at(r2, c2)), fmul(at(r1, c2), at(r2, c1)));
                const V m1 = fsub(fmul(at(r1, c0), at(r2, c2)), fmul(at(r1, c2), at(r2, c0)));
                const V m2 = fsub(fmul(at(r1, c0), at(r2, c1)), fmul(at(r1, c1), at(r2, c0)));
                return fadd(fsub(fmul(at(r0, c0), m0), fmul(at(r0, c1), m1)), fmul(at(r0, c2), m2));
            };
            const V c0 = minor3(1, 2, 3, 1, 2, 3);
            const V c1 = minor3(1, 2, 3, 0, 2, 3);
            const V c2 = minor3(1, 2, 3, 0, 1, 3);
            const V c3 = minor3(1, 2, 3, 0, 1, 2);
            return {fsub(fadd(fsub(fmul(at(0, 0), c0), fmul(at(0, 1), c1)), fmul(at(0, 2), c2)), fmul(at(0, 3), c3))};
        }
        throw std::invalid_argument("Unsupported matrix determinant dimension in DXIL emitter");
    }
    if (opCode == A::MATRIX_INVERSE) {
        const uint32_t n = inst.operand(0)->type()->dimension();
        const auto m = Get(inst.operand(0));
        auto fmul = [&](V a, V b) { return B.create_bin_op(Bin::FMul, a, b); };
        auto fsub = [&](V a, V b) { return B.create_bin_op(Bin::FSub, a, b); };
        auto fadd = [&](V a, V b) { return B.create_bin_op(Bin::FAdd, a, b); };
        auto fdiv = [&](V a, V b) { return B.create_bin_op(Bin::FDiv, a, b); };
        auto fneg = [&](V a) { return B.create_unary_op(dx::UnaryOp::FNeg, a); };
        auto at = [&](uint32_t r, uint32_t c) { return m[c * n + r]; };
        Vec out(n * n);
        if (n == 2u) {
            const V det = fsub(fmul(at(0, 0), at(1, 1)), fmul(at(0, 1), at(1, 0)));
            out[0] = fdiv(at(1, 1), det);
            out[1] = fdiv(fneg(at(1, 0)), det);
            out[2] = fdiv(fneg(at(0, 1)), det);
            out[3] = fdiv(at(0, 0), det);
            return out;
        }
        if (n == 3u) {
            auto cofactor = [&](uint32_t row, uint32_t col) {
                std::array<uint32_t, 2> rs{}, cs{};
                uint32_t ri = 0, ci = 0;
                for (uint32_t r = 0; r < 3; ++r) if (r != row) rs[ri++] = r;
                for (uint32_t c = 0; c < 3; ++c) if (c != col) cs[ci++] = c;
                const V v = fsub(fmul(at(rs[0], cs[0]), at(rs[1], cs[1])), fmul(at(rs[0], cs[1]), at(rs[1], cs[0])));
                return ((row + col) % 2u == 0u) ? v : fneg(v);
            };
            const V det = fadd(fadd(fmul(at(0, 0), cofactor(0, 0)), fmul(at(0, 1), cofactor(0, 1))), fmul(at(0, 2), cofactor(0, 2)));
            for (uint32_t c = 0; c < 3; ++c) {
                for (uint32_t r = 0; r < 3; ++r) out[c * 3 + r] = fdiv(cofactor(c, r), det);
            }
            return out;
        }
        if (n == 4u) {
            auto minor3 = [&](uint32_t r0, uint32_t r1, uint32_t r2, uint32_t c0, uint32_t c1, uint32_t c2) {
                const V m0 = fsub(fmul(at(r1, c1), at(r2, c2)), fmul(at(r1, c2), at(r2, c1)));
                const V m1 = fsub(fmul(at(r1, c0), at(r2, c2)), fmul(at(r1, c2), at(r2, c0)));
                const V m2 = fsub(fmul(at(r1, c0), at(r2, c1)), fmul(at(r1, c1), at(r2, c0)));
                return fadd(fsub(fmul(at(r0, c0), m0), fmul(at(r0, c1), m1)), fmul(at(r0, c2), m2));
            };
            auto cofactor = [&](uint32_t row, uint32_t col) {
                std::array<uint32_t, 3> rs{}, cs{};
                uint32_t ri = 0, ci = 0;
                for (uint32_t r = 0; r < 4; ++r) if (r != row) rs[ri++] = r;
                for (uint32_t c = 0; c < 4; ++c) if (c != col) cs[ci++] = c;
                const V v = minor3(rs[0], rs[1], rs[2], cs[0], cs[1], cs[2]);
                return ((row + col) % 2u == 0u) ? v : fneg(v);
            };
            const V det = fadd(fadd(fmul(at(0, 0), cofactor(0, 0)), fmul(at(0, 1), cofactor(0, 1))),
                               fadd(fmul(at(0, 2), cofactor(0, 2)), fmul(at(0, 3), cofactor(0, 3))));
            for (uint32_t c = 0; c < 4; ++c) {
                for (uint32_t r = 0; r < 4; ++r) out[c * 4 + r] = fdiv(cofactor(c, r), det);
            }
            return out;
        }
        throw std::invalid_argument("Unsupported matrix inverse dimension in DXIL emitter");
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
                V sum = B.make_float_constant(0.f);
                for (uint32_t r = 0; r < n; ++r) sum = B.create_bin_op(Bin::FAdd, sum, B.create_bin_op(Bin::FMul, a[r], b[c * n + r]));
                out[c] = sum;
            }
            return out;
        }
        const uint32_t n = lt->dimension();
        if (rt->is_vector()) {
            Vec out(n);
            for (uint32_t r = 0; r < n; ++r) {
                V sum = B.make_float_constant(0.f);
                for (uint32_t c = 0; c < n; ++c) sum = B.create_bin_op(Bin::FAdd, sum, B.create_bin_op(Bin::FMul, a[c * n + r], b[c]));
                out[r] = sum;
            }
            return out;
        }
        Vec out(n * n);
        for (uint32_t c = 0; c < n; ++c) {
            for (uint32_t r = 0; r < n; ++r) {
                V sum = B.make_float_constant(0.f);
                for (uint32_t k = 0; k < n; ++k) sum = B.create_bin_op(Bin::FAdd, sum, B.create_bin_op(Bin::FMul, a[k * n + r], b[c * n + k]));
                out[c * n + r] = sum;
            }
        }
        return out;
    }
    if (opCode == A::SINCOS_2PI) {
        const V angle = B.create_bin_op(Bin::FMul, GetScalar(inst.operand(0)), B.make_float_constant(kTwoPi));
        return {Dx(Op::Sin, F, {angle}), Dx(Op::Cos, F, {angle})};
    }

    const auto A0 = Get(inst.operand(0));
    const auto B0 = inst.operand_count() > 1 ? Get(inst.operand(1)) : Vec{};
    const auto C0 = inst.operand_count() > 2 ? Get(inst.operand(2)) : Vec{};
    Vec out;
    out.reserve(width);
    for (uint32_t k = 0; k < width; ++k) {
        const V a = A0.at(A0.size() == 1 ? 0 : k);
        const V b = B0.empty() ? V{} : B0.at(B0.size() == 1 ? 0 : k);
        const V c = C0.empty() ? V{} : C0.at(C0.size() == 1 ? 0 : k);
        auto bin = [&](Bin op) { return B.create_bin_op(op, a, b); };
        auto cmp = [&](Pred op) { return B.create_cmp(op, a, b); };
        V r{};
        switch (opCode) {
            case A::MATRIX_COMP_ADD:
            case A::BINARY_ADD: r = bin(fp ? Bin::FAdd : Bin::Add); break;
            case A::MATRIX_COMP_SUB:
            case A::BINARY_SUB: r = bin(fp ? Bin::FSub : Bin::Sub); break;
            case A::MATRIX_COMP_MUL:
            case A::BINARY_MUL: r = bin(fp ? Bin::FMul : Bin::Mul); break;
            case A::MATRIX_COMP_DIV:
            case A::BINARY_DIV: r = bin(fp ? Bin::FDiv : si ? Bin::SDiv : Bin::UDiv); break;
            case A::BINARY_MOD: r = bin(fp ? Bin::FRem : si ? Bin::SRem : Bin::URem); break;
            case A::BINARY_BIT_AND: r = bin(Bin::And); break;
            case A::BINARY_BIT_OR: r = bin(Bin::Or); break;
            case A::BINARY_BIT_XOR: r = bin(Bin::Xor); break;
            case A::BINARY_SHIFT_LEFT: r = bin(Bin::Shl); break;
            case A::BINARY_SHIFT_RIGHT: r = bin(si ? Bin::AShr : Bin::LShr); break;
            case A::BINARY_ROTATE_LEFT: {
                const V sh = B.create_bin_op(Bin::And, b, U(31u));
                const V inv = B.create_bin_op(Bin::And, B.create_bin_op(Bin::Sub, U(0u), sh), U(31u));
                r = B.create_bin_op(Bin::Or, B.create_bin_op(Bin::Shl, a, sh), B.create_bin_op(Bin::LShr, a, inv));
                break;
            }
            case A::BINARY_ROTATE_RIGHT: {
                const V sh = B.create_bin_op(Bin::And, b, U(31u));
                const V inv = B.create_bin_op(Bin::And, B.create_bin_op(Bin::Sub, U(0u), sh), U(31u));
                r = B.create_bin_op(Bin::Or, B.create_bin_op(Bin::LShr, a, sh), B.create_bin_op(Bin::Shl, a, inv));
                break;
            }
            case A::BINARY_LESS: r = cmp(fp ? Pred::FCmpOLT : si ? Pred::ICmpSLT : Pred::ICmpULT); break;
            case A::BINARY_LESS_EQUAL: r = cmp(fp ? Pred::FCmpOLE : si ? Pred::ICmpSLE : Pred::ICmpULE); break;
            case A::BINARY_GREATER: r = cmp(fp ? Pred::FCmpOGT : si ? Pred::ICmpSGT : Pred::ICmpUGT); break;
            case A::BINARY_GREATER_EQUAL: r = cmp(fp ? Pred::FCmpOGE : si ? Pred::ICmpSGE : Pred::ICmpUGE); break;
            case A::BINARY_EQUAL: r = cmp(fp ? Pred::FCmpOEQ : Pred::ICmpEQ); break;
            case A::BINARY_NOT_EQUAL: r = cmp(fp ? Pred::FCmpUNE : Pred::ICmpNE); break;
            case A::MATRIX_COMP_NEG:
            case A::UNARY_MINUS: r = B.create_unary_op(fp ? dx::UnaryOp::FNeg : dx::UnaryOp::Neg, a); break;
            case A::UNARY_BIT_NOT: r = B.create_unary_op(dx::UnaryOp::Not, a); break;
            case A::SELECT: r = B.create_select(c, b, a); break;
            case A::MAX: r = Dx(maxOp, outType, {a, b}); break;
            case A::MIN: r = Dx(minOp, outType, {a, b}); break;
            case A::SATURATE: r = Dx(Op::Saturate, F, {a}); break;
            case A::CLAMP: r = Dx(minOp, outType, {Dx(maxOp, outType, {a, b}), c}); break;
            case A::CLZ: {
                const V zeros = Dx(Op::FirstbitHi, I, {a});
                r = B.create_select(B.create_cmp(Pred::ICmpEQ, a, U(0)), U(32), zeros);
                break;
            }
            case A::CTZ: {
                const V zeros = Dx(Op::FirstbitLo, I, {a});
                r = B.create_select(B.create_cmp(Pred::ICmpEQ, a, U(0)), U(32), zeros);
                break;
            }
            case A::POPCOUNT: r = Dx(Op::Countbits, I, {a}); break;
            case A::REVERSE: r = Dx(Op::Bfrev, I, {a}); break;
            case A::POW_INT: r = Dx(Op::Exp, F, {B.create_bin_op(Bin::FMul, Dx(Op::Log, F, {a}), B.create_cast(dx::CastOp::SIToFP, b, F))}); break;
            case A::POW: r = Dx(Op::Exp, F, {B.create_bin_op(Bin::FMul, Dx(Op::Log, F, {a}), b)}); break;
            case A::EXP: r = Dx(Op::Exp, F, {B.create_bin_op(Bin::FMul, a, B.make_float_constant(1.44269504f))}); break;
            case A::EXP2: r = Dx(Op::Exp, F, {a}); break;
            case A::EXP10: r = Dx(Op::Exp, F, {B.create_bin_op(Bin::FMul, a, B.make_float_constant(3.32192809f))}); break;
            case A::EXPM1: r = B.create_bin_op(Bin::FSub, Dx(Op::Exp, F, {B.create_bin_op(Bin::FMul, a, B.make_float_constant(1.44269504f))}), B.make_float_constant(1.f)); break;
            case A::LOG: r = B.create_bin_op(Bin::FMul, Dx(Op::Log, F, {a}), B.make_float_constant(0.69314718f)); break;
            case A::LOG2: r = Dx(Op::Log, F, {a}); break;
            case A::LOG10: r = B.create_bin_op(Bin::FMul, Dx(Op::Log, F, {a}), B.make_float_constant(0.301029996f)); break;
            case A::LDEXP: r = B.create_bin_op(Bin::FMul, a, Dx(Op::Exp, F, {B.create_cast(dx::CastOp::SIToFP, b, F)})); break;
            case A::COPYSIGN: {
                const V mag = B.create_bin_op(Bin::And, B.create_cast(dx::CastOp::BitCast, a, I), U(0x7fffffffu));
                const V sgn = B.create_bin_op(Bin::And, B.create_cast(dx::CastOp::BitCast, b, I), U(0x80000000u));
                r = B.create_cast(dx::CastOp::BitCast, B.create_bin_op(Bin::Or, mag, sgn), F);
                break;
            }
            case A::ABS: r = fp ? Dx(Op::FAbs, F, {a}) : B.create_select(B.create_cmp(Pred::ICmpSLT, a, U(0)), B.create_unary_op(dx::UnaryOp::Neg, a), a); break;
            case A::FLOOR: r = Dx(Op::Round_ni, F, {a}); break;
            case A::CEIL: r = Dx(Op::Round_pi, F, {a}); break;
            case A::TRUNC: r = Dx(Op::Round_z, F, {a}); break;
            case A::FRACT: r = Dx(Op::Frc, F, {a}); break;
            case A::SQRT: r = Dx(Op::Sqrt, F, {a}); break;
            case A::RSQRT: r = Dx(Op::Rsqrt, F, {a}); break;
            case A::SIN: r = Dx(Op::Sin, F, {a}); break;
            case A::COS: r = Dx(Op::Cos, F, {a}); break;
            case A::TAN: r = Dx(Op::Tan, F, {a}); break;
            case A::ASIN: r = Dx(Op::Asin, F, {a}); break;
            case A::ACOS: r = Dx(Op::Acos, F, {a}); break;
            case A::ATAN: r = Dx(Op::Atan, F, {a}); break;
            case A::ATAN2: {
                const V pi = B.make_float_constant(3.14159265358979323846f);
                const V halfPi = B.make_float_constant(1.57079632679489661923f);
                const V quarterPi = B.make_float_constant(0.78539816339744830962f);
                const V zero = B.make_float_constant(0.f);
                const V inf = B.make_float_constant(std::numeric_limits<float>::infinity());
                const V ax = Dx(Op::FAbs, F, {b});
                const V ay = Dx(Op::FAbs, F, {a});
                const V swapped = B.create_cmp(Pred::FCmpOGT, ay, ax);
                const V ratio = B.create_select(swapped, B.create_bin_op(Bin::FDiv, ax, ay), B.create_bin_op(Bin::FDiv, ay, ax));
                const V angle = Dx(Op::Atan, F, {ratio});
                V base = B.create_select(swapped, B.create_bin_op(Bin::FSub, halfPi, angle), angle);
                base = B.create_select(B.create_bin_op(Bin::And, B.create_cmp(Pred::FCmpOEQ, ax, zero), B.create_cmp(Pred::FCmpOEQ, ay, zero)), zero, base);
                base = B.create_select(B.create_bin_op(Bin::And, B.create_cmp(Pred::FCmpOEQ, ax, inf), B.create_cmp(Pred::FCmpOEQ, ay, inf)), quarterPi, base);
                const V leftHalf = B.create_cmp(Pred::ICmpNE, B.create_bin_op(Bin::And, B.create_cast(dx::CastOp::BitCast, b, I), U(0x80000000u)), U(0u));
                const V oriented = B.create_select(leftHalf, B.create_bin_op(Bin::FSub, pi, base), base);
                const V mag = B.create_bin_op(Bin::And, B.create_cast(dx::CastOp::BitCast, oriented, I), U(0x7fffffffu));
                const V sgn = B.create_bin_op(Bin::And, B.create_cast(dx::CastOp::BitCast, a, I), U(0x80000000u));
                r = B.create_cast(dx::CastOp::BitCast, B.create_bin_op(Bin::Or, mag, sgn), F);
                break;
            }
            case A::SINH: r = Dx(Op::Hsin, F, {a}); break;
            case A::COSH: r = Dx(Op::Hcos, F, {a}); break;
            case A::TANH: r = Dx(Op::Htan, F, {a}); break;
            case A::ASINH: {
                const V one = B.make_float_constant(1.f);
                const V ln2 = B.make_float_constant(0.6931471805599453f);
                const V limit = B.make_float_constant(268435456.f);
                const V mag = Dx(Op::FAbs, F, {a});
                const V root = Dx(Op::Sqrt, F, {B.create_bin_op(Bin::FAdd, B.create_bin_op(Bin::FMul, mag, mag), one)});
                const V small = B.create_bin_op(Bin::FMul, Dx(Op::Log, F, {B.create_bin_op(Bin::FAdd, mag, root)}), ln2);
                const V large = B.create_bin_op(Bin::FAdd, B.create_bin_op(Bin::FMul, Dx(Op::Log, F, {mag}), ln2), ln2);
                const V val = B.create_select(B.create_cmp(Pred::FCmpOGE, mag, limit), large, small);
                const V outMag = B.create_bin_op(Bin::And, B.create_cast(dx::CastOp::BitCast, val, I), U(0x7fffffffu));
                const V sgn = B.create_bin_op(Bin::And, B.create_cast(dx::CastOp::BitCast, a, I), U(0x80000000u));
                r = B.create_cast(dx::CastOp::BitCast, B.create_bin_op(Bin::Or, outMag, sgn), F);
                break;
            }
            case A::ACOSH: {
                const V one = B.make_float_constant(1.f);
                const V ln2 = B.make_float_constant(0.6931471805599453f);
                const V limit = B.make_float_constant(268435456.f);
                const V root = Dx(Op::Sqrt, F, {B.create_bin_op(Bin::FSub, B.create_bin_op(Bin::FMul, a, a), one)});
                const V small = B.create_bin_op(Bin::FMul, Dx(Op::Log, F, {B.create_bin_op(Bin::FAdd, a, root)}), ln2);
                const V large = B.create_bin_op(Bin::FAdd, B.create_bin_op(Bin::FMul, Dx(Op::Log, F, {a}), ln2), ln2);
                r = B.create_select(B.create_cmp(Pred::FCmpOGE, a, limit), large, small);
                break;
            }
            case A::ATANH: {
                const V one = B.make_float_constant(1.f);
                const V ln2Half = B.make_float_constant(0.34657359027997264f);
                const V ratio = B.create_bin_op(Bin::FDiv, B.create_bin_op(Bin::FAdd, one, a), B.create_bin_op(Bin::FSub, one, a));
                r = B.create_bin_op(Bin::FMul, Dx(Op::Log, F, {ratio}), ln2Half);
                break;
            }
            case A::SIN_2PI: r = Dx(Op::Sin, F, {B.create_bin_op(Bin::FMul, a, B.make_float_constant(kTwoPi))}); break;
            case A::COS_2PI: r = Dx(Op::Cos, F, {B.create_bin_op(Bin::FMul, a, B.make_float_constant(kTwoPi))}); break;
            case A::ROUND:
            case A::RINT: r = Dx(Op::Round_ne, F, {a}); break;
            case A::FMA: r = B.create_bin_op(Bin::FAdd, bin(Bin::FMul), c); break;
            case A::LERP: r = B.create_bin_op(Bin::FAdd, a, B.create_bin_op(Bin::FMul, B.create_bin_op(Bin::FSub, b, a), c)); break;
            case A::SMOOTHSTEP: {
                const V t = Dx(Op::Saturate, F, {B.create_bin_op(Bin::FDiv, B.create_bin_op(Bin::FSub, c, a), B.create_bin_op(Bin::FSub, b, a))});
                r = B.create_bin_op(Bin::FMul, B.create_bin_op(Bin::FMul, t, t), B.create_bin_op(Bin::FSub, B.make_float_constant(3.f), B.create_bin_op(Bin::FMul, B.make_float_constant(2.f), t)));
                break;
            }
            case A::STEP: r = B.create_select(B.create_cmp(Pred::FCmpOLT, b, a), B.make_float_constant(0.f), B.make_float_constant(1.f)); break;
            case A::ISNAN: r = Dx(Op::IsNaN, F, {a}); break;
            case A::ISINF: r = Dx(Op::IsInf, F, {a}); break;
            default: throw std::invalid_argument("Unsupported DXIL arithmetic op " + std::to_string(int(opCode)));
        }
        out.push_back(r);
    }
    return out;
}

Vec DxilWriter::ResourceRead(const xir::ResourceReadInst& inst) {
    CheckDxilOpSupport(::lc::dxil::classify_resource_read_op(inst.op()), "resource read op");
    uint32_t resIdx = 0;
    const auto res = ResolveResource(inst.operand(0), resIdx);
    const auto& prop = Plan.Properties[resIdx];
    const auto& binding = prop.Desc;

    if (binding.Kind == Resource::Uniform || binding.Kind == Resource::Push) {
        PtrInfo ptr{
            .Storage = PtrInfo::Kind::CBuffer,
            .ResourceIndex = resIdx,
            .StaticByteOffset = 0u,
            .Pointee = inst.type(),
        };
        if (::lc::xir_codegen::extraction_only(&inst)) {
            Pointers.emplace(&inst, ptr);
            return {};
        }
        return LoadPointer(ptr);
    }

    const auto handle = B.create_resource_handle(res, {}, prop.NonUniformIndexed);
    switch (inst.op()) {
        case xir::ResourceReadOp::TEXTURE2D_READ: {
            const auto coord = Get(inst.operand(1));
            const auto overload = ScalarType(binding.Component == Scalar::Float ? lc::Type::of<float>() : lc::Type::of<uint32_t>());
            const auto loaded = B.create_texture_load(handle, binding.Writable ? V{} : U(0), {coord[0], coord[1], V{}}, {}, overload);
            return {Extract(loaded, 0), Extract(loaded, 1), Extract(loaded, 2), Extract(loaded, 3)};
        }
        case xir::ResourceReadOp::BYTE_BUFFER_READ:
        case xir::ResourceReadOp::BYTE_BUFFER_VOLATILE_READ:
        case xir::ResourceReadOp::BUFFER_READ:
        case xir::ResourceReadOp::BUFFER_VOLATILE_READ: {
            const bool isByte = inst.op() == xir::ResourceReadOp::BYTE_BUFFER_READ || inst.op() == xir::ResourceReadOp::BYTE_BUFFER_VOLATILE_READ;
            const V baseByte = isByte ? GetScalar(inst.operand(1))
                                      : B.create_bin_op(Bin::Mul, GetScalar(inst.operand(1)), U(binding.ElementStride ? binding.ElementStride : 4u));
            std::vector<const lc::Type*> scalars;
            FlatScalars(inst.type(), scalars);
            Vec out;
            for (size_t i = 0; i < scalars.size();) {
                const size_t rem = scalars.size() - i;
                if (rem >= 4u) {
                    const V addr = i ? AddU(baseByte, U(uint32_t(i * 4u))) : baseByte;
                    const V loaded = B.create_raw_buffer_load(handle, addr, {}, 0xf, 4, I);
                    for (uint32_t k = 0; k < 4u; ++k) out.push_back(FromWord(Extract(loaded, k), scalars[i + k]));
                    i += 4u;
                } else {
                    const V addr = i ? AddU(baseByte, U(uint32_t(i * 4u))) : baseByte;
                    const V loaded = B.create_raw_buffer_load(handle, addr, {}, 1, 4, I);
                    out.push_back(FromWord(Extract(loaded, 0), scalars[i]));
                    ++i;
                }
            }
            return out;
        }
        default: throw std::invalid_argument("Unsupported DXIL ResourceReadOp");
    }
}

void DxilWriter::ResourceWrite(const xir::ResourceWriteInst& inst) {
    CheckDxilOpSupport(::lc::dxil::classify_resource_write_op(inst.op()), "resource write op");
    uint32_t resIdx = 0;
    const auto res = ResolveResource(inst.operand(0), resIdx);
    const auto& prop = Plan.Properties[resIdx];
    const auto& binding = prop.Desc;
    const dx::BlockId done = NeedsHelperGuard() ? BeginPixelWrite() : dx::BlockId{};
    const auto handle = B.create_resource_handle(res, {}, prop.NonUniformIndexed);
    switch (inst.op()) {
        case xir::ResourceWriteOp::TEXTURE2D_WRITE: {
            const auto coord = Get(inst.operand(1));
            const auto value = Get(inst.operand(2));
            const auto overload = ScalarType(binding.Component == Scalar::Float ? lc::Type::of<float>() : lc::Type::of<uint32_t>());
            B.create_texture_store(handle, {coord[0], coord[1], V{}}, {value[0], value[1], value[2], value[3]}, 0xf, overload);
            break;
        }
        case xir::ResourceWriteOp::BYTE_BUFFER_WRITE:
        case xir::ResourceWriteOp::BYTE_BUFFER_VOLATILE_WRITE:
        case xir::ResourceWriteOp::BUFFER_WRITE:
        case xir::ResourceWriteOp::BUFFER_VOLATILE_WRITE: {
            const bool isByte = inst.op() == xir::ResourceWriteOp::BYTE_BUFFER_WRITE || inst.op() == xir::ResourceWriteOp::BYTE_BUFFER_VOLATILE_WRITE;
            const V baseByte = isByte ? GetScalar(inst.operand(1))
                                      : B.create_bin_op(Bin::Mul, GetScalar(inst.operand(1)), U(binding.ElementStride ? binding.ElementStride : 4u));
            std::vector<const lc::Type*> scalars;
            FlatScalars(inst.operand(2)->type(), scalars);
            const auto value = Get(inst.operand(2));
            for (size_t i = 0; i < scalars.size(); ++i) {
                const V addr = i ? AddU(baseByte, U(uint32_t(i * 4u))) : baseByte;
                B.create_raw_buffer_store(handle, addr, {}, {ToWord(value[i], scalars[i]), V{}, V{}, V{}}, 1, 4, I);
            }
            break;
        }
        default: throw std::invalid_argument("Unsupported DXIL ResourceWriteOp");
    }
    if (done) EndPixelWrite(done);
}

Vec DxilWriter::ResourceQuery(const xir::ResourceQueryInst& inst) {
    CheckDxilOpSupport(::lc::dxil::classify_resource_query_op(inst.op()), "resource query op");
    uint32_t resIdx = 0;
    const auto res = ResolveResource(inst.operand(0), resIdx);
    const auto& prop = Plan.Properties[resIdx];
    const auto handle = B.create_resource_handle(res, {}, prop.NonUniformIndexed);
    switch (inst.op()) {
        case xir::ResourceQueryOp::TEXTURE2D_SIZE: {
            const V dims = Dx(Op::GetDimensions, {}, {handle, prop.Desc.Writable ? V{} : U(0)});
            return {Extract(dims, 0), Extract(dims, 1)};
        }
        case xir::ResourceQueryOp::BYTE_BUFFER_SIZE: {
            const V dims = Dx(Op::GetDimensions, {}, {handle, V{}});
            return {Extract(dims, 0)};
        }
        case xir::ResourceQueryOp::BUFFER_SIZE: {
            const V dims = Dx(Op::GetDimensions, {}, {handle, V{}});
            const uint32_t stride = std::max(1u, prop.Desc.ElementStride);
            return {stride == 1u ? Extract(dims, 0) : B.create_bin_op(Bin::UDiv, Extract(dims, 0), U(stride))};
        }
        default: throw std::invalid_argument("Unsupported DXIL ResourceQueryOp");
    }
}

Vec DxilWriter::Atomic(const xir::AtomicInst& inst) {
    CheckDxilOpSupport(::lc::dxil::classify_atomic_op(inst.op()), "atomic op");
    const bool isShared = inst.base() && inst.base()->isa<xir::AllocaInst>() &&
                          static_cast<const xir::AllocaInst*>(inst.base())->is_shared();
    const auto val = GetScalar(inst.value_uses().front()->value());
    using AO = xir::AtomicOp;
    dx::AtomicOp op = dx::AtomicOp::Add;
    switch (inst.op()) {
        case AO::FETCH_ADD: op = dx::AtomicOp::Add; break;
        case AO::FETCH_AND: op = dx::AtomicOp::And; break;
        case AO::FETCH_OR: op = dx::AtomicOp::Or; break;
        case AO::FETCH_XOR: op = dx::AtomicOp::Xor; break;
        case AO::FETCH_MIN: op = TypeScalar(inst.type()) == Scalar::Signed ? dx::AtomicOp::IMin : dx::AtomicOp::UMin; break;
        case AO::FETCH_MAX: op = TypeScalar(inst.type()) == Scalar::Signed ? dx::AtomicOp::IMax : dx::AtomicOp::UMax; break;
        case AO::EXCHANGE: op = dx::AtomicOp::Exchange; break;
        case AO::FETCH_SUB:
        case AO::COMPARE_EXCHANGE: break;
        default: throw std::invalid_argument("Unsupported DXIL atomic op");
    }
    if (isShared) {
        const auto& info = Pointers.at(inst.base());
        std::vector<const xir::Value*> indices;
        for (size_t i = 0; i < inst.index_count(); ++i) indices.push_back(inst.index_uses()[i]->value());
        const auto derived = DerivePointer(info, info.Pointee, indices.data(), indices.size());
        const V elemIdx = derived.DynamicFlatIndex ? AddU(derived.DynamicFlatIndex, U(derived.FlatIndex)) : U(derived.FlatIndex);
        const std::array<V, 2> idxs{U(0), elemIdx};
        const V ptr = B.create_gep(derived.SharedArrayType, derived.Base, idxs);
        if (inst.op() == AO::COMPARE_EXCHANGE) {
            // LLVM cmpxchg yields {old_value, success}; extract lane 0 to match XIR/SPIR-V semantics.
            return {Extract(B.create_atomic_cmp_xchg(ptr, val, GetScalar(inst.value_uses()[1]->value())), 0u)};
        }
        if (inst.op() == AO::FETCH_SUB) {
            return {B.create_atomic_rmw(dx::AtomicOp::Add, ptr, B.create_unary_op(dx::UnaryOp::Neg, val), dx::AtomicOrdering::Monotonic)};
        }
        return {B.create_atomic_rmw(op, ptr, val, dx::AtomicOrdering::Monotonic)};
    }
    uint32_t resIdx = 0;
    const auto res = ResolveResource(inst.base(), resIdx);
    const auto& prop = Plan.Properties[resIdx];
    const auto preBlock = B.build_point();
    const dx::BlockId done = NeedsHelperGuard() ? BeginPixelWrite() : dx::BlockId{};
    const auto handle = B.create_resource_handle(res, {}, prop.NonUniformIndexed);
    const V offset = B.create_bin_op(Bin::Mul, GetScalar(inst.index_uses().front()->value()), U(prop.Desc.ElementStride ? prop.Desc.ElementStride : 4u));
    V result{};
    if (inst.op() == AO::COMPARE_EXCHANGE) {
        result = B.create_atomic_compare_exchange(handle, {offset, V{}, V{}}, val, GetScalar(inst.value_uses()[1]->value()));
    } else if (inst.op() == AO::FETCH_SUB) {
        result = B.create_atomic_bin_op(handle, dx::AtomicOp::Add, {offset, V{}, V{}}, B.create_unary_op(dx::UnaryOp::Neg, val));
    } else {
        result = B.create_atomic_bin_op(handle, op, {offset, V{}, V{}}, val);
    }
    if (done) {
        const auto activeEnd = B.build_point();
        EndPixelWrite(done);
        const V phi = B.create_phi(ScalarType(inst.type()));
        B.add_phi_incoming(phi, result, activeEnd);
        B.add_phi_incoming(phi, U(0u), preBlock);
        result = phi;
    }
    return {result};
}

Vec DxilWriter::ThreadGroup(const xir::ThreadGroupInst& inst) {
    using TG = xir::ThreadGroupOp;
    const auto op = inst.op();
    if (::lc::raster::depth_mode(op) != ::lc::raster::Depth::none) {
        if (!DepthAddress) throw std::runtime_error("Missing DXIL depth output slot");
        const V depth = GetScalar(inst.operand(0));
        const dx::BlockId done = NeedsHelperGuard() ? BeginPixelWrite() : dx::BlockId{};
        B.create_store(depth, DepthAddress);
        if (done) EndPixelWrite(done);
        return {};
    }
    CheckDxilOpSupport(::lc::dxil::classify_thread_group_op(op), "thread-group op");
    const auto voidTy = B.make_void_type();
    auto wave = [&](Op opCode, dx::TypeId ty, std::initializer_list<V> args) {
        return B.create_wave_op(opCode, ty, {args.begin(), args.size()});
    };
    auto mapWave = [&](auto&& fn) {
        const auto a = Get(inst.operand(0));
        const auto* elem = inst.operand(0)->type()->is_vector() ? inst.operand(0)->type()->element() : inst.operand(0)->type();
        const auto ty = ScalarType(elem);
        Vec out;
        out.reserve(a.size());
        for (V x : a) out.push_back(fn(x, ty, elem));
        return out;
    };
    switch (op) {
        case TG::SHADER_EXECUTION_REORDER: return {};
        case TG::SYNCHRONIZE_BLOCK: {
            auto mode = dx::BarrierMode::SyncThreadGroup | dx::BarrierMode::TGSMFence;
            if (Plan.HasUavResources()) mode |= dx::BarrierMode::UAVFenceThreadGroup;
            B.create_barrier(mode);
            return {};
        }
        case TG::RASTER_QUAD_DDX:
        case TG::RASTER_QUAD_DDY: {
            const auto a = Get(inst.operand(0));
            const auto dxOp = op == TG::RASTER_QUAD_DDX ? Op::DerivFineX : Op::DerivFineY;
            Vec out;
            for (V x : a) out.push_back(Dx(dxOp, F, {x}));
            return out;
        }
        case TG::WARP_IS_FIRST_ACTIVE_LANE:
            return {B.create_wave_op(Op::WaveIsFirstLane, voidTy, {})};
        case TG::WARP_FIRST_ACTIVE_LANE: {
            const V active = B.make_bool_constant(true);
            const V ballot = wave(Op::WaveActiveBallot, voidTy, {active});
            V res{};
            for (int w = 3; w >= 0; --w) {
                const V word = Extract(ballot, uint32_t(w));
                const V bit = Dx(Op::FirstbitLo, I, {word});
                const V idx = w ? B.create_bin_op(Bin::Add, bit, U(uint32_t(w * 32))) : bit;
                if (!res) res = idx;
                else res = B.create_select(B.create_cmp(Pred::ICmpNE, word, U(0)), idx, res);
            }
            return {res};
        }
        case TG::WARP_ACTIVE_ALL:
            return {wave(Op::WaveAllTrue, voidTy, {GetScalar(inst.operand(0))})};
        case TG::WARP_ACTIVE_ANY:
            return {wave(Op::WaveAnyTrue, voidTy, {GetScalar(inst.operand(0))})};
        case TG::WARP_ACTIVE_ALL_EQUAL:
            return mapWave([&](V x, dx::TypeId ty, const lc::Type*) { return wave(Op::WaveActiveAllEqual, ty, {x}); });
        case TG::WARP_ACTIVE_BIT_MASK: {
            const V ballot = wave(Op::WaveActiveBallot, voidTy, {GetScalar(inst.operand(0))});
            return {Extract(ballot, 0), Extract(ballot, 1), Extract(ballot, 2), Extract(ballot, 3)};
        }
        case TG::WARP_ACTIVE_COUNT_BITS:
        case TG::WARP_PREFIX_COUNT_BITS:
            return {wave(op == TG::WARP_ACTIVE_COUNT_BITS ? Op::WaveAllBitCount : Op::WavePrefixBitCount,
                         voidTy, {GetScalar(inst.operand(0))})};
        case TG::WARP_ACTIVE_BIT_AND:
        case TG::WARP_ACTIVE_BIT_OR:
        case TG::WARP_ACTIVE_BIT_XOR: {
            const V kind = I8(op == TG::WARP_ACTIVE_BIT_AND ? kWaveBitAnd : op == TG::WARP_ACTIVE_BIT_OR ? kWaveBitOr : kWaveBitXor);
            return mapWave([&](V x, dx::TypeId ty, const lc::Type*) { return wave(Op::WaveActiveBit, ty, {x, kind}); });
        }
        case TG::WARP_ACTIVE_SUM:
        case TG::WARP_ACTIVE_PRODUCT:
        case TG::WARP_ACTIVE_MIN:
        case TG::WARP_ACTIVE_MAX:
        case TG::WARP_PREFIX_SUM:
        case TG::WARP_PREFIX_PRODUCT: {
            const V kind = I8((op == TG::WARP_ACTIVE_SUM || op == TG::WARP_PREFIX_SUM) ? kWaveOpSum
                              : (op == TG::WARP_ACTIVE_PRODUCT || op == TG::WARP_PREFIX_PRODUCT) ? kWaveOpProduct
                              : op == TG::WARP_ACTIVE_MIN ? kWaveOpMin
                                                          : kWaveOpMax);
            const bool isPrefix = op == TG::WARP_PREFIX_SUM || op == TG::WARP_PREFIX_PRODUCT;
            return mapWave([&](V x, dx::TypeId ty, const lc::Type* elem) {
                const V sgn = I8(elem->is_uint32() ? kSignedOpUnsigned : kSignedOpSigned);
                return wave(isPrefix ? Op::WavePrefixOp : Op::WaveActiveOp, ty, {x, kind, sgn});
            });
        }
        case TG::WARP_READ_LANE: {
            const V lane = GetScalar(inst.operand(1));
            return mapWave([&](V x, dx::TypeId ty, const lc::Type*) { return wave(Op::WaveReadLaneAt, ty, {x, lane}); });
        }
        case TG::WARP_READ_FIRST_ACTIVE_LANE:
            return mapWave([&](V x, dx::TypeId ty, const lc::Type*) { return wave(Op::WaveReadLaneFirst, ty, {x}); });
        default:
            throw std::invalid_argument("Unsupported DXIL ThreadGroupOp");
    }
}

Vec DxilWriter::Call(const xir::CallInst& inst) {
    const auto* callee = inst.callee();
    if (!callee) throw std::invalid_argument("DXIL call with null callee");
    if (callee->derived_function_tag() == xir::DerivedFunctionTag::CALLABLE) {
        const auto fnId = OutlinedFunctions.at(callee);
        std::vector<V> args;
        std::vector<const xir::Argument*> formals;
        for (const auto* f : callee->arguments()) formals.push_back(f);
        for (size_t i = 0; i < formals.size(); ++i) {
            if (formals[i]->is_reference()) {
                args.push_back(Pointers.at(inst.argument(i)).Base);
            } else {
                args.push_back(GetScalar(inst.argument(i)));
            }
        }
        if (DiscardHelpers.contains(callee) && DiscardedFlag) {
            args.push_back(DiscardedFlag);
        }
        const V ret = B.create_call(fnId, args);
        return callee->type() ? Vec{ret} : Vec{};
    }

    const auto sv = callee->name().value_or("");
    const std::string_view name{sv.data(), sv.size()};
    auto arg = [&](size_t i) { return GetScalar(inst.argument(i)); };
    if (name.starts_with("luciora_load_texel")) {
        uint32_t idx = 0;
        const auto tex = ResolveResource(inst.argument(0), idx);
        const auto overload = ScalarType(Plan.Properties[idx].Desc.Component == Scalar::Float ? lc::Type::of<float>() : lc::Type::of<uint32_t>());
        const V loaded = B.create_buffer_load(B.create_resource_handle(tex), arg(1), {}, overload);
        return {Extract(loaded, 0), Extract(loaded, 1), Extract(loaded, 2), Extract(loaded, 3)};
    }
    if (name.starts_with("luciora_sample2d") || name.starts_with("luciora_samplecube")) {
        uint32_t texIdx = 0, smpIdx = 0;
        const auto tex = B.create_resource_handle(ResolveResource(inst.argument(0), texIdx));
        const auto smp = B.create_resource_handle(ResolveResource(inst.argument(1), smpIdx));
        dx::TextureSampleArgs args;
        args.coord[0] = arg(2);
        args.coord[1] = arg(3);
        Op op = Op::Sample;
        if (name.starts_with("luciora_samplecube")) {
            args.coord[2] = arg(4);
            if (name.starts_with("luciora_samplecube_level")) {
                op = Op::SampleLevel;
                args.lod_or_bias = arg(5);
            }
        } else if (name.starts_with("luciora_sample2d_level")) {
            op = Op::SampleLevel;
            args.lod_or_bias = arg(4);
        } else if (name.starts_with("luciora_sample2d_grad")) {
            op = Op::SampleGrad;
            args.ddx[0] = arg(4);
            args.ddx[1] = arg(5);
            args.ddy[0] = arg(6);
            args.ddy[1] = arg(7);
        } else if (name.starts_with("luciora_sample2d_cmp")) {
            op = Op::SampleCmp;
            args.coord[2] = arg(4);
            args.compare_val = arg(5);
        }
        const V sample = B.create_texture_sample(op, tex, smp, args, F);
        if (name.starts_with("luciora_sample2d_cmp")) return {Extract(sample, 0)};
        return {Extract(sample, 0), Extract(sample, 1), Extract(sample, 2), Extract(sample, 3)};
    }
    throw std::invalid_argument("Unknown DXIL external callable: " + std::string(name));
}

dx::BlockId DxilWriter::BeginPixelWrite() {
    V helper{};
    if (UseNativeIsHelperLane()) {
        helper = Dx(Op::IsHelperLane, Z, {});
    } else {
        // SM 6.5: Coverage identifies original edge helpers; DiscardedFlag tracks lanes demoted by discard helper.
        const V coverage = Dx(Op::Coverage, I, {});
        helper = B.create_cmp(Pred::ICmpEQ, coverage, U(0u));
        if (DiscardedFlag) {
            const V discarded = B.create_cmp(Pred::ICmpNE, B.create_load(DiscardedFlag), U(0u));
            helper = B.create_bin_op(Bin::Or, helper, discarded);
        }
    }
    const auto active = B.make_block(CurrentFnId);
    const auto done = B.make_block(CurrentFnId);
    B.create_cond_branch(helper, done, active);
    B.set_build_point(active);
    return done;
}

void DxilWriter::EndPixelWrite(dx::BlockId done) {
    B.create_branch(done);
    B.set_build_point(done);
}

void DxilWriter::Declare(const std::vector<const xir::FunctionDefinition*>& postOrder) {
    using S = dx::SemanticKind;
    using K = dx::ResourceKind;
    using C = dx::CompType;
    using L = dx::InterpolationMode;
    dx::RootSignatureDesc root;
    Resources.resize(Plan.Properties.size());
    for (size_t idx = 0; idx < Plan.Properties.size(); ++idx) {
        const auto& prop = Plan.Properties[idx];
        const auto& b = prop.Desc;
        const auto& rp = DxilPlan.RootParameters[idx];
        using Range = dx::DescriptorRangeType;
        if (rp.IsRootConstants) {
            root.parameters.push_back(dx::RootParameterDesc::root_constants(rp.Slot, rp.Set, rp.Num32BitValues));
        } else {
            const auto kind = rp.Kind == Resource::Uniform ? Range::CBV : rp.Kind == Resource::Sampler ? Range::Sampler
                                                                         : rp.Writable                    ? Range::UAV
                                                                                                          : Range::SRV;
            dx::RootParameterDesc table;
            table.ranges.push_back({kind, rp.Count, rp.Slot, rp.Set});
            root.parameters.push_back(std::move(table));
        }
        const luisa::string name(b.Name.c_str());
        switch (b.Kind) {
            case Resource::Uniform:
            case Resource::Push: {
                const auto array = B.make_array_type(B.make_vector_type(I, 4), (b.Bytes + 15u) / 16u);
                const auto block = B.make_struct_type({&array, 1}, name);
                Resources[idx] = B.add_cbuffer({.name = name, .struct_type = block, .size_in_bytes = b.Bytes, .reg_slot = b.Slot, .reg_space = b.Set, .range_size = b.Count});
                break;
            }
            case Resource::Sampler:
                Resources[idx] = B.add_sampler({.name = name, .kind = b.Comparison ? dx::SamplerKind::Comparison : dx::SamplerKind::Default, .reg_slot = b.Slot, .reg_space = b.Set, .range_size = b.Count});
                break;
            case Resource::Raw:
                Resources[idx] = b.Writable
                                     ? B.add_uav({.name = name, .kind = K::RawBuffer, .reg_slot = b.Slot, .reg_space = b.Set, .range_size = b.Count, .is_globally_coherent = prop.GloballyCoherent})
                                     : B.add_srv({.name = name, .kind = K::RawBuffer, .reg_slot = b.Slot, .reg_space = b.Set, .range_size = b.Count});
                break;
            case Resource::Texture:
            case Resource::Texel: {
                if (b.Attachment) throw std::invalid_argument("Subpass inputs are Vulkan-only");
                const auto view = ViewType(b);
                const auto kind = view == lc::Type::custom("TexCubeView") ? K::TextureCube : view == lc::Type::custom("Tex2DArrayView") ? K::Texture2DArray
                                                                                           : view == lc::Type::custom("TexelBufferView")  ? K::TypedBuffer
                                                                                                                                          : K::Texture2D;
                const auto comp = ToCompType(b.Component);
                Resources[idx] = b.Writable
                                     ? B.add_uav({.name = name, .kind = kind, .comp_type = comp, .reg_slot = b.Slot, .reg_space = b.Set, .range_size = b.Count, .is_globally_coherent = prop.GloballyCoherent})
                                     : B.add_srv({.name = name, .kind = kind, .comp_type = comp, .reg_slot = b.Slot, .reg_space = b.Set, .range_size = b.Count});
                break;
            }
        }
    }
    if (!B.set_root_signature(root)) throw std::runtime_error("Invalid DXIL root signature");

    // Declare TGSM globals across reachable functions.
    size_t sharedIdx = 0;
    for (const auto* def : postOrder) {
        def->traverse_instructions([&](const xir::Instruction* inst) {
            if (inst->derived_instruction_tag() != xir::DerivedInstructionTag::ALLOCA) return;
            const auto* allocaInst = static_cast<const xir::AllocaInst*>(inst);
            if (!allocaInst->is_shared()) return;
            const uint32_t words = FlatCount(allocaInst->type());
            const auto ty = Types.image_type(words);
            const auto name = luisa::string{"tgsm_"} + luisa::string{std::to_string(sharedIdx++).c_str()};
            const V global = B.add_group_shared_global(ty, name, 4u);
            SharedVars.emplace(allocaInst, std::pair{global, ty});
        });
    }

    if (!Plan.IsCompute()) {
        for (bool isOutput : {false, true}) {
            const auto& elems = isOutput ? DxilPlan.Outputs : DxilPlan.Inputs;
            for (const auto& elem : elems) {
                dx::SignatureElementDesc d;
                d.cols = elem.Width;
                d.comp_type = ToCompType(elem.Component);
                d.semantic_name = luisa::string{elem.SemanticName.c_str()};
                d.semantic_index = elem.SemanticIndex;
                switch (elem.Location) {
                    case Position:
                    case FragCoord: d.kind = S::Position; break;
                    case VertexIndex: d.kind = S::VertexID; break;
                    case InstanceIndex: d.kind = S::InstanceID; break;
                    case FrontFacing: d.kind = S::IsFrontFace; break;
                    default:
                        if (Plan.IsPixel() && isOutput) d.kind = S::Target;
                        break;
                }
                if (Plan.IsPixel() && !isOutput) {
                    if (d.kind == S::Position && (Plan.DepthMode == RhiDepthMode::GreaterEqual || Plan.DepthMode == RhiDepthMode::LessEqual)) {
                        d.interp_mode = L::LinearNoperspectiveCentroid;
                    } else {
                        d.interp_mode = ToInterpMode(elem.Mode, elem.Component, d.kind == S::Position);
                    }
                }
                const uint32_t sig = isOutput ? B.add_output_signature_element(d) : B.add_input_signature_element(d);
                (isOutput ? Outputs : Inputs)[elem.Location] = sig;
                if (!isOutput && elem.Location == FrontFacing) FrontFaceSig = sig;
                if (!isOutput && elem.Location == InstanceIndex) BaseInstanceSig = sig;
            }
        }
        if (Plan.NeedFrontFace && FrontFaceSig == UINT32_MAX) {
            dx::SignatureElementDesc d;
            d.cols = 1;
            d.comp_type = C::U32;
            d.semantic_name = "SV_IsFrontFace";
            d.kind = S::IsFrontFace;
            d.interp_mode = L::Constant;
            FrontFaceSig = B.add_input_signature_element(d);
        }
        if (Plan.NeedBaseInstance && BaseInstanceSig == UINT32_MAX) {
            dx::SignatureElementDesc d;
            d.cols = 1;
            d.comp_type = C::U32;
            d.semantic_name = "SV_InstanceID";
            d.kind = S::InstanceID;
            BaseInstanceSig = B.add_input_signature_element(d);
        }
        if (Plan.IsPixel() && Plan.DepthMode != RhiDepthMode::None) {
            dx::SignatureElementDesc d;
            d.cols = 1;
            d.comp_type = C::F32;
            if (Plan.DepthMode == RhiDepthMode::GreaterEqual) {
                d.semantic_name = "SV_DepthGreaterEqual";
                d.kind = S::DepthGreaterEqual;
            } else if (Plan.DepthMode == RhiDepthMode::LessEqual) {
                d.semantic_name = "SV_DepthLessEqual";
                d.kind = S::DepthLessEqual;
            } else {
                d.semantic_name = "SV_Depth";
                d.kind = S::Depth;
            }
            DepthSig = B.add_output_signature_element(d);
        }
        if (!B.pack_signatures()) throw std::runtime_error("DXIL signature packing failed");
    }
}

void DxilWriter::DeclareOutlined(const xir::CallableFunction* callable, size_t ordinal) {
    std::vector<dx::TypeId> paramTypes;
    bool hasRefOrDiscard = false;
    for (const auto* arg : callable->arguments()) {
        if (arg->is_reference()) {
            paramTypes.push_back(B.make_pointer_type(I, dx::AddressSpace::Default));
            hasRefOrDiscard = true;
        } else if (arg->is_value()) {
            paramTypes.push_back(Types.register_type(arg->type()));
        } else {
            throw std::invalid_argument("Outlined DXIL callable cannot have resource parameter");
        }
    }
    bool hasDiscard = false;
    callable->traverse_instructions([&](const xir::Instruction* inst) {
        if (inst->derived_instruction_tag() == xir::DerivedInstructionTag::RASTER_DISCARD) {
            hasRefOrDiscard = true;
            hasDiscard = true;
        }
    });
    if (hasDiscard && !UseNativeIsHelperLane()) {
        paramTypes.push_back(B.make_pointer_type(I, dx::AddressSpace::Default));
        DiscardHelpers.insert(callable);
    }
    const dx::TypeId retTy = callable->type() ? Types.register_type(callable->type()) : B.make_void_type();
    const auto fnTy = B.make_function_type(retTy, paramTypes);
    const std::string name = "xir_callable" + std::to_string(ordinal);
    const auto fnId = B.make_function(fnTy, luisa::string{name.c_str()}, dx::Linkage::Internal, hasRefOrDiscard);
    OutlinedFunctions.emplace(callable, fnId);
}

void DxilWriter::EmitFunction(const xir::FunctionDefinition& fnDef, dx::FunctionId fnId, bool isEntry) {
    CurrentFnId = fnId;
    DiscardedFlag = V{};
    Values.clear();
    Pointers.clear();

    if (isEntry) {
        if (Plan.StageInputArg) {
            Pointers.emplace(Plan.StageInputArg, PtrInfo{.Storage = PtrInfo::Kind::StageInput, .Pointee = Plan.StageInputArg->type()});
        }
        for (const auto& [arg, idx] : Plan.ArgBindings) {
            if (Plan.Properties[idx].Desc.Kind == Resource::Uniform || Plan.Properties[idx].Desc.Kind == Resource::Push) {
                Pointers.emplace(arg, PtrInfo{.Storage = PtrInfo::Kind::CBuffer, .ResourceIndex = idx, .Pointee = arg->type()});
            }
        }
    } else {
        std::vector<const xir::Argument*> formals;
        for (const auto* f : fnDef.arguments()) formals.push_back(f);
        for (size_t i = 0; i < formals.size(); ++i) {
            const V param = B.function_param(fnId, uint32_t(i));
            if (formals[i]->is_reference()) {
                Pointers.emplace(formals[i], PtrInfo{.Storage = PtrInfo::Kind::Local, .Base = param, .Pointee = formals[i]->type()});
            } else {
                Values.emplace(formals[i], Vec{param});
            }
        }
        if (DiscardHelpers.contains(&fnDef)) {
            DiscardedFlag = B.function_param(fnId, uint32_t(formals.size()));
        }
    }

    for (const auto& [allocaInst, entry] : SharedVars) {
        Pointers.emplace(allocaInst, PtrInfo{.Storage = PtrInfo::Kind::Shared, .Base = entry.first, .Pointee = allocaInst->type(), .SharedArrayType = entry.second});
    }

    std::vector<xir::BasicBlock*> order;
    std::map<const xir::BasicBlock*, dx::BlockId> blocks;
    std::vector<const xir::PhiInst*> phis;
    const_cast<xir::FunctionDefinition&>(fnDef).traverse_basic_blocks(
        xir::BasicBlockTraversalOrder::REVERSE_POST_ORDER,
        [&](xir::BasicBlock* block) { order.push_back(block); });
    for (auto* block : order) blocks.emplace(block, B.make_block(fnId));

    // Hoist all local allocas (and fragment depth slot) into the entry block.
    if (!order.empty()) {
        B.set_build_point(blocks.at(order.front()));
        if (isEntry && DepthSig != UINT32_MAX) {
            DepthAddress = B.create_alloca(F, {});
        }
        if (isEntry && NeedsHelperGuard() && !UseNativeIsHelperLane()) {
            DiscardedFlag = B.create_alloca(I, {});
            B.create_store(U(0u), DiscardedFlag);
        }
        for (auto* block : order) {
            for (auto* inst : block->instructions()) {
                if (inst->derived_instruction_tag() != xir::DerivedInstructionTag::ALLOCA) continue;
                auto* allocaInst = static_cast<xir::AllocaInst*>(inst);
                if (allocaInst->is_shared()) continue;
                const uint32_t count = FlatCount(allocaInst->type());
                const V slot = B.create_alloca(I, U(count));
                Pointers.emplace(allocaInst, PtrInfo{.Storage = PtrInfo::Kind::Local, .Base = slot, .Pointee = allocaInst->type()});
            }
        }
    }

    for (auto* block : order) {
        B.set_build_point(blocks.at(block));
        for (auto* inst : block->instructions()) {
            using Tag = xir::DerivedInstructionTag;
            switch (inst->derived_instruction_tag()) {
                case Tag::ALLOCA:
                case Tag::ASSUME:
                    break;
                case Tag::GEP: {
                    auto* gep = static_cast<xir::GEPInst*>(inst);
                    std::vector<const xir::Value*> indices;
                    indices.reserve(gep->index_count());
                    for (size_t i = 0; i < gep->index_count(); ++i) indices.push_back(gep->index(i));
                    const auto& base = Pointers.at(gep->base());
                    Pointers.emplace(gep, DerivePointer(base, base.Pointee, indices.data(), indices.size()));
                    break;
                }
                case Tag::LOAD:
                    Values.emplace(inst, LoadPointer(Pointers.at(static_cast<xir::LoadInst*>(inst)->variable())));
                    break;
                case Tag::STORE: {
                    auto* st = static_cast<xir::StoreInst*>(inst);
                    StorePointer(Pointers.at(st->variable()), Get(st->value()));
                    break;
                }
                case Tag::CALL: {
                    auto vals = Call(*static_cast<xir::CallInst*>(inst));
                    if (inst->type()) Values.emplace(inst, std::move(vals));
                    break;
                }
                case Tag::CAST:
                    Values.emplace(inst, Cast(*static_cast<xir::CastInst*>(inst)));
                    break;
                case Tag::ARITHMETIC: {
                    auto vals = Arithmetic(*static_cast<xir::ArithmeticInst*>(inst));
                    if (!Pointers.contains(inst)) Values.emplace(inst, std::move(vals));
                    break;
                }
                case Tag::RESOURCE_READ: {
                    auto vals = ResourceRead(*static_cast<xir::ResourceReadInst*>(inst));
                    if (!Pointers.contains(inst)) Values.emplace(inst, std::move(vals));
                    break;
                }
                case Tag::RESOURCE_WRITE:
                    ResourceWrite(*static_cast<xir::ResourceWriteInst*>(inst));
                    break;
                case Tag::RESOURCE_QUERY:
                    Values.emplace(inst, ResourceQuery(*static_cast<xir::ResourceQueryInst*>(inst)));
                    break;
                case Tag::ATOMIC:
                    Values.emplace(inst, Atomic(*static_cast<xir::AtomicInst*>(inst)));
                    break;
                case Tag::THREAD_GROUP: {
                    auto vals = ThreadGroup(*static_cast<xir::ThreadGroupInst*>(inst));
                    if (inst->type()) Values.emplace(inst, std::move(vals));
                    break;
                }
                case Tag::PHI: {
                    auto* phi = static_cast<xir::PhiInst*>(inst);
                    phis.push_back(phi);
                    std::vector<const lc::Type*> scalars;
                    FlatScalars(phi->type(), scalars);
                    Vec nodes;
                    for (const auto* s : scalars) nodes.push_back(B.create_phi(ScalarType(s)));
                    Values.emplace(phi, std::move(nodes));
                    break;
                }
                case Tag::BRANCH:
                    B.create_branch(blocks.at(static_cast<xir::BranchInst*>(inst)->target_block()));
                    break;
                case Tag::CONDITIONAL_BRANCH: {
                    auto* br = static_cast<xir::ConditionalBranchInst*>(inst);
                    B.create_cond_branch(GetScalar(br->condition()), blocks.at(br->true_block()), blocks.at(br->false_block()));
                    break;
                }
                case Tag::INDEXED_BRANCH: {
                    auto* sw = static_cast<xir::IndexedBranchInst*>(inst);
                    const V selector = GetScalar(sw->value());
                    const auto defaultBlock = blocks.at(sw->default_block());
                    const V swInst = B.create_switch(selector, defaultBlock, uint32_t(sw->case_count()));
                    for (size_t i = 0; i < sw->case_count(); ++i) {
                        const uint64_t val = sw->case_value(i);
                        B.add_switch_case(swInst, B.make_int_constant(32, val, sw->value()->type()->is_int32()), blocks.at(sw->case_block(i)));
                    }
                    break;
                }
                case Tag::RASTER_DISCARD:
                    if (DiscardedFlag) B.create_store(U(1u), DiscardedFlag);
                    (void)Dx(Op::Discard, B.make_void_type(), {B.make_bool_constant(true)});
                    B.create_return();
                    break;
                case Tag::RETURN: {
                    auto* ret = static_cast<xir::ReturnInst*>(inst);
                    if (!isEntry) {
                        if (ret->return_value()) B.create_return(GetScalar(ret->return_value()));
                        else B.create_return();
                        break;
                    }
                    if (!Plan.IsCompute() && (ret->return_value() || (DepthSig != UINT32_MAX && DepthAddress))) {
                        const dx::BlockId done = NeedsHelperGuard() ? BeginPixelWrite() : dx::BlockId{};
                        if (ret->return_value()) {
                            const auto retVals = Get(ret->return_value());
                            const auto* retType = fnDef.type();
                            if (retType->is_structure()) {
                                uint32_t offset = 0;
                                for (size_t i = 0; i < retType->members().size(); ++i) {
                                    const uint32_t loc = Plan.OutputMemberToLocation.at(uint32_t(i));
                                    const uint32_t sig = Outputs.at(loc);
                                    const uint32_t width = TypeWidth(retType->members()[i]);
                                    for (uint32_t c = 0; c < width; ++c) B.create_store_output(sig, U(0), uint8_t(c), retVals.at(offset + c));
                                    offset += width;
                                }
                            } else {
                                const uint32_t sig = Outputs.at(Plan.OutputMemberToLocation.at(0u));
                                for (uint32_t c = 0; c < retVals.size(); ++c) B.create_store_output(sig, U(0), uint8_t(c), retVals[c]);
                            }
                        }
                        if (DepthSig != UINT32_MAX && DepthAddress) {
                            B.create_store_output(DepthSig, U(0), 0u, B.create_load(DepthAddress));
                        }
                        if (done) EndPixelWrite(done);
                    }
                    B.create_return();
                    break;
                }
                case Tag::UNREACHABLE:
                    B.create_unreachable();
                    break;
                default:
                    throw std::invalid_argument("Unsupported XIR instruction in DXIL emitter: " + std::to_string(int(inst->derived_instruction_tag())));
            }
        }
    }
    for (auto* phi : phis) {
        auto& dst = Values.at(phi);
        for (size_t k = 0; k < phi->incoming_count(); ++k) {
            auto [value, block] = phi->incoming(k);
            const auto src = Get(value);
            for (size_t lane = 0; lane < dst.size(); ++lane) B.add_phi_incoming(dst[lane], src[lane], blocks.at(block));
        }
    }
}

}  // namespace

Stage EmitDxil(const RhiStageAbiPlan& desc, xir::Module& module) {
    const auto wanted = desc.IsCompute() ? xir::DerivedFunctionTag::KERNEL : xir::DerivedFunctionTag::RASTER_STAGE;
    const xir::FunctionDefinition* entry = nullptr;
    for (const auto* f : module.function_list()) {
        if (f->derived_function_tag() == wanted) {
            entry = static_cast<const xir::FunctionDefinition*>(f);
            break;
        }
    }
    if (!entry) throw std::runtime_error("Missing entry function for DXIL emission");

    std::set<const xir::Function*> visited;
    std::vector<const xir::FunctionDefinition*> postOrder;
    CollectPostOrder(entry, visited, postOrder);

    DxilWriter w(desc, module);
    w.Declare(postOrder);

    std::vector<const xir::CallableFunction*> callables;
    for (const auto* def : postOrder) {
        if (def->derived_function_tag() == xir::DerivedFunctionTag::CALLABLE) {
            callables.push_back(static_cast<const xir::CallableFunction*>(def));
        }
    }
    for (size_t i = 0; i < callables.size(); ++i) w.DeclareOutlined(callables[i], i);
    for (const auto* callable : callables) w.EmitFunction(*callable, w.OutlinedFunctions.at(callable), false);

    auto& b = w.B;
    const auto fnId = b.make_function(b.make_function_type(b.make_void_type(), {}), "main", dx::Linkage::External);
    w.EmitFunction(*entry, fnId, true);
    b.set_entry_function(fnId, "main");

    // The device binds a single merged VS/PS layout. A per-stage root signature must not override it.
    dx::BuildOptions options;
    options.strip_root_signature = true;
    auto code = b.build(options);
    if (!code) throw std::runtime_error(code.diagnostics.format_all().c_str());

    Stage result;
    result.Interface = desc.BuildReflection();
    result.Dxil.assign(code.container_bytes.begin(), code.container_bytes.end());
    return result;
}

}  // namespace luciora::compiler
