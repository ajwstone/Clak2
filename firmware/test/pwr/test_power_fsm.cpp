#include "clak2/pwr/power_fsm.hpp"
#include "clak2/pwr/status_led.hpp"

#include <gtest/gtest.h>

#include "mocks/virtual_hardware.hpp"

namespace clak2::pwr {
namespace {

using TestPowerFsm =
    PowerStateMachine<test::MockPowerHardware, test::MockTimer>;

class PowerFsmTest : public ::testing::Test {
protected:
  void AdvanceToSystemReady() {
    ASSERT_TRUE(fsm_.BeginRailStartup());
    timer_.AdvanceMs(100U);
    ASSERT_EQ(fsm_.PollSequencing(), PowerState::kRailsStabilizing);
    timer_.AdvanceMs(250U);
    ASSERT_EQ(fsm_.PollSequencing(), PowerState::kSystemReady);
    ASSERT_TRUE(board_.IsRailsSettled());
  }

  test::VirtualBoardState board_{};
  test::MockPowerHardware hw_{board_};
  test::MockTimer timer_{board_};
  TestPowerFsm fsm_{hw_, timer_};
};

TEST_F(PowerFsmTest, InitialStateIsBootAndWatchdogFeedPermitted) {
  EXPECT_EQ(fsm_.GetState(), PowerState::kBoot);
  EXPECT_FALSE(fsm_.IsRailEnAsserted());
  EXPECT_TRUE(fsm_.IsWatchdogFeedPermitted());
  EXPECT_FALSE(fsm_.IsFaulted());
  EXPECT_FALSE(fsm_.IsHostMuted());
}

TEST_F(PowerFsmTest, NonBlockingRailSequencingFollowsExactTiming) {
  EXPECT_TRUE(fsm_.BeginRailStartup());
  EXPECT_FALSE(fsm_.BeginRailStartup());
  EXPECT_EQ(fsm_.GetState(), PowerState::kRailsStabilizing);
  EXPECT_FALSE(fsm_.IsRailEnAsserted());
  EXPECT_FALSE(board_.rail_pwr_sv);
  EXPECT_FALSE(board_.rail_en);
  EXPECT_FALSE(board_.dac_xsmt);

  timer_.AdvanceMs(99U);
  EXPECT_EQ(fsm_.PollSequencing(), PowerState::kRailsStabilizing);
  EXPECT_FALSE(board_.rail_en);
  EXPECT_FALSE(fsm_.IsRailEnAsserted());

  timer_.AdvanceMs(1U);
  EXPECT_EQ(fsm_.PollSequencing(), PowerState::kRailsStabilizing);
  EXPECT_TRUE(board_.rail_en);
  EXPECT_TRUE(fsm_.IsRailEnAsserted());
  EXPECT_FALSE(board_.comparators_armed);

  timer_.AdvanceMs(249U);
  EXPECT_EQ(fsm_.PollSequencing(), PowerState::kRailsStabilizing);
  EXPECT_FALSE(board_.comparators_armed);
  EXPECT_FALSE(board_.IsRailsSettled());

  timer_.AdvanceMs(1U);
  EXPECT_EQ(fsm_.PollSequencing(), PowerState::kSystemReady);
  EXPECT_TRUE(board_.comparators_armed);
  EXPECT_TRUE(board_.IsRailsSettled());
  EXPECT_TRUE(fsm_.IsRailEnAsserted());
  EXPECT_EQ(board_.TotalViolations(), 0U);
}

TEST_F(PowerFsmTest, PollSequencingFaultsWhenRailsNotGoodAt350Ms) {
  ASSERT_TRUE(fsm_.BeginRailStartup());
  timer_.AdvanceMs(100U);
  ASSERT_EQ(fsm_.PollSequencing(), PowerState::kRailsStabilizing);

  board_.rails_good = false;
  timer_.AdvanceMs(250U);
  EXPECT_EQ(fsm_.PollSequencing(), PowerState::kRailFault);
  EXPECT_FALSE(board_.comparators_armed);
  EXPECT_EQ(board_.emergency_shutdown_calls, 1U);
  EXPECT_FALSE(board_.rail_en);
  EXPECT_FALSE(board_.dac_xsmt);
  EXPECT_TRUE(fsm_.IsFaulted());
  EXPECT_FALSE(fsm_.IsWatchdogFeedPermitted());
}

TEST_F(PowerFsmTest, StreamingAndHostMuteGatingControlsXsmtSafely) {
  AdvanceToSystemReady();
  board_.sai_clock_configured = true;

  // Unmuting host before streaming stays muted because audio is not permitted.
  fsm_.SetHostMute(false);
  EXPECT_FALSE(fsm_.IsHostMuted());
  EXPECT_FALSE(board_.dac_xsmt);

  // Starting streaming transitions to kStreamingPlaying and unmutes XSMT.
  EXPECT_TRUE(fsm_.RequestStartStreaming());
  EXPECT_EQ(fsm_.GetState(), PowerState::kStreamingPlaying);
  EXPECT_TRUE(board_.dac_xsmt);
  EXPECT_EQ(board_.TotalViolations(), 0U);

  // Muting and unmuting while streaming gates XSMT directly.
  fsm_.SetHostMute(true);
  EXPECT_FALSE(board_.dac_xsmt);
  fsm_.SetHostMute(false);
  EXPECT_TRUE(board_.dac_xsmt);
  EXPECT_EQ(board_.TotalViolations(), 0U);

  // Stopping streaming mutes XSMT before returning to kSystemReady.
  fsm_.RequestStopStreaming();
  EXPECT_FALSE(board_.dac_xsmt);
  EXPECT_EQ(fsm_.GetState(), PowerState::kSystemReady);
  EXPECT_EQ(board_.TotalViolations(), 0U);
}

TEST_F(PowerFsmTest, RailFaultLatchesAndCannotBeCleared) {
  AdvanceToSystemReady();
  board_.sai_clock_configured = true;
  fsm_.SetHostMute(false);
  ASSERT_TRUE(fsm_.RequestStartStreaming());
  ASSERT_TRUE(board_.dac_xsmt);

  fsm_.OnRailFaultIsr();
  EXPECT_EQ(fsm_.GetState(), PowerState::kRailFault);
  EXPECT_FALSE(board_.rail_en);
  EXPECT_FALSE(board_.dac_xsmt);
  EXPECT_TRUE(fsm_.IsFaulted());
  EXPECT_FALSE(fsm_.IsWatchdogFeedPermitted());

  // First fault wins: subsequent thermal fault does not overwrite kRailFault.
  fsm_.OnThermalFaultIsr();
  EXPECT_EQ(fsm_.GetState(), PowerState::kRailFault);

  // Runtime calls cannot clear the latched fault or unmute/re-enable rails.
  fsm_.SetHostMute(false);
  EXPECT_FALSE(fsm_.RequestStartStreaming());
  fsm_.RequestStopStreaming();
  EXPECT_EQ(fsm_.PollSequencing(), PowerState::kRailFault);
  EXPECT_EQ(fsm_.GetState(), PowerState::kRailFault);
  EXPECT_FALSE(board_.rail_en);
  EXPECT_FALSE(board_.dac_xsmt);
}

TEST_F(PowerFsmTest, ThermalFaultLatchesAndFirstFaultWins) {
  AdvanceToSystemReady();
  board_.sai_clock_configured = true;
  fsm_.SetHostMute(false);
  ASSERT_TRUE(fsm_.RequestStartStreaming());

  fsm_.OnThermalFaultIsr();
  EXPECT_EQ(fsm_.GetState(), PowerState::kThermalFault);
  EXPECT_FALSE(board_.rail_en);
  EXPECT_FALSE(board_.dac_xsmt);
  EXPECT_TRUE(fsm_.IsFaulted());
  EXPECT_FALSE(fsm_.IsWatchdogFeedPermitted());

  // First fault wins: subsequent rail fault does not overwrite kThermalFault.
  fsm_.OnRailFaultIsr();
  EXPECT_EQ(fsm_.GetState(), PowerState::kThermalFault);

  fsm_.SetHostMute(false);
  EXPECT_FALSE(fsm_.RequestStartStreaming());
  fsm_.RequestStopStreaming();
  EXPECT_EQ(fsm_.PollSequencing(), PowerState::kThermalFault);
  EXPECT_EQ(fsm_.GetState(), PowerState::kThermalFault);
  EXPECT_FALSE(board_.rail_en);
  EXPECT_FALSE(board_.dac_xsmt);
}

TEST_F(PowerFsmTest, ToctouPreemptionDuringRequestStartStreamingUnmute) {
  AdvanceToSystemReady();
  board_.sai_clock_configured = true;
  fsm_.SetHostMute(false);

  board_.on_xsmt_high = [this]() { fsm_.OnRailFaultIsr(); };

  const bool started = fsm_.RequestStartStreaming();
  EXPECT_FALSE(started);
  EXPECT_EQ(fsm_.GetState(), PowerState::kRailFault);
  EXPECT_FALSE(board_.dac_xsmt);
  EXPECT_FALSE(board_.rail_en);
  EXPECT_EQ(board_.TotalViolations(), 0U);
}

TEST_F(PowerFsmTest, ToctouPreemptionDuringSetHostMuteUnmute) {
  AdvanceToSystemReady();
  board_.sai_clock_configured = true;
  fsm_.SetHostMute(true);
  ASSERT_TRUE(fsm_.RequestStartStreaming());
  ASSERT_FALSE(board_.dac_xsmt);

  board_.on_xsmt_high = [this]() { fsm_.OnRailFaultIsr(); };

  fsm_.SetHostMute(false);
  EXPECT_EQ(fsm_.GetState(), PowerState::kRailFault);
  EXPECT_FALSE(board_.dac_xsmt);
  EXPECT_FALSE(board_.rail_en);
  EXPECT_EQ(board_.TotalViolations(), 0U);
}

TEST_F(PowerFsmTest,
       ToctouPreemptionBetweenArmComparatorsAndCasInPollSequencing) {
  ASSERT_TRUE(fsm_.BeginRailStartup());
  timer_.AdvanceMs(100U);
  ASSERT_EQ(fsm_.PollSequencing(), PowerState::kRailsStabilizing);
  timer_.AdvanceMs(250U);

  board_.on_arm_comparators = [this]() { fsm_.OnRailFaultIsr(); };

  const PowerState polled = fsm_.PollSequencing();
  EXPECT_EQ(polled, PowerState::kRailFault);
  EXPECT_EQ(fsm_.GetState(), PowerState::kRailFault);
  EXPECT_FALSE(board_.rail_en);
  EXPECT_FALSE(board_.dac_xsmt);
  EXPECT_GE(board_.emergency_shutdown_calls, 2U);
}

TEST_F(PowerFsmTest, ToctouBrownoutDuringArmComparatorsCaughtByPostArmCheck) {
  ASSERT_TRUE(fsm_.BeginRailStartup());
  timer_.AdvanceMs(bsp::kRailPwrSvSettleMs);
  ASSERT_EQ(fsm_.PollSequencing(), PowerState::kRailsStabilizing);
  timer_.AdvanceMs(bsp::kRailEnSettleMs);

  // Simulate brownout between ArmComparators() and IsRailsGood() without an
  // EXTI falling-edge interrupt firing.
  board_.on_arm_comparators = [this]() { board_.rails_good = false; };

  const PowerState polled = fsm_.PollSequencing();
  EXPECT_EQ(polled, PowerState::kRailFault);
  EXPECT_EQ(fsm_.GetState(), PowerState::kRailFault);
  EXPECT_FALSE(board_.comparators_armed);
  EXPECT_FALSE(board_.rail_en);
  EXPECT_FALSE(board_.dac_xsmt);
  EXPECT_EQ(board_.emergency_shutdown_calls, 1U);
  EXPECT_EQ(board_.TotalViolations(), 0U);
}

TEST_F(PowerFsmTest, MockFlagsRailDropWhileComparatorsArmed) {
  AdvanceToSystemReady();
  ASSERT_TRUE(board_.comparators_armed);
  ASSERT_EQ(board_.rail_en_drop_with_armed_comparators_violations, 0U);

  hw_.SetRailEn(false);
  EXPECT_EQ(board_.rail_en_drop_with_armed_comparators_violations, 1U);
}

TEST_F(PowerFsmTest, ToctouPreemptionOnRailEnTurnsRailsBackOff) {
  ASSERT_TRUE(fsm_.BeginRailStartup());
  timer_.AdvanceMs(bsp::kRailPwrSvSettleMs);

  board_.on_rail_en_high = [this]() { fsm_.OnThermalFaultIsr(); };

  const PowerState polled = fsm_.PollSequencing();
  EXPECT_EQ(polled, PowerState::kThermalFault);
  EXPECT_EQ(fsm_.GetState(), PowerState::kThermalFault);
  EXPECT_FALSE(board_.rail_en);
  EXPECT_FALSE(board_.dac_xsmt);
  EXPECT_FALSE(fsm_.IsRailEnAsserted());
}

TEST_F(PowerFsmTest, EnterLowPowerStandbyDisarmsAndAllowsCleanReSequence) {
  AdvanceToSystemReady();
  ASSERT_TRUE(board_.comparators_armed);
  ASSERT_TRUE(board_.rail_en);
  ASSERT_FALSE(board_.rail_pwr_sv);

  EXPECT_TRUE(fsm_.EnterLowPowerStandby());
  EXPECT_EQ(fsm_.GetState(), PowerState::kBoot);
  EXPECT_FALSE(fsm_.IsRailEnAsserted());
  EXPECT_FALSE(board_.comparators_armed);
  EXPECT_FALSE(board_.dac_xsmt);
  EXPECT_FALSE(board_.rail_en);
  EXPECT_TRUE(board_.rail_pwr_sv);

  // Resume re-sequences analog rails cleanly.
  EXPECT_TRUE(fsm_.BeginRailStartup());
  timer_.AdvanceMs(bsp::kRailPwrSvSettleMs);
  EXPECT_EQ(fsm_.PollSequencing(), PowerState::kRailsStabilizing);
  timer_.AdvanceMs(bsp::kRailEnSettleMs);
  EXPECT_EQ(fsm_.PollSequencing(), PowerState::kSystemReady);
  EXPECT_TRUE(board_.comparators_armed);
  EXPECT_TRUE(board_.IsRailsSettled());
}

TEST_F(PowerFsmTest, EnterLowPowerStandbyNeverClearsLatchedFault) {
  AdvanceToSystemReady();
  fsm_.OnRailFaultIsr();
  ASSERT_EQ(fsm_.GetState(), PowerState::kRailFault);

  EXPECT_FALSE(fsm_.BeginRailStartup());
  EXPECT_EQ(fsm_.PollSequencing(), PowerState::kRailFault);
  fsm_.SetHostMute(false);
  EXPECT_FALSE(board_.dac_xsmt);
  EXPECT_FALSE(fsm_.EnterLowPowerStandby());
  EXPECT_EQ(fsm_.GetState(), PowerState::kRailFault);
  EXPECT_TRUE(fsm_.IsFaulted());
}

TEST(StatusLedPolicyTest, MapsPowerSuspendMuteAndFaultBlink) {
  EXPECT_EQ(ComputeStatusLedBrightness(PowerState::kBoot, false, false, 0U),
            kLedOff);
  EXPECT_EQ(ComputeStatusLedBrightness(PowerState::kRailsStabilizing, false,
                                       false, 0U),
            kLedBootPulseLow);
  EXPECT_EQ(ComputeStatusLedBrightness(PowerState::kRailsStabilizing, false,
                                       false, kLedBlinkPeriodMs),
            kLedBootPulseHigh);
  EXPECT_EQ(
      ComputeStatusLedBrightness(PowerState::kSystemReady, false, false, 0U),
      kLedReady);
  EXPECT_EQ(ComputeStatusLedBrightness(PowerState::kStreamingPlaying, false,
                                       false, 0U),
            kLedStreaming);
  EXPECT_EQ(ComputeStatusLedBrightness(PowerState::kStreamingPlaying, false,
                                       true, 0U),
            kLedReady);
  EXPECT_EQ(
      ComputeStatusLedBrightness(PowerState::kSystemReady, true, false, 0U),
      kLedSuspend);
  EXPECT_EQ(ComputeStatusLedBrightness(PowerState::kRailFault, true, false, 0U),
            kLedOff);
  EXPECT_EQ(ComputeStatusLedBrightness(PowerState::kRailFault, true, false,
                                       kLedBlinkPeriodMs),
            kLedFaultHigh);
  EXPECT_EQ(ComputeStatusLedBrightness(PowerState::kThermalFault, false, false,
                                       kLedBlinkPeriodMs),
            kLedFaultHigh);
  EXPECT_EQ(ComputeStatusLedBrightness(static_cast<PowerState>(99U), false,
                                       false, 0U),
            kLedOff);
}

} // namespace
} // namespace clak2::pwr
