#include <luciora/shader/xir_dxil_emitter.h>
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
#include <luisa/xir/special_register.h>
#include <luisa/xir/undefined.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>

namespace luciora::compiler {
namespace {
namespace dx = luisa::dxil;
namespace xir = lc::xir;
using V = dx::ValueId;
using Vec = std::vector<V>;
using Bin = dx::BinaryOp;
using Op = dx::DxilOpCode;
using Pred = dx::CmpPred;

uint32_t FlatCount(const lc::Type* t) {
    if (t->is_scalar()) return 1;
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

struct PtrInfo {
    enum class Kind { Local,
                      CBuffer,
                      StageInput };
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
};

struct Writer {
    const ResolvedStage& Desc;
    dx::Builder B;
    dx::TypeId I = B.make_int_type(32), F = B.make_float_type(32), Z = B.make_bool_type();
    std::map<const xir::Value*, Vec> Values;
    std::map<const xir::Value*, PtrInfo> Pointers;
    std::map<const xir::AllocaInst*, const xir::ValueArgument*> ImmutableArgAliases;
    std::map<uint32_t, uint32_t> Inputs, Outputs;
    std::vector<dx::ResourceId> Resources;
    uint32_t FrontFaceSig{UINT32_MAX};
    bool NeedFrontFace{};
    bool NeedBaseInstance{};
    uint32_t BaseInstanceSig{UINT32_MAX};

    explicit Writer(const ResolvedStage& desc)
        : Desc(desc),
          B({desc.Compute ? dx::ShaderKind::Compute : desc.Pixel ? dx::ShaderKind::Pixel
                                                                 : dx::ShaderKind::Vertex,
             6, 5}) {
        if (desc.Compute) B.set_compute_props(desc.BlockSize[0], desc.BlockSize[1], desc.BlockSize[2]);
        B.set_disable_math_refactoring(desc.PreciseMath && !desc.Pixel && !desc.Compute);
    }

    V U(uint32_t value) { return B.make_int_constant(32, value); }
    V AddU(V a, V b) { return a ? (b ? B.create_bin_op(Bin::Add, a, b) : a) : b; }
    V Extract(V v, uint32_t index) { return B.create_extract_value(v, {&index, 1}); }
    V Dx(Op op, dx::TypeId type, std::initializer_list<V> args) { return B.create_dxil_op(op, type, {args.begin(), args.size()}); }
    dx::TypeId ScalarType(const lc::Type* type);
    dx::TypeId ScalarType(Scalar s);
    V ToWord(V value, const lc::Type* type);
    V FromWord(V word, const lc::Type* type);
    V ReadCBufferWord(uint32_t resourceIndex, V byteOffset);
    Vec LoadCBuffer(uint32_t resourceIndex, uint32_t staticByteOffset, V dynamicByteOffset, const lc::Type* type);
    Vec Get(const xir::Value* value);
    V GetScalar(const xir::Value* value, size_t lane = 0);
    Vec Constant(const lc::Type* type, const void* raw);
    Vec Special(const xir::SpecialRegister& reg);
    PtrInfo DerivePointer(const xir::GEPInst& inst);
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
    dx::ResourceId ResolveExtResource(uint32_t set, uint32_t slot, uint32_t& outIndex);
    void ScanModule(xir::FunctionDefinition& fn);
    Reflection Declare();
    void Emit(xir::FunctionDefinition& entry, dx::FunctionId fn);
};

dx::TypeId Writer::ScalarType(Scalar s) {
    if (s == Scalar::Boolean) return Z;
    if (s == Scalar::Float) return F;
    return I;
}

dx::TypeId Writer::ScalarType(const lc::Type* t) {
    if (t->is_bool()) return Z;
    if (t->is_int32() || t->is_uint32()) return I;
    if (t->is_float32()) return F;
    throw std::invalid_argument("Unsupported DXIL scalar type");
}

V Writer::ToWord(V value, const lc::Type* type) {
    if (type->is_bool()) return B.create_cast(dx::CastOp::ZExt, value, I);
    if (type->is_float32()) return B.create_cast(dx::CastOp::BitCast, value, I);
    return value;
}

V Writer::FromWord(V word, const lc::Type* type) {
    if (type->is_bool()) return B.create_cmp(Pred::ICmpNE, word, U(0));
    if (type->is_float32()) return B.create_cast(dx::CastOp::BitCast, word, F);
    return word;
}

V Writer::ReadCBufferWord(uint32_t resourceIndex, V byteOffset) {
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

Vec Writer::LoadCBuffer(uint32_t resourceIndex, uint32_t staticByteOffset, V dynamicByteOffset, const lc::Type* type) {
    if (type->is_scalar()) {
        const V addr = dynamicByteOffset ? AddU(dynamicByteOffset, U(staticByteOffset)) : U(staticByteOffset);
        if (!dynamicByteOffset) {
            auto handle = B.create_resource_handle(Resources.at(resourceIndex));
            auto packed = B.create_cbuffer_load_legacy(handle, U(staticByteOffset / 16), I);
            return {FromWord(Extract(packed, (staticByteOffset / 4) % 4), type)};
        }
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
    throw std::invalid_argument("Unsupported CBuffer type");
}

Vec Writer::Constant(const lc::Type* t, const void* raw) {
    const auto* bytes = static_cast<const std::byte*>(raw);
    if (t->is_bool()) {
        bool v{};
        std::memcpy(&v, bytes, sizeof(v));
        return {B.make_bool_constant(v)};
    }
    if (t->is_float32()) {
        float v{};
        std::memcpy(&v, bytes, sizeof(v));
        return {B.make_float_constant(v)};
    }
    if (t->is_int32()) {
        int32_t v{};
        std::memcpy(&v, bytes, sizeof(v));
        return {U(uint32_t(v))};
    }
    if (t->is_uint32()) {
        uint32_t v{};
        std::memcpy(&v, bytes, sizeof(v));
        return {U(v)};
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
    throw std::invalid_argument("Unsupported DXIL constant type");
}

Vec Writer::Special(const xir::SpecialRegister& reg) {
    using Tag = xir::DerivedSpecialRegisterTag;
    switch (reg.derived_special_register_tag()) {
        case Tag::DISPATCH_ID: return {B.create_thread_id(0), B.create_thread_id(1), B.create_thread_id(2)};
        case Tag::THREAD_ID: return {B.create_thread_id_in_group(0), B.create_thread_id_in_group(1), B.create_thread_id_in_group(2)};
        case Tag::BLOCK_ID: return {B.create_group_id(0), B.create_group_id(1), B.create_group_id(2)};
        case Tag::BLOCK_SIZE: return {U(Desc.BlockSize[0]), U(Desc.BlockSize[1]), U(Desc.BlockSize[2])};
        case Tag::RASTER_FRONT_FACING: {
            auto v = B.create_load_input(FrontFaceSig, U(0), 0);
            return {B.create_cmp(Pred::ICmpNE, v, U(0))};
        }
        case Tag::RASTER_BASE_INSTANCE: return {B.create_load_input(BaseInstanceSig, U(0), 0)};
        default: throw std::invalid_argument("Unsupported XIR special register in DXIL emitter");
    }
}

Vec Writer::Get(const xir::Value* v) {
    if (auto it = Values.find(v); it != Values.end()) return it->second;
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
            if (arg == Desc.StageInputArg) {
                PtrInfo ptr{.Storage = PtrInfo::Kind::StageInput, .Pointee = arg->type()};
                return LoadPointer(ptr);
            }
            if (auto it = Desc.ArgBindings.find(arg); it != Desc.ArgBindings.end() && arg->is_value()) {
                return LoadCBuffer(it->second, 0, {}, arg->type());
            }
            throw std::invalid_argument("Cannot load XIR argument as value");
        }
        default: throw std::invalid_argument("Missing DXIL value for XIR operand");
    }
}

V Writer::GetScalar(const xir::Value* v, size_t lane) {
    auto vals = Get(v);
    return vals.at(vals.size() == 1 ? 0 : lane);
}

PtrInfo Writer::DerivePointer(const xir::GEPInst& inst) {
    PtrInfo ptr = Pointers.at(inst.base());
    const lc::Type* curr = ptr.Pointee;
    for (size_t i = 0; i < inst.index_count(); ++i) {
        const auto* idxVal = inst.index(i);
        const bool isConst = idxVal->derived_value_tag() == xir::DerivedValueTag::CONSTANT;
        const auto readConst = [&]() -> uint32_t {
            const auto& c = *static_cast<const xir::Constant*>(idxVal);
            return c.type()->is_int32() ? uint32_t(c.as<int32_t>()) : c.as<uint32_t>();
        };
        if (curr->is_structure()) {
            if (!isConst) throw std::invalid_argument("Dynamic struct member GEP not supported");
            const uint32_t m = readConst();
            if (ptr.Storage == PtrInfo::Kind::StageInput) {
                ptr.InputMember = m;
                ptr.InputComponent = 0;
            } else if (ptr.Storage == PtrInfo::Kind::CBuffer) {
                ptr.StaticByteOffset += LayoutMemberOffset(curr, m);
            } else {
                ptr.FlatIndex += FlatMemberOffset(curr, m);
            }
            curr = curr->members()[m];
        } else if (curr->is_array() || curr->is_vector() || curr->is_matrix()) {
            const lc::Type* elem = curr->is_matrix() ? lc::Type::vector(lc::Type::of<float>(), curr->dimension()) : curr->element();
            if (ptr.Storage == PtrInfo::Kind::StageInput) {
                if (!isConst) throw std::invalid_argument("Dynamic stage input component GEP not supported");
                ptr.InputComponent += readConst();
            } else if (ptr.Storage == PtrInfo::Kind::CBuffer) {
                const uint32_t stride = LayoutElementStride(curr);
                if (isConst) {
                    ptr.StaticByteOffset += readConst() * stride;
                } else {
                    const V delta = B.create_bin_op(Bin::Mul, GetScalar(idxVal), U(stride));
                    ptr.DynamicByteOffset = AddU(ptr.DynamicByteOffset, delta);
                }
            } else {
                const uint32_t stride = FlatCount(elem);
                if (isConst) {
                    ptr.FlatIndex += readConst() * stride;
                } else {
                    const V delta = B.create_bin_op(Bin::Mul, GetScalar(idxVal), U(stride));
                    ptr.DynamicFlatIndex = AddU(ptr.DynamicFlatIndex, delta);
                }
            }
            curr = elem;
        } else {
            throw std::invalid_argument("Invalid GEP base type");
        }
    }
    ptr.Pointee = curr;
    return ptr;
}

Vec Writer::LoadPointer(const PtrInfo& ptr) {
    if (ptr.Storage == PtrInfo::Kind::CBuffer) {
        return LoadCBuffer(ptr.ResourceIndex, ptr.StaticByteOffset, ptr.DynamicByteOffset, ptr.Pointee);
    }
    if (ptr.Storage == PtrInfo::Kind::StageInput) {
        if (ptr.InputMember == UINT32_MAX && ptr.Pointee->is_structure()) {
            Vec out;
            for (size_t i = 0; i < ptr.Pointee->members().size(); ++i) {
                PtrInfo m = ptr;
                m.InputMember = uint32_t(i);
                m.InputComponent = 0;
                m.Pointee = ptr.Pointee->members()[i];
                auto sub = LoadPointer(m);
                out.insert(out.end(), sub.begin(), sub.end());
            }
            return out;
        }
        const uint32_t loc = Desc.InputMemberToLocation.at(ptr.InputMember);
        const uint32_t sig = Inputs.at(loc);
        const uint32_t width = TypeWidth(ptr.Pointee);
        Vec out;
        for (uint32_t c = 0; c < width; ++c) {
            V v = B.create_load_input(sig, U(0), uint8_t(ptr.InputComponent + c));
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
        const V gep = B.create_gep(I, ptr.Base, {&idx, 1});
        out.push_back(FromWord(B.create_load(gep), scalars[k]));
    }
    return out;
}

void Writer::StorePointer(const PtrInfo& ptr, const Vec& value) {
    if (ptr.Storage != PtrInfo::Kind::Local) throw std::invalid_argument("Cannot store to non-local pointer");
    std::vector<const lc::Type*> scalars;
    FlatScalars(ptr.Pointee, scalars);
    if (scalars.size() != value.size()) throw std::invalid_argument("Store scalar count mismatch");
    for (uint32_t k = 0; k < scalars.size(); ++k) {
        const V idx = ptr.DynamicFlatIndex ? AddU(ptr.DynamicFlatIndex, U(ptr.FlatIndex + k)) : U(ptr.FlatIndex + k);
        const V gep = B.create_gep(I, ptr.Base, {&idx, 1});
        B.create_store(ToWord(value[k], scalars[k]), gep);
    }
}

dx::ResourceId Writer::ResolveResource(const xir::Value* val, uint32_t& outIndex) {
    if (val->derived_value_tag() != xir::DerivedValueTag::ARGUMENT) throw std::invalid_argument("Expected resource argument");
    outIndex = Desc.ArgBindings.at(static_cast<const xir::Argument*>(val));
    return Resources.at(outIndex);
}

dx::ResourceId Writer::ResolveExtResource(uint32_t set, uint32_t slot, uint32_t& outIndex) {
    outIndex = Desc.ExtBindings.at(BindingKey{set, slot});
    return Resources.at(outIndex);
}

Vec Writer::Cast(const xir::CastInst& inst) {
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

Vec Writer::Arithmetic(const xir::ArithmeticInst& inst) {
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
        auto base = Get(baseVal);
        const lc::Type* curr = baseVal->type();
        uint32_t offset = 0;
        const size_t idxStart = insert ? 2 : 1;
        for (size_t i = idxStart; i < inst.operand_count(); ++i) {
            const auto* idxVal = inst.operand(i);
            if (idxVal->derived_value_tag() != xir::DerivedValueTag::CONSTANT) {
                if (curr->is_vector() || curr->is_array()) {
                    const lc::Type* elem = curr->element();
                    const uint32_t elemCount = FlatCount(elem);
                    const V dyn = GetScalar(idxVal);
                    if (insert) {
                        const auto val = Get(inst.operand(1));
                        for (uint32_t e = 0; e < curr->dimension(); ++e) {
                            const V match = B.create_cmp(Pred::ICmpEQ, dyn, U(e));
                            for (uint32_t k = 0; k < elemCount; ++k) {
                                auto& slot = base[offset + e * elemCount + k];
                                slot = B.create_select(match, val[k], slot);
                            }
                        }
                        return base;
                    }
                    Vec out(base.begin() + offset, base.begin() + offset + elemCount);
                    for (uint32_t e = 1; e < curr->dimension(); ++e) {
                        const V match = B.create_cmp(Pred::ICmpEQ, dyn, U(e));
                        for (uint32_t k = 0; k < elemCount; ++k) {
                            out[k] = B.create_select(match, base[offset + e * elemCount + k], out[k]);
                        }
                    }
                    return out;
                }
                throw std::invalid_argument("Dynamic struct extract/insert unsupported");
            }
            const auto& c = *static_cast<const xir::Constant*>(idxVal);
            const uint32_t idx = c.type()->is_int32() ? uint32_t(c.as<int32_t>()) : c.as<uint32_t>();
            if (curr->is_structure()) {
                offset += FlatMemberOffset(curr, idx);
                curr = curr->members()[idx];
            } else if (curr->is_matrix()) {
                const auto* col = lc::Type::vector(lc::Type::of<float>(), curr->dimension());
                offset += idx * FlatCount(col);
                curr = col;
            } else {
                offset += idx * FlatCount(curr->element());
                curr = curr->element();
            }
        }
        const uint32_t width = FlatCount(curr);
        if (insert) {
            const auto val = Get(inst.operand(1));
            std::copy_n(val.begin(), width, base.begin() + offset);
            return base;
        }
        return Vec(base.begin() + offset, base.begin() + offset + width);
    }
    if (opCode == A::SHUFFLE) {
        const auto a = Get(inst.operand(0));
        Vec out;
        out.reserve(inst.operand_count() - 1);
        for (size_t i = 1; i < inst.operand_count(); ++i) {
            const auto* idxVal = inst.operand(i);
            if (idxVal->derived_value_tag() == xir::DerivedValueTag::CONSTANT) {
                const auto& c = *static_cast<const xir::Constant*>(idxVal);
                const uint32_t idx = c.type()->is_int32() ? uint32_t(c.as<int32_t>()) : c.as<uint32_t>();
                out.push_back(a.at(idx));
            } else {
                const V dyn = GetScalar(idxVal);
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
    const auto* srcElem = srcType->is_vector() ? srcType->element() : srcType;
    const bool fp = srcElem->is_float32(), si = srcElem->is_int32();
    const uint32_t width = FlatCount(inst.type());
    const auto outType = ScalarType(inst.type()->is_vector() ? inst.type()->element() : inst.type());
    const auto minOp = fp ? Op::FMin : si ? Op::IMin
                                          : Op::UMin;
    const auto maxOp = fp ? Op::FMax : si ? Op::IMax
                                          : Op::UMax;

    if (opCode == A::ALL || opCode == A::ANY) {
        const auto a = Get(inst.operand(0));
        V acc = a[0];
        for (size_t k = 1; k < a.size(); ++k) acc = B.create_bin_op(opCode == A::ALL ? Bin::And : Bin::Or, acc, a[k]);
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
    if (opCode == A::MATRIX_LINALG_MUL) {
        const auto* lt = inst.operand(0)->type();
        const auto* rt = inst.operand(1)->type();
        const auto a = Get(inst.operand(0));
        const auto b = Get(inst.operand(1));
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
            case A::BINARY_ADD: r = bin(fp ? Bin::FAdd : Bin::Add); break;
            case A::BINARY_SUB: r = bin(fp ? Bin::FSub : Bin::Sub); break;
            case A::BINARY_MUL: r = bin(fp ? Bin::FMul : Bin::Mul); break;
            case A::BINARY_DIV: r = bin(fp ? Bin::FDiv : si ? Bin::SDiv
                                                            : Bin::UDiv); break;
            case A::BINARY_MOD: r = bin(fp ? Bin::FRem : si ? Bin::SRem
                                                            : Bin::URem); break;
            case A::BINARY_BIT_AND: r = bin(Bin::And); break;
            case A::BINARY_BIT_OR: r = bin(Bin::Or); break;
            case A::BINARY_BIT_XOR: r = bin(Bin::Xor); break;
            case A::BINARY_SHIFT_LEFT: r = bin(Bin::Shl); break;
            case A::BINARY_SHIFT_RIGHT: r = bin(si ? Bin::AShr : Bin::LShr); break;
            case A::BINARY_LESS: r = cmp(fp ? Pred::FCmpOLT : si ? Pred::ICmpSLT
                                                                 : Pred::ICmpULT); break;
            case A::BINARY_LESS_EQUAL: r = cmp(fp ? Pred::FCmpOLE : si ? Pred::ICmpSLE
                                                                       : Pred::ICmpULE); break;
            case A::BINARY_GREATER: r = cmp(fp ? Pred::FCmpOGT : si ? Pred::ICmpSGT
                                                                    : Pred::ICmpUGT); break;
            case A::BINARY_GREATER_EQUAL: r = cmp(fp ? Pred::FCmpOGE : si ? Pred::ICmpSGE
                                                                          : Pred::ICmpUGE); break;
            case A::BINARY_EQUAL: r = cmp(fp ? Pred::FCmpOEQ : Pred::ICmpEQ); break;
            case A::BINARY_NOT_EQUAL: r = cmp(fp ? Pred::FCmpUNE : Pred::ICmpNE); break;
            case A::UNARY_MINUS: r = B.create_unary_op(fp ? dx::UnaryOp::FNeg : dx::UnaryOp::Neg, a); break;
            case A::UNARY_BIT_NOT: r = B.create_unary_op(dx::UnaryOp::Not, a); break;
            case A::SELECT: r = B.create_select(c, b, a); break;
            case A::MAX: r = Dx(maxOp, outType, {a, b}); break;
            case A::MIN: r = Dx(minOp, outType, {a, b}); break;
            case A::SATURATE: r = Dx(Op::Saturate, F, {a}); break;
            case A::CLAMP: r = Dx(minOp, outType, {Dx(maxOp, outType, {a, b}), c}); break;
            case A::POW: r = Dx(Op::Exp, F, {B.create_bin_op(Bin::FMul, Dx(Op::Log, F, {a}), b)}); break;
            case A::EXP: r = Dx(Op::Exp, F, {B.create_bin_op(Bin::FMul, a, B.make_float_constant(1.44269504f))}); break;
            case A::EXP2: r = Dx(Op::Exp, F, {a}); break;
            case A::LOG: r = B.create_bin_op(Bin::FMul, Dx(Op::Log, F, {a}), B.make_float_constant(0.69314718f)); break;
            case A::LOG2: r = Dx(Op::Log, F, {a}); break;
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

Vec Writer::ResourceRead(const xir::ResourceReadInst& inst) {
    uint32_t resIdx = 0;
    const auto res = ResolveResource(inst.operand(0), resIdx);
    const auto& binding = Desc.Resources[resIdx];
    const auto handle = B.create_resource_handle(res);
    switch (inst.op()) {
        case xir::ResourceReadOp::TEXTURE2D_READ: {
            const auto coord = Get(inst.operand(1));
            const auto comp = binding.Component;
            const auto overload = ScalarType(comp);
            const auto loaded = B.create_texture_load(handle, binding.Writable ? V{} : U(0), {coord[0], coord[1], V{}}, {}, overload);
            return {Extract(loaded, 0), Extract(loaded, 1), Extract(loaded, 2), Extract(loaded, 3)};
        }
        case xir::ResourceReadOp::BYTE_BUFFER_READ:
        case xir::ResourceReadOp::BUFFER_READ: {
            const V baseByte = inst.op() == xir::ResourceReadOp::BYTE_BUFFER_READ
                                   ? GetScalar(inst.operand(1))
                                   : B.create_bin_op(Bin::Mul, GetScalar(inst.operand(1)), U(binding.ElementStride ? binding.ElementStride : 4));
            std::vector<const lc::Type*> scalars;
            FlatScalars(inst.type(), scalars);
            Vec out;
            for (size_t i = 0; i < scalars.size();) {
                const size_t rem = scalars.size() - i;
                if (rem >= 4) {
                    const V addr = i ? AddU(baseByte, U(uint32_t(i * 4))) : baseByte;
                    const V loaded = B.create_raw_buffer_load(handle, addr, {}, 0xf, 4, I);
                    for (uint32_t k = 0; k < 4; ++k) out.push_back(FromWord(Extract(loaded, k), scalars[i + k]));
                    i += 4;
                } else {
                    const V addr = i ? AddU(baseByte, U(uint32_t(i * 4))) : baseByte;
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

void Writer::ResourceWrite(const xir::ResourceWriteInst& inst) {
    uint32_t resIdx = 0;
    const auto res = ResolveResource(inst.operand(0), resIdx);
    const auto& binding = Desc.Resources[resIdx];
    const auto handle = B.create_resource_handle(res);
    switch (inst.op()) {
        case xir::ResourceWriteOp::TEXTURE2D_WRITE: {
            const auto coord = Get(inst.operand(1));
            const auto value = Get(inst.operand(2));
            const auto overload = ScalarType(binding.Component);
            B.create_texture_store(handle, {coord[0], coord[1], V{}}, {value[0], value[1], value[2], value[3]}, 0xf, overload);
            return;
        }
        case xir::ResourceWriteOp::BYTE_BUFFER_WRITE:
        case xir::ResourceWriteOp::BUFFER_WRITE: {
            const V baseByte = inst.op() == xir::ResourceWriteOp::BYTE_BUFFER_WRITE
                                   ? GetScalar(inst.operand(1))
                                   : B.create_bin_op(Bin::Mul, GetScalar(inst.operand(1)), U(binding.ElementStride ? binding.ElementStride : 4));
            std::vector<const lc::Type*> scalars;
            FlatScalars(inst.operand(2)->type(), scalars);
            const auto value = Get(inst.operand(2));
            for (size_t i = 0; i < scalars.size(); ++i) {
                const V addr = i ? AddU(baseByte, U(uint32_t(i * 4))) : baseByte;
                B.create_raw_buffer_store(handle, addr, {}, {ToWord(value[i], scalars[i]), V{}, V{}, V{}}, 1, 4, I);
            }
            return;
        }
        default: throw std::invalid_argument("Unsupported DXIL ResourceWriteOp");
    }
}

Vec Writer::ResourceQuery(const xir::ResourceQueryInst& inst) {
    uint32_t resIdx = 0;
    const auto res = ResolveResource(inst.operand(0), resIdx);
    const auto handle = B.create_resource_handle(res);
    switch (inst.op()) {
        case xir::ResourceQueryOp::TEXTURE2D_SIZE: {
            const V dims = Dx(Op::GetDimensions, {}, {handle, Desc.Resources[resIdx].Writable ? V{} : U(0)});
            return {Extract(dims, 0), Extract(dims, 1)};
        }
        default: throw std::invalid_argument("Unsupported DXIL ResourceQueryOp");
    }
}

Vec Writer::Atomic(const xir::AtomicInst& inst) {
    uint32_t resIdx = 0;
    const auto res = ResolveResource(inst.base(), resIdx);
    const auto& binding = Desc.Resources[resIdx];
    const auto handle = B.create_resource_handle(res);
    const V offset = B.create_bin_op(Bin::Mul, GetScalar(inst.index_uses().front()->value()), U(binding.ElementStride ? binding.ElementStride : 4));
    const auto val = GetScalar(inst.value_uses().front()->value());
    using AO = xir::AtomicOp;
    if (inst.op() == AO::COMPARE_EXCHANGE) {
        const auto desired = GetScalar(inst.value_uses()[1]->value());
        return {B.create_atomic_compare_exchange(handle, {offset, V{}, V{}}, val, desired)};
    }
    dx::AtomicOp op = dx::AtomicOp::Add;
    switch (inst.op()) {
        case AO::FETCH_ADD: op = dx::AtomicOp::Add; break;
        case AO::FETCH_AND: op = dx::AtomicOp::And; break;
        case AO::FETCH_OR: op = dx::AtomicOp::Or; break;
        case AO::FETCH_XOR: op = dx::AtomicOp::Xor; break;
        case AO::FETCH_MIN: op = TypeScalar(inst.type()) == Scalar::Signed ? dx::AtomicOp::IMin : dx::AtomicOp::UMin; break;
        case AO::FETCH_MAX: op = TypeScalar(inst.type()) == Scalar::Signed ? dx::AtomicOp::IMax : dx::AtomicOp::UMax; break;
        case AO::EXCHANGE: op = dx::AtomicOp::Exchange; break;
        default: throw std::invalid_argument("Unsupported DXIL atomic op");
    }
    return {B.create_atomic_bin_op(handle, op, {offset, V{}, V{}}, val)};
}

Vec Writer::ThreadGroup(const xir::ThreadGroupInst& inst) {
    const auto op = inst.op();
    if (op == xir::ThreadGroupOp::RASTER_QUAD_DDX || op == xir::ThreadGroupOp::RASTER_QUAD_DDY) {
        const auto a = Get(inst.operand(0));
        const auto dxOp = op == xir::ThreadGroupOp::RASTER_QUAD_DDX ? Op::DerivFineX : Op::DerivFineY;
        Vec out;
        for (V x : a) out.push_back(Dx(dxOp, F, {x}));
        return out;
    }
    throw std::invalid_argument("Unsupported DXIL ThreadGroupOp");
}

Vec Writer::Call(const xir::CallInst& inst) {
    const auto name = inst.callee()->name().value();
    auto lit = [&](size_t i) -> uint32_t {
        const auto* v = inst.argument(i);
        if (v->derived_value_tag() != xir::DerivedValueTag::CONSTANT) throw std::invalid_argument("Dynamic binding key");
        return static_cast<const xir::Constant*>(v)->as<uint32_t>();
    };
    auto arg = [&](size_t i) { return GetScalar(inst.argument(i)); };
    if (name == "luciora_load_texel") {
        uint32_t idx = 0;
        const auto tex = ResolveExtResource(lit(0), lit(1), idx);
        const V loaded = B.create_buffer_load(B.create_resource_handle(tex), arg(2), {}, ScalarType(Desc.Resources[idx].Component));
        return {Extract(loaded, 0), Extract(loaded, 1), Extract(loaded, 2), Extract(loaded, 3)};
    }
    if (name == "luciora_sample2d" || name == "luciora_sample2d_level" || name == "luciora_sample2d_grad" || name == "luciora_sample2d_cmp") {
        uint32_t texIdx = 0, smpIdx = 0;
        const auto tex = B.create_resource_handle(ResolveExtResource(lit(0), lit(1), texIdx));
        const auto smp = B.create_resource_handle(ResolveExtResource(lit(2), lit(3), smpIdx));
        dx::TextureSampleArgs args;
        args.coord[0] = arg(4);
        args.coord[1] = arg(5);
        Op op = Op::Sample;
        if (name == "luciora_sample2d_level") {
            op = Op::SampleLevel;
            args.lod_or_bias = arg(6);
        } else if (name == "luciora_sample2d_grad") {
            op = Op::SampleGrad;
            args.ddx[0] = arg(6);
            args.ddx[1] = arg(7);
            args.ddy[0] = arg(8);
            args.ddy[1] = arg(9);
        } else if (name == "luciora_sample2d_cmp") {
            op = Op::SampleCmp;
            args.coord[2] = arg(6);
            args.compare_val = arg(7);
        }
        const V sample = B.create_texture_sample(op, tex, smp, args, F);
        if (name == "luciora_sample2d_cmp") return {Extract(sample, 0)};
        return {Extract(sample, 0), Extract(sample, 1), Extract(sample, 2), Extract(sample, 3)};
    }
    throw std::invalid_argument("Unknown DXIL external callable: " + std::string(name.data(), name.size()));
}

void Writer::ScanModule(xir::FunctionDefinition& fn) {
    fn.traverse_instructions([&](xir::Instruction* inst) {
        if (inst->derived_instruction_tag() == xir::DerivedInstructionTag::ALLOCA) {
            auto* allocaInst = static_cast<xir::AllocaInst*>(inst);
            const xir::ValueArgument* source = nullptr;
            bool immutable = true;
            for (auto* use : allocaInst->use_list()) {
                auto* user = use->user();
                if (!user || !user->isa<xir::Instruction>()) {
                    immutable = false;
                    break;
                }
                auto* u = static_cast<xir::Instruction*>(user);
                if (u->derived_instruction_tag() == xir::DerivedInstructionTag::STORE) {
                    auto* st = static_cast<xir::StoreInst*>(u);
                    if (st->variable() == allocaInst && st->value()->derived_value_tag() == xir::DerivedValueTag::ARGUMENT) {
                        auto* va = static_cast<const xir::ValueArgument*>(st->value());
                        if (va != Desc.StageInputArg && va->is_value() && !source) {
                            source = va;
                            continue;
                        }
                    }
                    immutable = false;
                    break;
                }
                if (u->derived_instruction_tag() != xir::DerivedInstructionTag::GEP &&
                    u->derived_instruction_tag() != xir::DerivedInstructionTag::LOAD) {
                    immutable = false;
                    break;
                }
            }
            if (immutable && source) ImmutableArgAliases.emplace(allocaInst, source);
        }
        for (size_t i = 0; i < inst->operand_count(); ++i) {
            const auto* op = inst->operand(i);
            if (op && op->derived_value_tag() == xir::DerivedValueTag::SPECIAL_REGISTER) {
                const auto tag = static_cast<const xir::SpecialRegister*>(op)->derived_special_register_tag();
                if (tag == xir::DerivedSpecialRegisterTag::RASTER_FRONT_FACING) NeedFrontFace = true;
                if (tag == xir::DerivedSpecialRegisterTag::RASTER_BASE_INSTANCE) NeedBaseInstance = true;
            }
        }
    });
}

Reflection Writer::Declare() {
    using S = dx::SemanticKind;
    using K = dx::ResourceKind;
    using C = dx::CompType;
    using L = dx::InterpolationMode;
    Reflection reflection{"main", Desc.Pixel, {}, {}, Desc.Compute, Desc.BlockSize};
    dx::RootSignatureDesc root;
    Resources.resize(Desc.Resources.size());
    for (size_t idx = 0; idx < Desc.Resources.size(); ++idx) {
        const auto& b = Desc.Resources[idx];
        using Range = dx::DescriptorRangeType;
        if (b.Kind == Resource::Push) {
            root.parameters.push_back(dx::RootParameterDesc::root_constants(b.Slot, b.Set, (b.Bytes + 3) / 4));
        } else {
            const auto kind = b.Kind == Resource::Uniform ? Range::CBV : b.Kind == Resource::Sampler ? Range::Sampler
                                                                       : b.Writable                    ? Range::UAV
                                                                                                       : Range::SRV;
            dx::RootParameterDesc table;
            table.ranges.push_back({kind, b.Count, b.Slot, b.Set});
            root.parameters.push_back(std::move(table));
        }
        reflection.Bindings.emplace(uint32_t(idx), b);
        const luisa::string name(b.Name.c_str());
        switch (b.Kind) {
            case Resource::Uniform:
            case Resource::Push: {
                const auto array = B.make_array_type(B.make_vector_type(I, 4), (b.Bytes + 15) / 16);
                const auto block = B.make_struct_type({&array, 1}, name);
                Resources[idx] = B.add_cbuffer({.name = name, .struct_type = block, .size_in_bytes = b.Bytes, .reg_slot = b.Slot, .reg_space = b.Set, .range_size = b.Count});
                break;
            }
            case Resource::Sampler:
                Resources[idx] = B.add_sampler({.name = name, .kind = b.Comparison ? dx::SamplerKind::Comparison : dx::SamplerKind::Default, .reg_slot = b.Slot, .reg_space = b.Set, .range_size = b.Count});
                break;
            case Resource::Raw:
                Resources[idx] = b.Writable
                                     ? B.add_uav({.name = name, .kind = K::RawBuffer, .reg_slot = b.Slot, .reg_space = b.Set, .range_size = b.Count})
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
                                     ? B.add_uav({.name = name, .kind = kind, .comp_type = comp, .reg_slot = b.Slot, .reg_space = b.Set, .range_size = b.Count})
                                     : B.add_srv({.name = name, .kind = kind, .comp_type = comp, .reg_slot = b.Slot, .reg_space = b.Set, .range_size = b.Count});
                break;
            }
        }
    }
    if (!B.set_root_signature(root)) throw std::runtime_error("Invalid DXIL root signature");
    if (!Desc.Compute) {
        for (bool input : {true, false}) {
            auto attrs = input ? Desc.Inputs : Desc.Outputs;
            std::ranges::sort(attrs, {}, &Varying::Location);
            for (const auto& v : attrs) {
                dx::SignatureElementDesc d;
                d.cols = v.Width;
                d.comp_type = ToCompType(v.Component);
                switch (v.Location) {
                    case Position:
                    case FragCoord:
                        d.semantic_name = "SV_Position";
                        d.kind = S::Position;
                        break;
                    case VertexIndex:
                        d.semantic_name = "SV_VertexID";
                        d.kind = S::VertexID;
                        d.comp_type = C::U32;
                        break;
                    case InstanceIndex:
                        d.semantic_name = "SV_InstanceID";
                        d.kind = S::InstanceID;
                        d.comp_type = C::U32;
                        break;
                    case FrontFacing:
                        d.semantic_name = "SV_IsFrontFace";
                        d.kind = S::IsFrontFace;
                        d.comp_type = C::U32;
                        break;
                    default:
                        d.semantic_index = v.Location;
                        if (Desc.Pixel && !input) {
                            d.semantic_name = "SV_Target";
                            d.kind = S::Target;
                        } else {
                            d.semantic_name = "TEXCOORD";
                        }
                        if (!Desc.Pixel && input) reflection.Vertices.push_back({v.Location, v.Width, v.Component});
                        break;
                }
                if (Desc.Pixel && input) {
                    d.interp_mode = d.kind == S::Position ? L::LinearNoperspective
                                    : v.Mode == Interpolation::Constant || d.comp_type != C::F32 ? L::Constant
                                    : v.Mode == Interpolation::LinearNoperspective ? L::LinearNoperspective
                                                                                   : L::Linear;
                }
                const uint32_t sig = input ? B.add_input_signature_element(d) : B.add_output_signature_element(d);
                (input ? Inputs : Outputs)[v.Location] = sig;
                if (input && v.Location == FrontFacing) FrontFaceSig = sig;
                if (input && v.Location == InstanceIndex) BaseInstanceSig = sig;
            }
        }
        if (NeedFrontFace && FrontFaceSig == UINT32_MAX) {
            dx::SignatureElementDesc d;
            d.cols = 1;
            d.comp_type = C::U32;
            d.semantic_name = "SV_IsFrontFace";
            d.kind = S::IsFrontFace;
            d.interp_mode = L::Constant;
            FrontFaceSig = B.add_input_signature_element(d);
        }
        if (NeedBaseInstance && BaseInstanceSig == UINT32_MAX) {
            dx::SignatureElementDesc d;
            d.cols = 1;
            d.comp_type = C::U32;
            d.semantic_name = "SV_InstanceID";
            d.kind = S::InstanceID;
            BaseInstanceSig = B.add_input_signature_element(d);
        }
        if (!B.pack_signatures()) throw std::runtime_error("DXIL signature packing failed");
    }
    return reflection;
}

void Writer::Emit(xir::FunctionDefinition& entry, dx::FunctionId fn) {
    if (Desc.StageInputArg) {
        Pointers.emplace(Desc.StageInputArg, PtrInfo{.Storage = PtrInfo::Kind::StageInput, .Pointee = Desc.StageInputArg->type()});
    }
    for (const auto& [arg, idx] : Desc.ArgBindings) {
        if (arg->is_value()) {
            Pointers.emplace(arg, PtrInfo{.Storage = PtrInfo::Kind::CBuffer, .ResourceIndex = idx, .Pointee = arg->type()});
        }
    }
    std::vector<xir::BasicBlock*> order;
    std::map<const xir::BasicBlock*, dx::BlockId> blocks;
    std::vector<const xir::PhiInst*> phis;
    entry.traverse_basic_blocks(xir::BasicBlockTraversalOrder::REVERSE_POST_ORDER, [&](xir::BasicBlock* block) { order.push_back(block); });
    for (auto* block : order) blocks.emplace(block, B.make_block(fn));
    for (auto* block : order) {
        B.set_build_point(blocks.at(block));
        for (auto* inst : block->instructions()) {
            using Tag = xir::DerivedInstructionTag;
            switch (inst->derived_instruction_tag()) {
                case Tag::ALLOCA: {
                    auto* allocaInst = static_cast<xir::AllocaInst*>(inst);
                    if (auto it = ImmutableArgAliases.find(allocaInst); it != ImmutableArgAliases.end()) {
                        Pointers.emplace(allocaInst, PtrInfo{.Storage = PtrInfo::Kind::CBuffer,
                                                             .ResourceIndex = Desc.ArgBindings.at(it->second),
                                                             .Pointee = allocaInst->type()});
                    } else {
                        const uint32_t count = FlatCount(allocaInst->type());
                        const V slot = B.create_alloca(I, U(count));
                        Pointers.emplace(allocaInst, PtrInfo{.Storage = PtrInfo::Kind::Local, .Base = slot, .Pointee = allocaInst->type()});
                    }
                    break;
                }
                case Tag::GEP: Pointers.emplace(inst, DerivePointer(*static_cast<xir::GEPInst*>(inst))); break;
                case Tag::LOAD: Values.emplace(inst, LoadPointer(Pointers.at(static_cast<xir::LoadInst*>(inst)->variable()))); break;
                case Tag::STORE: {
                    auto* st = static_cast<xir::StoreInst*>(inst);
                    if (st->variable()->isa<xir::AllocaInst>() &&
                        ImmutableArgAliases.contains(static_cast<const xir::AllocaInst*>(st->variable()))) {
                        break;
                    }
                    StorePointer(Pointers.at(st->variable()), Get(st->value()));
                    break;
                }
                case Tag::CALL: Values.emplace(inst, Call(*static_cast<xir::CallInst*>(inst))); break;
                case Tag::CAST: Values.emplace(inst, Cast(*static_cast<xir::CastInst*>(inst))); break;
                case Tag::ARITHMETIC: Values.emplace(inst, Arithmetic(*static_cast<xir::ArithmeticInst*>(inst))); break;
                case Tag::RESOURCE_READ: Values.emplace(inst, ResourceRead(*static_cast<xir::ResourceReadInst*>(inst))); break;
                case Tag::RESOURCE_WRITE: ResourceWrite(*static_cast<xir::ResourceWriteInst*>(inst)); break;
                case Tag::RESOURCE_QUERY: Values.emplace(inst, ResourceQuery(*static_cast<xir::ResourceQueryInst*>(inst))); break;
                case Tag::ATOMIC: Values.emplace(inst, Atomic(*static_cast<xir::AtomicInst*>(inst))); break;
                case Tag::THREAD_GROUP: Values.emplace(inst, ThreadGroup(*static_cast<xir::ThreadGroupInst*>(inst))); break;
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
                case Tag::BRANCH: B.create_branch(blocks.at(static_cast<xir::BranchInst*>(inst)->target_block())); break;
                case Tag::CONDITIONAL_BRANCH: {
                    auto* branch = static_cast<xir::ConditionalBranchInst*>(inst);
                    B.create_cond_branch(GetScalar(branch->condition()), blocks.at(branch->true_block()), blocks.at(branch->false_block()));
                    break;
                }
                case Tag::RASTER_DISCARD:
                    (void)Dx(Op::Discard, B.make_void_type(), {B.make_bool_constant(true)});
                    B.create_return();
                    break;
                case Tag::RETURN: {
                    auto* ret = static_cast<xir::ReturnInst*>(inst);
                    if (!Desc.Compute && ret->return_value()) {
                        const auto retVals = Get(ret->return_value());
                        const auto* retType = entry.type();
                        if (retType->is_structure()) {
                            uint32_t offset = 0;
                            for (size_t i = 0; i < retType->members().size(); ++i) {
                                const uint32_t loc = Desc.OutputMemberToLocation.at(uint32_t(i));
                                const uint32_t sig = Outputs.at(loc);
                                const uint32_t width = TypeWidth(retType->members()[i]);
                                for (uint32_t c = 0; c < width; ++c) B.create_store_output(sig, U(0), uint8_t(c), retVals.at(offset + c));
                                offset += width;
                            }
                        } else {
                            const uint32_t sig = Outputs.at(Desc.OutputMemberToLocation.at(0u));
                            for (uint32_t c = 0; c < retVals.size(); ++c) B.create_store_output(sig, U(0), uint8_t(c), retVals[c]);
                        }
                    }
                    B.create_return();
                    break;
                }
                case Tag::UNREACHABLE: B.create_unreachable(); break;
                default: throw std::invalid_argument("Unsupported XIR instruction in DXIL emitter: " + std::to_string(int(inst->derived_instruction_tag())));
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

Stage EmitDxil(const ResolvedStage& desc, xir::Module& module) {
    Stage result;
    Writer w(desc);
    const auto wanted = desc.Compute ? xir::DerivedFunctionTag::KERNEL : xir::DerivedFunctionTag::RASTER_STAGE;
    xir::FunctionDefinition* entry = nullptr;
    for (auto* f : module.function_list()) {
        if (f->derived_function_tag() == wanted) {
            entry = static_cast<xir::FunctionDefinition*>(f);
            break;
        }
    }
    if (!entry) throw std::runtime_error("Missing entry function for DXIL emission");
    w.ScanModule(*entry);
    auto& b = w.B;
    auto fn = b.make_function(b.make_function_type(b.make_void_type(), {}), "main", dx::Linkage::External);
    result.Interface = w.Declare();
    w.Emit(*entry, fn);
    b.set_entry_function(fn, "main");
    // The device binds a single merged VS/PS layout. A per-stage root signature must not override it.
    dx::BuildOptions options;
    options.strip_root_signature = true;
    auto code = b.build(options);
    if (!code) throw std::runtime_error(code.diagnostics.format_all().c_str());
    result.Dxil.assign(code.container_bytes.begin(), code.container_bytes.end());
    return result;
}
}  // namespace luciora::compiler
