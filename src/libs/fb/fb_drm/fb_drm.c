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
 * Filename    : fb_drm.c
 * Description : linux DRM/KMS display driver for DRM-only devices
 *
 * + This is part of libaroma, an embedded ui toolkit.
 * + Two operating paths:
 *   - BORROW: the recovery UI (TWRP/PBRP minui) holds DRM master and keeps
 *     scanning out its own dumb buffer while AROMA runs (the recovery is
 *     SIGSTOP-ed by the updater). SET_MASTER fails, so instead render
 *     directly into that live scanout buffer, obtained via GETFB2/GETFB +
 *     MAP_DUMB. Those ioctls need no master, only root (CAP_SYS_ADMIN),
 *     which recovery has. No mode is changed; when AROMA exits the
 *     recovery simply redraws its UI, exactly like the fbdev backend.
 *   - MASTER: nobody else holds DRM master (e.g. headless recovery).
 *     Take master, create two dumb buffers, modeset the active connector
 *     and page-flip between buffers. The previous CRTC state is saved and
 *     restored on release.
 *
 */
#ifndef __libaroma_linux_fb_drm_driver_c__
#define __libaroma_linux_fb_drm_driver_c__

#include "fb_drm.h"

/*
 * Function    : DRMFB_ioctl
 * Return Value: int
 * Descriptions: ioctl wrapper that retries on EINTR
 */
static int DRMFB_ioctl(int fd, unsigned long request, void * arg) {
  int ret;
  do {
    ret = ioctl(fd, request, arg);
  } while ((ret < 0) && (errno == EINTR));
  return ret;
}

/*
 * Function    : DRMFB_free_resources
 * Return Value: void
 * Descriptions: free card resource arrays
 */
static void DRMFB_free_resources(DRMFB_RESOURCES * res) {
  free(res->crtcs);
  free(res->connectors);
  memset(res, 0, sizeof(DRMFB_RESOURCES));
}

/*
 * Function    : DRMFB_free_display
 * Return Value: void
 * Descriptions: free connector arrays
 */
static void DRMFB_free_display(DRMFB_DISPLAY * d) {
  free(d->modes);
  free(d->encoders);
  memset(d, 0, sizeof(DRMFB_DISPLAY));
}

/*
 * Function    : DRMFB_get_resources
 * Return Value: byte
 * Descriptions: two-pass DRM_IOCTL_MODE_GETRESOURCES
 */
static byte DRMFB_get_resources(int fd, DRMFB_RESOURCES * res) {
  struct drm_mode_card_res r;
  memset(&r, 0, sizeof(r));
  memset(res, 0, sizeof(DRMFB_RESOURCES));
  if (DRMFB_ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &r) < 0) {
    return 0;
  }
  if (r.count_crtcs) {
    res->crtcs = (uint32_t *) calloc(r.count_crtcs, sizeof(uint32_t));
    if (!res->crtcs) {
      return 0;
    }
  }
  if (r.count_connectors) {
    res->connectors = (uint32_t *) calloc(r.count_connectors, sizeof(uint32_t));
    if (!res->connectors) {
      free(res->crtcs);
      res->crtcs = NULL;
      return 0;
    }
  }
  uint32_t ncrtcs = r.count_crtcs;
  uint32_t nconns = r.count_connectors;
  r.crtc_id_ptr = (uint64_t) (uintptr_t) res->crtcs;
  r.connector_id_ptr = (uint64_t) (uintptr_t) res->connectors;
  if (DRMFB_ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &r) < 0) {
    DRMFB_free_resources(res);
    return 0;
  }
  /* hotplug may grow the counts between calls; keep only what we allocated */
  res->count_crtcs = (r.count_crtcs > ncrtcs) ? ncrtcs : r.count_crtcs;
  res->count_connectors = (r.count_connectors > nconns) ? nconns : r.count_connectors;
  return 1;
}

/*
 * Function    : DRMFB_get_connector
 * Return Value: byte
 * Descriptions: two-pass DRM_IOCTL_MODE_GETCONNECTOR (modes + encoders)
 */
static byte DRMFB_get_connector(int fd, uint32_t id, DRMFB_DISPLAY * d) {
  struct drm_mode_get_connector * c = &d->conn;
  memset(c, 0, sizeof(struct drm_mode_get_connector));
  c->connector_id = id;
  if (DRMFB_ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, c) < 0) {
    return 0;
  }
  d->connector_id = id;
  if (c->count_modes) {
    d->modes = (struct drm_mode_modeinfo *)
      calloc(c->count_modes, sizeof(struct drm_mode_modeinfo));
    if (!d->modes) {
      return 0;
    }
  }
  if (c->count_encoders) {
    d->encoders = (uint32_t *) calloc(c->count_encoders, sizeof(uint32_t));
    if (!d->encoders) {
      free(d->modes);
      d->modes = NULL;
      return 0;
    }
  }
  uint32_t nmodes = c->count_modes;
  uint32_t nencoders = c->count_encoders;
  c->modes_ptr = (uint64_t) (uintptr_t) d->modes;
  c->encoders_ptr = (uint64_t) (uintptr_t) d->encoders;
  if (DRMFB_ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, c) < 0) {
    free(d->modes);
    d->modes = NULL;
    free(d->encoders);
    d->encoders = NULL;
    return 0;
  }
  if (c->count_modes > nmodes) {
    c->count_modes = nmodes;
  }
  if (c->count_encoders > nencoders) {
    c->count_encoders = nencoders;
  }
  return 1;
}

/*
 * Function    : DRMFB_find_display
 * Return Value: byte
 * Descriptions: pick the connector the recovery is scanning out on;
 *               fall back to the first connected connector with modes
 */
static byte DRMFB_find_display(DRMFB_INTERNALP mi) {
  DRMFB_DISPLAY best;
  memset(&best, 0, sizeof(best));
  uint32_t i;
  for (i = 0; i < mi->res.count_connectors; i++) {
    DRMFB_DISPLAY cur;
    memset(&cur, 0, sizeof(cur));
    if (!DRMFB_get_connector(mi->fd, mi->res.connectors[i], &cur)) {
      continue;
    }
    if ((cur.conn.connection != DRM_MODE_CONNECTED) || (!cur.conn.count_modes)) {
      DRMFB_free_display(&cur);
      continue;
    }
    if (cur.conn.encoder_id) {
      struct drm_mode_get_encoder enc;
      memset(&enc, 0, sizeof(enc));
      enc.encoder_id = cur.conn.encoder_id;
      if ((DRMFB_ioctl(mi->fd, DRM_IOCTL_MODE_GETENCODER, &enc) == 0) &&
          enc.crtc_id) {
        struct drm_mode_crtc crtc;
        memset(&crtc, 0, sizeof(crtc));
        crtc.crtc_id = enc.crtc_id;
        if (DRMFB_ioctl(mi->fd, DRM_IOCTL_MODE_GETCRTC, &crtc) == 0) {
          cur.crtc = crtc;
          cur.crtc_id = enc.crtc_id;
          cur.active = (crtc.mode_valid && crtc.fb_id) ? 1 : 0;
        }
      }
    }
    if (cur.active) {
      /* the display the recovery already drives is the right one */
      DRMFB_free_display(&best);
      best = cur;
      break;
    }
    if (!best.connector_id) {
      best = cur;
    }
    else {
      DRMFB_free_display(&cur);
    }
  }
  if (!best.connector_id) {
    return 0;
  }
  mi->disp = best;
  return 1;
}

/*
 * Function    : DRMFB_open_display
 * Return Value: byte
 * Descriptions: open a DRM card with dumb buffers and a connected display
 */
static byte DRMFB_open_display(DRMFB_INTERNALP mi) {
  const char * force = getenv("AROMA_DRM_DEVICE");
  char path[256];
  int i;
  for (i = 0; i < DRMFB_MAX_CARDS; i++) {
    if (force && force[0]) {
      if (i > 0) {
        break;
      }
      snprintf(path, sizeof(path), "%s", force);
    }
    else {
      snprintf(path, sizeof(path), "/dev/dri/card%d", i);
    }
    int fd = open(path, O_RDWR | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) {
      continue;
    }
    struct drm_get_cap cap;
    memset(&cap, 0, sizeof(cap));
    cap.capability = DRM_CAP_DUMB_BUFFER;
    if ((DRMFB_ioctl(fd, DRM_IOCTL_GET_CAP, &cap) < 0) || (!cap.value)) {
      close(fd);
      continue;
    }
    mi->fd = fd;
    if ((!DRMFB_get_resources(fd, &mi->res)) ||
        (!mi->res.count_crtcs) || (!mi->res.count_connectors) ||
        (!DRMFB_find_display(mi))) {
      DRMFB_free_resources(&mi->res);
      close(fd);
      mi->fd = -1;
      continue;
    }
    ALOGI("DRMFB opened %s (connector %u, crtc %u, active %d)",
      path, mi->disp.connector_id, mi->disp.crtc_id, mi->disp.active);
    return 1;
  }
  ALOGE("DRMFB no DRM/KMS device with a connected display");
  return 0;
}

/*
 * Function    : DRMFB_create_buffers
 * Return Value: byte
 * Descriptions: master path - two 32bpp dumb buffers with the first
 *               supported pixel format
 */
static byte DRMFB_create_buffers(LIBAROMA_FBP me, int w, int h) {
  DRMFB_INTERNALP mi = (DRMFB_INTERNALP) me->internal;
  uint32_t candidates[5];
  int nc = 0;
  const char * fmt_env = getenv("AROMA_DRM_FORMAT");
  if (fmt_env && fmt_env[0]) {
    DRMFB_FORMAT fi;
    uint32_t f = drmfb_fourcc_from_name(fmt_env);
    if (f && drmfb_format_info(f, &fi) && (fi.pixsz == 4)) {
      candidates[nc++] = f;
    }
    else {
      ALOGW("DRMFB ignoring AROMA_DRM_FORMAT='%s' for modeset path", fmt_env);
    }
  }
  candidates[nc++] = DRM_FORMAT_XRGB8888;
  candidates[nc++] = DRM_FORMAT_XBGR8888;
  candidates[nc++] = DRM_FORMAT_ARGB8888;
  candidates[nc++] = DRM_FORMAT_ABGR8888;

  int i;
  for (i = 0; i < 2; i++) {
    DRMFB_BUFFER * b = &mi->buf[i];
    struct drm_mode_create_dumb creq;
    memset(&creq, 0, sizeof(creq));
    creq.width = w;
    creq.height = h;
    creq.bpp = 32;
    if (DRMFB_ioctl(mi->fd, DRM_IOCTL_MODE_CREATE_DUMB, &creq) < 0) {
      ALOGE("DRMFB CREATE_DUMB failed: %s", strerror(errno));
      return 0;
    }
    b->handle = creq.handle;
    b->pitch = creq.pitch;
    b->map_size = creq.size;
    b->owned = 1;

    struct drm_mode_fb_cmd2 freq;
    memset(&freq, 0, sizeof(freq));
    freq.width = w;
    freq.height = h;
    freq.handles[0] = creq.handle;
    freq.pitches[0] = creq.pitch;
    if (i == 0) {
      int c;
      for (c = 0; c < nc; c++) {
        freq.pixel_format = candidates[c];
        if (DRMFB_ioctl(mi->fd, DRM_IOCTL_MODE_ADDFB2, &freq) == 0) {
          break;
        }
      }
      if (c >= nc) {
        ALOGE("DRMFB ADDFB2 failed for all 32bit formats: %s", strerror(errno));
        return 0;
      }
      drmfb_format_info(candidates[c], &mi->fmt);
    }
    else {
      freq.pixel_format = mi->fmt.fourcc;
      if (DRMFB_ioctl(mi->fd, DRM_IOCTL_MODE_ADDFB2, &freq) < 0) {
        ALOGE("DRMFB ADDFB2 failed: %s", strerror(errno));
        return 0;
      }
    }
    b->fb_id = freq.fb_id;

    struct drm_mode_map_dumb mreq;
    memset(&mreq, 0, sizeof(mreq));
    mreq.handle = creq.handle;
    if (DRMFB_ioctl(mi->fd, DRM_IOCTL_MODE_MAP_DUMB, &mreq) < 0) {
      ALOGE("DRMFB MAP_DUMB failed: %s", strerror(errno));
      return 0;
    }
    b->map_base = mmap(NULL, creq.size, PROT_READ | PROT_WRITE,
      MAP_SHARED, mi->fd, (off_t) mreq.offset);
    if (b->map_base == MAP_FAILED) {
      b->map_base = NULL;
      ALOGE("DRMFB mmap dumb buffer failed: %s", strerror(errno));
      return 0;
    }
    b->map = (bytep) b->map_base;
    /* black instead of uninitialized garbage for the first modeset */
    memset(b->map_base, 0, creq.size);
  }
  return 1;
}

/*
 * Function    : DRMFB_setup_master
 * Return Value: byte
 * Descriptions: master path - own buffers + modeset, saving previous state
 */
static byte DRMFB_setup_master(LIBAROMA_FBP me) {
  DRMFB_INTERNALP mi = (DRMFB_INTERNALP) me->internal;
  DRMFB_DISPLAY * d = &mi->disp;

  if (!d->crtc_id) {
    /* inactive connector: find an encoder/CRTC combination */
    uint32_t e, c;
    for (e = 0; (e < d->conn.count_encoders) && (!d->crtc_id); e++) {
      struct drm_mode_get_encoder enc;
      memset(&enc, 0, sizeof(enc));
      enc.encoder_id = d->encoders[e];
      if (DRMFB_ioctl(mi->fd, DRM_IOCTL_MODE_GETENCODER, &enc) < 0) {
        continue;
      }
      for (c = 0; c < mi->res.count_crtcs; c++) {
        if (enc.possible_crtcs & (1u << c)) {
          d->crtc_id = mi->res.crtcs[c];
          break;
        }
      }
    }
    if (!d->crtc_id) {
      ALOGE("DRMFB no CRTC available for connector %u", d->connector_id);
      return 0;
    }
    memset(&d->crtc, 0, sizeof(d->crtc));
    d->crtc.crtc_id = d->crtc_id;
    if (DRMFB_ioctl(mi->fd, DRM_IOCTL_MODE_GETCRTC, &d->crtc) < 0) {
      ALOGE("DRMFB GETCRTC failed: %s", strerror(errno));
      return 0;
    }
  }
  mi->saved_crtc = d->crtc;
  mi->saved_valid = 1;

  if (d->active) {
    mi->mode = d->crtc.mode;
  }
  else {
    uint32_t m, pick = 0;
    for (m = 0; m < d->conn.count_modes; m++) {
      if (d->modes[m].type & DRM_MODE_TYPE_PREFERRED) {
        pick = m;
        break;
      }
    }
    mi->mode = d->modes[pick];
  }
  int w = mi->mode.hdisplay;
  int h = mi->mode.vdisplay;
  if ((w <= 0) || (h <= 0)) {
    ALOGE("DRMFB invalid display mode %dx%d", w, h);
    return 0;
  }

  if (!DRMFB_create_buffers(me, w, h)) {
    return 0;
  }

  struct drm_mode_crtc set;
  memset(&set, 0, sizeof(set));
  set.crtc_id = d->crtc_id;
  set.fb_id = mi->buf[0].fb_id;
  set.set_connectors_ptr = (uint64_t) (uintptr_t) &d->connector_id;
  set.count_connectors = 1;
  set.mode_valid = 1;
  set.mode = mi->mode;
  if (DRMFB_ioctl(mi->fd, DRM_IOCTL_MODE_SETCRTC, &set) < 0) {
    ALOGE("DRMFB SETCRTC failed: %s", strerror(errno));
    return 0;
  }
  mi->modeset_done = 1;
  mi->front = 0;
  me->w = w;
  me->h = h;
  me->sz = w * h;
  ALOGI("DRMFB master path: %dx%d, own dumb buffers", w, h);
  return 1;
}

/*
 * Function    : DRMFB_borrow_format
 * Return Value: uint32_t fourcc
 * Descriptions: resolve the borrowed scanout pixel format. Priority:
 *               AROMA_DRM_FORMAT override, GETFB2 fourcc, the recovery's
 *               ro.minui.pixel_format property, then an XRGB8888 guess.
 */
static uint32_t DRMFB_borrow_format(uint32_t detected, uint8_t pixsz) {
  DRMFB_FORMAT fi;
  const char * env = getenv("AROMA_DRM_FORMAT");
  if (env && env[0]) {
    uint32_t f = drmfb_fourcc_from_name(env);
    if (f && drmfb_format_info(f, &fi) && (fi.pixsz == pixsz)) {
      return f;
    }
    ALOGW("DRMFB ignoring AROMA_DRM_FORMAT='%s' (unknown or bpp mismatch)", env);
  }
  if (detected) {
    return detected;
  }
#ifdef __ANDROID__
  char prop[PROP_VALUE_MAX];
  memset(prop, 0, sizeof(prop));
  __system_property_get("ro.minui.pixel_format", prop);
  uint32_t f = drmfb_fourcc_from_minui(prop);
  if (f && drmfb_format_info(f, &fi) && (fi.pixsz == pixsz)) {
    ALOGI("DRMFB scanout format from ro.minui.pixel_format=%s", prop);
    return f;
  }
#endif
  if (pixsz == 2) {
    return DRM_FORMAT_RGB565;
  }
  ALOGW("DRMFB assuming XRGB8888 scanout; set AROMA_DRM_FORMAT if colors look swapped");
  return DRM_FORMAT_XRGB8888;
}

/*
 * Function    : DRMFB_unmap_scanout
 * Return Value: void
 * Descriptions: drop the borrowed scanout mapping and GEM handle
 */
static void DRMFB_unmap_scanout(DRMFB_INTERNALP mi) {
  DRMFB_BUFFER * b = &mi->buf[0];
  if (b->map_base) {
    munmap(b->map_base, b->map_size);
    b->map_base = NULL;
    b->map = NULL;
  }
  if (b->handle) {
    struct drm_gem_close g;
    memset(&g, 0, sizeof(g));
    g.handle = b->handle;
    DRMFB_ioctl(mi->fd, DRM_IOCTL_GEM_CLOSE, &g);
    b->handle = 0;
  }
  b->pitch = 0;
  b->map_size = 0;
  mi->scanout_fb_id = 0;
}

/*
 * Function    : DRMFB_map_scanout
 * Return Value: byte
 * Descriptions: map the recovery framebuffer currently on the CRTC
 */
static byte DRMFB_map_scanout(LIBAROMA_FBP me, struct drm_mode_crtc * crtc) {
  DRMFB_INTERNALP mi = (DRMFB_INTERNALP) me->internal;
  int w = mi->mode.hdisplay;
  int h = mi->mode.vdisplay;
  uint32_t detected = 0;
  uint8_t pixsz = 0;
  uint32_t fbw = 0, fbh = 0;
  uint64_t plane_offset = 0;
  uint64_t modifier = DRM_FORMAT_MOD_LINEAR;
  DRMFB_BUFFER * b = &mi->buf[0];

  struct drm_mode_fb_cmd2 f2;
  memset(&f2, 0, sizeof(f2));
  f2.fb_id = crtc->fb_id;
  if (DRMFB_ioctl(mi->fd, DRM_IOCTL_MODE_GETFB2, &f2) == 0) {
    if (f2.handles[1] || f2.handles[2] || f2.handles[3]) {
      ALOGE("DRMFB multi-plane scanout buffer is not supported");
      return 0;
    }
    b->handle = f2.handles[0];
    b->pitch = f2.pitches[0];
    plane_offset = f2.offsets[0];
    modifier = f2.modifier[0];
    detected = f2.pixel_format;
    fbw = f2.width;
    fbh = f2.height;
    DRMFB_FORMAT fi;
    if (drmfb_format_info(detected, &fi)) {
      pixsz = fi.pixsz;
    }
    b->map_size = plane_offset + ((uint64_t) b->pitch * f2.height);
  }
  else if (errno == ENOTTY) {
    /* kernel older than 4.15: GETFB has no fourcc, only bpp */
    struct drm_mode_fb_cmd f1;
    memset(&f1, 0, sizeof(f1));
    f1.fb_id = crtc->fb_id;
    if (DRMFB_ioctl(mi->fd, DRM_IOCTL_MODE_GETFB, &f1) < 0) {
      ALOGE("DRMFB GETFB failed: %s", strerror(errno));
      return 0;
    }
    b->handle = f1.handle;
    b->pitch = f1.pitch;
    fbw = f1.width;
    fbh = f1.height;
    if (f1.bpp == 16) {
      pixsz = 2;
      detected = DRM_FORMAT_RGB565;
    }
    else if (f1.bpp == 32) {
      pixsz = 4;
    }
    else {
      ALOGE("DRMFB scanout bpp %u is not supported", f1.bpp);
      return 0;
    }
    b->map_size = (uint64_t) b->pitch * f1.height;
  }
  else {
    ALOGE("DRMFB GETFB2 failed: %s", strerror(errno));
    return 0;
  }

  if (!b->handle) {
    ALOGE("DRMFB cannot access the recovery scanout buffer (root/CAP_SYS_ADMIN required)");
    return 0;
  }
  if ((crtc->x + (uint32_t) w > fbw) ||
      (crtc->y + (uint32_t) h > fbh)) {
    ALOGE("DRMFB scanout buffer %ux%u too small for mode %dx%d at pan %u,%u",
      fbw, fbh, w, h, crtc->x, crtc->y);
    return 0;
  }
  if ((modifier != DRM_FORMAT_MOD_LINEAR) &&
      (modifier != DRM_FORMAT_MOD_INVALID)) {
    ALOGE("DRMFB tiled/compressed scanout buffer is not supported");
    return 0;
  }
  if (!pixsz) {
    ALOGE("DRMFB unsupported scanout fourcc %08x", detected);
    return 0;
  }

  uint32_t fourcc = DRMFB_borrow_format(detected, pixsz);
  if (!drmfb_format_info(fourcc, &mi->fmt)) {
    ALOGE("DRMFB unsupported scanout format %08x", fourcc);
    return 0;
  }
  if (b->pitch < (uint32_t) w * mi->fmt.pixsz) {
    ALOGE("DRMFB scanout pitch %u too small for %dx%d", b->pitch, w, h);
    return 0;
  }

  struct drm_mode_map_dumb mreq;
  memset(&mreq, 0, sizeof(mreq));
  mreq.handle = b->handle;
  if (DRMFB_ioctl(mi->fd, DRM_IOCTL_MODE_MAP_DUMB, &mreq) < 0) {
    ALOGE("DRMFB MAP_DUMB failed (scanout buffer not mmap-able): %s",
      strerror(errno));
    return 0;
  }
  b->map_base = mmap(NULL, b->map_size, PROT_READ | PROT_WRITE,
    MAP_SHARED, mi->fd, (off_t) mreq.offset);
  if (b->map_base == MAP_FAILED) {
    b->map_base = NULL;
    ALOGE("DRMFB mmap scanout buffer failed: %s", strerror(errno));
    return 0;
  }
  b->map = ((bytep) b->map_base) + plane_offset +
    ((uint64_t) crtc->y * b->pitch) +
    ((uint64_t) crtc->x * mi->fmt.pixsz);
  mi->scanout_fb_id = crtc->fb_id;
  ALOGI("DRMFB mapped recovery scanout fb %u (%dx%d, pitch %u)",
    mi->scanout_fb_id, w, h, b->pitch);
  return 1;
}

/*
 * Function    : DRMFB_setup_borrow
 * Return Value: byte
 * Descriptions: borrow path - render into the recovery's live scanout buffer
 */
static byte DRMFB_setup_borrow(LIBAROMA_FBP me) {
  DRMFB_INTERNALP mi = (DRMFB_INTERNALP) me->internal;
  DRMFB_DISPLAY * d = &mi->disp;
  if (!d->active) {
    ALOGE("DRMFB display is inactive and DRM master is held by another process");
    return 0;
  }
  mi->mode = d->crtc.mode;
  int w = mi->mode.hdisplay;
  int h = mi->mode.vdisplay;
  if ((w <= 0) || (h <= 0)) {
    ALOGE("DRMFB invalid active mode %dx%d", w, h);
    return 0;
  }
  if (!DRMFB_map_scanout(me, &d->crtc)) {
    return 0;
  }
  mi->borrowed = 1;
  mi->front = 0;
  me->w = w;
  me->h = h;
  me->sz = w * h;
  ALOGI("DRMFB borrow path: %dx%d (recovery keeps DRM master)", w, h);
  return 1;
}

/*
 * Function    : DRMFB_wait_flip
 * Return Value: void
 * Descriptions: wait for the pending page flip event (bounded so a lost
 *               event cannot hang the UI)
 */
static void DRMFB_wait_flip(DRMFB_INTERNALP mi) {
  if (!mi->flip_pending) {
    return;
  }
  int timeout_ms = 2000;
  union {
    uint64_t align;
    char bytes[4096];
  } buf;
  while (mi->flip_pending && (timeout_ms > 0)) {
    struct pollfd pfd;
    pfd.fd = mi->fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    int pr = poll(&pfd, 1, 100);
    if (pr < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if (pr == 0) {
      timeout_ms -= 100;
      continue;
    }
    ssize_t len = read(mi->fd, buf.bytes, sizeof(buf.bytes));
    if (len < 0) {
      if ((errno == EINTR) || (errno == EAGAIN)) {
        continue;
      }
      break;
    }
    if (len == 0) {
      break;
    }
    ssize_t off = 0;
    while (off + (ssize_t) sizeof(struct drm_event) <= len) {
      struct drm_event * e = (struct drm_event *) (buf.bytes + off);
      if ((e->length < sizeof(struct drm_event)) ||
          (off + (ssize_t) e->length > len)) {
        break;
      }
      if (((e->type == DRM_EVENT_FLIP_COMPLETE) ||
           (e->type == DRM_EVENT_VBLANK)) &&
          (e->length >= sizeof(struct drm_event_vblank))) {
        struct drm_event_vblank * v = (struct drm_event_vblank *) e;
        if (v->user_data == mi->flip_token) {
          mi->flip_pending = 0;
        }
      }
      off += e->length;
    }
  }
  if (mi->flip_pending) {
    ALOGW("DRMFB page flip event timeout");
    mi->flip_pending = 0;
  }
}

/*
 * Function    : DRMFB_set_dpi
 * Return Value: void
 * Descriptions: compute DPI from the connector's physical size, with the
 *               same fallback as the fbdev driver
 */
static void DRMFB_set_dpi(LIBAROMA_FBP me) {
  DRMFB_INTERNALP mi = (DRMFB_INTERNALP) me->internal;
  int fallback = (MIN(me->w, me->h) / 160) * 80;
  int dpi = 0;
  uint32_t mm_w = mi->disp.conn.mm_width;
  uint32_t mm_h = mi->disp.conn.mm_height;
  if ((mm_w > 0) && (mm_h > 0)) {
    dpi = (int) round(me->w / (mm_w * 0.039370) / 80) * 80;
  }
  if ((dpi < 160) || (dpi > 960)) {
    dpi = fallback;
  }
#ifdef __ANDROID__
  char value[PROP_VALUE_MAX];
  memset(value, 0, sizeof(value));
  if (__system_property_get("ro.sf.lcd_density", value) > 0) {
    char * end;
    long parsed = strtol(value, &end, 10);
    if ((end != value) && (*end == '\0') &&
        (parsed >= 160) && (parsed <= 960)) {
      dpi = (int) parsed;
    }
  }
#endif
  if ((dpi < 160) || (dpi > 960)) {
    dpi = 160;
  }
  me->dpi = dpi;
}

/*
 * Function    : DRMFB_init
 * Return Value: byte
 * Descriptions: init DRM/KMS display
 */
byte DRMFB_init(LIBAROMA_FBP me) {
  ALOGV("DRMFB initializing internal data");
  DRMFB_INTERNALP mi = (DRMFB_INTERNALP) calloc(1, sizeof(DRMFB_INTERNAL));
  if (!mi) {
    ALOGE("DRMFB cannot allocate internal data");
    return 0;
  }
  mi->fd = -1;
  me->internal = (voidp) mi;
  me->release = &DRMFB_release;
  pthread_mutex_init(&mi->mutex, NULL);

  if (!DRMFB_open_display(mi)) {
    goto error;
  }

  /* While the recovery UI runs it holds DRM master; failing here is
   * expected and selects the borrow path. */
  mi->master = (DRMFB_ioctl(mi->fd, DRM_IOCTL_SET_MASTER, NULL) == 0) ? 1 : 0;

  if (mi->master) {
    if (!DRMFB_setup_master(me)) {
      goto error;
    }
  }
  else {
    if (!DRMFB_setup_borrow(me)) {
      goto error;
    }
  }

  me->sync = &DRMFB_sync;
  me->snapshoot = &DRMFB_snapshoot;
  DRMFB_set_dpi(me);
  ALOGI("DRMFB fourcc %08x (%u bytes/pixel), %dx%d - %d dpi",
    mi->fmt.fourcc, mi->fmt.pixsz, me->w, me->h, me->dpi);
  return 1;

error:
  DRMFB_release(me);
  return 0;
} /* End of DRMFB_init */

/*
 * Function    : DRMFB_release
 * Return Value: void
 * Descriptions: release DRM display; restore the recovery's CRTC when we
 *               modeset. Safe on partially initialized state.
 */
void DRMFB_release(LIBAROMA_FBP me) {
  if ((me == NULL) || (me->internal == NULL)) {
    return;
  }
  DRMFB_INTERNALP mi = (DRMFB_INTERNALP) me->internal;
  if (mi->fd >= 0) {
    if (mi->master && (!mi->borrowed)) {
      DRMFB_wait_flip(mi);
      if (mi->modeset_done) {
        /* put the previous owner's framebuffer back on screen */
        struct drm_mode_crtc set;
        memset(&set, 0, sizeof(set));
        if (mi->saved_valid && mi->saved_crtc.mode_valid) {
          set = mi->saved_crtc;
          set.set_connectors_ptr =
            (uint64_t) (uintptr_t) &mi->disp.connector_id;
          set.count_connectors = 1;
        }
        else {
          /* display was off: disable the CRTC again */
          set.crtc_id = mi->disp.crtc_id;
        }
        if (DRMFB_ioctl(mi->fd, DRM_IOCTL_MODE_SETCRTC, &set) < 0) {
          ALOGW("DRMFB restoring CRTC failed: %s", strerror(errno));
        }
        mi->modeset_done = 0;
      }
    }
    int i;
    for (i = 0; i < 2; i++) {
      DRMFB_BUFFER * b = &mi->buf[i];
      if (b->map_base) {
        munmap(b->map_base, b->map_size);
        b->map_base = NULL;
        b->map = NULL;
      }
      if (b->fb_id) {
        DRMFB_ioctl(mi->fd, DRM_IOCTL_MODE_RMFB, &b->fb_id);
        b->fb_id = 0;
      }
      if (b->handle) {
        if (b->owned) {
          struct drm_mode_destroy_dumb dd;
          memset(&dd, 0, sizeof(dd));
          dd.handle = b->handle;
          DRMFB_ioctl(mi->fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
        }
        else {
          /* only drop our handle; the recovery keeps its own */
          struct drm_gem_close g;
          memset(&g, 0, sizeof(g));
          g.handle = b->handle;
          DRMFB_ioctl(mi->fd, DRM_IOCTL_GEM_CLOSE, &g);
        }
        b->handle = 0;
      }
    }
    if (mi->master) {
      DRMFB_ioctl(mi->fd, DRM_IOCTL_DROP_MASTER, NULL);
      mi->master = 0;
    }
    close(mi->fd);
    mi->fd = -1;
  }
  DRMFB_free_display(&mi->disp);
  DRMFB_free_resources(&mi->res);
  pthread_mutex_destroy(&mi->mutex);
  free(mi);
  me->internal = NULL;
} /* End of DRMFB_release */

/*
 * Function    : DRMFB_sync
 * Return Value: byte
 * Descriptions: sync canvas into the scanout buffer. Borrow path renders
 *               into the live front buffer (partial updates allowed);
 *               master path blits the full canvas and page-flips.
 */
byte DRMFB_sync(LIBAROMA_FBP me, wordp src, int x, int y, int w, int h) {
  if ((me == NULL) || (me->internal == NULL)) {
    return 0;
  }
  DRMFB_INTERNALP mi = (DRMFB_INTERNALP) me->internal;
  byte ret = 1;
  pthread_mutex_lock(&mi->mutex);
  if (mi->borrowed) {
    /* The recovery GUI can page-flip between its own buffers until it is
     * SIGSTOP-ed (which happens after graphics init). Follow the CRTC so
     * we always render into the buffer that is actually on screen. */
    struct drm_mode_crtc cur;
    memset(&cur, 0, sizeof(cur));
    cur.crtc_id = mi->disp.crtc_id;
    if ((DRMFB_ioctl(mi->fd, DRM_IOCTL_MODE_GETCRTC, &cur) == 0) &&
        cur.mode_valid && cur.fb_id &&
        (cur.fb_id != mi->scanout_fb_id)) {
      ALOGI("DRMFB recovery now scans out fb %u; following", cur.fb_id);
      DRMFB_unmap_scanout(mi);
      if (!DRMFB_map_scanout(me, &cur)) {
        pthread_mutex_unlock(&mi->mutex);
        return 0;
      }
    }
    if (mi->buf[0].map == NULL) {
      pthread_mutex_unlock(&mi->mutex);
      return 0;
    }
    if ((w <= 0) || (h <= 0)) {
      x = 0;
      y = 0;
      w = me->w;
      h = me->h;
    }
    if (x < 0) {
      w += x;
      x = 0;
    }
    if (y < 0) {
      h += y;
      y = 0;
    }
    if (x + w > me->w) {
      w = me->w - x;
    }
    if (y + h > me->h) {
      h = me->h - y;
    }
    if ((w > 0) && (h > 0)) {
      DRMFB_BUFFER * b = &mi->buf[0];
      drmfb_blt565to32(
        b->map + ((size_t) y * b->pitch) + ((size_t) x * mi->fmt.pixsz),
        b->pitch,
        src + ((size_t) y * me->w) + x,
        (uint32_t) me->w * 2,
        (uint32_t) w, (uint32_t) h, &mi->fmt);
      /* Command-mode panels need an upload trigger; video-mode panels
       * scan out continuously. DIRTYFB needs DRM master, so it usually
       * fails while the recovery owns the display - ignore that. */
      if (!mi->dirtyfb_unavailable) {
        struct drm_mode_fb_dirty_cmd dirty;
        memset(&dirty, 0, sizeof(dirty));
        dirty.fb_id = mi->scanout_fb_id;
        if (DRMFB_ioctl(mi->fd, DRM_IOCTL_MODE_DIRTYFB, &dirty) < 0) {
          mi->dirtyfb_unavailable = 1;
          ALOGV("DRMFB DIRTYFB unavailable (%s); relying on continuous scanout",
            strerror(errno));
        }
      }
    }
  }
  else {
    /* double buffering: the back buffer must be free before rewriting */
    DRMFB_wait_flip(mi);
    int back = 1 - mi->front;
    DRMFB_BUFFER * b = &mi->buf[back];
    drmfb_blt565to32(b->map, b->pitch, src, (uint32_t) me->w * 2,
      (uint32_t) me->w, (uint32_t) me->h, &mi->fmt);
    struct drm_mode_crtc_page_flip flip;
    memset(&flip, 0, sizeof(flip));
    flip.crtc_id = mi->disp.crtc_id;
    flip.fb_id = b->fb_id;
    flip.flags = DRM_MODE_PAGE_FLIP_EVENT;
    flip.user_data = ++mi->flip_token;
    if (DRMFB_ioctl(mi->fd, DRM_IOCTL_MODE_PAGE_FLIP, &flip) == 0) {
      mi->flip_pending = 1;
      mi->front = back;
    }
    else {
      /* some drivers reject page flips; a synchronous modeset still works */
      struct drm_mode_crtc set;
      memset(&set, 0, sizeof(set));
      set.crtc_id = mi->disp.crtc_id;
      set.fb_id = b->fb_id;
      set.set_connectors_ptr =
        (uint64_t) (uintptr_t) &mi->disp.connector_id;
      set.count_connectors = 1;
      set.mode_valid = 1;
      set.mode = mi->mode;
      if (DRMFB_ioctl(mi->fd, DRM_IOCTL_MODE_SETCRTC, &set) == 0) {
        mi->front = back;
      }
      else {
        ALOGE("DRMFB flip and SETCRTC failed: %s", strerror(errno));
        ret = 0;
      }
    }
  }
  pthread_mutex_unlock(&mi->mutex);
  return ret;
} /* End of DRMFB_sync */

/*
 * Function    : DRMFB_snapshoot
 * Return Value: byte
 * Descriptions: copy the displayed buffer into the RGB565 canvas
 */
byte DRMFB_snapshoot(LIBAROMA_FBP me, wordp dst) {
  if ((me == NULL) || (me->internal == NULL)) {
    return 0;
  }
  DRMFB_INTERNALP mi = (DRMFB_INTERNALP) me->internal;
  pthread_mutex_lock(&mi->mutex);
  DRMFB_BUFFER * b = &mi->buf[mi->front];
  if (b->map == NULL) {
    pthread_mutex_unlock(&mi->mutex);
    return 0;
  }
  drmfb_blt32to565(dst, (uint32_t) me->w * 2, b->map, b->pitch,
    (uint32_t) me->w, (uint32_t) me->h, &mi->fmt);
  pthread_mutex_unlock(&mi->mutex);
  return 1;
} /* End of DRMFB_snapshoot */

#endif /* __libaroma_linux_fb_drm_driver_c__ */
