#include <raynium/scriptable_renderer.h>

#include <algorithm>
#include <cstring>
#include <utility>
#include <raynium/srp_shader_library.h>

namespace raynium {
namespace {
bool Identifier(std::string_view id) noexcept {
    const auto colon = id.find(':');
    if (!colon || colon == id.npos || colon + 1 == id.size()) return false;
    for (size_t i = 0; i < id.size(); ++i) {
        const char c = id[i];
        if (i != colon && !(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') &&
            c != '_' && c != '-' && c != '.' && !(i > colon && c == '/')) return false;
    }
    return true;
}

bool ReadImagePass(const rn_world_image_pass_desc& in, bool compute, ScriptableRenderPass& pass) {
    if (!in.shader || !Identifier(in.shader) || !in.light_mode || !Identifier(in.light_mode) ||
        !in.variant || !*in.variant || !in.output || !Identifier(in.output) || std::string_view(in.output) == "raynium:depth" || in.reserved ||
        in.input_count > 256 || (in.input_count && !in.inputs)) return false;
    if (compute ? (!in.output_binding || !*in.output_binding || !in.groups_x || !in.groups_y || !in.groups_z)
                : (in.output_binding || in.groups_x || in.groups_y || in.groups_z)) return false;
    if (std::max({in.groups_x, in.groups_y, in.groups_z}) > 65535) return false;
    pass.Event = in.event;
    auto& image = pass.Image.emplace();
    image.Shader = in.shader;
    image.Mode = in.light_mode;
    image.Variant = in.variant;
    image.Output = in.output;
    image.Mask = in.keyword_mask;
    if (compute) {
        image.OutputBinding = in.output_binding;
        image.Groups = {in.groups_x, in.groups_y, in.groups_z};
    }
    for (const auto& arg : std::span(in.inputs, in.input_count)) {
        if (!arg.binding || !*arg.binding || arg.reserved || image.OutputBinding == arg.binding ||
            std::ranges::find(image.Inputs, std::string_view(arg.binding), &WorldImageInput::Binding) != image.Inputs.end()) return false;
        auto& binding = image.Inputs.emplace_back();
        binding.Binding = arg.binding;
        if (arg.texture) {
            if (!Identifier(arg.texture) || arg.constants || arg.constant_bytes || image.Output == arg.texture) return false;
            binding.Texture = arg.texture;
        } else {
            if (!arg.constants || !arg.constant_bytes || arg.constant_bytes > 65536) return false;
            binding.Constants.resize(arg.constant_bytes);
            std::memcpy(binding.Constants.data(), arg.constants, arg.constant_bytes);
        }
    }
    return true;
}
}

WorldRendererRegistry::WorldRendererRegistry() {
    auto& builtin = _vanilla.Passes.emplace_back();
    builtin.Default = true;
    builtin.RecordedVanilla = true;
    _active = &_vanilla;
}

bool WorldRendererRegistry::Register(const rn_world_renderer_desc& desc, const SrpShaderLibrary& shaders) {
    const bool drawsOnly = desc.struct_size == offsetof(rn_world_renderer_desc, pass_stride);
    if ((!drawsOnly && (desc.struct_size != sizeof(desc) || desc.pass_stride != sizeof(rn_world_pass_ref) || desc.reserved)) ||
        !desc.id || !Identifier(desc.id) || _renderers.contains(desc.id) ||
        !desc.passes || !desc.pass_count || desc.pass_count > 4096) return false;
    ScriptableRenderer renderer;
    const bool extendsVanilla = std::string_view(desc.id) == "raynium:vanilla";
    if (extendsVanilla) renderer.Passes = _vanilla.Passes;
    radray::vector<radray::MaterialTag> claimed;
    for (uint32_t index = 0; index < desc.pass_count; ++index) {
        const auto ref = drawsOnly ? rn_world_pass_ref{RN_WORLD_DRAW, 0, reinterpret_cast<const rn_world_draw_pass_desc*>(desc.passes) + index}
                                   : desc.passes[index];
        if (!ref.desc || ref.reserved || ref.kind > RN_WORLD_COMPUTE) return false;
        auto& pass = renderer.Passes.emplace_back();
        if (ref.kind != RN_WORLD_DRAW) {
            if (!ReadImagePass(*static_cast<const rn_world_image_pass_desc*>(ref.desc), ref.kind == RN_WORLD_COMPUTE, pass)) return false;
            continue;
        }
        const auto& in = *static_cast<const rn_world_draw_pass_desc*>(ref.desc);
        const auto count = uint64_t(in.required_count) + in.excluded_count + in.claimed_count;
        if ((in.light_mode && !Identifier(in.light_mode)) || in.default_pass > 1 || in.first_queue > in.last_queue ||
            (count && !in.tags) || count > UINT32_MAX || (in.default_pass && in.claimed_count)) return false;
        pass.Event = in.event;
        pass.Default = in.default_pass != 0;
        if (in.light_mode) pass.LightMode.assign(in.light_mode);
        pass.FirstQueue = in.first_queue;
        pass.LastQueue = in.last_queue;
        pass.LayerMask = in.rendering_layer_mask;
        for (size_t i = 0; i < count; ++i) {
            radray::MaterialTag tag{{in.tags[i].key}, {in.tags[i].value}};
            if (!shaders.HasTag(tag.Key) || !shaders.HasTag(tag.Value)) return false;
            if (i < in.required_count) pass.Required.push_back(tag);
            else if (i < uint64_t(in.required_count) + in.excluded_count) pass.Excluded.push_back(tag);
            else claimed.push_back(tag);
        }
    }
    for (auto& pass : renderer.Passes)
        if (pass.Default) pass.Excluded.insert(pass.Excluded.end(), claimed.begin(), claimed.end());
    std::stable_sort(renderer.Passes.begin(), renderer.Passes.end(), [](const auto& a, const auto& b) { return a.Event < b.Event; });
    auto [entry, inserted] = _renderers.emplace(radray::string(desc.id), std::move(renderer));
    if (inserted && extendsVanilla && _active == &_vanilla) _active = &entry->second;
    return inserted;
}

bool WorldRendererRegistry::SetActive(std::string_view id) {
    const auto found = _renderers.find(id);
    if (found != _renderers.end()) _active = &found->second;
    else if (id == "raynium:vanilla") _active = &_vanilla;
    else return false;
    return true;
}
}  // namespace raynium
