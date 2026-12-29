#include "session/pending_resource_ops.h"
#include "program/immediate_pipeline.h"
namespace luciora {
PendingResourceOps::PendingResourceOps() = default;
PendingResourceOps::~PendingResourceOps() = default;
PendingResourceOps::PendingResourceOps(PendingResourceOps&&) noexcept = default;
PendingResourceOps& PendingResourceOps::operator=(PendingResourceOps&&) noexcept = default;

void PendingResourceOps::AddUploads(radray::RDGBuilder& graph, FrameTextureImports& imports, std::span<const ShadowWrite> shadows) {
    for (auto& upload : BufferUploads) {
        auto target = graph.ImportPersistentOwned(upload.Target);
        graph.UploadBuffer(target, upload.Offset, radray::RDGUploadSource::OwnedBytes(std::move(upload.Bytes)));
        graph.MarkOutput(target);
    }
    for (auto& write : shadows) {
        auto target = graph.ImportPersistentOwned(write.Target);
        graph.UploadBuffer(target, write.Offset, radray::RDGUploadSource::BorrowedBytes(write.Bytes));
        graph.MarkOutput(target);
    }
    for (auto& upload : TextureUploads) {
        imports.RegisterTextureWrite(upload.Target.Get());
        imports.NotifyTextureMutated(upload.Target.Get());
        const auto& desc = upload.Target->GetDesc();
        const auto target = imports.Import(upload.Target, upload.Desc.width == desc.Width && upload.Desc.height == desc.Height);
        const radray::gpu::TextureRegion2D region{upload.Desc.mip_level, upload.Desc.array_layer, upload.Desc.x, upload.Desc.y, upload.Desc.width, upload.Desc.height};
        graph.UploadTexture(target, region, radray::RDGTextureUploadSource::OwnedBytes(std::move(upload.Bytes), upload.Desc.row_pitch));
        graph.MarkOutput(target);
    }
}

void PendingResourceOps::Clear() noexcept {
    TextureUploads.clear();
    BufferUploads.clear();
    RemovedModelMeshes.clear();
    RetiredPipelines.clear();
    MaterialChanges.clear();
    Warmup.clear();
}

}  // namespace luciora
