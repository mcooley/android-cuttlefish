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

#include <memory>
#include <string>
#include <vector>

#include "absl/strings/match.h"

#include "cuttlefish/host/frontend/webrtc/libcommon/encoder_provider.h"
#include "cuttlefish/host/frontend/webrtc/libcommon/encoder_provider_registry.h"
#include "cuttlefish/host/frontend/webrtc/libcommon/vaapi_av1_video_encoder.h"
#include "cuttlefish/host/libs/gpu/vaapi_context.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace webrtc_streaming {
namespace {

// Priority 102: preferred when VAAPI AV1 hardware encoding (e.g. AMD VCN 4.0)
// is available, sharing encoded bitstreams across WebRTC and LocalRecorder.
class Av1VaapiEncoderProvider : public EncoderProvider {
 public:
  Av1VaapiEncoderProvider() : available_(IsVaapiAv1Supported()) {}

  std::string GetName() const override { return "vaapi_av1"; }
  int GetPriority() const override { return 102; }
  bool IsAvailable() const override { return available_; }

  std::vector<webrtc::SdpVideoFormat> GetSupportedFormats() const override {
    if (!available_) {
      return {};
    }
    return {{"AV1", {{"profile", "0"}}}};
  }

  Result<std::unique_ptr<webrtc::VideoEncoder>> CreateEncoder(
      const webrtc::Environment& /*env*/,
      const webrtc::SdpVideoFormat& format) const override {
    if (!available_) {
      return CF_ERR("VAAPI AV1 not available");
    }
    CF_EXPECT(absl::EqualsIgnoreCase(format.name, "AV1"),
              "Unsupported format: " << format.name);
    return std::make_unique<VaapiAv1VideoEncoder>(format);
  }

 private:
  bool available_ = false;
};

}  // namespace

REGISTER_ENCODER_PROVIDER(Av1VaapiEncoderProvider);

}  // namespace webrtc_streaming
}  // namespace cuttlefish
