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

#include <cstdint>
#include <vector>

#include "gtest/gtest.h"

namespace cuttlefish {
namespace {

// Verifies byte-for-byte identity against LIBVA_TRACE ground truth captured on
// AMD Radeon Pro V710 (VCN 4.0, Mesa radeonsi_drv_video.so) at 1280x720@30.
TEST(Av1ObuWriterTest, SequenceHeaderAndCodecPrivateMatchVcn4GroundTruth) {
  const uint8_t level_idx = ComputeAv1SeqLevelIdx(1280, 720, 30);
  EXPECT_EQ(level_idx, 5u);

  const std::vector<uint8_t> expected_seq_hdr = {
      0x0a, 0x0b, 0x00, 0x00, 0x00, 0x2d, 0x4c,
      0xff, 0xb3, 0xc0, 0x21, 0xd0, 0x04,
  };
  const std::vector<uint8_t> seq_hdr =
      BuildAv1SequenceHeaderObu(1280, 720, level_idx);
  EXPECT_EQ(seq_hdr, expected_seq_hdr);

  const std::vector<uint8_t> expected_av1c = {
      0x81, 0x05, 0x0c, 0x00, 0x0a, 0x0b, 0x00, 0x00, 0x00,
      0x2d, 0x4c, 0xff, 0xb3, 0xc0, 0x21, 0xd0, 0x04,
  };
  EXPECT_EQ(BuildAv1CodecPrivate(1280, 720, level_idx), expected_av1c);
}

TEST(Av1ObuWriterTest, KeyframeAndInterFrameOffsetsMatchVcn4GroundTruth) {
  const Av1PackedFrameHeader kf = BuildAv1FrameHeaderObu(
      1280, 720, /*is_keyframe=*/true, /*order_hint=*/0, /*base_q_idx=*/128,
      /*refresh_frame_flags=*/0xff, /*obu_size_bytes=*/2,
      /*preceding_packed_bytes=*/13);
  EXPECT_EQ(kf.bit_offset_qindex, 43u);
  EXPECT_EQ(kf.bit_offset_loopfilter_params, 57u);
  EXPECT_EQ(kf.bit_offset_cdef_params, 73u);
  EXPECT_EQ(kf.size_in_bits_cdef_params, 16u);
  EXPECT_EQ(kf.byte_offset_frame_hdr_obu_size, 14u);
  EXPECT_EQ(kf.size_in_bits_frame_hdr_obu, 96u);
  const std::vector<uint8_t> expected_kf_bytes = {
      0x1a, 0x89, 0x00, 0x10, 0x00, 0x90, 0x00, 0x00, 0x00, 0x00, 0x00, 0x50,
  };
  EXPECT_EQ(kf.bytes, expected_kf_bytes);

  const Av1PackedFrameHeader pf = BuildAv1FrameHeaderObu(
      1280, 720, /*is_keyframe=*/false, /*order_hint=*/1, /*base_q_idx=*/128,
      /*refresh_frame_flags=*/0x02, /*obu_size_bytes=*/2,
      /*preceding_packed_bytes=*/0);
  EXPECT_EQ(pf.bit_offset_qindex, 82u);
  EXPECT_EQ(pf.bit_offset_loopfilter_params, 96u);
  EXPECT_EQ(pf.bit_offset_cdef_params, 112u);
  EXPECT_EQ(pf.size_in_bits_cdef_params, 16u);
  EXPECT_EQ(pf.byte_offset_frame_hdr_obu_size, 1u);
  EXPECT_EQ(pf.size_in_bits_frame_hdr_obu, 144u);
  const std::vector<uint8_t> expected_pf_bytes = {
      0x1a, 0x8f, 0x00, 0x30, 0x02, 0x00, 0x80, 0x00, 0x00,
      0x01, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x20,
  };
  EXPECT_EQ(pf.bytes, expected_pf_bytes);
}

}  // namespace
}  // namespace cuttlefish
