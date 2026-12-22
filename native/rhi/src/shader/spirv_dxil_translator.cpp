#include <luciora/shader/spirv_dxil_translator.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <stdexcept>
#include <tuple>
#include <dxil_builder/dxil_builder.h>
#include <spirv-tools/optimizer.hpp>
#include <spirv/unified1/GLSL.std.450.h>
#include <spirv/unified1/spirv.h>

namespace luciora::compiler {
namespace {
namespace dx = luisa::dxil;
using V = dx::ValueId;
using Vec = std::vector<V>;
using Op = dx::DxilOpCode;
using Bin = dx::BinaryOp;
using Pred = dx::CmpPred;
using Cast = dx::CastOp;
void Check(bool ok) {
    if (!ok) throw std::invalid_argument("unsupported SPIR-V operand");
}
dx::CompType Component(Scalar s) {
    constexpr std::array kTypes{dx::CompType::F32, dx::CompType::I32, dx::CompType::U32, dx::CompType::I1};
    return kTypes.at(size_t(s));
}
struct Address {
    uint32_t Base, Type, Member{UINT32_MAX};
    V Offset{}, Descriptor{};
};
struct Emitter {
    const Module& M;
    dx::Builder B;
    dx::TypeId I, F, Z;
    std::map<uint32_t, Vec> Values;
    std::map<uint32_t, Address> Pointers;
    std::map<uint32_t, dx::BlockId> Blocks;
    std::map<uint32_t, dx::ResourceId> Resources;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> Signatures;
    std::map<uint32_t, V> Memory;
    std::map<uint32_t, std::vector<uint32_t>> OutputArrays;
    std::map<uint32_t, std::pair<dx::TypeId, Vec>> Outputs;
    std::vector<Instruction> Phis;
    explicit Emitter(const Module& m);
    dx::TypeId Type(uint32_t type);
    V U(uint32_t n);
    V A(Bin op, V a, V b);
    V Dx(Op op, dx::TypeId type, std::initializer_list<V> args);
    V Extract(V value, uint32_t index);
    V Lane(uint32_t id, size_t lane = 0);
    uint32_t Count(uint32_t type);
    void Declare();
    void Access(const Instruction& i);
    void Transfer(const Instruction& i);
    void Image(const Instruction& i);
    void Emit(const Instruction& i);
    V Math(const Instruction& i, uint32_t k);
    std::vector<std::byte> Build();
};

Emitter::Emitter(const Module& m) : M(m), B({m.Interface.Pixel ? dx::ShaderKind::Pixel : dx::ShaderKind::Vertex, 6, 5}),
                                    I(B.make_int_type(32)), F(B.make_float_type(32)), Z(B.make_bool_type()) {
    B.set_disable_math_refactoring(true);
}
dx::TypeId Emitter::Type(uint32_t type) {
    auto t = M.Def(type);
    for (unsigned depth = 0; t.Op == SpvOpTypeArray || t.Op == SpvOpTypeMatrix; ++depth) {
        Check(depth < 16);
        type = t[1];
        t = M.Def(type);
    }
    auto c = M.Component(type);
    return c == Scalar::Float ? F : c == Scalar::Boolean ? Z
                                                         : I;
}
V Emitter::U(uint32_t n) { return B.make_int_constant(32, n); }
V Emitter::A(Bin op, V a, V b) { return B.create_bin_op(op, a, b); }
V Emitter::Dx(Op op, dx::TypeId type, std::initializer_list<V> args) {
    return B.create_dxil_op(op, type, {args.begin(), args.size()});
}
V Emitter::Extract(V value, uint32_t index) { return B.create_extract_value(value, {&index, 1}); }
V Emitter::Lane(uint32_t id, size_t lane) {
    auto& v = Values.at(id);
    return v.at(v.size() == 1 ? 0 : lane);
}
uint32_t Emitter::Count(uint32_t type) {
    auto t = M.Def(type);
    uint64_t n = 1;
    for (unsigned depth = 0; t.Op == SpvOpTypeArray || t.Op == SpvOpTypeMatrix; ++depth) {
        Check(depth < 16);
        n *= t.Op == SpvOpTypeMatrix ? t[2] : M.Literal(t[2]);
        Check(n <= 16384);
        type = t[1];
        t = M.Def(type);
    }
    n *= M.Width(type);
    Check(n <= 16384);
    return uint32_t(n);
}

void Emitter::Declare() {
    using S = dx::SemanticKind;
    using K = dx::ResourceKind;
    using L = dx::InterpolationMode;
    for (const auto& [id, b] : M.Interface.Bindings) {
        auto t = M.Def(M.Def(M.Def(id)[0])[2]);
        if (t.Op == SpvOpTypeArray) t = M.Def(t[1]);
        luisa::string name(b.Name.c_str());
        if (b.Kind == Resource::Uniform || b.Kind == Resource::Push) {
            auto array = B.make_array_type(B.make_vector_type(I, 4), (b.Bytes + 15) / 16);
            auto block = B.make_struct_type({&array, 1}, name);
            Resources[id] = B.add_cbuffer({.name = name, .struct_type = block, .size_in_bytes = b.Bytes, .reg_slot = b.Slot, .reg_space = b.Set, .range_size = b.Count});
        } else if (b.Kind == Resource::Sampler) {
            Resources[id] = B.add_sampler({.name = name, .reg_slot = b.Slot, .reg_space = b.Set, .range_size = b.Count});
        } else {
            K kind = K::RawBuffer;
            dx::CompType ct = dx::CompType::Invalid;
            if (b.Kind != Resource::Raw) {
                Check(t.Op == SpvOpTypeImage);
                ct = Component(M.Component(t[1]));
                if (t[2] == SpvDimBuffer)
                    kind = K::TypedBuffer;
                else if (t[2] == SpvDimCube)
                    kind = t[4] ? K::TextureCubeArray : K::TextureCube;
                else {
                    Check(t[2] == SpvDim2D);
                    kind = t[4] ? K::Texture2DArray : K::Texture2D;
                }
            }
            if (b.Writable)
                Resources[id] = B.add_uav({.name = name, .kind = kind, .comp_type = ct, .reg_slot = b.Slot, .reg_space = b.Set, .range_size = b.Count});
            else
                Resources[id] = B.add_srv({.name = name, .kind = kind, .comp_type = ct, .reg_slot = b.Slot, .reg_space = b.Set, .range_size = b.Count});
        }
    }
    // Keep arbitrary semantics in location order in both signatures.
    std::map<std::tuple<bool, uint32_t, uint32_t, uint32_t>, dx::SignatureElementDesc> signature;
    for (auto i : M.Code) {
        if (i.Op != SpvOpVariable) continue;
        uint32_t id = i[1], type = M.Def(i[0])[2];
        Pointers[id] = {id, type};
        bool input = i[2] == SpvStorageClassInput;
        if (!input && i[2] != SpvStorageClassOutput) continue;
        auto add = [&](uint32_t member, uint32_t element, uint32_t row = 0) {
            auto target = member == UINT32_MAX ? id : type;
            auto builtin = M.Decoration(target, SpvDecorationBuiltIn, UINT32_MAX, member);
            auto location = M.Decoration(target, SpvDecorationLocation, 0, member);
            dx::SignatureElementDesc d;
            d.semantic_name = "TEXCOORD";
            d.semantic_index = location + row;
            switch (builtin) {
                case UINT32_MAX:
                    if (M.Interface.Pixel && !input) {
                        d.semantic_name = "SV_Target";
                        d.kind = S::Target;
                    }
                    break;
                case SpvBuiltInVertexIndex:
                    d.semantic_name = "SV_VertexID";
                    d.kind = S::VertexID;
                    break;
                case SpvBuiltInInstanceIndex:
                    d.semantic_name = "SV_InstanceID";
                    d.kind = S::InstanceID;
                    break;
                case SpvBuiltInPosition:
                case SpvBuiltInFragCoord:
                    d.semantic_name = "SV_Position";
                    d.kind = S::Position;
                    break;
                case SpvBuiltInFrontFacing:
                    d.semantic_name = "SV_IsFrontFace";
                    d.kind = S::IsFrontFace;
                    break;
                case SpvBuiltInFragDepth:
                    d.semantic_name = "SV_Depth";
                    d.kind = S::Depth;
                    break;
                case SpvBuiltInPointSize:
                case SpvBuiltInClipDistance:
                case SpvBuiltInCullDistance: return;
                default: throw std::invalid_argument("unsupported system value");
            }
            d.comp_type = Component(M.Component(element));
            d.cols = M.Width(element);
            if (d.kind == S::VertexID || d.kind == S::InstanceID || d.kind == S::IsFrontFace) d.comp_type = dx::CompType::U32;
            if (M.Interface.Pixel && input) d.interp_mode = d.kind == S::Position ? L::LinearNoperspective : (d.comp_type != dx::CompType::F32 || M.Decoration(id, SpvDecorationFlat, 0)) ? L::Constant
                                                                                                         : M.Decoration(id, SpvDecorationNoPerspective, 0)                                ? L::LinearNoperspective
                                                                                                                                                                                          : L::Linear;
            signature[{input, builtin == UINT32_MAX ? location + row : 65536 + builtin, id, member}] = d;
        };
        const auto t = M.Def(type);
        if (t.Op == SpvOpTypeStruct) {
            for (uint32_t j = 1; j < t.Args.size(); ++j) add(j - 1, t[j]);
        } else if (t.Op == SpvOpTypeArray && !input) {
            auto count = M.Literal(t[2]);
            Check(count <= 8);
            OutputArrays[id] = {};
            for (uint32_t row = 0; row < count; row++) add(UINT32_MAX, t[1], row);
        } else
            add(UINT32_MAX, type);
    }
    for (auto& [key, d] : signature) {
        auto [input, order, id, member] = key;
        auto sig = input ? B.add_input_signature_element(d) : B.add_output_signature_element(d);
        if (OutputArrays.contains(id))
            OutputArrays.at(id).push_back(sig);
        else
            Signatures[{id, member}] = sig;
        if (!input) Outputs[sig] = {d.comp_type == dx::CompType::F32 ? F : I, Vec(d.cols)};
    }
    Check(B.pack_signatures());
}
void Emitter::Access(const Instruction& i) {
    auto ptr = Pointers.at(i[2]);
    auto storage = M.Def(ptr.Base)[2];
    auto offset = ptr.Offset ? ptr.Offset : U(0);
    for (auto index : i.Args.subspan(3)) {
        auto t = M.Def(ptr.Type);
        if (t.Op == SpvOpTypeStruct) {
            auto member = M.Literal(index);
            if (storage == SpvStorageClassInput || storage == SpvStorageClassOutput)
                ptr.Member = member;
            else
                offset = A(Bin::Add, offset, U(M.Decoration(t[0], SpvDecorationOffset, 0, member)));
            ptr.Type = t[member + 1];
        } else {
            if (t.Op == SpvOpTypeArray && Resources.contains(ptr.Base) && M.Interface.Bindings.at(ptr.Base).Count > 1 && !ptr.Descriptor)
                ptr.Descriptor = Lane(index);
            else {
                uint32_t stride = 4;
                if (t.Op == SpvOpTypeArray || t.Op == SpvOpTypeRuntimeArray) stride = M.Decoration(t[0], SpvDecorationArrayStride, 4);
                if (t.Op == SpvOpTypeMatrix) stride = 16;
                if ((storage == SpvStorageClassPrivate || storage == SpvStorageClassFunction || OutputArrays.contains(ptr.Base)) && (t.Op == SpvOpTypeArray || t.Op == SpvOpTypeMatrix)) stride = 4 * Count(t[1]);
                offset = A(Bin::Add, offset, A(Bin::Mul, Lane(index), U(stride)));
            }
            ptr.Type = t[1];
        }
    }
    ptr.Offset = offset;
    Pointers[i[1]] = ptr;
}
void Emitter::Transfer(const Instruction& i) {
    bool load = i.Op == SpvOpLoad;
    auto p = Pointers.at(i[load ? 2 : 0]);
    uint32_t id = p.Base;
    auto storage = M.Def(id)[2];
    auto& v = Values[i[1]];
    auto offset = p.Offset ? p.Offset : U(0);
    if (storage == SpvStorageClassUniformConstant) {
        v = {B.create_resource_handle(Resources.at(id), p.Descriptor, bool(p.Descriptor))};
        return;
    }
    auto count = Count(p.Type);
    if (load) v.resize(count);
    if ((storage == SpvStorageClassInput || storage == SpvStorageClassOutput) && !OutputArrays.contains(id)) {
        if (!Signatures.contains({id, p.Member}) && !load) return;
        auto sig = Signatures.at({id, p.Member});
        uint32_t first = 0;
        if (p.Offset && M.Def(i[load ? 2 : 0]).Op == SpvOpAccessChain) {
            auto access = M.Def(i[load ? 2 : 0]);
            if (access.Args.size() > (p.Member == UINT32_MAX ? 3u : 4u)) first = M.Literal(access.Args.back());
        }
        for (uint32_t k = 0; k < count; k++) {
            Check(k + first < 4);
            if (storage == SpvStorageClassOutput) {
                auto address = Outputs.at(sig).second.at(k + first);
                if (load)
                    v[k] = B.create_load(address);
                else
                    B.create_store(v.at(k), address);
            } else if (load) {
                v[k] = B.create_load_input(sig, U(0), uint8_t(k + first));
                if (Type(p.Type) == Z) v[k] = B.create_cmp(Pred::ICmpNE, v[k], U(0));
            }
        }
        return;
    }
    if (Resources.contains(id)) {
        Check(load || M.Interface.Bindings.at(id).Writable);
        auto handle = B.create_resource_handle(Resources.at(id), p.Descriptor, bool(p.Descriptor));
        for (uint32_t k = 0; k < count; k++) {
            auto pos = A(Bin::Add, offset, U(4 * k));
            if (storage == SpvStorageClassStorageBuffer) {
                if (!load) {
                    B.create_raw_buffer_store(handle, pos, {}, {v.at(k), V{}, V{}, V{}}, 1, 4, Type(p.Type));
                    continue;
                }
                v[k] = Extract(B.create_raw_buffer_load(handle, pos, {}, 1, 4, Type(p.Type)), 0);
            } else {
                auto packed = B.create_cbuffer_load_legacy(handle, A(Bin::LShr, pos, U(4)), Type(p.Type));
                auto channel = A(Bin::And, A(Bin::LShr, pos, U(2)), U(3));
                v[k] = Extract(packed, 0);
                for (uint32_t c = 1; c < 4; ++c) v[k] = B.create_select(B.create_cmp(Pred::ICmpEQ, channel, U(c)), Extract(packed, c), v[k]);
            }
        }
        return;
    }
    for (uint32_t k = 0; k < count; k++) {
        V index = A(Bin::Add, A(Bin::LShr, offset, U(2)), U(k));
        auto ptr = B.create_gep(Type(p.Type), Memory.at(id), {&index, 1});
        if (load)
            v[k] = B.create_load(ptr);
        else
            B.create_store(v.at(k), ptr);
    }
}
void Emitter::Image(const Instruction& i) {
    auto& out = Values[i[1]];
    auto width = M.Width(i[0]);
    auto tex = Lane(i[2]);
    V result{};
    if (i.Op == SpvOpImageQuerySize || i.Op == SpvOpImageQuerySizeLod || i.Op == SpvOpImageQueryLevels) {
        result = Dx(Op::GetDimensions, {}, {tex, i.Args.size() > 3 ? Lane(i[3]) : U(0)});
        if (i.Op == SpvOpImageQueryLevels) {
            out = {Extract(result, 3)};
            return;
        }
    } else if (i.Op == SpvOpImageFetch || i.Op == SpvOpImageRead) {
        const auto image = M.Def(M.Def(i[2])[0]);
        if (image[2] == SpvDimBuffer)
            result = B.create_buffer_load(tex, Lane(i[3]), {}, Type(i[0]));
        else {
            std::array<V, 3> coord{}, delta{};
            for (size_t k = 0; k < Values.at(i[3]).size(); k++) coord.at(k) = Lane(i[3], k);
            V mip = U(0);
            if (i.Args.size() > 4) {
                auto flags = i[4];
                size_t arg = 5;
                if (flags & SpvImageOperandsLodMask) mip = Lane(i[arg++]);
                if (flags & SpvImageOperandsConstOffsetMask) {
                    auto& d = Values.at(i[arg]);
                    Check(d.size() <= 3);
                    std::copy(d.begin(), d.end(), delta.begin());
                }
            }
            result = B.create_texture_load(tex, mip, coord, delta, Type(i[0]));
        }
    } else {
        dx::TextureSampleArgs args;
        auto fill = [&](auto& dst, uint32_t arg) { auto& src=Values.at(arg);Check(src.size()<=dst.size());std::copy(src.begin(),src.end(),dst.begin()); };
        if (i.Op == SpvOpImageSampleProjImplicitLod || i.Op == SpvOpImageSampleProjExplicitLod) {
            auto& v = Values.at(i[3]);
            auto image = M.Def(M.Def(M.Def(i[2])[0])[1]);
            Check(image[2] == SpvDim2D && v.size() >= 3);
            for (size_t k = 0; k < 2; k++) args.coord[k] = A(Bin::FDiv, v[k], v[2]);
        } else
            fill(args.coord, i[3]);
        Op op = Op::Sample;
        size_t p = 4;
        if (i.Op == SpvOpImageSampleDrefImplicitLod || i.Op == SpvOpImageSampleDrefExplicitLod) {
            args.compare_val = Lane(i[p++]);
            op = Op::SampleCmp;
        }
        if (i.Args.size() > p) {
            uint32_t mask = i[p++];
            if (mask & SpvImageOperandsBiasMask) {
                op = Op::SampleBias;
                args.lod_or_bias = Lane(i[p++]);
            }
            if (mask & SpvImageOperandsLodMask) {
                op = args.compare_val ? Op::SampleCmpLevelZero : Op::SampleLevel;
                args.lod_or_bias = Lane(i[p++]);
            }
            if (mask & SpvImageOperandsGradMask) {
                op = Op::SampleGrad;
                fill(args.ddx, i[p++]);
                fill(args.ddy, i[p++]);
            }
            if (mask & SpvImageOperandsConstOffsetMask) fill(args.offset, i[p++]);
            Check(p == i.Args.size());
        }
        result = B.create_texture_sample(op, tex, Values.at(i[2]).at(1), args, Type(i[0]));
    }
    for (uint32_t k = 0; k < width; k++) out.push_back(Extract(result, k));
}
V Emitter::Math(const Instruction& i, uint32_t k) {
    auto arg = i.Op == SpvOpExtInst ? 4u : 2u;
    auto a = Lane(i[arg], k);
    auto b = i.Args.size() > arg + 1 ? Lane(i[arg + 1], k) : V{};
    auto c = i.Args.size() > arg + 2 ? Lane(i[arg + 2], k) : V{};
    auto f = [&](float n) { return B.make_float_constant(n); };
    switch (i.Op) {
        case SpvOpIAdd: return A(Bin::Add, a, b);
        case SpvOpISub: return A(Bin::Sub, a, b);
        case SpvOpIMul: return A(Bin::Mul, a, b);
        case SpvOpFAdd: return A(Bin::FAdd, a, b);
        case SpvOpFSub: return A(Bin::FSub, a, b);
        case SpvOpFMul: return A(Bin::FMul, a, b);
        case SpvOpVectorTimesScalar: return A(Bin::FMul, a, b);
        case SpvOpMatrixTimesScalar: return A(Bin::FMul, a, b);
        case SpvOpFDiv: return A(Bin::FDiv, a, b);
        case SpvOpSDiv: return A(Bin::SDiv, a, b);
        case SpvOpUDiv: return A(Bin::UDiv, a, b);
        case SpvOpSRem: return A(Bin::SRem, a, b);
        case SpvOpUMod: return A(Bin::URem, a, b);
        case SpvOpFRem: return A(Bin::FRem, a, b);
        case SpvOpBitwiseAnd: return A(Bin::And, a, b);
        case SpvOpBitwiseOr: return A(Bin::Or, a, b);
        case SpvOpBitwiseXor: return A(Bin::Xor, a, b);
        case SpvOpLogicalOr: return A(Bin::Or, a, b);
        case SpvOpLogicalAnd: return A(Bin::And, a, b);
        case SpvOpShiftRightLogical: return A(Bin::LShr, a, b);
        case SpvOpShiftRightArithmetic: return A(Bin::AShr, a, b);
        case SpvOpShiftLeftLogical: return A(Bin::Shl, a, b);
        case SpvOpIEqual: return B.create_cmp(Pred::ICmpEQ, a, b);
        case SpvOpINotEqual: return B.create_cmp(Pred::ICmpNE, a, b);
        case SpvOpLogicalEqual: return B.create_cmp(Pred::ICmpEQ, a, b);
        case SpvOpLogicalNotEqual: return B.create_cmp(Pred::ICmpNE, a, b);
        case SpvOpFOrdEqual: return B.create_cmp(Pred::FCmpOEQ, a, b);
        case SpvOpFOrdNotEqual: return B.create_cmp(Pred::FCmpONE, a, b);
        case SpvOpFOrdLessThan: return B.create_cmp(Pred::FCmpOLT, a, b);
        case SpvOpFOrdLessThanEqual: return B.create_cmp(Pred::FCmpOLE, a, b);
        case SpvOpFOrdGreaterThan: return B.create_cmp(Pred::FCmpOGT, a, b);
        case SpvOpFOrdGreaterThanEqual: return B.create_cmp(Pred::FCmpOGE, a, b);
        case SpvOpFUnordEqual: return B.create_cmp(Pred::FCmpUEQ, a, b);
        case SpvOpFUnordNotEqual: return B.create_cmp(Pred::FCmpUNE, a, b);
        case SpvOpFUnordLessThan: return B.create_cmp(Pred::FCmpULT, a, b);
        case SpvOpFUnordLessThanEqual: return B.create_cmp(Pred::FCmpULE, a, b);
        case SpvOpFUnordGreaterThan: return B.create_cmp(Pred::FCmpUGT, a, b);
        case SpvOpFUnordGreaterThanEqual: return B.create_cmp(Pred::FCmpUGE, a, b);
        case SpvOpSLessThan: return B.create_cmp(Pred::ICmpSLT, a, b);
        case SpvOpSLessThanEqual: return B.create_cmp(Pred::ICmpSLE, a, b);
        case SpvOpSGreaterThan: return B.create_cmp(Pred::ICmpSGT, a, b);
        case SpvOpSGreaterThanEqual: return B.create_cmp(Pred::ICmpSGE, a, b);
        case SpvOpULessThan: return B.create_cmp(Pred::ICmpULT, a, b);
        case SpvOpULessThanEqual: return B.create_cmp(Pred::ICmpULE, a, b);
        case SpvOpUGreaterThan: return B.create_cmp(Pred::ICmpUGT, a, b);
        case SpvOpUGreaterThanEqual: return B.create_cmp(Pred::ICmpUGE, a, b);
        case SpvOpDPdx: return Dx(Op::DerivCoarseX, F, {a});
        case SpvOpDPdy: return Dx(Op::DerivCoarseY, F, {a});
        case SpvOpDPdxCoarse: return Dx(Op::DerivCoarseX, F, {a});
        case SpvOpDPdyCoarse: return Dx(Op::DerivCoarseY, F, {a});
        case SpvOpDPdxFine: return Dx(Op::DerivFineX, F, {a});
        case SpvOpDPdyFine: return Dx(Op::DerivFineY, F, {a});
        case SpvOpIsNan: return Dx(Op::IsNaN, F, {a});
        case SpvOpIsInf: return Dx(Op::IsInf, F, {a});
        case SpvOpSelect: return B.create_select(a, b, c);
        case SpvOpFNegate: return B.create_unary_op(dx::UnaryOp::FNeg, a);
        case SpvOpSNegate: return B.create_unary_op(dx::UnaryOp::Neg, a);
        case SpvOpNot:
        case SpvOpLogicalNot: return B.create_unary_op(dx::UnaryOp::Not, a);
        case SpvOpConvertFToS: return B.create_cast(Cast::FPToSI, a, I);
        case SpvOpConvertFToU: return B.create_cast(Cast::FPToUI, a, I);
        case SpvOpConvertSToF: return B.create_cast(Cast::SIToFP, a, F);
        case SpvOpConvertUToF: return B.create_cast(Cast::UIToFP, a, F);
        case SpvOpBitCount: return Dx(Op::Countbits, I, {a});
        case SpvOpBitReverse: return Dx(Op::Bfrev, I, {a});
        case SpvOpBitFieldSExtract:
        case SpvOpBitFieldUExtract: {
            auto extracted = Dx(i.Op == SpvOpBitFieldSExtract ? Op::Ibfe : Op::Ubfe, I, {c, b, a});
            return B.create_select(B.create_cmp(Pred::ICmpEQ, c, U(32)), a, extracted);
        }
        case SpvOpBitFieldInsert: {
            auto count = Lane(i[5]);
            return B.create_select(B.create_cmp(Pred::ICmpEQ, count, U(32)), b, Dx(Op::Bfi, I, {count, c, b, a}));
        }
        case SpvOpBitcast: return Type(M.Def(i[2])[0]) == Type(i[0]) ? a : B.create_cast(Cast::BitCast, a, Type(i[0]));
        case SpvOpFMod: return A(Bin::FSub, a, A(Bin::FMul, b, Dx(Op::Round_ni, F, {A(Bin::FDiv, a, b)})));
        case SpvOpSMod: {
            auto r = A(Bin::SRem, a, b);
            auto adjust = A(Bin::And, B.create_cmp(Pred::ICmpNE, r, U(0)), B.create_cmp(Pred::ICmpSLT, A(Bin::Xor, r, b), U(0)));
            return B.create_select(adjust, A(Bin::Add, r, b), r);
        }
        case SpvOpExtInst:
            switch (i[3]) {
                case GLSLstd450Degrees: return A(Bin::FMul, a, f(57.2957795f));
                case GLSLstd450Radians: return A(Bin::FMul, a, f(0.01745329252f));
                case GLSLstd450Cross: {
                    auto x = (k + 1) % 3, y = (k + 2) % 3;
                    return A(Bin::FSub, A(Bin::FMul, Lane(i[4], x), Lane(i[5], y)), A(Bin::FMul, Lane(i[4], y), Lane(i[5], x)));
                }
                case GLSLstd450FAbs: return Dx(Op::FAbs, F, {a});
                case GLSLstd450Round: return Dx(Op::Round_ne, F, {a});
                case GLSLstd450RoundEven: return Dx(Op::Round_ne, F, {a});
                case GLSLstd450Floor: return Dx(Op::Round_ni, F, {a});
                case GLSLstd450Ceil: return Dx(Op::Round_pi, F, {a});
                case GLSLstd450Trunc: return Dx(Op::Round_z, F, {a});
                case GLSLstd450Fract: return Dx(Op::Frc, F, {a});
                case GLSLstd450Sqrt: return Dx(Op::Sqrt, F, {a});
                case GLSLstd450InverseSqrt: return Dx(Op::Rsqrt, F, {a});
                case GLSLstd450Sin: return Dx(Op::Sin, F, {a});
                case GLSLstd450Cos: return Dx(Op::Cos, F, {a});
                case GLSLstd450Tan: return Dx(Op::Tan, F, {a});
                case GLSLstd450Asin: return Dx(Op::Asin, F, {a});
                case GLSLstd450Acos: return Dx(Op::Acos, F, {a});
                case GLSLstd450Atan: return Dx(Op::Atan, F, {a});
                case GLSLstd450Exp2: return Dx(Op::Exp, F, {a});
                case GLSLstd450Log2: return Dx(Op::Log, F, {a});
                case GLSLstd450FMin: return Dx(Op::FMin, F, {a, b});
                case GLSLstd450FMax: return Dx(Op::FMax, F, {a, b});
                case GLSLstd450UMin: return Dx(Op::UMin, I, {a, b});
                case GLSLstd450UMax: return Dx(Op::UMax, I, {a, b});
                case GLSLstd450SMin: return Dx(Op::IMin, I, {a, b});
                case GLSLstd450SMax: return Dx(Op::IMax, I, {a, b});
                case GLSLstd450FClamp: return Dx(Op::FMin, F, {Dx(Op::FMax, F, {a, b}), c});
                case GLSLstd450UClamp: return Dx(Op::UMin, I, {Dx(Op::UMax, I, {a, b}), c});
                case GLSLstd450SClamp: return Dx(Op::IMin, I, {Dx(Op::IMax, I, {a, b}), c});
                case GLSLstd450FMix: return A(Bin::FAdd, a, A(Bin::FMul, A(Bin::FSub, b, a), c));
                case GLSLstd450Fma: return A(Bin::FAdd, A(Bin::FMul, a, b), c);
                case GLSLstd450Pow: return Dx(Op::Exp, F, {A(Bin::FMul, Dx(Op::Log, F, {a}), b)});
                case GLSLstd450Exp: return Dx(Op::Exp, F, {A(Bin::FMul, a, f(1.44269504f))});
                case GLSLstd450Log: return A(Bin::FMul, Dx(Op::Log, F, {a}), f(0.69314718f));
                case GLSLstd450Step: return B.create_select(B.create_cmp(Pred::FCmpOLT, b, a), f(0), f(1));
                case GLSLstd450SmoothStep: {
                    auto t = Dx(Op::Saturate, F, {A(Bin::FDiv, A(Bin::FSub, c, a), A(Bin::FSub, b, a))});
                    return A(Bin::FMul, A(Bin::FMul, t, t), A(Bin::FSub, f(3), A(Bin::FMul, f(2), t)));
                }
                case GLSLstd450Length:
                case GLSLstd450Normalize:
                case GLSLstd450Distance: {
                    V sum = f(0);
                    for (size_t j = 0; j < Values.at(i[4]).size(); j++) {
                        auto d = Lane(i[4], j);
                        if (i[3] == GLSLstd450Distance) d = A(Bin::FSub, d, Lane(i[5], j));
                        sum = A(Bin::FAdd, sum, A(Bin::FMul, d, d));
                    }
                    return i[3] == GLSLstd450Normalize ? A(Bin::FMul, a, Dx(Op::Rsqrt, F, {sum})) : Dx(Op::Sqrt, F, {sum});
                }
                default: throw std::invalid_argument("unhandled GLSL.std.450 instruction " + std::to_string(i[3]));
            }
        default: throw std::invalid_argument("unhandled SPIR-V instruction " + std::to_string(i.Op));
    }
}
void Emitter::Emit(const Instruction& i) {
    switch (i.Op) {
        case SpvOpNop:
        case SpvOpLine:
        case SpvOpNoLine:
        case SpvOpLoopMerge:
        case SpvOpSelectionMerge:
        case SpvOpVariable: return;
        case SpvOpLabel: B.set_build_point(Blocks.at(i[0])); return;
        case SpvOpBranch: B.create_branch(Blocks.at(i[0])); return;
        case SpvOpBranchConditional: B.create_cond_branch(Lane(i[0]), Blocks.at(i[1]), Blocks.at(i[2])); return;
        case SpvOpSwitch: {
            auto sw = B.create_switch(Lane(i[0]), Blocks.at(i[1]));
            for (size_t k = 2; k < i.Args.size(); k += 2) B.add_switch_case(sw, U(i[k]), Blocks.at(i[k + 1]));
            return;
        }
        case SpvOpReturn:
            for (auto& [sig, output] : Outputs) {
                auto& lanes = output.second;
                for (uint8_t lane = 0; lane < lanes.size(); ++lane) B.create_store_output(sig, U(0), lane, B.create_load(lanes[lane]));
            }
            B.create_return();
            return;
        case SpvOpUnreachable: B.create_unreachable(); return;
        case SpvOpTerminateInvocation:
        case SpvOpKill:
            (void)Dx(Op::Discard, B.make_void_type(), {B.make_bool_constant(true)});
            B.create_return();
            return;
        case SpvOpAccessChain:
        case SpvOpInBoundsAccessChain: Access(i); return;
        case SpvOpLoad:
        case SpvOpStore: Transfer(i); return;
        case SpvOpImageSampleProjImplicitLod:
        case SpvOpImageSampleProjExplicitLod:
        case SpvOpImageSampleImplicitLod:
        case SpvOpImageSampleExplicitLod:
        case SpvOpImageFetch:
        case SpvOpImageRead:
        case SpvOpImageSampleDrefImplicitLod:
        case SpvOpImageSampleDrefExplicitLod:
        case SpvOpImageQuerySize:
        case SpvOpImageQuerySizeLod:
        case SpvOpImageQueryLevels: Image(i); return;
        default: break;
    }
    auto& out = Values[i[1]];
    auto n = Count(i[0]);
    switch (i.Op) {
        case SpvOpConstant: out = {Type(i[0]) == F ? B.make_float32_bits_constant(i[2]) : U(i[2])}; break;
        case SpvOpConstantFalse:
        case SpvOpConstantTrue: out = {B.make_bool_constant(i.Op == SpvOpConstantTrue)}; break;
        case SpvOpUndef:
        case SpvOpConstantNull: out.assign(n, B.make_null_constant(Type(i[0]))); break;
        case SpvOpCopyObject: out = Values.at(i[2]); break;
        case SpvOpSampledImage: out = {Lane(i[2]), Lane(i[3])}; break;
        case SpvOpImage: out = {Lane(i[2])}; break;
        case SpvOpVectorShuffle: {
            const auto& a = Values.at(i[2]);
            const auto& b = Values.at(i[3]);
            for (auto index : i.Args.subspan(4)) out.push_back(index == UINT32_MAX ? B.make_undef(Type(i[0])) : index < a.size() ? a[index]
                                                                                                                                 : b.at(index - a.size()));
            break;
        }
        case SpvOpConstantComposite:
        case SpvOpCompositeConstruct:
            for (auto id : i.Args.subspan(2)) {
                auto& v = Values.at(id);
                Check(out.size() + v.size() <= 256);
                out.insert(out.end(), v.begin(), v.end());
            }
            break;
        case SpvOpCompositeExtract:
        case SpvOpCompositeInsert: {
            bool insert = i.Op == SpvOpCompositeInsert;
            auto source = i[insert ? 3 : 2];
            auto index = i[insert ? 4 : 3];
            auto type = M.Def(M.Def(source)[0]);
            index = 0;
            for (auto lane : i.Args.subspan(insert ? 4 : 3)) {
                Check(type.Op == SpvOpTypeMatrix || type.Op == SpvOpTypeVector || type.Op == SpvOpTypeArray);
                index += lane * Count(type[1]);
                type = M.Def(type[1]);
            }
            if (insert) {
                out = Values.at(source);
                size_t k = index;
                for (auto x : Values.at(i[2])) out.at(k++) = x;
            } else
                for (uint32_t k = 0; k < n; k++) out.push_back(Values.at(source).at(index + k));
            break;
        }
        case SpvOpVectorExtractDynamic:
        case SpvOpVectorInsertDynamic: {
            bool insert = i.Op == SpvOpVectorInsertDynamic;
            auto index = Lane(i[insert ? 4 : 3]);
            auto& v = Values.at(i[2]);
            if (!insert) out = {v.at(0)};
            for (uint32_t k = 0; k < v.size(); k++) {
                auto match = B.create_cmp(Pred::ICmpEQ, index, U(k));
                if (insert)
                    out.push_back(B.create_select(match, Lane(i[3]), v[k]));
                else
                    out[0] = B.create_select(match, v[k], out[0]);
            }
            break;
        }
        case SpvOpAll:
        case SpvOpAny: {
            auto v = Lane(i[2]);
            for (auto x : Values.at(i[2])) v = A(i.Op == SpvOpAll ? Bin::And : Bin::Or, v, x);
            out = {v};
            break;
        }
        case SpvOpTranspose: {
            const auto& src = Values.at(i[2]);
            auto rows = M.Width(M.Def(i[0])[1]);
            for (uint32_t k = 0; k < n; k++) out.push_back(src.at(k / rows + (k % rows) * (n / rows)));
            break;
        }
        case SpvOpDot:
        case SpvOpMatrixTimesVector:
        case SpvOpVectorTimesMatrix:
        case SpvOpMatrixTimesMatrix: {
            bool lhs = i.Op == SpvOpMatrixTimesVector || i.Op == SpvOpMatrixTimesMatrix;
            bool rhs = i.Op == SpvOpVectorTimesMatrix || i.Op == SpvOpMatrixTimesMatrix;
            uint32_t inner = lhs ? M.Def(M.Def(i[2])[0])[2] : uint32_t(Values.at(i[2]).size());
            auto rows = uint32_t(Values.at(i[2]).size()) / inner;
            for (uint32_t k = 0; k < n; k++) {
                auto sum = B.make_float_constant(0);
                for (uint32_t j = 0; j < inner; j++) sum = A(Bin::FAdd, sum, A(Bin::FMul, Lane(i[2], j * rows + k % rows), Lane(i[3], rhs ? (k / rows) * inner + j : j)));
                out.push_back(sum);
            }
            break;
        }
        case SpvOpExtInst:
            if (i[3] == GLSLstd450MatrixInverse || i[3] == GLSLstd450Determinant) {
                const auto& matrix = Values.at(i[4]);
                uint32_t size = M.Def(M.Def(i[4])[0])[2];
                Check(size >= 2 && size <= 4 && matrix.size() == size * size);
                auto minor = [&](auto& self, uint32_t rows, uint32_t cols) -> V {
                    if (!rows) return B.make_float_constant(1);
                    uint32_t row = std::countr_zero(rows);
                    V sum = B.make_float_constant(0);
                    bool negative = false;
                    for (uint32_t col = 0; col < size; ++col)
                        if ((cols >> col) & 1u) {
                            auto term = A(Bin::FMul, matrix[col * size + row], self(self, rows ^ (1u << row), cols ^ (1u << col)));
                            sum = A(negative ? Bin::FSub : Bin::FAdd, sum, term);
                            negative = !negative;
                        }
                    return sum;
                };
                auto all = (1u << size) - 1;
                auto det = minor(minor, all, all);
                if (i[3] == GLSLstd450Determinant)
                    out = {det};
                else
                    for (uint32_t k = 0; k < n; ++k) {
                        auto cofactor = minor(minor, all ^ (1u << (k / size)), all ^ (1u << (k % size)));
                        if ((k / size + k % size) & 1u) cofactor = B.create_unary_op(dx::UnaryOp::FNeg, cofactor);
                        out.push_back(A(Bin::FDiv, cofactor, det));
                    }
            } else
                for (uint32_t k = 0; k < n; k++) out.push_back(Math(i, k));
            break;
        case SpvOpPhi:
            Phis.push_back(i);
            for (uint32_t k = 0; k < n; k++) out.push_back(B.create_phi(Type(i[0])));
            break;
        default:
            for (uint32_t k = 0; k < n; k++) out.push_back(Math(i, k));
            break;
    }
}
std::vector<std::byte> Emitter::Build() {
    auto function = B.make_function(B.make_function_type(B.make_void_type(), {}), "main", dx::Linkage::External);
    Declare();
    bool body = false;
    bool first = true;
    for (auto i : M.Code) {
        if (i.Op == SpvOpFunction) Check(i[1] == M.EntryId);
        if (i.Op == SpvOpLabel) Blocks[i[0]] = B.make_block(function);
    }
    for (auto i : M.Code) {
        if (i.Op == SpvOpLabel) body = true;
        if (i.Op == SpvOpFunctionEnd) break;
        if (body || (i.Op >= SpvOpConstantTrue && i.Op <= SpvOpConstantNull) || i.Op == SpvOpUndef) Emit(i);
        if (body && first) {
            first = false;
            for (auto& [sig, output] : Outputs)
                for (auto& ptr : output.second) ptr = B.create_alloca(output.first);
            // OIT writes an array of SV_Target vectors with two dynamic indices.
            for (const auto& [id, targets] : OutputArrays) {
                auto type = Pointers.at(id).Type;
                auto data = B.create_alloca(Type(type), U(Count(type)));
                Memory[id] = data;
                uint32_t offset = 0;
                for (auto sig : targets)
                    for (auto& ptr : Outputs.at(sig).second) {
                        auto k = U(offset++);
                        ptr = B.create_gep(Type(type), data, {&k, 1});
                    }
            }
            for (auto& [id, p] : Pointers) {
                auto v = M.Def(id);
                if (v[2] != SpvStorageClassPrivate && v[2] != SpvStorageClassFunction) continue;
                Memory[id] = B.create_alloca(Type(p.Type), U(Count(p.Type)));
                if (v.Args.size() > 3) {
                    uint32_t words[]{id, v[3]};
                    Transfer({SpvOpStore, words});
                }
            }
        }
    }
    for (auto i : Phis) {
        auto& values = Values.at(i[1]);
        for (size_t k = 2; k < i.Args.size(); k += 2)
            for (size_t lane = 0; lane < values.size(); lane++)
                B.add_phi_incoming(values[lane], Lane(i[k], lane), Blocks.at(i[k + 1]));
    }
    B.set_entry_function(function, "main");
    auto result = B.build();
    if (!result) {
        std::fprintf(stderr, "%s\n", result.diagnostics.format_all().c_str());
        return {};
    }
    return {result.container_bytes.begin(), result.container_bytes.end()};
}
}  // namespace
std::vector<std::byte> TranslateDxil(Words words) {
    if (!ValidateSpirv(words)) return {};
    try {
        spvtools::Optimizer opt(SPV_ENV_VULKAN_1_2);
        opt.RegisterPass(spvtools::CreateInlineExhaustivePass());
        opt.RegisterPass(spvtools::CreateEliminateDeadFunctionsPass());
        opt.RegisterPerformancePasses();
        std::vector<uint32_t> code;
        if (!opt.Run(words.data(), words.size(), &code)) return {};
        auto m = Module::Create(code);
        return Emitter(m).Build();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "SPIR-V to DXIL: %s\n", e.what());
        return {};
    }
}
bool ValidateDxil(std::span<const std::byte> code) {
    return !code.empty() && dx::Builder::validate({code.data(), code.size()}).ok();
}
}  // namespace luciora::compiler
