#include <luciora/shader/dsl_rhi_intrinsics.h>
#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace luciora::compiler {
namespace {
constexpr uint32_t AlignUp(uint32_t value, uint32_t align) {
    return align <= 1 ? value : ((value + align - 1) / align) * align;
}

Interpolation ParseInterpolation(const lc::Attribute& attr) {
    lc::RasterInterpolation mode{};
    if (!lc::parse_raster_interpolation(attr, mode)) return Interpolation::Linear;
    switch (mode) {
        case lc::RasterInterpolation::FLAT: return Interpolation::Constant;
        case lc::RasterInterpolation::CENTER_NO_PERSPECTIVE:
        case lc::RasterInterpolation::CENTROID_NO_PERSPECTIVE:
        case lc::RasterInterpolation::SAMPLE_NO_PERSPECTIVE: return Interpolation::LinearNoperspective;
        default: return Interpolation::Linear;
    }
}

uint32_t ParseSemanticLocation(std::string_view value, uint32_t fallback) {
    if (value == "SV_Position") return Position;
    if (value == "SV_VertexID") return VertexIndex;
    if (value == "SV_InstanceID") return InstanceIndex;
    if (value == "SV_IsFrontFace") return FrontFacing;
    if (value == "FragCoord") return FragCoord;
    if (value.starts_with("TEXCOORD")) {
        uint32_t loc = 0;
        for (char c : value.substr(8)) {
            if (c < '0' || c > '9') return fallback;
            loc = loc * 10 + uint32_t(c - '0');
        }
        return loc;
    }
    if (value.starts_with("SV_Target")) {
        uint32_t loc = 0;
        for (char c : value.substr(9)) {
            if (c < '0' || c > '9') return fallback;
            loc = loc * 10 + uint32_t(c - '0');
        }
        return loc;
    }
    return fallback;
}

const lc::ExternalCallable<luisa::float4(uint32_t, uint32_t, uint32_t, uint32_t, float, float)>& Sample2DCall() {
    static const lc::ExternalCallable<luisa::float4(uint32_t, uint32_t, uint32_t, uint32_t, float, float)> call{"luciora_sample2d"};
    return call;
}

const lc::ExternalCallable<luisa::float4(uint32_t, uint32_t, uint32_t, uint32_t, float, float, float)>& SampleLevel2DCall() {
    static const lc::ExternalCallable<luisa::float4(uint32_t, uint32_t, uint32_t, uint32_t, float, float, float)> call{"luciora_sample2d_level"};
    return call;
}

const lc::ExternalCallable<luisa::float4(uint32_t, uint32_t, uint32_t, uint32_t, float, float, float, float, float, float)>& SampleGrad2DCall() {
    static const lc::ExternalCallable<luisa::float4(uint32_t, uint32_t, uint32_t, uint32_t, float, float, float, float, float, float)> call{"luciora_sample2d_grad"};
    return call;
}

const lc::ExternalCallable<float(uint32_t, uint32_t, uint32_t, uint32_t, float, float, float, float)>& SampleCmp2DArrayCall() {
    static const lc::ExternalCallable<float(uint32_t, uint32_t, uint32_t, uint32_t, float, float, float, float)> call{"luciora_sample2d_cmp"};
    return call;
}

const lc::ExternalCallable<luisa::float4(uint32_t, uint32_t, int32_t)>& LoadTexelCall() {
    static const lc::ExternalCallable<luisa::float4(uint32_t, uint32_t, int32_t)> call{"luciora_load_texel"};
    return call;
}

const lc::ExternalCallable<luisa::float4(uint32_t, uint32_t)>& LoadSubpassCall() {
    static const lc::ExternalCallable<luisa::float4(uint32_t, uint32_t)> call{"luciora_load_subpass"};
    return call;
}

}  // namespace

Binding SamplerHandle::Bind(std::string name, bool comparison, uint32_t count) const {
    return Binding{.Name = std::move(name), .Kind = Resource::Sampler, .Set = Key.Set, .Slot = Key.Slot, .Count = count, .Comparison = comparison};
}

Binding SampledTexture2D::Bind(std::string name, uint32_t count) const {
    return Binding{.Name = std::move(name), .Kind = Resource::Texture, .Set = Key.Set, .Slot = Key.Slot, .Count = count, .Shape = ImageShape::Plane};
}

lc::Var<lc::float4> SampledTexture2D::Sample(SamplerHandle sampler, lc::Expr<lc::float2> uv) const {
    return Sample2DCall()(Key.Set, Key.Slot, sampler.Key.Set, sampler.Key.Slot, uv.x, uv.y);
}

lc::Var<lc::float4> SampledTexture2D::SampleLevel(SamplerHandle sampler, lc::Expr<lc::float2> uv, Real lod) const {
    return SampleLevel2DCall()(Key.Set, Key.Slot, sampler.Key.Set, sampler.Key.Slot, uv.x, uv.y, lod);
}

lc::Var<lc::float4> SampledTexture2D::SampleGrad(SamplerHandle sampler, lc::Expr<lc::float2> uv, lc::Expr<lc::float2> ddx, lc::Expr<lc::float2> ddy) const {
    return SampleGrad2DCall()(Key.Set, Key.Slot, sampler.Key.Set, sampler.Key.Slot, uv.x, uv.y, ddx.x, ddx.y, ddy.x, ddy.y);
}

Binding SampledTexture2DArray::Bind(std::string name, bool comparison, uint32_t count) const {
    return Binding{.Name = std::move(name), .Kind = Resource::Texture, .Set = Key.Set, .Slot = Key.Slot, .Count = count, .Shape = ImageShape::Array, .Comparison = comparison};
}

Float SampledTexture2DArray::SampleCmp(SamplerHandle sampler, lc::Expr<lc::float2> uv, Real layer, Real compareValue) const {
    return SampleCmp2DArrayCall()(Key.Set, Key.Slot, sampler.Key.Set, sampler.Key.Slot, uv.x, uv.y, layer, compareValue);
}

Binding TexelBufferHandle::Bind(std::string name, Scalar component, uint32_t count) const {
    return Binding{.Name = std::move(name), .Kind = Resource::Texel, .Set = Key.Set, .Slot = Key.Slot, .Count = count, .UnsignedImage = component == Scalar::Unsigned, .Component = component};
}

lc::Var<lc::float4> TexelBufferHandle::Load(lc::Expr<int32_t> index) const {
    return LoadTexelCall()(Key.Set, Key.Slot, index);
}

Binding SubpassInputHandle::Bind(std::string name, uint32_t attachmentIndex) const {
    return Binding{.Name = std::move(name), .Kind = Resource::Texture, .Set = Key.Set, .Slot = Key.Slot, .Count = 1, .Attachment = attachmentIndex};
}

lc::Var<lc::float4> SubpassInputHandle::Load() const {
    return LoadSubpassCall()(Key.Set, Key.Slot);
}

lc::Attribute SemanticAttribute(const char* name) {
    return lc::Attribute{luisa::string{"semantic"}, luisa::string{name}};
}

const lc::Type* ViewType(const Binding& b) {
    if (b.Attachment) return lc::Type::custom("SubpassInputView");
    switch (b.Kind) {
        case Resource::Uniform:
        case Resource::Push: return lc::Type::custom("CBufferView");
        case Resource::Raw: return lc::Type::custom(b.Count == 1 ? "RawBufferView" : "RawBufferArrayView");
        case Resource::Texel: return lc::Type::custom("TexelBufferView");
        case Resource::Sampler: return lc::Type::custom("SamplerView");
        case Resource::Texture:
            if (b.Shape == ImageShape::Cube) return lc::Type::custom("TexCubeView");
            return lc::Type::custom(b.Shape == ImageShape::Array ? "Tex2DArrayView" : "Tex2DView");
    }
    return nullptr;
}

uint32_t ScalarTypeSize(const lc::Type* type) {
    if (type->is_bool() || type->is_int32() || type->is_uint32() || type->is_float32()) return 4;
    if (type->is_int64() || type->is_uint64() || type->is_float64()) return 8;
    if (type->is_int16() || type->is_uint16() || type->is_float16()) return 2;
    if (type->is_int8() || type->is_uint8()) return 1;
    throw std::invalid_argument("Unsupported scalar type size");
}

uint32_t LayoutTypeAlignment(const lc::Type* type) {
    if (type->is_scalar()) return ScalarTypeSize(type);
    if (type->is_vector()) return uint32_t(type->alignment());
    if (type->is_matrix()) return uint32_t(lc::Type::vector(lc::Type::of<float>(), type->dimension())->size());
    if (type->is_array()) return LayoutTypeAlignment(type->element());
    if (type->is_structure()) {
        uint32_t align = 1;
        for (const auto* member : type->members()) align = std::max(align, LayoutTypeAlignment(member));
        return align;
    }
    return uint32_t(type->alignment());
}

uint32_t LayoutTypeSize(const lc::Type* type) {
    if (type->is_scalar()) return ScalarTypeSize(type);
    if (type->is_vector()) return uint32_t(type->size());
    if (type->is_matrix()) return uint32_t(type->size());
    if (type->is_array()) return LayoutElementStride(type) * type->dimension();
    if (type->is_structure()) {
        uint32_t cursor = 0;
        uint32_t align = 1;
        for (const auto* member : type->members()) {
            const uint32_t ma = LayoutTypeAlignment(member);
            align = std::max(align, ma);
            cursor = AlignUp(cursor, ma) + LayoutTypeSize(member);
        }
        return AlignUp(cursor, align);
    }
    return uint32_t(type->size());
}

uint32_t LayoutMemberOffset(const lc::Type* structType, size_t memberIndex) {
    if (!structType->is_structure() || memberIndex >= structType->members().size()) {
        throw std::invalid_argument("Invalid struct member index");
    }
    uint32_t cursor = 0;
    for (size_t i = 0; i <= memberIndex; ++i) {
        const auto* member = structType->members()[i];
        cursor = AlignUp(cursor, LayoutTypeAlignment(member));
        if (i == memberIndex) return cursor;
        cursor += LayoutTypeSize(member);
    }
    return cursor;
}

uint32_t LayoutElementStride(const lc::Type* type) {
    if (type->is_array()) return AlignUp(LayoutTypeSize(type->element()), LayoutTypeAlignment(type->element()));
    if (type->is_vector()) return ScalarTypeSize(type->element());
    if (type->is_matrix()) return uint32_t(lc::Type::vector(lc::Type::of<float>(), type->dimension())->size());
    throw std::invalid_argument("Type has no element stride");
}

Scalar TypeScalar(const lc::Type* type) {
    if (!type) throw std::invalid_argument("Null XIR scalar type");
    if (type->is_vector() || type->is_array() || type->is_matrix() || type->is_texture() || type->is_buffer()) {
        return TypeScalar(type->element());
    }
    if (type->is_bool()) return Scalar::Boolean;
    if (type->is_float32() || type->is_float16() || type->is_float64()) return Scalar::Float;
    if (type->is_int32() || type->is_int16() || type->is_int8() || type->is_int64()) return Scalar::Signed;
    if (type->is_uint32() || type->is_uint16() || type->is_uint8() || type->is_uint64()) return Scalar::Unsigned;
    throw std::invalid_argument("Unsupported XIR scalar type");
}

uint32_t TypeWidth(const lc::Type* type) {
    if (type->is_scalar()) return 1;
    if (type->is_vector()) return type->dimension();
    throw std::invalid_argument("Unsupported varying or attribute width");
}

ResolvedStage ResolveStageInterface(const NativeStageSpec& spec, const lc::xir::FunctionDefinition& entry, bool d3d) {
    ResolvedStage stage{};
    stage.Compute = spec.Compute;
    stage.Pixel = spec.Pixel;
    stage.PreciseMath = spec.PreciseMath && !spec.Pixel && !spec.Compute;
    if (spec.Compute) {
        if (entry.derived_function_tag() != lc::xir::DerivedFunctionTag::KERNEL) {
            throw std::invalid_argument("Compute stage requires KernelFunction");
        }
        const auto size = static_cast<const lc::xir::KernelFunction&>(entry).block_size();
        stage.BlockSize = {size.x, size.y, size.z};
    } else if (entry.derived_function_tag() != lc::xir::DerivedFunctionTag::RASTER_STAGE) {
        throw std::invalid_argument("Raster stage requires RasterStageFunction");
    }

    auto registerBinding = [&](const Binding& binding) -> uint32_t {
        if (!ViewType(binding) || !binding.Count || binding.Set >= 4 ||
            (binding.Writable && binding.Kind != Resource::Raw && binding.Kind != Resource::Texture) ||
            (binding.Attachment && (!stage.Pixel || d3d || binding.Kind != Resource::Texture))) {
            throw std::invalid_argument("Invalid resource binding: " + binding.Name);
        }
        const BindingKey key{binding.Set, binding.Slot};
        if (stage.ExtBindings.contains(key)) {
            throw std::invalid_argument("Duplicate (Set, Slot) binding: " + binding.Name);
        }
        const uint32_t index = uint32_t(stage.Resources.size());
        stage.Resources.push_back(binding);
        stage.ExtBindings.emplace(key, index);
        return index;
    };

    for (const auto& extra : spec.ExtraResources) {
        (void)registerBinding(extra);
    }

    std::vector<const lc::xir::Argument*> args;
    for (const auto* arg : entry.arguments()) args.push_back(arg);

    size_t paramStart = 0;
    if (!spec.Compute && spec.HasStageInput) {
        if (args.empty() || !args[0]->is_value()) {
            throw std::invalid_argument("Raster stage missing value stage input parameter");
        }
        stage.StageInputArg = args[0];
        paramStart = 1;
        const auto* inputType = args[0]->type();
        if (!inputType->is_structure()) {
            throw std::invalid_argument("Raster stage input must be a LUISA_STRUCT");
        }
        const auto members = inputType->members();
        const auto attrs = inputType->member_attributes();
        uint32_t nextLoc = 0;
        for (size_t i = 0; i < members.size(); ++i) {
            const auto* member = members[i];
            uint32_t loc = UINT32_MAX;
            Interpolation mode = Interpolation::Linear;
            if (i < attrs.size()) {
                const auto& attr = attrs[i];
                if (attr.key == "position") {
                    loc = spec.Pixel ? FragCoord : Position;
                    mode = Interpolation::LinearNoperspective;
                } else if (attr.key == "semantic") {
                    loc = ParseSemanticLocation(std::string_view{attr.value.data(), attr.value.size()}, UINT32_MAX);
                    if (spec.Pixel && loc == Position) loc = FragCoord;
                    if (loc == FragCoord || loc == Position) mode = Interpolation::LinearNoperspective;
                } else if (attr.key == lc::raster_interpolation_attribute_key) {
                    mode = ParseInterpolation(attr);
                }
            }
            if (loc == UINT32_MAX) {
                if (spec.Pixel && i == 0 && member->is_float32_vector() && member->dimension() == 4) {
                    loc = FragCoord;
                    mode = Interpolation::LinearNoperspective;
                } else {
                    loc = nextLoc++;
                }
            }
            const auto comp = TypeScalar(member);
            if (spec.Pixel && comp != Scalar::Float) mode = Interpolation::Constant;
            stage.Inputs.push_back({loc, TypeWidth(member), comp, mode});
            stage.InputMemberToLocation.emplace(uint32_t(i), loc);
        }
    }

    if (!spec.Compute && entry.type()) {
        const auto* retType = entry.type();
        if (retType->is_vector() && retType->is_float32_vector() && retType->dimension() == 4) {
            const uint32_t loc = spec.Pixel ? 0u : Position;
            stage.Outputs.push_back({loc, 4u, Scalar::Float, Interpolation::Linear});
            stage.OutputMemberToLocation.emplace(0u, loc);
        } else if (retType->is_structure()) {
            const auto members = retType->members();
            const auto attrs = retType->member_attributes();
            uint32_t nextLoc = 0;
            for (size_t i = 0; i < members.size(); ++i) {
                const auto* member = members[i];
                uint32_t loc = UINT32_MAX;
                Interpolation mode = Interpolation::Linear;
                if (i < attrs.size()) {
                    const auto& attr = attrs[i];
                    if (attr.key == "position") {
                        loc = Position;
                        mode = Interpolation::LinearNoperspective;
                    } else if (attr.key == "semantic") {
                        loc = ParseSemanticLocation(std::string_view{attr.value.data(), attr.value.size()}, UINT32_MAX);
                    } else if (attr.key == lc::raster_interpolation_attribute_key) {
                        mode = ParseInterpolation(attr);
                    }
                }
                if (loc == UINT32_MAX) {
                    if (!spec.Pixel && i == 0 && member->is_float32_vector() && member->dimension() == 4) {
                        loc = Position;
                        mode = Interpolation::LinearNoperspective;
                    } else {
                        loc = nextLoc++;
                    }
                }
                stage.Outputs.push_back({loc, TypeWidth(member), TypeScalar(member), mode});
                stage.OutputMemberToLocation.emplace(uint32_t(i), loc);
            }
        } else {
            throw std::invalid_argument("Unsupported raster stage return type");
        }
    }

    const size_t paramCount = args.size() - paramStart;
    if (paramCount != spec.Bindings.size()) {
        throw std::invalid_argument("Stage binding count mismatch: expected " + std::to_string(paramCount) +
                                    ", got " + std::to_string(spec.Bindings.size()));
    }
    for (size_t i = 0; i < paramCount; ++i) {
        const auto* arg = args[paramStart + i];
        const auto& desc = spec.Bindings[i];
        Binding binding{};
        binding.Name = desc.Name;
        binding.Set = desc.Set;
        binding.Slot = desc.Slot;
        binding.Count = desc.Count;
        binding.Writable = desc.Writable;
        const auto* type = arg->type();
        if (arg->is_value()) {
            const uint32_t bytes = AlignUp(LayoutTypeSize(type), 16);
            if (!bytes) throw std::invalid_argument("Empty constant block: " + desc.Name);
            binding.Kind = desc.PushConstant ? Resource::Push : Resource::Uniform;
            binding.Bytes = bytes;
        } else if (arg->is_resource()) {
            if (type->is_buffer()) {
                binding.Kind = Resource::Raw;
                const auto* elem = type->element();
                if (!elem || elem->is_custom() || elem->is_uint8() || elem->is_int8()) {
                    binding.ElementStride = 0;
                } else {
                    binding.ElementStride = LayoutTypeSize(elem);
                }
            } else if (type->is_texture()) {
                if (type->dimension() != 2) throw std::invalid_argument("Only 2D textures are currently supported in native XIR bindings");
                binding.Kind = Resource::Texture;
                binding.Shape = ImageShape::Plane;
                binding.Component = TypeScalar(type->element());
                binding.UnsignedImage = binding.Component == Scalar::Unsigned;
            } else {
                throw std::invalid_argument("Unsupported native resource parameter: " + desc.Name);
            }
        } else {
            throw std::invalid_argument("Unsupported reference parameter in stage entry: " + desc.Name);
        }
        const uint32_t resourceIndex = registerBinding(binding);
        stage.ArgBindings.emplace(arg, resourceIndex);
    }
    return stage;
}

}  // namespace luciora::compiler
