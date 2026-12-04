/* Tests run natively and as static Android executables under QEMU. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/select.h>
#include "minzip/Zip.h"
#include "minzip/safe_iop.h"
#include <limits.h>
#include <stdint.h>
#include "aroma_pty.h"
#include "libs/fb/fb_drm/fb_drm_util.h"

#define CHECK(test) do { if (!(test)) { \
  fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #test); return 1; \
} } while (0)

/* DRM fourcc layouts must match the kernel's drm_fourcc.h bit order. */
static int test_drm_formats(void) {
  DRMFB_FORMAT f;
  CHECK(drmfb_format_info(DRM_FORMAT_XRGB8888, &f));
  CHECK(f.rpos == 16 && f.gpos == 8 && f.bpos == 0 && f.pixsz == 4 && f.fill == 0);
  CHECK(drmfb_format_info(DRM_FORMAT_XBGR8888, &f));
  CHECK(f.rpos == 0 && f.gpos == 8 && f.bpos == 16 && f.pixsz == 4 && f.fill == 0);
  CHECK(drmfb_format_info(DRM_FORMAT_ARGB8888, &f));
  CHECK(f.rpos == 16 && f.gpos == 8 && f.bpos == 0 && f.pixsz == 4 && f.fill == 0xff000000u);
  CHECK(drmfb_format_info(DRM_FORMAT_ABGR8888, &f));
  CHECK(f.rpos == 0 && f.gpos == 8 && f.bpos == 16 && f.pixsz == 4 && f.fill == 0xff000000u);
  CHECK(drmfb_format_info(DRM_FORMAT_RGBA8888, &f));
  CHECK(f.rpos == 24 && f.gpos == 16 && f.bpos == 8 && f.pixsz == 4 && f.fill == 0x000000ffu);
  CHECK(drmfb_format_info(DRM_FORMAT_BGRA8888, &f));
  CHECK(f.rpos == 8 && f.gpos == 16 && f.bpos == 24 && f.pixsz == 4 && f.fill == 0x000000ffu);
  CHECK(drmfb_format_info(DRM_FORMAT_RGB565, &f));
  CHECK(f.pixsz == 2);
  CHECK(!drmfb_format_info(DRMFB_FOURCC('N', 'V', '1', '2'), &f));
  CHECK(!drmfb_format_info(0, &f));
  CHECK(drmfb_fourcc_from_name("xrgb8888") == DRM_FORMAT_XRGB8888);
  CHECK(drmfb_fourcc_from_name("XBGR8888") == DRM_FORMAT_XBGR8888);
  CHECK(drmfb_fourcc_from_name("aRgB8888") == DRM_FORMAT_ARGB8888);
  CHECK(drmfb_fourcc_from_name("abgr8888") == DRM_FORMAT_ABGR8888);
  CHECK(drmfb_fourcc_from_name("rgba8888") == DRM_FORMAT_RGBA8888);
  CHECK(drmfb_fourcc_from_name("bgra8888") == DRM_FORMAT_BGRA8888);
  CHECK(drmfb_fourcc_from_name("rgb565") == DRM_FORMAT_RGB565);
  CHECK(drmfb_fourcc_from_name("bogus") == 0);
  CHECK(drmfb_fourcc_from_name("") == 0);
  CHECK(drmfb_fourcc_from_name(NULL) == 0);
  /* TWRP names pixel formats in memory byte order and maps them to DRM
   * fourcc in minui/graphics_drm.cpp, e.g. RGBX_8888 -> DRM_FORMAT_XBGR8888
   * (the format used by the surya recovery in the reported failure). */
  CHECK(drmfb_fourcc_from_minui("RGBX_8888") == DRM_FORMAT_XBGR8888);
  CHECK(drmfb_fourcc_from_minui("ABGR_8888") == DRM_FORMAT_RGBA8888);
  CHECK(drmfb_fourcc_from_minui("BGRA_8888") == DRM_FORMAT_ARGB8888);
  CHECK(drmfb_fourcc_from_minui("ARGB_8888") == DRM_FORMAT_BGRA8888);
  CHECK(drmfb_fourcc_from_minui("RGB_565") == DRM_FORMAT_RGB565);
  CHECK(drmfb_fourcc_from_minui("UNKNOWN") == 0);
  CHECK(drmfb_fourcc_from_minui("") == 0);
  CHECK(drmfb_fourcc_from_minui(NULL) == 0);
  puts("PASS drm: fourcc layouts, override names, minui property mapping");
  return 0;
}

static int test_drm_blt(void) {
  /* red, green, blue, white, black in RGB565 */
  const uint16_t px[5] = {0xF800, 0x07E0, 0x001F, 0xFFFF, 0x0000};
  const uint32_t expect_xrgb[5] =
    {0x00FF0000u, 0x0000FF00u, 0x000000FFu, 0x00FFFFFFu, 0x00000000u};
  const uint32_t expect_xbgr[5] =
    {0x000000FFu, 0x0000FF00u, 0x00FF0000u, 0x00FFFFFFu, 0x00000000u};
  uint32_t out[5];
  DRMFB_FORMAT f;
  CHECK(drmfb_format_info(DRM_FORMAT_XRGB8888, &f));
  drmfb_blt565to32(out, sizeof(out), px, sizeof(px), 5, 1, &f);
  CHECK(memcmp(out, expect_xrgb, sizeof(out)) == 0);
  CHECK(drmfb_format_info(DRM_FORMAT_XBGR8888, &f));
  drmfb_blt565to32(out, sizeof(out), px, sizeof(px), 5, 1, &f);
  CHECK(memcmp(out, expect_xbgr, sizeof(out)) == 0);
  /* formats with an alpha byte must stay opaque */
  CHECK(drmfb_format_info(DRM_FORMAT_ARGB8888, &f));
  drmfb_blt565to32(out, sizeof(out), px, sizeof(px), 5, 1, &f);
  CHECK(out[0] == 0xFFFF0000u && out[3] == 0xFFFFFFFFu);
  CHECK(drmfb_format_info(DRM_FORMAT_ABGR8888, &f));
  drmfb_blt565to32(out, sizeof(out), px, sizeof(px), 5, 1, &f);
  CHECK(out[0] == 0xFF0000FFu && out[2] == 0xFFFF0000u);
  CHECK(drmfb_format_info(DRM_FORMAT_RGBA8888, &f));
  drmfb_blt565to32(out, sizeof(out), px, sizeof(px), 5, 1, &f);
  CHECK(out[0] == 0xFF0000FFu && out[1] == 0x00FF00FFu);
  CHECK(drmfb_format_info(DRM_FORMAT_BGRA8888, &f));
  drmfb_blt565to32(out, sizeof(out), px, sizeof(px), 5, 1, &f);
  CHECK(out[0] == 0x0000FFFFu && out[2] == 0xFF0000FFu);
  /* padded pitches: guard bytes around a 3x2 area must stay untouched */
  CHECK(drmfb_format_info(DRM_FORMAT_XRGB8888, &f));
  uint16_t src[7 * 2];
  uint32_t dst[9 * 2];
  uint8_t *dst_bytes = (uint8_t *) dst;
  size_t i;
  for (i = 0; i < 7 * 2; ++i) src[i] = 0xFFFF;
  src[1] = 0xF800;           /* row 0, col 1: red */
  src[7 + 2] = 0x001F;       /* row 1, col 2: blue */
  memset(dst_bytes, 0xAA, sizeof(dst));
  drmfb_blt565to32(dst, 9 * 4, src, 7 * 2, 3, 2, &f);
  CHECK(dst[0] == 0x00FFFFFFu && dst[1] == 0x00FF0000u && dst[2] == 0x00FFFFFFu);
  CHECK(dst[9] == 0x00FFFFFFu && dst[10] == 0x00FFFFFFu && dst[11] == 0x000000FFu);
  for (i = 3 * 4; i < 9 * 4; ++i) {
    CHECK(dst_bytes[i] == 0xAA);
    CHECK(dst_bytes[9 * 4 + i] == 0xAA);
  }
  /* RGB565 scanout is a straight row copy */
  CHECK(drmfb_format_info(DRM_FORMAT_RGB565, &f));
  uint16_t copy[5];
  drmfb_blt565to32(copy, sizeof(copy), px, sizeof(px), 5, 1, &f);
  CHECK(memcmp(copy, px, sizeof(px)) == 0);
  /* snapshot converts a 32-bit scanout back into the RGB565 canvas */
  CHECK(drmfb_format_info(DRM_FORMAT_XRGB8888, &f));
  uint16_t back[5];
  drmfb_blt32to565(back, sizeof(back), expect_xrgb, sizeof(expect_xrgb), 5, 1, &f);
  CHECK(memcmp(back, px, sizeof(px)) == 0);
  puts("PASS drm: RGB565/scanout conversion, alpha fill, pitches, snapshot");
  return 0;
}

/* Expand-then-truncate is exact, so every RGB565 value must round-trip
 * through each 32-bit layout unchanged. */
static int test_drm_roundtrip(void) {
  const uint32_t n = 65536;
  uint16_t *src = (uint16_t *) malloc((size_t) n * 2);
  uint16_t *dst = (uint16_t *) malloc((size_t) n * 2);
  uint32_t *mid = (uint32_t *) malloc((size_t) n * 4);
  CHECK(src && dst && mid);
  uint32_t i;
  for (i = 0; i < n; ++i) src[i] = (uint16_t) i;
  size_t f;
  for (f = 0; f < sizeof(drmfb_formats) / sizeof(drmfb_formats[0]); ++f) {
    const DRMFB_FORMAT *fmt = &drmfb_formats[f];
    if (fmt->pixsz != 4) continue;
    drmfb_blt565to32(mid, n * 4, src, n * 2, n, 1, fmt);
    for (i = 0; i < n; ++i) {
      if ((mid[i] & fmt->fill) != fmt->fill) {
        fprintf(stderr, "FAIL fourcc %08x alpha fill at %u\n", fmt->fourcc, i);
        return 1;
      }
    }
    drmfb_blt32to565(dst, n * 2, mid, n * 4, n, 1, fmt);
    CHECK(memcmp(src, dst, (size_t) n * 2) == 0);
  }
  free(src);
  free(dst);
  free(mid);
  puts("PASS drm: all 65536 RGB565 values round-trip in every 32bit layout");
  return 0;
}

int main(int argc, char **argv) {
  ZipArchive archive;
  const ZipEntry *entry;
  char path[1024], data[8192];
  const char *names[] = {"stored.txt", "deflated.txt", "empty.txt"};
  size_t i;
  CHECK(argc == 2);
  CHECK(test_drm_formats() == 0);
  CHECK(test_drm_blt() == 0);
  CHECK(test_drm_roundtrip() == 0);
  int sum = 0;
  CHECK(safe_add(&sum, 20, 22) && sum == 42);
  CHECK(!safe_add(&sum, INT_MAX, 1));
  CHECK(!safe_add(&sum, INT_MIN, -1));
  uint32_t unsigned_sum = 0;
  CHECK(!safe_add(&unsigned_sum, UINT32_MAX, (uint32_t)1));
  puts("PASS checked integer arithmetic boundaries");
  snprintf(path, sizeof(path), "%s/valid.zip", argv[1]);
  CHECK(mzOpenZipArchive(path, &archive) == 0);
  CHECK(mzZipEntryCount(&archive) == 3);
  CHECK(mzFindZipEntry(&archive, "missing") == NULL);
  CHECK(mzGetZipEntryAt(&archive, 3) == NULL);
  for (i = 0; i < 3; ++i) {
    entry = mzFindZipEntry(&archive, names[i]);
    CHECK(entry != NULL);
    CHECK(mzIsZipEntryIntact(&archive, entry));
    memset(data, 0, sizeof(data));
    CHECK(mzReadZipEntry(&archive, entry, data, sizeof(data)));
    if (i < 2) CHECK(strcmp(data, "recovery-test\n") == 0);
    else CHECK(data[0] == 0);
  }
  entry = mzFindZipEntry(&archive, "deflated.txt");
  CHECK(!mzReadZipEntry(&archive, entry, data, 1));
  snprintf(path, sizeof(path), "%s/extracted.txt", argv[1]);
  int fd = open(path, O_CREAT | O_TRUNC | O_RDWR, 0600);
  CHECK(fd >= 0);
  CHECK(mzExtractZipEntryToFile(&archive, entry, fd));
  CHECK(lseek(fd, 0, SEEK_SET) == 0);
  memset(data, 0, sizeof(data));
  CHECK(read(fd, data, sizeof(data)) == 14);
  CHECK(strcmp(data, "recovery-test\n") == 0);
  close(fd);
  unlink(path);
  mzCloseZipArchive(&archive);
  snprintf(path, sizeof(path), "%s/corrupt-crc.zip", argv[1]);
  CHECK(mzOpenZipArchive(path, &archive) == 0);
  entry = mzFindZipEntry(&archive, "stored.txt");
  CHECK(entry != NULL);
  CHECK(!mzIsZipEntryIntact(&archive, entry));
  mzCloseZipArchive(&archive);
  const char *bad[] = {"truncated.zip", "garbage.zip", "missing.zip"};
  for (i = 0; i < 3; ++i) {
    snprintf(path, sizeof(path), "%s/%s", argv[1], bad[i]);
    CHECK(mzOpenZipArchive(path, &archive) != 0);
  }
  puts("PASS archive: stored/deflated/empty, CRC, buffer limits, extraction, invalid input");
  /* A real PTY requires devpts. QEMU chroot intentionally has no device nodes;
   * there we verify failure is handled instead of touching host /dev. */
  int master = -1, slave = -1;
  int result = aroma_openpty(&master, &slave, NULL, NULL, NULL);
  if (access("/dev/ptmx", F_OK) != 0) {
    CHECK(result == -1);
    puts("PASS pty: missing device handled");
  } else {
    CHECK(result == 0);
    CHECK(write(slave, "pty-test", 8) == 8);
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(master, &fds);
    struct timeval timeout = {2, 0};
    CHECK(select(master + 1, &fds, NULL, NULL, &timeout) == 1);
    memset(data, 0, sizeof(data));
    CHECK(read(master, data, sizeof(data)) == 8);
    CHECK(strcmp(data, "pty-test") == 0);
    close(master);
    close(slave);
    puts("PASS pty: open and data transfer");
  }
  return 0;
}
