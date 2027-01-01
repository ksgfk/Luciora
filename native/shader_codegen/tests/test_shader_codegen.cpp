#include <luciora/shader_codegen.h>

#include <luisa/dsl/raster/raster_kernel.h>
#include <luisa/dsl/syntax.h>
#include <array>
#include <cstdio>
#include <cstring>

namespace dsl = luisa::compute;
namespace shader = luciora::shader_codegen;
using dsl::AppData, dsl::Attribute, dsl::BufferFloat, dsl::BufferFloat4, dsl::BufferView, dsl::Constant, dsl::Float, dsl::Float4, dsl::ImageFloat, dsl::Var;
using dsl::Function, dsl::Kernel1D, dsl::RasterKernel, dsl::RasterStageKernel, dsl::SamplerAddress, dsl::SamplerFilter, dsl::ShaderOption, dsl::Type, dsl::Usage;
using dsl::cast, dsl::device_log, dsl::dispatch_x, dsl::make_float4, dsl::make_uint2, dsl::select;
using shader::CompileDxil, shader::CompileRasterDxil, shader::CompileRasterSpirv, shader::CompileSpirv, shader::kNoSlot;
using shader::RasterDxilBinary, shader::RasterSpirvBinary, shader::RasterStage, shader::SpirvBinary, shader::SpirvTarget;

struct VertexId {
    unsigned Id;
    static auto luisa_compute_member_attributes() { return std::array{Attribute{"vertex_id", ""}}; }
};
LUISA_STRUCT(VertexId, Id){};

#define CHECK(expr)                                                 \
    do {                                                            \
        if (!(expr)) {                                              \
            std::fprintf(stderr, "Line %d: %s\n", __LINE__, #expr); \
            return 1;                                               \
        }                                                           \
    } while (false)

int main() {
    Kernel1D compute = [](BufferFloat output) noexcept { output.write(dispatch_x(), 1.f); };
    Function fn{compute.function().get()};
    auto dx = CompileDxil(fn, {});
    auto vk = CompileSpirv(fn, {});
    CHECK(dx.Artifact && vk.Artifact);
    CHECK(!std::memcmp(dx.Artifact->Bytecode().data(), "DXBC", 4));
    CHECK(luisa::get<SpirvBinary>(vk.Artifact->Binary).Words.front() == 0x07230203u);

    RasterStageKernel vertex = [](Var<VertexId> v) noexcept {
        return make_float4(select(-1.f, 3.f, v.Id == 1u), select(-1.f, 3.f, v.Id == 2u), 0.f, 1.f);
    };
    RasterStageKernel pixel = [](Float4 p) noexcept { return p; };
    RasterKernel<decltype(vertex), decltype(pixel)> kernel{vertex, pixel};
    auto compile = [](bool spirv, Function vs, Function ps) {
        auto result = spirv ? CompileRasterSpirv({}, vs, ps, {}) : CompileRasterDxil({}, vs, ps, {});
        if (!result.Artifact) std::fprintf(stderr, "%s\n", result.FormatDiagnostics().c_str());
        return result;
    };
    RasterStageKernel sample = [](Float4 p, ImageFloat img) noexcept { return img.sample(p.xy(), SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE); };
    RasterStageKernel read = [](Var<VertexId> v, BufferFloat4 b, Float scale) noexcept { return b.read(v.Id) * scale; };
    RasterStageKernel sized = [](Var<VertexId> v, BufferFloat4 b, Float scale) noexcept { return b.read(v.Id % b.size()) * scale; };
    RasterStageKernel extra = [](Float4 p, Float4 color, Float opacity) noexcept { return p * color * opacity; };
    const BufferView<float> capture{nullptr, 27, 4, 4, 2, 3};
    RasterStageKernel captured = [&](Float4 p) noexcept { return p * capture->read(0u); };
    for (bool spirv : {false, true}) {
        auto empty = compile(spirv, kernel.vert(), kernel.pixel());
        CHECK(empty.Artifact);
        const auto& a = *empty.Artifact;
        CHECK(a.Interface.mesh.deferred() && !a.Interface.mesh.attribute_count && a.Interface.color_count == 1);
        CHECK(!a.Global.TotalBytes && a.Global.BindingIndex == kNoSlot && a.Arguments.empty());
        CHECK(!a.VertexBytecode().empty() && !a.FragmentBytecode().empty());
        CHECK(a.Bindings.size() == (spirv ? 1 : 2) && a.Bindings.back().array_size == 16);
        if (spirv) {
            const auto& bin = luisa::get<RasterSpirvBinary>(a.Binary);
            CHECK(bin.VertexPushConstantSize == 16 && bin.FragmentPushConstantSize == 16);
            CHECK(a.VertexBytecode().data() == reinterpret_cast<const std::byte*>(bin.VertexWords.data()));
        } else {
            const auto& bin = luisa::get<RasterDxilBinary>(a.Binary);
            CHECK(bin.VertexModel.kind == luisa::dxil::ShaderKind::Vertex && bin.FragmentModel.kind == luisa::dxil::ShaderKind::Pixel);
            CHECK(a.FragmentBytecode().data() == bin.FragmentBytes.data());
        }
        for (bool query : {false, true}) {
            auto result = compile(spirv, query ? sized.function() : read.function(), sample.function());
            CHECK(result.Artifact);
            const auto& r = *result.Artifact;
            CHECK(r.Arguments.size() == 3 && r.Global.PayloadBytes == 4);
            CHECK(r.Arguments[0].ElementStride == 16 && r.Arguments[0].FirstBinding == r.Global.BindingIndex + 1);
            CHECK(r.Arguments[1].GlobalByteOffset == 0 && r.Arguments[1].ByteSize == 4);
            CHECK(r.Arguments[2].Stage == RasterStage::Fragment && r.Arguments[2].FirstBinding == r.Global.BindingIndex + 2);
            CHECK(r.Global.TotalBytes == (spirv ? 72 : query ? 12
                                                             : 4));
            CHECK(r.Global.TrailerOffset == (spirv ? 8 : 4));
            CHECK(r.Arguments[2].MetadataIndex == (spirv || query ? 1u : kNoSlot));
        }
        auto aligned = compile(spirv, read.function(), extra.function());
        CHECK(aligned.Artifact && aligned.Artifact->Arguments[2].GlobalByteOffset == 16 && aligned.Artifact->Arguments[3].GlobalByteOffset == 32);
        auto bound = compile(spirv, read.function(), captured.function());
        CHECK(bound.Artifact && bound.Artifact->Captures.size() == 1 && bound.Artifact->Captures[0].buffer.handle == 27);
        CHECK(bound.Artifact->Arguments[0].Stage == RasterStage::Fragment && bound.Artifact->Arguments[1].Stage == RasterStage::Vertex);
        CHECK(bound.Artifact->Arguments[1].StageArgumentIndex == 1 && bound.Artifact->Arguments[2].StageArgumentIndex == 2);
    }
    std::array<float, 1024> table{};
    for (unsigned i = 0; i < table.size(); ++i) table[i] = float(i + 1);
    RasterStageKernel constants = [&](Float4 p) noexcept { return Constant<float>{table}[cast<unsigned>(p.x)]; };
    auto ubo = compile(true, vertex.function(), constants.function());
    CHECK(ubo.Artifact && ubo.Artifact->ConstantUboBinding == 1 && !ubo.Artifact->Global.TotalBytes);
    CHECK(luisa::get<RasterSpirvBinary>(ubo.Artifact->Binary).ConstantUboData.size() == sizeof(table));

    RasterStageKernel rw = [](Float4 p, ImageFloat image, BufferFloat input) noexcept {
        auto color = image.read(make_uint2(0u));
        image.write(make_uint2(1u), color);
        return p * input.read(0u);
    };
    const SpirvTarget writable{.EnabledFeatures = lc::spirv::target_feature::storage_image_write_without_format,
                               .EnabledRasterFeatures = lc::spirv::raster_feature::kFragmentStoresAndAtomics};
    for (bool spirv : {false, true}) {
        auto result = spirv ? CompileRasterSpirv({}, vertex.function(), rw.function(), {}, writable) : CompileRasterDxil({}, vertex.function(), rw.function(), {});
        if (!result.Artifact) std::fprintf(stderr, "%s\n", result.FormatDiagnostics().c_str());
        CHECK(result.Artifact);
        const auto& args = result.Artifact->Arguments;
        CHECK(args[0].BindingCount == 2 && args[0].TextureDimension == 2 && args[0].Access == Usage::READ_WRITE);
        CHECK(args[1].BindingCount == 1 && args[1].FirstBinding == args[0].FirstBinding + 2);
        CHECK(result.Artifact->Global.TrailerCount == (spirv ? 2 : 0));
    }
    RasterStageKernel log = [](Float4 p) noexcept {
        device_log("pixel {}", p.x);
        return p;
    };
    auto printed = CompileRasterSpirv({}, vertex.function(), log.function(), {}, writable);
    CHECK(printed.Artifact && printed.Artifact->Printers.size() == 1 && printed.Artifact->Bindings.size() == 3);
    auto unsupported = CompileRasterSpirv({}, vertex.function(), log.function(), {});
    CHECK(!unsupported.Artifact && unsupported.FormatDiagnostics().find("ps:target") != luisa::string::npos);
    RasterStageKernel mesh = [](Var<AppData> a) noexcept { return make_float4(a.position, 1.f); };
    CHECK(CompileRasterDxil({}, mesh.function(), pixel.function(), {}).FormatDiagnostics().find("vs:plan") != luisa::string::npos);
    lc::dxil::DxilTarget invalidTarget{};
    invalidTarget.policy_version = 0;
    auto rejected = CompileRasterDxil({}, vertex.function(), pixel.function(), {}, invalidTarget);
    CHECK(!rejected.Artifact && rejected.FormatDiagnostics().find("policy_version") != luisa::string::npos);
    invalidTarget = {};
    invalidTarget.max_shader_model = invalidTarget.min_shader_model = luisa::dxil::ShaderModel::cs(6, 0);
    CHECK(!CompileRasterDxil({}, vertex.function(), pixel.function(), {}, invalidTarget).Artifact);

    RasterStageKernel callback = [](Float4 p) noexcept {
        (void)luisa::compute::detail::FunctionBuilder::current()->call(Type::of<luisa::float4>(), [](void*, void*) noexcept {}, [](void*) noexcept {}, nullptr, p.expression());
        return p;
    };
    auto invalid = CompileRasterDxil({}, fn, callback.function(), {});
    CHECK(!invalid.Artifact && invalid.Diagnostics.size() == 2 && invalid.Diagnostics[0].Stage == "vs:input" && invalid.Diagnostics[1].Stage == "ps:input");
    CHECK(invalid.FormatDiagnostics().find("CPU callbacks") != luisa::string::npos);
    CHECK(!CompileRasterSpirv({}, {}, pixel.function(), {}).Artifact);
    CHECK(!CompileRasterSpirv({}, kernel.vert(), kernel.pixel(), {}, {.EnabledRasterFeatures = 0x80000000u}).Artifact);
    ShaderOption options{};
    options.dynamic_shared_memory_bytes = 8;
    CHECK(!CompileRasterDxil({}, kernel.vert(), kernel.pixel(), options).Artifact);
    options = {};
    options.native_include = "#error";
    CHECK(!CompileRasterSpirv({}, kernel.vert(), kernel.pixel(), options).Artifact);
    return 0;
}
