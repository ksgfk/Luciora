#pragma once
#include <luciora/shader/dsl_rhi_intrinsics.h>
#include <luisa/xir/module.h>
namespace luciora::compiler {
std::vector<uint32_t> EmitSpirv(const RasterStage& stage, lc::xir::Module& module);
}
