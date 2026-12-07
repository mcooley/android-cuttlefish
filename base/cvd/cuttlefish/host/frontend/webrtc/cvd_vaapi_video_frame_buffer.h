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

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>

#include "cuttlefish/host/libs/gpu/vaapi_context.h"
#include "cuttlefish/host/libs/screen_connector/video_frame_buffer.h"

namespace cuttlefish {

// VideoFrameBuffer backed by a GPU-resident VaapiNv12Surface.
// Hardware VAAPI encoders consume `VaapiSurface()` directly with zero CPU
// copies; `Data()` lazily reads back ABGR8888 pixels only if screenshots or a
// software codec fallback explicitly request CPU bytes.
class CvdVaapiVideoFrameBuffer : public VideoFrameBuffer {
 public:
  explicit CvdVaapiVideoFrameBuffer(std::shared_ptr<VaapiNv12Surface> surface);
  ~CvdVaapiVideoFrameBuffer() override = default;

  int width() const override { return surface_->width(); }
  int height() const override { return surface_->height(); }

  uint8_t* Data() const override;
  int Stride() const override { return surface_->width() * 4; }
  std::size_t DataSize() const override {
    return static_cast<std::size_t>(Stride()) * surface_->height();
  }
  uint32_t PixelFormat() const override;

  std::shared_ptr<VaapiNv12Surface> VaapiSurface() const override {
    return surface_;
  }

  std::unique_ptr<VideoFrameBuffer> Clone() const override;

 private:
  std::shared_ptr<VaapiNv12Surface> surface_;
  mutable std::mutex cpu_readback_mutex_;
  mutable std::unique_ptr<uint8_t[]> cpu_abgr_cache_;
};

}  // namespace cuttlefish
