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
#include <vector>

#include "api/video/video_frame.h"
#include "api/video_codecs/sdp_video_format.h"
#include "api/video_codecs/video_encoder.h"
#include "modules/video_coding/svc/scalable_video_controller.h"

#include "cuttlefish/host/frontend/webrtc/libcommon/vaapi_shared_encoder.h"

namespace cuttlefish {

// Per-PeerConnection WebRTC VideoEncoder wrapper delegating to the display's
// shared VaapiSharedEncoder so hardware encoding happens once per frame across
// all WebRTC viewers and LocalRecorder.
class VaapiAv1VideoEncoder : public webrtc::VideoEncoder {
 public:
  explicit VaapiAv1VideoEncoder(const webrtc::SdpVideoFormat& format);
  ~VaapiAv1VideoEncoder() override = default;

  int InitEncode(const webrtc::VideoCodec* codec_settings,
                 const webrtc::VideoEncoder::Settings& settings) override;
  int32_t RegisterEncodeCompleteCallback(
      webrtc::EncodedImageCallback* callback) override;
  int32_t Release() override;
  int32_t Encode(
      const webrtc::VideoFrame& frame,
      const std::vector<webrtc::VideoFrameType>* frame_types) override;
  void SetRates(const RateControlParameters& parameters) override;
  EncoderInfo GetEncoderInfo() const override;

 private:
  webrtc::SdpVideoFormat format_;
  int width_ = 0;
  int height_ = 0;
  int32_t bitrate_bps_ = 2500000;
  uint32_t framerate_ = 30;
  bool inited_ = false;
  bool needs_initial_keyframe_ = true;

  std::shared_ptr<VaapiSharedEncoder> shared_encoder_;
  std::unique_ptr<webrtc::ScalableVideoController> svc_controller_;
  webrtc::EncodedImageCallback* callback_ = nullptr;
};

}  // namespace cuttlefish
