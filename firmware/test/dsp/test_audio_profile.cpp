#include "clak2/audio_profile.hpp"

#include <gtest/gtest.h>

namespace clak2 {
namespace {

TEST(AudioProfileTest, ConstevalProfilesMatchExpectedFormats) {
  static_assert(kProfile48kHz24BitPacked.bytes_per_sample == 3U);
  static_assert(kProfile48kHz24BitPacked.bytes_per_pair == 6U);
  static_assert(kProfile96kHz24BitPacked.sample_rate_hz == 96'000U);
  static_assert(kProfile96kHz24BitPacked.bytes_per_sample == 3U);
  static_assert(kProfile96kHz24BitPacked.bytes_per_pair == 6U);
  static_assert(kProfile48kHz16Bit.bytes_per_sample == 2U);

  const auto p24 = GetAudioProfile(48'000U, AudioFormat::kPcm24BitPacked);
  ASSERT_TRUE(p24.has_value());
  EXPECT_EQ(&p24->get(), &kProfile48kHz24BitPacked);

  const auto p24_96 = GetAudioProfile(96'000U, AudioFormat::kPcm24BitPacked);
  ASSERT_TRUE(p24_96.has_value());
  EXPECT_EQ(&p24_96->get(), &kProfile96kHz24BitPacked);

  const auto p16 = GetAudioProfile(48'000U, AudioFormat::kPcm16Bit);
  ASSERT_TRUE(p16.has_value());
  EXPECT_EQ(&p16->get(), &kProfile48kHz16Bit);

  EXPECT_FALSE(
      GetAudioProfile(44'100U, AudioFormat::kPcm24BitPacked).has_value());
  EXPECT_FALSE(GetAudioProfile(96'000U, AudioFormat::kPcm16Bit).has_value());
}

} // namespace
} // namespace clak2
