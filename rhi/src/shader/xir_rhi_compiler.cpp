#include <luciora/shader/xir_rhi_compiler.h>
#include <luciora/shader/builtin_output_shaders.h>
#include <luciora/shader/builtin_terrain_shaders.h>
#include <luciora/shader/dsl_rhi_intrinsics.h>
#include <luciora/shader/modern_pipeline_shaders.h>
#include <luciora/shader/rhi_shader_abi.h>
#include <luciora/shader/xir_dxil_emitter.h>
#include <luciora/shader/xir_spirv_emitter.h>
#include <luisa/xir/argument.h>
#include <luisa/xir/basic_block.h>
#include <luisa/xir/function.h>
#include <luisa/xir/instructions/alloca.h>
#include <luisa/xir/instructions/call.h>
#include <luisa/xir/instructions/gep.h>
#include <luisa/xir/instructions/thread_group.h>
#include <luisa/xir/passes/dead_arg_elim.h>
#include <luisa/xir/passes/destructure_cfg.h>
#include <luisa/xir/passes/early_return_elimination.h>
#include <luisa/xir/passes/fix_self_referential.h>
#include <luisa/xir/passes/hoist_constant_array.h>
#include <luisa/xir/passes/inline.h>
#include <luisa/xir/passes/lower_ray_query_to_loop.h>
#include <luisa/xir/passes/mem2reg.h>
#include <luisa/xir/passes/pass_pipeline.h>
#include <luisa/xir/passes/promote_ref_arg.h>
#include <luisa/xir/passes/reconstruct_ray_query_loop.h>
#include <luisa/xir/passes/reg2mem.h>
#include <luisa/xir/passes/restructure_cfg.h>
#include <luisa/xir/passes/scalarizer.h>
#include <luisa/xir/passes/simplify_cfg.h>
#include <luisa/xir/passes/sroa.h>
#include <luisa/xir/passes/unused_callable_removal.h>
#include <luisa/xir/special_register.h>
#include <luisa/xir/translators/ast2xir.h>
#include <luisa/xir/verifier.h>
#include <luisa_codegen/dxil/dxil_codegen/type.h>
#include <luisa_codegen/spirv/spirv_codegen/call_graph_validation.h>
#include <luisa_codegen/spirv/spirv_codegen/pointer_legalization.h>
#include <luisa_codegen/spirv/spirv_codegen/utils.h>
#include <luisa_codegen/xir/raster_stage.h>
#include <luisa_codegen/xir/read_only_projection.h>
#include <array>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace luciora::compiler {
namespace {
namespace xir = lc::xir;

constexpr size_t kMaxLegalizationRounds = 64u;

const xir::FunctionDefinition* ConstDef(const xir::Function* fn) noexcept {
    return fn ? const_cast<xir::Function*>(fn)->definition() : nullptr;
}

void VerifyModule(const xir::Module* m, std::string_view phase) {
    if (!m) throw std::runtime_error(std::string{"Null XIR module at "} + std::string{phase});
    const auto report = xir::xir_verify_module(m);
    if (!report.succeeded()) {
        std::string msg = "XIR verification failed at " + std::string{phase};
        if (!report.errors.empty()) {
            const auto& e = report.errors.front().message;
            msg += ": " + std::string(e.data(), e.size());
        }
        throw std::runtime_error(msg);
    }
}

bool IsRhiExternalName(std::string_view name) {
    return name.starts_with("luciora_sample2d") ||
           name.starts_with("luciora_samplecube") ||
           name.starts_with("luciora_load_texel") ||
           name.starts_with("luciora_load_subpass");
}

bool IsImplicitSampleExternalName(std::string_view name) {
    return (name.starts_with("luciora_sample2d") &&
            !name.starts_with("luciora_sample2d_level") &&
            !name.starts_with("luciora_sample2d_grad")) ||
           (name.starts_with("luciora_samplecube") &&
            !name.starts_with("luciora_samplecube_level"));
}

void CollectReachablePostOrder(const xir::FunctionDefinition* entry,
                               std::set<const xir::Function*>& visited,
                               std::vector<const xir::FunctionDefinition*>& postOrder) {
    if (!entry) return;
    struct Frame {
        const xir::FunctionDefinition* def{};
        std::vector<const xir::CallableFunction*> callees;
        size_t next{};
    };
    auto gather = [](const xir::FunctionDefinition* def) {
        std::vector<const xir::CallableFunction*> out;
        def->traverse_instructions([&](const xir::Instruction* inst) {
            if (inst->derived_instruction_tag() != xir::DerivedInstructionTag::CALL) return;
            const auto* callee = static_cast<const xir::CallInst*>(inst)->callee();
            if (callee && callee->derived_function_tag() == xir::DerivedFunctionTag::CALLABLE) {
                out.push_back(static_cast<const xir::CallableFunction*>(callee));
            }
        });
        return out;
    };
    std::vector<Frame> stack;
    visited.insert(entry);
    stack.push_back({entry, gather(entry), 0u});
    while (!stack.empty()) {
        auto& frame = stack.back();
        if (frame.next < frame.callees.size()) {
            const auto* callee = frame.callees[frame.next++];
            if (visited.insert(callee).second) {
                stack.push_back({callee, gather(callee), 0u});
            }
            continue;
        }
        const auto* current = frame.def;
        stack.pop_back();
        postOrder.push_back(current);
    }
}

const xir::FunctionDefinition* FindEntryDef(xir::Module* m, RhiStageKind kind) {
    const auto wanted = kind == RhiStageKind::Compute ? xir::DerivedFunctionTag::KERNEL : xir::DerivedFunctionTag::RASTER_STAGE;
    for (auto* f : m->function_list()) {
        if (f->derived_function_tag() == wanted) return static_cast<const xir::FunctionDefinition*>(f);
    }
    return nullptr;
}

void RejectRecursiveCalls(xir::Module* m, RhiStageKind kind) {
    const auto* entry = FindEntryDef(m, kind);
    if (!entry) return;
    struct Frame {
        const xir::FunctionDefinition* def{};
        std::vector<const xir::CallableFunction*> callees;
        size_t next{};
    };
    auto gather = [](const xir::FunctionDefinition* def) {
        std::vector<const xir::CallableFunction*> out;
        def->traverse_instructions([&](const xir::Instruction* inst) {
            if (inst->derived_instruction_tag() != xir::DerivedInstructionTag::CALL) return;
            const auto* callee = static_cast<const xir::CallInst*>(inst)->callee();
            if (callee && callee->derived_function_tag() == xir::DerivedFunctionTag::CALLABLE && ConstDef(callee)) {
                out.push_back(static_cast<const xir::CallableFunction*>(callee));
            }
        });
        return out;
    };
    std::set<const xir::Function*> onStack;
    std::set<const xir::Function*> visited;
    std::vector<Frame> stack;
    visited.insert(entry);
    onStack.insert(entry);
    stack.push_back({entry, gather(entry), 0u});
    while (!stack.empty()) {
        auto& frame = stack.back();
        if (frame.next < frame.callees.size()) {
            const auto* callee = frame.callees[frame.next++];
            if (onStack.contains(callee)) {
                throw std::runtime_error("Recursive callable cycle is unsupported by DXIL and SPIR-V codegen");
            }
            if (visited.insert(callee).second) {
                onStack.insert(callee);
                stack.push_back({callee, gather(callee), 0u});
            }
            continue;
        }
        onStack.erase(frame.def);
        stack.pop_back();
    }
}

bool HasExternalImplicitSample(xir::Module* m, RhiStageKind kind) {
    std::set<const xir::Function*> visited;
    std::vector<const xir::FunctionDefinition*> defs;
    CollectReachablePostOrder(FindEntryDef(m, kind), visited, defs);
    for (const auto* def : defs) {
        bool found = false;
        def->traverse_instructions([&](const xir::Instruction* inst) {
            if (found || inst->derived_instruction_tag() != xir::DerivedInstructionTag::CALL) return;
            const auto* callee = static_cast<const xir::CallInst*>(inst)->callee();
            if (!callee || callee->derived_function_tag() != xir::DerivedFunctionTag::EXTERNAL) return;
            const auto sv = callee->name().value_or("");
            if (IsImplicitSampleExternalName(std::string_view{sv.data(), sv.size()})) found = true;
        });
        if (found) return true;
    }
    return false;
}

const xir::Value* RootLValue(const xir::Value* v) noexcept {
    while (v && v->isa<xir::GEPInst>()) {
        v = static_cast<const xir::GEPInst*>(v)->base();
    }
    return v;
}

bool CalleeHasDisallowedDxilBody(const xir::FunctionDefinition* def, const xir::CallableFunction* discardHelper) {
    bool disallowed = false;
    def->traverse_instructions([&](const xir::Instruction* inst) {
        if (disallowed) return;
        for (size_t i = 0; i < inst->operand_count(); ++i) {
            const auto* op = inst->operand(i);
            if (op && op->derived_value_tag() == xir::DerivedValueTag::SPECIAL_REGISTER) {
                disallowed = true;
                return;
            }
        }
        switch (inst->derived_instruction_tag()) {
            case xir::DerivedInstructionTag::ALLOCA:
                if (static_cast<const xir::AllocaInst*>(inst)->is_shared()) disallowed = true;
                break;
            case xir::DerivedInstructionTag::PRINT:
            case xir::DerivedInstructionTag::ASSERT:
            case xir::DerivedInstructionTag::RASTER_DISCARD:
            case xir::DerivedInstructionTag::RAY_QUERY_OBJECT_READ:
            case xir::DerivedInstructionTag::RAY_QUERY_OBJECT_WRITE:
                disallowed = true;
                break;
            case xir::DerivedInstructionTag::THREAD_GROUP:
                if (::lc::raster::depth_mode(static_cast<const xir::ThreadGroupInst*>(inst)->op()) != ::lc::raster::Depth::none) {
                    disallowed = true;
                }
                break;
            case xir::DerivedInstructionTag::CALL: {
                const auto* callee = static_cast<const xir::CallInst*>(inst)->callee();
                if (callee && callee == discardHelper) {
                    disallowed = true;
                    break;
                }
                if (callee && callee->derived_function_tag() == xir::DerivedFunctionTag::EXTERNAL) {
                    const auto sv = callee->name().value_or("");
                    if (IsRhiExternalName(std::string_view{sv.data(), sv.size()})) disallowed = true;
                }
                break;
            }
            default: break;
        }
    });
    return disallowed;
}

bool DxilCallMustInline(const xir::CallInst* call, const xir::CallableFunction* discardHelper) {
    const auto* callee = call->callee();
    if (!callee || callee->derived_function_tag() == xir::DerivedFunctionTag::EXTERNAL) return false;
    if (callee->derived_function_tag() != xir::DerivedFunctionTag::CALLABLE) {
        throw std::runtime_error("Call targets non-callable function");
    }
    const auto* def = ConstDef(callee);
    if (!def || !def->body_block()) {
        throw std::runtime_error("Callable definition has no body block");
    }
    std::vector<const xir::Argument*> formals;
    for (const auto* f : callee->arguments()) formals.push_back(f);
    if (formals.size() != call->argument_count()) {
        throw std::runtime_error("Call argument count mismatch");
    }
    for (size_t i = 0; i < formals.size(); ++i) {
        const auto* formal = formals[i];
        const auto* actual = call->argument(i);
        const auto* type = formal->type();
        if (!actual || !type) return true;
        switch (formal->derived_argument_tag()) {
            case xir::DerivedArgumentTag::RESOURCE:
                return true;
            case xir::DerivedArgumentTag::REFERENCE: {
                if (type->is_custom()) return true;
                const auto* root = RootLValue(actual);
                const bool isLocal = root && root->isa<xir::AllocaInst>() && static_cast<const xir::AllocaInst*>(root)->is_local();
                const bool isIncoming = root && root->isa<xir::ReferenceArgument>() &&
                                        static_cast<const xir::ReferenceArgument*>(root)->parent_function() == call->parent_function();
                if (!isLocal && !isIncoming) return true;
                if (actual != root) return true;
                break;
            }
            case xir::DerivedArgumentTag::VALUE:
                if (!::lc::dxil::is_dxil_value_type(type)) return true;
                if (type->is_vector() || type->is_matrix() || type->is_array() ||
                    type->is_cooperative_vector() || type->is_structure()) {
                    return true;
                }
                break;
        }
    }
    if (const auto* ret = callee->type()) {
        if (!::lc::dxil::is_dxil_value_type(ret)) return true;
        if (ret->is_vector() || ret->is_matrix() || ret->is_array() ||
            ret->is_cooperative_vector() || ret->is_structure()) {
            return true;
        }
    }
    return CalleeHasDisallowedDxilBody(def, discardHelper);
}

void LegalizeDxilCallables(xir::Module* m, RhiStageKind kind, const xir::CallableFunction* discardHelper) {
    const xir::InlineOptions inlineOpts{
        .consume_call_site_diagnostic_metadata = true,
        .override_noinline = true,
    };
    for (size_t round = 0; round < kMaxLegalizationRounds; ++round) {
        std::set<const xir::Function*> visited;
        std::vector<const xir::FunctionDefinition*> defs;
        CollectReachablePostOrder(FindEntryDef(m, kind), visited, defs);
        luisa::vector<xir::CallInst*> sites;
        for (const auto* def : defs) {
            def->traverse_instructions([&](const xir::Instruction* inst) {
                if (inst->derived_instruction_tag() != xir::DerivedInstructionTag::CALL) return;
                auto* call = const_cast<xir::CallInst*>(static_cast<const xir::CallInst*>(inst));
                if (call->callee() == discardHelper) return;
                if (DxilCallMustInline(call, discardHelper)) sites.emplace_back(call);
            });
        }
        if (sites.empty()) return;
        const auto info = xir::inline_call_sites_pass_run_on_module(m, luisa::span{sites}, inlineOpts);
        if (info.rejected_malformed_call_count != 0u || info.inlined_call_count == 0u) {
            throw std::runtime_error("DXIL callable legalization failed to inline required call sites");
        }
        VerifyModule(m, "DXIL callable legalization");
    }
    throw std::runtime_error("DXIL callable legalization did not converge");
}

bool CallHasNonDirectReference(const xir::CallInst* call) {
    const auto* callee = call->callee();
    if (!callee || callee->derived_function_tag() != xir::DerivedFunctionTag::CALLABLE) return false;
    std::vector<const xir::Argument*> formals;
    for (const auto* f : callee->arguments()) formals.push_back(f);
    if (formals.size() != call->argument_count()) return true;
    for (size_t i = 0; i < formals.size(); ++i) {
        const auto* formal = formals[i];
        const auto* actual = call->argument(i);
        if (!formal || !actual || formal->derived_argument_tag() != xir::DerivedArgumentTag::REFERENCE) continue;
        if (formal->type() && formal->type()->is_custom()) return true;
        const auto* root = RootLValue(actual);
        const bool isLocal = root && root->isa<xir::AllocaInst>() && static_cast<const xir::AllocaInst*>(root)->is_local();
        const bool isIncoming = root && root->isa<xir::ReferenceArgument>() &&
                                static_cast<const xir::ReferenceArgument*>(root)->parent_function() == call->parent_function();
        if ((!isLocal && !isIncoming) || actual != root) return true;
    }
    return false;
}

::lc::raster::FragmentQuads IsolateConditionalFragmentDiscards(xir::Module* m, RhiStageKind kind) {
    ::lc::raster::FragmentQuads result{};
    result.protect = true;
    std::set<const xir::Function*> visited;
    std::vector<const xir::FunctionDefinition*> defs;
    CollectReachablePostOrder(FindEntryDef(m, kind), visited, defs);
    struct Exit {
        xir::BasicBlock* target{};
        xir::DerivedInstructionTag kind{};
        size_t distance{};
    };
    std::map<xir::BasicBlock*, Exit> exits;
    std::vector<xir::BasicBlock*> callableExits;
    auto collect = [&](xir::Instruction* inst, xir::BasicBlock* loopBody = nullptr) {
        auto* merge = inst->control_flow_merge()->merge_block();
        const bool live = merge && !merge->use_list().empty();
        if (loopBody && !live) return;
        auto* target = live ? merge : nullptr;
        auto exitKind = loopBody ? xir::DerivedInstructionTag::BREAK : xir::DerivedInstructionTag::BRANCH;
        struct Arm {
            xir::BasicBlock* block{};
            size_t depth{};
        };
        std::set<xir::BasicBlock*> seen;
        std::vector<Arm> pending;
        std::vector<Arm> discards;
        auto descend = [&](xir::BasicBlock* block, size_t depth) {
            block->traverse_successors(true, [&](xir::BasicBlock* child) {
                pending.push_back({child, depth});
            });
        };
        if (loopBody) pending.push_back({loopBody, 0u});
        else descend(inst->parent_block(), 0u);
        while (!pending.empty()) {
            const auto [block, depth] = pending.back();
            pending.pop_back();
            if (!block || block == merge || !block->is_terminated() || !seen.insert(block).second) continue;
            auto* term = block->terminator();
            if (term->isa<xir::RasterDiscardInst>()) {
                discards.push_back({block, depth});
            } else if (term->isa<xir::IfInst>() || term->isa<xir::SwitchInst>() ||
                       term->isa<xir::LoopInst>() || term->isa<xir::SimpleLoopInst>()) {
                auto* next = term->control_flow_merge()->merge_block();
                if (next && !next->use_list().empty()) {
                    pending.push_back({next, depth});
                } else if (term->isa<xir::IfInst>() || term->isa<xir::SwitchInst>()) {
                    descend(block, depth + 1u);
                }
            } else if (term->isa<xir::BreakInst>()) {
                if (!live) {
                    target = static_cast<xir::BreakInst*>(term)->target_block();
                    exitKind = xir::DerivedInstructionTag::BREAK;
                }
            } else if (term->isa<xir::ContinueInst>()) {
                if (!target) {
                    target = static_cast<xir::ContinueInst*>(term)->target_block();
                    exitKind = xir::DerivedInstructionTag::CONTINUE;
                }
            } else if (term->isa<xir::BranchInst>()) {
                pending.push_back({static_cast<xir::BranchInst*>(term)->target_block(), depth});
            }
        }
        if (!target) return;
        for (const auto [arm, depth] : discards) {
            auto [it, inserted] = exits.emplace(arm, Exit{target, exitKind, depth});
            if (!inserted && depth < it->second.distance) it->second = {target, exitKind, depth};
        }
    };
    for (const auto* def : defs) {
        const_cast<xir::FunctionDefinition*>(def)->traverse_instructions([&](xir::Instruction* inst) {
            if (inst->isa<xir::RasterDiscardInst>() && def->isa<xir::CallableFunction>()) {
                callableExits.push_back(inst->parent_block());
            } else if (inst->isa<xir::IfInst>() || inst->isa<xir::SwitchInst>()) {
                collect(inst);
            } else if (inst->isa<xir::LoopInst>()) {
                collect(inst, static_cast<xir::LoopInst*>(inst)->body_block());
            } else if (inst->isa<xir::SimpleLoopInst>()) {
                collect(inst, static_cast<xir::SimpleLoopInst*>(inst)->body_block());
            }
        });
    }
    for (auto* arm : callableExits) {
        if (exits.contains(arm)) continue;
        if (arm->terminator()->parent_function()->type()) {
            result.invalid_discard = true;
            return result;
        }
        exits.emplace(arm, Exit{nullptr, xir::DerivedInstructionTag::RETURN, 0u});
    }
    if (!exits.empty()) {
        auto* discard = result.discard = m->create_callable(nullptr);
        static_cast<void>(discard->create_metadata<xir::NoInlineMD>());
        xir::XIRBuilder builder;
        builder.set_insertion_point(discard->create_body_block());
        builder.raster_discard();
        for (const auto& [arm, exit] : exits) {
            static_cast<void>(arm->terminator()->remove_self());
            builder.set_insertion_point(arm);
            builder.call(nullptr, discard, {});
            if (exit.kind == xir::DerivedInstructionTag::RETURN) builder.return_void();
            else if (exit.kind == xir::DerivedInstructionTag::BREAK) builder.break_(exit.target);
            else if (exit.kind == xir::DerivedInstructionTag::CONTINUE) builder.continue_(exit.target);
            else builder.br(exit.target);
        }
    }
    return result;
}

void InlineSpirvRhiAndDiscardCallables(xir::Module* m, RhiStageKind kind, const xir::CallableFunction* discardHelper) {
    const xir::InlineOptions inlineOpts{
        .consume_call_site_diagnostic_metadata = true,
        .override_noinline = true,
        .preserve_invocation_convergence = true,
    };
    for (size_t round = 0; round < kMaxLegalizationRounds; ++round) {
        std::set<const xir::Function*> visited;
        std::vector<const xir::FunctionDefinition*> defs;
        CollectReachablePostOrder(FindEntryDef(m, kind), visited, defs);
        std::set<const xir::Function*> mustInline;
        for (const auto* def : defs) {
            if (def->derived_function_tag() != xir::DerivedFunctionTag::CALLABLE || def == discardHelper) continue;
            bool need = false;
            for (const auto* arg : def->arguments()) {
                if (arg->is_resource()) {
                    need = true;
                    break;
                }
            }
            if (!need) {
                def->traverse_instructions([&](const xir::Instruction* inst) {
                    if (need) return;
                    if (inst->derived_instruction_tag() == xir::DerivedInstructionTag::RASTER_DISCARD) {
                        need = true;
                        return;
                    }
                    if (inst->derived_instruction_tag() == xir::DerivedInstructionTag::THREAD_GROUP &&
                        ::lc::raster::depth_mode(static_cast<const xir::ThreadGroupInst*>(inst)->op()) != ::lc::raster::Depth::none) {
                        need = true;
                        return;
                    }
                    if (inst->derived_instruction_tag() == xir::DerivedInstructionTag::CALL) {
                        const auto* callee = static_cast<const xir::CallInst*>(inst)->callee();
                        if (!callee) return;
                        if (mustInline.contains(callee) || (discardHelper && callee == discardHelper)) {
                            need = true;
                            return;
                        }
                        if (callee->derived_function_tag() == xir::DerivedFunctionTag::EXTERNAL) {
                            const auto sv = callee->name().value_or("");
                            if (IsRhiExternalName(std::string_view{sv.data(), sv.size()})) need = true;
                        }
                    }
                });
            }
            if (need) mustInline.insert(def);
        }
        luisa::vector<xir::CallInst*> sites;
        for (const auto* def : defs) {
            def->traverse_instructions([&](const xir::Instruction* inst) {
                if (inst->derived_instruction_tag() != xir::DerivedInstructionTag::CALL) return;
                auto* call = const_cast<xir::CallInst*>(static_cast<const xir::CallInst*>(inst));
                if (call->callee() != discardHelper &&
                    (mustInline.contains(call->callee()) || CallHasNonDirectReference(call))) {
                    sites.emplace_back(call);
                }
            });
        }
        if (sites.empty()) return;
        const auto info = xir::inline_call_sites_pass_run_on_module(m, luisa::span{sites}, inlineOpts);
        if (info.rejected_malformed_call_count != 0u || info.inlined_call_count == 0u) {
            throw std::runtime_error("SPIR-V RHI resource/discard/reference callable legalization failed");
        }
        VerifyModule(m, "SPIR-V RHI callable legalization");
    }
    throw std::runtime_error("SPIR-V RHI callable legalization did not converge");
}

struct NormalizedModule {
    luisa::unique_ptr<xir::Module> Module;
    RhiStageKind Kind{};
    bool PreciseMath{true};
};

NormalizedModule NormalizeStageModule(RhiStageKind kind, bool d3d, bool preciseMath, const lc::Function& fn) {
    // 1. Frontend projection and pre-lowering.
    xir::AST2XIRConfig cfg{};
    if (kind != RhiStageKind::Compute) {
        cfg.raster_stage = kind == RhiStageKind::Pixel ? xir::RasterStage::FRAGMENT : xir::RasterStage::VERTEX;
    }
    auto module = xir::ast_to_xir_translate(fn, cfg);
    auto* m = module.get();
    VerifyModule(m, "initial AST->XIR");

    if (kind != RhiStageKind::Compute) {
        for (auto* f : m->function_list()) {
            if (f->isa<xir::RasterStageFunction>()) {
                ::lc::xir_codegen::promote_read_only_arguments(*f->definition());
            }
        }
    }

    const bool extImplicitSample = kind == RhiStageKind::Pixel && HasExternalImplicitSample(m, kind);
    auto quads = kind == RhiStageKind::Pixel ? ::lc::raster::prepare_fragment_quads(*m) : ::lc::raster::FragmentQuads{};
    if (!quads.invalid_discard && extImplicitSample && !quads.protect) {
        quads = IsolateConditionalFragmentDiscards(m, kind);
    }
    if (quads.invalid_discard) {
        throw std::runtime_error("Fragment discard has no continuation in a non-void callable requiring quad operations");
    }
    const bool protectQuads = quads.protect || extImplicitSample;

    xir::OptimizationPipelineOptions options{};
    options.enable_fast_math = false;
    options.preserve_convergence = !d3d || protectQuads;
    if (protectQuads) {
        options.enable_speculative_execution = false;
        options.enable_if_conversion = false;
        options.enable_jump_threading = false;
        options.enable_loop_unswitch = false;
        options.enable_loop_sink = false;
        options.enable_loop_predication = false;
        options.enable_gvn_hoist = false;
    }

    if (!xir::reconstruct_ray_query_loop_pass_run_on_module(m).succeeded()) {
        throw std::runtime_error("ray_query loop reconstruction failed");
    }
    if (!xir::lower_ray_query_to_loop_pass_run_on_module(m).succeeded()) {
        throw std::runtime_error("ray_query loop lowering failed");
    }

    // 2. Structured middle-end optimization.
    if (!xir::create_basic_optimization_pipeline(options).run(m).succeeded()) {
        throw std::runtime_error("Basic XIR optimization pipeline failed to converge");
    }
    (void)xir::promote_ref_arg_pass_run_on_module(m);
    for (auto* f : m->function_list()) {
        if (f->derived_function_tag() != xir::DerivedFunctionTag::CALLABLE) continue;
        auto* callable = static_cast<xir::CallableFunction*>(f);
        bool hasPtrOrResource = false;
        for (const auto* arg : callable->arguments()) {
            if (arg && (arg->is_resource() || arg->is_reference())) {
                hasPtrOrResource = true;
                break;
            }
        }
        if (hasPtrOrResource) {
            (void)xir::early_return_elimination_pass_run_on_function(callable);
        }
    }
    const auto destructure = xir::destructure_cfg_pass_run_on_module(m);
    if (!destructure.succeeded()) {
        throw std::runtime_error("XIR destructure_cfg failed");
    }
    VerifyModule(m, "post-destructure");

    // 3. Callable legalization (dual-backend upstream policy).
    RejectRecursiveCalls(m, kind);
    if (d3d) {
        LegalizeDxilCallables(m, kind, quads.discard);
    } else {
        const auto ptrLegal = ::lc::spirv::legalize_spirv_pointer_arguments(m, kind != RhiStageKind::Compute);
        if (!ptrLegal.succeeded()) {
            const auto& d = ptrLegal.diagnostic;
            throw std::runtime_error("SPIR-V pointer legalization failed: " + std::string(d.data(), d.size()));
        }
        InlineSpirvRhiAndDiscardCallables(m, kind, quads.discard);
        (void)xir::inline_pass_run_on_module(m, xir::InlineOptions{.preserve_invocation_convergence = true});
    }

    // 4. SSA deep optimization.
    (void)xir::mem2reg_pass_run_on_module(m);
    (void)xir::unused_callable_removal_pass_run_on_module(m);
    if (!xir::create_post_inline_cleanup_pipeline(options).run(m).succeeded()) {
        throw std::runtime_error("Post-inline cleanup XIR pipeline failed to converge");
    }
    (void)xir::dead_arg_elim_pass_run_on_module(m);
    (void)xir::mem2reg_pass_run_on_module(m);
    (void)xir::hoist_constant_array_pass_run_on_module(m);
    if (!xir::create_ssa_optimization_pipeline(options).run(m).succeeded()) {
        throw std::runtime_error("SSA XIR optimization pipeline failed to converge");
    }
    (void)xir::dead_arg_elim_pass_run_on_module(m);
    (void)xir::unused_callable_removal_pass_run_on_module(m);
    (void)xir::simplify_cfg_pass_run_on_module(m);
    VerifyModule(m, "post-ssa-opt");

    // 5. Backend handoff legalization.
    if (d3d) {
        (void)xir::scalarizer_pass_run_on_module(m);
        (void)xir::sroa_pass_run_on_module(m, xir::SROAOptions{.decompose_vectors = true});
        (void)xir::mem2reg_pass_run_on_module(m);
        (void)xir::simplify_cfg_pass_run_on_module(m);
        if (!xir::fix_self_referential_pass_run_on_module(m).succeeded()) {
            throw std::runtime_error("DXIL fix_self_referential failed");
        }
        VerifyModule(m, "DXIL handoff");
    } else {
        (void)xir::reg2mem_pass_run_on_module(m);
        const auto restructure = xir::restructure_cfg_pass_run_on_module(
            m, nullptr,
            xir::RestructureCFGOptions{.mutation_mode = xir::RestructureCFGMutationMode::IN_PLACE_DISCARDABLE});
        if (!restructure.succeeded()) {
            throw std::runtime_error("SPIR-V restructure_cfg failed");
        }
        if (!luisa::compute::spirv::create_spirv_codegen_post_restructure_pipeline().run(m).succeeded()) {
            throw std::runtime_error("SPIR-V post-restructure pipeline failed to converge");
        }
        if (!xir::fix_self_referential_pass_run_on_module(m).succeeded()) {
            throw std::runtime_error("SPIR-V fix_self_referential failed");
        }
        const auto cg = ::lc::spirv::validate_spirv_reachable_call_graph(m);
        if (!cg.succeeded()) {
            std::string msg = "SPIR-V reachable call graph validation failed";
            if (!cg.diagnostics.empty()) {
                const auto& d = cg.diagnostics.front().message;
                msg += ": " + std::string(d.data(), d.size());
            }
            throw std::runtime_error(msg);
        }
        VerifyModule(m, "SPIR-V handoff");
    }
    return NormalizedModule{.Module = std::move(module), .Kind = kind, .PreciseMath = preciseMath};
}

Stage EmitNormalizedStage(const RhiStageAbiPlan& plan, xir::Module& module, bool d3d) {
    if (d3d) return EmitDxil(plan, module);
    Stage result;
    result.Spirv = EmitSpirv(plan, module);
    result.Interface = plan.BuildReflection();
    return result;
}

}  // namespace

void RegisterPipelineShaders(std::vector<Builtin>& programs, bool d3d, std::span<const BuiltinRegistrar> registrars) {
    for (auto registrar : registrars) registrar(programs, d3d);
}

std::vector<Builtin> CompileBuiltins(bool d3d) {
    std::vector<Builtin> programs;
    constexpr std::array<BuiltinRegistrar, 3> kRegistrars{
        &AddOutputShaders,
        &AddTerrainShaders,
        &AddModernPipelineShaders,
    };
    RegisterPipelineShaders(programs, d3d, kRegistrars);
    return programs;
}

Stage CompileComputeStage(const RhiStageOptions& options, bool d3d, const lc::Function& kernel) {
    auto normalized = NormalizeStageModule(RhiStageKind::Compute, d3d, options.PreciseMath, kernel);
    const auto computePlan = PlanRhiComputeAbi(d3d, options.PreciseMath, options.ReservedBindings, kernel, *normalized.Module);
    return EmitNormalizedStage(computePlan.Compute, *normalized.Module, d3d);
}

Stage CompileRasterStage(const RhiStageOptions& options, bool pixel, bool d3d, const lc::Function& stage) {
    const auto kind = pixel ? RhiStageKind::Pixel : RhiStageKind::Vertex;
    auto normalized = NormalizeStageModule(kind, d3d, options.PreciseMath, stage);
    const auto plan = PlanRhiStageAbi(kind, d3d, options.PreciseMath, options.ReservedBindings, stage, *normalized.Module);
    return EmitNormalizedStage(plan, *normalized.Module, d3d);
}

RhiRasterProgram CompileRasterStagePair(
    bool d3d,
    const RhiStageOptions& vsOptions,
    const lc::Function& vsStage,
    const RhiStageOptions& psOptions,
    const lc::Function& psStage) {
    auto vsNorm = NormalizeStageModule(RhiStageKind::Vertex, d3d, vsOptions.PreciseMath, vsStage);
    auto psNorm = NormalizeStageModule(RhiStageKind::Pixel, d3d, psOptions.PreciseMath, psStage);
    const auto rasterPlan = PlanRhiRasterAbi(
        d3d, vsOptions.PreciseMath, psOptions.PreciseMath,
        vsOptions.ReservedBindings, psOptions.ReservedBindings,
        vsStage, *vsNorm.Module,
        psStage, *psNorm.Module);
    return RhiRasterProgram{
        .Vertex = EmitNormalizedStage(rasterPlan.Vertex, *vsNorm.Module, d3d),
        .Pixel = EmitNormalizedStage(rasterPlan.Pixel, *psNorm.Module, d3d),
    };
}

}  // namespace luciora::compiler
