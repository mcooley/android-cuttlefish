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

#include "cuttlefish/host/frontend/webrtc/libcommon/vaapi_shared_encoder.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "absl/base/attributes.h"
#include "absl/log/log.h"

#include "cuttlefish/host/libs/gpu/av1_obu_writer.h"

namespace cuttlefish {
namespace {

constexpr int kSuperblockAlign = 64;
constexpr int kMaxKeyframeIntervalFrames = 120;
constexpr int32_t kMinBitrateBps = 200000;
constexpr int32_t kMaxBitrateBps = 20000000;

int AlignUp(int value, int alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}

template <typename T>
std::array<uint8_t, sizeof(VAEncMiscParameterBuffer) + sizeof(T)>
MakeMiscPacket(VAEncMiscParameterType type, const T& payload) {
  std::array<uint8_t, sizeof(VAEncMiscParameterBuffer) + sizeof(T)> bytes{};
  VAEncMiscParameterBuffer hdr{};
  hdr.type = type;
  std::memcpy(bytes.data(), &hdr, sizeof(hdr));
  std::memcpy(bytes.data() + sizeof(hdr), &payload, sizeof(payload));
  return bytes;
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI
void DestroyVaBuffers(const VaapiFunctions* va, VADisplay dpy,
                      const std::vector<VABufferID>& buffers) {
  for (VABufferID id : buffers) {
    if (id != VA_INVALID_ID) {
      va->vaDestroyBuffer(dpy, id);
    }
  }
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI
Result<VABufferID> CreateVaBuffer(const VaapiFunctions* va, VADisplay dpy,
                                  VAContextID ctx, VABufferType type,
                                  uint32_t size, const void* data,
                                  std::vector<VABufferID>* out_list) {
  VABufferID id = VA_INVALID_ID;
  VAStatus st =
      va->vaCreateBuffer(dpy, ctx, type, size, 1, const_cast<void*>(data), &id);
  CF_EXPECT(st == VA_STATUS_SUCCESS,
            "vaCreateBuffer(" << type << ") failed: " << va->vaErrorStr(st));
  out_list->push_back(id);
  return id;
}

}  // namespace

VaapiSharedEncoder::VaapiSharedEncoder(std::string display_label, int width,
                                       int height)
    : display_label_(std::move(display_label)),
      width_(width),
      height_(height),
      aligned_width_(AlignUp(width, kSuperblockAlign)),
      aligned_height_(AlignUp(height, kSuperblockAlign)),
      seq_level_idx_(ComputeAv1SeqLevelIdx(width, height, 30)) {}

VaapiSharedEncoder::~VaapiSharedEncoder() {
  std::lock_guard<std::mutex> lock(mutex_);
  DestroyEncoderLocked();
}

std::vector<uint8_t> VaapiSharedEncoder::GetAv1CodecPrivate() const {
  return BuildAv1CodecPrivate(static_cast<uint32_t>(width_),
                              static_cast<uint32_t>(height_), seq_level_idx_);
}

void VaapiSharedEncoder::AttachRecorder(int32_t min_bitrate_bps) {
  std::lock_guard<std::mutex> lock(mutex_);
  ++active_recorders_;
  recorder_min_bitrate_bps_ =
      std::max(recorder_min_bitrate_bps_, min_bitrate_bps);
  force_next_keyframe_ = true;
}

void VaapiSharedEncoder::DetachRecorder() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (active_recorders_ > 0) {
    --active_recorders_;
  }
  if (active_recorders_ == 0) {
    recorder_min_bitrate_bps_ = 0;
  }
}

void VaapiSharedEncoder::RequestNextKeyframe() {
  std::lock_guard<std::mutex> lock(mutex_);
  force_next_keyframe_ = true;
}

VaapiSharedEncoderStats VaapiSharedEncoder::GetStats() const {
  return VaapiSharedEncoderStats{
      .hw_encodes = hw_encodes_.load(std::memory_order_relaxed),
      .cache_hits = cache_hits_.load(std::memory_order_relaxed),
      .keyframes = keyframes_.load(std::memory_order_relaxed),
  };
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI void VaapiSharedEncoder::DestroyEncoderLocked() {
  if (!va_ctx_) {
    return;
  }
  std::lock_guard<std::mutex> va_lock(va_ctx_->mutex());
  const VaapiFunctions* va = va_ctx_->funcs();
  VADisplay dpy = va_ctx_->display();
  if (va && dpy) {
    if (coded_buf_ != VA_INVALID_ID) {
      va->vaDestroyBuffer(dpy, coded_buf_);
      coded_buf_ = VA_INVALID_ID;
    }
    for (VASurfaceID& surf : recon_surfaces_) {
      if (surf != VA_INVALID_SURFACE) {
        va->vaDestroySurfaces(dpy, &surf, 1);
        surf = VA_INVALID_SURFACE;
      }
    }
    if (enc_context_ != VA_INVALID_ID) {
      va->vaDestroyContext(dpy, enc_context_);
      enc_context_ = VA_INVALID_ID;
    }
    if (enc_config_ != VA_INVALID_ID) {
      va->vaDestroyConfig(dpy, enc_config_);
      enc_config_ = VA_INVALID_ID;
    }
  }
  initialized_ = false;
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<void>
VaapiSharedEncoder::EnsureInitializedLocked() {
  if (initialized_) {
    return {};
  }
  va_ctx_ = VaapiContext::Get();
  CF_EXPECT(va_ctx_ != nullptr && va_ctx_->IsAv1EncodeSupported(),
            "VAAPI AV1 hardware encoder is not available");

  std::lock_guard<std::mutex> va_lock(va_ctx_->mutex());
  const VaapiFunctions* va = va_ctx_->funcs();
  VADisplay dpy = va_ctx_->display();

  const uint32_t rc_mask = va_ctx_->Av1Capabilities().rate_control_mask;
  const uint32_t rc_mode = (rc_mask & VA_RC_CBR)
                               ? VA_RC_CBR
                               : ((rc_mask & VA_RC_VBR) ? VA_RC_VBR : VA_RC_CQP);

  VAConfigAttrib cfg_attribs[3]{};
  cfg_attribs[0].type = VAConfigAttribRTFormat;
  cfg_attribs[0].value = VA_RT_FORMAT_YUV420;
  cfg_attribs[1].type = VAConfigAttribRateControl;
  cfg_attribs[1].value = rc_mode;
  cfg_attribs[2].type = VAConfigAttribEncPackedHeaders;
  cfg_attribs[2].value =
      VA_ENC_PACKED_HEADER_SEQUENCE | VA_ENC_PACKED_HEADER_PICTURE;

  VAStatus st =
      va->vaCreateConfig(dpy, VAProfileAV1Profile0, VAEntrypointEncSlice,
                         cfg_attribs, 3, &enc_config_);
  CF_EXPECT(st == VA_STATUS_SUCCESS,
            "vaCreateConfig(AV1) failed: " << va->vaErrorStr(st));

  VASurfaceAttrib surf_attrib{};
  surf_attrib.type = VASurfaceAttribPixelFormat;
  surf_attrib.flags = VA_SURFACE_ATTRIB_SETTABLE;
  surf_attrib.value.type = VAGenericValueTypeInteger;
  surf_attrib.value.value.i = VA_FOURCC_NV12;

  // AMD VCN 4.0 requires reconstructed reference surfaces and encoder context
  // dimensions to be aligned to 64x64 superblocks (e.g. 1280x768 for 720p).
  st = va->vaCreateSurfaces(dpy, VA_RT_FORMAT_YUV420,
                            static_cast<uint32_t>(aligned_width_),
                            static_cast<uint32_t>(aligned_height_),
                            recon_surfaces_.data(),
                            static_cast<uint32_t>(recon_surfaces_.size()),
                            &surf_attrib, 1);
  CF_EXPECT(st == VA_STATUS_SUCCESS,
            "vaCreateSurfaces(recon) failed: " << va->vaErrorStr(st));

  st = va->vaCreateContext(
      dpy, enc_config_, aligned_width_, aligned_height_, VA_PROGRESSIVE,
      recon_surfaces_.data(), static_cast<int>(recon_surfaces_.size()),
      &enc_context_);
  CF_EXPECT(st == VA_STATUS_SUCCESS,
            "vaCreateContext(AV1) failed: " << va->vaErrorStr(st));

  coded_buf_size_ = std::max<uint32_t>(
      1024 * 1024, static_cast<uint32_t>(aligned_width_ * aligned_height_ * 2));
  st = va->vaCreateBuffer(dpy, enc_context_, VAEncCodedBufferType,
                          coded_buf_size_, 1, nullptr, &coded_buf_);
  CF_EXPECT(st == VA_STATUS_SUCCESS,
            "vaCreateBuffer(coded) failed: " << va->vaErrorStr(st));

  initialized_ = true;
  force_next_keyframe_ = true;
  order_hint_ = 0;
  recon_toggle_ = 0;
  last_configured_bitrate_bps_ = 0;
  last_configured_fps_ = 0;

  LOG(INFO) << "VaapiSharedEncoder[" << display_label_ << "] initialized: "
            << width_ << "x" << height_ << " (aligned " << aligned_width_ << "x"
            << aligned_height_ << ", level_idx="
            << static_cast<int>(seq_level_idx_) << ")";
  return {};
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI
Result<webrtc::scoped_refptr<webrtc::EncodedImageBuffer>>
VaapiSharedEncoder::EncodeHardwareLocked(VASurfaceID input_nv12,
                                         bool is_keyframe,
                                         int32_t target_bitrate_bps,
                                         uint32_t target_fps) {
  std::lock_guard<std::mutex> va_lock(va_ctx_->mutex());
  const VaapiFunctions* va = va_ctx_->funcs();
  VADisplay dpy = va_ctx_->display();

  std::vector<VABufferID> pic_buffers;
  pic_buffers.reserve(10);
  auto cleanup_buffers = [&]() { DestroyVaBuffers(va, dpy, pic_buffers); };
  auto add_buf = [&](VABufferType type, uint32_t size,
                     const void* data) -> Result<VABufferID> {
    return CreateVaBuffer(va, dpy, enc_context_, type, size, data,
                          &pic_buffers);
  };

  std::vector<uint8_t> seq_hdr_bytes;
  if (is_keyframe) {
    order_hint_ = 0;
    VAEncSequenceParameterBufferAV1 seq{};
    seq.seq_profile = 0;
    seq.seq_level_idx = seq_level_idx_;
    seq.seq_tier = 0;
    seq.hierarchical_flag = 0;
    seq.intra_period = kMaxKeyframeIntervalFrames;
    seq.ip_period = 1;
    seq.bits_per_second = static_cast<uint32_t>(target_bitrate_bps);
    seq.seq_fields.bits.still_picture = 0;
    seq.seq_fields.bits.use_128x128_superblock = 0;
    seq.seq_fields.bits.enable_order_hint = 1;
    seq.seq_fields.bits.enable_cdef = 1;
    seq.order_hint_bits_minus_1 = 7;

    auto seq_res =
        add_buf(VAEncSequenceParameterBufferType, sizeof(seq), &seq);
    if (!seq_res.has_value()) {
      cleanup_buffers();
      return CF_ERR(seq_res.error());
    }
    seq_hdr_bytes = BuildAv1SequenceHeaderObu(
        static_cast<uint32_t>(width_), static_cast<uint32_t>(height_),
        seq_level_idx_);
  }

  if (is_keyframe || target_bitrate_bps != last_configured_bitrate_bps_ ||
      target_fps != last_configured_fps_) {
    VAEncMiscParameterRateControl rc{};
    rc.bits_per_second = static_cast<uint32_t>(target_bitrate_bps);
    rc.target_percentage = 100;
    rc.window_size = 500;
    rc.min_qp = 8;
    rc.max_qp = 220;
    rc.ICQ_quality_factor = 1;
    rc.rc_flags.bits.reset =
        (last_configured_bitrate_bps_ != 0 &&
         target_bitrate_bps != last_configured_bitrate_bps_)
            ? 1
            : 0;
    rc.rc_flags.bits.disable_frame_skip = 1;
    const auto rc_pkt = MakeMiscPacket(VAEncMiscParameterTypeRateControl, rc);

    VAEncMiscParameterHRD hrd{};
    hrd.buffer_size = static_cast<uint32_t>(target_bitrate_bps);
    hrd.initial_buffer_fullness =
        static_cast<uint32_t>((static_cast<uint64_t>(target_bitrate_bps) * 3) /
                              4);
    const auto hrd_pkt = MakeMiscPacket(VAEncMiscParameterTypeHRD, hrd);

    VAEncMiscParameterFrameRate fr{};
    fr.framerate = (1u << 16) | std::max(1u, target_fps);
    const auto fr_pkt = MakeMiscPacket(VAEncMiscParameterTypeFrameRate, fr);

    if (!add_buf(VAEncMiscParameterBufferType,
                 static_cast<uint32_t>(rc_pkt.size()), rc_pkt.data())
             .has_value() ||
        !add_buf(VAEncMiscParameterBufferType,
                 static_cast<uint32_t>(hrd_pkt.size()), hrd_pkt.data())
             .has_value() ||
        !add_buf(VAEncMiscParameterBufferType,
                 static_cast<uint32_t>(fr_pkt.size()), fr_pkt.data())
             .has_value()) {
      cleanup_buffers();
      return CF_ERR("Failed to create VAAPI rate-control buffers");
    }
    last_configured_bitrate_bps_ = target_bitrate_bps;
    last_configured_fps_ = target_fps;
  }

  const uint8_t refresh_flags = is_keyframe ? 0xff : 0x01;
  const uint32_t obu_size_bytes = va_ctx_->Av1Capabilities().obu_size_bytes;
  const Av1PackedFrameHeader packed_fh = BuildAv1FrameHeaderObu(
      static_cast<uint32_t>(width_), static_cast<uint32_t>(height_),
      is_keyframe, order_hint_, /*base_q_idx=*/128, refresh_flags,
      obu_size_bytes, static_cast<uint32_t>(seq_hdr_bytes.size()));

  const VASurfaceID curr_recon = recon_surfaces_[recon_toggle_];
  const VASurfaceID prev_recon = recon_surfaces_[recon_toggle_ ^ 1];

  VAEncPictureParameterBufferAV1 pic{};
  pic.frame_width_minus_1 = static_cast<uint16_t>(width_ - 1);
  pic.frame_height_minus_1 = static_cast<uint16_t>(height_ - 1);
  pic.reconstructed_frame = curr_recon;
  pic.coded_buf = coded_buf_;
  pic.reference_frames[0] = is_keyframe ? VA_INVALID_SURFACE : prev_recon;
  for (int i = 1; i < 8; ++i) {
    pic.reference_frames[i] = VA_INVALID_SURFACE;
  }
  for (int i = 0; i < 7; ++i) {
    pic.ref_frame_idx[i] = 0;
  }
  pic.primary_ref_frame = is_keyframe ? 7 : 0;
  pic.order_hint = order_hint_;
  pic.refresh_frame_flags = refresh_flags;
  if (!is_keyframe) {
    pic.ref_frame_ctrl_l0.fields.search_idx0 = 1;  // LAST_FRAME -> slot 0
  }
  pic.picture_flags.bits.frame_type = is_keyframe ? 0 : 1;
  pic.picture_flags.bits.error_resilient_mode = is_keyframe ? 1 : 0;
  pic.picture_flags.bits.disable_cdf_update = 0;
  pic.picture_flags.bits.enable_frame_obu = 0;
  pic.picture_flags.bits.reduced_tx_set = 0;
  pic.interpolation_filter = 0;
  pic.base_qindex = 128;
  pic.min_base_qindex = 8;
  pic.max_base_qindex = 220;
  pic.cdef_bits = 0;
  pic.mode_control_flags.bits.reference_mode = 0;
  pic.mode_control_flags.bits.tx_mode = 2;  // TX_MODE_SELECT (required VCN 4)

  const uint32_t sb_cols = (static_cast<uint32_t>(width_) + 63u) / 64u;
  const uint32_t sb_rows = (static_cast<uint32_t>(height_) + 63u) / 64u;
  pic.tile_cols = static_cast<uint8_t>(packed_fh.tile_cols);
  pic.tile_rows = static_cast<uint8_t>(packed_fh.tile_rows);
  uint32_t rem_cols = sb_cols;
  for (uint32_t i = 0; i < packed_fh.tile_cols; ++i) {
    const uint32_t w_sb =
        (i + 1u == packed_fh.tile_cols)
            ? rem_cols
            : ((sb_cols + packed_fh.tile_cols - 1u) / packed_fh.tile_cols);
    pic.width_in_sbs_minus_1[i] = static_cast<uint16_t>(w_sb - 1u);
    rem_cols = rem_cols > w_sb ? (rem_cols - w_sb) : 0u;
  }
  uint32_t rem_rows = sb_rows;
  for (uint32_t i = 0; i < packed_fh.tile_rows; ++i) {
    const uint32_t h_sb =
        (i + 1u == packed_fh.tile_rows)
            ? rem_rows
            : ((sb_rows + packed_fh.tile_rows - 1u) / packed_fh.tile_rows);
    pic.height_in_sbs_minus_1[i] = static_cast<uint16_t>(h_sb - 1u);
    rem_rows = rem_rows > h_sb ? (rem_rows - h_sb) : 0u;
  }
  pic.tile_group_obu_hdr_info.bits.obu_has_size_field = 1;

  pic.bit_offset_qindex = static_cast<uint16_t>(packed_fh.bit_offset_qindex);
  pic.bit_offset_loopfilter_params =
      static_cast<uint16_t>(packed_fh.bit_offset_loopfilter_params);
  pic.bit_offset_cdef_params =
      static_cast<uint16_t>(packed_fh.bit_offset_cdef_params);
  pic.size_in_bits_cdef_params =
      static_cast<uint8_t>(packed_fh.size_in_bits_cdef_params);
  pic.byte_offset_frame_hdr_obu_size =
      packed_fh.byte_offset_frame_hdr_obu_size;
  pic.size_in_bits_frame_hdr_obu =
      static_cast<uint16_t>(packed_fh.size_in_bits_frame_hdr_obu);

  if (!add_buf(VAEncPictureParameterBufferType, sizeof(pic), &pic)
           .has_value()) {
    cleanup_buffers();
    return CF_ERR("Failed to create VAEncPictureParameterBufferAV1");
  }

  if (is_keyframe) {
    VAEncPackedHeaderParameterBuffer ph_seq{};
    ph_seq.type = VAEncPackedHeaderSequence;
    ph_seq.bit_length = static_cast<uint32_t>(seq_hdr_bytes.size() * 8u);
    ph_seq.has_emulation_bytes = 1;
    if (!add_buf(VAEncPackedHeaderParameterBufferType, sizeof(ph_seq), &ph_seq)
             .has_value() ||
        !add_buf(VAEncPackedHeaderDataBufferType,
                 static_cast<uint32_t>(seq_hdr_bytes.size()),
                 seq_hdr_bytes.data())
             .has_value()) {
      cleanup_buffers();
      return CF_ERR("Failed to create packed sequence header buffer");
    }
  }

  VAEncPackedHeaderParameterBuffer ph_pic{};
  ph_pic.type = VAEncPackedHeaderPicture;
  ph_pic.bit_length = packed_fh.size_in_bits_frame_hdr_obu;
  ph_pic.has_emulation_bytes = 1;
  if (!add_buf(VAEncPackedHeaderParameterBufferType, sizeof(ph_pic), &ph_pic)
           .has_value() ||
      !add_buf(VAEncPackedHeaderDataBufferType,
               static_cast<uint32_t>(packed_fh.bytes.size()),
               packed_fh.bytes.data())
           .has_value()) {
    cleanup_buffers();
    return CF_ERR("Failed to create packed frame header buffer");
  }

  VAEncTileGroupBufferAV1 tg{};
  tg.tg_start = 0;
  tg.tg_end =
      static_cast<uint8_t>(packed_fh.tile_cols * packed_fh.tile_rows - 1u);
  if (!add_buf(VAEncSliceParameterBufferType, sizeof(tg), &tg).has_value()) {
    cleanup_buffers();
    return CF_ERR("Failed to create VAEncTileGroupBufferAV1");
  }

  VAStatus st = va->vaBeginPicture(dpy, enc_context_, input_nv12);
  if (st == VA_STATUS_SUCCESS) {
    st = va->vaRenderPicture(dpy, enc_context_, pic_buffers.data(),
                             static_cast<int>(pic_buffers.size()));
  }
  if (st == VA_STATUS_SUCCESS) {
    st = va->vaEndPicture(dpy, enc_context_);
  }
  cleanup_buffers();
  CF_EXPECT(st == VA_STATUS_SUCCESS,
            "VAAPI AV1 picture submission failed: " << va->vaErrorStr(st));

  st = va->vaSyncSurface(dpy, input_nv12);
  CF_EXPECT(st == VA_STATUS_SUCCESS,
            "vaSyncSurface(AV1) failed: " << va->vaErrorStr(st));

  void* mapped_coded = nullptr;
  st = va->vaMapBuffer(dpy, coded_buf_, &mapped_coded);
  CF_EXPECT(st == VA_STATUS_SUCCESS,
            "vaMapBuffer(coded) failed: " << va->vaErrorStr(st));

  size_t total_size = 0;
  for (auto* seg = static_cast<const VACodedBufferSegment*>(mapped_coded);
       seg != nullptr;
       seg = static_cast<const VACodedBufferSegment*>(seg->next)) {
    total_size += seg->size;
  }

  std::vector<uint8_t> raw_bytes(total_size);
  size_t offset = 0;
  for (auto* seg = static_cast<const VACodedBufferSegment*>(mapped_coded);
       seg != nullptr;
       seg = static_cast<const VACodedBufferSegment*>(seg->next)) {
    if (seg->size > 0 && seg->buf != nullptr) {
      std::memcpy(raw_bytes.data() + offset, seg->buf, seg->size);
      offset += seg->size;
    }
  }
  va->vaUnmapBuffer(dpy, coded_buf_);

  // Strip leading 2-byte OBU_TEMPORAL_DELIMITER (0x12 0x00) emitted by Mesa
  // VCN 4.0 so Matroska/WebM "V_AV1" SimpleBlocks and WebRTC RTP AV1 packets
  // both receive pure Sequence/Frame/TileGroup OBUs.
  size_t strip_prefix = 0;
  while (offset - strip_prefix >= 2 &&
         raw_bytes[strip_prefix] == 0x12 &&
         raw_bytes[strip_prefix + 1] == 0x00) {
    strip_prefix += 2;
  }
  const size_t payload_size = offset - strip_prefix;
  CF_EXPECT_GT(payload_size, 0u, "VAAPI AV1 produced empty bitstream");
  auto out_buf = webrtc::EncodedImageBuffer::Create(
      raw_bytes.data() + strip_prefix, payload_size);

  order_hint_ = static_cast<uint8_t>((order_hint_ + 1u) & 0xffu);
  recon_toggle_ ^= 1;
  return out_buf;
}

Result<SharedEncodedAv1Frame> VaapiSharedEncoder::EncodeOrReuse(
    uint64_t frame_id, const std::shared_ptr<VideoFrameBuffer>& frame_buffer,
    bool force_keyframe, int32_t requested_bitrate_bps,
    uint32_t requested_fps) {
  CF_EXPECT(frame_buffer != nullptr, "Null VideoFrameBuffer");

  std::lock_guard<std::mutex> lock(mutex_);
  CF_EXPECT(EnsureInitializedLocked());

  // 1. Check ring cache for a bitstream already encoded for `frame_id`.
  if (frame_id != 0) {
    for (const auto& entry : cache_) {
      if (entry.frame_id == frame_id && entry.data != nullptr) {
        if (force_keyframe && !entry.is_keyframe) {
          // A newly-joined consumer needs a keyframe, so request one on the
          // very next display frame without corrupting reference state.
          force_next_keyframe_ = true;
          SharedEncodedAv1Frame skipped{};
          skipped.frame_id = frame_id;
          skipped.skipped_for_keyframe = true;
          return skipped;
        }
        const uint64_t hits =
            cache_hits_.fetch_add(1, std::memory_order_relaxed) + 1;
        const uint64_t encs = hw_encodes_.load(std::memory_order_relaxed);
        if ((hits % 150) == 0) {
          LOG(INFO) << "VaapiSharedEncoder[" << display_label_
                    << "] tee stats: hw_encodes=" << encs
                    << " cache_hits=" << hits
                    << " keyframes=" << keyframes_.load();
        }
        return entry;
      }
    }

    if (frame_id < highest_encoded_frame_id_) {
      // Out-of-order stale frame queued on a slower consumer thread; skip so
      // we never step VCN's single-reference state backwards.
      SharedEncodedAv1Frame stale{};
      stale.frame_id = frame_id;
      stale.skipped_for_keyframe = true;
      return stale;
    }
  }

  // 2. Obtain GPU-resident NV12 VASurfaceID (zero-copy when produced by
  //    Wayland DMABUF VPP; CPU upload fallback for wl_shm).
  std::shared_ptr<VaapiNv12Surface> nv12_surface = frame_buffer->VaapiSurface();
  if (!nv12_surface) {
    nv12_surface = CF_EXPECT(va_ctx_->UploadRgbToNv12(
        frame_buffer->Data(), frame_buffer->width(), frame_buffer->height(),
        frame_buffer->PixelFormat(), frame_buffer->Stride()));
  }

  const bool is_keyframe =
      force_keyframe || force_next_keyframe_ ||
      (frames_since_keyframe_ >= kMaxKeyframeIntervalFrames);

  int32_t target_bitrate = requested_bitrate_bps > 0 ? requested_bitrate_bps
                                                     : 2500000;
  if (active_recorders_ > 0) {
    target_bitrate = std::max(target_bitrate, recorder_min_bitrate_bps_);
  }
  target_bitrate =
      std::clamp(target_bitrate, kMinBitrateBps, kMaxBitrateBps);
  const uint32_t target_fps = requested_fps > 0 ? requested_fps : 30u;

  auto encoded_data = CF_EXPECT(EncodeHardwareLocked(
      nv12_surface->id(), is_keyframe, target_bitrate, target_fps));

  force_next_keyframe_ = false;
  frames_since_keyframe_ = is_keyframe ? 1 : (frames_since_keyframe_ + 1);
  if (frame_id > highest_encoded_frame_id_) {
    highest_encoded_frame_id_ = frame_id;
  }

  const uint64_t encs =
      hw_encodes_.fetch_add(1, std::memory_order_relaxed) + 1;
  if (is_keyframe) {
    keyframes_.fetch_add(1, std::memory_order_relaxed);
  }
  if (encs == 1 || (encs % 300) == 0) {
    LOG(INFO) << "VaapiSharedEncoder[" << display_label_
              << "] hw_encodes=" << encs
              << " cache_hits=" << cache_hits_.load()
              << " keyframes=" << keyframes_.load()
              << " bitrate_bps=" << target_bitrate;
  }

  SharedEncodedAv1Frame result{
      .frame_id = frame_id,
      .width = width_,
      .height = height_,
      .is_keyframe = is_keyframe,
      .skipped_for_keyframe = false,
      .data = std::move(encoded_data),
  };

  if (frame_id != 0) {
    cache_[cache_write_idx_] = result;
    cache_write_idx_ = (cache_write_idx_ + 1) % kCacheSlots;
  }
  return result;
}

VaapiSharedEncoderRegistry& VaapiSharedEncoderRegistry::Get() {
  static VaapiSharedEncoderRegistry instance;
  return instance;
}

std::shared_ptr<VaapiSharedEncoder> VaapiSharedEncoderRegistry::GetOrCreate(
    const std::string& display_label, int width, int height) {
  const std::string key =
      display_label.empty() ? "display_0" : display_label;
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = encoders_.find(key);
  if (it != encoders_.end() && it->second->width() == width &&
      it->second->height() == height) {
    return it->second;
  }
  auto enc = std::make_shared<VaapiSharedEncoder>(key, width, height);
  encoders_[key] = enc;
  return enc;
}

}  // namespace cuttlefish
