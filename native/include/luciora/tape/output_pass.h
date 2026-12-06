#pragma once

#include <cstdint>
#include <span>

#include <radray/nullable.h>
#include <radray/runtime/frame_slot.h>
#include <radray/runtime/rdg.h>
#include <radray/shader/shader_layout.h>
#include <radray/types.h>
#include <luciora/graph/resource_uploads.h>

namespace luciora {
class SrpShaderLibrary;
class OutputPassResources final {
public:
    static bool Accepts(const radray::shader::ShaderFamilyLayoutDesc& family, bool requireScaling = false);
    static void AddPass(
        radray::RDGBuilder& graph,
        SrpShaderLibrary& shaders,
        radray::RDGTextureHandle source,
        radray::RDGTextureHandle destination,
        uint32_t width,
        uint32_t height,
        uint32_t sourceMip = 0,
        bool flip = false);
};
}  // namespace luciora
