#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <limits>
#include <span>

#include "clak2/bsp/board_config.hpp"
#include "clak2/bsp/dma_mapping.hpp"
#include "clak2/bsp/pin_mapping.hpp"
#include "clak2/common.hpp"

namespace clak2 {
namespace {

struct TestPayload {
  uint32_t magic{0x12345678U};
  uint16_t id{0xABCDU};
  uint8_t flags{0x55U};
  uint8_t reserved{0xAAU};
};

static_assert(std::is_trivially_copyable_v<TestPayload>);
static_assert(std::is_standard_layout_v<TestPayload>);

template <typename T>
concept CanWritableU8Span = requires(T v) { as_writable_u8_span(v); };
static_assert(CanWritableU8Span<std::span<SampleQ31>>);
static_assert(!CanWritableU8Span<std::span<const SampleQ31>>);

TEST(CommonTest, PowerStatePredicatesReflectMinimalSixStateFsm) {
  EXPECT_FALSE(IsRailsOperational(PowerState::kBoot));
  EXPECT_FALSE(IsRailsOperational(PowerState::kRailsStabilizing));
  EXPECT_TRUE(IsRailsOperational(PowerState::kSystemReady));
  EXPECT_TRUE(IsRailsOperational(PowerState::kStreamingPlaying));
  EXPECT_FALSE(IsRailsOperational(PowerState::kRailFault));
  EXPECT_FALSE(IsRailsOperational(PowerState::kThermalFault));

  EXPECT_FALSE(IsAudioPermitted(PowerState::kSystemReady));
  EXPECT_TRUE(IsAudioPermitted(PowerState::kStreamingPlaying));
  EXPECT_FALSE(IsAudioPermitted(PowerState::kRailFault));
  EXPECT_FALSE(IsAudioPermitted(PowerState::kThermalFault));

  EXPECT_FALSE(IsFaultState(PowerState::kBoot));
  EXPECT_FALSE(IsFaultState(PowerState::kStreamingPlaying));
  EXPECT_TRUE(IsFaultState(PowerState::kRailFault));
  EXPECT_TRUE(IsFaultState(PowerState::kThermalFault));
}

TEST(CommonTest, SaturatingAddClampedPreventsWraparound) {
  EXPECT_EQ(SaturatingAddClamped(10U, 5U, 100U), 15U);
  EXPECT_EQ(SaturatingAddClamped(95U, 10U, 100U), 100U);
  EXPECT_EQ(
      SaturatingAddClamped(std::numeric_limits<uint32_t>::max(), 1U, 100U),
      100U);
  EXPECT_EQ(SaturatingAddClamped(0U, 200U, 100U), 100U);
}

TEST(CommonTest, AsU8SpanPreservesBinaryLayout) {
  TestPayload payload;
  payload.magic = 0xDEADBEEFU;
  payload.id = 0x4321U;

  std::span<const uint8_t> ro_span = as_u8_span(payload);
  ASSERT_EQ(ro_span.size(), sizeof(TestPayload));
  EXPECT_EQ(ro_span[0], 0xEFU);
  EXPECT_EQ(ro_span[1], 0xBEU);
  EXPECT_EQ(ro_span[2], 0xADU);
  EXPECT_EQ(ro_span[3], 0xDEU);

  std::span<uint8_t> rw_span = as_writable_u8_span(payload);
  rw_span[0] = 0x00U;
  EXPECT_EQ(payload.magic, 0xDEADBE00U);

  std::array<SampleQ31, 4> samples{};
  auto sub = std::span(samples).subspan<0, 2>();
  auto sub_rw = as_writable_u8_span(sub);
  EXPECT_EQ(sub_rw.size(), 2U * sizeof(SampleQ31));
  sub_rw[0] = 0x78U;
  sub_rw[1] = 0x56U;
  sub_rw[2] = 0x34U;
  sub_rw[3] = 0x12U;
  EXPECT_EQ(samples[0], 0x12345678);
}

TEST(CommonTest, BspConstantsAndEmergencyHooks) {
  EXPECT_EQ(bsp::kSysClkFrequencyHz, 122'880'000U);
  EXPECT_EQ(bsp::kUsbClockHz, 48'000'000U);
  EXPECT_EQ(bsp::dma::kDmamux1ReqAdc1, 9U);
  EXPECT_EQ(bsp::dma::kDmamux1ReqSai2A, 89U);
  EXPECT_EQ(bsp::pins::kUsbDm.alternate, 10U);
  EXPECT_EQ(bsp::pins::kUsbDp.alternate, 10U);
  EXPECT_EQ(bsp::pins::kDacXsmt.Mask(), 1U << 9U);

  static bool mute_called = false;
  static bool rail_called = false;
  mute_called = false;
  rail_called = false;
  bsp::pins::host::emergency_mute_hook = []() noexcept { mute_called = true; };
  bsp::pins::host::emergency_rail_shutdown_hook = []() noexcept {
    rail_called = true;
  };
  bsp::pins::ExecuteEmergencyHardwareMute();
  bsp::pins::ExecuteEmergencyRailShutdown();
  bsp::pins::host::emergency_mute_hook = nullptr;
  bsp::pins::host::emergency_rail_shutdown_hook = nullptr;

  EXPECT_TRUE(mute_called);
  EXPECT_TRUE(rail_called);
}

} // namespace
} // namespace clak2
