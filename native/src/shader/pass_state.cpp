#include <luciora/shader/pass_state.h>

#include <algorithm>
#include <initializer_list>

#include <yyjson.h>
#include <radray/logger.h>

namespace luciora {
namespace {
std::string_view Text(yyjson_val* value) {
    return yyjson_is_str(value) ? std::string_view{yyjson_get_str(value), yyjson_get_len(value)} : std::string_view{};
}

bool Keys(yyjson_val* obj, std::initializer_list<std::string_view> names) {
    if (!yyjson_is_obj(obj)) return false;
    size_t count = 0;
    for (auto key : names)
        if (yyjson_obj_getn(obj, key.data(), key.size())) ++count;
    return count == yyjson_obj_size(obj);
}

template <class Enum>
bool Choice(yyjson_val* value, std::initializer_list<std::string_view> names, Enum& out) {
    const auto selected = std::ranges::find(names, Text(value));
    if (selected == names.end()) return false;
    out = static_cast<Enum>(selected - names.begin());
    return true;
}

bool Factor(yyjson_val* v, radray::gpu::BlendFactor& result) {
    return Choice(v, {"zero", "one", "src", "one_minus_src", "src_alpha", "one_minus_src_alpha", "dst", "one_minus_dst", "dst_alpha", "one_minus_dst_alpha", "src_alpha_saturated", "constant", "one_minus_constant", "src1", "one_minus_src1", "src1_alpha", "one_minus_src1_alpha"}, result);
}

bool Equation(yyjson_val* v, radray::gpu::BlendComponent& eq) {
    return Keys(v, {"src", "dst", "op"}) && Factor(yyjson_obj_get(v, "src"), eq.Src) && Factor(yyjson_obj_get(v, "dst"), eq.Dst) &&
           (!yyjson_obj_get(v, "op") || Choice(yyjson_obj_get(v, "op"), {"add", "subtract", "reverse_subtract", "min", "max"}, eq.Op));
}

bool Color(yyjson_val* obj, SrpColorState& result) {
    if (auto mask = yyjson_obj_get(obj, "colorWriteMask")) {
        uint32_t bits = 0;
        if (yyjson_is_uint(mask) && yyjson_get_uint(mask) <= 15) {
            bits = uint32_t(yyjson_get_uint(mask));
        } else if (yyjson_is_str(mask)) {
            for (char c : Text(mask)) {
                constexpr std::string_view kChannels = "rgba";
                const auto index = kChannels.find(c);
                if (index == kChannels.npos || (bits & (1u << index))) return false;
                bits |= 1u << index;
            }
        } else
            return false;
        result.WriteMask = radray::gpu::ColorWrite(bits);
    }
    auto blend = yyjson_obj_get(obj, "blend");
    if (!blend) return true;
    result.OverrideBlend = true;
    const auto name = Text(blend);
    if (name == "off" || name == "none" || yyjson_is_false(blend)) return true;
    auto& value = result.Blend.emplace();
    using radray::gpu::BlendFactor;
    using radray::gpu::BlendOperation;
    if (name == "alpha" || name == "premultiplied") {
        value.Alpha = {BlendFactor::One, BlendFactor::OneMinusSrcAlpha, BlendOperation::Add};
        value.Color = value.Alpha;
        if (name == "alpha") value.Color.Src = BlendFactor::SrcAlpha;
    } else if (name == "add" || name == "max" || name == "min") {
        value.Color = {BlendFactor::One, BlendFactor::One, name == "add" ? BlendOperation::Add : name == "max" ? BlendOperation::Max
                                                                                                               : BlendOperation::Min};
        value.Alpha = value.Color;
    } else if (Keys(blend, {"color", "alpha"})) {
        if (!Equation(yyjson_obj_get(blend, "color"), value.Color)) return false;
        if (auto alpha = yyjson_obj_get(blend, "alpha")) {
            if (!Equation(alpha, value.Alpha)) return false;
        } else
            value.Alpha = value.Color;
    } else {
        if (!Equation(blend, value.Color)) return false;
        value.Alpha = value.Color;
    }
    return true;
}

void SetColor(const SrpColorState& state, radray::gpu::ColorTargetState& target) {
    if (state.OverrideBlend) target.Blend = state.Blend;
    if (state.WriteMask) target.WriteMask = *state.WriteMask;
}
}  // namespace

std::optional<SrpPassStateTemplate> SrpPassStateTemplate::Parse(std::string_view text, const radray::shader::ShaderFamilyLayoutDesc& family) {
    SrpPassStateTemplate result;
    if (text == "{}") return result;
    radray::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> doc(yyjson_read(text.data(), text.size(), 0), yyjson_doc_free);
    auto* root = yyjson_doc_get_root(doc.get());
    if (!Keys(root, {"cull", "polygonMode", "depthTest", "depthWrite", "blend", "colorWriteMask", "attachments", "srgbTextures"})) return {};
    if (auto value = yyjson_obj_get(root, "cull"); value && !Choice(value, {"front", "back", "none"}, result._cull.emplace())) return {};
    if (auto value = yyjson_obj_get(root, "polygonMode"); value && !Choice(value, {"fill", "line"}, result._polygon.emplace())) return {};
    if (auto value = yyjson_obj_get(root, "depthTest"); value && !Choice(value, {"never", "less", "equal", "lequal", "greater", "not_equal", "gequal", "always"}, result._test.emplace())) return {};
    if (auto value = yyjson_obj_get(root, "depthWrite")) {
        if (!yyjson_is_bool(value)) return {};
        result._write = yyjson_get_bool(value);
    }
    if (!Color(root, result._color)) return {};
    if (auto list = yyjson_obj_get(root, "attachments")) {
        if (!yyjson_is_arr(list) || yyjson_arr_size(list) > 8) return {};
        auto& slots = result._attachments.emplace();
        for (size_t i = 0; i < yyjson_arr_size(list); ++i) {
            auto slot = yyjson_arr_get(list, i);
            if (!Keys(slot, {"blend", "colorWriteMask"}) || !Color(slot, slots.emplace_back())) return {};
        }
    }
    if (auto list = yyjson_obj_get(root, "srgbTextures")) {
        if (!yyjson_is_arr(list)) return {};
        for (size_t i = 0; i < yyjson_arr_size(list); ++i) {
            auto name = Text(yyjson_arr_get(list, i));
            bool found = false;
            for (const auto& group : family.SharedLayout.Groups) {
                for (const auto& declaration : group.Bindings) {
                    if (declaration.Name != name) continue;
                    const auto& binding = declaration.Binding;
                    if (found || binding.Kind != radray::gpu::BindingKind::Texture ||
                        (binding.Vulkan && binding.Vulkan->InputAttachmentIndex)) return {};
                    const radray::shader::ShaderBindingReference ref{group.GroupSlot, binding.BindingId};
                    if (std::ranges::find(result.SrgbTextures, ref) != result.SrgbTextures.end()) return {};
                    result.SrgbTextures.push_back(ref);
                    found = true;
                }
            }
            if (!found) {
                RADRAY_ERR_LOG("Unknown sRGB texture binding '{}'", name);
                return {};
            }
        }
    }
    return result;
}

bool SrpPassStateTemplate::HasAttachments() const noexcept {
    return _attachments.has_value();
}

bool SrpPassStateTemplate::Accepts(size_t count) const noexcept {
    return !_attachments || _attachments->size() == count;
}

bool SrpPassStateTemplate::Apply(radray::gpu::PrimitiveState& primitive, std::optional<radray::gpu::DepthStencilState>& depth,
                                 std::span<radray::gpu::ColorTargetState> colors) const {
    if (!Accepts(colors.size()) || (!depth && (_test || _write.value_or(false)))) return false;
    if (_cull) primitive.Cull = *_cull;
    if (_polygon) {
        primitive.Poly = *_polygon;
        if (*_polygon == radray::gpu::PolygonMode::Fill) primitive.LineRasterization = radray::gpu::LineRasterizationMode::Default;
    }
    if (depth) {
        if (_test) {
            depth->DepthCompare = *_test;
            depth->DepthTestEnable = true;
        }
        if (_write) {
            depth->DepthWriteEnable = *_write;
            if (*_write && !depth->DepthTestEnable) {
                depth->DepthCompare = radray::gpu::CompareFunction::Always;
                depth->DepthTestEnable = true;
            }
        }
    }
    for (size_t i = 0; i < colors.size(); ++i) {
        SetColor(_color, colors[i]);
        if (_attachments) SetColor((*_attachments)[i], colors[i]);
    }
    return true;
}
}  // namespace luciora
