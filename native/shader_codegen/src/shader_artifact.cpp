#include <luciora/shader_artifact.h>

namespace luciora::shader_codegen {

std::string CompileResult::FormatDiagnostics() const {
    std::string text;
    for (const auto& diagnostic : Diagnostics) {
        if (!text.empty()) text += '\n';
        text += diagnostic.Stage;
        text += ": ";
        text += diagnostic.Message;
    }
    return text;
}

}  // namespace luciora::shader_codegen
