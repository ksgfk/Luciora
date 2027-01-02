#include <luciora/atlas.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <memory>
#include <string_view>
#include <vector>

#define CHECK(expr)                                                           \
    do {                                                                      \
        if (!(expr)) {                                                        \
            std::fprintf(stderr, "Failed at line %d: %s\n", __LINE__, #expr); \
            return 1;                                                         \
        }                                                                     \
    } while (false)

int main(int argc, char** argv) {
    CHECK(argc == 2);
    const bool dx = std::string_view{argv[1]} == "d3d12";
    const luciora_runtime_desc desc{nullptr, LUCIORA_RUNTIME_VALIDATION, static_cast<uint32_t>(dx ? LUCIORA_BACKEND_D3D12 : LUCIORA_BACKEND_VULKAN)};
    luciora_device_info info{};
    luciora_runtime* ctx{};
    CHECK(!luciora_runtime_create(&desc, &ctx, &info));
    const std::unique_ptr<luciora_runtime, decltype(&luciora_runtime_destroy)> runtime(ctx, luciora_runtime_destroy);
    constexpr auto invalid = LUCIORA_RUNTIME_INVALID_ARGUMENT;
    luciora_texture* t{};
    luciora_texture_view* view{};
    CHECK(info.MaxAnisotropy >= 1 && info.MaxAnisotropy <= 16);
    luciora_texture_desc image{7, 5, 1, 4, LUCIORA_FORMAT_R8_UNORM};
    CHECK(luciora_texture_create(ctx, &image, &t) == invalid && !t);
    image.MipLevels = 2;
    CHECK(!luciora_texture_create(ctx, &image, &t));
    luciora_texture_view_desc range{1, 2, 0, 1};
    CHECK(luciora_texture_view_create(ctx, t, &range, &view) == invalid && !view);
    range.BaseMipLevel = 0;
    CHECK(!luciora_texture_view_create(ctx, t, &range, &view));
    const luciora_texture_region full{0, 0, 0, 0, 7, 5}, mip{1, 0, 0, 0, 3, 2}, tile{0, 0, 2, 1, 3, 2};
    std::array<uint8_t, 35> zeros{}, pixels{};
    std::array<uint8_t, 8> source{1, 2, 3, 99, 99, 4, 5, 6};
    CHECK(luciora_texture_upload(ctx, t, &tile, source.data(), 7, 5) == invalid);
    CHECK(luciora_texture_upload(ctx, t, &tile, source.data(), 8, 2) == invalid);
    for (auto bad : {luciora_texture_region{2, 0, 0, 0, 1, 1}, {0, 1, 0, 0, 1, 1}, {1, 0, 1, 0, 3, 1}, {0, 0, UINT32_MAX, 0, 2, 1}, {}})
        CHECK(luciora_texture_upload(ctx, t, &bad, source.data(), 8, 5) == invalid);
    CHECK(!luciora_texture_upload(ctx, t, &full, zeros.data(), zeros.size(), 7));
    CHECK(!luciora_texture_upload(ctx, t, &tile, source.data(), 8, 5));
    CHECK(!luciora_texture_upload(ctx, t, &mip, source.data(), 8, 5));
    source.fill(42);
    const luciora_texture_region overwrite{0, 0, 3, 2, 1, 1};
    CHECK(!luciora_texture_upload(ctx, t, &overwrite, source.data(), 1, 1));
    luciora_texture_release(t);
    CHECK(!luciora_runtime_flush_uploads(ctx));
    CHECK(!luciora_texture_view_readback(ctx, view, &full, pixels.data(), pixels.size()));
    zeros[9] = 1;
    zeros[10] = 2;
    zeros[11] = 3;
    zeros[16] = 4;
    zeros[17] = 42;
    zeros[18] = 6;
    CHECK(pixels == zeros);
    CHECK(!luciora_texture_view_readback(ctx, view, &mip, pixels.data(), 6));
    for (int i = 0; i < 6; ++i) CHECK(pixels[i] == i + 1);
    luciora_texture_view_release(view);

    CHECK(!luciora_texture_create(ctx, &image, &t));
    for (int i = 0; i < 3; ++i) CHECK(!luciora_texture_upload(ctx, t, &tile, source.data(), 8, 5));
    luciora_texture_release(t);
    CHECK(!luciora_runtime_flush_uploads(ctx));
    luciora_resource_stats stats{};
    CHECK(!luciora_runtime_resource_stats(ctx, &stats) && stats.DroppedUploads == 3 && stats.RecordedUploads == 4 && !stats.Textures);

    image = {4, 4, 6, 2, LUCIORA_FORMAT_RGBA8_UNORM, LUCIORA_TEXTURE_CUBE};
    CHECK(!luciora_texture_create(ctx, &image, &t));
    range = {0, 2, 0, 6};
    CHECK(!luciora_texture_view_create(ctx, t, &range, &view));
    std::array<luciora_texture_view*, 6> faces{};
    std::array<uint32_t, 16> colors{};
    for (uint32_t layer = 0; layer < 6; ++layer) {
        range = {0, 2, layer, 1};
        CHECK(!luciora_texture_view_create(ctx, t, &range, &faces[layer]));
        const luciora_texture_region face{0, layer, 0, 0, 4, 4};
        colors.fill(0xff884400 + layer);
        CHECK(!luciora_texture_upload(ctx, t, &face, colors.data(), sizeof(colors), 16));
    }
    // Upload before requesting the mip view. Both the full range and its face must observe subsequent edits.
    const luciora_texture_region faceMip{1, 4, 0, 0, 2, 2}, edit{1, 4, 1, 0, 1, 1};
    std::array<uint32_t, 4> expected{123, 456, 789, 999}, actual{};
    CHECK(!luciora_texture_upload(ctx, t, &faceMip, expected.data(), sizeof(expected), 8));
    CHECK(!luciora_runtime_flush_uploads(ctx));
    luciora_texture_view* mipView{};
    range = {1, 1, 4, 1};
    CHECK(!luciora_texture_view_create(ctx, t, &range, &mipView));
    CHECK(!luciora_texture_view_readback(ctx, mipView, &faceMip, actual.data(), sizeof(actual)) && actual == expected);
    expected[1] = 777;
    CHECK(!luciora_texture_upload(ctx, t, &edit, &expected[1], 4, 4));
    luciora_texture_release(t);
    CHECK(!luciora_runtime_flush_uploads(ctx));
    for (auto* handle : {view, faces[4], mipView}) {
        actual.fill(0);
        CHECK(!luciora_texture_view_readback(ctx, handle, &faceMip, actual.data(), sizeof(actual)) && actual == expected);
    }
    luciora_texture_view_release(mipView);
    luciora_texture_view_release(view);
    for (uint32_t layer = 0; layer < 6; ++layer) {
        const luciora_texture_region face{0, layer, 0, 0, 4, 4};
        if (layer < 5) CHECK(luciora_texture_view_readback(ctx, faces[layer + 1], &face, colors.data(), sizeof(colors)) == invalid);
        CHECK(!luciora_texture_view_readback(ctx, faces[layer], &face, colors.data(), sizeof(colors)));
        for (auto color : colors) CHECK(color == 0xff884400 + layer);
        luciora_texture_view_release(faces[layer]);
    }

    image = {12, 12, 1, 2, LUCIORA_FORMAT_RGBA8_UNORM, LUCIORA_TEXTURE_ATLAS};
    range = {0, 2, 0, 1};
    CHECK(!luciora_texture_create(ctx, &image, &t));
    CHECK(!luciora_texture_view_create(ctx, t, &range, &view));
    std::array<uint32_t, 12> sheet{0, 0xff0000ff, 0xff00ff00, 0, 0xffff0000, 0xffffffff, 0, 0xffff0000, 0xff00ff00, 0, 0xff0000ff, 0xffffffff};
    luciora_atlas_sprite tileInfo{sheet.data(), 12, 3, 1, 7, 1, 1, 2, 2, 1, 500};
    auto badTile = tileInfo;
    badTile.PixelCount--;
    CHECK(luciora_texture_blit_atlas(ctx, t, 1, 1, &badTile, 1) == invalid);
    CHECK(!luciora_texture_blit_atlas(ctx, t, 0, 1, &tileInfo, 1));
    CHECK(!luciora_texture_blit_atlas(ctx, t, 1, 1, &tileInfo, 1));
    std::array<uint32_t, 36> atlas{};
    const luciora_texture_region level{1, 0, 0, 0, 6, 6};
    CHECK(!luciora_texture_view_readback(ctx, view, &level, atlas.data(), sizeof(atlas)));
    for (int y = 0; y < 6; ++y)
        for (int x = 0; x < 6; ++x) {
            auto value = atlas[y * 6 + x];
            if (x == 0 || y == 0 || x == 5 || y == 5)
                CHECK(value == 0);
            else if (x < 3)
                CHECK(value == 0xff800080);
            else
                CHECK(value == (y < 3 ? 0xff00ff00 : 0xffffffff));
        }
    tileInfo = {sheet.data(), 12, 3, 1, 1, 5, 5, 1, 1, 0, 0};
    CHECK(!luciora_texture_blit_atlas(ctx, t, 1, 0, &tileInfo, 1));
    // Byte uploads and blits must observe one another in insertion order.
    const luciora_texture_region corner{1, 0, 4, 5, 2, 1};
    const uint32_t overrides[]{0x12345678, 0x98765432};
    CHECK(!luciora_texture_upload(ctx, t, &corner, overrides, sizeof(overrides), 8));
    tileInfo.DstX = 4;
    CHECK(!luciora_texture_blit_atlas(ctx, t, 1, 0, &tileInfo, 1));
    sheet.fill(0);
    CHECK(!luciora_texture_view_readback(ctx, view, &level, atlas.data(), sizeof(atlas)));
    CHECK(atlas[7] == 0xff800080 && atlas[34] == 0xff0000ff && atlas.back() == overrides[1]);
    luciora_texture_view_release(view);
    luciora_texture_release(t);

    image = {4096, 2049, 1, 1, LUCIORA_FORMAT_RGBA8_UNORM};
    range = {0, 1, 0, 1};
    CHECK(!luciora_texture_create(ctx, &image, &t));
    CHECK(!luciora_texture_view_create(ctx, t, &range, &view));
    std::vector<uint32_t> large(4096 * 2049, 0x01020304);
    large.back() = 0x87654321;
    const luciora_texture_region all{0, 0, 0, 0, 4096, 2049}, seam{0, 0, 4095, 2047, 1, 2};
    CHECK(!luciora_texture_upload(ctx, t, &all, large.data(), large.size() * 4, 4096 * 4));
    CHECK(!luciora_runtime_resource_stats(ctx, &stats) && stats.AutomaticFlushes == 1 && stats.PendingBytes == 4096 * 4);
    CHECK(!luciora_texture_view_readback(ctx, view, &seam, colors.data(), 8));
    CHECK(colors[0] == large.front() && colors[1] == large.back());
    luciora_texture_view_release(view);
    luciora_texture_release(t);
    CHECK(!luciora_runtime_resource_stats(ctx, &stats) && !stats.PendingUploads && !stats.Textures && !stats.Views);

    // A burst of tiny writes is bounded by node count even when tight rows and staging use very little memory.
    image = {1, 1, 1, 1, LUCIORA_FORMAT_R8_UNORM};
    CHECK(!luciora_texture_create(ctx, &image, &t));
    CHECK(!luciora_texture_view_create(ctx, t, &range, &view));
    const luciora_texture_region one{0, 0, 0, 0, 1, 1};
    for (uint32_t i = 0; i < 4097; ++i) {
        uint8_t value = static_cast<uint8_t>(i + 3);
        CHECK(!luciora_texture_upload(ctx, t, &one, &value, 1, 1));
    }
    CHECK(!luciora_runtime_resource_stats(ctx, &stats) && stats.AutomaticFlushes == 2 && stats.PendingUploads == 1);
    CHECK(!luciora_texture_view_readback(ctx, view, &one, pixels.data(), 1) && pixels[0] == 3);
    luciora_texture_view_release(view);
    luciora_texture_release(t);

    // 32 MiB plus one row and tile metadata: the first 2047 rows fit, then the next pass must load the first strip.
    image = {4098, 2051, 1, 1, LUCIORA_FORMAT_RGBA8_UNORM, LUCIORA_TEXTURE_ATLAS};
    CHECK(!luciora_texture_create(ctx, &image, &t));
    CHECK(!luciora_texture_view_create(ctx, t, &range, &view));
    large[4096 * 2047 - 1] = 0xff223344;
    large[4096 * 2048 - 1] = 0xff556677;
    tileInfo = {large.data(), static_cast<uint32_t>(large.size()), 4096, 0, 0, 0, 0, 4096, 2049, 1, 0};
    CHECK(!luciora_texture_blit_atlas(ctx, t, 0, 1, &tileInfo, 1));
    CHECK(!luciora_runtime_resource_stats(ctx, &stats) && stats.AutomaticFlushes == 3 && stats.PendingUploads == 1);
    const luciora_texture_region border{0, 0, 4097, 2047, 1, 4};
    CHECK(!luciora_texture_view_readback(ctx, view, &border, actual.data(), sizeof(actual)));
    CHECK(actual[0] == 0xff223344 && actual[1] == 0xff556677 && actual[2] == large.back() && actual[3] == large.back());
    // A full byte budget must also flush before a custom recording task.
    const luciora_texture_region budgetSized{0, 0, 0, 0, 4096, 2048};
    CHECK(!luciora_texture_upload(ctx, t, &budgetSized, large.data(), large.size() * 4, 4096 * 4));
    tileInfo.Width = tileInfo.Height = 1;
    CHECK(!luciora_texture_blit_atlas(ctx, t, 0, 0, &tileInfo, 1));
    CHECK(!luciora_runtime_resource_stats(ctx, &stats) && stats.AutomaticFlushes == 4 && stats.PendingUploads == 1);
    CHECK(!luciora_texture_blit_atlas(ctx, t, 0, 1, nullptr, 0));
    CHECK(!luciora_texture_view_readback(ctx, view, &border, actual.data(), sizeof(actual)));
    CHECK(std::all_of(actual.begin(), actual.end(), [](uint32_t value) { return value == 0; }));
    luciora_texture_view_release(view);
    luciora_texture_release(t);

    // Close the last owner immediately after submit, before either frame slot can be recycled.
    image = {1, 1, 1, 1, LUCIORA_FORMAT_R8_UNORM};
    CHECK(!luciora_texture_create(ctx, &image, &t));
    CHECK(!luciora_texture_upload(ctx, t, &one, pixels.data(), 1, 1));
    CHECK(!luciora_runtime_flush_uploads(ctx));
    luciora_texture_release(t);
    // A pending snapshot with no surviving owner must also be safely reclaimed without any subsequent frame.
    CHECK(!luciora_texture_create(ctx, &image, &t));
    CHECK(!luciora_texture_upload(ctx, t, &one, pixels.data(), 1, 1));
    luciora_texture_release(t);
}
