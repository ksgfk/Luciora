#include <luciora/shader_artifact.h>

namespace luciora::shader_codegen {

static luisa::string Format(const luisa::vector<Diagnostic>& diagnostics) {
    luisa::string text;
    for (const auto& diagnostic : diagnostics) {
        if (!text.empty()) text += '\n';
        text += diagnostic.Stage;
        text += ": ";
        text += diagnostic.Message;
    }
    return text;
}

luisa::string CompileResult::FormatDiagnostics() const { return Format(Diagnostics); }
luisa::string RasterCompileResult::FormatDiagnostics() const { return Format(Diagnostics); }

}  // namespace luciora::shader_codegen
