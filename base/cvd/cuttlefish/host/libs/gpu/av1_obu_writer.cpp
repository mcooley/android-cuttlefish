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

#include "cuttlefish/host/libs/gpu/av1_obu_writer.h"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace cuttlefish {
namespace {

class BitWriter {
 public:
  void PutBit(uint32_t bit) {
    if ((bit_pos_ & 7u) == 0u) {
      bytes_.push_back(0);
    }
    if (bit & 1u) {
      bytes_.back() |= static_cast<uint8_t>(1u << (7u - (bit_pos_ & 7u)));
    }
    ++bit_pos_;
  }

  void PutBits(uint32_t val, uint32_t num_bits) {
    for (uint32_t i = 0; i < num_bits; ++i) {
      const uint32_t shift = num_bits - 1u - i;
      PutBit((val >> shift) & 1u);
    }
  }

  void PutTrailingBits() {
    PutBit(1);
    while ((bit_pos_ & 7u) != 0u) {
      PutBit(0);
    }
  }

  uint32_t bit_pos() const { return bit_pos_; }
  const std::vector<uint8_t>& bytes() const { return bytes_; }

 private:
  std::vector<uint8_t> bytes_;
  uint32_t bit_pos_ = 0;
};

uint32_t FloorLog2(uint32_t x) {
  uint32_t s = 0;
  while ((x >> (s + 1u)) != 0u) {
    ++s;
  }
  return s;
}

uint32_t TileLog2(uint32_t blk_size, uint32_t target) {
  uint32_t k = 0;
  while ((blk_size << k) < target) {
    ++k;
  }
  return k;
}

void WriteLeb128Fixed(std::vector<uint8_t>* out, uint32_t value,
                      uint32_t num_bytes) {
  const uint32_t count = std::max(1u, num_bytes);
  for (uint32_t i = 0; i < count; ++i) {
    uint8_t byte = static_cast<uint8_t>(value & 0x7fu);
    value >>= 7u;
    if (i + 1u < count) {
      byte |= 0x80u;
    }
    out->push_back(byte);
  }
}

}  // namespace

uint8_t ComputeAv1SeqLevelIdx(uint32_t width, uint32_t height, uint32_t fps) {
  const uint64_t pic_size = static_cast<uint64_t>(width) * height;
  const uint64_t display_rate = pic_size * std::max(1u, fps);

  struct LevelSpec {
    uint8_t level_idx;
    uint64_t max_pic_size;
    uint32_t max_h;
    uint32_t max_v;
    uint64_t max_display_rate;
  };
  static constexpr LevelSpec kLevels[] = {
      {0, 147456ULL, 2048, 1152, 4423680ULL},       // 2.0
      {1, 278784ULL, 2816, 1584, 8363520ULL},       // 2.1
      {4, 665856ULL, 4352, 2448, 19975680ULL},      // 3.0
      {5, 1065024ULL, 5504, 3096, 31950720ULL},     // 3.1 (720p@30)
      {8, 2359296ULL, 6144, 3456, 70778880ULL},     // 4.0 (1080p@30)
      {9, 2359296ULL, 6144, 3456, 141557760ULL},    // 4.1 (1080p@60)
      {12, 8912896ULL, 8192, 4352, 267386880ULL},   // 5.0 (4K@30)
      {13, 8912896ULL, 8192, 4352, 534773760ULL},   // 5.1 (4K@60)
  };
  for (const auto& lvl : kLevels) {
    if (pic_size <= lvl.max_pic_size && width <= lvl.max_h &&
        height <= lvl.max_v && display_rate <= lvl.max_display_rate) {
      return lvl.level_idx;
    }
  }
  return 13;
}

std::vector<uint8_t> BuildAv1SequenceHeaderObu(uint32_t width, uint32_t height,
                                               uint8_t seq_level_idx) {
  BitWriter payload;
  payload.PutBits(0, 3);  // seq_profile = 0 (Main, 8-bit 4:2:0)
  payload.PutBit(0);      // still_picture = 0
  payload.PutBit(0);      // reduced_still_picture_header = 0
  payload.PutBit(0);      // timing_info_present_flag = 0
  payload.PutBit(0);      // initial_display_delay_present_flag = 0
  payload.PutBits(0, 5);  // operating_points_cnt_minus_1 = 0
  payload.PutBits(0, 12);  // operating_point_idc[0] = 0
  payload.PutBits(seq_level_idx & 0x1fu, 5);  // seq_level_idx[0]
  if (seq_level_idx > 7) {
    payload.PutBit(0);  // seq_tier[0] = 0
  }

  const uint32_t w_minus_1 = width > 0 ? width - 1u : 0u;
  const uint32_t h_minus_1 = height > 0 ? height - 1u : 0u;
  const uint32_t w_bits = FloorLog2(std::max(1u, w_minus_1)) + 1u;
  const uint32_t h_bits = FloorLog2(std::max(1u, h_minus_1)) + 1u;

  payload.PutBits(w_bits - 1u, 4);     // frame_width_bits_minus_1
  payload.PutBits(h_bits - 1u, 4);     // frame_height_bits_minus_1
  payload.PutBits(w_minus_1, w_bits);  // max_frame_width_minus_1
  payload.PutBits(h_minus_1, h_bits);  // max_frame_height_minus_1

  payload.PutBit(0);  // frame_id_numbers_present_flag = 0
  payload.PutBit(0);  // use_128x128_superblock = 0 (64x64 superblocks)
  payload.PutBit(0);  // enable_filter_intra = 0
  payload.PutBit(0);  // enable_intra_edge_filter = 0
  payload.PutBit(0);  // enable_interintra_compound = 0
  payload.PutBit(0);  // enable_masked_compound = 0
  payload.PutBit(0);  // enable_warped_motion = 0
  payload.PutBit(0);  // enable_dual_filter = 0
  payload.PutBit(1);  // enable_order_hint = 1
  payload.PutBit(0);  // enable_jnt_comp = 0
  payload.PutBit(0);  // enable_ref_frame_mvs = 0
  payload.PutBit(0);  // seq_choose_screen_content_tools = 0
  payload.PutBit(0);  // seq_force_screen_content_tools = 0
  payload.PutBits(7, 3);  // order_hint_bits_minus_1 = 7 (8-bit order hint)
  payload.PutBit(0);      // enable_superres = 0
  payload.PutBit(1);      // enable_cdef = 1
  payload.PutBit(0);      // enable_restoration = 0

  // color_config() for seq_profile == 0:
  payload.PutBit(0);      // high_bitdepth = 0 (8-bit)
  payload.PutBit(0);      // mono_chrome = 0 (YUV 4:2:0 implied for profile 0)
  payload.PutBit(0);      // color_description_present_flag = 0
  payload.PutBit(0);      // color_range = 0 (Studio/TV range matching BT.709)
  payload.PutBits(0, 2);  // chroma_sample_position = CSP_UNKNOWN (0)
  payload.PutBit(0);      // separate_uv_delta_q = 0

  payload.PutBit(0);  // film_grain_params_present = 0
  payload.PutTrailingBits();

  std::vector<uint8_t> obu;
  // OBU_SEQUENCE_HEADER (type=1), obu_has_size_field=1 -> 0x0a
  obu.push_back(0x0a);
  WriteLeb128Fixed(&obu, static_cast<uint32_t>(payload.bytes().size()), 1);
  obu.insert(obu.end(), payload.bytes().begin(), payload.bytes().end());
  return obu;
}

std::vector<uint8_t> BuildAv1CodecPrivate(uint32_t width, uint32_t height,
                                          uint8_t seq_level_idx) {
  const std::vector<uint8_t> seq_hdr =
      BuildAv1SequenceHeaderObu(width, height, seq_level_idx);
  std::vector<uint8_t> av1c;
  av1c.reserve(4 + seq_hdr.size());
  // AV1CodecConfigurationRecord (ISO/IEC 14496-15 / Matroska AV1 mapping):
  av1c.push_back(0x81);  // marker=1 (1b), version=1 (7b)
  av1c.push_back(seq_level_idx & 0x1fu);  // seq_profile=0 (3b), seq_level_idx_0
  av1c.push_back(0x0c);  // tier=0, 8-bit, 4:2:0 (subsampling_x=1, y=1), csp=0
  av1c.push_back(0x00);  // initial_presentation_delay_present=0
  av1c.insert(av1c.end(), seq_hdr.begin(), seq_hdr.end());
  return av1c;
}

Av1PackedFrameHeader BuildAv1FrameHeaderObu(uint32_t width, uint32_t height,
                                            bool is_keyframe,
                                            uint8_t order_hint,
                                            uint8_t base_q_idx,
                                            uint8_t refresh_frame_flags,
                                            uint32_t obu_size_bytes,
                                            uint32_t preceding_packed_bytes) {
  Av1PackedFrameHeader out;
  const uint32_t size_field_bytes = std::max(1u, obu_size_bytes);
  const uint32_t header_prefix_bits = (1u + size_field_bytes) * 8u;

  BitWriter bw;
  bw.PutBit(0);                         // show_existing_frame = 0
  bw.PutBits(is_keyframe ? 0u : 1u, 2);  // KEY_FRAME (0) or INTER_FRAME (1)
  bw.PutBit(1);                         // show_frame = 1
  if (!is_keyframe) {
    bw.PutBit(0);  // error_resilient_mode = 0 (1 implied on KEY_FRAME)
  }
  bw.PutBit(0);  // disable_cdf_update = 0
  // allow_screen_content_tools == 0 (since seq_force_screen_content_tools == 0)
  bw.PutBit(0);  // frame_size_override_flag = 0
  bw.PutBits(order_hint, 8);  // order_hint (order_hint_bits = 8)

  if (!is_keyframe) {
    bw.PutBits(0, 3);  // primary_ref_frame = 0 (reference slot 0)
    bw.PutBits(refresh_frame_flags, 8);
    bw.PutBit(0);  // frame_refs_short_signaling = 0
    for (int i = 0; i < 7; ++i) {
      bw.PutBits(0, 3);  // ref_frame_idx[i] = 0 (all point to slot 0)
    }
  }
  bw.PutBit(0);  // render_and_frame_size_different = 0

  if (!is_keyframe) {
    bw.PutBit(0);     // allow_high_precision_mv = 0
    bw.PutBit(0);     // is_filter_switchable = 0
    bw.PutBits(0, 2);  // interpolation_filter = EIGHTTAP (0)
    bw.PutBit(0);     // is_motion_mode_switchable = 0
  }
  bw.PutBit(0);  // disable_frame_end_update_cdf = 0

  // tile_info(): 64x64 superblocks, uniform tile spacing, minimal tile count.
  const uint32_t sb_cols = (width + 63u) / 64u;
  const uint32_t sb_rows = (height + 63u) / 64u;
  constexpr uint32_t kMaxTileWidthSb = 4096u / 64u;        // 64
  constexpr uint32_t kMaxTileAreaSb = (4096u * 2304u) / 4096u;  // 2304
  const uint32_t min_log2_tile_cols = TileLog2(kMaxTileWidthSb, sb_cols);
  const uint32_t max_log2_tile_cols = TileLog2(1u, std::min(sb_cols, 64u));
  const uint32_t min_log2_tiles =
      std::max(min_log2_tile_cols, TileLog2(kMaxTileAreaSb, sb_cols * sb_rows));
  const uint32_t tile_cols_log2 = min_log2_tile_cols;
  const uint32_t min_log2_tile_rows =
      min_log2_tiles > tile_cols_log2 ? (min_log2_tiles - tile_cols_log2) : 0u;
  const uint32_t max_log2_tile_rows = TileLog2(1u, std::min(sb_rows, 64u));
  const uint32_t tile_rows_log2 = min_log2_tile_rows;

  bw.PutBit(1);  // uniform_tile_spacing_flag = 1
  if (tile_cols_log2 < max_log2_tile_cols) {
    bw.PutBit(0);  // increment_tile_cols_log2 = 0
  }
  if (tile_rows_log2 < max_log2_tile_rows) {
    bw.PutBit(0);  // increment_tile_rows_log2 = 0
  }
  out.tile_cols = 1u << tile_cols_log2;
  out.tile_rows = 1u << tile_rows_log2;
  if (tile_cols_log2 > 0 || tile_rows_log2 > 0) {
    bw.PutBits(0, tile_cols_log2 + tile_rows_log2);  // context_update_tile_id
    bw.PutBits(3, 2);  // tile_size_bytes_minus_1 = 3 (4 bytes)
  }

  // quantization_params()
  out.bit_offset_qindex = header_prefix_bits + bw.bit_pos();
  bw.PutBits(base_q_idx, 8);
  bw.PutBit(0);  // DeltaQYDc = 0
  bw.PutBit(0);  // DeltaQUDc = 0
  bw.PutBit(0);  // DeltaQUAc = 0
  bw.PutBit(0);  // using_qmatrix = 0

  // segmentation_params() & delta_q_params()
  bw.PutBit(0);  // segmentation_enabled = 0
  bw.PutBit(0);  // delta_q_present = 0

  // loop_filter_params()
  out.bit_offset_loopfilter_params = header_prefix_bits + bw.bit_pos();
  bw.PutBits(0, 6);  // loop_filter_level[0]
  bw.PutBits(0, 6);  // loop_filter_level[1]
  bw.PutBits(0, 3);  // loop_filter_sharpness
  bw.PutBit(0);      // loop_filter_delta_enabled = 0

  // cdef_params()
  out.bit_offset_cdef_params = header_prefix_bits + bw.bit_pos();
  bw.PutBits(0, 2);  // cdef_damping_minus_3 = 0
  bw.PutBits(0, 2);  // cdef_bits = 0 (1 strength entry)
  bw.PutBits(0, 4);  // cdef_y_pri_strength[0]
  bw.PutBits(0, 2);  // cdef_y_sec_strength[0]
  bw.PutBits(0, 4);  // cdef_uv_pri_strength[0]
  bw.PutBits(0, 2);  // cdef_uv_sec_strength[0]
  out.size_in_bits_cdef_params =
      (header_prefix_bits + bw.bit_pos()) - out.bit_offset_cdef_params;

  // read_tx_mode() -> TX_MODE_SELECT (tx_mode_select = 1)
  bw.PutBit(1);
  if (!is_keyframe) {
    bw.PutBit(0);  // reference_select = 0 (SINGLE_REFERENCE)
  }
  bw.PutBit(0);  // reduced_tx_set = 0

  if (!is_keyframe) {
    // global_motion_params(): is_global[LAST_FRAME..ALTREF_FRAME] = 0
    bw.PutBits(0, 7);
  }
  bw.PutTrailingBits();

  // OBU_FRAME_HEADER (obu_type=3), obu_has_size_field=1 -> 0x1a
  out.bytes.push_back(0x1a);
  out.byte_offset_frame_hdr_obu_size = preceding_packed_bytes + 1u;
  WriteLeb128Fixed(&out.bytes, static_cast<uint32_t>(bw.bytes().size()),
                   size_field_bytes);
  out.bytes.insert(out.bytes.end(), bw.bytes().begin(), bw.bytes().end());
  out.size_in_bits_frame_hdr_obu = static_cast<uint32_t>(out.bytes.size() * 8u);
  return out;
}

}  // namespace cuttlefish
