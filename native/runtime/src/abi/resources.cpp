#include <luciora/resources.h>
#include "../resource_handles.h"
#include "../runtime_context.h"
#include <bit>
#include <cstddef>

static_assert(sizeof(luciora_texture_desc) == 24 && offsetof(luciora_texture_desc, Width) == 0 && offsetof(luciora_texture_desc, Height) == 4 &&
              offsetof(luciora_texture_desc, ArrayLayers) == 8 && offsetof(luciora_texture_desc, MipLevels) == 12 &&
              offsetof(luciora_texture_desc, Format) == 16 && offsetof(luciora_texture_desc, Flags) == 20);
static_assert(sizeof(luciora_texture_view_desc) == 16 && offsetof(luciora_texture_view_desc, BaseMipLevel) == 0 &&
              offsetof(luciora_texture_view_desc, MipLevelCount) == 4 && offsetof(luciora_texture_view_desc, BaseArrayLayer) == 8 &&
              offsetof(luciora_texture_view_desc, ArrayLayerCount) == 12);
static_assert(sizeof(luciora_texture_region) == 24 && offsetof(luciora_texture_region, MipLevel) == 0 && offsetof(luciora_texture_region, ArrayLayer) == 4 &&
              offsetof(luciora_texture_region, X) == 8 && offsetof(luciora_texture_region, Y) == 12 &&
              offsetof(luciora_texture_region, Width) == 16 && offsetof(luciora_texture_region, Height) == 20);
static_assert(sizeof(luciora_resource_stats) == 72 && offsetof(luciora_resource_stats, Textures) == 0 && offsetof(luciora_resource_stats, Views) == 8 &&
              offsetof(luciora_resource_stats, PendingUploads) == 16 && offsetof(luciora_resource_stats, PendingBytes) == 24 &&
              offsetof(luciora_resource_stats, RecordedUploads) == 32 && offsetof(luciora_resource_stats, DroppedUploads) == 40 &&
              offsetof(luciora_resource_stats, AutomaticFlushes) == 48 && offsetof(luciora_resource_stats, PeakStagingBytes) == 56 &&
              offsetof(luciora_resource_stats, PeakStagingCapacity) == 64);

namespace {
using namespace luciora;
constexpr int32_t kInvalid = LUCIORA_RUNTIME_INVALID_ARGUMENT;
}  // namespace

int32_t luciora_runtime_flush_uploads(luciora_runtime* runtime) {
    return runtime ? status(runtime->Resources->Flush(*runtime->Scheduler)) : kInvalid;
}

int32_t luciora_runtime_resource_stats(luciora_runtime* runtime, luciora_resource_stats* out) {
    if (!runtime || !out) return kInvalid;
    *out = std::bit_cast<luciora_resource_stats>(runtime->Resources->Statistics());
    return LUCIORA_RUNTIME_OK;
}

int32_t luciora_texture_create(luciora_runtime* runtime, const luciora_texture_desc* d, luciora_texture** out) {
    if (!out) return kInvalid;
    *out = nullptr;
    if (!runtime || !d || d->Format > LUCIORA_FORMAT_R8_UNORM || d->Flags > LUCIORA_TEXTURE_ATLAS ||
        (d->Flags == LUCIORA_TEXTURE_ATLAS && d->Format != LUCIORA_FORMAT_RGBA8_UNORM) ||
        d->ArrayLayers != (d->Flags == LUCIORA_TEXTURE_CUBE ? 6u : 1u)) return kInvalid;
    const auto format = d->Format == LUCIORA_FORMAT_R8_UNORM ? gpu::TextureFormat::R8_UNORM : gpu::TextureFormat::RGBA8_UNORM;
    TextureRecord* texture{};
    auto result = runtime->Resources->Create({d->Width, d->Height, d->ArrayLayers, d->MipLevels, format, d->Flags == LUCIORA_TEXTURE_ATLAS}, texture);
    *out = handle(texture);
    return status(result);
}

void luciora_texture_release(luciora_texture* texture) {
    if (auto* t = record(texture)) t->Close();
}

int32_t luciora_texture_view_create(luciora_runtime* runtime, luciora_texture* texture, const luciora_texture_view_desc* desc, luciora_texture_view** out) {
    if (!out) return kInvalid;
    *out = nullptr;
    if (!runtime || !texture || !desc) return kInvalid;
    TextureViewRecord* view{};
    auto result = runtime->Resources->CreateView(*record(texture), std::bit_cast<TextureViewDesc>(*desc), view);
    *out = handle(view);
    return status(result);
}

void luciora_texture_view_release(luciora_texture_view* view) {
    if (auto* v = record(view)) v->Release();
}

int32_t luciora_texture_upload(luciora_runtime* runtime, luciora_texture* texture, const luciora_texture_region* region, const void* src, size_t size, uint32_t pitch) {
    if (!runtime || !texture || !region) return kInvalid;
    return status(runtime->Resources->Upload(*runtime->Scheduler, *record(texture), std::bit_cast<TextureRegion>(*region), src, size, pitch));
}

int32_t luciora_texture_view_readback(luciora_runtime* runtime, luciora_texture_view* view, const luciora_texture_region* region, void* dst, size_t size) {
    if (!runtime || !view || !region) return kInvalid;
    return status(runtime->Resources->Readback(*runtime->Scheduler, *record(view), std::bit_cast<TextureRegion>(*region), dst, size));
}
