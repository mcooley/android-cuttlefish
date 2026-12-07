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

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "cuttlefish/host/libs/gpu/vaapi_loader.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

class VaapiContext;

// Pooled GPU-resident NV12 VASurfaceID produced by VAAPI VPP or CPU upload.
class VaapiNv12Surface {
 public:
  VaapiNv12Surface(std::weak_ptr<VaapiContext> context, VASurfaceID surface_id,
                   int width, int height);
  ~VaapiNv12Surface();

  VaapiNv12Surface(const VaapiNv12Surface&) = delete;
  VaapiNv12Surface& operator=(const VaapiNv12Surface&) = delete;

  VASurfaceID id() const { return surface_id_; }
  int width() const { return width_; }
  int height() const { return height_; }
  std::shared_ptr<VaapiContext> context() const { return context_.lock(); }

 private:
  std::weak_ptr<VaapiContext> context_;
  VASurfaceID surface_id_ = VA_INVALID_SURFACE;
  int width_ = 0;
  int height_ = 0;
};

struct VaapiAv1Capabilities {
  bool supported = false;
  uint32_t obu_size_bytes = 2;
  uint32_t rate_control_mask = 0;
};

// Thread-safe process-wide VAAPI DRM context managing zero-copy DMABUF VPP
// color conversion (RGBA/BGRA -> NV12), surface pooling, and VCN/VAAPI access.
class VaapiContext : public std::enable_shared_from_this<VaapiContext> {
 public:
  static std::shared_ptr<VaapiContext> Get();
  ~VaapiContext();

  VaapiContext(const VaapiContext&) = delete;
  VaapiContext& operator=(const VaapiContext&) = delete;

  bool IsAv1EncodeSupported() const { return av1_caps_.supported; }
  bool IsVppSupported() const { return vpp_config_ != VA_INVALID_ID; }
  const VaapiAv1Capabilities& Av1Capabilities() const { return av1_caps_; }
  const std::string& VendorString() const { return vendor_string_; }

  const VaapiFunctions* funcs() const { return funcs_; }
  VADisplay display() const { return va_display_; }
  std::mutex& mutex() { return va_mutex_; }

  // Zero-copy import of a Wayland zwp_linux_dmabuf_v1 PRIME fd and GPU VPP
  // color conversion (sRGB RGBA/BGRA -> BT.709 NV12). Synchronizes completion
  // on the output NV12 surface before returning so caller may immediately
  // release the Wayland client buffer.
  Result<std::shared_ptr<VaapiNv12Surface>> ImportDmabufAndBlitToNv12(
      int dmabuf_fd, int width, int height, uint32_t drm_format,
      uint32_t stride, uint32_t offset, uint64_t modifier);

  // Fallback upload from CPU-mapped RGB32 pixels into a pooled NV12 surface.
  Result<std::shared_ptr<VaapiNv12Surface>> UploadRgbToNv12(
      const uint8_t* pixels, int width, int height, uint32_t drm_format,
      int stride);

  // Lazy CPU readback (NV12 -> DRM_FORMAT_ABGR8888) for screenshots or
  // software codec fallbacks.
  Result<void> ReadbackNv12ToAbgr(VASurfaceID surface_id, int width, int height,
                                  uint8_t* dst_abgr, int dst_stride);

  void RecycleNv12Surface(VASurfaceID surface_id, int width, int height);

 private:
  VaapiContext() = default;
  Result<void> Init();
  Result<VASurfaceID> AcquireRawNv12SurfaceLocked(int width, int height);
  Result<VAContextID> GetOrCreateVppContextLocked(int width, int height);

  const VaapiFunctions* funcs_ = nullptr;
  int drm_fd_ = -1;
  VADisplay va_display_ = nullptr;
  std::string vendor_string_;
  VaapiAv1Capabilities av1_caps_{};

  VAConfigID vpp_config_ = VA_INVALID_ID;
  VAContextID vpp_context_ = VA_INVALID_ID;
  int vpp_width_ = 0;
  int vpp_height_ = 0;

  struct PooledSurface {
    VASurfaceID id = VA_INVALID_SURFACE;
    int width = 0;
    int height = 0;
  };
  std::vector<PooledSurface> nv12_pool_;
  std::mutex va_mutex_;
};

bool IsVaapiAv1Supported();

}  // namespace cuttlefish
