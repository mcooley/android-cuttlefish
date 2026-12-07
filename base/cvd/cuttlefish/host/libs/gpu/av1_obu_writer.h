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
#include <vector>

namespace cuttlefish {

// Computes an AV1 seq_level_idx suitable for 8-bit 4:2:0 video at up to 60 fps.
uint8_t ComputeAv1SeqLevelIdx(uint32_t width, uint32_t height,
                              uint32_t fps = 30);

// Builds a complete OBU_SEQUENCE_HEADER (with OBU header + 1-byte LEB128 size)
// matching AMD VCN 4.0 / VAAPI AV1 Profile 0 (8-bit YUV 4:2:0, 64x64
// superblocks, enable_order_hint=1, order_hint_bits=8, enable_cdef=1).
std::vector<uint8_t> BuildAv1SequenceHeaderObu(uint32_t width, uint32_t height,
                                               uint8_t seq_level_idx);

// Builds the Matroska/WebM AV1CodecConfigurationRecord ("av1C" CodecPrivate)
// required by mkvmuxer::VideoTrack::SetCodecPrivate for "V_AV1" tracks.
std::vector<uint8_t> BuildAv1CodecPrivate(uint32_t width, uint32_t height,
                                          uint8_t seq_level_idx);

struct Av1PackedFrameHeader {
  std::vector<uint8_t> bytes;
  uint32_t bit_offset_qindex = 0;
  uint32_t bit_offset_loopfilter_params = 0;
  uint32_t bit_offset_cdef_params = 0;
  uint32_t size_in_bits_cdef_params = 0;
  // Byte offset to the LEB128 obu_size field of OBU_FRAME_HEADER within the
  // combined packed bitstream submitted for this picture (i.e. preceding SPS
  // bytes + 1-byte OBU header).
  uint32_t byte_offset_frame_hdr_obu_size = 0;
  uint32_t size_in_bits_frame_hdr_obu = 0;
  uint32_t tile_cols = 1;
  uint32_t tile_rows = 1;
};

// Builds a packed OBU_FRAME_HEADER for VAAPI AV1 encoding, honoring the
// driver-reported `obu_size_bytes` (typically 2 on AMD VCN 4.0) and computing
// exact bit/byte offsets required by VAEncPictureParameterBufferAV1.
Av1PackedFrameHeader BuildAv1FrameHeaderObu(uint32_t width, uint32_t height,
                                            bool is_keyframe,
                                            uint8_t order_hint,
                                            uint8_t base_q_idx,
                                            uint8_t refresh_frame_flags,
                                            uint32_t obu_size_bytes,
                                            uint32_t preceding_packed_bytes);

}  // namespace cuttlefish
