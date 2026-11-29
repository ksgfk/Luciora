#include <raynium/shader/shader_pack_compiler.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <radray/file.h>
#include <radray/logger.h>
#include <radray/shader/client.h>
#include <radray/types.h>
#include <raynium/abi/exception.h>

namespace {
struct ToolFailure {};

void Require(bool condition, std::string_view message, std::source_location location = std::source_location::current()) {
    if (!condition) {
        radray::LogFormatLoc(location, radray::LogLevel::Err, "{}", message);
        throw ToolFailure{};
    }
}

bool Verify(std::span<const radray::byte> data, std::string_view standalone) {
    raynium::SrpShaderPack pack;
    return raynium::ReadSrpShaderPack(data, pack) && (standalone.empty() ||
                                                      (pack.Shaders.size() == 1 && pack.Shaders.front().Id == standalone));
}
}  // namespace

int main(int argc, char** argv) {
    try {
        std::filesystem::path root;
        std::filesystem::path output;
        std::filesystem::path verify;
        radray::vector<radray::string> descriptors;
        radray::string standalone;
        radray::vector<std::filesystem::path> includes;
        for (int i = 1; i < argc; i++) {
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
        if (!raynium::CompileShaderPack(compiler, {views, {}, includes, root}, bytes) || !Verify(bytes, standalone)) return 1;
        Require(radray::WriteBinaryFile(output, bytes), "Cannot write shader pack");
        return 0;
    } catch (const ToolFailure&) {
        return 1;
    } catch (...) {
        raynium::AbortUnexpectedException("raynium_shader_pack");
    }
}
