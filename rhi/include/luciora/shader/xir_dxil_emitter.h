#pragma once
#include <luciora/shader/dsl_rhi_intrinsics.h>
#include <luisa/xir/module.h>
namespace luciora::compiler {
Stage EmitDxil(const ResolvedStage& desc, lc::xir::Module& module);
}  // namespace luciora::compiler
