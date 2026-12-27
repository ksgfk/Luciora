#pragma once
#include <luciora/platform.h>
#include <array>
#include <cstdint>
#include <cstddef>
#include <tuple>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace luciora::compiler {
enum class Scalar { Float,
                    Signed,
                    Unsigned,
                    Boolean };
enum class Resource { Uniform,
                      Raw,
                      Texel,
                      Texture,
                      Sampler,
                      Push };
enum class ImageShape { Plane,
                        Array,
                        Cube };
struct Binding {
    std::string Name;
    Resource Kind{};
    uint32_t Set{}, Slot{}, Count{1}, Bytes{};
    std::optional<uint32_t> Attachment{};
    ImageShape Shape{};
    bool Comparison{}, Writable{};
    Scalar Component{Scalar::Float};
};
struct Vertex {
    uint32_t Location{}, Width{};
    Scalar Component{};
};
struct Reflection {  // NOLINT(bugprone-exception-escape): MSVC std::map move ctor allocates a sentinel node.
    std::string Entry;
    bool Pixel{};
    std::map<uint32_t, Binding> Bindings;
    std::vector<Vertex> Vertices;
    bool Compute{};
    std::array<uint32_t, 3> BlockSize{1, 1, 1};
};
using Words = std::span<const uint32_t>;
struct Instruction {
    uint32_t Op{};
    Words Args;
    uint32_t operator[](size_t index) const;
};
// Instruction operands borrow the validated input until emission finishes.
class Module {  // NOLINT(bugprone-exception-escape): MSVC std::map move ctor allocates a sentinel node.
public:
    static Module Create(Words words);
    const Instruction& Def(uint32_t id) const;
    uint32_t Literal(uint32_t id) const;
    uint32_t Decoration(uint32_t id, uint32_t kind, uint32_t fallback = UINT32_MAX, uint32_t member = UINT32_MAX) const;
    uint32_t Width(uint32_t type) const;
    Scalar Component(uint32_t type) const;
    uint32_t Size(uint32_t type, uint32_t stride = 0, unsigned depth = 0) const;
    Reflection Interface;
    std::vector<Instruction> Code;
    uint32_t EntryId{};

private:
    explicit Module(uint32_t bound);
    std::vector<Instruction> _defs;
    std::map<std::tuple<uint32_t, uint32_t, uint32_t>, uint32_t> _decorations;
};
LUCIORA_LUISA_ADAPTER_API std::optional<Reflection> ReflectSpirv(Words words);
LUCIORA_LUISA_ADAPTER_API bool ValidateSpirv(Words words);
}  // namespace luciora::compiler
