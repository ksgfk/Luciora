#include <luciora/shader/xir_spirv_emitter.h>
#include <luisa/xir/constant.h>
#include <luisa/xir/instructions/alloca.h>
#include <luisa/xir/instructions/arithmetic.h>
#include <luisa/xir/instructions/atomic.h>
#include <luisa/xir/instructions/branch.h>
#include <luisa/xir/instructions/call.h>
#include <luisa/xir/instructions/cast.h>
#include <luisa/xir/instructions/gep.h>
#include <luisa/xir/instructions/if.h>
#include <luisa/xir/instructions/load.h>
#include <luisa/xir/instructions/loop.h>
#include <luisa/xir/instructions/phi.h>
#include <luisa/xir/instructions/raster_discard.h>
#include <luisa/xir/instructions/resource.h>
#include <luisa/xir/instructions/return.h>
#include <luisa/xir/instructions/store.h>
#include <luisa/xir/instructions/thread_group.h>
#include <luisa/xir/special_register.h>
#include <luisa/xir/undefined.h>
#include <SPIRV/SpvBuilder.h>
#include <spirv-tools/optimizer.hpp>
#include <spirv/unified1/GLSL.std.450.h>
#include <algorithm>
#include <cstring>
#include <memory>
#include <stdexcept>

namespace luciora::compiler {
namespace {
namespace xir = lc::xir;
using Id = spv::Id;
using Vec = std::vector<Id>;
using O = spv::Op;
using D = spv::Decoration;
using Sc = spv::StorageClass;
using Args = std::vector<Id>;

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

struct StructuredBuilder : spv::Builder {
    using spv::Builder::Builder;
    using spv::Builder::createSelectionMerge;
};

struct PtrInfo {
    enum class Kind { Local,
                      CBuffer,
                      StageInput };
    Kind Storage{};
    Id Base{};
    uint32_t ResourceIndex{};
    uint32_t StaticByteOffset{};
    Id DynamicByteOffset{};
    uint32_t FlatIndex{};
    Id DynamicFlatIndex{};
    uint32_t InputMember{UINT32_MAX};
    uint32_t InputComponent{};
    const lc::Type* Pointee{};
};

struct Writer {
    const ResolvedStage& Desc;
    spv::SpvBuildLogger Log;
    StructuredBuilder B{spv::Spv_1_5, 0, &Log};
    Id F = B.makeFloatType(32), U = B.makeUintType(32), I = B.makeIntType(32), Z = B.makeBoolType(), V4 = B.makeVectorType(F, 4), Glsl = B.import("GLSL.std.450");
    std::map<const xir::Value*, Vec> Values;
    std::map<const xir::Value*, PtrInfo> Pointers;
    std::map<const xir::AllocaInst*, const xir::ValueArgument*> ImmutableArgAliases;
    std::map<uint32_t, Id> Inputs, Outputs;
    std::vector<Id> Resources;
    std::vector<Id> ResourceTypes;
    Id GlobalInvocation{}, LocalInvocation{}, WorkgroupId{}, FrontFaceVar{}, BaseInstanceVar{};
    bool NeedGlobalInvocation{}, NeedLocalInvocation{}, NeedWorkgroupId{}, NeedFrontFace{}, NeedBaseInstance{};
    bool PreciseMath{};

    explicit Writer(const ResolvedStage& desc) : Desc(desc), PreciseMath(desc.PreciseMath && !desc.Pixel && !desc.Compute) {}

    Id AddU(Id a, Id b) { return a ? (b ? B.createBinOp(O::OpIAdd, U, a, b) : a) : b; }
    Id ScalarType(Scalar s);
    Id ScalarType(const lc::Type* t);
    Id ToWord(Id value, const lc::Type* t);
    Id FromWord(Id word, const lc::Type* t);
    Id ReadCBufferWord(uint32_t resourceIndex, Id byteOffset);
    Vec LoadCBuffer(uint32_t resourceIndex, uint32_t staticByteOffset, Id dynamicByteOffset, const lc::Type* type);
    Vec Constant(const lc::Type* type, const void* raw);
    Vec Special(const xir::SpecialRegister& reg);
    Vec Get(const xir::Value* v);
    Id GetScalar(const xir::Value* v, size_t lane = 0);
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
    Id ResolveResource(const xir::Value* val, uint32_t& outIndex);
    Id ResolveExtResource(uint32_t set, uint32_t slot, uint32_t& outIndex);
    void ScanModule(xir::FunctionDefinition& fn);
    void Declare(spv::Instruction* entry);
};

Id Writer::ScalarType(Scalar s) {
    if (s == Scalar::Boolean) return Z;
    if (s == Scalar::Float) return F;
    if (s == Scalar::Signed) return I;
    return U;
}

Id Writer::ScalarType(const lc::Type* t) {
    if (t->is_bool()) return Z;
    if (t->is_int32()) return I;
    if (t->is_uint32()) return U;
    if (t->is_float32()) return F;
    throw std::invalid_argument("Unsupported XIR scalar type in SPIR-V emitter");
}

Id Writer::ToWord(Id value, const lc::Type* t) {
    if (t->is_bool()) return B.createTriOp(O::OpSelect, U, value, B.makeUintConstant(1), B.makeUintConstant(0));
    if (t->is_uint32()) return value;
    return B.createUnaryOp(O::OpBitcast, U, value);
}

Id Writer::FromWord(Id word, const lc::Type* t) {
    if (t->is_bool()) return B.createBinOp(O::OpINotEqual, Z, word, B.makeUintConstant(0));
    if (t->is_uint32()) return word;
    return B.createUnaryOp(O::OpBitcast, ScalarType(t), word);
}

Id Writer::ReadCBufferWord(uint32_t resourceIndex, Id byteOffset) {
    const auto& b = Desc.Resources[resourceIndex];
    const Sc sc = b.Kind == Resource::Push ? Sc::PushConstant : Sc::Uniform;
    const Id reg = B.createBinOp(O::OpShiftRightLogical, U, byteOffset, B.makeUintConstant(4));
    const Id lane = B.createBinOp(O::OpBitwiseAnd, U, B.createBinOp(O::OpShiftRightLogical, U, byteOffset, B.makeUintConstant(2)), B.makeUintConstant(3));
    const Id ptr = B.createOp(O::OpAccessChain, B.makePointer(sc, U), Args{Resources[resourceIndex], B.makeIntConstant(0), reg, lane});
    return B.createLoad(ptr, spv::NoPrecision);
}

Vec Writer::LoadCBuffer(uint32_t resourceIndex, uint32_t staticByteOffset, Id dynamicByteOffset, const lc::Type* type) {
    if (type->is_scalar()) {
        const auto& b = Desc.Resources[resourceIndex];
        const Sc sc = b.Kind == Resource::Push ? Sc::PushConstant : Sc::Uniform;
        if (!dynamicByteOffset) {
            const Id ptr = B.createOp(O::OpAccessChain, B.makePointer(sc, U),
                                      Args{Resources[resourceIndex], B.makeIntConstant(0), B.makeIntConstant(int(staticByteOffset / 16)), B.makeIntConstant(int((staticByteOffset / 4) % 4))});
            return {FromWord(B.createLoad(ptr, spv::NoPrecision), type)};
        }
        const Id addr = AddU(dynamicByteOffset, B.makeUintConstant(staticByteOffset));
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
    throw std::invalid_argument("Unsupported CBuffer type in SPIR-V emitter");
}

Vec Writer::Constant(const lc::Type* t, const void* raw) {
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

Vec Writer::Special(const xir::SpecialRegister& reg) {
    using Tag = xir::DerivedSpecialRegisterTag;
    auto loadVec3 = [&](Id var) {
        const Id v = B.createLoad(var, spv::NoPrecision);
        return Vec{B.createCompositeExtract(v, U, 0), B.createCompositeExtract(v, U, 1), B.createCompositeExtract(v, U, 2)};
    };
    switch (reg.derived_special_register_tag()) {
        case Tag::DISPATCH_ID: return loadVec3(GlobalInvocation);
        case Tag::THREAD_ID: return loadVec3(LocalInvocation);
        case Tag::BLOCK_ID: return loadVec3(WorkgroupId);
        case Tag::BLOCK_SIZE: return {B.makeUintConstant(Desc.BlockSize[0]), B.makeUintConstant(Desc.BlockSize[1]), B.makeUintConstant(Desc.BlockSize[2])};
        case Tag::RASTER_FRONT_FACING: return {B.createLoad(FrontFaceVar, spv::NoPrecision)};
        case Tag::RASTER_BASE_INSTANCE: return {B.createLoad(BaseInstanceVar, spv::NoPrecision)};
        default: throw std::invalid_argument("Unsupported XIR special register in SPIR-V emitter");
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
            for (const auto* s : scalars) out.push_back(B.makeNullConstant(ScalarType(s)));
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
                return LoadCBuffer(it->second, 0, 0, arg->type());
            }
            throw std::invalid_argument("Cannot load XIR argument as value");
        }
        default: throw std::invalid_argument("Missing SPIR-V value for XIR operand");
    }
}

Id Writer::GetScalar(const xir::Value* v, size_t lane) {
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
                    Id idxU = GetScalar(idxVal);
                    if (idxVal->type()->is_int32()) idxU = B.createUnaryOp(O::OpBitcast, U, idxU);
                    const Id delta = B.createBinOp(O::OpIMul, U, idxU, B.makeUintConstant(stride));
                    ptr.DynamicByteOffset = AddU(ptr.DynamicByteOffset, delta);
                }
            } else {
                const uint32_t stride = FlatCount(elem);
                if (isConst) {
                    ptr.FlatIndex += readConst() * stride;
                } else {
                    Id idxU = GetScalar(idxVal);
                    if (idxVal->type()->is_int32()) idxU = B.createUnaryOp(O::OpBitcast, U, idxU);
                    const Id delta = B.createBinOp(O::OpIMul, U, idxU, B.makeUintConstant(stride));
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
        const Id val = B.createLoad(Inputs.at(loc), spv::NoPrecision);
        const uint32_t width = TypeWidth(ptr.Pointee);
        const Id elemType = ScalarType(ptr.Pointee->is_vector() ? ptr.Pointee->element() : ptr.Pointee);
        const Id fullType = B.getTypeId(val);
        if (fullType == elemType && width == 1) return {val};
        Vec out;
        for (uint32_t c = 0; c < width; ++c) {
            out.push_back(B.createCompositeExtract(val, elemType, ptr.InputComponent + c));
        }
        return out;
    }
    std::vector<const lc::Type*> scalars;
    FlatScalars(ptr.Pointee, scalars);
    Vec out;
    out.reserve(scalars.size());
    for (uint32_t k = 0; k < scalars.size(); ++k) {
        const Id idx = ptr.DynamicFlatIndex ? AddU(ptr.DynamicFlatIndex, B.makeUintConstant(ptr.FlatIndex + k)) : B.makeUintConstant(ptr.FlatIndex + k);
        const Id chain = B.createOp(O::OpAccessChain, B.makePointer(Sc::Function, U), Args{ptr.Base, idx});
        out.push_back(FromWord(B.createLoad(chain, spv::NoPrecision), scalars[k]));
    }
    return out;
}

void Writer::StorePointer(const PtrInfo& ptr, const Vec& value) {
    if (ptr.Storage != PtrInfo::Kind::Local) throw std::invalid_argument("Cannot store to non-local pointer");
    std::vector<const lc::Type*> scalars;
    FlatScalars(ptr.Pointee, scalars);
    if (scalars.size() != value.size()) throw std::invalid_argument("Store scalar count mismatch");
    for (uint32_t k = 0; k < scalars.size(); ++k) {
        const Id idx = ptr.DynamicFlatIndex ? AddU(ptr.DynamicFlatIndex, B.makeUintConstant(ptr.FlatIndex + k)) : B.makeUintConstant(ptr.FlatIndex + k);
        const Id chain = B.createOp(O::OpAccessChain, B.makePointer(Sc::Function, U), Args{ptr.Base, idx});
        B.createStore(ToWord(value[k], scalars[k]), chain);
    }
}

Id Writer::ResolveResource(const xir::Value* val, uint32_t& outIndex) {
    if (val->derived_value_tag() != xir::DerivedValueTag::ARGUMENT) throw std::invalid_argument("Expected resource argument");
    outIndex = Desc.ArgBindings.at(static_cast<const xir::Argument*>(val));
    return Resources.at(outIndex);
}

Id Writer::ResolveExtResource(uint32_t set, uint32_t slot, uint32_t& outIndex) {
    outIndex = Desc.ExtBindings.at(BindingKey{set, slot});
    return Resources.at(outIndex);
}

Vec Writer::Cast(const xir::CastInst& inst) {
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
                if (dstElem->is_float32())
                    out.push_back(B.createTriOp(O::OpSelect, F, v, B.makeFloatConstant(1.f), B.makeFloatConstant(0.f)));
                else
                    out.push_back(B.createTriOp(O::OpSelect, dstId, v, dstElem->is_int32() ? B.makeIntConstant(1) : B.makeUintConstant(1),
                                                dstElem->is_int32() ? B.makeIntConstant(0) : B.makeUintConstant(0)));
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
                    Id dyn = GetScalar(idxVal);
                    if (idxVal->type()->is_int32()) dyn = B.createUnaryOp(O::OpBitcast, U, dyn);
                    if (insert) {
                        const auto val = Get(inst.operand(1));
                        for (uint32_t e = 0; e < curr->dimension(); ++e) {
                            const Id match = B.createBinOp(O::OpIEqual, Z, dyn, B.makeUintConstant(e));
                            for (uint32_t k = 0; k < elemCount; ++k) {
                                auto& slot = base[offset + e * elemCount + k];
                                slot = B.createTriOp(O::OpSelect, B.getTypeId(slot), match, val[k], slot);
                            }
                        }
                        return base;
                    }
                    Vec out(base.begin() + offset, base.begin() + offset + elemCount);
                    for (uint32_t e = 1; e < curr->dimension(); ++e) {
                        const Id match = B.createBinOp(O::OpIEqual, Z, dyn, B.makeUintConstant(e));
                        for (uint32_t k = 0; k < elemCount; ++k) {
                            out[k] = B.createTriOp(O::OpSelect, B.getTypeId(out[k]), match, base[offset + e * elemCount + k], out[k]);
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
                Id dyn = GetScalar(idxVal);
                if (idxVal->type()->is_int32()) dyn = B.createUnaryOp(O::OpBitcast, U, dyn);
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
    const auto* srcElem = srcType->is_vector() ? srcType->element() : srcType;
    const bool fp = srcElem->is_float32(), si = srcElem->is_int32();
    const uint32_t width = FlatCount(inst.type());
    const Id t = ScalarType(inst.type()->is_vector() ? inst.type()->element() : inst.type());

    if (opCode == A::ALL || opCode == A::ANY) {
        const auto a = Get(inst.operand(0));
        Id acc = a[0];
        for (size_t k = 1; k < a.size(); ++k) acc = B.createBinOp(opCode == A::ALL ? O::OpLogicalAnd : O::OpLogicalOr, Z, acc, a[k]);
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
    if (opCode == A::MATRIX_LINALG_MUL) {
        const auto* lt = inst.operand(0)->type();
        const auto* rt = inst.operand(1)->type();
        const auto a = Get(inst.operand(0));
        const auto b = Get(inst.operand(1));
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
            case A::BINARY_ADD: op = fp ? O::OpFAdd : O::OpIAdd; break;
            case A::BINARY_SUB: op = fp ? O::OpFSub : O::OpISub; break;
            case A::BINARY_MUL: op = fp ? O::OpFMul : O::OpIMul; break;
            case A::BINARY_DIV: op = fp ? O::OpFDiv : si ? O::OpSDiv
                                                       : O::OpUDiv; break;
            case A::BINARY_MOD: op = fp ? O::OpFMod : si ? O::OpSRem
                                                       : O::OpUMod; break;
            case A::BINARY_BIT_AND: op = O::OpBitwiseAnd; break;
            case A::BINARY_BIT_OR: op = O::OpBitwiseOr; break;
            case A::BINARY_BIT_XOR: op = O::OpBitwiseXor; break;
            case A::BINARY_SHIFT_LEFT: op = O::OpShiftLeftLogical; break;
            case A::BINARY_SHIFT_RIGHT: op = fp ? O::OpShiftRightLogical : si ? O::OpShiftRightArithmetic
                                                                            : O::OpShiftRightLogical; break;
            case A::BINARY_LESS: op = fp ? O::OpFOrdLessThan : si ? O::OpSLessThan
                                                                : O::OpULessThan; break;
            case A::BINARY_LESS_EQUAL: op = fp ? O::OpFOrdLessThanEqual : si ? O::OpSLessThanEqual
                                                                          : O::OpULessThanEqual; break;
            case A::BINARY_GREATER: op = fp ? O::OpFOrdGreaterThan : si ? O::OpSGreaterThan
                                                                      : O::OpUGreaterThan; break;
            case A::BINARY_GREATER_EQUAL: op = fp ? O::OpFOrdGreaterThanEqual : si ? O::OpSGreaterThanEqual
                                                                                : O::OpUGreaterThanEqual; break;
            case A::BINARY_EQUAL: op = fp ? O::OpFOrdEqual : O::OpIEqual; break;
            case A::BINARY_NOT_EQUAL: op = fp ? O::OpFUnordNotEqual : O::OpINotEqual; break;
            case A::UNARY_MINUS: op = fp ? O::OpFNegate : O::OpSNegate; break;
            case A::UNARY_BIT_NOT: op = srcElem->is_bool() ? O::OpLogicalNot : O::OpNot; break;
            case A::SELECT: out.push_back(B.createTriOp(O::OpSelect, t, c, b, a)); continue;
            case A::MAX: out.push_back(ext(fp ? GLSLstd450FMax : si ? GLSLstd450SMax
                                                                : GLSLstd450UMax, {a, b})); continue;
            case A::MIN: out.push_back(ext(fp ? GLSLstd450FMin : si ? GLSLstd450SMin
                                                                : GLSLstd450UMin, {a, b})); continue;
            case A::SATURATE: out.push_back(ext(GLSLstd450FClamp, {a, B.makeFloatConstant(0.f), B.makeFloatConstant(1.f)})); continue;
            case A::CLAMP: out.push_back(ext(fp ? GLSLstd450FClamp : si ? GLSLstd450SClamp
                                                                    : GLSLstd450UClamp, {a, b, c})); continue;
            case A::POW: out.push_back(ext(GLSLstd450Pow, {a, b})); continue;
            case A::EXP: out.push_back(ext(GLSLstd450Exp, {a})); continue;
            case A::EXP2: out.push_back(ext(GLSLstd450Exp2, {a})); continue;
            case A::LOG: out.push_back(ext(GLSLstd450Log, {a})); continue;
            case A::LOG2: out.push_back(ext(GLSLstd450Log2, {a})); continue;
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
        if (PreciseMath && fp && (op == O::OpFAdd || op == O::OpFMul || op == O::OpFSub || op == O::OpFDiv)) B.addDecoration(id, D::NoContraction);
        out.push_back(id);
    }
    return out;
}

Vec Writer::ResourceRead(const xir::ResourceReadInst& inst) {
    uint32_t resIdx = 0;
    const Id resVar = ResolveResource(inst.operand(0), resIdx);
    const auto& binding = Desc.Resources[resIdx];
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
        case xir::ResourceReadOp::BUFFER_READ: {
            Id baseByte = GetScalar(inst.operand(1));
            if (inst.operand(1)->type()->is_int32()) baseByte = B.createUnaryOp(O::OpBitcast, U, baseByte);
            if (inst.op() == xir::ResourceReadOp::BUFFER_READ) {
                baseByte = B.createBinOp(O::OpIMul, U, baseByte, B.makeUintConstant(binding.ElementStride ? binding.ElementStride : 4));
            }
            std::vector<const lc::Type*> scalars;
            FlatScalars(inst.type(), scalars);
            Vec out;
            for (size_t i = 0; i < scalars.size(); ++i) {
                const Id byteAddr = i ? B.createBinOp(O::OpIAdd, U, baseByte, B.makeUintConstant(uint32_t(i * 4))) : baseByte;
                const Id wordIdx = B.createBinOp(O::OpShiftRightLogical, U, byteAddr, B.makeUintConstant(2));
                const Id ptr = B.createOp(O::OpAccessChain, B.makePointer(Sc::StorageBuffer, U), Args{resVar, B.makeIntConstant(0), wordIdx});
                out.push_back(FromWord(B.createLoad(ptr, spv::NoPrecision), scalars[i]));
            }
            return out;
        }
        default: throw std::invalid_argument("Unsupported SPIR-V ResourceReadOp");
    }
}

void Writer::ResourceWrite(const xir::ResourceWriteInst& inst) {
    uint32_t resIdx = 0;
    const Id resVar = ResolveResource(inst.operand(0), resIdx);
    const auto& binding = Desc.Resources[resIdx];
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
            return;
        }
        case xir::ResourceWriteOp::BYTE_BUFFER_WRITE:
        case xir::ResourceWriteOp::BUFFER_WRITE: {
            Id baseByte = GetScalar(inst.operand(1));
            if (inst.operand(1)->type()->is_int32()) baseByte = B.createUnaryOp(O::OpBitcast, U, baseByte);
            if (inst.op() == xir::ResourceWriteOp::BUFFER_WRITE) {
                baseByte = B.createBinOp(O::OpIMul, U, baseByte, B.makeUintConstant(binding.ElementStride ? binding.ElementStride : 4));
            }
            std::vector<const lc::Type*> scalars;
            FlatScalars(inst.operand(2)->type(), scalars);
            const auto val = Get(inst.operand(2));
            for (size_t i = 0; i < scalars.size(); ++i) {
                const Id byteAddr = i ? B.createBinOp(O::OpIAdd, U, baseByte, B.makeUintConstant(uint32_t(i * 4))) : baseByte;
                const Id wordIdx = B.createBinOp(O::OpShiftRightLogical, U, byteAddr, B.makeUintConstant(2));
                const Id ptr = B.createOp(O::OpAccessChain, B.makePointer(Sc::StorageBuffer, U), Args{resVar, B.makeIntConstant(0), wordIdx});
                B.createStore(ToWord(val[i], scalars[i]), ptr);
            }
            return;
        }
        default: throw std::invalid_argument("Unsupported SPIR-V ResourceWriteOp");
    }
}

Vec Writer::ResourceQuery(const xir::ResourceQueryInst& inst) {
    uint32_t resIdx = 0;
    const Id resVar = ResolveResource(inst.operand(0), resIdx);
    const auto& binding = Desc.Resources[resIdx];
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
        default: throw std::invalid_argument("Unsupported SPIR-V ResourceQueryOp");
    }
}

Vec Writer::Atomic(const xir::AtomicInst& inst) {
    uint32_t resIdx = 0;
    const Id resVar = ResolveResource(inst.base(), resIdx);
    const auto& binding = Desc.Resources[resIdx];
    Id idx = GetScalar(inst.index_uses().front()->value());
    if (inst.index_uses().front()->value()->type()->is_int32()) idx = B.createUnaryOp(O::OpBitcast, U, idx);
    const Id byteAddr = B.createBinOp(O::OpIMul, U, idx, B.makeUintConstant(binding.ElementStride ? binding.ElementStride : 4));
    const Id wordIdx = B.createBinOp(O::OpShiftRightLogical, U, byteAddr, B.makeUintConstant(2));
    const Id resType = ScalarType(inst.type());
    const Id ptr = B.createOp(O::OpAccessChain, B.makePointer(Sc::StorageBuffer, resType), Args{resVar, B.makeIntConstant(0), wordIdx});
    const Id scope = B.makeUintConstant(uint32_t(spv::Scope::Device));
    const Id sem = B.makeUintConstant(0);
    const Id val = GetScalar(inst.value_uses().front()->value());
    using AO = xir::AtomicOp;
    if (inst.op() == AO::COMPARE_EXCHANGE) {
        const Id desired = GetScalar(inst.value_uses()[1]->value());
        return {B.createOp(O::OpAtomicCompareExchange, resType, Args{ptr, scope, sem, sem, desired, val})};
    }
    O op = O::OpAtomicIAdd;
    switch (inst.op()) {
        case AO::FETCH_ADD: op = O::OpAtomicIAdd; break;
        case AO::FETCH_SUB: op = O::OpAtomicISub; break;
        case AO::FETCH_AND: op = O::OpAtomicAnd; break;
        case AO::FETCH_OR: op = O::OpAtomicOr; break;
        case AO::FETCH_XOR: op = O::OpAtomicXor; break;
        case AO::FETCH_MIN: op = resType == I ? O::OpAtomicSMin : O::OpAtomicUMin; break;
        case AO::FETCH_MAX: op = resType == I ? O::OpAtomicSMax : O::OpAtomicUMax; break;
        case AO::EXCHANGE: op = O::OpAtomicExchange; break;
        default: throw std::invalid_argument("Unsupported SPIR-V atomic op");
    }
    return {B.createOp(op, resType, Args{ptr, scope, sem, val})};
}

Vec Writer::ThreadGroup(const xir::ThreadGroupInst& inst) {
    const auto op = inst.op();
    if (op == xir::ThreadGroupOp::RASTER_QUAD_DDX || op == xir::ThreadGroupOp::RASTER_QUAD_DDY) {
        B.addCapability(spv::Capability::DerivativeControl);
        const auto a = Get(inst.operand(0));
        const O spvOp = op == xir::ThreadGroupOp::RASTER_QUAD_DDX ? O::OpDPdxFine : O::OpDPdyFine;
        Vec out;
        for (Id x : a) out.push_back(B.createUnaryOp(spvOp, F, x));
        return out;
    }
    throw std::invalid_argument("Unsupported SPIR-V ThreadGroupOp");
}

Vec Writer::Call(const xir::CallInst& inst) {
    const auto n = inst.callee()->name().value();
    auto lit = [&](size_t k) -> uint32_t {
        const auto* v = inst.argument(k);
        if (v->derived_value_tag() != xir::DerivedValueTag::CONSTANT) throw std::invalid_argument("Dynamic binding key");
        return static_cast<const xir::Constant*>(v)->as<uint32_t>();
    };
    auto arg = [&](size_t k) { return GetScalar(inst.argument(k)); };
    auto unpack4 = [&](Id vec, Id elemType) {
        return Vec{B.createCompositeExtract(vec, elemType, 0), B.createCompositeExtract(vec, elemType, 1),
                   B.createCompositeExtract(vec, elemType, 2), B.createCompositeExtract(vec, elemType, 3)};
    };
    if (n == "luciora_load_texel") {
        uint32_t idx = 0;
        const Id tex = B.createLoad(ResolveExtResource(lit(0), lit(1), idx), spv::NoPrecision);
        const Id elemType = ScalarType(Desc.Resources[idx].Component);
        return unpack4(B.createBinOp(O::OpImageFetch, B.makeVectorType(elemType, 4), tex, arg(2)), elemType);
    }
    if (n == "luciora_load_subpass") {
        uint32_t idx = 0;
        const Id tex = B.createLoad(ResolveExtResource(lit(0), lit(1), idx), spv::NoPrecision);
        const Id elemType = ScalarType(Desc.Resources[idx].Component);
        const Id coord = B.makeNullConstant(B.makeVectorType(I, 2));
        return unpack4(B.createBinOp(O::OpImageRead, B.makeVectorType(elemType, 4), tex, coord), elemType);
    }
    if (n == "luciora_sample2d" || n == "luciora_sample2d_level" || n == "luciora_sample2d_grad" || n == "luciora_sample2d_cmp") {
        uint32_t texIdx = 0, smpIdx = 0;
        const Id image = B.createLoad(ResolveExtResource(lit(0), lit(1), texIdx), spv::NoPrecision);
        const Id sampler = B.createLoad(ResolveExtResource(lit(2), lit(3), smpIdx), spv::NoPrecision);
        const Id handle = B.createBinOp(O::OpSampledImage, B.makeSampledImageType(B.getTypeId(image), nullptr), image, sampler);
        if (n == "luciora_sample2d_cmp") {
            const Id pos = B.createCompositeConstruct(B.makeVectorType(F, 3), {arg(4), arg(5), arg(6)});
            return {B.createTriOp(O::OpImageSampleDrefImplicitLod, F, handle, pos, arg(7))};
        }
        const Id uv = B.createCompositeConstruct(B.makeVectorType(F, 2), {arg(4), arg(5)});
        std::vector<spv::IdImmediate> args{{true, handle}, {true, uv}};
        O op = O::OpImageSampleImplicitLod;
        if (n == "luciora_sample2d_grad") {
            op = O::OpImageSampleExplicitLod;
            args.emplace_back(false, spv::ImageOperandsMask::Grad);
            args.emplace_back(true, B.createCompositeConstruct(B.makeVectorType(F, 2), {arg(6), arg(7)}));
            args.emplace_back(true, B.createCompositeConstruct(B.makeVectorType(F, 2), {arg(8), arg(9)}));
        } else if (n == "luciora_sample2d_level") {
            op = O::OpImageSampleExplicitLod;
            args.emplace_back(false, spv::ImageOperandsMask::Lod);
            args.emplace_back(true, arg(6));
        }
        return unpack4(B.createOp(op, V4, args), F);
    }
    throw std::invalid_argument("Unknown SPIR-V external callable: " + std::string(n.data(), n.size()));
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
                switch (static_cast<const xir::SpecialRegister*>(op)->derived_special_register_tag()) {
                    case xir::DerivedSpecialRegisterTag::DISPATCH_ID: NeedGlobalInvocation = true; break;
                    case xir::DerivedSpecialRegisterTag::THREAD_ID: NeedLocalInvocation = true; break;
                    case xir::DerivedSpecialRegisterTag::BLOCK_ID: NeedWorkgroupId = true; break;
                    case xir::DerivedSpecialRegisterTag::RASTER_FRONT_FACING: NeedFrontFace = true; break;
                    case xir::DerivedSpecialRegisterTag::RASTER_BASE_INSTANCE: NeedBaseInstance = true; break;
                    default: break;
                }
            }
        }
    });
}

void Writer::Declare(spv::Instruction* entry) {
    auto variable = [&](Id type, Sc sc, const char* name) {
        const Id id = B.createVariable(spv::NoPrecision, sc, type, name);
        entry->addIdOperand(id);
        return id;
    };
    if (NeedGlobalInvocation) {
        GlobalInvocation = variable(B.makeVectorType(U, 3), Sc::Input, "GlobalInvocationId");
        B.addDecoration(GlobalInvocation, D::BuiltIn, int(spv::BuiltIn::GlobalInvocationId));
    }
    if (NeedLocalInvocation) {
        LocalInvocation = variable(B.makeVectorType(U, 3), Sc::Input, "LocalInvocationId");
        B.addDecoration(LocalInvocation, D::BuiltIn, int(spv::BuiltIn::LocalInvocationId));
    }
    if (NeedWorkgroupId) {
        WorkgroupId = variable(B.makeVectorType(U, 3), Sc::Input, "WorkgroupId");
        B.addDecoration(WorkgroupId, D::BuiltIn, int(spv::BuiltIn::WorkgroupId));
    }
    if (!Desc.Compute) {
        for (bool input : {true, false}) {
            for (const auto& attr : input ? Desc.Inputs : Desc.Outputs) {
                Id type = attr.Location == FrontFacing ? Z : ScalarType(attr.Component);
                if (attr.Width != 1) type = B.makeVectorType(type, int(attr.Width));
                const Id id = variable(type, input ? Sc::Input : Sc::Output, nullptr);
                (input ? Inputs : Outputs)[attr.Location] = id;
                if (input && attr.Location == FrontFacing) FrontFaceVar = id;
                if (input && attr.Location == InstanceIndex) BaseInstanceVar = id;
                if (attr.Location < Position) {
                    B.addDecoration(id, D::Location, int(attr.Location));
                    if (Desc.Pixel && input) {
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
        if (NeedFrontFace && !FrontFaceVar) {
            FrontFaceVar = variable(Z, Sc::Input, "FrontFacing");
            B.addDecoration(FrontFaceVar, D::BuiltIn, int(spv::BuiltIn::FrontFacing));
        }
        if (NeedBaseInstance && !BaseInstanceVar) {
            BaseInstanceVar = variable(I, Sc::Input, "InstanceIndex");
            B.addDecoration(BaseInstanceVar, D::BuiltIn, int(spv::BuiltIn::InstanceIndex));
        }
    }
    Resources.resize(Desc.Resources.size());
    ResourceTypes.resize(Desc.Resources.size());
    for (size_t idx = 0; idx < Desc.Resources.size(); ++idx) {
        const auto& r = Desc.Resources[idx];
        Id id{};
        if (r.Kind == Resource::Texture || r.Kind == Resource::Texel) {
            const auto view = ViewType(r);
            const auto dim = view == lc::Type::custom("SubpassInputView") ? spv::Dim::SubpassData
                             : view == lc::Type::custom("TexelBufferView") ? spv::Dim::Buffer
                             : view == lc::Type::custom("TexCubeView")     ? spv::Dim::Cube
                                                                           : spv::Dim::Dim2D;
            if (r.Attachment) B.addCapability(spv::Capability::InputAttachment);
            if (r.Kind == Resource::Texel) B.addCapability(spv::Capability::SampledBuffer);
            if (r.Writable) B.addCapability(spv::Capability::StorageImageWriteWithoutFormat);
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
            const Id array = uniform ? B.makeArrayType(B.makeVectorType(U, 4), B.makeUintConstant((r.Bytes + 15) / 16), 16) : B.makeRuntimeArray(U);
            B.addDecoration(array, D::ArrayStride, uniform ? 16 : 4);
            Id block = B.makeStructType({array}, {}, r.Name.c_str());
            B.addDecoration(block, D::Block);
            B.addMemberDecoration(block, 0, D::Offset, 0);
            if (!uniform && !r.Writable) B.addMemberDecoration(block, 0, D::NonWritable);
            if (r.Count > 1) {
                block = B.makeArrayType(block, B.makeUintConstant(r.Count), 0);
                B.addCapability(spv::Capability::ShaderNonUniform);
                B.addCapability(spv::Capability::StorageBufferArrayNonUniformIndexing);
            }
            const Sc sc = r.Kind == Resource::Push ? Sc::PushConstant : uniform ? Sc::Uniform
                                                                                : Sc::StorageBuffer;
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
}  // namespace

std::vector<uint32_t> EmitSpirv(const ResolvedStage& stage, xir::Module& module) {
    Writer w(stage);
    auto& b = w.B;
    b.addCapability(spv::Capability::Shader);
    b.setMemoryModel(spv::AddressingModel::Logical, spv::MemoryModel::GLSL450);
    auto* fn = b.makeEntryPoint("main");
    auto* entry = b.addEntryPoint(stage.Compute ? spv::ExecutionModel::GLCompute : stage.Pixel ? spv::ExecutionModel::Fragment
                                                                                               : spv::ExecutionModel::Vertex,
                                  fn, "main");
    if (stage.Pixel) b.addExecutionMode(fn, spv::ExecutionMode::OriginUpperLeft);
    if (stage.Compute) b.addExecutionMode(fn, spv::ExecutionMode::LocalSize, int(stage.BlockSize[0]), int(stage.BlockSize[1]), int(stage.BlockSize[2]));

    const auto wanted = stage.Compute ? xir::DerivedFunctionTag::KERNEL : xir::DerivedFunctionTag::RASTER_STAGE;
    xir::FunctionDefinition* xirEntry = nullptr;
    for (auto* f : module.function_list()) {
        if (f->derived_function_tag() == wanted) {
            xirEntry = static_cast<xir::FunctionDefinition*>(f);
            break;
        }
    }
    if (!xirEntry) throw std::runtime_error("Missing entry function for SPIR-V emission");
    w.ScanModule(*xirEntry);
    w.Declare(entry);

    if (stage.StageInputArg) {
        w.Pointers.emplace(stage.StageInputArg, PtrInfo{.Storage = PtrInfo::Kind::StageInput, .Pointee = stage.StageInputArg->type()});
    }
    for (const auto& [arg, idx] : stage.ArgBindings) {
        if (arg->is_value()) {
            w.Pointers.emplace(arg, PtrInfo{.Storage = PtrInfo::Kind::CBuffer, .ResourceIndex = idx, .Pointee = arg->type()});
        }
    }

    // Hoist all local variable declarations to the entry block for SPIR-V validity.
    spv::Block* entryBlock = b.getBuildPoint();
    std::vector<xir::BasicBlock*> order;
    xirEntry->traverse_basic_blocks(xir::BasicBlockTraversalOrder::REVERSE_POST_ORDER, [&](xir::BasicBlock* block) { order.push_back(block); });
    std::map<const xir::BasicBlock*, spv::Block*> blocks, ends;
    std::map<const xir::PhiInst*, Vec> phis;
    for (auto* block : order) blocks[block] = block == xirEntry->body_block() ? entryBlock : &b.makeNewBlock();

    b.setBuildPoint(entryBlock);
    for (auto* block : order) {
        for (auto* inst : block->instructions()) {
            if (inst->derived_instruction_tag() != xir::DerivedInstructionTag::ALLOCA) continue;
            auto* allocaInst = static_cast<xir::AllocaInst*>(inst);
            if (auto it = w.ImmutableArgAliases.find(allocaInst); it != w.ImmutableArgAliases.end()) {
                w.Pointers.emplace(allocaInst, PtrInfo{.Storage = PtrInfo::Kind::CBuffer,
                                                       .ResourceIndex = stage.ArgBindings.at(it->second),
                                                       .Pointee = allocaInst->type()});
            } else {
                const uint32_t count = FlatCount(allocaInst->type());
                const Id arrType = b.makeArrayType(w.U, b.makeUintConstant(count), 4);
                const Id var = b.createVariable(spv::NoPrecision, Sc::Function, arrType, nullptr);
                w.Pointers.emplace(allocaInst, PtrInfo{.Storage = PtrInfo::Kind::Local, .Base = var, .Pointee = allocaInst->type()});
            }
        }
    }

    for (auto* block : order) {
        b.setBuildPoint(blocks.at(block));
        for (auto* inst : block->instructions()) {
            using Tag = xir::DerivedInstructionTag;
            switch (inst->derived_instruction_tag()) {
                case Tag::ALLOCA: break;
                case Tag::GEP: w.Pointers.emplace(inst, w.DerivePointer(*static_cast<xir::GEPInst*>(inst))); break;
                case Tag::LOAD: w.Values.emplace(inst, w.LoadPointer(w.Pointers.at(static_cast<xir::LoadInst*>(inst)->variable()))); break;
                case Tag::STORE: {
                    auto* st = static_cast<xir::StoreInst*>(inst);
                    if (st->variable()->isa<xir::AllocaInst>() &&
                        w.ImmutableArgAliases.contains(static_cast<const xir::AllocaInst*>(st->variable()))) {
                        break;
                    }
                    w.StorePointer(w.Pointers.at(st->variable()), w.Get(st->value()));
                    break;
                }
                case Tag::CALL: w.Values.emplace(inst, w.Call(*static_cast<xir::CallInst*>(inst))); break;
                case Tag::CAST: w.Values.emplace(inst, w.Cast(*static_cast<xir::CastInst*>(inst))); break;
                case Tag::ARITHMETIC: w.Values.emplace(inst, w.Arithmetic(*static_cast<xir::ArithmeticInst*>(inst))); break;
                case Tag::RESOURCE_READ: w.Values.emplace(inst, w.ResourceRead(*static_cast<xir::ResourceReadInst*>(inst))); break;
                case Tag::RESOURCE_WRITE: w.ResourceWrite(*static_cast<xir::ResourceWriteInst*>(inst)); break;
                case Tag::RESOURCE_QUERY: w.Values.emplace(inst, w.ResourceQuery(*static_cast<xir::ResourceQueryInst*>(inst))); break;
                case Tag::ATOMIC: w.Values.emplace(inst, w.Atomic(*static_cast<xir::AtomicInst*>(inst))); break;
                case Tag::THREAD_GROUP: w.Values.emplace(inst, w.ThreadGroup(*static_cast<xir::ThreadGroupInst*>(inst))); break;
                case Tag::IF: {
                    auto* branch = static_cast<xir::IfInst*>(inst);
                    b.createSelectionMerge(blocks.at(branch->merge_block()), spv::SelectionControlMask::MaskNone);
                    b.createConditionalBranch(w.GetScalar(branch->condition()), blocks.at(branch->true_block()), blocks.at(branch->false_block()));
                    break;
                }
                case Tag::LOOP: {
                    auto* loop = static_cast<xir::LoopInst*>(inst);
                    b.createLoopMerge(blocks.at(loop->merge_block()), blocks.at(loop->update_block()), spv::LoopControlMask::MaskNone, {});
                    b.createBranch(false, blocks.at(loop->prepare_block()));
                    break;
                }
                case Tag::BRANCH: b.createBranch(false, blocks.at(static_cast<xir::BranchInst*>(inst)->target_block())); break;
                case Tag::CONDITIONAL_BRANCH: {
                    auto* branch = static_cast<xir::ConditionalBranchInst*>(inst);
                    b.createConditionalBranch(w.GetScalar(branch->condition()), blocks.at(branch->true_block()), blocks.at(branch->false_block()));
                    break;
                }
                case Tag::PHI: {
                    auto* phi = static_cast<xir::PhiInst*>(inst);
                    std::vector<const lc::Type*> scalars;
                    FlatScalars(phi->type(), scalars);
                    Vec ids;
                    for (const auto* s : scalars) {
                        const Id id = b.getUniqueId();
                        auto op = std::make_unique<spv::Instruction>(id, w.ScalarType(s), O::OpPhi);
                        ids.push_back(id);
                        b.addInstruction(std::move(op));
                    }
                    w.Values.emplace(phi, ids);
                    phis.emplace(phi, ids);
                    break;
                }
                case Tag::RASTER_DISCARD:
                    b.makeStatementTerminator(O::OpKill, "kill");
                    break;
                case Tag::RETURN: {
                    auto* ret = static_cast<xir::ReturnInst*>(inst);
                    if (!stage.Compute && ret->return_value()) {
                        const auto retVals = w.Get(ret->return_value());
                        const auto* retType = xirEntry->type();
                        auto storeOutput = [&](uint32_t loc, const lc::Type* mType, uint32_t offset) {
                            const uint32_t width = TypeWidth(mType);
                            const Id elem = w.ScalarType(mType->is_vector() ? mType->element() : mType);
                            Id value{};
                            if (width == 1) {
                                value = retVals.at(offset);
                            } else {
                                Args lanes;
                                for (uint32_t c = 0; c < width; ++c) lanes.push_back(retVals.at(offset + c));
                                value = b.createCompositeConstruct(b.makeVectorType(elem, int(width)), lanes);
                            }
                            b.createStore(value, w.Outputs.at(loc));
                        };
                        if (retType->is_structure()) {
                            uint32_t offset = 0;
                            for (size_t i = 0; i < retType->members().size(); ++i) {
                                storeOutput(stage.OutputMemberToLocation.at(uint32_t(i)), retType->members()[i], offset);
                                offset += TypeWidth(retType->members()[i]);
                            }
                        } else {
                            storeOutput(stage.OutputMemberToLocation.at(0u), retType, 0);
                        }
                    }
                    if (!b.getBuildPoint()->isTerminated()) b.makeStatementTerminator(O::OpReturn, "return");
                    break;
                }
                case Tag::UNREACHABLE:
                    if (!b.getBuildPoint()->isTerminated()) b.makeStatementTerminator(O::OpUnreachable, "unreachable");
                    break;
                default: throw std::invalid_argument("Unsupported XIR instruction in SPIR-V: " + std::to_string(int(inst->derived_instruction_tag())));
            }
        }
        ends[block] = b.getBuildPoint();
    }

    for (auto& [phi, ids] : phis) {
        // Patch the OpPhi instructions directly inside their owning blocks.
        auto* block = blocks.at(phi->parent_block());
        // Look up emitted instructions by result id.
        (void)block;
        (void)ids;
    }
    b.leaveFunction();

    // Populate OpPhi incoming operands after all blocks and end labels exist.
    std::vector<std::pair<const xir::PhiInst*, Vec>> phiList(phis.begin(), phis.end());
    Args words, result;
    b.dump(words);
    if (!phiList.empty()) {
        std::map<Id, std::vector<Id>> phiOperands;
        for (auto& [phi, ids] : phiList) {
            for (size_t k = 0; k < phi->incoming_count(); ++k) {
                auto [value, predBlock] = phi->incoming(k);
                const auto src = w.Get(value);
                const Id labelId = ends.at(predBlock)->getId();
                for (size_t lane = 0; lane < ids.size(); ++lane) {
                    phiOperands[ids[lane]].push_back(src[lane]);
                    phiOperands[ids[lane]].push_back(labelId);
                }
            }
        }
        Args patched;
        patched.reserve(words.size() + phiList.size() * 8);
        for (size_t i = 0; i < 5; ++i) patched.push_back(words[i]);
        for (size_t pos = 5; pos < words.size();) {
            const uint32_t word0 = words[pos];
            const uint32_t count = word0 >> 16;
            const uint32_t op = word0 & 0xffffu;
            if (op == static_cast<uint32_t>(O::OpPhi) && count == 3) {
                auto it = phiOperands.find(words[pos + 2]);
                if (it != phiOperands.end()) {
                    const uint32_t newCount = count + uint32_t(it->second.size());
                    patched.push_back((newCount << 16) | op);
                    patched.push_back(words[pos + 1]);
                    patched.push_back(words[pos + 2]);
                    patched.insert(patched.end(), it->second.begin(), it->second.end());
                    pos += count;
                    continue;
                }
            }
            patched.insert(patched.end(), words.begin() + pos, words.begin() + pos + count);
            pos += count;
        }
        words.swap(patched);
    }

    if (!ValidateSpirv(words)) throw std::runtime_error("Invalid SPIR-V before optimization");
    spvtools::Optimizer opt(SPV_ENV_VULKAN_1_2);
    opt.RegisterPerformancePasses();
    spvtools::OptimizerOptions options;
    options.set_preserve_bindings(true);
    if (!opt.Run(words.data(), words.size(), &result, options) || !ValidateSpirv(result)) throw std::runtime_error("Invalid optimized SPIR-V");
    return result;
}
}  // namespace luciora::compiler
