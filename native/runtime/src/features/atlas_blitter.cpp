#include "atlas_blitter.h"
#include "raster_pass.h"
#include <stdexcept>
namespace luciora {
// Only outside edges get padding when an oversized sprite is split into strips.
struct AtlasTile {
    uint32_t X, Y, Width, Height, Pad, Top, Bottom, Current, Next, Progress;
};
struct TileVaryings {
    luisa::float4 Position;
    float Tile;
};
}  // namespace luciora

LUISA_STRUCT(luciora::TileVaryings, Position, Tile){};
LUISA_STRUCT(luciora::AtlasTile, X, Y, Width, Height, Pad, Top, Bottom, Current, Next, Progress){};
static_assert(sizeof(luciora::AtlasTile) == 40);

namespace luciora {
using namespace luisa::compute;
using radray::RDGBuilder, radray::RDGTextureHandle, radray::RDGUploadSource;
using Format = gpu::TextureFormat;

RasterProgram& AtlasBlitter::Get(Format format) {
    if (_program) return *_program;
    const float flip = ndcYFlip(_device.GetBackend());
    RasterStageKernel vs = [flip](Var<VertexIds> ids, BufferVar<AtlasTile> tiles, Float2 size) noexcept {
        auto t = tiles.read(ids.Instance);
        auto right = (ids.Vertex == 1u) | (ids.Vertex >= 4u);
        auto bottom = (ids.Vertex == 2u) | (ids.Vertex == 3u) | (ids.Vertex == 5u);
        auto x = t.X + select(0u, t.Width + 2u * t.Pad, right);
        auto y = t.Y + select(0u, t.Height + t.Top + t.Bottom, bottom);
        Var<TileVaryings> out;
        out.Position = position(make_float2(cast<float>(x), cast<float>(y)), size, flip);
        out.Tile = cast<float>(ids.Instance);
        return out;
    };
    RasterStageKernel ps = [](Var<TileVaryings> in, BufferVar<AtlasTile> tiles, BufferUInt pixels) noexcept {
        auto t = tiles.read(cast<uint>(in.Tile + .5f));
        auto x = clamp(cast<int>(in.Position.x) - cast<int>(t.X + t.Pad), 0, cast<int>(t.Width) - 1);
        auto y = clamp(cast<int>(in.Position.y) - cast<int>(t.Y + t.Top), 0, cast<int>(t.Height) - 1);
        auto i = cast<uint>(y) * t.Width + cast<uint>(x);
        auto unpack = [](UInt c) { return make_uint4(c, c >> 8u, c >> 16u, c >> 24u) & 255u; };
        auto a = unpack(pixels.read(t.Current + i));
        auto b = unpack(pixels.read(t.Next + i));
        // Round in the original thousandths domain, including exact half-byte transitions.
        return make_float4((a * (1000u - t.Progress) + b * t.Progress + 500u) / 1000u) / 255.f;
    };
    const std::array colors{gpu::ColorTargetState::Default(format)};
    std::string diagnostic;
    _program = _binder.Compile({}, vs.function(), ps.function(), {colors}, diagnostic);
    if (!_program) throw std::runtime_error("Atlas shader: " + diagnostic);
    return *_program;
}

bool AtlasBlitter::Blit(RDGBuilder& graph, RDGTextureHandle target, uint32_t mip, bool clear, radray::vector<std::byte>&& tiles, radray::vector<std::byte>&& pixels) {
    const auto d = graph.GetTextureDescriptor(target).value();
    RasterPass pass{std::max(1u, d.Width >> mip), std::max(1u, d.Height >> mip)};
    if (!tiles.empty()) {
        const auto count = static_cast<uint32_t>(tiles.size() / sizeof(AtlasTile));
        auto data = CreateDynamicStructuredBuffer<AtlasTile>(graph, RDGUploadSource::OwnedBytes(std::move(tiles)));
        auto source = CreateDynamicStructuredBuffer<uint32_t>(graph, RDGUploadSource::OwnedBytes(std::move(pixels)));
        auto& args = pass.Add(Get(d.Format));
        pass.Draws.back().Call = {6, count};
        if (!args.SetBuffer(0, data) || !args.Set(1, luisa::make_float2(float(pass.Width), float(pass.Height))) || !args.SetBuffer(2, data) || !args.SetBuffer(3, source)) return false;
    }
    return pass.Submit(graph, "Atlas blit", target, clear ? gpu::LoadAction::Clear : gpu::LoadAction::Load, {}, mip);
}

ResourceStatus AtlasBlitter::Queue(radray::FrameScheduler& scheduler, TextureRecord& target, uint32_t mip, bool clear, std::span<const luciora_atlas_sprite> sprites) {
    constexpr auto kInvalid = ResourceStatus::Invalid;
    constexpr auto kBudget = ResourceWarehouse::Budget;
    auto& w = target.Owner;
    const auto& d = target.Images[0]->GetDesc();
    if (!d.Usage.HasFlag(gpu::TextureUse::RenderTarget) || mip >= d.MipLevels) return kInvalid;
    if (w.Device.IsDeviceLost()) return ResourceStatus::Lost;
    const auto width = std::max(1u, d.Width >> mip), height = std::max(1u, d.Height >> mip);
    // Check the entire call before consuming any source pointers or flushing a partial mip.
    for (const auto& s : sprites) {
        if (!s.Pixels || !s.Width || !s.Height || s.Progress > 1000 || s.SrcStridePixels < s.Width ||
            uint64_t{s.DstX} + s.Width + 2ull * s.Padding > width || uint64_t{s.DstY} + s.Height + 2ull * s.Padding > height) return kInvalid;
        for (auto offset : {s.Frame0OffsetPixels, s.Frame1OffsetPixels}) {
            if (offset % s.SrcStridePixels > s.SrcStridePixels - s.Width ||
                uint64_t{offset} + uint64_t{s.Height - 1} * s.SrcStridePixels + s.Width > s.PixelCount) return kInvalid;
        }
    }
    try {
        struct Batch {
            radray::vector<std::byte> Bytes, Tiles;
        } batch;
        auto queue = [&]() -> ResourceStatus {
            const auto bytes = batch.Bytes.size() + batch.Tiles.size();
            if (!bytes && !clear) return ResourceStatus::Ok;
            auto record = [this, mip, clear, data = std::move(batch)](RDGBuilder& graph, RDGTextureHandle dst) mutable {
                return Blit(graph, dst, mip, clear, std::move(data.Tiles), std::move(data.Bytes));
            };
            batch = {};
            clear = false;
            return w.QueueCustom(scheduler, target, mip, bytes, std::move(record));
        };
        for (const auto& s : sprites) {
            const bool interpolate = s.Progress && s.Frame0OffsetPixels != s.Frame1OffsetPixels;
            const auto pitch = 4u * s.Width;
            const auto rowBytes = pitch * (interpolate ? 2 : 1);
            const auto maxRows = static_cast<uint32_t>((kBudget - sizeof(AtlasTile)) / rowBytes);
            for (uint32_t y = 0; y < s.Height;) {
                const auto rows = std::min(maxRows, s.Height - y);
                if (batch.Bytes.size() + batch.Tiles.size() + sizeof(AtlasTile) + rows * rowBytes > kBudget) {
                    if (auto status = queue(); status != ResourceStatus::Ok) return status;
                }
                const auto append = [&](uint32_t offset) {
                    const auto* src = static_cast<const std::byte*>(s.Pixels) + 4ull * (offset + y * s.SrcStridePixels);
                    const auto start = batch.Bytes.size();
                    if (s.SrcStridePixels == s.Width) {
                        batch.Bytes.insert(batch.Bytes.end(), src, src + pitch * rows);
                    } else {
                        batch.Bytes.resize(start + pitch * rows);
                        for (uint32_t row = 0; row < rows; ++row)
                            std::memcpy(batch.Bytes.data() + start + pitch * row, src + 4ull * row * s.SrcStridePixels, pitch);
                    }
                    return static_cast<uint32_t>(start / 4);
                };
                const auto current = append(s.Frame0OffsetPixels);
                const auto next = interpolate ? append(s.Frame1OffsetPixels) : current;
                const auto top = y == 0 ? s.Padding : 0u;
                const AtlasTile tile{s.DstX, s.DstY + s.Padding + y - top, s.Width, rows, s.Padding, top, y + rows == s.Height ? s.Padding : 0u, current, next, s.Progress};
                const auto bytes = std::as_bytes(std::span{&tile, 1});
                batch.Tiles.insert(batch.Tiles.end(), bytes.begin(), bytes.end());
                y += rows;
            }
        }
        return queue();
    } catch (...) {
        return w.Device.IsDeviceLost() ? ResourceStatus::Lost : ResourceStatus::Error;
    }
}
}  // namespace luciora
