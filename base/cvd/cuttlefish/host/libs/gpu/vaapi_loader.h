/*
 * Copyright (C) 2026 The Android Open Source Project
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
 */

#pragma once

#include <va/va.h>
#include <va/va_drm.h>
#include <va/va_drmcommon.h>
#include <va/va_enc_av1.h>
#include <va/va_vpp.h>

#include "cuttlefish/result/result.h"

namespace cuttlefish {

// Runtime-loaded libva + libva-drm function pointers (dlopen at runtime, no
// build-time shared library link dependency).
struct VaapiFunctions {
  VADisplay (*vaGetDisplayDRM)(int fd) = nullptr;

  VAStatus (*vaInitialize)(VADisplay dpy, int* major_version,
                           int* minor_version) = nullptr;
  VAStatus (*vaTerminate)(VADisplay dpy) = nullptr;
  const char* (*vaErrorStr)(VAStatus error_status) = nullptr;
  const char* (*vaQueryVendorString)(VADisplay dpy) = nullptr;

  int (*vaMaxNumEntrypoints)(VADisplay dpy) = nullptr;
  VAStatus (*vaQueryConfigEntrypoints)(VADisplay dpy, VAProfile profile,
                                       VAEntrypoint* entrypoint_list,
                                       int* num_entrypoints) = nullptr;
  VAStatus (*vaGetConfigAttributes)(VADisplay dpy, VAProfile profile,
                                    VAEntrypoint entrypoint,
                                    VAConfigAttrib* attrib_list,
                                    int num_attribs) = nullptr;
  VAStatus (*vaCreateConfig)(VADisplay dpy, VAProfile profile,
                             VAEntrypoint entrypoint,
                             VAConfigAttrib* attrib_list, int num_attribs,
                             VAConfigID* config_id) = nullptr;
  VAStatus (*vaDestroyConfig)(VADisplay dpy, VAConfigID config_id) = nullptr;

  VAStatus (*vaCreateSurfaces)(VADisplay dpy, unsigned int format,
                               unsigned int width, unsigned int height,
                               VASurfaceID* surfaces, unsigned int num_surfaces,
                               VASurfaceAttrib* attrib_list,
                               unsigned int num_attribs) = nullptr;
  VAStatus (*vaDestroySurfaces)(VADisplay dpy, VASurfaceID* surfaces,
                                int num_surfaces) = nullptr;

  VAStatus (*vaCreateContext)(VADisplay dpy, VAConfigID config_id,
                              int picture_width, int picture_height, int flag,
                              VASurfaceID* render_targets,
                              int num_render_targets,
                              VAContextID* context) = nullptr;
  VAStatus (*vaDestroyContext)(VADisplay dpy, VAContextID context) = nullptr;

  VAStatus (*vaCreateBuffer)(VADisplay dpy, VAContextID context,
                             VABufferType type, unsigned int size,
                             unsigned int num_elements, void* data,
                             VABufferID* buf_id) = nullptr;
  VAStatus (*vaDestroyBuffer)(VADisplay dpy, VABufferID buffer_id) = nullptr;
  VAStatus (*vaMapBuffer)(VADisplay dpy, VABufferID buf_id,
                          void** pbuf) = nullptr;
  VAStatus (*vaUnmapBuffer)(VADisplay dpy, VABufferID buf_id) = nullptr;

  VAStatus (*vaBeginPicture)(VADisplay dpy, VAContextID context,
                             VASurfaceID render_target) = nullptr;
  VAStatus (*vaRenderPicture)(VADisplay dpy, VAContextID context,
                              VABufferID* buffers, int num_buffers) = nullptr;
  VAStatus (*vaEndPicture)(VADisplay dpy, VAContextID context) = nullptr;
  VAStatus (*vaSyncSurface)(VADisplay dpy, VASurfaceID render_target) = nullptr;

  VAStatus (*vaDeriveImage)(VADisplay dpy, VASurfaceID surface,
                            VAImage* image) = nullptr;
  VAStatus (*vaDestroyImage)(VADisplay dpy, VAImageID image) = nullptr;
};

Result<const VaapiFunctions*> TryLoadVaapi();

}  // namespace cuttlefish
