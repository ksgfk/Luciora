#pragma once
#include <luciora/shader/rhi_shader_abi.h>
#include <luisa/xir/module.h>
namespace luciora::compiler {
Stage EmitDxil(const RhiStageAbiPlan& stage, luisa::compute::xir::Module& module);
}  // namespace luciora::compiler
