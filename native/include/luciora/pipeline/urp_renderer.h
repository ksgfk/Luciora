#pragma once

#include <luciora/pipeline/scriptable_renderer.h>

namespace luciora {
struct UrpSceneColor {
    RasterPassPlan::LocalColor Color, HdrWorld, Ui;
    bool DualLayer{};
    float Headroom{1};
    lc_world_target Output;
    radray::RDGTextureHandle OutputHandle;
    radray::Rect Area;
    bool Load;
    SrpShaderLibrary* Library;
    const SrpMaterialPass* CopyShader;
    uint32_t LoadVariant, ResolveVariant, HdrVariant;

    void BeginGraph(radray::RDGBuilder& graph, FrameTextureImports& imports);
    void EndGraph(radray::RDGBuilder& graph) const;
};

class UrpRenderer final : public ScriptableRenderer {
public:
    static radray::unique_ptr<UrpRenderer> Create(SrpShaderLibrary& library, MeshPassResources& mesh);
    WorldRenderPlan* Prepare(const lc_world_frame_desc& frame, const WorldDrawContext& context) const override;

private:
    UrpRenderer(SrpShaderLibrary& library, const SrpMaterialPass& shader, uint32_t copy, uint32_t decode, uint32_t encode, uint32_t dual);
    SrpShaderLibrary& _library;
    const SrpMaterialPass& _shader;
    uint32_t _copy, _decode, _encode, _dual;
};
}  // namespace luciora
