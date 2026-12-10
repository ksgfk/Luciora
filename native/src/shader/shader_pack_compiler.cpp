#include <luciora/shader/shader_pack_compiler.h>

#include <algorithm>
#include <cstdlib>

#include <yyjson.h>
#include <radray/file.h>
#include <radray/logger.h>
#include <radray/scope_guard.h>
#include <radray/shader/shader_reflector.h>

namespace luciora {
namespace {
bool Error(std::string_view where, std::string_view reason) {
    RADRAY_ERR_LOG("Shader pack compiler [{}]: {}", where, reason);
    return false;
}

std::string_view Text(yyjson_val* value) {
    return yyjson_is_str(value) ? std::string_view{yyjson_get_str(value), yyjson_get_len(value)} : std::string_view{};
}

bool ReadTags(yyjson_val* object, radray::map<radray::string, radray::string>& values) {
    if (!yyjson_is_obj(object)) return false;
    size_t i, count;
    yyjson_val *key, *value;
    yyjson_obj_foreach(object, i, count, key, value) {
        auto name = Text(key), text = Text(value);
        if (name.empty() || text.empty() || name.find('\0') != name.npos || text.find('\0') != text.npos ||
            !values.emplace(radray::string(name), radray::string(text)).second) return false;
    }
    return true;
}

struct VariantSet {
    radray::vector<radray::map<radray::string, radray::string>> StripRules;
    radray::vector<radray::vector<radray::shader::KeywordAssignment>> Kept;

    bool AddRules(yyjson_val* rules, const radray::shader::ShaderContract& contract) {
        if (!rules) return true;
        if (!yyjson_is_arr(rules)) return false;
        for (size_t i = 0; i < yyjson_arr_size(rules); ++i) {
            auto& rule = StripRules.emplace_back();
            if (!ReadTags(yyjson_arr_get(rules, i), rule) || rule.empty()) return false;
            for (const auto& [key, value] : rule) {
                auto group = std::find_if(contract.KeywordGroups.begin(), contract.KeywordGroups.end(), [&](const auto& g) { return g.Name == key; });
                if (group == contract.KeywordGroups.end() || std::find(group->Values.begin(), group->Values.end(), value) == group->Values.end())
                    return false;
            }
        }
        return true;
    }

    bool Expand(const radray::shader::ShaderContract& contract, radray::vector<radray::shader::KeywordAssignment>& assignments) {
        for (const auto& rule : StripRules) {
            const bool stripped = std::all_of(rule.begin(), rule.end(), [&](const auto& pair) {
                return std::any_of(assignments.begin(), assignments.end(), [&](const auto& a) { return a.Name == pair.first && a.Value == pair.second; });
            });
            if (stripped) return true;
        }
        if (assignments.size() == contract.KeywordGroups.size()) {
            if (Kept.size() >= 65536) return false;
            Kept.push_back(assignments);
            return true;
        }
        const auto& group = contract.KeywordGroups[assignments.size()];
        for (const auto& value : group.Values) {
            assignments.push_back({group.Name, value});
            if (!Expand(contract, assignments)) return false;
            assignments.pop_back();
        }
        return true;
    }
};

bool SamePassShader(yyjson_val* left, yyjson_val* right) {
    for (auto field : {"source", "spirv", "stripRules", "pushConstants", "linearWorld"}) {
        auto* a = yyjson_obj_get(left, field);
        auto* b = yyjson_obj_get(right, field);
        if (a != b && (!a || !b || !yyjson_equals(a, b))) return false;
    }
    return true;
}

bool CompileFamily(const radray::shader::Client& compiler, const ShaderPackCompileInput& input, std::string_view sourceName,
                   yyjson_val* descriptor, yyjson_val* pass, SrpShaderPack& pack) {
    if (!radray::shader::IsLogicalSourceName(sourceName)) return Error(sourceName, "expected logical HLSL source path");
    radray::shader::CompileVariantRequest request;
    request.SourceName.assign(sourceName);
    const auto found = std::find_if(input.Sources.begin(), input.Sources.end(), [&](const auto& s) { return s.Name == sourceName; });
    if (found != input.Sources.end()) {
        request.RootSource.assign(found->Source.begin(), found->Source.end());
    } else if (!input.SourceRoot.empty()) {
        auto source = radray::ReadBinaryFile(input.SourceRoot / std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t*>(sourceName.data()), sourceName.size())));
        if (!source) return Error(sourceName, "cannot read source");
        request.RootSource = std::move(*source);
    } else {
        return Error(sourceName, "missing in-memory source");
    }
    if (yyjson_get_bool(yyjson_obj_get(pass, "linearWorld"))) {
        constexpr std::string_view kLinearWorldDefine = "#define LUCIORA_LINEAR_WORLD 1\n";
        const auto prefix = std::as_bytes(std::span{kLinearWorldDefine});
        request.RootSource.insert(request.RootSource.begin(), prefix.begin(), prefix.end());
    }
    auto* spirv = yyjson_obj_get(pass, "spirv");
    if (spirv && (!yyjson_is_obj(spirv) || yyjson_obj_size(spirv) != 2)) return Error(sourceName, "invalid spirv stages");
    request.Targets = spirv ? radray::shader::ShaderTargetMask::DXIL : radray::shader::ShaderTargetMask::All;
    auto discovery = compiler.DiscoverSourceContract({request.SourceName, request.RootSource, {}, request.Targets, request.Policy}, input.IncludePaths);
    if (!discovery.Succeeded()) return Error(sourceName, discovery.Diagnostics);
    const auto& contract = *discovery.Value;
    request.ExpectedContract = contract.Hash;
    if (spirv && !contract.KeywordGroups.empty()) return Error(sourceName, "precompiled stages require a single variant");
    VariantSet variants;
    if (!variants.AddRules(yyjson_obj_get(descriptor, "stripRules"), contract) ||
        !variants.AddRules(yyjson_obj_get(pass, "stripRules"), contract) ||
        !variants.Expand(contract, request.Assignments) || variants.Kept.empty()) return Error(sourceName, "invalid or empty keyword variant set");

    radray::vector<radray::shader::DxilShaderArtifactView> dx;
    radray::vector<radray::shader::SpirvShaderArtifactView> vk;
    radray::vector<radray::shader::ShaderVariantArtifacts> reflected;
    dx.reserve(variants.Kept.size());
    vk.reserve(variants.Kept.size());
    for (auto& keywords : variants.Kept) {
        const uint32_t index = uint32_t(reflected.size());
        request.Assignments = std::move(keywords);
        radray::string variantName;
        for (const auto& kw : request.Assignments) {
            if (!variantName.empty()) variantName += ',';
            variantName += kw.Name + "=" + kw.Value;
        }
        auto& variant = reflected.emplace_back();
        variant.Name = variantName.empty() ? "Default" : std::move(variantName);
        auto compiled = compiler.CompileVariant(request, input.IncludePaths);
        if (!compiled.Succeeded()) return Error(sourceName, compiled.Diagnostics);
        if (spirv) {
            radray::shader::SpirvImportRequest import;
            for (const bool vertex : {true, false}) {
                const auto path = Text(yyjson_obj_get(spirv, vertex ? "vertex" : "pixel"));
                const auto src = std::ranges::find(input.Sources, path, &ShaderSourceInput::Name);
                if (path.empty() || src == input.Sources.end()) return Error(path, "missing precompiled stage");
                import.Stages.push_back({vertex ? radray::shader::ShaderStage::Vertex : radray::shader::ShaderStage::Pixel, {}, src->Source});
            }
            auto lane = compiler.ImportSpirv(import);
            if (!lane.Succeeded()) return Error(sourceName, lane.Diagnostics);
            compiled.Value->push_back(std::move(*lane.Value));
        }
        for (auto& lane : *compiled.Value) {
            radray::shader::WireMetadataEnvelope envelope{};
            auto metadata = std::span<const radray::byte>(lane.Metadata);
            if (metadata.size() < sizeof(envelope) || !radray::shader::DecodeShaderMetadataEnvelope(metadata.first(sizeof(envelope)), envelope))
                return Error(sourceName, "invalid reflection envelope");
            radray::shader::ShaderArtifactDecodeOptions options{lane.Target, envelope.GpuArtifact, radray::shader::kShaderToolchainIdentity};
            if (lane.Target == radray::shader::ShaderTarget::DXIL) {
                if (variant.DXIL) return Error(sourceName, "duplicate DXIL target");
                auto result = radray::shader::DecodeDxilShaderArtifact(metadata, options);
                if (!result.Succeeded()) return Error(sourceName, result.Diagnostics);
                variant.DXIL = &dx.emplace_back(std::move(*result.Value));
            } else {
                if (variant.SPIRV) return Error(sourceName, "duplicate SPIR-V target");
                auto result = radray::shader::DecodeSpirvShaderArtifact(metadata, options);
                if (!result.Succeeded()) return Error(sourceName, result.Diagnostics);
                variant.SPIRV = &vk.emplace_back(std::move(*result.Value));
            }
            for (auto& stage : lane.Stages) {
                pack.Stages.push_back({uint32_t(pack.Families.size()), index, stage.Stage, std::move(stage.EntryPoint), uint32_t(pack.Bytecode.size())});
                pack.Bytecode.push_back({lane.Target, std::move(stage.Bytecode)});
            }
        }
        if (!variant.DXIL || (!spirv && !variant.SPIRV)) return Error(sourceName, "missing compile target");
    }
    radray::shader::ShaderReflectionPolicy policy;
    policy.AllowTargetOnlyBindings = true;
    if (auto push = yyjson_obj_get(pass, "pushConstants")) {
        if (!yyjson_is_arr(push)) return Error(sourceName, "invalid pushConstants");
        for (size_t i = 0; i < yyjson_arr_size(push); ++i) {
            auto name = Text(yyjson_arr_get(push, i));
            if (name.empty()) return Error(sourceName, "empty push constant name");
            bool dxActive = !spirv || dx.front().Generic().FindBinding(name).has_value();
            if (dxActive) policy.PushConstants.push_back({radray::string(name), uint32_t(i), true, false});
        }
    }
    if (spirv) {
        const auto& artifact = dx.front().Generic();
        for (const auto& binding : artifact.Bindings()) {
            const radray::string name(*artifact.GetName(binding.Name));
            if (std::ranges::none_of(policy.PushConstants, [&](const auto& p) { return p.Name == name; }))
                policy.Bindings.push_back({name, binding.Group, binding.Binding, {}});
        }
    }
    auto layout = radray::shader::ReflectShaderFamily(reflected, policy);
    if (!layout.Succeeded()) return Error(sourceName, layout.Diagnostics);
    // Preserve the compiler's public variant indices even when reflection sorted the names.
    radray::map<radray::string, radray::shader::ShaderVariantInterfaceDesc> byName;
    for (auto& v : layout.Value->Variants) {
        auto name = v.Name;
        byName.emplace(std::move(name), std::move(v));
    }
    layout.Value->Variants.clear();
    for (const auto& v : reflected) {
        auto item = byName.find(v.Name);
        if (item == byName.end()) return Error(sourceName, "missing reflected variant");
        layout.Value->Variants.push_back(std::move(item->second));
    }
    pack.Families.push_back(std::move(*layout.Value));
    return true;
}
}  // namespace

bool CompileShaderPack(const radray::shader::Client& compiler, const ShaderPackCompileInput& input, radray::vector<radray::byte>& output) {
    SrpShaderPack pack;
    for (const auto text : input.Descriptors) {
        yyjson_doc* document = yyjson_read(text.data(), text.size(), 0);
        if (!document) return Error(".shader.json", "invalid JSON");
        auto release = radray::MakeScopeGuard([&]() noexcept { yyjson_doc_free(document); });
        auto root = yyjson_doc_get_root(document);
        auto& shader = pack.Shaders.emplace_back();
        shader.Id.assign(Text(yyjson_obj_get(root, "id")));
        auto tags = yyjson_obj_get(root, "tags");
        if (tags && !ReadTags(tags, shader.Tags)) return Error(shader.Id, "invalid tags");
        auto passes = yyjson_obj_get(root, "passes");
        if (shader.Id.empty() || !yyjson_is_arr(passes) || !yyjson_arr_size(passes)) return Error(shader.Id, "missing id or passes");
        for (size_t i = 0; i < yyjson_arr_size(passes); ++i) {
            auto definition = yyjson_arr_get(passes, i);
            auto& pass = shader.Passes.emplace_back();
            pass.LightMode.assign(Text(yyjson_obj_get(definition, "lightMode")));
            if (pass.LightMode.empty()) return Error(shader.Id, "missing lightMode");
            if (auto mask = yyjson_obj_get(definition, "keywordMask")) {
                if (!yyjson_is_uint(mask)) return Error(shader.Id, "invalid keyword mask");
                pass.KeywordMask = yyjson_get_uint(mask);
            }
            if (auto state = yyjson_obj_get(definition, "state")) {
                if (!yyjson_is_obj(state)) return Error(shader.Id, "invalid render state");
                size_t length = 0;
                char* json = yyjson_val_write(state, 0, &length);
                if (!json) return Error(shader.Id, "cannot encode render state");
                auto freeJson = radray::MakeScopeGuard([&]() noexcept { std::free(json); });
                pass.RenderState.assign(json, length);
            }
            pass.Family = uint32_t(pack.Families.size());
            for (size_t previous = 0; previous < i; ++previous) {
                if (SamePassShader(definition, yyjson_arr_get(passes, previous))) {
                    pass.Family = shader.Passes[previous].Family;
                    break;
                }
            }
            if (pass.Family == pack.Families.size() &&
                !CompileFamily(compiler, input, Text(yyjson_obj_get(definition, "source")), root, definition, pack)) return false;
        }
    }
    return WriteSrpShaderPack(pack, output);
}
}  // namespace luciora
