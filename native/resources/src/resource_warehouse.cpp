#include <luciora/resources/resource_warehouse.h>

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>
#include <radray/gpu/validation.h>

namespace gpu = radray::gpu;
namespace luciora {
void TextureRecord::Collect() noexcept {
    // Submitted graphs retain the imported images through command-storage reset.
    if (!Live() && !Pending) Owner.Textures.erase(Self);
}

void TextureViewRecord::Release() noexcept {
    if (--References) return;
    auto& t = Texture;
    t.Owner.Views.erase(Self);
    t.Release();
}
namespace {
constexpr auto kInvalid = ResourceStatus::Invalid;
constexpr size_t kMaxUploads = 4096;

bool fits(uint32_t first, uint32_t count, uint32_t limit) noexcept { return count && first < limit && count <= limit - first; }
bool valid(const TextureRecord& t, const TextureRegion& r) noexcept {
    const auto& d = t.Images[0]->GetDesc();
    return r.MipLevel < d.MipLevels && r.ArrayLayer < t.Layers && fits(r.X, r.Width, std::max(1u, d.Width >> r.MipLevel)) &&
           fits(r.Y, r.Height, std::max(1u, d.Height >> r.MipLevel));
}
uint64_t aligned(uint64_t n, uint64_t a) noexcept { return (n + a - 1) / a * a; }
ResourceStatus failure(ResourceWarehouse& w) noexcept { return w.Device.IsDeviceLost() ? ResourceStatus::Lost : ResourceStatus::Error; }

template <class T, class... Args>
T* insert(std::list<T>& list, Args&&... args) {
    auto it = list.insert(list.end(), T{std::forward<Args>(args)..., {}});
    it->Self = it;
    return &*it;
}
}  // namespace

struct PendingUpload {
    TextureRecord* Texture;
    gpu::TextureRegion2D Region;
    uint32_t Pitch;
    radray::vector<radray::byte> Bytes;
    CustomUploadTask Record;
};

ResourceWarehouse::ResourceWarehouse(radray::DeviceContext& device, bool validation)
    : Device(device.GetDevice()), Constraints(device.GetRDGConstraints()), Validation(validation) {}

ResourceWarehouse::~ResourceWarehouse() {
    if (!Validation) return;
    const auto open = std::count_if(Textures.begin(), Textures.end(), [](const auto& texture) { return texture.Open; });
    std::fprintf(stderr, "Luciora resources: live handles %zu/%zu, recorded %llu, dropped %llu, auto flushes %llu, peak staging %llu/%llu bytes\n",
                 static_cast<size_t>(open), Views.size(), static_cast<unsigned long long>(Stats.RecordedUploads),
                 static_cast<unsigned long long>(Stats.DroppedUploads + Pending.size()), static_cast<unsigned long long>(Stats.AutomaticFlushes),
                 static_cast<unsigned long long>(Stats.PeakStagingBytes), static_cast<unsigned long long>(Stats.PeakStagingCapacity));
}

void ResourceWarehouse::RecordPendingUploads(radray::RDGBuilder& graph) {
    GraphFailed = false;
    // Retire every queued reference even if compilation or graph construction throws partway through a mip.
    struct Retire {
        ResourceWarehouse& Owner;
        ~Retire() {
            for (auto& upload : Owner.Pending) {
                auto& t = *upload.Texture;
                if (!--t.Pending) t.Collect();
            }
            Owner.Pending.clear();
            Owner.Stats.PendingBytes = Owner.EstimatedStaging = 0;
        }
    } retire{*this};
    const radray::GpuTexture* previous{};
    radray::RDGTextureHandle dst{};
    for (auto& upload : Pending) {
        auto& t = *upload.Texture;
        if (t.Live()) {
            auto* image = t.Images[upload.Region.ArrayLayer].Get();
            if (image != previous) {
                dst = ImportFace(graph, t, upload.Region.ArrayLayer);
                graph.MarkOutput(dst);
                previous = image;
            }
            upload.Region.ArrayLayer = 0;
            if (upload.Pitch) {
                graph.UploadTexture(dst, upload.Region, radray::RDGTextureUploadSource::OwnedBytes(std::move(upload.Bytes), upload.Pitch));
            } else if (!upload.Record(graph, dst)) {
                GraphFailed = true;
            }
            ++Stats.RecordedUploads;
        } else {
            ++Stats.DroppedUploads;
        }
    }
    if (Read) {
        const auto image = ImportFace(graph, Read->View.Texture, Read->Region.ArrayLayer);
        auto region = Read->Region;
        region.ArrayLayer = 0;
        Read->Enqueued = image.IsValid() && Read->Queue.EnqueueTexture(graph, 1, image, region);
    }
}

uint32_t ResourceWarehouse::BaseMip(const TextureViewRecord& view) const noexcept { return view.Range.BaseMipLevel; }

radray::RDGTextureHandle ResourceWarehouse::ImportFace(radray::RDGBuilder& graph, const TextureRecord& t, uint32_t layer) {
    if (&t.Owner != this || layer >= t.Layers) return {};
    return graph.ImportPersistentOwned(t.Images[layer]);
}

radray::RDGTextureHandle ResourceWarehouse::ImportToGraph(radray::RDGBuilder& graph, const TextureViewRecord& view) {
    return ImportFace(graph, view.Texture, view.Range.BaseArrayLayer);
}

ResourceStatus ResourceWarehouse::Flush(radray::FrameScheduler& scheduler) noexcept {
    if (Device.IsDeviceLost()) return ResourceStatus::Lost;
    if (scheduler.GetCurrentSlot()) return ResourceStatus::Error;
    if (Pending.empty() && !Read) return ResourceStatus::Ok;
    return scheduler.RunFrame() == radray::FrameRunResult::Submitted && !GraphFailed ? ResourceStatus::Ok : failure(*this);
}

ResourceStats ResourceWarehouse::Statistics() const noexcept {
    auto out = Stats;
    out.Textures = Textures.size();
    out.Views = Views.size();
    out.PendingUploads = Pending.size();
    return out;
}

ResourceStatus ResourceWarehouse::Create(const TextureDesc& d, TextureRecord*& out) {
    out = nullptr;
    if (!d.Width || !d.Height || !d.MipLevels || d.MipLevels > std::bit_width(std::max(d.Width, d.Height)) ||
        (d.Format != gpu::TextureFormat::R8_UNORM && d.Format != gpu::TextureFormat::RGBA8_UNORM)) return kInvalid;
    if (d.ArrayLayers != 1 && (d.ArrayLayers != 6 || d.Width != d.Height)) return kInvalid;
    const auto format = d.Format;
    const auto dim = gpu::TextureDimension::Dim2D;
    auto usage = gpu::TextureUse::Resource | gpu::TextureUse::CopyDestination;
    if (Validation) usage |= gpu::TextureUse::CopySource;
    if (d.RenderTarget) usage |= gpu::TextureUse::RenderTarget;
    try {
        const gpu::TextureDescriptor desc{
            .Dim = dim,
            .Width = d.Width,
            .Height = d.Height,
            .DepthOrArraySize = 1,
            .MipLevels = d.MipLevels,
            .SampleCount = 1,
            .Format = format,
            .Memory = gpu::MemoryType::DeviceLocal,
            .Usage = usage,
        };
        if (!gpu::ValidateTextureDescriptor(desc, Device).first) return kInvalid;
        decltype(TextureRecord::Images) images{};
        for (uint32_t i = 0; i < d.ArrayLayers; ++i) {
            auto image = radray::GpuTexture::Create(Device, {dim, d.Width, d.Height, 1, d.MipLevels, format, usage});
            if (!image) return failure(*this);
            images[i] = image.Release();
        }
        out = insert(Textures, *this, std::move(images), d.Format == gpu::TextureFormat::R8_UNORM ? 1u : 4u, d.ArrayLayers);
        return ResourceStatus::Ok;
    } catch (...) {
        return failure(*this);
    }
}

ResourceStatus ResourceWarehouse::CreateView(TextureRecord& t, const TextureViewDesc& d, TextureViewRecord*& out) {
    out = nullptr;
    if (!t.Open || &t.Owner != this) return kInvalid;
    const auto& desc = t.Images[0]->GetDesc();
    if (!fits(d.BaseMipLevel, d.MipLevelCount, desc.MipLevels) || !fits(d.BaseArrayLayer, d.ArrayLayerCount, t.Layers)) return kInvalid;
    const gpu::SubresourceRange range{d.BaseArrayLayer, d.ArrayLayerCount, d.BaseMipLevel, d.MipLevelCount};
    try {
        out = insert(Views, t, range);
        t.Retain();
        return ResourceStatus::Ok;
    } catch (...) {
        return failure(*this);
    }
}

ResourceStatus ResourceWarehouse::Queue(radray::FrameScheduler& scheduler, PendingUpload&& upload, uint64_t bytes, uint64_t staged) {
    if (bytes > Budget || staged > Budget) return kInvalid;
    if (!Pending.empty() && (Stats.PendingBytes + bytes > Budget || EstimatedStaging + staged > Budget || Pending.size() >= kMaxUploads)) {
        if (auto status = Flush(scheduler); status != ResourceStatus::Ok) return status;
        ++Stats.AutomaticFlushes;
    }
    Pending.push_back(std::move(upload));
    ++Pending.back().Texture->Pending;
    Stats.PendingBytes += bytes;
    EstimatedStaging += staged;
    return ResourceStatus::Ok;
}

ResourceStatus ResourceWarehouse::QueueCustom(radray::FrameScheduler& scheduler, TextureRecord& target, uint32_t mipLevel,
                                              uint64_t estimatedStagingBytes, CustomUploadTask record) {
    if (!record || &target.Owner != this || !target.Open || mipLevel >= target.Images[0]->GetDesc().MipLevels) return kInvalid;
    if (Device.IsDeviceLost()) return ResourceStatus::Lost;
    return Queue(scheduler, {&target, {mipLevel}, 0, {}, std::move(record)}, estimatedStagingBytes, estimatedStagingBytes);
}

ResourceStatus ResourceWarehouse::Upload(radray::FrameScheduler& scheduler, TextureRecord& t, const TextureRegion& r, const void* src, size_t size, uint32_t pitch) {
    if (!src || !t.Open || &t.Owner != this || !valid(t, r)) return kInvalid;
    if (Device.IsDeviceLost()) return ResourceStatus::Lost;
    const uint64_t tight = uint64_t{r.Width} * t.Bpp;
    if (pitch < tight || size < tight || r.Height - 1 > (size - tight) / pitch) return kInvalid;
    const auto row = aligned(tight, Constraints.TexturePitchAlignment);
    const auto placement = std::max<uint64_t>(t.Bpp, Constraints.TexturePlacementAlignment);
    const auto maxRows = static_cast<uint32_t>(Budget / row);
    if (!maxRows) return kInvalid;
    try {
        for (uint32_t y = 0; y < r.Height;) {
            const auto rows = std::min(maxRows, r.Height - y);
            const auto bytes = rows * tight;
            const auto staged = aligned(row * (rows - 1) + tight, placement);
            PendingUpload upload{&t, {r.MipLevel, r.ArrayLayer, r.X, r.Y + y, r.Width, rows}, static_cast<uint32_t>(tight), {}};
            const auto* source = static_cast<const radray::byte*>(src) + size_t{y} * pitch;
            if (tight == pitch) {
                upload.Bytes.assign(source, source + bytes);
            } else {
                upload.Bytes.resize(bytes);
                for (uint32_t i = 0; i < rows; ++i) std::memcpy(upload.Bytes.data() + i * tight, source + size_t{i} * pitch, tight);
            }
            if (auto status = Queue(scheduler, std::move(upload), bytes, staged); status != ResourceStatus::Ok) return status;
            y += rows;
        }
        return ResourceStatus::Ok;
    } catch (...) {
        return failure(*this);
    }
}

ResourceStatus ResourceWarehouse::Readback(radray::FrameScheduler& scheduler, TextureViewRecord& view, const TextureRegion& r, void* dst, size_t size) {
    if (!dst || &view.Texture.Owner != this) return kInvalid;
    auto& t = view.Texture;
    const auto& range = view.Range;
    if (!Validation) return ResourceStatus::Unsupported;
    if (!valid(t, r) || r.MipLevel - range.BaseMipLevel >= range.MipLevelCount || r.ArrayLayer - range.BaseArrayLayer >= range.ArrayLayerCount ||
        size < uint64_t{r.Width} * r.Height * t.Bpp) return kInvalid;
    // A read in the upload graph would hide accidental culling of uploads without consumers.
    if (auto status = Flush(scheduler); status != ResourceStatus::Ok) return status;
    const auto state = t.Images[r.ArrayLayer]->GetSubmittedStates().Get(r.MipLevel, 0, gpu::TextureAspect::Color);
    if (!state || !state->Defined || state->Sync != gpu::TextureSyncState::ShaderRead()) return ResourceStatus::Error;
    try {
        radray::AsyncReadbackQueue queue{Device};
        ResourceWarehouse::ReadRequest request{queue, view, {r.MipLevel, r.ArrayLayer, r.X, r.Y, r.Width, r.Height}};
        Read = &request;
        const auto status = Flush(scheduler);
        Read = nullptr;
        if (status != ResourceStatus::Ok) return status;
        if (request.Enqueued) queue.MarkSubmitted(1);
        scheduler.WaitIdle();
        if (!request.Enqueued) return failure(*this);
        radray::ReadbackResultInfo info{};
        return queue.Poll(1, 1, info, static_cast<radray::byte*>(dst), size) == radray::ReadbackStatus::Ready ? ResourceStatus::Ok : failure(*this);
    } catch (...) {
        return failure(*this);
    }
}
}  // namespace luciora
