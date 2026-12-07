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

#include "cuttlefish/host/libs/gpu/vaapi_context.h"

#include <drm/drm_fourcc.h>
#include <fcntl.h>
#include <libyuv.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "absl/base/attributes.h"
#include "absl/log/log.h"

namespace cuttlefish {
namespace {

constexpr size_t kMaxPooledNv12Surfaces = 12;

bool MapDrmFormatToVaFourcc(uint32_t drm_format, uint32_t* va_fourcc) {
  switch (drm_format) {
    case DRM_FORMAT_ABGR8888:
      *va_fourcc = VA_FOURCC_RGBA;
      return true;
    case DRM_FORMAT_XBGR8888:
      *va_fourcc = VA_FOURCC_RGBX;
      return true;
    case DRM_FORMAT_ARGB8888:
      *va_fourcc = VA_FOURCC_BGRA;
      return true;
    case DRM_FORMAT_XRGB8888:
      *va_fourcc = VA_FOURCC_BGRX;
      return true;
    default:
      return false;
  }
}

}  // namespace

VaapiNv12Surface::VaapiNv12Surface(std::weak_ptr<VaapiContext> context,
                                   VASurfaceID surface_id, int width,
                                   int height)
    : context_(std::move(context)),
      surface_id_(surface_id),
      width_(width),
      height_(height) {}

VaapiNv12Surface::~VaapiNv12Surface() {
  if (surface_id_ != VA_INVALID_SURFACE) {
    if (auto ctx = context_.lock()) {
      ctx->RecycleNv12Surface(surface_id_, width_, height_);
    }
  }
}

std::shared_ptr<VaapiContext> VaapiContext::Get() {
  static std::shared_ptr<VaapiContext> instance = []() {
    std::shared_ptr<VaapiContext> ctx(new VaapiContext());
    auto res = ctx->Init();
    if (!res.has_value()) {
      LOG(INFO) << "VAAPI context unavailable: " << res.error().Message();
      return std::shared_ptr<VaapiContext>(nullptr);
    }
    return ctx;
  }();
  return instance;
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI VaapiContext::~VaapiContext() {
  std::lock_guard<std::mutex> lock(va_mutex_);
  if (funcs_ && va_display_) {
    for (auto& s : nv12_pool_) {
      if (s.id != VA_INVALID_SURFACE) {
        funcs_->vaDestroySurfaces(va_display_, &s.id, 1);
      }
    }
    nv12_pool_.clear();
    if (vpp_context_ != VA_INVALID_ID) {
      funcs_->vaDestroyContext(va_display_, vpp_context_);
      vpp_context_ = VA_INVALID_ID;
    }
    if (vpp_config_ != VA_INVALID_ID) {
      funcs_->vaDestroyConfig(va_display_, vpp_config_);
      vpp_config_ = VA_INVALID_ID;
    }
    funcs_->vaTerminate(va_display_);
    va_display_ = nullptr;
  }
  if (drm_fd_ >= 0) {
    close(drm_fd_);
    drm_fd_ = -1;
  }
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<void> VaapiContext::Init() {
  funcs_ = CF_EXPECT(TryLoadVaapi());

  for (int idx = 128; idx < 136; ++idx) {
    const std::string node = "/dev/dri/renderD" + std::to_string(idx);
    int fd = open(node.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) {
      continue;
    }
    VADisplay dpy = funcs_->vaGetDisplayDRM(fd);
    if (!dpy) {
      close(fd);
      continue;
    }
    int major = 0;
    int minor = 0;
    if (funcs_->vaInitialize(dpy, &major, &minor) != VA_STATUS_SUCCESS) {
      close(fd);
      continue;
    }

    const char* vendor = funcs_->vaQueryVendorString(dpy);
    vendor_string_ = vendor ? vendor : "unknown";

    const int max_ep = std::max(16, funcs_->vaMaxNumEntrypoints(dpy));
    std::vector<VAEntrypoint> entrypoints(max_ep);
    int num_ep = 0;
    bool has_av1_enc = false;
    if (funcs_->vaQueryConfigEntrypoints(dpy, VAProfileAV1Profile0,
                                         entrypoints.data(),
                                         &num_ep) == VA_STATUS_SUCCESS) {
      for (int i = 0; i < num_ep; ++i) {
        if (entrypoints[i] == VAEntrypointEncSlice ||
            entrypoints[i] == VAEntrypointEncSliceLP) {
          has_av1_enc = true;
          break;
        }
      }
    }

    if (!has_av1_enc) {
      funcs_->vaTerminate(dpy);
      close(fd);
      continue;
    }

    drm_fd_ = fd;
    va_display_ = dpy;

    VAConfigAttrib attribs[2]{};
    attribs[0].type = VAConfigAttribRateControl;
    attribs[1].type = VAConfigAttribEncAV1Ext2;
    if (funcs_->vaGetConfigAttributes(dpy, VAProfileAV1Profile0,
                                      VAEntrypointEncSlice, attribs,
                                      2) == VA_STATUS_SUCCESS) {
      if (attribs[0].value != VA_ATTRIB_NOT_SUPPORTED) {
        av1_caps_.rate_control_mask = attribs[0].value;
      }
      if (attribs[1].value != VA_ATTRIB_NOT_SUPPORTED) {
        VAConfigAttribValEncAV1Ext2 ext2{};
        ext2.value = attribs[1].value;
        av1_caps_.obu_size_bytes = ext2.bits.obu_size_bytes_minus1 + 1u;
      }
    }
    av1_caps_.supported = true;

    num_ep = 0;
    if (funcs_->vaQueryConfigEntrypoints(dpy, VAProfileNone, entrypoints.data(),
                                         &num_ep) == VA_STATUS_SUCCESS) {
      for (int i = 0; i < num_ep; ++i) {
        if (entrypoints[i] == VAEntrypointVideoProc) {
          VAConfigID cfg = VA_INVALID_ID;
          if (funcs_->vaCreateConfig(dpy, VAProfileNone, VAEntrypointVideoProc,
                                     nullptr, 0, &cfg) == VA_STATUS_SUCCESS) {
            vpp_config_ = cfg;
          }
          break;
        }
      }
    }

    LOG(INFO) << "Initialized VAAPI on " << node << " (" << vendor_string_
              << ", VA " << major << "." << minor
              << ", AV1 EncSlice=1, obu_size_bytes=" << av1_caps_.obu_size_bytes
              << ", VPP=" << (vpp_config_ != VA_INVALID_ID ? 1 : 0) << ")";
    return {};
  }

  return CF_ERR("No DRM render node with VAProfileAV1Profile0 encode found");
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<VASurfaceID>
VaapiContext::AcquireRawNv12SurfaceLocked(int width, int height) {
  for (auto it = nv12_pool_.begin(); it != nv12_pool_.end(); ++it) {
    if (it->width == width && it->height == height) {
      const VASurfaceID id = it->id;
      nv12_pool_.erase(it);
      return id;
    }
  }

  VASurfaceAttrib attrib{};
  attrib.type = VASurfaceAttribPixelFormat;
  attrib.flags = VA_SURFACE_ATTRIB_SETTABLE;
  attrib.value.type = VAGenericValueTypeInteger;
  attrib.value.value.i = VA_FOURCC_NV12;

  VASurfaceID surf = VA_INVALID_SURFACE;
  VAStatus st = funcs_->vaCreateSurfaces(
      va_display_, VA_RT_FORMAT_YUV420, static_cast<uint32_t>(width),
      static_cast<uint32_t>(height), &surf, 1, &attrib, 1);
  CF_EXPECT(st == VA_STATUS_SUCCESS,
            "vaCreateSurfaces(NV12) failed: " << funcs_->vaErrorStr(st));
  return surf;
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI void VaapiContext::RecycleNv12Surface(
    VASurfaceID surface_id, int width, int height) {
  std::lock_guard<std::mutex> lock(va_mutex_);
  if (!funcs_ || !va_display_) {
    return;
  }
  if (nv12_pool_.size() >= kMaxPooledNv12Surfaces) {
    funcs_->vaDestroySurfaces(va_display_, &surface_id, 1);
    return;
  }
  nv12_pool_.push_back(
      PooledSurface{.id = surface_id, .width = width, .height = height});
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<VAContextID>
VaapiContext::GetOrCreateVppContextLocked(int width, int height) {
  CF_EXPECT(vpp_config_ != VA_INVALID_ID, "VAAPI VPP not supported");
  if (vpp_context_ != VA_INVALID_ID && vpp_width_ == width &&
      vpp_height_ == height) {
    return vpp_context_;
  }
  if (vpp_context_ != VA_INVALID_ID) {
    funcs_->vaDestroyContext(va_display_, vpp_context_);
    vpp_context_ = VA_INVALID_ID;
  }
  VAContextID ctx = VA_INVALID_ID;
  VAStatus st = funcs_->vaCreateContext(va_display_, vpp_config_, width, height,
                                        VA_PROGRESSIVE, nullptr, 0, &ctx);
  CF_EXPECT(st == VA_STATUS_SUCCESS,
            "vaCreateContext(VPP) failed: " << funcs_->vaErrorStr(st));
  vpp_context_ = ctx;
  vpp_width_ = width;
  vpp_height_ = height;
  return vpp_context_;
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<std::shared_ptr<VaapiNv12Surface>>
VaapiContext::ImportDmabufAndBlitToNv12(int dmabuf_fd, int width, int height,
                                        uint32_t drm_format, uint32_t stride,
                                        uint32_t offset, uint64_t modifier) {
  uint32_t va_fourcc = 0;
  CF_EXPECT(MapDrmFormatToVaFourcc(drm_format, &va_fourcc),
            "Unsupported DMABUF fourcc: 0x" << std::hex << drm_format);
  CF_EXPECT(dmabuf_fd >= 0 && width > 0 && height > 0, "Invalid DMABUF args");

  struct stat st_buf {};
  uint32_t obj_size = offset + stride * static_cast<uint32_t>(height);
  if (fstat(dmabuf_fd, &st_buf) == 0 && st_buf.st_size > 0) {
    obj_size = std::max(obj_size, static_cast<uint32_t>(st_buf.st_size));
  }

  std::lock_guard<std::mutex> lock(va_mutex_);
  VAContextID vpp_ctx = CF_EXPECT(GetOrCreateVppContextLocked(width, height));

  VADRMPRIMESurfaceDescriptor desc{};
  desc.fourcc = va_fourcc;
  desc.width = static_cast<uint32_t>(width);
  desc.height = static_cast<uint32_t>(height);
  desc.num_objects = 1;
  desc.objects[0].fd = dmabuf_fd;
  desc.objects[0].size = obj_size;
  desc.objects[0].drm_format_modifier = modifier;
  desc.num_layers = 1;
  desc.layers[0].drm_format = drm_format;
  desc.layers[0].num_planes = 1;
  desc.layers[0].object_index[0] = 0;
  desc.layers[0].offset[0] = offset;
  desc.layers[0].pitch[0] = stride;

  VASurfaceAttrib attribs[2]{};
  attribs[0].type = VASurfaceAttribMemoryType;
  attribs[0].flags = VA_SURFACE_ATTRIB_SETTABLE;
  attribs[0].value.type = VAGenericValueTypeInteger;
  attribs[0].value.value.i = VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2;
  attribs[1].type = VASurfaceAttribExternalBufferDescriptor;
  attribs[1].flags = VA_SURFACE_ATTRIB_SETTABLE;
  attribs[1].value.type = VAGenericValueTypePointer;
  attribs[1].value.value.p = &desc;

  VASurfaceID src_surface = VA_INVALID_SURFACE;
  VAStatus st = funcs_->vaCreateSurfaces(
      va_display_, VA_RT_FORMAT_RGB32, static_cast<uint32_t>(width),
      static_cast<uint32_t>(height), &src_surface, 1, attribs, 2);
  CF_EXPECT(st == VA_STATUS_SUCCESS,
            "vaCreateSurfaces(DRM_PRIME_2) failed: " << funcs_->vaErrorStr(st));

  VASurfaceID dst_nv12 = VA_INVALID_SURFACE;
  auto dst_res = AcquireRawNv12SurfaceLocked(width, height);
  if (!dst_res.has_value()) {
    funcs_->vaDestroySurfaces(va_display_, &src_surface, 1);
    return CF_ERR(dst_res.error());
  }
  dst_nv12 = dst_res.value();

  auto dst_handle = std::make_shared<VaapiNv12Surface>(
      weak_from_this(), dst_nv12, width, height);

  VARectangle region{0, 0, static_cast<uint16_t>(width),
                     static_cast<uint16_t>(height)};
  VAProcPipelineParameterBuffer pipe{};
  pipe.surface = src_surface;
  pipe.surface_region = &region;
  pipe.output_region = &region;
  pipe.surface_color_standard = VAProcColorStandardSRGB;
  pipe.output_color_standard = VAProcColorStandardBT709;

  VABufferID pipe_buf = VA_INVALID_ID;
  st = funcs_->vaCreateBuffer(va_display_, vpp_ctx,
                              VAProcPipelineParameterBufferType, sizeof(pipe),
                              1, &pipe, &pipe_buf);
  if (st != VA_STATUS_SUCCESS) {
    funcs_->vaDestroySurfaces(va_display_, &src_surface, 1);
    return CF_ERR("vaCreateBuffer(VPP) failed: " << funcs_->vaErrorStr(st));
  }

  st = funcs_->vaBeginPicture(va_display_, vpp_ctx, dst_nv12);
  if (st == VA_STATUS_SUCCESS) {
    st = funcs_->vaRenderPicture(va_display_, vpp_ctx, &pipe_buf, 1);
  }
  if (st == VA_STATUS_SUCCESS) {
    st = funcs_->vaEndPicture(va_display_, vpp_ctx);
  }
  if (st == VA_STATUS_SUCCESS) {
    st = funcs_->vaSyncSurface(va_display_, dst_nv12);
  }

  funcs_->vaDestroyBuffer(va_display_, pipe_buf);
  funcs_->vaDestroySurfaces(va_display_, &src_surface, 1);

  CF_EXPECT(st == VA_STATUS_SUCCESS,
            "VPP DMABUF->NV12 blit failed: " << funcs_->vaErrorStr(st));
  return dst_handle;
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<std::shared_ptr<VaapiNv12Surface>>
VaapiContext::UploadRgbToNv12(const uint8_t* pixels, int width, int height,
                              uint32_t drm_format, int stride) {
  CF_EXPECT(pixels != nullptr && width > 0 && height > 0, "Invalid CPU frame");
  std::shared_ptr<VaapiNv12Surface> dst_handle;
  {
    std::lock_guard<std::mutex> lock(va_mutex_);
    VASurfaceID dst_nv12 =
        CF_EXPECT(AcquireRawNv12SurfaceLocked(width, height));
    dst_handle = std::make_shared<VaapiNv12Surface>(weak_from_this(), dst_nv12,
                                                    width, height);

    VAImage img{};
    VAStatus st = funcs_->vaDeriveImage(va_display_, dst_nv12, &img);
    CF_EXPECT(st == VA_STATUS_SUCCESS,
              "vaDeriveImage(NV12) failed: " << funcs_->vaErrorStr(st));
    void* mapped = nullptr;
    st = funcs_->vaMapBuffer(va_display_, img.buf, &mapped);
    if (st != VA_STATUS_SUCCESS) {
      funcs_->vaDestroyImage(va_display_, img.image_id);
      return CF_ERR("vaMapBuffer(NV12) failed: " << funcs_->vaErrorStr(st));
    }

    auto* base = static_cast<uint8_t*>(mapped);
    uint8_t* dst_y = base + img.offsets[0];
    uint8_t* dst_uv = base + img.offsets[1];
    const int y_pitch = static_cast<int>(img.pitches[0]);
    const int uv_pitch = static_cast<int>(img.pitches[1]);

    int conv_rc = -1;
    if (drm_format == DRM_FORMAT_ABGR8888 ||
        drm_format == DRM_FORMAT_XBGR8888) {
      conv_rc = libyuv::ABGRToNV12(pixels, stride, dst_y, y_pitch, dst_uv,
                                   uv_pitch, width, height);
    } else if (drm_format == DRM_FORMAT_ARGB8888 ||
               drm_format == DRM_FORMAT_XRGB8888) {
      conv_rc = libyuv::ARGBToNV12(pixels, stride, dst_y, y_pitch, dst_uv,
                                   uv_pitch, width, height);
    }

    funcs_->vaUnmapBuffer(va_display_, img.buf);
    funcs_->vaDestroyImage(va_display_, img.image_id);
    CF_EXPECT_EQ(conv_rc, 0,
                 "libyuv RGB->NV12 failed for format 0x" << std::hex
                                                         << drm_format);
  }
  return dst_handle;
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<void> VaapiContext::ReadbackNv12ToAbgr(
    VASurfaceID surface_id, int width, int height, uint8_t* dst_abgr,
    int dst_stride) {
  std::lock_guard<std::mutex> lock(va_mutex_);
  VAStatus st = funcs_->vaSyncSurface(va_display_, surface_id);
  CF_EXPECT(st == VA_STATUS_SUCCESS,
            "vaSyncSurface failed: " << funcs_->vaErrorStr(st));
  VAImage img{};
  st = funcs_->vaDeriveImage(va_display_, surface_id, &img);
  CF_EXPECT(st == VA_STATUS_SUCCESS,
            "vaDeriveImage failed: " << funcs_->vaErrorStr(st));
  void* mapped = nullptr;
  st = funcs_->vaMapBuffer(va_display_, img.buf, &mapped);
  if (st != VA_STATUS_SUCCESS) {
    funcs_->vaDestroyImage(va_display_, img.image_id);
    return CF_ERR("vaMapBuffer failed: " << funcs_->vaErrorStr(st));
  }

  const auto* base = static_cast<const uint8_t*>(mapped);
  const int rc = libyuv::NV12ToABGR(
      base + img.offsets[0], static_cast<int>(img.pitches[0]),
      base + img.offsets[1], static_cast<int>(img.pitches[1]), dst_abgr,
      dst_stride, width, height);

  funcs_->vaUnmapBuffer(va_display_, img.buf);
  funcs_->vaDestroyImage(va_display_, img.image_id);
  CF_EXPECT_EQ(rc, 0, "libyuv::NV12ToABGR failed");
  return {};
}

bool IsVaapiAv1Supported() {
  auto ctx = VaapiContext::Get();
  return ctx != nullptr && ctx->IsAv1EncodeSupported();
}

}  // namespace cuttlefish
