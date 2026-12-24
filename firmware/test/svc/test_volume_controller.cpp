#include "clak2/svc/volume_controller.hpp"

#include <cstdint>

#include <gtest/gtest.h>

#include "clak2/drv/pcm5122.hpp"
#include "mocks/virtual_hardware.hpp"

namespace clak2::svc {
namespace {

using TestDac = drv::Pcm5122Driver<test::MockSpiBus, test::MockTimer>;
using TestVolumeController =
    VolumeController<TestDac, test::MockAdc, test::MockTimer>;

class VolumeControllerTest : public ::testing::Test {
protected:
  void InitializeReadySystem() {
    board_.ForceRailsSettledForUnitTest();
    const auto init_res = dac_.Initialize();
    ASSERT_TRUE(init_res.has_value());
    tx_calls_after_init_ = spi_.transmit_calls;
  }

  test::VirtualBoardState board_{};
  test::MockTimer timer_{board_};
  test::MockSpiBus spi_{board_};
  test::MockAdc adc_{};
  TestDac dac_{spi_, timer_};
  TestVolumeController ctrl_{dac_, adc_, timer_};
  uint32_t tx_calls_after_init_{0U};
};

TEST_F(VolumeControllerTest, SkipsUpdateWhenRailsAreNotOperational) {
  InitializeReadySystem();
  adc_.raw_value = 65535U;

  for (const PowerState state : {
           PowerState::kBoot,
           PowerState::kRailsStabilizing,
           PowerState::kRailFault,
           PowerState::kThermalFault,
       }) {
    const auto res = ctrl_.Update(state);
    ASSERT_TRUE(res.has_value());
    EXPECT_FALSE(res.value());
  }
  EXPECT_EQ(spi_.transmit_calls, tx_calls_after_init_);
  EXPECT_FALSE(ctrl_.HasSentVolume());
}

TEST_F(VolumeControllerTest, SkipsUpdateWhenDacIsUninitialized) {
  board_.ForceRailsSettledForUnitTest();
  adc_.raw_value = 65535U;

  const auto res = ctrl_.Update(PowerState::kSystemReady);
  ASSERT_TRUE(res.has_value());
  EXPECT_FALSE(res.value());
  EXPECT_EQ(spi_.transmit_calls, 0U);
  EXPECT_FALSE(ctrl_.HasSentVolume());
}

TEST_F(VolumeControllerTest, Enforces100HzPacing) {
  InitializeReadySystem();
  adc_.raw_value = 65535U;

  const auto first_res = ctrl_.Update(PowerState::kSystemReady);
  ASSERT_TRUE(first_res.has_value());
  EXPECT_TRUE(first_res.value());

  adc_.raw_value = 0U;
  timer_.AdvanceMs(5U);
  const auto res_5ms = ctrl_.Update(PowerState::kSystemReady);
  ASSERT_TRUE(res_5ms.has_value());
  EXPECT_FALSE(res_5ms.value());

  timer_.AdvanceMs(4U);
  const auto res_9ms = ctrl_.Update(PowerState::kSystemReady);
  ASSERT_TRUE(res_9ms.has_value());
  EXPECT_FALSE(res_9ms.value());

  timer_.AdvanceMs(1U);
  const auto res_10ms = ctrl_.Update(PowerState::kSystemReady);
  ASSERT_TRUE(res_10ms.has_value());
  EXPECT_TRUE(res_10ms.value());
  // EMA step from 1.0f toward 0.0f yields 0.9f -> 48 + (160 * 0.01) = 49.6
  // -> 50.
  EXPECT_EQ(ctrl_.GetLastSentRegister(), 50U);
}

TEST_F(VolumeControllerTest, FullScaleAndZeroMapToUnityAndMute) {
  InitializeReadySystem();

  adc_.raw_value = 65535U;
  const auto full_res = ctrl_.Update(PowerState::kStreamingPlaying);
  ASSERT_TRUE(full_res.has_value());
  EXPECT_TRUE(full_res.value());
  EXPECT_EQ(ctrl_.GetLastSentRegister(), TestVolumeController::kUnityVolumeReg);
  EXPECT_EQ(TestVolumeController::kUnityVolumeReg, 0x30U);
  EXPECT_EQ(dac_.GetLastVolumeRegister(), 0x30U);
  EXPECT_FALSE(ctrl_.IsMuted());

  ctrl_.Reset();
  adc_.raw_value = 0U;
  const auto zero_res = ctrl_.Update(PowerState::kStreamingPlaying);
  ASSERT_TRUE(zero_res.has_value());
  EXPECT_TRUE(zero_res.value());
  EXPECT_EQ(ctrl_.GetLastSentRegister(), drv::kVolumeMuteReg);
  EXPECT_EQ(dac_.GetLastVolumeRegister(), 0xFFU);
  EXPECT_TRUE(ctrl_.IsMuted());
}

TEST_F(VolumeControllerTest, EmaSmoothingConvergesSmoothlyOnStepChange) {
  InitializeReadySystem();
  adc_.raw_value = 0U;

  const auto init_sample = ctrl_.Update(PowerState::kSystemReady);
  ASSERT_TRUE(init_sample.has_value());
  EXPECT_TRUE(init_sample.value());
  EXPECT_TRUE(ctrl_.IsMuted());
  EXPECT_EQ(ctrl_.GetLastSentRegister(), drv::kVolumeMuteReg);

  adc_.raw_value = 65535U;
  timer_.AdvanceMs(10U);
  const auto step_one = ctrl_.Update(PowerState::kSystemReady);
  ASSERT_TRUE(step_one.has_value());
  EXPECT_TRUE(step_one.value());
  EXPECT_FALSE(ctrl_.IsMuted());
  EXPECT_FLOAT_EQ(ctrl_.GetSmoothedNormalized(), 0.1f);
  EXPECT_GT(ctrl_.GetLastSentRegister(), TestVolumeController::kUnityVolumeReg);

  float prev_norm = ctrl_.GetSmoothedNormalized();
  uint8_t prev_reg = ctrl_.GetLastSentRegister();
  for (uint32_t i = 0U; i < 80U; ++i) {
    timer_.AdvanceMs(10U);
    const auto res = ctrl_.Update(PowerState::kSystemReady);
    ASSERT_TRUE(res.has_value());
    const float cur_norm = ctrl_.GetSmoothedNormalized();
    const uint8_t cur_reg = ctrl_.GetLastSentRegister();
    EXPECT_GE(cur_norm, prev_norm);
    EXPECT_LE(cur_reg, prev_reg);
    prev_norm = cur_norm;
    prev_reg = cur_reg;
  }

  EXPECT_GT(ctrl_.GetSmoothedNormalized(), 0.999f);
  EXPECT_EQ(ctrl_.GetLastSentRegister(), TestVolumeController::kUnityVolumeReg);
}

TEST_F(VolumeControllerTest, MuteHysteresisPreventsChatterNearThreshold) {
  InitializeReadySystem();

  // Start muted at 0.0f.
  adc_.raw_value = 0U;
  const auto mute_res = ctrl_.Update(PowerState::kSystemReady);
  ASSERT_TRUE(mute_res.has_value());
  EXPECT_TRUE(mute_res.value());
  EXPECT_TRUE(ctrl_.IsMuted());
  EXPECT_EQ(ctrl_.GetLastSentRegister(), drv::kVolumeMuteReg);

  // Move to ~0.015f (raw = 983): between kMuteEnter (0.01) and kMuteExit
  // (0.02).
  adc_.raw_value = 983U;
  for (uint32_t i = 0U; i < 80U; ++i) {
    timer_.AdvanceMs(10U);
    const auto res = ctrl_.Update(PowerState::kSystemReady);
    ASSERT_TRUE(res.has_value());
    EXPECT_FALSE(res.value());
    EXPECT_TRUE(ctrl_.IsMuted());
  }
  EXPECT_EQ(ctrl_.GetLastSentRegister(), drv::kVolumeMuteReg);

  // Move to >= 0.02f (raw = 1311 -> 0.0200046f) and let EMA converge across
  // exit threshold.
  adc_.raw_value = 1311U;
  for (uint32_t i = 0U; i < 100U; ++i) {
    timer_.AdvanceMs(10U);
    const auto res = ctrl_.Update(PowerState::kSystemReady);
    ASSERT_TRUE(res.has_value());
  }
  EXPECT_FALSE(ctrl_.IsMuted());
  EXPECT_NE(ctrl_.GetLastSentRegister(), drv::kVolumeMuteReg);
}

TEST_F(VolumeControllerTest, StepHysteresisSuppressesTinyAdcJitter) {
  InitializeReadySystem();

  adc_.raw_value = 32768U;
  const auto first_res = ctrl_.Update(PowerState::kSystemReady);
  ASSERT_TRUE(first_res.has_value());
  EXPECT_TRUE(first_res.value());
  const uint8_t stable_reg = ctrl_.GetLastSentRegister();
  const uint32_t tx_before_jitter = spi_.transmit_calls;

  for (uint32_t i = 0U; i < 20U; ++i) {
    adc_.raw_value = (i % 2U == 0U) ? 32788U : 32748U;
    timer_.AdvanceMs(10U);
    const auto res = ctrl_.Update(PowerState::kSystemReady);
    ASSERT_TRUE(res.has_value());
    EXPECT_FALSE(res.value());
  }

  EXPECT_EQ(ctrl_.GetLastSentRegister(), stable_reg);
  EXPECT_EQ(spi_.transmit_calls, tx_before_jitter);
}

TEST_F(VolumeControllerTest, SpiErrorIncrementsCounterAndRetriesCleanly) {
  InitializeReadySystem();

  adc_.raw_value = 65535U;
  const auto init_vol = ctrl_.Update(PowerState::kSystemReady);
  ASSERT_TRUE(init_vol.has_value());
  EXPECT_TRUE(init_vol.value());
  EXPECT_EQ(ctrl_.GetLastSentRegister(), TestVolumeController::kUnityVolumeReg);

  adc_.raw_value = 0U;
  spi_.inject_error = pal::SpiError::kTimeout;
  timer_.AdvanceMs(10U);
  const auto err_res = ctrl_.Update(PowerState::kSystemReady);
  ASSERT_FALSE(err_res.has_value());
  EXPECT_EQ(err_res.error(), drv::Pcm5122Error::kSpiTimeout);
  EXPECT_EQ(ctrl_.GetSpiErrorCount(), 1U);
  EXPECT_EQ(ctrl_.GetLastSentRegister(), TestVolumeController::kUnityVolumeReg);

  spi_.inject_error.reset();
  timer_.AdvanceMs(10U);
  const auto backoff_res = ctrl_.Update(PowerState::kSystemReady);
  ASSERT_TRUE(backoff_res.has_value());
  EXPECT_FALSE(backoff_res.value());
  EXPECT_EQ(ctrl_.GetLastSentRegister(), TestVolumeController::kUnityVolumeReg);

  timer_.AdvanceMs(90U);
  const auto retry_res = ctrl_.Update(PowerState::kSystemReady);
  ASSERT_TRUE(retry_res.has_value());
  EXPECT_TRUE(retry_res.value());
  EXPECT_EQ(ctrl_.GetSpiErrorCount(), 1U);
  // Two EMA steps (1.0f -> 0.9f -> 0.81f) -> 48 + (160 * 0.0361) = 53.78 -> 54.
  EXPECT_EQ(ctrl_.GetLastSentRegister(), 54U);
  EXPECT_EQ(dac_.GetLastVolumeRegister(), 54U);
}

TEST_F(VolumeControllerTest,
       ConsecutiveSpiErrorsBackOffAndMarkDacUninitializedAtCap) {
  InitializeReadySystem();

  adc_.raw_value = 65535U;
  const auto init_vol = ctrl_.Update(PowerState::kSystemReady);
  ASSERT_TRUE(init_vol.has_value());
  EXPECT_TRUE(init_vol.value());

  adc_.raw_value = 0U;
  spi_.inject_error = pal::SpiError::kTimeout;
  spi_.consume_injected_error = false;

  timer_.AdvanceMs(10U);
  const auto first_err = ctrl_.Update(PowerState::kSystemReady);
  ASSERT_FALSE(first_err.has_value());
  EXPECT_EQ(first_err.error(), drv::Pcm5122Error::kSpiTimeout);
  EXPECT_EQ(ctrl_.GetSpiErrorCount(), 1U);
  EXPECT_TRUE(dac_.IsInitialized());

  uint32_t expected_errors = 1U;
  for (const uint32_t backoff_ms : {100U, 200U, 400U, 800U}) {
    timer_.AdvanceMs(backoff_ms - 1U);
    const auto waiting = ctrl_.Update(PowerState::kSystemReady);
    ASSERT_TRUE(waiting.has_value());
    EXPECT_FALSE(waiting.value());
    EXPECT_EQ(ctrl_.GetSpiErrorCount(), expected_errors);

    timer_.AdvanceMs(1U);
    const auto err_res = ctrl_.Update(PowerState::kSystemReady);
    ASSERT_FALSE(err_res.has_value());
    EXPECT_EQ(err_res.error(), drv::Pcm5122Error::kSpiTimeout);
    ++expected_errors;
    EXPECT_EQ(ctrl_.GetSpiErrorCount(), expected_errors);
  }

  EXPECT_EQ(ctrl_.GetSpiErrorCount(), 5U);
  EXPECT_FALSE(dac_.IsInitialized());
  EXPECT_EQ(dac_.GetLastVolumeRegister(), drv::kVolumeMuteReg);

  // Subsequent updates skip cleanly once DAC is marked uninitialized.
  spi_.inject_error.reset();
  timer_.AdvanceMs(1000U);
  const auto post_cap = ctrl_.Update(PowerState::kSystemReady);
  ASSERT_TRUE(post_cap.has_value());
  EXPECT_FALSE(post_cap.value());
  EXPECT_EQ(ctrl_.GetSpiErrorCount(), 5U);
}

} // namespace
} // namespace clak2::svc
