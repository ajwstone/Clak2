#include <gtest/gtest.h>

#include <cstddef>
#include <span>

#include "clak2/common.hpp"
#include "clak2/dsp/audio_tile.hpp"

namespace clak2::dsp {
namespace {

TEST(AudioTileTest, CapacityAlignmentAndZeroInitialization) {
  StereoAudioTile<4> tile;
  static_assert(alignof(StereoAudioTile<4>) >= 8U);
  EXPECT_EQ(tile.CapacityFrames(), 4U);
  EXPECT_EQ(tile.AllFrames().size(), 4U);
  EXPECT_EQ(reinterpret_cast<uintptr_t>(tile.AllFrames().data()) % 8U, 0U);
  for (const StereoFrame &frame : tile.AllFrames()) {
    EXPECT_FLOAT_EQ(frame.l, 0.0f);
    EXPECT_FLOAT_EQ(frame.r, 0.0f);
  }
}

TEST(AudioTileTest, DeducingThisAllFramesAndClear) {
  StereoAudioTile<4> tile;
  std::span<StereoFrame, 4> mut_frames = tile.AllFrames();
  mut_frames[0] = StereoFrame{.l = 0.5f, .r = -0.5f};
  mut_frames[3] = StereoFrame{.l = -0.25f, .r = 0.25f};

  const StereoAudioTile<4> &const_tile = tile;
  std::span<const StereoFrame, 4> ro_frames = const_tile.AllFrames();
  EXPECT_FLOAT_EQ(ro_frames[0].l, 0.5f);
  EXPECT_FLOAT_EQ(ro_frames[0].r, -0.5f);
  EXPECT_FLOAT_EQ(ro_frames[3].l, -0.25f);
  EXPECT_FLOAT_EQ(ro_frames[3].r, 0.25f);

  tile.Clear();
  for (const StereoFrame &frame : const_tile.AllFrames()) {
    EXPECT_FLOAT_EQ(frame.l, 0.0f);
    EXPECT_FLOAT_EQ(frame.r, 0.0f);
  }
}

} // namespace
} // namespace clak2::dsp
