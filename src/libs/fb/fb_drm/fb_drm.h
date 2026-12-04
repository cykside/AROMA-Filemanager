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
 * Filename    : fb_drm.h
 * Description : linux DRM/KMS display driver header
 *
 * + This is part of libaroma, an embedded ui toolkit.
 * + Backend for DRM-only devices (no /dev/graphics/fb0), e.g. msm_drm/SDE
 *   phones running TWRP/PBRP with DRM graphics.
 *
 */
#ifndef __libaroma_linux_fb_drm_driver_h__
#define __libaroma_linux_fb_drm_driver_h__

#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <sys/mman.h>
#ifdef __ANDROID__
  #include <sys/system_properties.h>
#endif

#include "drm_uapi.h"
#include "fb_drm_util.h"

#define DRMFB_MAX_CARDS 16

/*
 * Structure   : DRMFB_BUFFER
 * Descriptions: one dumb/borrowed scanout buffer
 */
typedef struct {
  uint32_t handle;      /* GEM handle */
  uint32_t fb_id;       /* DRM framebuffer id (0 when borrowed) */
  uint32_t pitch;       /* line size in bytes */
  uint64_t map_size;    /* mmap length */
  voidp    map_base;    /* mmap result */
  bytep    map;         /* render origin (plane offset & CRTC pan applied) */
  byte     owned;       /* we created it (dumb) vs borrowed recovery handle */
} DRMFB_BUFFER;

/*
 * Structure   : DRMFB_RESOURCES
 * Descriptions: DRM card resources (crtc/connector id arrays)
 */
typedef struct {
  uint32_t * crtcs;
  uint32_t   count_crtcs;
  uint32_t * connectors;
  uint32_t   count_connectors;
} DRMFB_RESOURCES;

/*
 * Structure   : DRMFB_DISPLAY
 * Descriptions: selected connector and its current CRTC state
 */
typedef struct {
  uint32_t connector_id;
  uint32_t crtc_id;
  struct drm_mode_get_connector conn;
  struct drm_mode_modeinfo * modes;
  uint32_t * encoders;
  struct drm_mode_crtc crtc;    /* current state (crtc_id 0 if none) */
  byte active;                  /* CRTC scans out a framebuffer */
} DRMFB_DISPLAY;

/*
 * Structure   : DRMFB_INTERNAL
 * Descriptions: DRM driver internal data
 */
typedef struct _DRMFB_INTERNAL {
  int   fd;                     /* /dev/dri/cardN */
  byte  master;                 /* we hold DRM master (modeset path) */
  byte  borrowed;               /* render into the recovery's scanout buffer */
  byte  modeset_done;           /* our CRTC state is on screen */
  byte  dirtyfb_unavailable;    /* DIRTYFB not permitted/unsupported */
  DRMFB_RESOURCES res;
  DRMFB_DISPLAY disp;
  struct drm_mode_modeinfo mode;  /* active mode */
  struct drm_mode_crtc saved_crtc; /* pre-AROMA state for restore */
  byte  saved_valid;
  DRMFB_FORMAT fmt;
  DRMFB_BUFFER buf[2];
  int   front;                  /* displayed buffer index */
  byte  flip_pending;
  uint64_t flip_token;          /* page flip event user_data */
  uint32_t scanout_fb_id;       /* borrowed fb id (DIRTYFB) */
  pthread_mutex_t mutex;
} DRMFB_INTERNAL;
typedef DRMFB_INTERNAL * DRMFB_INTERNALP;

/* init DRM display */
byte DRMFB_init(LIBAROMA_FBP me);

/* release DRM display & restore recovery state */
void DRMFB_release(LIBAROMA_FBP me);

/* sync canvas into scanout buffer */
byte DRMFB_sync(LIBAROMA_FBP me, wordp src, int x, int y, int w, int h);

/* copy scanout buffer into canvas */
byte DRMFB_snapshoot(LIBAROMA_FBP me, wordp dst);

#endif /* __libaroma_linux_fb_drm_driver_h__ */
