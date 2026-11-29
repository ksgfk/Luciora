#pragma once

#include <raynium/shader/srp_shader_pack.h>

namespace raynium {
// Merges one precompiled raster stage into a DXIL family with explicit physical binding IDs.
bool MergeSpirvStage(std::span<const radray::byte> bytes, radray::shader::ShaderStage stage, radray::shader::ShaderFamilyLayoutDesc& family,
                     radray::string& entryName);
}  // namespace raynium
