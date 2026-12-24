#include <luciora/shader/xir_rhi_compiler.h>
#include <luciora/shader/builtin_output_shaders.h>
#include <luciora/shader/builtin_terrain_shaders.h>
#include <luciora/shader/modern_pipeline_shaders.h>
#include <luciora/shader/dsl_rhi_intrinsics.h>
#include <luciora/shader/xir_dxil_emitter.h>
#include <luciora/shader/xir_spirv_emitter.h>
#include <luisa/xir/passes/destructure_cfg.h>
#include <luisa/xir/passes/inline.h>
#include <luisa/xir/passes/mem2reg.h>
#include <luisa/xir/passes/pass_pipeline.h>
#include <luisa/xir/passes/reg2mem.h>
#include <luisa/xir/passes/restructure_cfg.h>
#include <luisa/xir/passes/simplify_cfg.h>
#include <luisa/xir/passes/unused_callable_removal.h>
#include <luisa/xir/translators/ast2xir.h>
#include <luisa/xir/verifier.h>
#include <array>
#include <stdexcept>

namespace luciora::compiler {
namespace {
Stage CompileModule(const NativeStageSpec& spec, bool d3d, const lc::Function& fn) {
    namespace xir = lc::xir;
    xir::AST2XIRConfig cfg{};
    if (!spec.Compute) {
        cfg.raster_stage = spec.Pixel ? xir::RasterStage::FRAGMENT : xir::RasterStage::VERTEX;
    }
    auto module = xir::ast_to_xir_translate(fn, cfg);
    auto* m = module.get();
    auto verify = [&]() {
        if (!m || !xir::xir_verify_module(m).succeeded()) throw std::runtime_error("XIR verification failed");
    };
    verify();
    xir::OptimizationPipelineOptions options{};
    options.enable_fast_math = false;
    (void)xir::create_basic_optimization_pipeline(options).run(m);
    (void)xir::destructure_cfg_pass_run_on_module(m);
    (void)xir::inline_all_pass_run_on_module(m, xir::InlineOptions{.preserve_invocation_convergence = true});
    (void)xir::mem2reg_pass_run_on_module(m);
    (void)xir::create_ssa_optimization_pipeline(options).run(m);
    (void)xir::unused_callable_removal_pass_run_on_module(m);
    (void)xir::simplify_cfg_pass_run_on_module(m);
    verify();

    xir::FunctionDefinition* entry = nullptr;
    const auto wanted = spec.Compute ? xir::DerivedFunctionTag::KERNEL : xir::DerivedFunctionTag::RASTER_STAGE;
    for (auto* f : m->function_list()) {
        if (f->derived_function_tag() == wanted) {
            entry = static_cast<xir::FunctionDefinition*>(f);
            break;
        }
    }
    if (!entry) throw std::runtime_error("Translated XIR module missing expected entry function");
    const auto resolved = ResolveStageInterface(spec, *entry, d3d);
    if (d3d) return EmitDxil(resolved, *m);
    (void)xir::reg2mem_pass_run_on_module(m);
    (void)xir::restructure_cfg_pass_run_on_module(m);
    (void)xir::mem2reg_pass_run_on_module(m);
    verify();
    Stage result;
    result.Spirv = EmitSpirv(resolved, *m);
    result.Interface = Module::Create(result.Spirv).Interface;
    result.Interface.BlockSize = resolved.BlockSize;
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

Stage CompileComputeStage(const NativeStageSpec& spec, bool d3d, const lc::Function& kernel) {
    NativeStageSpec copy = spec;
    copy.Compute = true;
    copy.Pixel = false;
    copy.HasStageInput = false;
    return CompileModule(copy, d3d, kernel);
}

Stage CompileRasterStage(const NativeStageSpec& spec, bool d3d, const lc::Function& stage) {
    NativeStageSpec copy = spec;
    copy.Compute = false;
    return CompileModule(copy, d3d, stage);
}

}  // namespace luciora::compiler
