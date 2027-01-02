#include "resource_handles.h"

namespace luciora {
TextureRecord* record(luciora_texture* t) noexcept { return reinterpret_cast<TextureRecord*>(t); }
TextureViewRecord* record(luciora_texture_view* v) noexcept { return reinterpret_cast<TextureViewRecord*>(v); }
luciora_texture* handle(TextureRecord* t) noexcept { return reinterpret_cast<luciora_texture*>(t); }
luciora_texture_view* handle(TextureViewRecord* v) noexcept { return reinterpret_cast<luciora_texture_view*>(v); }
}  // namespace luciora
