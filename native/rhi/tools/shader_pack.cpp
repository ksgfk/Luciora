#include "shader_pack.h"

#include <luciora/shader/shader_pack_compiler.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include <yyjson.h>
#include <radray/file.h>
#include <radray/scope_guard.h>
#include <radray/logger.h>
#include <radray/shader/client.h>
#include <radray/types.h>
#include <luciora/abi/exception.h>

namespace {
struct ToolFailure {};

void Require(bool condition, std::string_view message, std::source_location location = std::source_location::current()) {
    if (!condition) {
        radray::LogFormatLoc(location, radray::LogLevel::Err, "{}", message);
        throw ToolFailure{};
    }
}

void Inspect(std::span<const radray::byte> data) {
    luciora::SrpShaderPack pack;
    radray::vector<uint32_t> offsets;
    Require(luciora::ReadSrpShaderPack(data, pack, &offsets), "Invalid shader pack");
    radray::unique_ptr<yyjson_mut_doc, decltype(&yyjson_mut_doc_free)> owner(yyjson_mut_doc_new(nullptr), yyjson_mut_doc_free);
    auto* doc = owner.get();
    auto* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_uint(doc, root, "toolchain", radray::shader::kShaderToolchainIdentity);
    auto* shaders = yyjson_mut_obj_add_arr(doc, root, "shaders");
    for (const auto& shader : pack.Shaders) {
        auto* entry = yyjson_mut_arr_add_obj(doc, shaders);
        yyjson_mut_obj_add_str(doc, entry, "id", shader.Id.c_str());
        auto* tags = yyjson_mut_obj_add_obj(doc, entry, "tags");
        for (const auto& [key, value] : shader.Tags)
            yyjson_mut_obj_add_str(doc, tags, key.c_str(), value.c_str());
        auto* passes = yyjson_mut_obj_add_arr(doc, entry, "passes");
        for (const auto& pass : shader.Passes) {
            auto* row = yyjson_mut_arr_add_obj(doc, passes);
            yyjson_mut_obj_add_str(doc, row, "lightMode", pass.LightMode.c_str());
            radray::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> meta(yyjson_read(pass.RenderState.data(), pass.RenderState.size(), 0), yyjson_doc_free);
            auto* state = yyjson_val_mut_copy(doc, yyjson_doc_get_root(meta.get()));
            auto* srgb = yyjson_mut_obj_remove_key(state, "srgbTextures");
            yyjson_mut_obj_add_val(doc, row, "state", state);
            yyjson_mut_obj_add_val(doc, row, "srgbTextures", srgb ? srgb : yyjson_mut_arr(doc));
            yyjson_mut_obj_add_uint(doc, row, "family", pass.Family);
            yyjson_mut_obj_add_bool(doc, row, "hasPixelLocalFamily", pass.PixelLocalFamily >= 0);
            yyjson_mut_obj_add_int(doc, row, "pixelLocalFamily", pass.PixelLocalFamily);
            yyjson_mut_obj_add_uint(doc, row, "keywordMask", pass.KeywordMask);
        }
    }
    auto* families = yyjson_mut_obj_add_arr(doc, root, "families");
    for (const auto& family : pack.Families) {
        auto json = radray::shader::WriteShaderFamilyLayoutJson(family);
        Require(json.has_value(), "Cannot serialize family layout");
        yyjson_mut_arr_append(families, yyjson_mut_rawcpy(doc, json->c_str()));
    }
    auto* bytecode = yyjson_mut_obj_add_arr(doc, root, "bytecode");
    for (size_t i = 0; i < pack.Bytecode.size(); ++i) {
        const auto& code = pack.Bytecode[i];
        auto* row = yyjson_mut_arr_add_obj(doc, bytecode);
        yyjson_mut_obj_add_uint(doc, row, "target", uint32_t(code.Target));
        yyjson_mut_obj_add_uint(doc, row, "offset", offsets[i]);
        yyjson_mut_obj_add_uint(doc, row, "size", code.Bytes.size());
    }
    auto* stages = yyjson_mut_obj_add_arr(doc, root, "stages");
    for (const auto& stage : pack.Stages) {
        auto* row = yyjson_mut_arr_add_arr(doc, stages);
        yyjson_mut_arr_add_uint(doc, row, stage.Family);
        yyjson_mut_arr_add_uint(doc, row, stage.Variant);
        yyjson_mut_arr_add_uint(doc, row, uint32_t(stage.Stage));
        yyjson_mut_arr_add_str(doc, row, stage.Entry.c_str());
        yyjson_mut_arr_add_uint(doc, row, stage.Bytecode);
    }
    radray::unique_ptr<char, decltype(&std::free)> output(yyjson_mut_write(doc, 0, nullptr), std::free);
    Require(output && std::puts(output.get()) >= 0, "Cannot write shader reflection");
}

bool Verify(std::span<const radray::byte> data, std::string_view standalone) {
    luciora::SrpShaderPack pack;
    return luciora::ReadSrpShaderPack(data, pack) && (standalone.empty() ||
                                                      (pack.Shaders.size() == 1 && pack.Shaders.front().Id == standalone));
}
}  // namespace

int luciora::RunShaderPack(std::span<char* const> argv) {
    const auto argc = argv.size();
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--inspect-json") {
            auto data = radray::ReadBinaryFile(std::filesystem::path(argv[2]));
            Require(data.has_value(), "Cannot read shader pack");
            Inspect(*data);
            return 0;
        }
        std::filesystem::path root;
        std::filesystem::path output;
        std::filesystem::path verify;
        radray::vector<radray::string> descriptors;
        radray::string standalone;
        radray::vector<std::filesystem::path> includes;
        for (size_t i = 1; i < argc; i++) {
            const std::string_view key = argv[i];
            Require(i + 1 < argc, "Every option requires a value");
            const radray::string value = argv[++i];
            if (key == "--root")
                root = value;
            else if (key == "--output")
                output = value;
            else if (key == "--standalone")
                standalone = value;
            else if (key == "--verify")
                verify = value;
            else if (key == "--descriptor") {
                auto bytes = radray::ReadBinaryFile(std::filesystem::path(value));
                Require(bytes && !bytes->empty(), "Cannot read .shader.json descriptor");
                descriptors.emplace_back(reinterpret_cast<const char*>(bytes->data()), bytes->size());
            } else if (key == "--include")
                includes.emplace_back(value);
            else {
                RADRAY_ERR_LOG("Unknown option: {}", key);
                return 1;
            }
        }
        if (!verify.empty() && !output.empty()) {
            auto bytes = radray::ReadBinaryFile(verify);
            luciora::SrpShaderPack pack;
            radray::vector<radray::byte> result;
            Require(bytes && luciora::ReadSrpShaderPack(*bytes, pack) && luciora::WriteSrpShaderPack(pack, result) &&
                        radray::WriteBinaryFile(output, result),
                    "Cannot round-trip shader pack");
            return 0;
        }
        if (!verify.empty()) {
            auto bytes = radray::ReadBinaryFile(verify);
            Require(bytes.has_value(), "Cannot read shader pack");
            if (!Verify(*bytes, standalone)) return 1;
            std::puts("Shader pack verified");
            return 0;
        }
        Require(!root.empty() && !output.empty() && !descriptors.empty(), "Specify --root, --output and --descriptor");
        includes.insert(includes.begin(), root);
        radray::shader::Client compiler;
        Require(compiler.IsAvailable(), "Pinned RadRay DXC compiler is unavailable");
        radray::vector<std::string_view> views(descriptors.begin(), descriptors.end());
        radray::vector<radray::byte> bytes;
        radray::vector<radray::unique_ptr<radray::shader::Client>> workers;
        const auto concurrency = standalone.empty() ? std::clamp(std::thread::hardware_concurrency() / 2, 1u, 8u) : 1u;
        for (uint32_t i = 1; i < concurrency; ++i) {
            auto worker = radray::make_unique<radray::shader::Client>();
            if (!worker->IsAvailable() || worker->GetToolchainIdentity() != compiler.GetToolchainIdentity()) break;
            workers.push_back(std::move(worker));
        }
        if (!luciora::CompileShaderPack(compiler, {views, {}, includes, root, workers}, bytes) || !Verify(bytes, standalone)) return 1;
        Require(radray::WriteBinaryFile(output, bytes), "Cannot write shader pack");
        return 0;
    } catch (const ToolFailure&) {
        return 1;
    } catch (...) {
        luciora::AbortUnexpectedException("luciora_shader_pack");
    }
}

int main(int argc, char** argv) {
    return luciora::RunShaderPack({argv, static_cast<size_t>(argc)});
}
