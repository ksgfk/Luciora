#pragma once
#include <luciora/resources.h>
#include <luciora/resources/resource_warehouse.h>

namespace luciora {
// Opaque addresses round-trip only at the ABI boundary; the lists own the records.
TextureRecord* record(luciora_texture* t) noexcept;
TextureViewRecord* record(luciora_texture_view* v) noexcept;
luciora_texture* handle(TextureRecord* t) noexcept;
luciora_texture_view* handle(TextureViewRecord* v) noexcept;
}  // namespace luciora
