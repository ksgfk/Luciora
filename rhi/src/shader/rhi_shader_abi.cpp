#include <luciora/shader/rhi_shader_abi.h>
#include <luciora/shader/dsl_rhi_intrinsics.h>
#include <luisa/ast/function.h>
#include <luisa/dsl/raster/raster_interpolation.h>
#include <luisa/xir/argument.h>
#include <luisa/xir/basic_block.h>
#include <luisa/xir/function.h>
#include <luisa/xir/instruction.h>
#include <luisa/xir/instructions/alloca.h>
#include <luisa/xir/instructions/atomic.h>
#include <luisa/xir/instructions/call.h>
#include <luisa/xir/instructions/resource.h>
#include <luisa/xir/instructions/thread_group.h>
#include <luisa/xir/module.h>
#include <luisa/xir/passes/uniformity_analysis.h>
#include <luisa/xir/special_register.h>
#include <luisa_codegen/spirv/spirv_codegen/buffer_layout.h>
#include <luisa_codegen/xir/raster_stage.h>
#include <algorithm>
#include <set>
#include <stdexcept>
#include <string_view>

namespace luciora::compiler {
namespace {
namespace xir = lc::xir;

Interpolation ParseInterpolation(const lc::Attribute& attr) {
    lc::RasterInterpolation mode{};
    if (!lc::parse_raster_interpolation(attr, mode)) return Interpolation::Linear;
    switch (mode) {
        case lc::RasterInterpolation::FLAT: return Interpolation::Constant;
        case lc::RasterInterpolation::CENTER_NO_PERSPECTIVE:
        case lc::RasterInterpolation::CENTROID_NO_PERSPECTIVE:
        case lc::RasterInterpolation::SAMPLE_NO_PERSPECTIVE: return Interpolation::LinearNoperspective;
        default: return Interpolation::Linear;
    }
}

uint32_t ParseSemanticLocation(std::string_view value, uint32_t fallback) {
    if (value == "SV_Position") return Position;
    if (value == "SV_VertexID") return VertexIndex;
    if (value == "SV_InstanceID") return InstanceIndex;
    if (value == "SV_IsFrontFace") return FrontFacing;
    if (value == "FragCoord") return FragCoord;
    if (value.starts_with("TEXCOORD")) {
        uint32_t loc = 0;
        for (char c : value.substr(8)) {
            if (c < '0' || c > '9') return fallback;
            loc = loc * 10u + uint32_t(c - '0');
        }
        return loc;
    }
    if (value.starts_with("SV_Target")) {
        uint32_t loc = 0;
        for (char c : value.substr(9)) {
            if (c < '0' || c > '9') return fallback;
            loc = loc * 10u + uint32_t(c - '0');
        }
        return loc;
    }
    return fallback;
}

bool SameBindingContract(const Binding& a, const Binding& b) {
    return a.Name == b.Name &&
           a.Kind == b.Kind &&
           a.Set == b.Set &&
           a.Slot == b.Slot &&
           a.Count == b.Count &&
           a.Bytes == b.Bytes &&
           a.Attachment == b.Attachment &&
           a.Shape == b.Shape &&
           a.Comparison == b.Comparison &&
           a.Writable == b.Writable &&
           a.UnsignedImage == b.UnsignedImage &&
           a.Component == b.Component &&
           a.ElementStride == b.ElementStride;
}

RhiDepthMode ConvertDepthMode(::lc::raster::Depth depth) {
    switch (depth) {
        case ::lc::raster::Depth::none: return RhiDepthMode::None;
        case ::lc::raster::Depth::any: return RhiDepthMode::Any;
        case ::lc::raster::Depth::greater_equal: return RhiDepthMode::GreaterEqual;
        case ::lc::raster::Depth::less_equal: return RhiDepthMode::LessEqual;
    }
    return RhiDepthMode::None;
}

bool IsImplicitSampleExternal(std::string_view name) {
    return (name.starts_with("luciora_sample2d") &&
            !name.starts_with("luciora_sample2d_level") &&
            !name.starts_with("luciora_sample2d_grad")) ||
           (name.starts_with("luciora_samplecube") &&
            !name.starts_with("luciora_samplecube_level"));
}

bool IsRhiExternal(std::string_view name) {
    return name.starts_with("luciora_sample2d") ||
           name.starts_with("luciora_samplecube") ||
           name.starts_with("luciora_load_texel") ||
           name.starts_with("luciora_load_subpass");
}

void InspectTypeCapabilities(const lc::Type* type, RhiStageAbiPlan& plan, std::set<const lc::Type*>& seen) {
    if (!type || !seen.insert(type).second) return;
    if (type->is_float64()) plan.UsesFloat64 = true;
    if (type->is_float16()) plan.UsesFloat16 = true;
    if (type->is_int16() || type->is_uint16()) plan.UsesInt16 = true;
    if (type->is_int64() || type->is_uint64()) plan.UsesInt64 = true;
    if (type->is_vector() || type->is_matrix() || type->is_array() || type->is_buffer() || type->is_texture()) {
        InspectTypeCapabilities(type->element(), plan, seen);
    } else if (type->is_structure()) {
        for (const auto* member : type->members()) InspectTypeCapabilities(member, plan, seen);
    }
}

bool Is64BitType(const lc::Type* type) {
    return type && (type->is_int64() || type->is_uint64() || type->is_float64());
}

std::string DescribeInterpolation(Interpolation mode) {
    switch (mode) {
        case Interpolation::Linear: return "Linear";
        case Interpolation::LinearNoperspective: return "LinearNoperspective";
        case Interpolation::Constant: return "Constant";
    }
    return "Unknown";
}

std::string DescribeScalar(Scalar s) {
    switch (s) {
        case Scalar::Float: return "Float";
        case Scalar::Signed: return "Signed";
        case Scalar::Unsigned: return "Unsigned";
        case Scalar::Boolean: return "Boolean";
    }
    return "Unknown";
}

uint32_t RegisterProperty(RhiStageAbiPlan& plan, const Binding& binding, bool d3d, const lc::Type* resourceType = nullptr) {
    if (!ViewType(binding) || binding.Count != 1u || binding.Set >= 4 ||
        (binding.Writable && binding.Kind != Resource::Raw && binding.Kind != Resource::Texture) ||
        (binding.Attachment && (!plan.IsPixel() || d3d || binding.Kind != Resource::Texture))) {
        throw std::invalid_argument("Invalid resource binding: " + binding.Name);
    }
    const BindingKey key{binding.Set, binding.Slot};
    if (auto it = plan.ExtBindings.find(key); it != plan.ExtBindings.end()) {
        auto& existing = plan.Properties.at(it->second);
        if (!SameBindingContract(existing.Desc, binding)) {
            throw std::invalid_argument("Conflicting (Set, Slot) binding (" + std::to_string(binding.Set) + ", " +
                                        std::to_string(binding.Slot) + "): '" + existing.Desc.Name + "' vs '" +
                                        binding.Name + "'");
        }
        return it->second;
    }
    const uint32_t index = uint32_t(plan.Properties.size());
    RhiProperty prop{};
    prop.Desc = binding;
    prop.Index = index;
    if (binding.Kind == Resource::Raw && binding.ElementStride > 0u && resourceType && resourceType->is_buffer()) {
        const auto* elem = resourceType->element();
        if (elem && !elem->is_custom()) {
            const auto layout = ::lc::spirv::plan_spirv_typed_buffer_layout(elem);
            prop.TypedBufferLayoutValid = layout.compatible();
            prop.TypedBaseAlignment = layout.base_alignment;
            prop.TypedByteOffset = layout.byte_offset;
            prop.RequiresWordStorageLayout = !layout.compatible();
        }
    }
    plan.Properties.push_back(std::move(prop));
    plan.ExtBindings.emplace(key, index);
    return index;
}

const xir::FunctionDefinition* FindEntry(RhiStageKind kind, const xir::Module& module) {
    const auto wanted = kind == RhiStageKind::Compute ? xir::DerivedFunctionTag::KERNEL : xir::DerivedFunctionTag::RASTER_STAGE;
    for (const auto* f : module.function_list()) {
        if (f->derived_function_tag() != wanted) continue;
        const auto* def = static_cast<const xir::FunctionDefinition*>(f);
        if (kind != RhiStageKind::Compute) {
            const auto expected = kind == RhiStageKind::Pixel ? xir::RasterStage::FRAGMENT : xir::RasterStage::VERTEX;
            if (static_cast<const xir::RasterStageFunction*>(def)->stage() != expected) {
                throw std::invalid_argument("XIR raster stage kind mismatch");
            }
        }
        return def;
    }
    throw std::invalid_argument("XIR module missing expected entry function");
}

}  // namespace

bool RhiStageAbiPlan::HasUavResources() const noexcept {
    for (const auto& prop : Properties) {
        if ((prop.Desc.Kind == Resource::Raw || prop.Desc.Kind == Resource::Texture) &&
            (prop.Desc.Writable || prop.Written || prop.Atomic)) {
            return true;
        }
    }
    return false;
}

Reflection RhiStageAbiPlan::BuildReflection() const {
    Reflection reflection{"main", IsPixel(), {}, {}, IsCompute(), BlockSize};
    if (!IsPixel() && !IsCompute()) {
        auto sorted = Inputs;
        std::ranges::sort(sorted, {}, &Varying::Location);
        for (const auto& v : sorted) {
            if (v.Location < Position) reflection.Vertices.push_back({v.Location, v.Width, v.Component});
        }
    }
    for (const auto& prop : Properties) {
        reflection.Bindings.emplace(prop.Index, prop.Desc);
    }
    return reflection;
}

RhiStageAbiPlan PlanRhiStageAbi(
    RhiStageKind kind,
    bool d3d,
    bool preciseMath,
    std::span<const Binding> reservedBindings,
    const lc::Function& astFunction,
    const xir::Module& module) {
    const auto* entry = FindEntry(kind, module);
    RhiStageAbiPlan plan{};
    plan.Kind = kind;
    plan.PreciseMath = preciseMath && kind == RhiStageKind::Vertex;
    if (kind == RhiStageKind::Compute) {
        const auto size = static_cast<const xir::KernelFunction*>(entry)->block_size();
        plan.BlockSize = {size.x, size.y, size.z};
    }

    for (const auto& reserved : reservedBindings) {
        (void)RegisterProperty(plan, reserved, d3d);
    }

    std::vector<const xir::Argument*> entryArgs;
    for (const auto* arg : entry->arguments()) entryArgs.push_back(arg);
    const auto astArgs = astFunction.arguments();
    const auto boundArgs = astFunction.bound_arguments();
    if (astArgs.size() != entryArgs.size()) {
        throw std::invalid_argument("AST/XIR entry argument count mismatch: AST=" + std::to_string(astArgs.size()) +
                                    ", XIR=" + std::to_string(entryArgs.size()));
    }

    for (size_t i = 0; i < entryArgs.size(); ++i) {
        const auto* xirArg = entryArgs[i];
        const bool isBound = i < boundArgs.size() && !luisa::holds_alternative<luisa::monostate>(boundArgs[i]);
        if (isBound) {
            uint64_t token = 0;
            if (const auto* buf = luisa::get_if<lc::Function::BufferBinding>(&boundArgs[i])) {
                token = buf->handle;
            } else if (const auto* tex = luisa::get_if<lc::Function::TextureBinding>(&boundArgs[i])) {
                token = tex->handle;
            } else {
                throw std::invalid_argument("Unsupported AST bound argument kind at index " + std::to_string(i));
            }
            const auto desc = LookupRhiBinding(token);
            if (!desc) {
                throw std::invalid_argument("Unregistered RHI resource handle token at argument " + std::to_string(i));
            }
            if (!xirArg->is_resource()) {
                throw std::invalid_argument("Captured RHI handle '" + desc->Name + "' is not an XIR ResourceArgument");
            }
            const uint32_t propIndex = RegisterProperty(plan, *desc, d3d, xirArg->type());
            plan.ArgBindings.emplace(xirArg, propIndex);
            continue;
        }
        if (kind == RhiStageKind::Compute) {
            throw std::invalid_argument("Compute kernels must use void() signature without positional parameters");
        }
        if (plan.StageInputArg != nullptr || !xirArg->is_value()) {
            throw std::invalid_argument("Raster stage must use pure Ret(StageIn) or Ret() signature");
        }
        plan.StageInputArg = xirArg;
        const auto* inputType = xirArg->type();
        if (!inputType || !inputType->is_structure()) {
            throw std::invalid_argument("Raster stage input must be a LUISA_STRUCT");
        }
        const auto members = inputType->members();
        const auto attrs = inputType->member_attributes();
        uint32_t nextLoc = 0;
        for (size_t m = 0; m < members.size(); ++m) {
            const auto* member = members[m];
            uint32_t loc = UINT32_MAX;
            Interpolation mode = Interpolation::Linear;
            if (m < attrs.size()) {
                const auto& attr = attrs[m];
                if (attr.key == "position") {
                    loc = kind == RhiStageKind::Pixel ? FragCoord : Position;
                    mode = Interpolation::LinearNoperspective;
                } else if (attr.key == "semantic") {
                    loc = ParseSemanticLocation(std::string_view{attr.value.data(), attr.value.size()}, UINT32_MAX);
                    if (kind == RhiStageKind::Pixel && loc == Position) loc = FragCoord;
                    if (loc == FragCoord || loc == Position) mode = Interpolation::LinearNoperspective;
                } else if (attr.key == lc::raster_interpolation_attribute_key) {
                    mode = ParseInterpolation(attr);
                }
            }
            if (loc == UINT32_MAX) {
                if (kind == RhiStageKind::Pixel && m == 0 && member->is_float32_vector() && member->dimension() == 4) {
                    loc = FragCoord;
                    mode = Interpolation::LinearNoperspective;
                } else {
                    loc = nextLoc++;
                }
            }
            const auto comp = TypeScalar(member);
            if (kind == RhiStageKind::Pixel && comp != Scalar::Float) mode = Interpolation::Constant;
            plan.Inputs.push_back({loc, TypeWidth(member), comp, mode});
            plan.InputMemberToLocation.emplace(uint32_t(m), loc);
        }
    }

    if (kind != RhiStageKind::Compute) {
        if (const auto* retType = entry->type()) {
            if (retType->is_vector() && retType->is_float32_vector() && retType->dimension() == 4) {
                const uint32_t loc = kind == RhiStageKind::Pixel ? 0u : Position;
                plan.Outputs.push_back({loc, 4u, Scalar::Float, Interpolation::Linear});
                plan.OutputMemberToLocation.emplace(0u, loc);
            } else if (retType->is_structure()) {
                const auto members = retType->members();
                const auto attrs = retType->member_attributes();
                uint32_t nextLoc = 0;
                for (size_t m = 0; m < members.size(); ++m) {
                    const auto* member = members[m];
                    uint32_t loc = UINT32_MAX;
                    Interpolation mode = Interpolation::Linear;
                    if (m < attrs.size()) {
                        const auto& attr = attrs[m];
                        if (attr.key == "position") {
                            loc = Position;
                            mode = Interpolation::LinearNoperspective;
                        } else if (attr.key == "semantic") {
                            loc = ParseSemanticLocation(std::string_view{attr.value.data(), attr.value.size()}, UINT32_MAX);
                        } else if (attr.key == lc::raster_interpolation_attribute_key) {
                            mode = ParseInterpolation(attr);
                        }
                    }
                    if (loc == UINT32_MAX) {
                        if (kind == RhiStageKind::Vertex && m == 0 && member->is_float32_vector() && member->dimension() == 4) {
                            loc = Position;
                            mode = Interpolation::LinearNoperspective;
                        } else {
                            loc = nextLoc++;
                        }
                    }
                    const auto comp = TypeScalar(member);
                    if (kind == RhiStageKind::Vertex && comp != Scalar::Float) mode = Interpolation::Constant;
                    plan.Outputs.push_back({loc, TypeWidth(member), comp, mode});
                    plan.OutputMemberToLocation.emplace(uint32_t(m), loc);
                }
            } else {
                throw std::invalid_argument("Unsupported raster stage return type");
            }
        } else if (kind == RhiStageKind::Vertex) {
            throw std::invalid_argument("Vertex stage must return position or varying structure");
        }
    }

    // Run uniformity analysis across the reachable module closure.
    xir::UniformityAnalysis uniformity;
    uniformity.analyze_module(&module);

    std::set<const xir::FunctionDefinition*> visited;
    std::vector<const xir::FunctionDefinition*> worklist{entry};
    std::set<const lc::Type*> seenTypes;
    bool hasConditional = false;
    auto markArg = [&](const xir::Value* val, bool read, bool write, bool atomic, bool isVolatile) {
        if (!val || val->derived_value_tag() != xir::DerivedValueTag::ARGUMENT) return;
        const auto* arg = static_cast<const xir::Argument*>(val);
        auto it = plan.ArgBindings.find(arg);
        if (it == plan.ArgBindings.end()) return;
        auto& prop = plan.Properties.at(it->second);
        prop.Used = true;
        prop.Read |= read;
        prop.Written |= write;
        prop.Atomic |= atomic;
        prop.Volatile |= isVolatile;
    };

    while (!worklist.empty()) {
        const auto* fn = worklist.back();
        worklist.pop_back();
        if (!fn || !visited.insert(fn).second || !fn->body_block()) continue;
        for (const auto* arg : fn->arguments()) InspectTypeCapabilities(arg->type(), plan, seenTypes);
        InspectTypeCapabilities(fn->type(), plan, seenTypes);

        fn->traverse_instructions([&](const xir::Instruction* inst) {
            InspectTypeCapabilities(inst->type(), plan, seenTypes);
            for (size_t i = 0; i < inst->operand_count(); ++i) {
                const auto* op = inst->operand(i);
                if (!op) continue;
                InspectTypeCapabilities(op->type(), plan, seenTypes);
                if (op->derived_value_tag() == xir::DerivedValueTag::SPECIAL_REGISTER) {
                    using Reg = xir::DerivedSpecialRegisterTag;
                    switch (static_cast<const xir::SpecialRegister*>(op)->derived_special_register_tag()) {
                        case Reg::DISPATCH_ID: plan.NeedGlobalInvocation = true; break;
                        case Reg::THREAD_ID: plan.NeedLocalInvocation = true; break;
                        case Reg::BLOCK_ID: plan.NeedWorkgroupId = true; break;
                        case Reg::WARP_SIZE: plan.NeedSubgroupSize = true; break;
                        case Reg::WARP_LANE_ID: plan.NeedSubgroupInvocation = true; break;
                        case Reg::RASTER_FRONT_FACING: plan.NeedFrontFace = true; break;
                        case Reg::RASTER_BASE_INSTANCE: plan.NeedBaseInstance = true; break;
                        case Reg::KERNEL_ID:
                            if (kind == RhiStageKind::Pixel) plan.NeedPrimitiveId = true;
                            break;
                        case Reg::RASTER_BARYCENTRICS: plan.NeedBarycentrics = true; break;
                        default: break;
                    }
                }
            }

            using Tag = xir::DerivedInstructionTag;
            switch (inst->derived_instruction_tag()) {
                case Tag::IF:
                case Tag::SWITCH:
                case Tag::LOOP:
                case Tag::SIMPLE_LOOP:
                case Tag::INDEXED_BRANCH:
                case Tag::CONDITIONAL_BRANCH:
                    hasConditional = true;
                    break;
                case Tag::ALLOCA:
                    if (static_cast<const xir::AllocaInst*>(inst)->is_shared()) {
                        if (kind != RhiStageKind::Compute) {
                            throw std::invalid_argument("Raster stages cannot use shared memory");
                        }
                        plan.UsesSharedMemory = true;
                    }
                    break;
                case Tag::RASTER_DISCARD:
                    if (kind != RhiStageKind::Pixel) {
                        throw std::invalid_argument("Raster discard is fragment-only");
                    }
                    plan.UsesDiscard = true;
                    break;
                case Tag::RESOURCE_READ: {
                    const auto* r = static_cast<const xir::ResourceReadInst*>(inst);
                    const bool vol = r->op() == xir::ResourceReadOp::BUFFER_VOLATILE_READ ||
                                     r->op() == xir::ResourceReadOp::BYTE_BUFFER_VOLATILE_READ;
                    markArg(r->operand(0), true, false, false, vol);
                    if (r->op() == xir::ResourceReadOp::TEXTURE2D_READ && r->operand(0)->derived_value_tag() == xir::DerivedValueTag::ARGUMENT) {
                        auto it = plan.ArgBindings.find(static_cast<const xir::Argument*>(r->operand(0)));
                        if (it != plan.ArgBindings.end() && plan.Properties[it->second].Desc.Writable) {
                            plan.UsesStorageImageReadWithoutFormat = true;
                        }
                    }
                    break;
                }
                case Tag::RESOURCE_WRITE: {
                    const auto* w = static_cast<const xir::ResourceWriteInst*>(inst);
                    const bool vol = w->op() == xir::ResourceWriteOp::BUFFER_VOLATILE_WRITE ||
                                     w->op() == xir::ResourceWriteOp::BYTE_BUFFER_VOLATILE_WRITE;
                    markArg(w->operand(0), false, true, false, vol);
                    if (w->op() == xir::ResourceWriteOp::TEXTURE2D_WRITE && w->operand(0)->derived_value_tag() == xir::DerivedValueTag::ARGUMENT) {
                        auto it = plan.ArgBindings.find(static_cast<const xir::Argument*>(w->operand(0)));
                        if (it != plan.ArgBindings.end() && plan.Properties[it->second].Desc.Writable) {
                            plan.UsesStorageImageWriteWithoutFormat = true;
                        }
                    }
                    break;
                }
                case Tag::RESOURCE_QUERY: {
                    const auto* q = static_cast<const xir::ResourceQueryInst*>(inst);
                    markArg(q->operand(0), true, false, false, false);
                    if (kind == RhiStageKind::Pixel && ::lc::raster::implicit_sample(q->op())) {
                        plan.HasQuadOperations = true;
                    }
                    break;
                }
                case Tag::ATOMIC: {
                    const auto* a = static_cast<const xir::AtomicInst*>(inst);
                    if (Is64BitType(a->type())) plan.UsesInt64Atomics = true;
                    if (a->base() && a->base()->isa<xir::AllocaInst>() &&
                        static_cast<const xir::AllocaInst*>(a->base())->is_shared()) {
                        plan.UsesSharedAtomics = true;
                    } else {
                        markArg(a->base(), true, true, true, true);
                    }
                    break;
                }
                case Tag::THREAD_GROUP: {
                    const auto op = static_cast<const xir::ThreadGroupInst*>(inst)->op();
                    const auto depth = ::lc::raster::depth_mode(op);
                    if (depth != ::lc::raster::Depth::none) {
                        if (kind != RhiStageKind::Pixel) {
                            throw std::invalid_argument("Depth output is fragment-only");
                        }
                        const auto converted = ConvertDepthMode(depth);
                        if (plan.DepthMode != RhiDepthMode::None && plan.DepthMode != converted) {
                            throw std::invalid_argument("Conflicting fragment depth output modes");
                        }
                        plan.DepthMode = converted;
                    } else if (op == xir::ThreadGroupOp::RASTER_QUAD_DDX || op == xir::ThreadGroupOp::RASTER_QUAD_DDY) {
                        plan.HasQuadOperations = true;
                    } else if (op == xir::ThreadGroupOp::SYNCHRONIZE_BLOCK) {
                        plan.UsesBarrier = true;
                    } else if (op != xir::ThreadGroupOp::SHADER_EXECUTION_REORDER) {
                        plan.UsesWaveOps = true;
                    }
                    break;
                }
                case Tag::CALL: {
                    const auto* call = static_cast<const xir::CallInst*>(inst);
                    const auto* callee = call->callee();
                    if (!callee) break;
                    if (callee->derived_function_tag() == xir::DerivedFunctionTag::EXTERNAL) {
                        const auto sv = callee->name().value_or("");
                        const std::string_view name{sv.data(), sv.size()};
                        if (IsRhiExternal(name)) {
                            if (call->argument_count() >= 1) markArg(call->argument(0), true, false, false, false);
                            if (name.starts_with("luciora_sample") && call->argument_count() >= 2) {
                                markArg(call->argument(1), true, false, false, false);
                            }
                            if (kind == RhiStageKind::Pixel && IsImplicitSampleExternal(name)) {
                                plan.HasQuadOperations = true;
                            }
                        }
                    } else if (const auto* def = const_cast<xir::Function*>(callee)->definition()) {
                        worklist.push_back(def);
                    }
                    break;
                }
                default: break;
            }
        });
    }

    for (auto& prop : plan.Properties) {
        if ((prop.Written || prop.Atomic) && !prop.Desc.Writable) {
            throw std::invalid_argument("Write/atomic access to read-only RHI handle '" + prop.Desc.Name + "'");
        }
        if (prop.Volatile && (prop.Written || prop.Atomic)) {
            prop.GloballyCoherent = true;
        }
    }

    if (plan.DepthMode != RhiDepthMode::None) {
        plan.AllPathsWriteDepth = ::lc::raster::all_paths_write_depth(*static_cast<const xir::RasterStageFunction*>(entry));
        if (!plan.AllPathsWriteDepth) {
            throw std::invalid_argument("Every non-discard fragment return path must write depth");
        }
    }
    plan.ProtectQuadOperations = plan.HasQuadOperations && (hasConditional || plan.UsesDiscard);
    return plan;
}

RhiRasterAbiPlan PlanRhiRasterAbi(
    bool d3d,
    bool vsPreciseMath,
    bool psPreciseMath,
    std::span<const Binding> vsReserved,
    std::span<const Binding> psReserved,
    const lc::Function& vsAst,
    const xir::Module& vsModule,
    const lc::Function& psAst,
    const xir::Module& psModule) {
    RhiRasterAbiPlan raster{};
    raster.Vertex = PlanRhiStageAbi(RhiStageKind::Vertex, d3d, vsPreciseMath, vsReserved, vsAst, vsModule);
    raster.Pixel = PlanRhiStageAbi(RhiStageKind::Pixel, d3d, psPreciseMath, psReserved, psAst, psModule);

    std::map<uint32_t, const Varying*> vsOutputs;
    for (const auto& out : raster.Vertex.Outputs) {
        if (out.Location < Position) {
            if (!vsOutputs.emplace(out.Location, &out).second) {
                throw std::invalid_argument("Duplicate VS output varying location " + std::to_string(out.Location));
            }
        }
    }
    for (const auto& in : raster.Pixel.Inputs) {
        if (in.Location >= Position) continue;
        auto it = vsOutputs.find(in.Location);
        if (it == vsOutputs.end()) {
            throw std::invalid_argument("VS/PS varying mismatch: PS input location " + std::to_string(in.Location) +
                                        " has no matching VS output");
        }
        const auto& out = *it->second;
        if (out.Component != in.Component || out.Width != in.Width || out.Mode != in.Mode) {
            throw std::invalid_argument("VS/PS varying mismatch at location " + std::to_string(in.Location) +
                                        ": VS=(" + DescribeScalar(out.Component) + "x" + std::to_string(out.Width) +
                                        ", " + DescribeInterpolation(out.Mode) + ") vs PS=(" +
                                        DescribeScalar(in.Component) + "x" + std::to_string(in.Width) +
                                        ", " + DescribeInterpolation(in.Mode) + ")");
        }
    }

    std::map<BindingKey, uint32_t> mergedByKey;
    uint32_t pushIndex = UINT32_MAX;
    auto mergeProps = [&](const std::vector<RhiProperty>& props) {
        for (const auto& prop : props) {
            if (prop.Desc.Kind == Resource::Push) {
                if (pushIndex == UINT32_MAX) {
                    pushIndex = uint32_t(raster.MergedBindings.size());
                    RhiProperty copy = prop;
                    copy.Index = pushIndex;
                    raster.MergedBindings.push_back(std::move(copy));
                } else {
                    auto& existing = raster.MergedBindings[pushIndex];
                    if (existing.Desc.Bytes != prop.Desc.Bytes || existing.Desc.Name != prop.Desc.Name ||
                        (d3d && (existing.Desc.Set != prop.Desc.Set || existing.Desc.Slot != prop.Desc.Slot))) {
                        throw std::invalid_argument("Conflicting PushConstant declaration across VS/PS: '" +
                                                    existing.Desc.Name + "' vs '" + prop.Desc.Name + "'");
                    }
                    existing.Used |= prop.Used;
                    existing.Read |= prop.Read;
                    existing.Written |= prop.Written;
                }
                continue;
            }
            const BindingKey key{prop.Desc.Set, prop.Desc.Slot};
            if (auto it = mergedByKey.find(key); it != mergedByKey.end()) {
                auto& existing = raster.MergedBindings[it->second];
                if (!SameBindingContract(existing.Desc, prop.Desc)) {
                    throw std::invalid_argument("Conflicting cross-stage descriptor at (" + std::to_string(key.Set) + ", " +
                                                std::to_string(key.Slot) + "): '" + existing.Desc.Name + "' vs '" +
                                                prop.Desc.Name + "'");
                }
                existing.Used |= prop.Used;
                existing.Read |= prop.Read;
                existing.Written |= prop.Written;
                existing.Atomic |= prop.Atomic;
                existing.Volatile |= prop.Volatile;
                existing.NonUniformIndexed |= prop.NonUniformIndexed;
                existing.GloballyCoherent |= prop.GloballyCoherent;
                existing.TypedBufferLayoutValid &= prop.TypedBufferLayoutValid;
                existing.RequiresWordStorageLayout |= prop.RequiresWordStorageLayout;
                continue;
            }
            const uint32_t idx = uint32_t(raster.MergedBindings.size());
            RhiProperty copy = prop;
            copy.Index = idx;
            raster.MergedBindings.push_back(std::move(copy));
            mergedByKey.emplace(key, idx);
        }
    };
    mergeProps(raster.Vertex.Properties);
    mergeProps(raster.Pixel.Properties);
    return raster;
}

RhiComputeAbiPlan PlanRhiComputeAbi(
    bool d3d,
    bool preciseMath,
    std::span<const Binding> reservedBindings,
    const lc::Function& astFunction,
    const xir::Module& module) {
    return RhiComputeAbiPlan{
        .Compute = PlanRhiStageAbi(RhiStageKind::Compute, d3d, preciseMath, reservedBindings, astFunction, module),
    };
}

RhiDxilBindingPlan BuildDxilBindingPlan(const RhiStageAbiPlan& stage) {
    RhiDxilBindingPlan plan{};
    plan.ShaderModelMajor = 6u;
    plan.ShaderModelMinor = stage.UsesInt64Atomics ? 6u : 5u;
    plan.DisableMathRefactoring = stage.PreciseMath && !stage.IsPixel() && !stage.IsCompute();
    plan.PreserveDenorms = plan.DisableMathRefactoring;

    uint32_t writableBuffers = 0u;
    bool anyVolatile = false;
    for (const auto& prop : stage.Properties) {
        const auto& b = prop.Desc;
        if (b.Kind == Resource::Raw && (b.Writable || prop.Written || prop.Atomic)) ++writableBuffers;
        if (prop.Volatile) anyVolatile = true;
        plan.RootParameters.push_back(RhiDxilRootParameter{
            .PropertyIndex = prop.Index,
            .Set = b.Set,
            .Slot = b.Slot,
            .Count = b.Count,
            .Num32BitValues = b.Kind == Resource::Push ? (b.Bytes + 3u) / 4u : 0u,
            .Kind = b.Kind,
            .Writable = b.Writable,
            .IsRootConstants = b.Kind == Resource::Push,
        });
    }
    plan.ResourcesMayAlias = (writableBuffers >= 2u) || anyVolatile;

    if (!stage.IsCompute()) {
        auto buildSide = [&](const std::vector<Varying>& src, bool isOutput, std::vector<RhiDxilSignatureElement>& dst) {
            auto sorted = src;
            std::ranges::sort(sorted, {}, &Varying::Location);
            for (const auto& v : sorted) {
                RhiDxilSignatureElement elem{};
                elem.Location = v.Location;
                elem.Width = v.Width;
                elem.Component = v.Component;
                elem.Mode = v.Mode;
                elem.IsOutput = isOutput;
                switch (v.Location) {
                    case Position:
                    case FragCoord:
                        elem.SemanticName = "SV_Position";
                        elem.IsSystemValue = true;
                        break;
                    case VertexIndex:
                        elem.SemanticName = "SV_VertexID";
                        elem.Component = Scalar::Unsigned;
                        elem.IsSystemValue = true;
                        break;
                    case InstanceIndex:
                        elem.SemanticName = "SV_InstanceID";
                        elem.Component = Scalar::Unsigned;
                        elem.IsSystemValue = true;
                        break;
                    case FrontFacing:
                        elem.SemanticName = "SV_IsFrontFace";
                        elem.Component = Scalar::Unsigned;
                        elem.IsSystemValue = true;
                        break;
                    default:
                        elem.SemanticIndex = v.Location;
                        elem.SemanticName = (stage.IsPixel() && isOutput) ? "SV_Target" : "TEXCOORD";
                        elem.IsSystemValue = stage.IsPixel() && isOutput;
                        break;
                }
                dst.push_back(std::move(elem));
            }
        };
        buildSide(stage.Inputs, false, plan.Inputs);
        buildSide(stage.Outputs, true, plan.Outputs);
    }
    return plan;
}

RhiSpirvBindingPlan BuildSpirvBindingPlan(const RhiStageAbiPlan& stage) {
    RhiSpirvBindingPlan plan{};
    plan.ExecutionModel = stage.IsCompute() ? RhiSpirvExecutionModel::GLCompute
                          : stage.IsPixel() ? RhiSpirvExecutionModel::Fragment
                                            : RhiSpirvExecutionModel::Vertex;
    if (stage.IsPixel()) {
        plan.ExecutionModes.push_back(RhiSpirvExecutionMode::OriginUpperLeft);
        if (stage.DepthMode != RhiDepthMode::None) {
            plan.ExecutionModes.push_back(RhiSpirvExecutionMode::DepthReplacing);
            if (stage.DepthMode == RhiDepthMode::GreaterEqual) {
                plan.ExecutionModes.push_back(RhiSpirvExecutionMode::DepthGreater);
            } else if (stage.DepthMode == RhiDepthMode::LessEqual) {
                plan.ExecutionModes.push_back(RhiSpirvExecutionMode::DepthLess);
            }
        }
    } else if (stage.IsCompute()) {
        plan.ExecutionModes.push_back(RhiSpirvExecutionMode::LocalSize);
    }

    if (stage.NeedGlobalInvocation) plan.BuiltIns.push_back(RhiSpirvBuiltIn::GlobalInvocationId);
    if (stage.NeedLocalInvocation) plan.BuiltIns.push_back(RhiSpirvBuiltIn::LocalInvocationId);
    if (stage.NeedWorkgroupId) plan.BuiltIns.push_back(RhiSpirvBuiltIn::WorkgroupId);
    if (stage.NeedSubgroupSize) plan.BuiltIns.push_back(RhiSpirvBuiltIn::SubgroupSize);
    if (stage.NeedSubgroupInvocation) plan.BuiltIns.push_back(RhiSpirvBuiltIn::SubgroupLocalInvocationId);
    if (stage.NeedFrontFace) plan.BuiltIns.push_back(RhiSpirvBuiltIn::FrontFacing);
    if (stage.NeedBaseInstance) plan.BuiltIns.push_back(RhiSpirvBuiltIn::InstanceIndex);
    if (stage.NeedPrimitiveId) plan.BuiltIns.push_back(RhiSpirvBuiltIn::PrimitiveId);
    if (stage.NeedBarycentrics) plan.BuiltIns.push_back(RhiSpirvBuiltIn::BaryCoordKHR);

    for (const auto& prop : stage.Properties) {
        if (prop.Desc.Kind != Resource::Raw) continue;
        plan.BufferLayouts.push_back(RhiSpirvBufferLayoutPlan{
            .PropertyIndex = prop.Index,
            .TypedCompatible = prop.TypedBufferLayoutValid,
            .BaseAlignment = prop.TypedBaseAlignment,
            .ByteOffset = prop.TypedByteOffset,
            .NonWritable = !prop.Written && !prop.Atomic,
            .Coherent = prop.Volatile,
        });
    }

    plan.Optimizer = RhiSpirvOptimizerConfig{
        .Level = 2,
        .Preset = stage.ProtectQuadOperations ? "raster-quad" : "compute",
        .ProtectQuadOperations = stage.ProtectQuadOperations,
        .EnableFastMath = false,
    };
    return plan;
}

}  // namespace luciora::compiler
