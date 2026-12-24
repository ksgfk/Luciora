#include <luciora/shader/dsl_rhi_intrinsics.h>
#include <algorithm>
#include <map>
#include <mutex>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace luciora::compiler {
namespace {
constexpr uint32_t AlignUp(uint32_t value, uint32_t align) {
    return align <= 1 ? value : ((value + align - 1) / align) * align;
}

using BindingKeyTuple = std::tuple<
    std::string,
    uint32_t,
    uint32_t,
    uint32_t,
    uint32_t,
    uint32_t,
    bool,
    uint32_t,
    uint32_t,
    bool,
    bool,
    bool,
    uint32_t,
    uint32_t>;

BindingKeyTuple MakeTuple(const Binding& b) {
    return {
        b.Name,
        uint32_t(b.Kind),
        b.Set,
        b.Slot,
        b.Count,
        b.Bytes,
        b.Attachment.has_value(),
        b.Attachment.value_or(0u),
        uint32_t(b.Shape),
        b.Comparison,
        b.Writable,
        b.UnsignedImage,
        uint32_t(b.Component),
        b.ElementStride,
    };
}

struct BindingRegistry {
    std::mutex Mutex;
    std::map<BindingKeyTuple, uint64_t> ByDesc;
    std::map<uint64_t, Binding> ByToken;
    uint64_t NextToken{0x4C55434900000001ull};
};

BindingRegistry& Registry() {
    static BindingRegistry registry;
    return registry;
}

const lc::Type* ScalarAstType(Scalar s) {
    switch (s) {
        case Scalar::Float: return lc::Type::of<float>();
        case Scalar::Signed: return lc::Type::of<int32_t>();
        case Scalar::Unsigned: return lc::Type::of<uint32_t>();
        case Scalar::Boolean: return lc::Type::of<bool>();
    }
    throw std::invalid_argument("Unsupported RHI scalar type");
}

const char* ComponentSuffix(Scalar s) {
    switch (s) {
        case Scalar::Float: return "";
        case Scalar::Signed: return "_i";
        case Scalar::Unsigned: return "_u";
        case Scalar::Boolean: return "_b";
    }
    return "";
}

lc::detail::FunctionBuilder* ActiveBuilder() {
    auto* fb = lc::detail::FunctionBuilder::current();
    if (!fb) throw std::logic_error("RHI resource handle accessed outside shader definition");
    return fb;
}

luisa::shared_ptr<const lc::ExternalFunction> GetExternal(
    const std::string& name,
    const lc::Type* retType,
    std::initializer_list<const lc::Type*> argTypes) {
    static std::mutex mutex;
    static std::map<std::string, luisa::shared_ptr<const lc::ExternalFunction>> cache;
    std::lock_guard lock(mutex);
    if (auto it = cache.find(name); it != cache.end()) return it->second;
    luisa::vector<const lc::Type*> types;
    luisa::vector<lc::Usage> usages;
    types.reserve(argTypes.size());
    usages.reserve(argTypes.size());
    for (const auto* t : argTypes) {
        types.emplace_back(t);
        usages.emplace_back(lc::Usage::READ);
    }
    auto fn = luisa::make_shared<lc::ExternalFunction>(
        luisa::string{name.c_str(), name.size()},
        retType,
        std::move(types),
        std::move(usages));
    cache.emplace(name, fn);
    return fn;
}

const lc::Expression* CallExternal(
    const lc::Type* retType,
    luisa::shared_ptr<const lc::ExternalFunction> fn,
    std::initializer_list<const lc::Expression*> args) {
    luisa::vector<const lc::Expression*> list;
    list.reserve(args.size());
    for (const auto* arg : args) list.emplace_back(arg);
    return ActiveBuilder()->call(retType, std::move(fn), list);
}

const lc::RefExpr* BindBuffer(uint64_t token, const lc::Type* elemType, uint32_t sizeBytes) {
    return ActiveBuilder()->buffer_binding(lc::Type::buffer(elemType), token, 0u, sizeBytes);
}

const lc::RefExpr* BindByteBuffer(uint64_t token) {
    return ActiveBuilder()->buffer_binding(lc::Type::buffer(nullptr), token, 0u, 0u);
}

const lc::RefExpr* BindTexture2D(uint64_t token, const lc::Type* elemType) {
    return ActiveBuilder()->texture_binding(lc::Type::texture(elemType, 2u), token, 0u);
}

const lc::RefExpr* BindSampler(uint64_t token) {
    return ActiveBuilder()->buffer_binding(lc::Type::buffer(lc::Type::of<uint32_t>()), token, 0u, 4u);
}

}  // namespace

namespace detail {

const lc::Expression* UniformReadExpr(uint64_t token, const lc::Type* elemType, uint32_t bytes) {
    auto* fb = ActiveBuilder();
    const auto* ref = BindBuffer(token, elemType, bytes);
    const auto* zero = fb->literal(lc::Type::of<uint32_t>(), uint32_t{0u});
    return fb->call(elemType, lc::CallOp::BUFFER_READ, {ref, zero});
}

const lc::Expression* ByteBufferReadExpr(uint64_t token, const lc::Expression* byteOffset, const lc::Type* elemType, bool isVolatile) {
    auto* fb = ActiveBuilder();
    const auto* ref = BindByteBuffer(token);
    const auto op = isVolatile ? lc::CallOp::BYTE_BUFFER_VOLATILE_READ : lc::CallOp::BYTE_BUFFER_READ;
    return fb->call(elemType, op, {ref, byteOffset});
}

void ByteBufferWriteExpr(uint64_t token, const lc::Expression* byteOffset, const lc::Expression* value, bool isVolatile) {
    auto* fb = ActiveBuilder();
    const auto* ref = BindByteBuffer(token);
    const auto op = isVolatile ? lc::CallOp::BYTE_BUFFER_VOLATILE_WRITE : lc::CallOp::BYTE_BUFFER_WRITE;
    fb->call(op, {ref, byteOffset, value});
}

const lc::Expression* ByteBufferSizeExpr(uint64_t token) {
    auto* fb = ActiveBuilder();
    const auto* ref = BindByteBuffer(token);
    return fb->call(lc::Type::of<uint32_t>(), lc::CallOp::BYTE_BUFFER_SIZE, {ref});
}

const lc::Expression* StructuredBufferReadExpr(uint64_t token, const lc::Type* elemType, const lc::Expression* index, bool isVolatile) {
    auto* fb = ActiveBuilder();
    const auto* ref = BindBuffer(token, elemType, 0u);
    const auto op = isVolatile ? lc::CallOp::BUFFER_VOLATILE_READ : lc::CallOp::BUFFER_READ;
    return fb->call(elemType, op, {ref, index});
}

void StructuredBufferWriteExpr(uint64_t token, const lc::Type* elemType, const lc::Expression* index, const lc::Expression* value, bool isVolatile) {
    auto* fb = ActiveBuilder();
    const auto* ref = BindBuffer(token, elemType, 0u);
    const auto op = isVolatile ? lc::CallOp::BUFFER_VOLATILE_WRITE : lc::CallOp::BUFFER_WRITE;
    fb->call(op, {ref, index, value});
}

const lc::Expression* StructuredBufferSizeExpr(uint64_t token, const lc::Type* elemType) {
    auto* fb = ActiveBuilder();
    const auto* ref = BindBuffer(token, elemType, 0u);
    return fb->call(lc::Type::of<uint32_t>(), lc::CallOp::BUFFER_SIZE, {ref});
}

const lc::Expression* StructuredBufferAtomicExpr(uint64_t token, const lc::Type* elemType, lc::CallOp op,
                                                 const lc::Expression* index, std::span<const lc::Expression* const> operands) {
    auto* fb = ActiveBuilder();
    const auto* ref = BindBuffer(token, elemType, 0u);
    luisa::vector<const lc::Expression*> args;
    args.reserve(2u + operands.size());
    args.emplace_back(ref);
    args.emplace_back(index);
    for (const auto* operand : operands) args.emplace_back(operand);
    return fb->call(elemType, op, args);
}

const lc::Expression* Image2DReadExpr(uint64_t token, const lc::Type* elemType, const lc::Expression* coord) {
    auto* fb = ActiveBuilder();
    const auto* ref = BindTexture2D(token, elemType);
    return fb->call(lc::Type::vector(elemType, 4u), lc::CallOp::TEXTURE_READ, {ref, coord});
}

void Image2DWriteExpr(uint64_t token, const lc::Type* elemType, const lc::Expression* coord, const lc::Expression* value) {
    auto* fb = ActiveBuilder();
    const auto* ref = BindTexture2D(token, elemType);
    fb->call(lc::CallOp::TEXTURE_WRITE, {ref, coord, value});
}

const lc::Expression* Image2DSizeExpr(uint64_t token, const lc::Type* elemType) {
    auto* fb = ActiveBuilder();
    const auto* ref = BindTexture2D(token, elemType);
    return fb->call(lc::Type::of<lc::uint2>(), lc::CallOp::TEXTURE_SIZE, {ref});
}

const lc::Expression* Sample2DExpr(uint64_t texToken, Scalar texComp, uint64_t smpToken, const lc::Expression* u, const lc::Expression* v) {
    const auto* scalar = ScalarAstType(texComp);
    const auto* texType = lc::Type::texture(scalar, 2u);
    const auto* smpType = lc::Type::buffer(lc::Type::of<uint32_t>());
    const auto* retType = lc::Type::of<lc::float4>();
    auto fn = GetExternal(std::string{"luciora_sample2d"} + ComponentSuffix(texComp), retType,
                          {texType, smpType, lc::Type::of<float>(), lc::Type::of<float>()});
    const auto* texRef = BindTexture2D(texToken, scalar);
    const auto* smpRef = BindSampler(smpToken);
    return CallExternal(retType, std::move(fn), {texRef, smpRef, u, v});
}

const lc::Expression* Sample2DLevelExpr(uint64_t texToken, Scalar texComp, uint64_t smpToken, const lc::Expression* u, const lc::Expression* v, const lc::Expression* lod) {
    const auto* scalar = ScalarAstType(texComp);
    const auto* texType = lc::Type::texture(scalar, 2u);
    const auto* smpType = lc::Type::buffer(lc::Type::of<uint32_t>());
    const auto* retType = lc::Type::of<lc::float4>();
    auto fn = GetExternal(std::string{"luciora_sample2d_level"} + ComponentSuffix(texComp), retType,
                          {texType, smpType, lc::Type::of<float>(), lc::Type::of<float>(), lc::Type::of<float>()});
    const auto* texRef = BindTexture2D(texToken, scalar);
    const auto* smpRef = BindSampler(smpToken);
    return CallExternal(retType, std::move(fn), {texRef, smpRef, u, v, lod});
}

const lc::Expression* Sample2DGradExpr(uint64_t texToken, Scalar texComp, uint64_t smpToken, const lc::Expression* u, const lc::Expression* v,
                                       const lc::Expression* ddxX, const lc::Expression* ddxY, const lc::Expression* ddyX, const lc::Expression* ddyY) {
    const auto* scalar = ScalarAstType(texComp);
    const auto* texType = lc::Type::texture(scalar, 2u);
    const auto* smpType = lc::Type::buffer(lc::Type::of<uint32_t>());
    const auto* retType = lc::Type::of<lc::float4>();
    const auto* f = lc::Type::of<float>();
    auto fn = GetExternal(std::string{"luciora_sample2d_grad"} + ComponentSuffix(texComp), retType,
                          {texType, smpType, f, f, f, f, f, f});
    const auto* texRef = BindTexture2D(texToken, scalar);
    const auto* smpRef = BindSampler(smpToken);
    return CallExternal(retType, std::move(fn), {texRef, smpRef, u, v, ddxX, ddxY, ddyX, ddyY});
}

const lc::Expression* Sample2DCmpExpr(uint64_t texToken, Scalar texComp, uint64_t smpToken, const lc::Expression* u, const lc::Expression* v,
                                      const lc::Expression* layer, const lc::Expression* compareValue) {
    const auto* scalar = ScalarAstType(texComp);
    const auto* texType = lc::Type::texture(scalar, 2u);
    const auto* smpType = lc::Type::buffer(lc::Type::of<uint32_t>());
    const auto* f = lc::Type::of<float>();
    auto fn = GetExternal(std::string{"luciora_sample2d_cmp"} + ComponentSuffix(texComp), f,
                          {texType, smpType, f, f, f, f});
    const auto* texRef = BindTexture2D(texToken, scalar);
    const auto* smpRef = BindSampler(smpToken);
    return CallExternal(f, std::move(fn), {texRef, smpRef, u, v, layer, compareValue});
}

const lc::Expression* SampleCubeExpr(uint64_t texToken, Scalar texComp, uint64_t smpToken, const lc::Expression* dx, const lc::Expression* dy, const lc::Expression* dz) {
    const auto* scalar = ScalarAstType(texComp);
    const auto* texType = lc::Type::texture(scalar, 2u);
    const auto* smpType = lc::Type::buffer(lc::Type::of<uint32_t>());
    const auto* retType = lc::Type::of<lc::float4>();
    const auto* f = lc::Type::of<float>();
    auto fn = GetExternal(std::string{"luciora_samplecube"} + ComponentSuffix(texComp), retType,
                          {texType, smpType, f, f, f});
    const auto* texRef = BindTexture2D(texToken, scalar);
    const auto* smpRef = BindSampler(smpToken);
    return CallExternal(retType, std::move(fn), {texRef, smpRef, dx, dy, dz});
}

const lc::Expression* SampleCubeLevelExpr(uint64_t texToken, Scalar texComp, uint64_t smpToken, const lc::Expression* dx, const lc::Expression* dy, const lc::Expression* dz,
                                          const lc::Expression* lod) {
    const auto* scalar = ScalarAstType(texComp);
    const auto* texType = lc::Type::texture(scalar, 2u);
    const auto* smpType = lc::Type::buffer(lc::Type::of<uint32_t>());
    const auto* retType = lc::Type::of<lc::float4>();
    const auto* f = lc::Type::of<float>();
    auto fn = GetExternal(std::string{"luciora_samplecube_level"} + ComponentSuffix(texComp), retType,
                          {texType, smpType, f, f, f, f});
    const auto* texRef = BindTexture2D(texToken, scalar);
    const auto* smpRef = BindSampler(smpToken);
    return CallExternal(retType, std::move(fn), {texRef, smpRef, dx, dy, dz, lod});
}

const lc::Expression* LoadTexelExpr(uint64_t token, Scalar component, const lc::Expression* index) {
    const auto* scalar = ScalarAstType(component);
    const auto* bufType = lc::Type::buffer(scalar);
    const auto* retType = lc::Type::of<lc::float4>();
    auto fn = GetExternal(std::string{"luciora_load_texel"} + ComponentSuffix(component), retType,
                          {bufType, lc::Type::of<int32_t>()});
    const auto* bufRef = BindBuffer(token, scalar, 0u);
    return CallExternal(retType, std::move(fn), {bufRef, index});
}

const lc::Expression* LoadSubpassExpr(uint64_t token, Scalar component) {
    const auto* scalar = ScalarAstType(component);
    const auto* texType = lc::Type::texture(scalar, 2u);
    const auto* retType = lc::Type::of<lc::float4>();
    auto fn = GetExternal(std::string{"luciora_load_subpass"} + ComponentSuffix(component), retType,
                          {texType});
    const auto* texRef = BindTexture2D(token, scalar);
    return CallExternal(retType, std::move(fn), {texRef});
}

}  // namespace detail

uint64_t RegisterRhiBinding(const Binding& binding) {
    if (!ViewType(binding) || binding.Name.empty() || binding.Count != 1u || binding.Set >= 4 ||
        (binding.Writable && binding.Kind != Resource::Raw && binding.Kind != Resource::Texture) ||
        (binding.Attachment && binding.Kind != Resource::Texture)) {
        throw std::invalid_argument("Invalid RHI resource handle descriptor: " + binding.Name);
    }
    auto& registry = Registry();
    std::lock_guard lock(registry.Mutex);
    const auto key = MakeTuple(binding);
    if (auto it = registry.ByDesc.find(key); it != registry.ByDesc.end()) return it->second;
    const uint64_t token = registry.NextToken++;
    registry.ByDesc.emplace(key, token);
    registry.ByToken.emplace(token, binding);
    return token;
}

std::optional<Binding> LookupRhiBinding(uint64_t token) {
    auto& registry = Registry();
    std::lock_guard lock(registry.Mutex);
    if (auto it = registry.ByToken.find(token); it != registry.ByToken.end()) return it->second;
    return std::nullopt;
}

const Binding& RhiResourceHandle::GetBinding() const noexcept { return Desc; }

BindingKey RhiResourceHandle::Key() const noexcept { return {Set, Slot}; }

RhiResourceHandle::RhiResourceHandle(Binding desc)
    : Set(desc.Set), Slot(desc.Slot), Name(desc.Name), Desc(std::move(desc)), Token(RegisterRhiBinding(Desc)) {}

RhiStageOptions& RhiStageOptions::Reserve(const RhiResourceHandle& handle) {
    ReservedBindings.push_back(handle.GetBinding());
    return *this;
}

RhiByteBuffer::RhiByteBuffer(uint32_t set, uint32_t slot, std::string name)
    : RhiResourceHandle(Binding{
          .Name = std::move(name),
          .Kind = Resource::Raw,
          .Set = set,
          .Slot = slot,
          .Count = 1,
          .Writable = false,
          .ElementStride = 0}) {}

UInt RhiByteBuffer::SizeBytes() const {
    return lc::def<uint32_t>(detail::ByteBufferSizeExpr(Token));
}

RhiRWByteBuffer::RhiRWByteBuffer(uint32_t set, uint32_t slot, std::string name)
    : RhiResourceHandle(Binding{
          .Name = std::move(name),
          .Kind = Resource::Raw,
          .Set = set,
          .Slot = slot,
          .Count = 1,
          .Writable = true,
          .ElementStride = 0}) {}

UInt RhiRWByteBuffer::SizeBytes() const {
    return lc::def<uint32_t>(detail::ByteBufferSizeExpr(Token));
}

RhiTexelBuffer::RhiTexelBuffer(uint32_t set, uint32_t slot, std::string name, Scalar component)
    : RhiResourceHandle(Binding{
          .Name = std::move(name),
          .Kind = Resource::Texel,
          .Set = set,
          .Slot = slot,
          .Count = 1,
          .UnsignedImage = component == Scalar::Unsigned,
          .Component = component}) {}

Float4 RhiTexelBuffer::Load(lc::Expr<int32_t> index) const {
    return lc::def<lc::float4>(detail::LoadTexelExpr(Token, Desc.Component, index.expression()));
}

RhiSampler::RhiSampler(uint32_t set, uint32_t slot, std::string name)
    : RhiResourceHandle(Binding{
          .Name = std::move(name),
          .Kind = Resource::Sampler,
          .Set = set,
          .Slot = slot,
          .Count = 1,
          .Comparison = false}) {}

RhiComparisonSampler::RhiComparisonSampler(uint32_t set, uint32_t slot, std::string name)
    : RhiResourceHandle(Binding{
          .Name = std::move(name),
          .Kind = Resource::Sampler,
          .Set = set,
          .Slot = slot,
          .Count = 1,
          .Comparison = true}) {}

RhiSampledTexture2D::RhiSampledTexture2D(uint32_t set, uint32_t slot, std::string name, Scalar component)
    : RhiResourceHandle(Binding{
          .Name = std::move(name),
          .Kind = Resource::Texture,
          .Set = set,
          .Slot = slot,
          .Count = 1,
          .Shape = ImageShape::Plane,
          .UnsignedImage = component == Scalar::Unsigned,
          .Component = component}) {}

Float4 RhiSampledTexture2D::Sample(const RhiSampler& sampler, lc::Expr<lc::float2> uv) const {
    return lc::def<lc::float4>(detail::Sample2DExpr(Token, Desc.Component, sampler.Token, uv.x.expression(), uv.y.expression()));
}

Float4 RhiSampledTexture2D::SampleLevel(const RhiSampler& sampler, lc::Expr<lc::float2> uv, Real lod) const {
    return lc::def<lc::float4>(detail::Sample2DLevelExpr(Token, Desc.Component, sampler.Token, uv.x.expression(), uv.y.expression(), lod.expression()));
}

Float4 RhiSampledTexture2D::SampleGrad(const RhiSampler& sampler, lc::Expr<lc::float2> uv, lc::Expr<lc::float2> ddx, lc::Expr<lc::float2> ddy) const {
    return lc::def<lc::float4>(detail::Sample2DGradExpr(Token, Desc.Component, sampler.Token, uv.x.expression(), uv.y.expression(),
                                                        ddx.x.expression(), ddx.y.expression(), ddy.x.expression(), ddy.y.expression()));
}

RhiSampledTexture2DArray::RhiSampledTexture2DArray(uint32_t set, uint32_t slot, std::string name, bool comparison, Scalar component)
    : RhiResourceHandle(Binding{
          .Name = std::move(name),
          .Kind = Resource::Texture,
          .Set = set,
          .Slot = slot,
          .Count = 1,
          .Shape = ImageShape::Array,
          .Comparison = comparison,
          .UnsignedImage = component == Scalar::Unsigned,
          .Component = component}) {}

Float RhiSampledTexture2DArray::SampleCmp(const RhiComparisonSampler& sampler, lc::Expr<lc::float2> uv, Real layer, Real compareValue) const {
    return lc::def<float>(detail::Sample2DCmpExpr(Token, Desc.Component, sampler.Token, uv.x.expression(), uv.y.expression(), layer.expression(), compareValue.expression()));
}

RhiSampledTextureCube::RhiSampledTextureCube(uint32_t set, uint32_t slot, std::string name, Scalar component)
    : RhiResourceHandle(Binding{
          .Name = std::move(name),
          .Kind = Resource::Texture,
          .Set = set,
          .Slot = slot,
          .Count = 1,
          .Shape = ImageShape::Cube,
          .UnsignedImage = component == Scalar::Unsigned,
          .Component = component}) {}

Float4 RhiSampledTextureCube::Sample(const RhiSampler& sampler, lc::Expr<lc::float3> dir) const {
    return lc::def<lc::float4>(detail::SampleCubeExpr(Token, Desc.Component, sampler.Token, dir.x.expression(), dir.y.expression(), dir.z.expression()));
}

Float4 RhiSampledTextureCube::SampleLevel(const RhiSampler& sampler, lc::Expr<lc::float3> dir, Real lod) const {
    return lc::def<lc::float4>(detail::SampleCubeLevelExpr(Token, Desc.Component, sampler.Token, dir.x.expression(), dir.y.expression(), dir.z.expression(), lod.expression()));
}

RhiSubpassInput::RhiSubpassInput(uint32_t set, uint32_t slot, std::string name, uint32_t attachmentIndex, Scalar component)
    : RhiResourceHandle(Binding{
          .Name = std::move(name),
          .Kind = Resource::Texture,
          .Set = set,
          .Slot = slot,
          .Count = 1,
          .Attachment = attachmentIndex,
          .UnsignedImage = component == Scalar::Unsigned,
          .Component = component}) {}

Float4 RhiSubpassInput::Load() const {
    return lc::def<lc::float4>(detail::LoadSubpassExpr(Token, Desc.Component));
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

uint32_t AlignedConstantBytes(const lc::Type* type) {
    const uint32_t bytes = AlignUp(LayoutTypeSize(type), 16u);
    if (!bytes) throw std::invalid_argument("Constant block cannot be empty");
    return bytes;
}

}  // namespace luciora::compiler
