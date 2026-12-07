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

#include "cuttlefish/host/frontend/webrtc/libcommon/vaapi_av1_video_encoder.h"

#include <algorithm>
#include <iterator>
#include <memory>
#include <vector>

#include "absl/log/log.h"
#include "api/video/render_resolution.h"
#include "api/video/video_bitrate_allocation.h"
#include "modules/video_coding/include/video_codec_interface.h"
#include "modules/video_coding/include/video_error_codes.h"
#include "modules/video_coding/svc/scalable_video_controller_no_layering.h"

#include "cuttlefish/host/frontend/webrtc/libcommon/abgr_buffer.h"
#include "cuttlefish/host/libs/gpu/vaapi_context.h"

namespace cuttlefish {
namespace {

const webrtc::VideoEncoder::ResolutionBitrateLimits kVaapiAv1BitrateLimits[] = {
    {320 * 240, 80000, 40000, 800000},
    {640 * 480, 200000, 80000, 2000000},
    {1280 * 720, 800000, 200000, 5000000},
    {1600 * 900, 1200000, 350000, 7000000},
    {1920 * 1080, 1500000, 500000, 10000000},
    {2560 * 1440, 2500000, 1000000, 18000000},
    {3840 * 2160, 5000000, 2000000, 30000000},
};

}  // namespace

VaapiAv1VideoEncoder::VaapiAv1VideoEncoder(
    const webrtc::SdpVideoFormat& format)
    : format_(format) {}

int VaapiAv1VideoEncoder::InitEncode(
    const webrtc::VideoCodec* codec_settings,
    const webrtc::VideoEncoder::Settings& /*settings*/) {
  if (!codec_settings || codec_settings->width == 0 ||
      codec_settings->height == 0) {
    return WEBRTC_VIDEO_CODEC_ERR_PARAMETER;
  }
  if (!IsVaapiAv1Supported()) {
    return WEBRTC_VIDEO_CODEC_ERROR;
  }

  width_ = codec_settings->width;
  height_ = codec_settings->height;
  framerate_ = codec_settings->maxFramerate > 0 ? codec_settings->maxFramerate
                                                : 30u;
  bitrate_bps_ = codec_settings->startBitrate > 0
                     ? static_cast<int32_t>(codec_settings->startBitrate) * 1000
                     : 2500000;

  svc_controller_ = std::make_unique<webrtc::ScalableVideoControllerNoLayering>();
  webrtc::VideoBitrateAllocation allocation;
  allocation.SetBitrate(0, 0, bitrate_bps_);
  svc_controller_->OnRatesUpdated(allocation);

  shared_encoder_.reset();
  needs_initial_keyframe_ = true;
  inited_ = true;
  return WEBRTC_VIDEO_CODEC_OK;
}

int32_t VaapiAv1VideoEncoder::RegisterEncodeCompleteCallback(
    webrtc::EncodedImageCallback* callback) {
  callback_ = callback;
  return WEBRTC_VIDEO_CODEC_OK;
}

int32_t VaapiAv1VideoEncoder::Release() {
  inited_ = false;
  shared_encoder_.reset();
  svc_controller_.reset();
  callback_ = nullptr;
  return WEBRTC_VIDEO_CODEC_OK;
}

void VaapiAv1VideoEncoder::SetRates(const RateControlParameters& parameters) {
  if (!inited_) {
    return;
  }
  if (parameters.bitrate.get_sum_bps() > 0) {
    bitrate_bps_ = std::clamp(
        static_cast<int32_t>(parameters.bitrate.get_sum_bps()), 200000,
        20000000);
    if (svc_controller_) {
      svc_controller_->OnRatesUpdated(parameters.bitrate);
    }
  }
  if (parameters.framerate_fps > 0.0) {
    framerate_ = static_cast<uint32_t>(parameters.framerate_fps);
  }
}

int32_t VaapiAv1VideoEncoder::Encode(
    const webrtc::VideoFrame& frame,
    const std::vector<webrtc::VideoFrameType>* frame_types) {
  if (!inited_ || !callback_) {
    return WEBRTC_VIDEO_CODEC_UNINITIALIZED;
  }

  webrtc::scoped_refptr<webrtc::VideoFrameBuffer> raw_buf =
      frame.video_frame_buffer();
  if (raw_buf->type() != webrtc::VideoFrameBuffer::Type::kNative) {
    LOG(ERROR) << "VaapiAv1VideoEncoder expected kNative AbgrBuffer";
    return WEBRTC_VIDEO_CODEC_ERROR;
  }

  auto* abgr_buf = static_cast<AbgrBuffer*>(raw_buf.get());
  if (frame.width() != width_ || frame.height() != height_) {
    width_ = frame.width();
    height_ = frame.height();
    shared_encoder_.reset();
    needs_initial_keyframe_ = true;
  }

  if (!shared_encoder_) {
    shared_encoder_ = VaapiSharedEncoderRegistry::Get().GetOrCreate(
        abgr_buf->display_label(), width_, height_);
    shared_encoder_->RequestNextKeyframe();
  }

  bool force_keyframe =
      needs_initial_keyframe_ ||
      (frame_types && !frame_types->empty() &&
       (*frame_types)[0] == webrtc::VideoFrameType::kVideoFrameKey);

  std::vector<webrtc::ScalableVideoController::LayerFrameConfig> layer_frames;
  if (svc_controller_) {
    layer_frames = svc_controller_->NextFrameConfig(force_keyframe);
    if (layer_frames.empty()) {
      return WEBRTC_VIDEO_CODEC_OK;
    }
    force_keyframe = force_keyframe || layer_frames[0].IsKeyframe();
  }

  auto res = shared_encoder_->EncodeOrReuse(
      abgr_buf->frame_id(), abgr_buf->UnderlyingBuffer(), force_keyframe,
      bitrate_bps_, framerate_);
  if (!res.has_value()) {
    LOG(ERROR) << "VaapiAv1VideoEncoder failed: " << res.error().Message();
    return WEBRTC_VIDEO_CODEC_ERROR;
  }

  const SharedEncodedAv1Frame& shared_frame = res.value();
  if (shared_frame.skipped_for_keyframe || !shared_frame.data) {
    return WEBRTC_VIDEO_CODEC_OK;
  }

  needs_initial_keyframe_ = false;

  webrtc::EncodedImage encoded_image;
  encoded_image.SetEncodedData(shared_frame.data);
  encoded_image._encodedWidth = width_;
  encoded_image._encodedHeight = height_;
  encoded_image.SetRtpTimestamp(frame.rtp_timestamp());
  encoded_image.ntp_time_ms_ = frame.ntp_time_ms();
  encoded_image.capture_time_ms_ = frame.render_time_ms();
  encoded_image.rotation_ = frame.rotation();
  encoded_image.content_type_ = webrtc::VideoContentType::UNSPECIFIED;
  encoded_image.timing_.flags = webrtc::VideoSendTiming::kInvalid;
  encoded_image._frameType = shared_frame.is_keyframe
                                 ? webrtc::VideoFrameType::kVideoFrameKey
                                 : webrtc::VideoFrameType::kVideoFrameDelta;

  if (shared_frame.is_keyframe && !layer_frames.empty()) {
    layer_frames[0].Keyframe();
  }

  webrtc::CodecSpecificInfo codec_specific{};
  codec_specific.codecType = webrtc::kVideoCodecAV1;
  codec_specific.end_of_picture = true;
  if (svc_controller_ && !layer_frames.empty()) {
    codec_specific.generic_frame_info =
        svc_controller_->OnEncodeDone(layer_frames[0]);
    if (shared_frame.is_keyframe && codec_specific.generic_frame_info) {
      codec_specific.template_structure =
          svc_controller_->DependencyStructure();
      codec_specific.template_structure->resolutions = {
          webrtc::RenderResolution(width_, height_)};
    }
  }

  callback_->OnEncodedImage(encoded_image, &codec_specific);
  return WEBRTC_VIDEO_CODEC_OK;
}

webrtc::VideoEncoder::EncoderInfo VaapiAv1VideoEncoder::GetEncoderInfo() const {
  EncoderInfo info;
  info.supports_native_handle = true;
  info.implementation_name = "VaapiVcnAv1Shared";
  info.has_trusted_rate_controller = true;
  info.is_hardware_accelerated = true;
  info.preferred_pixel_formats = {webrtc::VideoFrameBuffer::Type::kNative};
  info.resolution_bitrate_limits.assign(
      std::begin(kVaapiAv1BitrateLimits), std::end(kVaapiAv1BitrateLimits));
  return info;
}

}  // namespace cuttlefish
