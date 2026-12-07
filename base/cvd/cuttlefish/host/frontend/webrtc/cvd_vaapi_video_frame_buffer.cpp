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

#include "cuttlefish/host/frontend/webrtc/cvd_vaapi_video_frame_buffer.h"

#include <drm/drm_fourcc.h>

#include <cstring>
#include <memory>
#include <mutex>
#include <utility>

#include "absl/log/log.h"

namespace cuttlefish {

CvdVaapiVideoFrameBuffer::CvdVaapiVideoFrameBuffer(
    std::shared_ptr<VaapiNv12Surface> surface)
    : surface_(std::move(surface)) {}

uint32_t CvdVaapiVideoFrameBuffer::PixelFormat() const {
  return DRM_FORMAT_ABGR8888;
}

uint8_t* CvdVaapiVideoFrameBuffer::Data() const {
  std::lock_guard<std::mutex> lock(cpu_readback_mutex_);
  if (!cpu_abgr_cache_) {
    cpu_abgr_cache_ = std::make_unique<uint8_t[]>(DataSize());
    auto ctx = surface_ ? surface_->context() : nullptr;
    if (!ctx) {
      std::memset(cpu_abgr_cache_.get(), 0, DataSize());
      return cpu_abgr_cache_.get();
    }
    auto res = ctx->ReadbackNv12ToAbgr(surface_->id(), width(), height(),
                                       cpu_abgr_cache_.get(), Stride());
    if (!res.has_value()) {
      LOG(ERROR) << "Lazy NV12->ABGR readback failed: "
                 << res.error().Message();
      std::memset(cpu_abgr_cache_.get(), 0, DataSize());
    }
  }
  return cpu_abgr_cache_.get();
}

std::unique_ptr<VideoFrameBuffer> CvdVaapiVideoFrameBuffer::Clone() const {
  return std::make_unique<CvdVaapiVideoFrameBuffer>(surface_);
}

}  // namespace cuttlefish
