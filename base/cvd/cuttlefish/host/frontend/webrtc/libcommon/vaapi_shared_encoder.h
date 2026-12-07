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

#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "api/scoped_refptr.h"
#include "api/video/encoded_image.h"

#include "cuttlefish/host/libs/gpu/vaapi_context.h"
#include "cuttlefish/host/libs/screen_connector/video_frame_buffer.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

struct SharedEncodedAv1Frame {
  uint64_t frame_id = 0;
  int width = 0;
  int height = 0;
  bool is_keyframe = false;
  bool skipped_for_keyframe = false;
  webrtc::scoped_refptr<webrtc::EncodedImageBuffer> data;
};

struct VaapiSharedEncoderStats {
  uint64_t hw_encodes = 0;
  uint64_t cache_hits = 0;
  uint64_t keyframes = 0;
};

// Per-display hardware VAAPI AV1 encoder that encodes each guest display frame
// at most ONCE on AMD VCN / VAAPI and tees the resulting OBU bitstream to both
// live WebRTC PeerConnections and LocalRecorder (.webm disk recording).
class VaapiSharedEncoder {
 public:
  VaapiSharedEncoder(std::string display_label, int width, int height);
  ~VaapiSharedEncoder();

  VaapiSharedEncoder(const VaapiSharedEncoder&) = delete;
  VaapiSharedEncoder& operator=(const VaapiSharedEncoder&) = delete;

  const std::string& display_label() const { return display_label_; }
  int width() const { return width_; }
  int height() const { return height_; }

  // Returns Matroska/WebM "av1C" CodecPrivate bytes for mkvmuxer "V_AV1".
  std::vector<uint8_t> GetAv1CodecPrivate() const;

  void AttachRecorder(int32_t min_bitrate_bps);
  void DetachRecorder();
  void RequestNextKeyframe();

  // Encodes `frame_buffer` for `frame_id` on VCN if not yet encoded, or
  // returns the cached encoded bitstream if another consumer (WebRTC peer or
  // LocalRecorder) already encoded `frame_id`.
  Result<SharedEncodedAv1Frame> EncodeOrReuse(
      uint64_t frame_id, const std::shared_ptr<VideoFrameBuffer>& frame_buffer,
      bool force_keyframe, int32_t requested_bitrate_bps,
      uint32_t requested_fps);

  VaapiSharedEncoderStats GetStats() const;

 private:
  Result<void> EnsureInitializedLocked();
  void DestroyEncoderLocked();
  Result<webrtc::scoped_refptr<webrtc::EncodedImageBuffer>> EncodeHardwareLocked(
      VASurfaceID input_nv12, bool is_keyframe, int32_t target_bitrate_bps,
      uint32_t target_fps);

  const std::string display_label_;
  int width_ = 0;
  int height_ = 0;
  int aligned_width_ = 0;
  int aligned_height_ = 0;
  uint8_t seq_level_idx_ = 5;

  std::shared_ptr<VaapiContext> va_ctx_;
  VAConfigID enc_config_ = VA_INVALID_ID;
  VAContextID enc_context_ = VA_INVALID_ID;
  std::array<VASurfaceID, 2> recon_surfaces_{VA_INVALID_SURFACE,
                                             VA_INVALID_SURFACE};
  VABufferID coded_buf_ = VA_INVALID_ID;
  uint32_t coded_buf_size_ = 0;
  bool initialized_ = false;

  uint8_t order_hint_ = 0;
  int recon_toggle_ = 0;
  int frames_since_keyframe_ = 0;
  int32_t last_configured_bitrate_bps_ = 0;
  uint32_t last_configured_fps_ = 0;

  int active_recorders_ = 0;
  int32_t recorder_min_bitrate_bps_ = 0;
  bool force_next_keyframe_ = true;

  static constexpr size_t kCacheSlots = 8;
  std::array<SharedEncodedAv1Frame, kCacheSlots> cache_{};
  size_t cache_write_idx_ = 0;
  uint64_t highest_encoded_frame_id_ = 0;

  mutable std::mutex mutex_;
  std::atomic<uint64_t> hw_encodes_{0};
  std::atomic<uint64_t> cache_hits_{0};
  std::atomic<uint64_t> keyframes_{0};
};

class VaapiSharedEncoderRegistry {
 public:
  static VaapiSharedEncoderRegistry& Get();

  std::shared_ptr<VaapiSharedEncoder> GetOrCreate(
      const std::string& display_label, int width, int height);

 private:
  std::mutex mutex_;
  std::map<std::string, std::shared_ptr<VaapiSharedEncoder>> encoders_;
};

}  // namespace cuttlefish
