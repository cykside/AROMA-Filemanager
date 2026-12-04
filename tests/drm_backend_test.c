/*
 * Copyright (C) 2011 Ahmad Amarullah ( http://amarullz.com/ )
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
 *
 * DRM/KMS backend regression against an emulated kernel DRM interface.
 *
 * The production fb_drm.c is linked unmodified; only the kernel side is
 * emulated: AROMA_DRM_DEVICE points at a FIFO (so no /dev/dri is needed,
 * including inside the QEMU chroot), DRM ioctls are intercepted with
 * -Wl,--wrap=ioctl and the scanout mmap with --wrap=mmap. Page-flip events
 * are delivered through the FIFO exactly like a real drm fd. This verifies
 * the ioctl sequences, the borrow/master decision, pixel placement,
 * failure cleanup and CRTC restoration without any display hardware.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/stat.h>

/* libaroma primitive types (src/aroma.h); the framebuffer structure itself
 * comes from the real header so this test cannot drift from production. */
typedef uint8_t byte;
typedef uint8_t * bytep;
typedef uint16_t word;
typedef uint16_t * wordp;
typedef uint32_t dword;
typedef void * voidp;
#define MIN(a,b) ((a) < (b) ? (a) : (b))
#define ALOGV(...) do { fprintf(stderr, "V: " __VA_ARGS__); fputc('\n', stderr); } while (0)
#define ALOGI(...) do { fprintf(stderr, "I: " __VA_ARGS__); fputc('\n', stderr); } while (0)
#define ALOGW(...) do { fprintf(stderr, "W: " __VA_ARGS__); fputc('\n', stderr); } while (0)
#define ALOGE(...) do { fprintf(stderr, "E: " __VA_ARGS__); fputc('\n', stderr); } while (0)
#define ALOGS(...) ALOGI(__VA_ARGS__)

#include "libs/fb/fb.h"
#include "libs/fb/fb_drm/fb_drm.c"

/* ------------------------- emulated DRM card ------------------------- */
#define FAKE_W 8
#define FAKE_H 6
#define FAKE_PITCH (FAKE_W * 4)
#define SCANOUT_FB_ID 100
#define SCANOUT_FB_ID2 101
#define CONN_ID 7
#define CRTC_ID 42
#define ENC_ID 9
#define BORROW_HANDLE 55
#define BORROW_HANDLE2 56

static struct {
  char fifo_path[512];
  int card_fd;              /* FIFO fd the backend opened (seen via ioctl) */
  int event_write;          /* writer end for flip events */
  int master_held_by_recovery;
  int getfb2_supported;
  uint32_t scanout_fourcc;
  uint64_t scanout_modifier;
  uint32_t borrow_handle_out; /* 0 simulates a non-root caller */
  int fail_map_dumb;
  /* state */
  uint32_t current_fb_id;   /* what the CRTC scans out right now */
  uint8_t *scanout;         /* recovery's live buffer (fb 100) */
  uint8_t *scanout2;        /* recovery's other buffer (fb 101) */
  uint8_t *dumb[2];
  int setcrtc_calls;
  uint32_t setcrtc_fb_last;
  int pageflip_calls;
  uint32_t pageflip_fb_last;
  int rmfb_calls;
  int gem_close_calls;
  int destroy_dumb_calls;
  int drop_master_calls;
  int dirtyfb_calls;
  uint32_t gem_close_last_handle;
  int dumb_created;
} em = { .card_fd = -1, .event_write = -1 };

static uint8_t * buf_for_handle(uint32_t handle) {
  if (handle == BORROW_HANDLE) return em.scanout;
  if (handle == BORROW_HANDLE2) return em.scanout2;
  if (handle == 201) return em.dumb[0];
  if (handle == 202) return em.dumb[1];
  return NULL;
}

void * __real_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off);
void * __wrap_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off) {
  if ((em.card_fd >= 0) && (fd == em.card_fd)) {
    /* MAP_DUMB offsets encode the handle: 0x10000 * handle */
    uint32_t handle = (uint32_t) (off / 0x10000);
    uint8_t *buf = buf_for_handle(handle);
    if (!buf) {
      errno = EINVAL;
      return MAP_FAILED;
    }
    return buf;
  }
  return __real_mmap(addr, len, prot, flags, fd, off);
}

int __real_ioctl(int fd, unsigned long req, ...);
int __wrap_ioctl(int fd, unsigned long req, void *arg) {
  /* Only the backend issues DRM ioctls in this executable. */
  if (req == DRM_IOCTL_GET_CAP) {
    struct drm_get_cap *c = arg;
    em.card_fd = fd;
    if (c->capability == DRM_CAP_DUMB_BUFFER) {
      c->value = 1;
      return 0;
    }
    errno = EINVAL;
    return -1;
  }
  if (req == DRM_IOCTL_SET_MASTER) {
    if (em.master_held_by_recovery) {
      errno = EINVAL;
      return -1;
    }
    return 0;
  }
  if (req == DRM_IOCTL_DROP_MASTER) {
    em.drop_master_calls++;
    return 0;
  }
  if (req == DRM_IOCTL_MODE_GETRESOURCES) {
    struct drm_mode_card_res *r = arg;
    if (!r->crtc_id_ptr) {
      r->count_crtcs = 1;
      r->count_connectors = 1;
      r->count_fbs = 0;
      r->count_encoders = 1;
      return 0;
    }
    ((uint32_t *) (uintptr_t) r->crtc_id_ptr)[0] = CRTC_ID;
    ((uint32_t *) (uintptr_t) r->connector_id_ptr)[0] = CONN_ID;
    r->count_crtcs = 1;
    r->count_connectors = 1;
    return 0;
  }
  if (req == DRM_IOCTL_MODE_GETCONNECTOR) {
    struct drm_mode_get_connector *c = arg;
    if (c->connector_id != CONN_ID) {
      errno = ENOENT;
      return -1;
    }
    c->connection = DRM_MODE_CONNECTED;
    c->encoder_id = ENC_ID;
    c->mm_width = 68;
    c->mm_height = 151;
    c->count_props = 0;
    if (!c->modes_ptr) {
      c->count_modes = 1;
      c->count_encoders = 1;
      return 0;
    }
    struct drm_mode_modeinfo *m = (struct drm_mode_modeinfo *) (uintptr_t) c->modes_ptr;
    memset(m, 0, sizeof(*m));
    m->hdisplay = FAKE_W;
    m->vdisplay = FAKE_H;
    m->type = DRM_MODE_TYPE_PREFERRED;
    strcpy(m->name, "8x6");
    ((uint32_t *) (uintptr_t) c->encoders_ptr)[0] = ENC_ID;
    c->count_modes = 1;
    c->count_encoders = 1;
    return 0;
  }
  if (req == DRM_IOCTL_MODE_GETENCODER) {
    struct drm_mode_get_encoder *e = arg;
    if (e->encoder_id != ENC_ID) {
      errno = ENOENT;
      return -1;
    }
    e->crtc_id = CRTC_ID;
    e->possible_crtcs = 1;
    return 0;
  }
  if (req == DRM_IOCTL_MODE_GETCRTC) {
    struct drm_mode_crtc *c = arg;
    if (c->crtc_id != CRTC_ID) {
      errno = ENOENT;
      return -1;
    }
    c->fb_id = em.current_fb_id;
    c->mode_valid = 1;
    c->x = 0;
    c->y = 0;
    memset(&c->mode, 0, sizeof(c->mode));
    c->mode.hdisplay = FAKE_W;
    c->mode.vdisplay = FAKE_H;
    return 0;
  }
  if (req == DRM_IOCTL_MODE_GETFB2) {
    if (!em.getfb2_supported) {
      errno = ENOTTY;   /* kernel < 4.15 */
      return -1;
    }
    struct drm_mode_fb_cmd2 *f = arg;
    if ((f->fb_id != SCANOUT_FB_ID) && (f->fb_id != SCANOUT_FB_ID2)) {
      errno = ENOENT;
      return -1;
    }
    f->width = FAKE_W;
    f->height = FAKE_H;
    f->pixel_format = em.scanout_fourcc;
    f->handles[0] = (f->fb_id == SCANOUT_FB_ID) ?
      em.borrow_handle_out : BORROW_HANDLE2;
    f->pitches[0] = FAKE_PITCH;
    f->offsets[0] = 0;
    f->modifier[0] = em.scanout_modifier;
    return 0;
  }
  if (req == DRM_IOCTL_MODE_GETFB) {
    struct drm_mode_fb_cmd *f = arg;
    if ((f->fb_id != SCANOUT_FB_ID) && (f->fb_id != SCANOUT_FB_ID2)) {
      errno = ENOENT;
      return -1;
    }
    f->width = FAKE_W;
    f->height = FAKE_H;
    f->pitch = FAKE_PITCH;
    f->bpp = 32;
    f->depth = 24;
    f->handle = (f->fb_id == SCANOUT_FB_ID) ?
      em.borrow_handle_out : BORROW_HANDLE2;
    return 0;
  }
  if (req == DRM_IOCTL_MODE_MAP_DUMB) {
    struct drm_mode_map_dumb *m = arg;
    if (em.fail_map_dumb || !buf_for_handle(m->handle)) {
      errno = EINVAL;
      return -1;
    }
    m->offset = 0x10000ULL * m->handle;
    return 0;
  }
  if (req == DRM_IOCTL_MODE_DIRTYFB) {
    em.dirtyfb_calls++;
    if (em.master_held_by_recovery) {
      errno = EACCES;   /* DIRTYFB requires DRM master */
      return -1;
    }
    return 0;
  }
  if (req == DRM_IOCTL_GEM_CLOSE) {
    struct drm_gem_close *g = arg;
    em.gem_close_calls++;
    em.gem_close_last_handle = g->handle;
    return 0;
  }
  if (req == DRM_IOCTL_MODE_CREATE_DUMB) {
    struct drm_mode_create_dumb *c = arg;
    em.dumb_created++;
    c->handle = 200 + em.dumb_created;
    c->pitch = c->width * 4;
    c->size = (uint64_t) c->pitch * c->height;
    return 0;
  }
  if (req == DRM_IOCTL_MODE_ADDFB2) {
    struct drm_mode_fb_cmd2 *f = arg;
    if ((f->pixel_format != DRM_FORMAT_XRGB8888) &&
        (f->pixel_format != DRM_FORMAT_XBGR8888)) {
      errno = EINVAL;
      return -1;
    }
    f->fb_id = 300 + f->handles[0];
    return 0;
  }
  if (req == DRM_IOCTL_MODE_SETCRTC) {
    struct drm_mode_crtc *c = arg;
    em.setcrtc_calls++;
    em.setcrtc_fb_last = c->fb_id;
    return 0;
  }
  if (req == DRM_IOCTL_MODE_PAGE_FLIP) {
    struct drm_mode_crtc_page_flip *f = arg;
    em.pageflip_calls++;
    em.pageflip_fb_last = f->fb_id;
    /* deliver the flip-complete event through the FIFO like a drm fd */
    struct drm_event_vblank ev;
    memset(&ev, 0, sizeof(ev));
    ev.base.type = DRM_EVENT_FLIP_COMPLETE;
    ev.base.length = sizeof(ev);
    ev.user_data = f->user_data;
    ev.crtc_id = f->crtc_id;
    if (em.event_write < 0) {
      em.event_write = open(em.fifo_path, O_WRONLY | O_NONBLOCK);
    }
    if ((em.event_write < 0) ||
        (write(em.event_write, &ev, sizeof(ev)) != (ssize_t) sizeof(ev))) {
      abort();
    }
    return 0;
  }
  if (req == DRM_IOCTL_MODE_RMFB) {
    em.rmfb_calls++;
    return 0;
  }
  if (req == DRM_IOCTL_MODE_DESTROY_DUMB) {
    em.destroy_dumb_calls++;
    return 0;
  }
  return __real_ioctl(fd, req, arg);
}

/* ------------------------------ checks ------------------------------ */
static int failures = 0;
#define EXPECT(cond) do { if (!(cond)) { \
  fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); failures++; \
} } while (0)

static void reset_em(const char *dir, int master_recovery, int getfb2) {
  if (em.event_write >= 0) {
    close(em.event_write);
  }
  if (em.fifo_path[0]) {
    unlink(em.fifo_path);
  }
  memset(&em, 0, sizeof(em));
  em.card_fd = -1;
  em.event_write = -1;
  snprintf(em.fifo_path, sizeof(em.fifo_path), "%s/drm-card-fifo", dir);
  unlink(em.fifo_path);
  if (mkfifo(em.fifo_path, 0600) != 0) {
    fprintf(stderr, "mkfifo failed: %s\n", strerror(errno));
    exit(1);
  }
  setenv("AROMA_DRM_DEVICE", em.fifo_path, 1);
  em.master_held_by_recovery = master_recovery;
  em.getfb2_supported = getfb2;
  em.current_fb_id = SCANOUT_FB_ID;
  em.scanout_fourcc = DRM_FORMAT_XBGR8888;
  em.scanout_modifier = DRM_FORMAT_MOD_LINEAR;
  em.borrow_handle_out = BORROW_HANDLE;
  em.scanout = calloc(1, FAKE_PITCH * FAKE_H);
  em.scanout2 = calloc(1, FAKE_PITCH * FAKE_H);
  em.dumb[0] = calloc(1, FAKE_PITCH * FAKE_H);
  em.dumb[1] = calloc(1, FAKE_PITCH * FAKE_H);
  if (!em.scanout || !em.scanout2 || !em.dumb[0] || !em.dumb[1]) {
    abort();
  }
}

static void free_em(void) {
  if (em.event_write >= 0) {
    close(em.event_write);
    em.event_write = -1;
  }
  unlink(em.fifo_path);
  free(em.scanout);
  free(em.scanout2);
  free(em.dumb[0]);
  free(em.dumb[1]);
  em.scanout = em.scanout2 = NULL;
  em.dumb[0] = em.dumb[1] = NULL;
}

static LIBAROMA_FB fb;

static void test_borrow_getfb(const char *dir) {
  fprintf(stderr, "\n== borrow path, GETFB only (4.14 kernel), XRGB default ==\n");
  reset_em(dir, 1, 0);
  unsetenv("AROMA_DRM_FORMAT");
  memset(&fb, 0, sizeof(fb));
  EXPECT(DRMFB_init(&fb) == 1);
  EXPECT(fb.w == FAKE_W && fb.h == FAKE_H && fb.sz == FAKE_W * FAKE_H);
  EXPECT(fb.dpi >= 160 && fb.dpi <= 960);
  EXPECT(fb.sync && fb.snapshoot && fb.release);
  EXPECT(em.setcrtc_calls == 0);          /* must not modeset */
  /* canvas: red pixel at (1,1), blue at (2,2) */
  word canvas[FAKE_W * FAKE_H];
  memset(canvas, 0, sizeof(canvas));
  canvas[1 * FAKE_W + 1] = 0xF800;
  canvas[2 * FAKE_W + 2] = 0x001F;
  EXPECT(fb.sync(&fb, canvas, 0, 0, 0, 0) == 1);
  uint32_t *px = (uint32_t *) em.scanout;
  EXPECT(px[1 * FAKE_W + 1] == 0x00FF0000); /* default XRGB8888 */
  EXPECT(px[2 * FAKE_W + 2] == 0x000000FF);
  EXPECT(em.dirtyfb_calls == 1);          /* tried once, EACCES -> disabled */
  /* partial update touches only the requested area */
  memset(em.scanout, 0xAB, FAKE_PITCH * FAKE_H);
  canvas[1 * FAKE_W + 1] = 0x07E0;
  EXPECT(fb.sync(&fb, canvas, 1, 1, 1, 1) == 1);
  EXPECT(px[1 * FAKE_W + 1] == 0x0000FF00);
  EXPECT(((uint8_t *) em.scanout)[0] == 0xAB);
  EXPECT(em.dirtyfb_calls == 1);
  /* snapshot reads the scanout back */
  word snap[FAKE_W * FAKE_H];
  EXPECT(fb.snapshoot(&fb, snap) == 1);
  EXPECT(snap[1 * FAKE_W + 1] == 0x07E0);
  fb.release(&fb);
  EXPECT(em.gem_close_calls == 1 && em.gem_close_last_handle == BORROW_HANDLE);
  EXPECT(em.setcrtc_calls == 0 && em.rmfb_calls == 0 && em.destroy_dumb_calls == 0);
  EXPECT(em.drop_master_calls == 0);
  EXPECT(fb.internal == NULL);
  free_em();
}

static void test_borrow_getfb2(const char *dir) {
  fprintf(stderr, "\n== borrow path, GETFB2 fourcc XBGR8888 ==\n");
  reset_em(dir, 1, 1);
  unsetenv("AROMA_DRM_FORMAT");
  memset(&fb, 0, sizeof(fb));
  EXPECT(DRMFB_init(&fb) == 1);
  word canvas[FAKE_W * FAKE_H];
  memset(canvas, 0, sizeof(canvas));
  canvas[0] = 0xF800;
  EXPECT(fb.sync(&fb, canvas, 0, 0, 0, 0) == 1);
  uint32_t *px = (uint32_t *) em.scanout;
  EXPECT(px[0] == 0x000000FF);            /* XBGR: red in low byte */
  fb.release(&fb);
  free_em();
}

static void test_borrow_override(const char *dir) {
  fprintf(stderr, "\n== borrow path, AROMA_DRM_FORMAT override ==\n");
  reset_em(dir, 1, 1);
  setenv("AROMA_DRM_FORMAT", "argb8888", 1);
  memset(&fb, 0, sizeof(fb));
  EXPECT(DRMFB_init(&fb) == 1);
  word canvas[FAKE_W * FAKE_H];
  memset(canvas, 0, sizeof(canvas));
  canvas[0] = 0xF800;
  EXPECT(fb.sync(&fb, canvas, 0, 0, 0, 0) == 1);
  uint32_t *px = (uint32_t *) em.scanout;
  EXPECT(px[0] == 0xFFFF0000);            /* ARGB with opaque alpha */
  fb.release(&fb);
  unsetenv("AROMA_DRM_FORMAT");
  free_em();
}

static void test_borrow_failures(const char *dir) {
  fprintf(stderr, "\n== borrow path failure handling ==\n");
  /* non-root: GETFB returns handle 0 */
  reset_em(dir, 1, 0);
  em.borrow_handle_out = 0;
  memset(&fb, 0, sizeof(fb));
  EXPECT(DRMFB_init(&fb) == 0);
  EXPECT(fb.internal == NULL);
  free_em();
  /* tiled scanout buffer */
  reset_em(dir, 1, 1);
  em.scanout_modifier = 0x0100000000000001ULL;
  memset(&fb, 0, sizeof(fb));
  EXPECT(DRMFB_init(&fb) == 0);
  free_em();
  /* unmappable scanout buffer: our GEM handle must still be released */
  reset_em(dir, 1, 0);
  em.fail_map_dumb = 1;
  memset(&fb, 0, sizeof(fb));
  EXPECT(DRMFB_init(&fb) == 0);
  EXPECT(em.gem_close_calls == 1);
  EXPECT(em.destroy_dumb_calls == 0);
  free_em();
}

static void test_borrow_follow_flip(const char *dir) {
  fprintf(stderr, "\n== borrow path follows recovery page flips ==\n");
  reset_em(dir, 1, 0);
  unsetenv("AROMA_DRM_FORMAT");
  memset(&fb, 0, sizeof(fb));
  EXPECT(DRMFB_init(&fb) == 1);
  word canvas[FAKE_W * FAKE_H];
  memset(canvas, 0, sizeof(canvas));
  canvas[0] = 0xF800;
  EXPECT(fb.sync(&fb, canvas, 0, 0, 0, 0) == 1);
  EXPECT(((uint32_t *) em.scanout)[0] == 0x00FF0000);
  /* the recovery flips to its other buffer (GUI animation before SIGSTOP) */
  em.current_fb_id = SCANOUT_FB_ID2;
  canvas[0] = 0x07E0;
  EXPECT(fb.sync(&fb, canvas, 0, 0, 0, 0) == 1);
  EXPECT(((uint32_t *) em.scanout2)[0] == 0x0000FF00);
  EXPECT(((uint32_t *) em.scanout)[0] == 0x00FF0000); /* old buffer untouched */
  EXPECT(em.gem_close_calls == 1);
  EXPECT(em.gem_close_last_handle == BORROW_HANDLE);
  EXPECT(em.setcrtc_calls == 0);          /* still no modeset */
  /* stable again: no further handle churn */
  EXPECT(fb.sync(&fb, canvas, 0, 0, 0, 0) == 1);
  EXPECT(em.gem_close_calls == 1);
  word snap[FAKE_W * FAKE_H];
  EXPECT(fb.snapshoot(&fb, snap) == 1);
  EXPECT(snap[0] == 0x07E0);
  fb.release(&fb);
  EXPECT(em.gem_close_calls == 2);
  EXPECT(em.gem_close_last_handle == BORROW_HANDLE2);
  EXPECT(em.destroy_dumb_calls == 0 && em.rmfb_calls == 0);
  free_em();
}

static void test_master(const char *dir) {
  fprintf(stderr, "\n== master path: modeset + page flips + restore ==\n");
  reset_em(dir, 0, 1);
  unsetenv("AROMA_DRM_FORMAT");
  memset(&fb, 0, sizeof(fb));
  EXPECT(DRMFB_init(&fb) == 1);
  EXPECT(em.setcrtc_calls == 1);
  EXPECT(em.setcrtc_fb_last == 300 + 201); /* our first dumb buffer */
  EXPECT(em.dumb_created == 2);
  word canvas[FAKE_W * FAKE_H];
  memset(canvas, 0, sizeof(canvas));
  canvas[3] = 0xF800;
  EXPECT(fb.sync(&fb, canvas, 0, 0, 0, 0) == 1);
  EXPECT(em.pageflip_calls == 1);
  EXPECT(em.pageflip_fb_last == 300 + 202);
  uint32_t *back = (uint32_t *) em.dumb[1];
  EXPECT(back[3] == 0x00FF0000);
  /* second sync must consume the flip event first */
  canvas[3] = 0x001F;
  EXPECT(fb.sync(&fb, canvas, 0, 0, 0, 0) == 1);
  EXPECT(em.pageflip_calls == 2);
  EXPECT(em.pageflip_fb_last == 300 + 201);
  uint32_t *front0 = (uint32_t *) em.dumb[0];
  EXPECT(front0[3] == 0x000000FF);
  /* snapshot reads the current front buffer */
  word snap[FAKE_W * FAKE_H];
  EXPECT(fb.snapshoot(&fb, snap) == 1);
  EXPECT(snap[3] == 0x001F);
  fb.release(&fb);
  EXPECT(em.setcrtc_calls == 2);
  EXPECT(em.setcrtc_fb_last == SCANOUT_FB_ID); /* recovery state restored */
  EXPECT(em.rmfb_calls == 2);
  EXPECT(em.destroy_dumb_calls == 2);
  EXPECT(em.drop_master_calls == 1);
  EXPECT(em.gem_close_calls == 0);
  free_em();
}

int main(int argc, char **argv) {
  if (argc != 2) {
    fprintf(stderr, "usage: %s <writable-fixtures-dir>\n", argv[0]);
    return 1;
  }
  test_borrow_getfb(argv[1]);
  test_borrow_getfb2(argv[1]);
  test_borrow_override(argv[1]);
  test_borrow_failures(argv[1]);
  test_borrow_follow_flip(argv[1]);
  test_master(argv[1]);
  if (failures) {
    fprintf(stderr, "\n%d DRM BACKEND FAILURES\n", failures);
    return 1;
  }
  puts("ALL DRM BACKEND CHECKS PASSED");
  return 0;
}
