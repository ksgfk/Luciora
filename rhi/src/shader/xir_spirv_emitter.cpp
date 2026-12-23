#include <luciora/shader/xir_spirv_emitter.h>
#include <luisa/xir/instructions/arithmetic.h>
#include <luisa/xir/instructions/call.h>
#include <luisa/xir/instructions/cast.h>
#include <luisa/xir/constant.h>
#include <luisa/xir/instructions/branch.h>
#include <luisa/xir/instructions/if.h>
#include <luisa/xir/instructions/loop.h>
#include <luisa/xir/instructions/phi.h>
#include <memory>
#include <SPIRV/SpvBuilder.h>
#include <spirv-tools/optimizer.hpp>
#include <spirv/unified1/GLSL.std.450.h>
#include <stdexcept>

namespace luciora::compiler {
namespace {
namespace xir = lc::xir;
using Id = spv::Id;
using O = spv::Op;
using D = spv::Decoration;
using Sc = spv::StorageClass;
using Args = std::vector<Id>;
struct StructuredBuilder : spv::Builder {
    using spv::Builder::Builder;
    using spv::Builder::createSelectionMerge;
};
struct Writer {
    spv::SpvBuildLogger Log;
    StructuredBuilder B{spv::Spv_1_5, 0, &Log};
    Id F = B.makeFloatType(32), U = B.makeUintType(32), I = B.makeIntType(32), V = B.makeVectorType(F, 4), Glsl = B.import("GLSL.std.450");
    std::map<const xir::Value*, Id> Values;
    std::map<uint32_t, Id> Inputs, Outputs, Textures, Samplers;
    std::map<uint32_t, Args> Pending;
    Id Cbuffer{}, Raw{}, Storage{}, Invocation{};
    bool Pages{}, PreciseMath{};
    Id Type(const lc::Type* t);
    Id Get(const xir::Value* v);
    Id Arithmetic(const xir::ArithmeticInst& inst);
    Id Call(const xir::CallInst& inst);
    Id Cast(const xir::CastInst& inst);
    void Declare(const RasterStage& desc, spv::Instruction* entry);
};
Id Writer::Type(const lc::Type* t) {
    if (t->is_bool()) return B.makeBoolType();
    if (t->is_int32()) return I;
    if (t->is_uint32()) return U;
    if (t->is_float32()) return F;
    throw std::invalid_argument("unsupported XIR scalar type");
}
Id Writer::Get(const xir::Value* v) {
    if (v->derived_value_tag() != xir::DerivedValueTag::CONSTANT) return Values.at(v);
    const auto& c = *static_cast<const xir::Constant*>(v);
    if (v->type()->is_bool()) return B.makeBoolConstant(c.as<bool>());
    if (v->type()->is_float32()) return B.makeFloatConstant(c.as<float>());
    if (v->type()->is_int32()) return B.makeIntConstant(c.as<int>());
    return B.makeUintConstant(c.as<uint32_t>());
}
void Writer::Declare(const RasterStage& desc, spv::Instruction* entry) {
    auto variable = [&](Id type, Sc sc, const char* name) {
        auto id = B.createVariable(spv::NoPrecision, sc, type, name);
        entry->addIdOperand(id);
        return id;
    };
    if (desc.Compute) {
        Invocation = variable(B.makeVectorType(U, 3), Sc::Input, "Invocation");
        B.addDecoration(Invocation, D::BuiltIn, int(spv::BuiltIn::GlobalInvocationId));
    }
    for (bool input : {true, false}) {
        for (const auto& attr : input ? desc.Inputs : desc.Outputs) {
            auto type = attr.Location == FrontFacing ? B.makeBoolType() : attr.Component == Scalar::Float ? F
                                                                      : attr.Component == Scalar::Signed  ? I
                                                                                                          : U;
            if (attr.Width != 1) type = B.makeVectorType(type, int(attr.Width));
            auto id = variable(type, input ? Sc::Input : Sc::Output, nullptr);
            auto location = attr.Location;
            (input ? Inputs : Outputs)[location] = id;
            if (!input) Pending[location].resize(attr.Width);
            if (location < Position)
                B.addDecoration(id, D::Location, int(location));
            else
                B.addDecoration(id, D::BuiltIn, int(location == Position ? spv::BuiltIn::Position : location == VertexIndex ? spv::BuiltIn::VertexIndex
                                                                                                : location == InstanceIndex ? spv::BuiltIn::InstanceIndex
                                                                                                : location == FrontFacing   ? spv::BuiltIn::FrontFacing
                                                                                                                            : spv::BuiltIn::FragCoord));
        }
    }
    for (const auto& r : desc.Resources) {
        Id id{};
        if (r.Kind == Resource::Texture || r.Kind == Resource::Texel) {
            auto view = ViewType(r);
            auto dim = view == lc::Type::custom("SubpassInputView") ? spv::Dim::SubpassData : view == lc::Type::custom("TexelBufferView") ? spv::Dim::Buffer
                                                                                          : view == lc::Type::custom("TexCubeView")       ? spv::Dim::Cube
                                                                                                                                          : spv::Dim::Dim2D;
            if (r.Attachment) B.addCapability(spv::Capability::InputAttachment);
            if (r.Kind == Resource::Texel) B.addCapability(spv::Capability::SampledBuffer);
            auto type = B.makeImageType(r.UnsignedImage ? U : F, dim, r.Comparison, r.Shape == ImageShape::Array, false, r.Attachment ? 2 : 1, spv::ImageFormat::Unknown, nullptr);
            id = Textures[r.Slot] = variable(type, Sc::UniformConstant, r.Name.c_str());
            if (r.Attachment) B.addDecoration(id, D::InputAttachmentIndex, int(*r.Attachment));
        } else if (r.Kind == Resource::Sampler)
            id = Samplers[r.Slot] = variable(B.makeSamplerType(nullptr), Sc::UniformConstant, r.Name.c_str());
        else {
            bool uniform = r.Kind == Resource::Uniform;
            Id array = uniform ? B.makeArrayType(B.makeVectorType(U, 4), B.makeUintConstant(r.Bytes / 16), 16) : B.makeRuntimeArray(r.Writable ? U : B.makeVectorType(U, 4));
            B.addDecoration(array, D::ArrayStride, uniform || !r.Writable ? 16 : 4);
            Id block = B.makeStructType({array}, {}, r.Name.c_str());
            B.addDecoration(block, D::Block);
            B.addMemberDecoration(block, 0, D::Offset, 0);
            if (!uniform && !r.Writable) B.addMemberDecoration(block, 0, D::NonWritable);
            if (r.Count > 1) {
                block = B.makeArrayType(block, B.makeUintConstant(r.Count), 0);
                Pages = true;
                B.addCapability(spv::Capability::ShaderNonUniform);
                B.addCapability(spv::Capability::StorageBufferArrayNonUniformIndexing);
            }
            id = variable(block, uniform ? Sc::Uniform : Sc::StorageBuffer, r.Name.c_str());
            (uniform ? Cbuffer : r.Writable ? Storage
                                            : Raw) = id;
        }
        B.addDecoration(id, D::DescriptorSet, int(r.Set));
        B.addDecoration(id, D::Binding, int(r.Slot));
    }
}
Id Writer::Cast(const xir::CastInst& inst) {
    auto src = Type(inst.value()->type()), dst = Type(inst.type());
    auto value = Get(inst.value());
    if (src == dst) return value;
    auto op = O::OpBitcast;
    if (inst.op() == xir::CastOp::STATIC_CAST) {
        if (dst == F)
            op = src == I ? O::OpConvertSToF : O::OpConvertUToF;
        else if (src == F)
            op = dst == I ? O::OpConvertFToS : O::OpConvertFToU;
    }
    return B.createUnaryOp(op, dst, value);
}
Id Writer::Arithmetic(const xir::ArithmeticInst& inst) {
    using A = xir::ArithmeticOp;
    Args a;
    for (size_t k = 0; k < inst.operand_count(); ++k) a.push_back(Get(inst.operand(k)));
    const auto* src = inst.operand(0)->type();
    bool fp = src->is_float32(), si = src->is_int32();
    Id t = Type(inst.type());
    O op{};
    auto ext = [&](int code) { return B.createBuiltinCall(t, Glsl, code, a); };
    switch (inst.op()) {
        case A::BINARY_ADD: op = fp ? O::OpFAdd : O::OpIAdd; break;
        case A::BINARY_SUB: op = fp ? O::OpFSub : O::OpISub; break;
        case A::BINARY_MUL: op = fp ? O::OpFMul : O::OpIMul; break;
        case A::BINARY_DIV:
            op = fp ? O::OpFDiv : si ? O::OpSDiv
                                     : O::OpUDiv;
            break;
        case A::BINARY_MOD:
            op = fp ? O::OpFMod : si ? O::OpSRem
                                     : O::OpUMod;
            break;
        case A::BINARY_BIT_AND: op = O::OpBitwiseAnd; break;
        case A::BINARY_BIT_OR: op = O::OpBitwiseOr; break;
        case A::BINARY_BIT_XOR: op = O::OpBitwiseXor; break;
        case A::BINARY_SHIFT_LEFT: op = O::OpShiftLeftLogical; break;
        case A::BINARY_SHIFT_RIGHT:
            op = fp ? O::OpShiftRightLogical : si ? O::OpShiftRightArithmetic
                                                  : O::OpShiftRightLogical;
            break;
        case A::BINARY_LESS:
            op = fp ? O::OpFOrdLessThan : si ? O::OpSLessThan
                                             : O::OpULessThan;
            break;
        case A::BINARY_LESS_EQUAL:
            op = fp ? O::OpFOrdLessThanEqual : si ? O::OpSLessThanEqual
                                                  : O::OpULessThanEqual;
            break;
        case A::BINARY_GREATER:
            op = fp ? O::OpFOrdGreaterThan : si ? O::OpSGreaterThan
                                                : O::OpUGreaterThan;
            break;
        case A::BINARY_GREATER_EQUAL:
            op = fp ? O::OpFOrdGreaterThanEqual : si ? O::OpSGreaterThanEqual
                                                     : O::OpUGreaterThanEqual;
            break;
        case A::BINARY_EQUAL: op = fp ? O::OpFOrdEqual : O::OpIEqual; break;
        case A::BINARY_NOT_EQUAL: op = fp ? O::OpFUnordNotEqual : O::OpINotEqual; break;
        case A::UNARY_MINUS: op = fp ? O::OpFNegate : O::OpSNegate; break;
        case A::UNARY_BIT_NOT: op = src->is_bool() ? O::OpLogicalNot : O::OpNot; break;
        case A::SELECT: return B.createTriOp(O::OpSelect, t, a.at(2), a.at(1), a.at(0));
        case A::MAX: return ext(fp ? GLSLstd450FMax : si ? GLSLstd450SMax
                                                         : GLSLstd450UMax);
        case A::MIN: return ext(fp ? GLSLstd450FMin : si ? GLSLstd450SMin
                                                         : GLSLstd450UMin);
        case A::SATURATE:
            a.push_back(B.makeFloatConstant(0));
            a.push_back(B.makeFloatConstant(1));
            return ext(GLSLstd450FClamp);
        case A::CLAMP: return ext(fp ? GLSLstd450FClamp : si ? GLSLstd450SClamp
                                                             : GLSLstd450UClamp);
        case A::POW: return ext(GLSLstd450Pow);
        case A::ABS: return ext(fp ? GLSLstd450FAbs : GLSLstd450SAbs);
        case A::LOG2: return ext(GLSLstd450Log2);
        case A::FLOOR: return ext(GLSLstd450Floor);
        case A::SQRT: return ext(GLSLstd450Sqrt);
        case A::ROUND:
        case A::RINT: return ext(GLSLstd450RoundEven);
        case A::FMA: return ext(GLSLstd450Fma);
        case A::LERP: return ext(GLSLstd450FMix);
        default: throw std::invalid_argument("unsupported XIR arithmetic " + std::to_string(int(inst.op())));
    }
    if (src->is_bool()) {
        if (op == O::OpBitwiseAnd) op = O::OpLogicalAnd;
        if (op == O::OpBitwiseOr) op = O::OpLogicalOr;
        if (op == O::OpIEqual) op = O::OpLogicalEqual;
        if (op == O::OpINotEqual) op = O::OpLogicalNotEqual;
    }
    auto id = B.createOp(op, t, a);
    if (PreciseMath && fp && (op == O::OpFAdd || op == O::OpFMul || op == O::OpFSub || op == O::OpFDiv)) B.addDecoration(id, D::NoContraction);
    return id;
}
Id Writer::Call(const xir::CallInst& inst) {
    auto n = inst.callee()->name().value();
    auto arg = [&](size_t k) { return Get(inst.argument(k)); };
    auto lit = [&](size_t k) {
        auto* value = inst.argument(k);
        if (value->derived_value_tag() != xir::DerivedValueTag::CONSTANT) throw std::invalid_argument("dynamic stage location");
        return static_cast<const xir::Constant*>(value)->as<uint32_t>();
    };
    auto load = [&](Id ptr) { return B.createLoad(ptr, spv::NoPrecision); };
    if (n == "input_f" || n == "input_i" || n == "input_u") {
        Id value = load(Inputs.at(lit(0)));
        return B.getTypeId(value) == Type(inst.type()) ? value : B.createCompositeExtract(value, Type(inst.type()), lit(1));
    }
    if (n == "output") {
        Pending.at(lit(0)).at(lit(1)) = arg(2);
        return 0;
    }
    if (n == "cbuffer") {
        auto word = lit(0);
        return load(B.createOp(O::OpAccessChain, B.makePointer(Sc::Uniform, U), Args{Cbuffer, B.makeUintConstant(0), B.makeUintConstant(word / 4), B.makeUintConstant(word % 4)}));
    }
    if (n == "dispatch_index") return B.createCompositeExtract(load(Invocation), U, 0);
    if (n == "increment") {
        auto index = B.createBinOp(O::OpShiftRightLogical, U, arg(0), B.makeUintConstant(2));
        auto ptr = B.createOp(O::OpAccessChain, B.makePointer(Sc::StorageBuffer, U), Args{Storage, B.makeUintConstant(0), index});
        return B.createOp(O::OpAtomicIAdd, U, Args{ptr, B.makeUintConstant(uint32_t(spv::Scope::Device)), B.makeUintConstant(0), B.makeUintConstant(1)});
    }
    if (n == "channel" || n == "word_at") return B.createCompositeExtract(arg(0), n == "channel" ? F : U, lit(1));
    if (n == "raw4" || n == "raw_store") {
        Args offsets;
        if (Pages) {
            offsets.push_back(arg(0));
            B.addDecoration(arg(0), D::NonUniform);
        }
        offsets.push_back(B.makeUintConstant(0));
        offsets.push_back(B.createBinOp(O::OpShiftRightLogical, U, arg(1), B.makeUintConstant(n == "raw4" ? 4 : 2)));
        offsets.insert(offsets.begin(), n == "raw4" ? Raw : Storage);
        auto ptr = B.createOp(O::OpAccessChain, B.makePointer(Sc::StorageBuffer, n == "raw4" ? B.makeVectorType(U, 4) : U), offsets);
        if (Pages) B.addDecoration(ptr, D::NonUniform);
        if (n == "raw_store") {
            B.createStore(arg(2), ptr);
            return 0;
        }
        return load(ptr);
    }
    if (n == "ddx" || n == "ddy") B.addCapability(spv::Capability::DerivativeControl);
    if (n == "ddx" || n == "ddy") return B.createUnaryOp(n == "ddx" ? O::OpDPdxFine : O::OpDPdyFine, F, arg(0));
    if (n == "discard") {
        spv::Builder::If branch(arg(0), spv::SelectionControlMask::MaskNone, B);
        B.makeStatementTerminator(O::OpKill, "kill");
        branch.makeEndIf();
        return 0;
    }
    if (n == "load") {
        auto tex = load(Textures.at(lit(0)));
        Id coord = B.createCompositeConstruct(B.makeVectorType(I, 2), {arg(1), arg(2)});
        auto result = B.createOp(O::OpImageFetch, V, std::vector<spv::IdImmediate>{{true, tex}, {true, coord}, {false, spv::ImageOperandsMask::Lod}, {true, B.makeIntConstant(0)}});
        return result;
    }
    if (n == "texel" || n == "subpass") {
        auto tex = load(Textures.at(lit(0)));
        if (n == "texel") return B.createCompositeExtract(B.createBinOp(O::OpImageFetch, V, tex, arg(1)), F, lit(2));
        auto coord = B.makeNullConstant(B.makeVectorType(I, 2));
        return B.createCompositeExtract(B.createBinOp(O::OpImageRead, V, tex, coord), F, lit(1));
    }
    if (n == "grad" || n == "level" || n == "compare" || n == "sample") {
        auto image = load(Textures.at(lit(0)));
        auto handle = B.createBinOp(O::OpSampledImage, B.makeSampledImageType(B.getTypeId(image), nullptr), image, load(Samplers.at(lit(1))));
        if (n == "compare") {
            auto pos = B.createCompositeConstruct(B.makeVectorType(F, 3), {arg(2), arg(3), arg(4)});
            return B.createTriOp(O::OpImageSampleDrefImplicitLod, F, handle, pos, arg(5));
        }
        auto vec = [&](size_t k) { return B.createCompositeConstruct(B.makeVectorType(F, 2), {arg(k), arg(k + 1)}); };
        std::vector<spv::IdImmediate> args{{true, handle}, {true, vec(2)}};
        if (n == "grad") {
            args.emplace_back(false, spv::ImageOperandsMask::Grad);
            args.emplace_back(true, vec(4));
            args.emplace_back(true, vec(6));
        } else if (n == "level") {
            args.emplace_back(false, spv::ImageOperandsMask::Lod);
            args.emplace_back(true, arg(4));
        }
        auto op = n == "sample" ? O::OpImageSampleImplicitLod : O::OpImageSampleExplicitLod;
        auto sample = B.createOp(op, V, args);
        return n == "sample" ? B.createCompositeExtract(sample, F, lit(4)) : sample;
    }
    throw std::invalid_argument("unknown graphics intrinsic");
}
}  // namespace
std::vector<uint32_t> EmitSpirv(const RasterStage& stage, xir::Module& module) {
    Writer w;
    auto& b = w.B;
    b.addCapability(spv::Capability::Shader);
    b.setMemoryModel(spv::AddressingModel::Logical, spv::MemoryModel::GLSL450);
    auto* fn = b.makeEntryPoint("main");
    auto* entry = b.addEntryPoint(stage.Compute ? spv::ExecutionModel::GLCompute : stage.Pixel ? spv::ExecutionModel::Fragment
                                                                                               : spv::ExecutionModel::Vertex,
                                  fn, "main");
    if (stage.Pixel) b.addExecutionMode(fn, spv::ExecutionMode::OriginUpperLeft);
    if (stage.Compute) b.addExecutionMode(fn, spv::ExecutionMode::LocalSize, 64, 1, 1);
    w.PreciseMath = stage.PreciseMath && !stage.Pixel && !stage.Compute;
    w.Declare(stage, entry);
    for (auto* f : module.function_list()) {
        if (f->derived_function_tag() != xir::DerivedFunctionTag::KERNEL) continue;
        auto* kernel = static_cast<xir::KernelFunction*>(f);
        std::vector<xir::BasicBlock*> order;
        kernel->traverse_basic_blocks(xir::BasicBlockTraversalOrder::REVERSE_POST_ORDER, [&](xir::BasicBlock* block) { order.push_back(block); });
        std::map<const xir::BasicBlock*, spv::Block*> blocks, ends;
        std::map<const xir::PhiInst*, spv::Instruction*> phis;
        for (auto* block : order) blocks[block] = block == kernel->body_block() ? b.getBuildPoint() : &b.makeNewBlock();
        for (auto* block : order) {
            b.setBuildPoint(blocks.at(block));
            for (auto* inst : block->instructions()) {
                using Tag = xir::DerivedInstructionTag;
                switch (inst->derived_instruction_tag()) {
                    case Tag::CALL: w.Values[inst] = w.Call(*static_cast<xir::CallInst*>(inst)); break;
                    case Tag::CAST: w.Values[inst] = w.Cast(*static_cast<xir::CastInst*>(inst)); break;
                    case Tag::ARITHMETIC: w.Values[inst] = w.Arithmetic(*static_cast<xir::ArithmeticInst*>(inst)); break;
                    case Tag::IF: {
                        auto* branch = static_cast<xir::IfInst*>(inst);
                        b.createSelectionMerge(blocks.at(branch->merge_block()), spv::SelectionControlMask::MaskNone);
                        b.createConditionalBranch(w.Get(branch->condition()), blocks.at(branch->true_block()), blocks.at(branch->false_block()));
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
                        b.createConditionalBranch(w.Get(branch->condition()), blocks.at(branch->true_block()), blocks.at(branch->false_block()));
                        break;
                    }
                    case Tag::PHI: {
                        auto id = b.getUniqueId();
                        auto phi = std::make_unique<spv::Instruction>(id, w.Type(inst->type()), O::OpPhi);
                        w.Values[inst] = id;
                        phis.emplace(static_cast<xir::PhiInst*>(inst), phi.get());
                        b.addInstruction(std::move(phi));
                        break;
                    }
                    case Tag::RETURN: break;
                    default: throw std::invalid_argument("unsupported XIR instruction " + std::to_string(int(inst->derived_instruction_tag())));
                }
            }
            ends[block] = b.getBuildPoint();
        }
        // Back-edge operands are only available once the entire function has been visited.
        for (auto& [phi, op] : phis)
            for (size_t k = 0; k < phi->incoming_count(); ++k) {
                auto [value, block] = phi->incoming(k);
                op->addIdOperand(w.Get(value));
                op->addIdOperand(ends.at(block)->getId());
            }
    }
    for (auto& [location, v] : w.Pending) {
        auto value = v.size() == 1 ? v.front() : b.createCompositeConstruct(b.makeVectorType(w.F, int(v.size())), v);
        b.createStore(value, w.Outputs.at(location));
    }
    b.leaveFunction();
    Args words, result;
    b.dump(words);
    if (!ValidateSpirv(words)) throw std::runtime_error("invalid SPIR-V before optimization");
    spvtools::Optimizer opt(SPV_ENV_VULKAN_1_2);
    opt.RegisterPerformancePasses();
    // The declared RDG layout also covers inputs reserved for later lighting stages.
    spvtools::OptimizerOptions options;
    options.set_preserve_bindings(true);
    if (!opt.Run(words.data(), words.size(), &result, options) || !ValidateSpirv(result)) throw std::runtime_error("invalid optimized SPIR-V");
    return result;
}
}  // namespace luciora::compiler
