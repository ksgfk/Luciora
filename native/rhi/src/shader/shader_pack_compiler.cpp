#include <luciora/shader/shader_pack_compiler.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <functional>
#include <future>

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
    for (auto field : {"source", "spirv", "stripRules", "pushConstants", "defines", "pixelLocal"}) {
        auto* a = yyjson_obj_get(left, field);
        auto* b = yyjson_obj_get(right, field);
        if (a != b && (!a || !b || !yyjson_equals(a, b))) return false;
    }
    return true;
}

bool CompileFamily(const radray::shader::Client& compiler, const ShaderPackCompileInput& input, std::string_view sourceName,
                   yyjson_val* descriptor, yyjson_val* pass, SrpShaderPack& pack, const radray::shader::ShaderFamilyLayoutDesc* ordinary = nullptr) {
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
    if (auto* defines = yyjson_obj_get(pass, "defines")) {
        radray::map<radray::string, radray::string> values;
        if (!ReadTags(defines, values)) return Error(sourceName, "expected macro names and values");
        for (const auto& [key, value] : values) request.Defines.push_back({key, value});
    }
    auto* spirv = yyjson_obj_get(pass, "spirv");
    if (spirv && (!yyjson_is_obj(spirv) || yyjson_obj_size(spirv) != (yyjson_obj_get(spirv, "pixelLocal") ? 3u : 2u)))
        return Error(sourceName, "invalid spirv stages");
    if (ordinary && !spirv) {
        request.Defines.push_back({"RR_NATIVE_PIXEL_LOCAL", "1"});
        request.Targets = radray::shader::ShaderTargetMask::SPIRV;
    } else {
        request.Targets = spirv ? radray::shader::ShaderTargetMask::DXIL : radray::shader::ShaderTargetMask::All;
    }
    auto discovery = compiler.DiscoverSourceContract({request.SourceName, request.RootSource, request.Defines, request.Targets, request.Policy}, input.IncludePaths);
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
    // Each job owns its request. Consume results in the original public keyword order so
    // neither family indices nor the bytecode deduplication order depend on scheduling.
    radray::vector<radray::shader::CompileVariantResult> compiledVariants;
    if (!spirv && !input.Workers.empty() && variants.Kept.size() > 1) {
        compiledVariants.resize(variants.Kept.size());
        std::atomic<size_t> next{};
        const auto compile = [&](const radray::shader::Client& client) {
            auto job = request;
            for (;;) {
                const auto i = next.fetch_add(1, std::memory_order_relaxed);
                if (i >= compiledVariants.size()) return;
                job.Assignments = variants.Kept[i];
                compiledVariants[i] = client.CompileVariant(job, input.IncludePaths);
            }
        };
        radray::vector<std::future<void>> workers;
        for (const auto& extra : input.Workers.first(std::min(input.Workers.size(), variants.Kept.size() - 1)))
            workers.push_back(std::async(std::launch::async, compile, std::cref(*extra)));
        compile(compiler);
        for (auto& worker : workers) worker.get();
    }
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
        radray::vector<radray::shader::CompileTargetLane> lanes;
        if (!spirv || !ordinary) {
            auto compiled = compiledVariants.empty() ? compiler.CompileVariant(request, input.IncludePaths) : std::move(compiledVariants[index]);
            if (!compiled.Succeeded()) return Error(sourceName, compiled.Diagnostics);
            lanes = std::move(*compiled.Value);
        }
        if (spirv) {
            radray::shader::SpirvImportRequest import;
            for (const bool vertex : {true, false}) {
                const auto path = Text(yyjson_obj_get(spirv, vertex ? "vertex" : ordinary ? "pixelLocal"
                                                                                          : "pixel"));
                const auto src = std::ranges::find(input.Sources, path, &ShaderSourceInput::Name);
                if (path.empty() || src == input.Sources.end()) return Error(path, "missing precompiled stage");
                import.Stages.push_back({vertex ? radray::shader::ShaderStage::Vertex : radray::shader::ShaderStage::Pixel, {}, src->Source});
            }
            auto lane = compiler.ImportSpirv(import);
            if (!lane.Succeeded()) return Error(sourceName, lane.Diagnostics);
            lanes.push_back(std::move(*lane.Value));
        }
        for (auto& lane : lanes) {
            radray::shader::WireMetadataEnvelope envelope{};
            auto metadata = std::span<const radray::byte>(lane.Metadata);
            if (!radray::shader::DecodeShaderMetadataEnvelope(metadata, envelope))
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
        if ((!ordinary && !variant.DXIL) || !variant.SPIRV) return Error(sourceName, "missing compile target");
    }
    radray::shader::ShaderReflectionPolicy policy;
    policy.AllowTargetOnlyBindings = true;
    if (auto push = yyjson_obj_get(pass, "pushConstants")) {
        if (!yyjson_is_arr(push)) return Error(sourceName, "invalid pushConstants");
        for (size_t i = 0; i < yyjson_arr_size(push); ++i) {
            auto name = Text(yyjson_arr_get(push, i));
            if (name.empty()) return Error(sourceName, "empty push constant name");
            bool dxActive = !spirv || (!dx.empty() && dx.front().Generic().FindBinding(name).has_value());
            if (dxActive) policy.PushConstants.push_back({radray::string(name), uint32_t(i), true, false});
        }
    }
    if (ordinary) {
        for (const auto& group : ordinary->SharedLayout.Groups)
            for (const auto& b : group.Bindings)
                if (b.Binding.Vulkan && std::ranges::any_of(vk, [&](const auto& v) { return v.Generic().FindBinding(b.Name).has_value(); }))
                    policy.Bindings.push_back({b.Name, group.GroupSlot, b.Binding.BindingId, {}});
    } else if (spirv) {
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
            auto* state = yyjson_obj_get(definition, "state");
            auto* srgb = yyjson_obj_get(definition, "srgbTextures");
            if (!srgb) srgb = yyjson_obj_get(root, "srgbTextures");
            if (state || srgb) {
                if (state && (!yyjson_is_obj(state) || yyjson_obj_get(state, "srgbTextures"))) return Error(shader.Id, "invalid render state");
                radray::unique_ptr<yyjson_mut_doc, decltype(&yyjson_mut_doc_free)> meta(yyjson_mut_doc_new(nullptr), yyjson_mut_doc_free);
                auto* values = state ? yyjson_val_mut_copy(meta.get(), state) : yyjson_mut_obj(meta.get());
                if (srgb) yyjson_mut_obj_add_val(meta.get(), values, "srgbTextures", yyjson_val_mut_copy(meta.get(), srgb));
                yyjson_mut_doc_set_root(meta.get(), values);
                size_t length = 0;
                radray::unique_ptr<char, decltype(&std::free)> json(yyjson_mut_write(meta.get(), 0, &length), std::free);
                if (!json) return Error(shader.Id, "cannot encode render state");
                pass.RenderState.assign(json.get(), length);
            }
            pass.Family = uint32_t(pack.Families.size());
            for (size_t previous = 0; previous < i; ++previous) {
                if (SamePassShader(definition, yyjson_arr_get(passes, previous))) {
                    pass.Family = shader.Passes[previous].Family;
                    pass.PixelLocalFamily = shader.Passes[previous].PixelLocalFamily;
                    break;
                }
            }
            if (pass.Family != pack.Families.size()) continue;
            const auto name = Text(yyjson_obj_get(definition, "source"));
            if (!CompileFamily(compiler, input, name, root, definition, pack)) return false;
            auto local = yyjson_obj_get(definition, "pixelLocal");
            if (local && !yyjson_is_bool(local)) return Error(name, "invalid pixelLocal flag");
            if (yyjson_get_bool(local) || yyjson_obj_get(yyjson_obj_get(definition, "spirv"), "pixelLocal")) {
                pass.PixelLocalFamily = int32_t(pack.Families.size());
                if (!CompileFamily(compiler, input, name, root, definition, pack, &pack.Families[pass.Family])) return false;
            }
        }
    }
    return WriteSrpShaderPack(pack, output);
}
}  // namespace luciora
