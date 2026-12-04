/********************************************************************[libaroma]*
 * Copyright (C) 2011-2015 Ahmad Amarullah (http://amarullz.com/)
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *______________________________________________________________________________
 *
 * Filename    : fb_drm_util.h
 * Description : DRM pixel formats and RGB565 <-> scanout conversion
 *
 * + This is part of libaroma, an embedded ui toolkit.
 * + Pure helpers without libaroma, libdrm or kernel dependencies so the
 *   native/QEMU regression tests can exercise them on any host.
 * + DRM fourcc names describe the little-endian 32-bit word from MSB to
 *   LSB: DRM_FORMAT_XRGB8888 is 0x00RRGGBB (memory bytes B,G,R,X), while
 *   DRM_FORMAT_XBGR8888 is 0x00BBGGRR (memory bytes R,G,B,X).
 *
 */
#ifndef __libaroma_linux_fb_drm_util_h__
#define __libaroma_linux_fb_drm_util_h__

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <strings.h>

#define DRMFB_FOURCC(a, b, c, d) \
  ((uint32_t)(a) | ((uint32_t)(b) << 8) | \
   ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))

/* Values from the kernel's drm_fourcc.h (stable uAPI). */
#define DRM_FORMAT_XRGB8888 DRMFB_FOURCC('X', 'R', '2', '4')
#define DRM_FORMAT_XBGR8888 DRMFB_FOURCC('X', 'B', '2', '4')
#define DRM_FORMAT_ARGB8888 DRMFB_FOURCC('A', 'R', '2', '4')
#define DRM_FORMAT_ABGR8888 DRMFB_FOURCC('A', 'B', '2', '4')
#define DRM_FORMAT_RGBA8888 DRMFB_FOURCC('R', 'A', '2', '4')
#define DRM_FORMAT_BGRA8888 DRMFB_FOURCC('B', 'A', '2', '4')
#define DRM_FORMAT_RGB565   DRMFB_FOURCC('R', 'G', '1', '6')

#define DRM_FORMAT_MOD_LINEAR  0ULL
/* Implicit modifier used by the legacy ADDFB ioctl; dumb buffers are linear. */
#define DRM_FORMAT_MOD_INVALID 0x00ffffffffffffffULL

/*
 * Structure   : DRMFB_FORMAT
 * Descriptions: scanout layout for one DRM fourcc
 */
typedef struct {
  uint32_t fourcc;
  uint8_t  rpos;   /* red shift inside the 32-bit pixel */
  uint8_t  gpos;   /* green shift */
  uint8_t  bpos;   /* blue shift */
  uint8_t  pixsz;  /* bytes per pixel */
  uint32_t fill;   /* constant bits OR-ed in (opaque alpha where present) */
} DRMFB_FORMAT;

static const DRMFB_FORMAT drmfb_formats[] = {
  { DRM_FORMAT_XRGB8888, 16,  8,  0, 4, 0x00000000u },
  { DRM_FORMAT_XBGR8888,  0,  8, 16, 4, 0x00000000u },
  { DRM_FORMAT_ARGB8888, 16,  8,  0, 4, 0xff000000u },
  { DRM_FORMAT_ABGR8888,  0,  8, 16, 4, 0xff000000u },
  { DRM_FORMAT_RGBA8888, 24, 16,  8, 4, 0x000000ffu },
  { DRM_FORMAT_BGRA8888,  8, 16, 24, 4, 0x000000ffu },
  { DRM_FORMAT_RGB565,    0,  0,  0, 2, 0x00000000u }
};

/*
 * Function    : drmfb_format_info
 * Return Value: int (1 when supported)
 * Descriptions: look up the scanout layout of a DRM fourcc
 */
static inline int drmfb_format_info(uint32_t fourcc, DRMFB_FORMAT * out) {
  size_t i;
  for (i = 0; i < sizeof(drmfb_formats) / sizeof(drmfb_formats[0]); i++) {
    if (drmfb_formats[i].fourcc == fourcc) {
      if (out) {
        *out = drmfb_formats[i];
      }
      return 1;
    }
  }
  return 0;
}

/*
 * Function    : drmfb_fourcc_from_name
 * Return Value: uint32_t fourcc (0 when unknown)
 * Descriptions: parse an AROMA_DRM_FORMAT override value
 */
static inline uint32_t drmfb_fourcc_from_name(const char * name) {
  if (!name) {
    return 0;
  }
  if (!strcasecmp(name, "xrgb8888")) return DRM_FORMAT_XRGB8888;
  if (!strcasecmp(name, "xbgr8888")) return DRM_FORMAT_XBGR8888;
  if (!strcasecmp(name, "argb8888")) return DRM_FORMAT_ARGB8888;
  if (!strcasecmp(name, "abgr8888")) return DRM_FORMAT_ABGR8888;
  if (!strcasecmp(name, "rgba8888")) return DRM_FORMAT_RGBA8888;
  if (!strcasecmp(name, "bgra8888")) return DRM_FORMAT_BGRA8888;
  if (!strcasecmp(name, "rgb565"))   return DRM_FORMAT_RGB565;
  return 0;
}

/*
 * Function    : drmfb_fourcc_from_minui
 * Return Value: uint32_t fourcc (0 when unknown)
 * Descriptions: map the recovery's ro.minui.pixel_format property to the
 *               DRM fourcc minui/TWRP actually scans out. TWRP names formats
 *               in memory byte order (minui/graphics.cpp) and converts them
 *               in minui/graphics_drm.cpp, e.g. RGBX_8888 -> XBGR8888.
 */
static inline uint32_t drmfb_fourcc_from_minui(const char * name) {
  if (!name || !name[0]) {
    return 0;
  }
  if (!strcmp(name, "ABGR_8888")) return DRM_FORMAT_RGBA8888;
  if (!strcmp(name, "RGBX_8888")) return DRM_FORMAT_XBGR8888;
  if (!strcmp(name, "BGRA_8888")) return DRM_FORMAT_ARGB8888;
  if (!strcmp(name, "ARGB_8888")) return DRM_FORMAT_BGRA8888;
  if (!strcmp(name, "RGB_565"))   return DRM_FORMAT_RGB565;
  return 0;
}

/*
 * Function    : drmfb_blt565to32
 * Return Value: void
 * Descriptions: convert an RGB565 canvas area into a 32-bit (or RGB565)
 *               scanout buffer. Pitches are in bytes; src/dst point at the
 *               first pixel of the area.
 */
static inline void drmfb_blt565to32(
    void * dst, uint32_t dst_pitch,
    const void * src, uint32_t src_pitch,
    uint32_t w, uint32_t h, const DRMFB_FORMAT * fmt) {
  uint32_t x, y;
  for (y = 0; y < h; y++) {
    uint8_t * drow = (uint8_t *) dst + (size_t) y * dst_pitch;
    const uint8_t * srow = (const uint8_t *) src + (size_t) y * src_pitch;
    if (fmt->pixsz == 2) {
      memcpy(drow, srow, (size_t) w * 2);
    }
    else {
      const uint16_t * s = (const uint16_t *) srow;
      uint32_t * d = (uint32_t *) drow;
      for (x = 0; x < w; x++) {
        uint32_t p = s[x];
        uint32_t r = (p >> 11) & 0x1f;
        uint32_t g = (p >> 5) & 0x3f;
        uint32_t b = p & 0x1f;
        r = (r << 3) | (r >> 2);
        g = (g << 2) | (g >> 4);
        b = (b << 3) | (b >> 2);
        d[x] = fmt->fill | (r << fmt->rpos) |
          (g << fmt->gpos) | (b << fmt->bpos);
      }
    }
  }
}

/*
 * Function    : drmfb_blt32to565
 * Return Value: void
 * Descriptions: convert a 32-bit (or RGB565) scanout buffer back into an
 *               RGB565 canvas (snapshot). Pitches are in bytes.
 */
static inline void drmfb_blt32to565(
    void * dst, uint32_t dst_pitch,
    const void * src, uint32_t src_pitch,
    uint32_t w, uint32_t h, const DRMFB_FORMAT * fmt) {
  uint32_t x, y;
  for (y = 0; y < h; y++) {
    uint8_t * drow = (uint8_t *) dst + (size_t) y * dst_pitch;
    const uint8_t * srow = (const uint8_t *) src + (size_t) y * src_pitch;
    if (fmt->pixsz == 2) {
      memcpy(drow, srow, (size_t) w * 2);
    }
    else {
      const uint32_t * s = (const uint32_t *) srow;
      uint16_t * d = (uint16_t *) drow;
      for (x = 0; x < w; x++) {
        uint32_t p = s[x];
        uint32_t r = (p >> fmt->rpos) & 0xff;
        uint32_t g = (p >> fmt->gpos) & 0xff;
        uint32_t b = (p >> fmt->bpos) & 0xff;
        d[x] = (uint16_t) (((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
      }
    }
  }
}

#endif /* __libaroma_linux_fb_drm_util_h__ */
