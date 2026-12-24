#include "clak2/app/audio_stream_controller.hpp"

#include <array>
#include <cstdint>
#include <span>

#include <gtest/gtest.h>

#include "clak2/common.hpp"
#include "clak2/pal/dma.hpp"
#include "clak2/pal/sai.hpp"
#include "clak2/pwr/power_fsm.hpp"
#include "mocks/virtual_hardware.hpp"

namespace clak2::app {
namespace {

class AudioStreamControllerTest : public ::testing::Test {
protected:
  using Controller = AudioStreamController<test::MockPlatformTraits>;
  using PowerFsm =
      pwr::PowerStateMachine<test::MockPowerHardware, test::MockTimer>;

  void AdvanceToSystemReady() {
    ASSERT_TRUE(power_fsm_.BeginRailStartup());
    timer_.AdvanceMs(bsp::kRailPwrSvSettleMs);
    ASSERT_EQ(power_fsm_.PollSequencing(), PowerState::kRailsStabilizing);
    timer_.AdvanceMs(bsp::kRailEnSettleMs);
    ASSERT_EQ(power_fsm_.PollSequencing(), PowerState::kSystemReady);
    ASSERT_TRUE(board_.IsRailsSettled());
  }

  test::VirtualBoardState board_{};
  test::MockPowerHardware power_hw_{board_};
  test::MockTimer timer_{board_};
  test::MockSaiTx sai_{board_};
  test::MockCircularDma dma_{board_};
  std::array<SampleQ31, kSaiDmaBufferSamples> dma_buf_{};
  test::MockUsbSource usb_source_{};
  AudioStreamScratch scratch_{};
  PowerFsm power_fsm_{power_hw_, timer_};
  Controller ctrl_{sai_, dma_, dma_buf_, usb_source_, timer_, scratch_};
};

TEST_F(AudioStreamControllerTest,
       StartStreamRejectsUnsupportedFormatAndUnreadyRails) {
  // Reject unsupported rate/format even before rails settle.
  EXPECT_FALSE(
      ctrl_.StartStream(AudioFormat::kPcm24BitPacked, 44'100U, power_fsm_));
  EXPECT_FALSE(ctrl_.StartStream(AudioFormat::kPcm16Bit, kAudioSampleRate96k,
                                 power_fsm_));
  EXPECT_FALSE(ctrl_.IsStreaming());

  // Reject valid format while rails are still in kBoot.
  EXPECT_FALSE(ctrl_.StartStream(AudioFormat::kPcm24BitPacked,
                                 kAudioSampleRate96k, power_fsm_));
  EXPECT_FALSE(ctrl_.IsStreaming());
  EXPECT_FALSE(board_.dma_running);

  // Reject valid format while rails are faulted.
  AdvanceToSystemReady();
  power_fsm_.OnRailFaultIsr();
  ASSERT_EQ(power_fsm_.GetState(), PowerState::kRailFault);
  EXPECT_FALSE(ctrl_.StartStream(AudioFormat::kPcm24BitPacked,
                                 kAudioSampleRate96k, power_fsm_));
  EXPECT_FALSE(ctrl_.IsStreaming());
}

TEST_F(AudioStreamControllerTest,
       StartStreamReconfigureAbortsWhenStoppedAndFaulted) {
  AdvanceToSystemReady();
  ASSERT_TRUE(ctrl_.StartStream(AudioFormat::kPcm24BitPacked,
                                kAudioSampleRate96k, power_fsm_));
  ASSERT_TRUE(ctrl_.IsStreaming());

  // Stop, latch a rail fault, and verify a subsequent StartStream fails
  // cleanly without re-enabling SAI or DMA.
  ctrl_.StopStream(power_fsm_);
  power_fsm_.OnRailFaultIsr();
  EXPECT_FALSE(ctrl_.StartStream(AudioFormat::kPcm24BitPacked,
                                 kAudioSampleRate48k, power_fsm_));
  EXPECT_FALSE(ctrl_.IsStreaming());
  EXPECT_FALSE(board_.dma_running);
  EXPECT_FALSE(board_.sai_enabled);
}

TEST_F(AudioStreamControllerTest, StartStreamRollsBackOnSaiOrPowerFsmFailure) {
  AdvanceToSystemReady();

  // 1. SAI/DMA start failure clears active profile and leaves engine idle.
  sai_.inject_config_error = pal::SaiError::kClockNotReady;
  EXPECT_FALSE(ctrl_.StartStream(AudioFormat::kPcm24BitPacked,
                                 kAudioSampleRate96k, power_fsm_));
  EXPECT_FALSE(ctrl_.IsStreaming());
  EXPECT_FALSE(board_.dma_running);
  EXPECT_EQ(power_fsm_.GetState(), PowerState::kSystemReady);

  sai_.inject_config_error.reset();
  dma_.inject_start_error = pal::DmaError::kTransferError;
  EXPECT_FALSE(ctrl_.StartStream(AudioFormat::kPcm24BitPacked,
                                 kAudioSampleRate96k, power_fsm_));
  EXPECT_FALSE(ctrl_.IsStreaming());
  EXPECT_FALSE(board_.dma_running);
  dma_.inject_start_error.reset();

  // 2. PowerStateMachine faulted during RequestStartStreaming() unmute stops
  // SAI/DMA and clears active profile immediately.
  board_.on_xsmt_high = [this]() { power_fsm_.OnRailFaultIsr(); };
  EXPECT_FALSE(ctrl_.StartStream(AudioFormat::kPcm24BitPacked,
                                 kAudioSampleRate96k, power_fsm_));
  EXPECT_FALSE(ctrl_.IsStreaming());
  EXPECT_FALSE(board_.dma_running);
  EXPECT_FALSE(board_.sai_enabled);
  EXPECT_FALSE(board_.dac_xsmt);
  EXPECT_EQ(power_fsm_.GetState(), PowerState::kRailFault);
}

TEST_F(AudioStreamControllerTest,
       FillHalfBufferZeroFillsWhenAudioNotPermittedOrProfileNull) {
  AdvanceToSystemReady();

  // 1. active_profile_ == nullptr -> half buffer strictly zero-filled.
  dma_buf_.fill(0x5A5A5A5A);
  ctrl_.OnDmaHalfTransferIsr(power_fsm_);
  const size_t half = kSaiDmaBufferSamples / 2U;
  for (size_t i = 0U; i < half; ++i) {
    EXPECT_EQ(dma_buf_[i], 0);
  }
  EXPECT_EQ(dma_buf_[half], 0x5A5A5A5A);

  // 2. PowerState not kStreamingPlaying -> transfer complete zero-filled.
  dma_buf_.fill(0x3C3C3C3C);
  ctrl_.OnDmaTransferCompleteIsr(power_fsm_);
  for (size_t i = half; i < kSaiDmaBufferSamples; ++i) {
    EXPECT_EQ(dma_buf_[i], 0);
  }
  EXPECT_EQ(dma_buf_[0], 0x3C3C3C3C);

  // 3. Active profile set while PowerState is kSystemReady / faulted -> zero.
  ASSERT_TRUE(ctrl_.StartStream(AudioFormat::kPcm24BitPacked,
                                kAudioSampleRate96k, power_fsm_));
  power_fsm_.OnThermalFaultIsr();
  dma_buf_.fill(0x12345678);
  ctrl_.OnDmaHalfTransferIsr(power_fsm_);
  for (size_t i = 0U; i < half; ++i) {
    EXPECT_EQ(dma_buf_[i], 0);
  }
}

TEST_F(AudioStreamControllerTest, ServiceRecoveryGuardsAndFailureLatchesStall) {
  AdvanceToSystemReady();

  // Error flagged when not streaming -> StopStream + false.
  ctrl_.OnDmaErrorIsr(pal::DmaErrorFlags::kTransferError);
  EXPECT_FALSE(ctrl_.ServiceRecovery(power_fsm_));
  EXPECT_FALSE(ctrl_.IsStreaming());

  // Error flagged while streaming, then StartStream fails during recovery ->
  // CheckDmaHealth() immediately reports unhealthy (stalled).
  ASSERT_TRUE(ctrl_.StartStream(AudioFormat::kPcm24BitPacked,
                                kAudioSampleRate96k, power_fsm_));
  ctrl_.OnDmaErrorIsr(pal::DmaErrorFlags::kTransferError);
  sai_.inject_config_error = pal::SaiError::kClockNotReady;
  EXPECT_FALSE(ctrl_.ServiceRecovery(power_fsm_));
  EXPECT_FALSE(ctrl_.IsStreaming());
  EXPECT_FALSE(ctrl_.CheckDmaHealth(timer_.GetTickMs()));
}

TEST_F(AudioStreamControllerTest,
       CheckDmaHealthResetsRecoveryCounterAfterQuietWindow) {
  AdvanceToSystemReady();
  ASSERT_TRUE(ctrl_.StartStream(AudioFormat::kPcm24BitPacked,
                                kAudioSampleRate96k, power_fsm_));

  // First recovery increments attempt count to 1.
  ctrl_.OnDmaErrorIsr(pal::DmaErrorFlags::kTransferError);
  ASSERT_TRUE(ctrl_.ServiceRecovery(power_fsm_));

  // Advance across kRecoveryResetQuietMs (500 ms) with advancing heartbeats.
  timer_.AdvanceMs(Controller::kRecoveryResetQuietMs);
  ctrl_.OnDmaHalfTransferIsr(power_fsm_);
  ASSERT_TRUE(ctrl_.CheckDmaHealth(timer_.GetTickMs()));

  // Because the counter reset to 0, all kMaxRecoveryAttempts fresh recoveries
  // succeed before the next one hits the cap and latches stall.
  for (uint32_t i = 0U; i < Controller::kMaxRecoveryAttempts; ++i) {
    ctrl_.OnDmaErrorIsr(pal::DmaErrorFlags::kTransferError);
    ASSERT_TRUE(ctrl_.ServiceRecovery(power_fsm_));
  }
  ctrl_.OnDmaErrorIsr(pal::DmaErrorFlags::kTransferError);
  EXPECT_FALSE(ctrl_.ServiceRecovery(power_fsm_));
  EXPECT_FALSE(ctrl_.CheckDmaHealth(timer_.GetTickMs()));

  // Stall latch is sticky until hardware reset: StartStream() refuses restart.
  EXPECT_FALSE(ctrl_.StartStream(AudioFormat::kPcm24BitPacked,
                                 kAudioSampleRate96k, power_fsm_));
  EXPECT_FALSE(ctrl_.CheckDmaHealth(timer_.GetTickMs()));
}

TEST_F(AudioStreamControllerTest, StartStreamPropagatesSampleRateToDsp) {
  AdvanceToSystemReady();

  ASSERT_TRUE(ctrl_.StartStream(AudioFormat::kPcm24BitPacked,
                                kAudioSampleRate96k, power_fsm_));
  EXPECT_EQ(ctrl_.GetDspPipeline().GetSampleRateHz(), kAudioSampleRate96k);

  ASSERT_TRUE(ctrl_.StartStream(AudioFormat::kPcm24BitPacked,
                                kAudioSampleRate48k, power_fsm_));
  EXPECT_EQ(ctrl_.GetDspPipeline().GetSampleRateHz(), kAudioSampleRate48k);

  ASSERT_TRUE(ctrl_.StartStream(AudioFormat::kPcm16Bit, kAudioSampleRate48k,
                                power_fsm_));
  EXPECT_EQ(ctrl_.GetDspPipeline().GetSampleRateHz(), kAudioSampleRate48k);
}

} // namespace
} // namespace clak2::app
