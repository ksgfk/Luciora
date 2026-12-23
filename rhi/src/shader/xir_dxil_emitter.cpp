#include <luciora/shader/xir_dxil_emitter.h>
#include <dxil_builder/dxil_builder.h>
#include <luisa/xir/constant.h>
#include <luisa/xir/instructions/arithmetic.h>
#include <luisa/xir/instructions/branch.h>
#include <luisa/xir/instructions/call.h>
#include <luisa/xir/instructions/cast.h>
#include <luisa/xir/instructions/phi.h>
#include <algorithm>
#include <array>
#include <stdexcept>

namespace luciora::compiler {
namespace {
namespace dx = luisa::dxil;
namespace xir = lc::xir;
using V = dx::ValueId;
using Bin = dx::BinaryOp;
using Op = dx::DxilOpCode;
using Pred = dx::CmpPred;
struct Writer {
    dx::Builder B;
    dx::TypeId I = B.make_int_type(32), F = B.make_float_type(32);
    std::map<const xir::Value*, V> Values;
    std::map<uint32_t, uint32_t> Inputs, Outputs;
    std::map<uint32_t, dx::ResourceId> Textures, Samplers;
    dx::ResourceId Cbuffer{}, Raw{}, Storage{};
    bool Pages{};
    explicit Writer(const RasterStage& desc) : B({desc.Compute ? dx::ShaderKind::Compute : desc.Pixel ? dx::ShaderKind::Pixel
                                                                                                      : dx::ShaderKind::Vertex,
                                                  6, 5}) {
        if (desc.Compute) B.set_compute_props(64, 1, 1);
        B.set_disable_math_refactoring(desc.PreciseMath && !desc.Pixel && !desc.Compute);
    }
    V U(uint32_t value) { return B.make_int_constant(32, value); }
    V Extract(V v, uint32_t index) { return B.create_extract_value(v, {&index, 1}); }
    V Dx(Op op, dx::TypeId type, std::initializer_list<V> args) { return B.create_dxil_op(op, type, {args.begin(), args.size()}); }
    dx::TypeId Type(const lc::Type* type);
    V Get(const xir::Value* value);
    V Arithmetic(const xir::ArithmeticInst& inst);
    V Call(const xir::CallInst& inst);
    V Cast(const xir::CastInst& inst);
    Reflection Declare(const RasterStage& desc);
    void Emit(xir::KernelFunction& kernel, dx::FunctionId fn);
};
dx::TypeId Writer::Type(const lc::Type* t) {
    if (t->is_bool()) return B.make_bool_type();
    if (t->is_int32() || t->is_uint32()) return I;
    if (t->is_float32()) return F;
    throw std::invalid_argument("unsupported DXIL scalar type");
}
V Writer::Get(const xir::Value* v) {
    if (v->derived_value_tag() != xir::DerivedValueTag::CONSTANT) return Values.at(v);
    const auto& c = *static_cast<const xir::Constant*>(v);
    if (v->type()->is_bool()) return B.make_bool_constant(c.as<bool>());
    if (v->type()->is_float32()) return B.make_float_constant(c.as<float>());
    if (v->type()->is_int32()) return U(uint32_t(c.as<int>()));
    return U(c.as<uint32_t>());
}
Reflection Writer::Declare(const RasterStage& desc) {
    using S = dx::SemanticKind;
    using K = dx::ResourceKind;
    using C = dx::CompType;
    using L = dx::InterpolationMode;
    Reflection reflection{"main", desc.Pixel, {}, {}};
    dx::RootSignatureDesc root;
    for (const auto& b : desc.Resources) {
        using Range = dx::DescriptorRangeType;
        if (b.Kind == Resource::Push) {
            root.parameters.push_back(dx::RootParameterDesc::root_constants(b.Slot, b.Set, b.Bytes / 4));
        } else {
            auto kind = b.Kind == Resource::Uniform ? Range::CBV : b.Kind == Resource::Sampler ? Range::Sampler
                                                               : b.Writable                    ? Range::UAV
                                                                                               : Range::SRV;
            dx::RootParameterDesc table;
            table.ranges.push_back({kind, b.Count, b.Slot, b.Set});
            root.parameters.push_back(std::move(table));
        }
        reflection.Bindings.emplace(uint32_t(reflection.Bindings.size()), b);
        luisa::string name(b.Name.c_str());
        switch (b.Kind) {
            case Resource::Uniform:
            case Resource::Push: {
                auto array = B.make_array_type(B.make_vector_type(I, 4), (b.Bytes + 15) / 16);
                auto block = B.make_struct_type({&array, 1}, name);
                Cbuffer = B.add_cbuffer({.name = name, .struct_type = block, .size_in_bytes = b.Bytes, .reg_slot = b.Slot, .reg_space = b.Set, .range_size = b.Count});
                break;
            }
            case Resource::Sampler: Samplers[b.Slot] = B.add_sampler({.name = name, .kind = b.Comparison ? dx::SamplerKind::Comparison : dx::SamplerKind::Default, .reg_slot = b.Slot, .reg_space = b.Set, .range_size = b.Count}); break;
            case Resource::Raw:
                if (b.Writable)
                    Storage = B.add_uav({.name = name, .kind = K::RawBuffer, .reg_slot = b.Slot, .reg_space = b.Set, .range_size = b.Count});
                else
                    Raw = B.add_srv({.name = name, .kind = K::RawBuffer, .reg_slot = b.Slot, .reg_space = b.Set, .range_size = b.Count});
                Pages = b.Count > 1;
                break;
            case Resource::Texture:
            case Resource::Texel:
                auto view = ViewType(b);
                if (b.Attachment) throw std::invalid_argument("subpass inputs are Vulkan-only");
                auto kind = view == lc::Type::custom("TexCubeView") ? K::TextureCube : view == lc::Type::custom("Tex2DArrayView") ? K::Texture2DArray
                                                                                   : view == lc::Type::custom("TexelBufferView")  ? K::TypedBuffer
                                                                                                                                  : K::Texture2D;
                Textures[b.Slot] = B.add_srv({.name = name, .kind = kind, .comp_type = b.UnsignedImage ? C::U32 : C::F32, .reg_slot = b.Slot, .reg_space = b.Set, .range_size = b.Count});
                break;
        }
    }
    if (!B.set_root_signature(root)) throw std::runtime_error("invalid DXIL root signature");
    for (bool input : {true, false}) {
        auto attrs = input ? desc.Inputs : desc.Outputs;
        std::ranges::sort(attrs, {}, &Varying::Location);
        for (auto v : attrs) {
            dx::SignatureElementDesc d;
            d.cols = v.Width;
            d.comp_type = v.Component == Scalar::Float ? C::F32 : v.Component == Scalar::Signed ? C::I32
                                                                                                : C::U32;
            switch (v.Location) {
                case Position:
                case FragCoord:
                    d.semantic_name = "SV_Position";
                    d.kind = S::Position;
                    break;
                case VertexIndex:
                    d.semantic_name = "SV_VertexID";
                    d.kind = S::VertexID;
                    break;
                case InstanceIndex:
                    d.semantic_name = "SV_InstanceID";
                    d.kind = S::InstanceID;
                    break;
                case FrontFacing:
                    d.semantic_name = "SV_IsFrontFace";
                    d.kind = S::IsFrontFace;
                    break;
                default:
                    d.semantic_index = v.Location;
                    if (desc.Pixel && !input) {
                        d.semantic_name = "SV_Target";
                        d.kind = S::Target;
                    } else
                        d.semantic_name = "TEXCOORD";
                    if (!desc.Pixel && input) reflection.Vertices.push_back({v.Location, v.Width, v.Component});
                    break;
            }
            if (desc.Pixel && input) d.interp_mode = d.kind == S::Position ? L::LinearNoperspective : d.comp_type == C::F32 ? L::Linear
                                                                                                                            : L::Constant;
            (input ? Inputs : Outputs)[v.Location] = input ? B.add_input_signature_element(d) : B.add_output_signature_element(d);
        }
    }
    reflection.Compute = desc.Compute;
    if (!desc.Compute && !B.pack_signatures()) throw std::runtime_error("DXIL signature packing failed");
    return reflection;
}
V Writer::Cast(const xir::CastInst& inst) {
    using C = dx::CastOp;
    auto* src = inst.value()->type();
    auto dst = Type(inst.type());
    auto value = Get(inst.value());
    if (Type(src) == dst) return value;
    auto op = C::BitCast;
    if (inst.op() == xir::CastOp::STATIC_CAST) {
        if (dst == F)
            op = src->is_int32() ? C::SIToFP : C::UIToFP;
        else if (src->is_float32())
            op = inst.type()->is_int32() ? C::FPToSI : C::FPToUI;
    }
    return B.create_cast(op, value, dst);
}
V Writer::Arithmetic(const xir::ArithmeticInst& inst) {
    using A = xir::ArithmeticOp;
    auto* src = inst.operand(0)->type();
    bool fp = src->is_float32(), si = src->is_int32();
    auto a = Get(inst.operand(0)), b = inst.operand_count() > 1 ? Get(inst.operand(1)) : V{}, c = inst.operand_count() > 2 ? Get(inst.operand(2)) : V{};
    auto bin = [&](Bin op) { return B.create_bin_op(op, a, b); };
    auto cmp = [&](Pred op) { return B.create_cmp(op, a, b); };
    auto min = fp ? Op::FMin : si ? Op::IMin
                                  : Op::UMin,
         max = fp ? Op::FMax : si ? Op::IMax
                                  : Op::UMax;
    auto type = Type(inst.type());
    switch (inst.op()) {
        case A::BINARY_ADD: return bin(fp ? Bin::FAdd : Bin::Add);
        case A::BINARY_SUB: return bin(fp ? Bin::FSub : Bin::Sub);
        case A::BINARY_MUL: return bin(fp ? Bin::FMul : Bin::Mul);
        case A::BINARY_DIV: return bin(fp ? Bin::FDiv : si ? Bin::SDiv
                                                           : Bin::UDiv);
        case A::BINARY_MOD: return bin(fp ? Bin::FRem : si ? Bin::SRem
                                                           : Bin::URem);
        case A::BINARY_BIT_AND: return bin(Bin::And);
        case A::BINARY_BIT_OR: return bin(Bin::Or);
        case A::BINARY_BIT_XOR: return bin(Bin::Xor);
        case A::BINARY_SHIFT_LEFT: return bin(Bin::Shl);
        case A::BINARY_SHIFT_RIGHT: return bin(si ? Bin::AShr : Bin::LShr);
        case A::BINARY_LESS: return cmp(fp ? Pred::FCmpOLT : si ? Pred::ICmpSLT
                                                                : Pred::ICmpULT);
        case A::BINARY_LESS_EQUAL: return cmp(fp ? Pred::FCmpOLE : si ? Pred::ICmpSLE
                                                                      : Pred::ICmpULE);
        case A::BINARY_GREATER: return cmp(fp ? Pred::FCmpOGT : si ? Pred::ICmpSGT
                                                                   : Pred::ICmpUGT);
        case A::BINARY_GREATER_EQUAL: return cmp(fp ? Pred::FCmpOGE : si ? Pred::ICmpSGE
                                                                         : Pred::ICmpUGE);
        case A::BINARY_EQUAL: return cmp(fp ? Pred::FCmpOEQ : Pred::ICmpEQ);
        case A::BINARY_NOT_EQUAL: return cmp(fp ? Pred::FCmpUNE : Pred::ICmpNE);
        case A::UNARY_MINUS: return B.create_unary_op(fp ? dx::UnaryOp::FNeg : dx::UnaryOp::Neg, a);
        case A::UNARY_BIT_NOT: return B.create_unary_op(dx::UnaryOp::Not, a);
        case A::SELECT: return B.create_select(c, b, a);
        case A::MAX: return Dx(max, type, {a, b});
        case A::MIN: return Dx(min, type, {a, b});
        case A::SATURATE: return Dx(Op::Saturate, F, {a});
        case A::CLAMP: return Dx(min, type, {Dx(max, type, {a, b}), c});
        case A::POW: return Dx(Op::Exp, F, {B.create_bin_op(Bin::FMul, Dx(Op::Log, F, {a}), b)});
        case A::ABS: return Dx(Op::FAbs, F, {a});
        case A::LOG2: return Dx(Op::Log, F, {a});
        case A::FLOOR: return Dx(Op::Round_ni, F, {a});
        case A::SQRT: return Dx(Op::Sqrt, F, {a});
        case A::ROUND:
        case A::RINT: return Dx(Op::Round_ne, F, {a});
        case A::FMA: return B.create_bin_op(Bin::FAdd, bin(Bin::FMul), c);
        case A::LERP: return B.create_bin_op(Bin::FAdd, a, B.create_bin_op(Bin::FMul, B.create_bin_op(Bin::FSub, b, a), c));
        default: throw std::invalid_argument("unsupported DXIL arithmetic");
    }
}

V Writer::Call(const xir::CallInst& inst) {
    auto name = inst.callee()->name().value();
    auto arg = [&](size_t i) { return Get(inst.argument(i)); };
    auto lit = [&](size_t i) {
        auto* v = inst.argument(i);
        if (v->derived_value_tag() != xir::DerivedValueTag::CONSTANT) throw std::invalid_argument("dynamic binding or lane");
        return static_cast<const xir::Constant*>(v)->as<uint32_t>();
    };
    if (name == "input_f" || name == "input_i" || name == "input_u") return B.create_load_input(Inputs.at(lit(0)), U(0), uint8_t(lit(1)));
    if (name == "output") {
        B.create_store_output(Outputs.at(lit(0)), U(0), uint8_t(lit(1)), arg(2));
        return {};
    }
    if (name == "cbuffer") {
        auto word = lit(0);
        return Extract(B.create_cbuffer_load_legacy(B.create_resource_handle(Cbuffer), U(word / 4), I), word % 4);
    }
    if (name == "dispatch_index") return B.create_thread_id(0);
    if (name == "increment") return B.create_atomic_bin_op(B.create_resource_handle(Storage), dx::AtomicOp::Add, {arg(0), V{}, V{}}, U(1));
    if (name == "word_at" || name == "channel") return Extract(arg(0), lit(1));
    if (name == "raw4" || name == "raw_store") {
        auto handle = B.create_resource_handle(name == "raw4" ? Raw : Storage, Pages ? arg(0) : V{}, Pages);
        if (name == "raw_store") {
            B.create_raw_buffer_store(handle, arg(1), {}, {arg(2), V{}, V{}, V{}}, 1, 4, I);
            return {};
        }
        return B.create_raw_buffer_load(handle, arg(1), {}, 0xf, 4, I);
    }
    if (name == "ddx" || name == "ddy") return Dx(name == "ddx" ? Op::DerivFineX : Op::DerivFineY, F, {arg(0)});
    if (name == "discard") return Dx(Op::Discard, B.make_void_type(), {arg(0)});
    if (name == "load") {
        auto handle = B.create_resource_handle(Textures.at(lit(0)));
        return B.create_texture_load(handle, U(0), {arg(1), arg(2), V{}}, {}, F);
    }
    if (name == "texel") return Extract(B.create_buffer_load(B.create_resource_handle(Textures.at(lit(0))), arg(1), {}, F), lit(2));
    if (name == "grad" || name == "level" || name == "compare" || name == "sample") {
        auto tex = B.create_resource_handle(Textures.at(lit(0))), sampler = B.create_resource_handle(Samplers.at(lit(1)));
        dx::TextureSampleArgs args;
        args.coord[0] = arg(2);
        args.coord[1] = arg(3);
        auto op = Op::Sample;
        uint32_t lane = 0;
        if (name == "grad") {
            op = Op::SampleGrad;
            args.ddx[0] = arg(4);
            args.ddx[1] = arg(5);
            args.ddy[0] = arg(6);
            args.ddy[1] = arg(7);
        } else if (name == "level") {
            op = Op::SampleLevel;
            args.lod_or_bias = arg(4);
        } else if (name == "compare") {
            op = Op::SampleCmp;
            args.coord[2] = arg(4);
            args.compare_val = arg(5);
        } else
            lane = lit(4);
        auto sample = B.create_texture_sample(op, tex, sampler, args, F);
        return name == "level" || name == "grad" ? sample : Extract(sample, lane);
    }
    throw std::invalid_argument("unknown DXIL graphics intrinsic");
}
void Writer::Emit(xir::KernelFunction& kernel, dx::FunctionId fn) {
    std::vector<xir::BasicBlock*> order;
    std::map<const xir::BasicBlock*, dx::BlockId> blocks;
    std::vector<const xir::PhiInst*> phis;
    kernel.traverse_basic_blocks(xir::BasicBlockTraversalOrder::REVERSE_POST_ORDER, [&](xir::BasicBlock* block) { order.push_back(block); });
    for (auto* block : order) blocks.emplace(block, B.make_block(fn));
    for (auto* block : order) {
        B.set_build_point(blocks.at(block));
        for (auto* inst : block->instructions()) {
            using Tag = xir::DerivedInstructionTag;
            switch (inst->derived_instruction_tag()) {
                case Tag::CALL: Values[inst] = Call(*static_cast<xir::CallInst*>(inst)); break;
                case Tag::CAST: Values[inst] = Cast(*static_cast<xir::CastInst*>(inst)); break;
                case Tag::ARITHMETIC: Values[inst] = Arithmetic(*static_cast<xir::ArithmeticInst*>(inst)); break;
                case Tag::PHI:
                    phis.push_back(static_cast<xir::PhiInst*>(inst));
                    Values[inst] = B.create_phi(Type(inst->type()));
                    break;
                case Tag::BRANCH: B.create_branch(blocks.at(static_cast<xir::BranchInst*>(inst)->target_block())); break;
                case Tag::CONDITIONAL_BRANCH: {
                    auto* branch = static_cast<xir::ConditionalBranchInst*>(inst);
                    B.create_cond_branch(Get(branch->condition()), blocks.at(branch->true_block()), blocks.at(branch->false_block()));
                    break;
                }
                case Tag::RETURN: B.create_return(); break;
                default: throw std::invalid_argument("unsupported XIR terminator");
            }
        }
    }
    for (auto* phi : phis)
        for (size_t k = 0; k < phi->incoming_count(); k++) {
            auto [value, block] = phi->incoming(k);
            B.add_phi_incoming(Values.at(phi), Get(value), blocks.at(block));
        }
}
}  // namespace
Stage EmitDxil(const RasterStage& desc, xir::Module& module) {
    Stage result;
    Writer w(desc);
    auto& b = w.B;
    auto fn = b.make_function(b.make_function_type(b.make_void_type(), {}), "main", dx::Linkage::External);
    result.Interface = w.Declare(desc);
    for (auto* f : module.function_list())
        if (f->derived_function_tag() == xir::DerivedFunctionTag::KERNEL)
            w.Emit(*static_cast<xir::KernelFunction*>(f), fn);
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
