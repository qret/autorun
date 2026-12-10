// Host test of DXVK's texture downscaling (patches/dxvk-3.1.1,
// src/d3d11/d3d11_downscale.{h,cpp}): which textures are picked, the box
// filter, sRGB, how the application's mips and regions map to the smaller
// texture, and the byte counts the log reports. Built by
// tests/check_dxvk_downscale.py from the files the patch adds.
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

#include "d3d11_downscale.h"

using namespace dxvk;
using namespace dxvk::d3d11_downscale;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); return 1; } } while (0)

static D3D11DownscaleTextureInfo staticTexture(uint32_t mips, uint32_t format) {
  D3D11DownscaleTextureInfo info;
  info.width = 1024u;
  info.height = 1024u;
  info.mipLevels = mips;
  info.arraySize = 1u;
  info.sampleCount = 1u;
  info.usage = UsageImmutable;
  info.bindFlags = BindShaderResource;
  info.cpuAccessFlags = 0u;
  info.miscFlags = 0u;
  info.format = format;
  info.hasInitialData = true;
  return info;
}

static int selection() {
  const uint32_t bc1 = 71u, bc3 = 77u, r10g10b10a2 = 24u, r8 = 61u;
  auto pick = [] (D3D11DownscaleTextureInfo info, uint32_t threshold = 1024u) {
    return D3D11SelectDownscale(info, threshold);
  };

  // Mipmapped: mip 0 dropped, whatever the format.
  CHECK(pick(staticTexture(11u, FormatR8G8B8A8Unorm)) == D3D11DownscaleMode::DropMip);
  CHECK(pick(staticTexture(11u, bc1)) == D3D11DownscaleMode::DropMip);
  CHECK(pick(staticTexture(2u, bc3)) == D3D11DownscaleMode::DropMip);
  // One mip: filtered for the 8-bit RGBA and BGRA formats only.
  for (uint32_t format : { FormatR8G8B8A8Unorm, FormatR8G8B8A8Srgb, FormatB8G8R8A8Unorm,
                           FormatB8G8R8X8Unorm, FormatB8G8R8A8Srgb, FormatB8G8R8X8Srgb })
    CHECK(pick(staticTexture(1u, format)) == D3D11DownscaleMode::Box2x2);
  for (uint32_t format : { bc1, bc3, r10g10b10a2, r8 })
    CHECK(pick(staticTexture(1u, format)) == D3D11DownscaleMode::None);

  // Off, and the threshold.
  CHECK(pick(staticTexture(11u, bc1), 0u) == D3D11DownscaleMode::None);
  CHECK(pick(staticTexture(11u, bc1), 2048u) == D3D11DownscaleMode::None);
  CHECK(pick(staticTexture(11u, bc1), 512u) == D3D11DownscaleMode::DropMip);
  auto info = staticTexture(11u, bc1);
  info.width = 2048u;
  CHECK(pick(info) == D3D11DownscaleMode::DropMip);
  info.width = 1022u;
  CHECK(pick(info) == D3D11DownscaleMode::None);
  info = staticTexture(11u, bc1);
  info.height = 1000u;
  CHECK(pick(info) == D3D11DownscaleMode::None);
  info = staticTexture(1u, FormatR8G8B8A8Unorm);
  info.width = 1025u;
  CHECK(pick(info) == D3D11DownscaleMode::None);
  info = staticTexture(1u, FormatR8G8B8A8Unorm);
  info.height = 1027u;
  CHECK(pick(info) == D3D11DownscaleMode::None);

  // Anything else than one static sampled image keeps its size.
  info = staticTexture(11u, bc1); info.arraySize = 2u;       CHECK(pick(info) == D3D11DownscaleMode::None);
  info = staticTexture(11u, bc1); info.sampleCount = 4u;     CHECK(pick(info) == D3D11DownscaleMode::None);
  info = staticTexture(11u, bc1); info.usage = 2u;           CHECK(pick(info) == D3D11DownscaleMode::None); // DYNAMIC
  info = staticTexture(11u, bc1); info.usage = 3u;           CHECK(pick(info) == D3D11DownscaleMode::None); // STAGING
  info = staticTexture(11u, bc1); info.usage = UsageDefault; CHECK(pick(info) == D3D11DownscaleMode::DropMip);
  info = staticTexture(11u, bc1); info.hasInitialData = false; CHECK(pick(info) == D3D11DownscaleMode::None);
  info = staticTexture(11u, bc1); info.usage = UsageDefault; info.hasInitialData = false;
  CHECK(pick(info) == D3D11DownscaleMode::None);
  info = staticTexture(11u, bc1); info.bindFlags = 0x28u;    CHECK(pick(info) == D3D11DownscaleMode::None); // + RENDER_TARGET
  info = staticTexture(11u, bc1); info.bindFlags = 0x88u;    CHECK(pick(info) == D3D11DownscaleMode::None); // + UNORDERED_ACCESS
  info = staticTexture(11u, bc1); info.bindFlags = 0u;       CHECK(pick(info) == D3D11DownscaleMode::None);
  info = staticTexture(11u, bc1); info.cpuAccessFlags = 0x20000u; CHECK(pick(info) == D3D11DownscaleMode::None); // READ
  info = staticTexture(11u, bc1); info.miscFlags = 0x1u;     CHECK(pick(info) == D3D11DownscaleMode::None); // GENERATE_MIPS
  info = staticTexture(11u, bc1); info.miscFlags = 0x4u;     CHECK(pick(info) == D3D11DownscaleMode::None); // TEXTURECUBE
  info = staticTexture(11u, bc1); info.miscFlags = 0x2u;     CHECK(pick(info) == D3D11DownscaleMode::None); // SHARED
  return 0;
}

static int boxFilter() {
  // 4x2 pixels, rows padded to 20 bytes: two output pixels.
  uint8_t src[2 * 20];
  std::memset(src, 0xee, sizeof(src));
  const uint8_t row0[16] = { 0, 10, 20, 30,   4, 14, 24, 34,   100, 0, 255, 1,   200, 0, 255, 2 };
  const uint8_t row1[16] = { 8, 18, 28, 38,   12, 22, 32, 42,  101, 0, 255, 0,   201, 3, 255, 0 };
  std::memcpy(src, row0, 16);
  std::memcpy(src + 20, row1, 16);

  uint8_t dst[12];
  std::memset(dst, 0x55, sizeof(dst));
  D3D11DownscaleBox2x2(src, 20u, dst, 12u, 2u, 1u, false);
  // Rounded averages per channel; nothing past the two pixels written.
  const uint8_t expected[12] = { 6, 16, 26, 36,   151, 1, 255, 1,   0x55, 0x55, 0x55, 0x55 };
  CHECK(!std::memcmp(dst, expected, 12));

  // Two output rows from four input rows, with a destination pitch.
  std::vector<uint8_t> tall(4u * 8u);
  for (uint32_t y = 0; y < 4u; y++)
    for (uint32_t i = 0; i < 8u; i++)
      tall[y * 8u + i] = uint8_t(y < 2u ? 40u : 80u);
  std::vector<uint8_t> out(2u * 16u, 0x77);
  D3D11DownscaleBox2x2(tall.data(), 8u, out.data(), 16u, 1u, 2u, false);
  CHECK(out[0] == 40u && out[3] == 40u && out[16] == 80u && out[19] == 80u);
  CHECK(out[4] == 0x77u && out[20] == 0x77u);
  return 0;
}

static int srgb() {
  // Every sRGB value survives decoding and encoding unchanged.
  for (uint32_t v = 0; v < 256u; v++) {
    uint8_t src[16], dst[4];
    std::memset(src, int(v), sizeof(src));
    D3D11DownscaleBox2x2(src, 8u, dst, 4u, 1u, 1u, true);
    CHECK(dst[0] == v && dst[1] == v && dst[2] == v && dst[3] == v);
  }

  // Black and white average to linear half grey, sRGB 188, not 128;
  // alpha stays a plain average.
  const uint8_t src[16] = { 0, 0, 0, 0,   255, 255, 255, 255,   0, 0, 0, 0,   255, 255, 255, 255 };
  uint8_t dst[4];
  D3D11DownscaleBox2x2(src, 8u, dst, 4u, 1u, 1u, true);
  CHECK(dst[0] == 188u && dst[1] == 188u && dst[2] == 188u);
  CHECK(dst[3] == 128u);
  D3D11DownscaleBox2x2(src, 8u, dst, 4u, 1u, 1u, false);
  CHECK(dst[0] == 128u && dst[3] == 128u);

  CHECK(D3D11DownscaleIsSrgb(FormatR8G8B8A8Srgb) && D3D11DownscaleIsSrgb(FormatB8G8R8A8Srgb) &&
        D3D11DownscaleIsSrgb(FormatB8G8R8X8Srgb));
  CHECK(!D3D11DownscaleIsSrgb(FormatR8G8B8A8Unorm) && !D3D11DownscaleIsSrgb(FormatB8G8R8A8Unorm) &&
        !D3D11DownscaleIsSrgb(FormatB8G8R8X8Unorm));
  return 0;
}

static int mipMapping() {
  D3D11DownscaleState drop;
  drop.mode = D3D11DownscaleMode::DropMip;
  drop.width = 2048u;
  drop.height = 1024u;
  drop.mipLevels = 12u;
  drop.dropped = 1u;

  D3D11DownscaleMip mip = { 99u, 99u };
  CHECK(D3D11DownscaleMapMip(drop, 0u, &mip) && mip.mip == 0u && mip.scale == 2u);
  CHECK(D3D11DownscaleMapMip(drop, 1u, &mip) && mip.mip == 0u && mip.scale == 1u);
  CHECK(D3D11DownscaleMapMip(drop, 5u, &mip) && mip.mip == 4u && mip.scale == 1u);
  CHECK(D3D11DownscaleMapMip(drop, 11u, &mip) && mip.mip == 10u && mip.scale == 1u);
  CHECK(!D3D11DownscaleMapMip(drop, 12u, &mip));

  // Two mips dropped: mip 0 at a quarter, mip 1 at half, mip 2 is mip 0.
  drop.dropped = 2u;
  CHECK(D3D11DownscaleMapMip(drop, 0u, &mip) && mip.mip == 0u && mip.scale == 4u);
  CHECK(D3D11DownscaleMapMip(drop, 1u, &mip) && mip.mip == 0u && mip.scale == 2u);
  CHECK(D3D11DownscaleMapMip(drop, 2u, &mip) && mip.mip == 0u && mip.scale == 1u);
  CHECK(D3D11DownscaleMapMip(drop, 11u, &mip) && mip.mip == 9u && mip.scale == 1u);
  CHECK(!D3D11DownscaleMapMip(drop, 12u, &mip));

  D3D11DownscaleState box;
  box.mode = D3D11DownscaleMode::Box2x2;
  box.width = 1024u;
  box.height = 1024u;
  box.mipLevels = 1u;
  box.dropped = 1u;
  CHECK(D3D11DownscaleMapMip(box, 0u, &mip) && mip.mip == 0u && mip.scale == 2u);
  CHECK(!D3D11DownscaleMapMip(box, 1u, &mip));
  box.dropped = 2u;
  CHECK(D3D11DownscaleMapMip(box, 0u, &mip) && mip.mip == 0u && mip.scale == 4u);

  D3D11DownscaleState none;
  CHECK(D3D11DownscaleMapMip(none, 7u, &mip) && mip.mip == 7u && mip.scale == 1u);
  return 0;
}

static int dropCount() {
  auto count = [] (uint32_t w, uint32_t h, uint32_t mips, uint32_t threshold, uint32_t levels) {
    D3D11DownscaleTextureInfo info = staticTexture(mips, FormatR8G8B8A8Unorm);
    info.width = w;
    info.height = h;
    return D3D11DownscaleDropCount(info, threshold, levels);
  };

  // One level as before, whatever the size.
  CHECK(count(4096u, 4096u, 13u, 512u, 1u) == 1u);
  // More while the sides left are at least the threshold.
  CHECK(count(1024u, 1024u, 11u, 512u, 2u) == 2u);
  CHECK(count(2048u, 2048u, 12u, 512u, 2u) == 2u);
  CHECK(count(2048u, 2048u, 12u, 512u, 4u) == 3u);
  CHECK(count(512u, 512u, 10u, 512u, 2u) == 1u);
  CHECK(count(1024u, 512u, 11u, 512u, 2u) == 1u);
  CHECK(count(1024u, 1024u, 11u, 1024u, 2u) == 1u);
  // Never past the last mip, never an odd side.
  CHECK(count(2048u, 2048u, 2u, 512u, 4u) == 1u);
  CHECK(count(2048u, 2048u, 3u, 512u, 4u) == 2u);
  CHECK(count(1028u, 1028u, 11u, 256u, 4u) == 2u);
  // A single mip, box filtered: no mip limit.
  CHECK(count(2048u, 2048u, 1u, 512u, 2u) == 2u);
  CHECK(count(1024u, 1024u, 1u, 1024u, 2u) == 1u);
  return 0;
}

static int regions() {
  uint32_t x0 = 3u, y0 = 5u, x1 = 7u, y1 = 9u;
  // Same scale: untouched.
  CHECK(D3D11DownscaleRegion(1u, 1u, 1u, 512u, 512u, &x0, &y0, &x1, &y1));
  CHECK(x0 == 3u && y0 == 5u && x1 == 7u && y1 == 9u);

  // Halved: even edges only.
  x0 = 2u; y0 = 4u; x1 = 10u; y1 = 1024u;
  CHECK(D3D11DownscaleRegion(2u, 1u, 1u, 512u, 512u, &x0, &y0, &x1, &y1));
  CHECK(x0 == 1u && y0 == 2u && x1 == 5u && y1 == 512u);
  for (uint32_t odd = 0; odd < 4u; odd++) {
    uint32_t r[4] = { 2u, 4u, 10u, 12u };
    r[odd] += 1u;
    CHECK(!D3D11DownscaleRegion(2u, 1u, 1u, 512u, 512u, &r[0], &r[1], &r[2], &r[3]));
    CHECK(r[odd] % 2u == 1u);  // left as it was
  }
  // Past the smaller mip, or empty.
  x0 = 0u; y0 = 0u; x1 = 1026u; y1 = 2u;
  CHECK(!D3D11DownscaleRegion(2u, 1u, 1u, 512u, 512u, &x0, &y0, &x1, &y1));
  x0 = 4u; y0 = 0u; x1 = 4u; y1 = 2u;
  CHECK(!D3D11DownscaleRegion(2u, 1u, 1u, 512u, 512u, &x0, &y0, &x1, &y1));

  // Compressed: whole blocks of the smaller mip, or up to its edge.
  x0 = 0u; y0 = 8u; x1 = 16u; y1 = 24u;
  CHECK(D3D11DownscaleRegion(2u, 4u, 4u, 512u, 512u, &x0, &y0, &x1, &y1));
  CHECK(x0 == 0u && y0 == 4u && x1 == 8u && y1 == 12u);
  x0 = 4u; y0 = 0u; x1 = 16u; y1 = 8u;
  CHECK(!D3D11DownscaleRegion(2u, 4u, 4u, 512u, 512u, &x0, &y0, &x1, &y1));
  x0 = 0u; y0 = 0u; x1 = 12u; y1 = 8u;
  CHECK(!D3D11DownscaleRegion(2u, 4u, 4u, 512u, 512u, &x0, &y0, &x1, &y1));
  x0 = 0u; y0 = 0u; x1 = 12u; y1 = 8u;
  CHECK(D3D11DownscaleRegion(2u, 4u, 4u, 6u, 6u, &x0, &y0, &x1, &y1));
  CHECK(x1 == 6u && y1 == 4u);
  // A quarter (two mips dropped, or box filtered twice): edges in fours.
  x0 = 8u; y0 = 4u; x1 = 24u; y1 = 16u;
  CHECK(D3D11DownscaleRegion(4u, 1u, 1u, 512u, 512u, &x0, &y0, &x1, &y1));
  CHECK(x0 == 2u && y0 == 1u && x1 == 6u && y1 == 4u);
  x0 = 2u; y0 = 0u; x1 = 8u; y1 = 8u;
  CHECK(!D3D11DownscaleRegion(4u, 1u, 1u, 512u, 512u, &x0, &y0, &x1, &y1));
  // Only powers of two.
  x0 = 0u; y0 = 0u; x1 = 6u; y1 = 6u;
  CHECK(!D3D11DownscaleRegion(3u, 1u, 1u, 512u, 512u, &x0, &y0, &x1, &y1));
  return 0;
}

static int bytes() {
  CHECK(D3D11DownscaleTextureBytes(1024u, 1024u, 1u, 1u, 1u, 4u) == 4194304u);
  CHECK(D3D11DownscaleTextureBytes(1024u, 1024u, 11u, 1u, 1u, 4u) == 5592404u);
  CHECK(D3D11DownscaleTextureBytes(512u, 512u, 10u, 1u, 1u, 4u) == 5592404u - 4194304u);
  // BC1: 8 bytes per 4x4 block, at least one block per mip.
  CHECK(D3D11DownscaleTextureBytes(1024u, 1024u, 11u, 4u, 4u, 8u) == 87383u * 8u);
  CHECK(D3D11DownscaleTextureBytes(2048u, 512u, 2u, 1u, 1u, 4u) == (2048u * 512u + 1024u * 256u) * 4u);
  return 0;
}

int main() {
  int failed = selection() || boxFilter() || srgb() || mipMapping() || dropCount() || regions() || bytes();
  if (!failed)
    std::printf("dxvk downscale: selection, box filter, sRGB, mips, regions and sizes as expected\n");
  return failed;
}
