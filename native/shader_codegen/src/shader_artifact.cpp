#include <luciora/shader_artifact.h>

namespace luciora::shader_codegen {

luisa::string CompileResult::FormatDiagnostics() const {
    luisa::string text;
    for (const auto& diagnostic : Diagnostics) {
        if (!text.empty()) text += '\n';
        text += diagnostic.Stage;
        text += ": ";
        text += diagnostic.Message;
    }
    return text;
}

}  // namespace luciora::shader_codegen
