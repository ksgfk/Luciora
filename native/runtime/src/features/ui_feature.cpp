#include "ui_feature.h"
#include "../resource_handles.h"
#include "raster_pass.h"
#include <cmath>
#include <numbers>
#include <stdexcept>
namespace luciora {
struct UiVaryings {
    luisa::float4 Position, Color;
    luisa::float2 Uv;
};
}  // namespace luciora

LUISA_STRUCT(luciora::UiVaryings, Position, Color, Uv){};
LUISA_STRUCT(luciora_ui_vertex, X, Y, U, V, Color, Pad){};
namespace luciora {
using namespace luisa::compute;
using radray::RDGBuilder, radray::RDGTextureHandle, radray::RDGUploadSource;
using Format = gpu::TextureFormat;

namespace {
auto rgba(UInt packed) {
    return make_float4(cast<float>(packed & 255u), cast<float>((packed >> 8u) & 255u), cast<float>((packed >> 16u) & 255u), cast<float>(packed >> 24u)) / 255.f;
}

gpu::ColorTargetState colorTarget(Format format, uint32_t mode) {
    using enum gpu::BlendFactor;
    auto state = gpu::ColorTargetState::Default(format);
    switch (mode) {
        case LUCIORA_UI_TRANSLUCENT: state.Blend = gpu::BlendState{{SrcAlpha, OneMinusSrcAlpha}, {One, OneMinusSrcAlpha}}; break;
        case LUCIORA_UI_MOJANG_LOGO: state.Blend = gpu::BlendState{{SrcAlpha, One}, {SrcAlpha, One}}; break;
        case LUCIORA_UI_ADDITIVE: state.Blend = gpu::BlendState{{One, One}, {One, One}}; break;
        case LUCIORA_UI_INVERT: state.Blend = gpu::BlendState{{OneMinusDst, OneMinusSrc}, {One, Zero}}; break;
    }
    return state;
}

bool fits(uint32_t first, uint32_t count, uint32_t limit) noexcept { return count && first < limit && count <= limit - first; }
}  // namespace
bool UiPacket::Snapshot(ResourceWarehouse& resources, const luciora_ui_frame_desc& f) {
    if (_submitted) return false;
    if (f.Reserved || f.BlurRadius > 64 || f.BlurSplitBatch > f.BatchCount || f.VertexCount % 4 || f.VertexCount > UINT32_MAX / 6 * 4 ||
        (f.VertexCount && !f.Vertices) || (f.BatchCount && !f.Batches)) return false;
    const auto* cube = record(f.PanoramaTexture);
    if (cube && (&cube->Owner != &resources || !cube->Open || cube->Layers != 6 || !std::isfinite(f.PanoramaSpinDegrees))) return false;
    for (uint32_t i = 0; i < f.BatchCount; ++i) {
        const auto& b = f.Batches[i];
        if (!fits(b.FirstQuad, b.QuadCount, f.VertexCount / 4) || b.BlendMode > LUCIORA_UI_INVERT || b.Flags > 7 || b.ScissorX < 0 || b.ScissorY < 0 ||
            b.ScissorW <= 0 || b.ScissorH <= 0 ||
            (b.Texture && &record(b.Texture)->Texture.Owner != &resources)) return false;
    }
    // Publish only after both allocations succeed. Pins keep uploads live even if the host closes its handles.
    _vertices.reserve(f.VertexCount);
    _batches.reserve(f.BatchCount);
    if (f.VertexCount) _vertices.assign(f.Vertices, f.Vertices + f.VertexCount);
    if (f.BatchCount) _batches.assign(f.Batches, f.Batches + f.BatchCount);
    _data = f;
    _data.Vertices = _vertices.data();
    _data.Batches = _batches.data();
    if (auto* texture = record(f.PanoramaTexture)) texture->Retain();
    for (const auto& b : _batches)
        if (auto* view = record(b.Texture)) view->Retain();
    _submitted = true;
    return true;
}

bool UiPacket::Fits(uint32_t width, uint32_t height) const noexcept {
    for (const auto& b : _batches)
        if (!fits(b.ScissorX, b.ScissorW, width) || !fits(b.ScissorY, b.ScissorH, height)) return false;
    return true;
}

void UiPacket::Reset() noexcept {
    if (_submitted) {
        if (auto* texture = record(_data.PanoramaTexture)) texture->Release();
        for (const auto& b : _batches)
            if (auto* view = record(b.Texture)) view->Release();
    }
    _data = {};
    _batches.clear();
    _vertices.clear();
    _submitted = false;
}

UiFeature::UiFeature(ShaderAbiBinder& binder, gpu::Device& device) : _binder(binder), _device(device) {}
UiFeature::~UiFeature() = default;

RasterProgram& UiFeature::Get(Format format, uint32_t program) {
    auto& compiled = _programs[format][program];
    if (compiled) return *compiled;
    const float flip = ndcYFlip(_device.GetBackend());
    const std::array colors{colorTarget(format, program)};
    std::string diagnostic;
    auto compile = [&](auto& vs, auto& ps) {
        compiled = _binder.Compile({}, vs.function(), ps.function(), {colors}, diagnostic);
        if (!compiled) throw std::runtime_error("UI shader " + std::to_string(program) + ": " + diagnostic);
    };
    if (program == Panorama || program == Blur) {
        RasterStageKernel vs = [flip](Var<VertexIds> ids) noexcept {
            return make_float4(select(-1.f, 3.f, ids.Vertex == 1u), select(-1.f, 3.f, ids.Vertex == 2u) * flip, 0.f, 1.f);
        };
        if (program == Panorama) {
            RasterStageKernel ps = [](Float4 p, Float4 lens, Float4 rotation, ImageFloat px, ImageFloat nx, ImageFloat py, ImageFloat ny, ImageFloat pz, ImageFloat nz) noexcept {
                // Inverse of Rx(pi + 10 degrees) * Ry(spin), applied to a ray looking down -Z.
                auto xy = (p.xy() - lens.xy()) * lens.zw();
                auto y = rotation.x * xy.y - rotation.y;
                auto depth = -rotation.y * xy.y - rotation.x;
                auto x = rotation.z * xy.x - rotation.w * depth;
                auto z = rotation.w * xy.x + rotation.z * depth;
                auto ax = abs(x), ay = abs(y), az = abs(z);
                Float4 color;
                auto sample = [](const auto& image, Float u, Float v, Float size) {
                    return image.sample(make_float2(u, v) * (.5f / size) + .5f, 0.f, SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE);
                };
                $if((ax >= ay) & (ax >= az)) {
                    $if(x > 0.f) { color = sample(px, -z, -y, ax); }
                    $else { color = sample(nx, z, -y, ax); };
                }
                $elif(ay >= az) {
                    $if(y > 0.f) { color = sample(py, x, z, ay); }
                    $else { color = sample(ny, x, -z, ay); };
                }
                $else {
                    $if(z > 0.f) { color = sample(pz, x, -y, az); }
                    $else { color = sample(nz, -x, -y, az); };
                };
                return color;
            };
            compile(vs, ps);
        } else {
            RasterStageKernel ps = [](Float4 p, ImageFloat image, Float4 scale, Float radius) noexcept {
                auto uv = p.xy() * scale.xy();
                auto sample = [&](Float offset) { return image.sample(uv + scale.zw() * offset, 0.f, SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE); };
                Float4 sum = sample(radius) * .5f;
                Float a = .5f - radius;
                $while(a <= radius) {
                    sum += sample(a);
                    a += 2.f;
                };
                return sum / (radius + .5f);
            };
            compile(vs, ps);
        }
    } else {
        RasterStageKernel vs = [flip](Var<VertexIds> ids, BufferVar<luciora_ui_vertex> vertices, Float2 size) noexcept {
            // RenderSystem.sharedSequentialQuad uses 0,1,2,2,3,0.
            auto i = ids.Vertex % 6u;
            auto corner = select(i, (i - 1u) % 4u, i >= 3u);
            auto v = vertices.read(ids.Vertex / 6u * 4u + corner);
            Var<UiVaryings> out;
            out.Position = position(make_float2(v.X, v.Y), size, flip);
            out.Color = rgba(v.Color);
            out.Uv = make_float2(v.U, v.V);
            return out;
        };
        RasterStageKernel ps = [](Var<UiVaryings> in, ImageFloat image, UInt flags) noexcept {
            Float4 tex;
            auto sample = [&](SamplerFilter filter, SamplerAddress address) { return image.sample(in.Uv, 0.f, filter, address); };
            $if((flags & 2u) != 0u) {
                $if((flags & 1u) != 0u) { tex = sample(SamplerFilter::LINEAR_POINT, SamplerAddress::REPEAT); }
                $else { tex = sample(SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE); };
            }
            $else {
                $if((flags & 1u) != 0u) { tex = sample(SamplerFilter::POINT, SamplerAddress::REPEAT); }
                $else { tex = sample(SamplerFilter::POINT, SamplerAddress::EDGE); };
            };
            auto gray = (flags & 4u) != 0u;
            auto color = select(tex, make_float4(tex.x), gray) * in.Color;
            $if((color.w == 0.f) | (gray & (color.w < .1f))) { raster_discard(); };
            return color;
        };
        compile(vs, ps);
    }
    return *compiled;
}

bool UiFeature::Render(RDGBuilder& graph, ResourceWarehouse& resources, RDGTextureHandle target, const luciora_present_desc& present, const UiPacket& packet) {
    const auto& frame = packet.Data();
    const gpu::ColorClearValue clear{std::to_array(present.ClearColor)};
    if (!frame.BatchCount && !frame.PanoramaTexture) {
        graph.AddClearColor(target, clear);
        return true;
    }
    const auto d = graph.GetTextureDescriptor(target).value();
    const auto w = float(d.Width), h = float(d.Height);
    const bool blur = frame.BlurRadius && frame.BlurSplitBatch < frame.BatchCount;
    const gpu::TextureDescriptor transient{gpu::TextureDimension::Dim2D, d.Width, d.Height, 1, 1, 1, d.Format, gpu::MemoryType::DeviceLocal,
                                           gpu::TextureUse::RenderTarget | gpu::TextureUse::Resource};
    const auto background = blur ? graph.CreateTexture(transient) : target;
    RasterPass first{d.Width, d.Height}, last{d.Width, d.Height};
    if (frame.PanoramaTexture) {
        auto& args = first.Add(Get(d.Format, Panorama));
        constexpr auto rad = std::numbers::pi_v<float> / 180.f;
        const auto step = 2.f * std::tan(42.5f * rad) / h;
        const auto yaw = frame.PanoramaSpinDegrees * rad;
        if (!args.Set(0, luisa::make_float4(.5f * w, .5f * h, step, -step)) ||
            !args.Set(1, luisa::make_float4(std::cos(190.f * rad), std::sin(190.f * rad), std::cos(yaw), std::sin(yaw)))) return false;
        for (uint32_t i = 0; i < 6; ++i)
            if (!args.SetTexture(2 + i, resources.ImportFace(graph, *record(frame.PanoramaTexture), i))) return false;
    }
    if (frame.BatchCount) {
        auto vertices = CreateDynamicStructuredBuffer<luciora_ui_vertex>(graph, RDGUploadSource::BorrowedBytes(std::as_bytes(std::span{frame.Vertices, frame.VertexCount})));
        RDGTextureHandle white{};
        for (uint32_t i = 0; i < frame.BatchCount; ++i) {
            const auto& b = frame.Batches[i];
            if (!b.Texture && !white.IsValid()) {
                if (!_white) {
                    auto image = radray::GpuTexture::Create(_device, {gpu::TextureDimension::Dim2D, 1, 1, 1, 1, Format::RGBA8_UNORM, gpu::TextureUse::Resource | gpu::TextureUse::CopyDestination});
                    if (!image) return false;
                    _white = image.Release();
                    white = graph.ImportPersistentOwned(_white);
                    static constexpr uint32_t pixel = 0xffffffff;
                    graph.UploadTexture(white, {0, 0, 0, 0, 1, 1}, radray::RDGTextureUploadSource::BorrowedBytes(std::as_bytes(std::span{&pixel, 1}), 4));
                    graph.MarkOutput(white);
                } else
                    white = graph.ImportPersistentOwned(_white);
            }
            auto& pass = blur && i >= frame.BlurSplitBatch ? last : first;
            auto& args = pass.Add(Get(d.Format, b.BlendMode));
            const auto texture = b.Texture ? resources.ImportToGraph(graph, *record(b.Texture)) : white;
            if (!args.SetBuffer(0, vertices) || !args.Set(1, luisa::make_float2(w, h)) || !args.SetTexture(2, texture, b.Texture ? resources.BaseMip(*record(b.Texture)) : 0) || !args.Set(3, b.Flags)) return false;
            pass.Draws.back().Scissor = {b.ScissorX, b.ScissorY, uint32_t(b.ScissorW), uint32_t(b.ScissorH)};
            pass.Draws.back().Call = {6 * b.QuadCount, 1, 6 * b.FirstQuad};
        }
    }
    if (!first.Submit(graph, "Panorama and GUI", background, gpu::LoadAction::Clear, clear)) return false;
    if (!blur) return true;
    const auto swap = graph.CreateTexture(transient);
    // Minecraft's blur.json specifies three horizontal/vertical pairs.
    for (int i = 0; i < 6; ++i) {
        const bool horizontal = i % 2 == 0;
        RasterPass pass{d.Width, d.Height};
        auto& args = pass.Add(Get(d.Format, Blur));
        const auto scale = luisa::make_float4(1.f / w, 1.f / h, horizontal ? 1.f / w : 0.f, horizontal ? 0.f : 1.f / h);
        if (!args.SetTexture(0, horizontal ? background : swap) || !args.Set(1, scale) || !args.Set(2, float(frame.BlurRadius))) return false;
        if (!pass.Submit(graph, "Menu blur", horizontal ? swap : i == 5 ? target
                                                                        : background,
                         gpu::LoadAction::DontCare)) return false;
    }
    return last.Submit(graph, "GUI after blur", target, gpu::LoadAction::Load);
}
}  // namespace luciora
