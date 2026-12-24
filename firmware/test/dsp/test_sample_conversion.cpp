#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <limits>
#include <span>

#include "clak2/dsp/sample_conversion.hpp"

namespace clak2::dsp {
namespace {

TEST(SampleConversionTest, CompileTimeEvaluation) {
  constexpr bool conv16_ok = [] {
    std::array<uint8_t, 4> in{0x00, 0x00, 0x00, 0x80};
    std::array<StereoFrame, 1> out{};
    return Pcm16BitInputFormatter::UnpackStereoToFloat(in, out) == 1U &&
           out[0].l == 0.0f && out[0].r == -1.0f;
  }();
  static_assert(conv16_ok);
  EXPECT_TRUE(conv16_ok);

  constexpr bool conv24_ok = [] {
    std::array<uint8_t, 6> in{0x00, 0x00, 0x00, 0x00, 0x00, 0x80};
    std::array<StereoFrame, 1> out{};
    return Pcm24BitPackedInputFormatter::UnpackStereoToFloat(in, out) == 1U &&
           out[0].l == 0.0f && out[0].r == -1.0f;
  }();
  static_assert(conv24_ok);
  EXPECT_TRUE(conv24_ok);

  constexpr bool out_ok = [] {
    std::array<StereoFrame, 1> in{StereoFrame{0.0f, 0.5f}};
    std::array<int32_t, 2> out{};
    I2sQ31OutputFormatter::FormatFloatToPcm(std::span<const StereoFrame>{in},
                                            std::span<int32_t>{out});
    return out[0] == 0 && out[1] == 1073741824;
  }();
  static_assert(out_ok);
  EXPECT_TRUE(out_ok);
}

TEST(SampleConversionTest, Pcm24BitPackedHandlesUnalignedSliceAndExactEnd) {
  // Unaligned slice (offset by 1 byte) must remain UB-free under UBSan.
  std::array<uint8_t, 8> unaligned{};
  unaligned[3] = 0x40; // +0.5
  unaligned[6] = 0x80; // -1.0
  std::array<StereoFrame, 1> u_out{};
  EXPECT_EQ(Pcm24BitPackedInputFormatter::UnpackStereoToFloat(
                std::span<const uint8_t>{unaligned}.subspan(1, 6), u_out),
            1U);
  EXPECT_FLOAT_EQ(u_out[0].l, 0.5f);
  EXPECT_FLOAT_EQ(u_out[0].r, -1.0f);

  const std::array<uint8_t, 5> incomplete24{};
  std::array<StereoFrame, 1> out24{};
  EXPECT_EQ(
      Pcm24BitPackedInputFormatter::UnpackStereoToFloat(incomplete24, out24),
      0U);
}

TEST(SampleConversionTest, Pcm16And24PackedAccuracyAndTruncation) {
  const std::array<uint8_t, 8> raw16 = {0x01, 0x00, 0xFF, 0xFF,
                                        0xFF, 0x7F, 0x00, 0x80};
  std::array<StereoFrame, 2> out16{};
  EXPECT_EQ(Pcm16BitInputFormatter::UnpackStereoToFloat(raw16, out16), 2U);
  EXPECT_FLOAT_EQ(out16[0].l, 1.0f / 32768.0f);
  EXPECT_FLOAT_EQ(out16[0].r, -1.0f / 32768.0f);
  EXPECT_FLOAT_EQ(out16[1].l, 32767.0f / 32768.0f);
  EXPECT_FLOAT_EQ(out16[1].r, -1.0f);

  const std::array<uint8_t, 13> raw24_tail = {
      0x01, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF,
      0xFF, 0x7F, 0x00, 0x00, 0x80, 0xAA,
  };
  std::array<StereoFrame, 2> out24{};
  EXPECT_EQ(
      Pcm24BitPackedInputFormatter::UnpackStereoToFloat(raw24_tail, out24), 2U);
  EXPECT_FLOAT_EQ(out24[0].l, 1.0f / 8388608.0f);
  EXPECT_FLOAT_EQ(out24[0].r, -1.0f / 8388608.0f);
  EXPECT_FLOAT_EQ(out24[1].l, 8388607.0f / 8388608.0f);
  EXPECT_FLOAT_EQ(out24[1].r, -1.0f);
}

TEST(SampleConversionTest, I2sOutputSaturationAndNonFiniteFlush) {
  const float qnan = std::numeric_limits<float>::quiet_NaN();
  const float inf = std::numeric_limits<float>::infinity();
  const std::array<StereoFrame, 3> in = {
      StereoFrame{0.0f, 0.5f},
      StereoFrame{1.5f, -1.5f},
      StereoFrame{qnan, inf},
  };
  std::array<int32_t, 6> out{9, 9, 9, 9, 9, 9};
  I2sQ31OutputFormatter::FormatFloatToPcm(in, out);

  EXPECT_EQ(out[0], 0);
  EXPECT_EQ(out[1], 1073741824);
  EXPECT_EQ(out[2], 2147483520);
  EXPECT_EQ(out[3], -2147483648);
  EXPECT_EQ(out[4], 0);
  EXPECT_EQ(out[5], 0);

  // Empty output span returns safely without touching input.
  I2sQ31OutputFormatter::FormatFloatToPcm(in, std::span<int32_t>{});
}

TEST(SampleConversionTest, Unpack16EmptyAndConcealEdgeCases) {
  std::array<StereoFrame, 2> out16{};
  EXPECT_EQ(Pcm16BitInputFormatter::UnpackStereoToFloat(
                std::span<const uint8_t>{}, out16),
            0U);
  const std::array<uint8_t, 3> incomplete16{};
  EXPECT_EQ(Pcm16BitInputFormatter::UnpackStereoToFloat(incomplete16, out16),
            0U);

  // available >= target is a no-op.
  std::array<StereoFrame, 4> frames{};
  frames.fill(StereoFrame{.l = 0.5f, .r = -0.5f});
  ApplyLinearTaperZeroConceal(frames, 4U, 4U, 2U);
  EXPECT_FLOAT_EQ(frames[3].l, 0.5f);
  EXPECT_FLOAT_EQ(frames[3].r, -0.5f);

  // taper_frames == 0 performs immediate zero-fill.
  ApplyLinearTaperZeroConceal(frames, 2U, 4U, 0U);
  EXPECT_FLOAT_EQ(frames[1].l, 0.5f);
  EXPECT_FLOAT_EQ(frames[2].l, 0.0f);
  EXPECT_FLOAT_EQ(frames[3].r, 0.0f);
}

} // namespace
} // namespace clak2::dsp
