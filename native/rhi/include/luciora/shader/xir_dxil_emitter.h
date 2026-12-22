#pragma once
#include <luciora/shader/dsl_rhi_intrinsics.h>
#include <luisa/xir/module.h>
namespace luciora::compiler {
Stage EmitDxil(const RasterStage& desc, lc::xir::Module& module);
}
