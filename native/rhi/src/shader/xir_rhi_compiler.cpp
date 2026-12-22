#include <luciora/shader/xir_rhi_compiler.h>
#include <luciora/shader/builtin_terrain_shaders.h>
#include <luciora/shader/builtin_output_shaders.h>
#include <luciora/shader/world_cull.h>
#include <luciora/shader/xir_spirv_emitter.h>
#include <luciora/shader/xir_dxil_emitter.h>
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
#include <stdexcept>

namespace luciora::compiler {
std::vector<Builtin> CompileBuiltins(bool d3d) {
    std::vector<Builtin> programs;
    AddOutputShaders(programs, d3d);
    AddTerrainShaders(programs, d3d);
    programs.push_back({"luciora:world_cull", "luciora:cull", CompileWorldCull(d3d), {}});
    return programs;
}
Stage CompileStage(const RasterStage& stage, bool d3d, const std::function<void(const Intrinsics&)>& shader) {
    namespace xir = lc::xir;
    for (auto& binding : stage.Resources) {
        if (!ViewType(binding) || !binding.Count || binding.Set >= 4 ||
            (binding.Writable && binding.Kind != Resource::Raw) ||
            (binding.Attachment && (!stage.Pixel || d3d || binding.Kind != Resource::Texture)))
            throw std::invalid_argument("Invalid resource for raster stage");
    }
    lc::Kernel1D<> kernel = [&]() { shader(Intrinsics{}); };
    auto module = xir::ast_to_xir_translate(kernel.function()->function(), {});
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
    if (d3d) return EmitDxil(stage, *m);
    (void)xir::reg2mem_pass_run_on_module(m);
    (void)xir::restructure_cfg_pass_run_on_module(m);
    (void)xir::mem2reg_pass_run_on_module(m);
    verify();
    Stage result;
    result.Spirv = EmitSpirv(stage, *m);
    result.Interface = Module::Create(result.Spirv).Interface;
    return result;
}
}  // namespace luciora::compiler
