#include "clak2/app/system_manager.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "clak2/app/audio_stream_controller.hpp"
#include "clak2/common.hpp"
#include "clak2/drv/pcm5122.hpp"
#include "clak2/pal/dma.hpp"
#include "clak2/pal/nvic.hpp"
#include "clak2/pwr/status_led.hpp"
#include "clak2/usb/audio_callbacks.hpp"
#include "clak2/usb/usb_descriptors.hpp"
#include "mocks/virtual_hardware.hpp"

namespace clak2::app {
namespace {

[[nodiscard]] std::vector<uint8_t>
Make24BitPackedStereoBytes(size_t frame_count, int32_t left_q23,
                           int32_t right_q23) {
  std::vector<uint8_t> bytes;
  bytes.reserve(frame_count * 6U);
  const auto u_l = static_cast<uint32_t>(left_q23);
  const auto u_r = static_cast<uint32_t>(right_q23);
  for (size_t i = 0U; i < frame_count; ++i) {
    bytes.push_back(static_cast<uint8_t>(u_l & 0xFFU));
    bytes.push_back(static_cast<uint8_t>((u_l >> 8U) & 0xFFU));
    bytes.push_back(static_cast<uint8_t>((u_l >> 16U) & 0xFFU));
    bytes.push_back(static_cast<uint8_t>(u_r & 0xFFU));
    bytes.push_back(static_cast<uint8_t>((u_r >> 8U) & 0xFFU));
    bytes.push_back(static_cast<uint8_t>((u_r >> 16U) & 0xFFU));
  }
  return bytes;
}

class SystemIntegrationTest : public ::testing::Test {
protected:
  void SetUp() override {
    test::MockNvic::Reset();
    usb::ResetAudioCallbackState();
  }

  void TearDown() override {
    usb::ResetAudioCallbackState();
    test::MockNvic::Reset();
  }

  struct Harness {
    test::VirtualBoardState board{};
    test::MockPowerHardware power_hw{board};
    test::MockTimer timer{board};
    test::MockSpiBus spi{board};
    test::MockSaiTx sai{board};
    test::MockCircularDma dma{board};
    std::array<SampleQ31, kSaiDmaBufferSamples> dma_buf{};
    test::MockAdc adc{};
    test::MockWatchdog watchdog{};
    test::MockUsbSource usb_source{};
    test::MockUsbDevice usb_device{board};
    AudioStreamScratch audio_scratch{};
    SystemManager<test::MockPlatformTraits> sys{{
        .power_hw = power_hw,
        .timer = timer,
        .spi_bus = spi,
        .sai = sai,
        .sai_dma = dma,
        .circular_dma_buffer = dma_buf,
        .adc = adc,
        .watchdog = watchdog,
        .usb_source = usb_source,
        .usb_device = usb_device,
        .audio_scratch = audio_scratch,
    }};

    void BootToSystemReady(uint32_t uid0 = 0xDEADBEEFU) {
      sys.Initialize(uid0);
      sys.RunSuperloopIteration(); // t = 0 ms
      timer.AdvanceMs(100U);
      sys.RunSuperloopIteration(); // t = 100 ms -> RAIL_EN high
      timer.AdvanceMs(250U);
      sys.RunSuperloopIteration(); // t = 350 ms -> kSystemReady + DAC init
    }

    void StartActiveStream24BitPacked() {
      board.on_usb_poll_task = [this]() {
        EXPECT_TRUE(usb::HandleSetInterface(usb::kItfAudioStreaming,
                                            usb::kAlt24BitPacked));
        EXPECT_TRUE(usb::HandleSetMute(false));
        board.on_usb_poll_task = nullptr;
      };
      sys.RunSuperloopIteration();
    }
  };
};

TEST_F(SystemIntegrationTest, FullLifecycleStartupPlaybackConcealmentAndSleep) {
  Harness h{};

  h.sys.Initialize(0xCAFE1234U);
  EXPECT_EQ(h.sys.GetPowerState(), PowerState::kRailsStabilizing);
  EXPECT_TRUE(h.watchdog.IsStarted());
  EXPECT_EQ(h.watchdog.last_timeout_ms,
            SystemManager<test::MockPlatformTraits>::kWatchdogTimeoutMs);

  // Superloop at 0 ms: still stabilizing PWR_SV.
  h.sys.RunSuperloopIteration();
  EXPECT_EQ(h.sys.GetPowerState(), PowerState::kRailsStabilizing);
  EXPECT_FALSE(h.sys.IsDacInitialized());
  EXPECT_EQ(h.watchdog.feed_count, 1U);

  // Superloop at 100 ms: raises RAIL_EN, enters RAIL_EN settling.
  h.timer.AdvanceMs(100U);
  h.sys.RunSuperloopIteration();
  EXPECT_EQ(h.sys.GetPowerState(), PowerState::kRailsStabilizing);
  EXPECT_TRUE(h.board.rail_en);
  EXPECT_FALSE(h.sys.IsDacInitialized());
  EXPECT_EQ(h.watchdog.feed_count, 2U);

  // Superloop at 350 ms: reaches kSystemReady, initializes PCM5122 over SPI2,
  // starts ADC1, and feeds watchdog with zero contract violations.
  h.timer.AdvanceMs(250U);
  h.sys.RunSuperloopIteration();
  EXPECT_EQ(h.sys.GetPowerState(), PowerState::kSystemReady);
  EXPECT_TRUE(h.sys.IsDacInitialized());
  EXPECT_TRUE(h.adc.IsRunning());
  EXPECT_EQ(h.watchdog.feed_count, 3U);
  EXPECT_EQ(h.board.TotalViolations(), 0U);
  EXPECT_EQ(h.usb_device.last_basepri_during_poll,
            static_cast<uint32_t>(pal::InterruptPriority::kBasepriMaskSaiDma));

  // Trigger USB stream start (Alt 1, 24-bit packed @ 96 kHz default) and
  // unmute inside USB task.
  h.board.on_usb_poll_task = [&h]() {
    EXPECT_TRUE(
        usb::HandleSetInterface(usb::kItfAudioStreaming, usb::kAlt24BitPacked));
    EXPECT_TRUE(usb::HandleSetMute(false));
    h.board.on_usb_poll_task = nullptr;
  };
  h.sys.RunSuperloopIteration();

  EXPECT_EQ(h.board.spi_during_usb_task_violations, 0U);
  EXPECT_EQ(h.sys.GetPowerState(), PowerState::kStreamingPlaying);
  EXPECT_TRUE(h.sys.IsStreaming());
  EXPECT_TRUE(h.board.dma_running);
  EXPECT_TRUE(h.board.sai_enabled);
  EXPECT_EQ(h.sai.last_config.sample_rate_hz, kAudioSampleRate96k);
  EXPECT_TRUE(h.board.dac_xsmt);
  EXPECT_EQ(h.board.TotalViolations(), 0U);

  // Push 96 stereo frames (24-bit packed, 6 B/frame) and fire Half-Transfer
  // ISR.
  const auto pcm_bytes = Make24BitPackedStereoBytes(96U, 0x100000, 0x200000);
  h.usb_source.PushBytes(pcm_bytes);
  ASSERT_EQ(h.usb_source.AvailableFrames(6U), 96U);

  h.sys.OnSaiDmaHalfTransferIsr();
  EXPECT_EQ(h.sys.GetAudioController().GetDmaHeartbeatCount(), 1U);
  EXPECT_EQ(h.sys.GetAudioController().GetLastFifoFrames(), 96U);
  EXPECT_EQ(h.usb_source.RawBufferedBytes(), 0U);

  constexpr size_t kHalfSamples = kSaiDmaBufferSamples / 2U;
  bool first_half_has_nonzero = false;
  for (size_t i = 0U; i < kHalfSamples; ++i) {
    if (h.dma_buf[i] != 0) {
      first_half_has_nonzero = true;
      break;
    }
  }
  EXPECT_TRUE(first_half_has_nonzero);

  // Fire Transfer-Complete ISR with empty FIFO -> underrun concealment.
  h.sys.OnSaiDmaTransferCompleteIsr();
  EXPECT_EQ(h.sys.GetAudioController().GetDmaHeartbeatCount(), 2U);
  EXPECT_EQ(h.sys.GetAudioController().GetUnderrunCount(), 1U);
  EXPECT_TRUE(h.sys.GetAudioController().GetDspPipeline().IsInUnderrun());
  EXPECT_EQ(h.sys.GetAudioController().GetLastFifoFrames(), 0U);

  // First 4 frames of second half taper down toward zero; remaining frames are
  // zero-filled.
  EXPECT_GT(h.dma_buf[kHalfSamples], 0);
  EXPECT_GT(h.dma_buf[kHalfSamples + 2U], 0);
  EXPECT_GT(h.dma_buf[kHalfSamples], h.dma_buf[kHalfSamples + 2U]);
  for (size_t i = kHalfSamples + (4U * kAudioChannels);
       i < kSaiDmaBufferSamples; ++i) {
    EXPECT_EQ(h.dma_buf[i], 0);
  }

  // Repeat underrun ISR: fifo remains 0 and underrun count increments.
  h.sys.OnSaiDmaTransferCompleteIsr();
  EXPECT_EQ(h.sys.GetAudioController().GetUnderrunCount(), 2U);
  EXPECT_EQ(h.sys.GetAudioController().GetLastFifoFrames(), 0U);

  // Sleep eligibility check.
  h.usb_device.event_ready = true;
  EXPECT_FALSE(h.sys.CanEnterSleep());
  h.usb_device.event_ready = false;
  EXPECT_TRUE(h.sys.CanEnterSleep());
}

TEST_F(SystemIntegrationTest,
       CompFaultLatchesStopsStreamAndSuppressesWatchdog) {
  Harness h{};
  h.BootToSystemReady();
  h.StartActiveStream24BitPacked();
  ASSERT_EQ(h.sys.GetPowerState(), PowerState::kStreamingPlaying);

  const uint32_t feeds_before_fault = h.watchdog.feed_count;

  h.sys.OnCompFaultIsr();
  EXPECT_EQ(h.sys.GetPowerState(), PowerState::kRailFault);
  EXPECT_FALSE(h.board.rail_en);
  EXPECT_FALSE(h.board.dac_xsmt);

  h.sys.RunSuperloopIteration();
  EXPECT_FALSE(h.sys.IsStreaming());
  EXPECT_FALSE(h.board.dma_running);
  EXPECT_FALSE(h.board.sai_enabled);
  EXPECT_EQ(h.watchdog.feed_count, feeds_before_fault);

  // Subsequent USB unmute and interface activation cannot revive playback.
  h.board.on_usb_poll_task = [&h]() {
    EXPECT_TRUE(
        usb::HandleSetInterface(usb::kItfAudioStreaming, usb::kAlt24BitPacked));
    EXPECT_TRUE(usb::HandleSetMute(false));
    h.board.on_usb_poll_task = nullptr;
  };
  h.sys.RunSuperloopIteration();

  EXPECT_EQ(h.sys.GetPowerState(), PowerState::kRailFault);
  EXPECT_FALSE(h.sys.IsStreaming());
  EXPECT_FALSE(h.board.dma_running);
  EXPECT_FALSE(h.board.dac_xsmt);
  EXPECT_EQ(h.watchdog.feed_count, feeds_before_fault);
}

TEST_F(SystemIntegrationTest, DtsFaultLatchesStopsStreamAndSuppressesWatchdog) {
  Harness h{};
  h.BootToSystemReady();
  h.StartActiveStream24BitPacked();
  ASSERT_EQ(h.sys.GetPowerState(), PowerState::kStreamingPlaying);

  const uint32_t feeds_before_fault = h.watchdog.feed_count;

  h.sys.OnDtsFaultIsr();
  EXPECT_EQ(h.sys.GetPowerState(), PowerState::kThermalFault);
  EXPECT_FALSE(h.board.rail_en);
  EXPECT_FALSE(h.board.dac_xsmt);

  h.sys.RunSuperloopIteration();
  EXPECT_FALSE(h.sys.IsStreaming());
  EXPECT_FALSE(h.board.dma_running);
  EXPECT_FALSE(h.board.sai_enabled);
  EXPECT_EQ(h.watchdog.feed_count, feeds_before_fault);
}

TEST_F(SystemIntegrationTest, DmaStallSuppressesWatchdogFeeding) {
  Harness h{};
  h.BootToSystemReady();
  h.StartActiveStream24BitPacked();
  ASSERT_TRUE(h.sys.IsStreaming());

  const uint32_t feeds_before_stall = h.watchdog.feed_count;

  // Advance timer past kDefaultMaxDmaStallMs without advancing DMA heartbeat.
  h.timer.AdvanceMs(
      AudioStreamController<test::MockPlatformTraits>::kDefaultMaxDmaStallMs);
  h.sys.RunSuperloopIteration();

  EXPECT_EQ(h.watchdog.feed_count, feeds_before_stall);
}

TEST_F(SystemIntegrationTest,
       PersistentDmaRecoveryLoopCapsRetriesAndSuppressesWatchdog) {
  Harness h{};
  h.BootToSystemReady();
  h.StartActiveStream24BitPacked();
  ASSERT_TRUE(h.sys.IsStreaming());

  const uint32_t max_retries =
      AudioStreamController<test::MockPlatformTraits>::kMaxRecoveryAttempts;
  for (uint32_t i = 0U; i < max_retries; ++i) {
    h.sys.OnSaiDmaErrorIsr(pal::DmaErrorFlags::kTransferError);
    h.sys.RunSuperloopIteration();
  }

  const uint32_t feeds_at_cap = h.watchdog.feed_count;
  h.sys.OnSaiDmaErrorIsr(pal::DmaErrorFlags::kTransferError);
  h.sys.RunSuperloopIteration();

  EXPECT_FALSE(h.sys.IsStreaming());
  EXPECT_EQ(h.watchdog.feed_count, feeds_at_cap);
  EXPECT_FALSE(h.sys.GetAudioController().CheckDmaHealth(h.timer.GetTickMs()));
}

TEST_F(SystemIntegrationTest,
       PendingStartDuringRailStartupBeginsOnceSystemReady) {
  Harness h{};
  h.sys.Initialize(0x11111111U);
  ASSERT_EQ(h.sys.GetPowerState(), PowerState::kRailsStabilizing);

  // Host selects Alt 1 & unmutes during the 350 ms rail startup window.
  h.board.on_usb_poll_task = []() {
    EXPECT_TRUE(
        usb::HandleSetInterface(usb::kItfAudioStreaming, usb::kAlt24BitPacked));
    EXPECT_TRUE(usb::HandleSetMute(false));
  };
  h.sys.RunSuperloopIteration();
  EXPECT_FALSE(h.sys.IsStreaming());

  // Complete rail sequencing: deferred start should engage automatically.
  h.timer.AdvanceMs(bsp::kRailPwrSvSettleMs);
  h.sys.RunSuperloopIteration();
  h.timer.AdvanceMs(bsp::kRailEnSettleMs);
  h.sys.RunSuperloopIteration();

  EXPECT_TRUE(h.sys.IsDacInitialized());
  EXPECT_TRUE(h.sys.IsStreaming());
  EXPECT_EQ(h.sys.GetPowerState(), PowerState::kStreamingPlaying);
  EXPECT_TRUE(h.board.dac_xsmt);
  EXPECT_EQ(h.board.TotalViolations(), 0U);
}

TEST_F(SystemIntegrationTest, EnterSleepIfIdleChecksEventReadyUnderBasepri) {
  Harness h{};
  h.BootToSystemReady();

  h.usb_device.event_ready = true;
  EXPECT_FALSE(h.sys.EnterSleepIfIdle());

  h.usb_device.event_ready = false;
  EXPECT_TRUE(h.sys.EnterSleepIfIdle());
  EXPECT_EQ(test::MockNvic::GetBasepri(), 0U);
}

TEST_F(SystemIntegrationTest, DmaErrorRecoveryRestartsStreamCleanly) {
  Harness h{};
  h.BootToSystemReady();
  h.StartActiveStream24BitPacked();
  ASSERT_TRUE(h.sys.IsStreaming());

  h.sys.OnSaiDmaErrorIsr(pal::DmaErrorFlags::kTransferError);
  EXPECT_EQ(h.sys.GetAudioController().GetDmaErrorCount(), 1U);
  EXPECT_TRUE(h.sys.GetAudioController().NeedsRecovery());

  h.sys.RunSuperloopIteration();
  EXPECT_FALSE(h.sys.GetAudioController().NeedsRecovery());
  EXPECT_TRUE(h.sys.IsStreaming());
  EXPECT_TRUE(h.board.dma_running);
  EXPECT_TRUE(h.board.sai_enabled);
  EXPECT_TRUE(h.board.dac_xsmt);
  EXPECT_EQ(h.board.TotalViolations(), 0U);
}

TEST_F(SystemIntegrationTest, SuperloopVolumeUpdateWritesSpiOutsideUsbTask) {
  Harness h{};
  h.BootToSystemReady();
  ASSERT_TRUE(h.sys.IsDacInitialized());

  const uint8_t initial_vol_reg =
      h.spi.GetRegister(std::to_underlying(drv::Pcm5122Reg::kVolLeft));

  h.adc.raw_value = 65'535U;
  h.timer.AdvanceMs(10U);
  h.sys.RunSuperloopIteration();

  const uint8_t updated_vol_reg =
      h.spi.GetRegister(std::to_underlying(drv::Pcm5122Reg::kVolLeft));
  EXPECT_NE(updated_vol_reg, initial_vol_reg);
  EXPECT_EQ(updated_vol_reg, h.sys.GetVolumeController().GetLastSentRegister());
  EXPECT_EQ(h.board.spi_during_usb_task_violations, 0U);
  EXPECT_EQ(h.board.TotalViolations(), 0U);
}

TEST_F(SystemIntegrationTest, DacInitRetryStopsAfterMaxRetries) {
  Harness h{};
  h.spi.inject_error = pal::SpiError::kTimeout;
  h.spi.consume_injected_error = false;

  h.BootToSystemReady();
  ASSERT_EQ(h.sys.GetPowerState(), PowerState::kSystemReady);
  EXPECT_FALSE(h.sys.IsDacInitialized());
  EXPECT_EQ(h.sys.GetDacInitRetries(), 1U);

  h.sys.RunSuperloopIteration();
  EXPECT_EQ(h.sys.GetDacInitRetries(), 2U);

  h.sys.RunSuperloopIteration();
  EXPECT_EQ(h.sys.GetDacInitRetries(), 3U);
  EXPECT_EQ(h.sys.GetDacInitRetries(),
            SystemManager<test::MockPlatformTraits>::kMaxDacInitRetries);

  const uint32_t tx_calls_at_cap = h.spi.transmit_calls;
  h.sys.RunSuperloopIteration();
  h.sys.RunSuperloopIteration();
  EXPECT_EQ(h.sys.GetDacInitRetries(),
            SystemManager<test::MockPlatformTraits>::kMaxDacInitRetries);
  EXPECT_EQ(h.spi.transmit_calls, tx_calls_at_cap);
  EXPECT_FALSE(h.sys.IsDacInitialized());
}

TEST_F(SystemIntegrationTest,
       UsbSuspendGatesRailsAndResumeRestoresReadyAndLed) {
  Harness h{};
  h.BootToSystemReady();
  EXPECT_EQ(h.board.led_brightness, pwr::kLedReady);

  h.StartActiveStream24BitPacked();
  ASSERT_EQ(h.sys.GetPowerState(), PowerState::kStreamingPlaying);
  EXPECT_EQ(h.board.led_brightness, pwr::kLedStreaming);

  const auto stale_bytes = Make24BitPackedStereoBytes(16U, 0x010203, 0x040506);
  h.usb_source.PushBytes(stale_bytes);
  ASSERT_GT(h.usb_source.RawBufferedBytes(), 0U);

  // Suspend stops stream, flushes FIFO, stops ADC, marks DAC uninit, gates
  // rails off, and dims LED.
  h.board.on_usb_poll_task = [&h]() {
    usb::HandleSuspend();
    h.board.on_usb_poll_task = nullptr;
  };
  h.sys.RunSuperloopIteration();
  EXPECT_TRUE(h.sys.IsUsbSuspended());
  EXPECT_EQ(h.sys.GetPowerState(), PowerState::kBoot);
  EXPECT_FALSE(h.sys.IsStreaming());
  EXPECT_EQ(h.usb_source.RawBufferedBytes(), 0U);
  EXPECT_FALSE(h.adc.IsRunning());
  EXPECT_FALSE(h.sys.IsDacInitialized());
  EXPECT_FALSE(h.board.comparators_armed);
  EXPECT_FALSE(h.board.rail_en);
  EXPECT_TRUE(h.board.rail_pwr_sv);
  EXPECT_EQ(h.board.led_brightness, pwr::kLedSuspend);

  // Bare HandleResume() when streaming was active restarts sequencing and
  // restores PowerState::kStreamingPlaying once rails + DAC re-initialize.
  h.board.on_usb_poll_task = [&h]() {
    usb::HandleResume();
    h.board.on_usb_poll_task = nullptr;
  };
  h.sys.RunSuperloopIteration();
  EXPECT_FALSE(h.sys.IsUsbSuspended());
  EXPECT_EQ(h.sys.GetPowerState(), PowerState::kRailsStabilizing);
  h.timer.AdvanceMs(bsp::kRailPwrSvSettleMs);
  h.sys.RunSuperloopIteration();
  h.timer.AdvanceMs(bsp::kRailEnSettleMs);
  h.sys.RunSuperloopIteration();
  EXPECT_EQ(h.sys.GetPowerState(), PowerState::kStreamingPlaying);
  EXPECT_TRUE(h.sys.IsStreaming());
  EXPECT_TRUE(h.sys.IsDacInitialized());
  EXPECT_TRUE(h.adc.IsRunning());
  EXPECT_TRUE(h.board.comparators_armed);
  EXPECT_TRUE(h.board.dac_xsmt);
  EXPECT_EQ(h.board.led_brightness, pwr::kLedStreaming);
  EXPECT_EQ(h.board.TotalViolations(), 0U);

  // Return to idle (Alt 0), suspend, and verify resume returns to kSystemReady
  // + kLedReady.
  h.board.on_usb_poll_task = [&h]() {
    EXPECT_TRUE(usb::HandleSetInterface(usb::kItfAudioStreaming,
                                        usb::kAltZeroBandwidth));
    h.board.on_usb_poll_task = nullptr;
  };
  h.sys.RunSuperloopIteration();
  ASSERT_EQ(h.sys.GetPowerState(), PowerState::kSystemReady);
  ASSERT_FALSE(h.sys.IsStreaming());
  EXPECT_EQ(h.board.led_brightness, pwr::kLedReady);

  h.board.on_usb_poll_task = [&h]() {
    usb::HandleSuspend();
    h.board.on_usb_poll_task = nullptr;
  };
  h.sys.RunSuperloopIteration();
  EXPECT_EQ(h.sys.GetPowerState(), PowerState::kBoot);
  EXPECT_EQ(h.board.led_brightness, pwr::kLedSuspend);

  h.board.on_usb_poll_task = [&h]() {
    usb::HandleResume();
    h.board.on_usb_poll_task = nullptr;
  };
  h.sys.RunSuperloopIteration();
  h.timer.AdvanceMs(bsp::kRailPwrSvSettleMs);
  h.sys.RunSuperloopIteration();
  h.timer.AdvanceMs(bsp::kRailEnSettleMs);
  h.sys.RunSuperloopIteration();
  EXPECT_EQ(h.sys.GetPowerState(), PowerState::kSystemReady);
  EXPECT_FALSE(h.sys.IsStreaming());
  EXPECT_TRUE(h.sys.IsDacInitialized());
  EXPECT_TRUE(h.adc.IsRunning());
  EXPECT_EQ(h.board.led_brightness, pwr::kLedReady);
  EXPECT_EQ(h.board.TotalViolations(), 0U);

  // Suspend during a latched fault never clears the fault and blinks fault LED.
  h.sys.OnCompFaultIsr();
  h.timer.AdvanceMs(pwr::kLedBlinkPeriodMs);
  h.sys.RunSuperloopIteration();
  EXPECT_EQ(h.sys.GetPowerState(), PowerState::kRailFault);
  usb::HandleSuspend();
  h.sys.RunSuperloopIteration();
  EXPECT_EQ(h.sys.GetPowerState(), PowerState::kRailFault);
  EXPECT_EQ(h.board.led_brightness,
            pwr::ComputeStatusLedBrightness(PowerState::kRailFault, false,
                                            false, h.timer.GetTickMs()));
}

TEST_F(SystemIntegrationTest, LiveSampleRateSwitchReconfiguresSaiCleanly) {
  Harness h{};
  h.BootToSystemReady();
  h.StartActiveStream24BitPacked();
  ASSERT_EQ(h.sai.last_config.sample_rate_hz, kAudioSampleRate96k);

  h.board.on_usb_poll_task = [&h]() {
    EXPECT_TRUE(usb::HandleSetSampleRate(kAudioSampleRate48k));
    h.board.on_usb_poll_task = nullptr;
  };
  h.sys.RunSuperloopIteration();
  EXPECT_TRUE(h.sys.IsStreaming());
  EXPECT_EQ(h.sai.last_config.sample_rate_hz, kAudioSampleRate48k);
  EXPECT_EQ(h.board.TotalViolations(), 0U);
}

TEST_F(SystemIntegrationTest,
       RecurringDmaErrorsWithHeartbeatsStillHitRecoveryCap) {
  Harness h{};
  h.BootToSystemReady();
  h.StartActiveStream24BitPacked();
  ASSERT_TRUE(h.sys.IsStreaming());

  const uint32_t max_retries =
      AudioStreamController<test::MockPlatformTraits>::kMaxRecoveryAttempts;
  for (uint32_t i = 0U; i < max_retries; ++i) {
    h.sys.OnSaiDmaErrorIsr(pal::DmaErrorFlags::kTransferError);
    h.sys.RunSuperloopIteration();
    ASSERT_TRUE(h.sys.IsStreaming());

    // Advance < 500 ms and fire DMA half-transfer heartbeat; recovery counter
    // must NOT reset without a 500 ms error-free quiet period.
    h.timer.AdvanceMs(10U);
    h.sys.OnSaiDmaHalfTransferIsr();
    h.sys.RunSuperloopIteration();
  }

  const uint32_t feeds_at_cap = h.watchdog.feed_count;
  h.sys.OnSaiDmaErrorIsr(pal::DmaErrorFlags::kTransferError);
  h.sys.RunSuperloopIteration();

  EXPECT_FALSE(h.sys.IsStreaming());
  EXPECT_FALSE(h.board.dma_running);
  EXPECT_FALSE(h.board.dac_xsmt);
  EXPECT_EQ(h.watchdog.feed_count, feeds_at_cap);
  EXPECT_FALSE(h.sys.GetAudioController().CheckDmaHealth(h.timer.GetTickMs()));
}

TEST_F(SystemIntegrationTest,
       UsbBusResetUnmountedStopsActiveStreamImmediately) {
  Harness h{};
  h.BootToSystemReady();
  h.StartActiveStream24BitPacked();
  ASSERT_TRUE(h.sys.IsStreaming());
  ASSERT_TRUE(h.board.dac_xsmt);
  ASSERT_EQ(usb::GetCurrentAltSetting(), usb::kAlt24BitPacked);

  h.usb_device.mounted = false;
  h.sys.RunSuperloopIteration();

  EXPECT_FALSE(h.sys.IsStreaming());
  EXPECT_FALSE(h.board.dac_xsmt);
  EXPECT_FALSE(h.board.dma_running);
  EXPECT_FALSE(h.board.sai_enabled);
  EXPECT_EQ(usb::GetCurrentAltSetting(), usb::kAltZeroBandwidth);
  EXPECT_EQ(h.sys.GetPowerState(), PowerState::kSystemReady);
  EXPECT_EQ(h.board.TotalViolations(), 0U);
}

TEST_F(SystemIntegrationTest, FailedAdcStartDoesNotMuteVolumeController) {
  Harness h{};
  h.adc.inject_start_error = pal::AdcError::kCalibrationFailed;
  h.BootToSystemReady();
  ASSERT_EQ(h.sys.GetPowerState(), PowerState::kSystemReady);
  ASSERT_TRUE(h.sys.IsDacInitialized());

  h.timer.AdvanceMs(20U);
  h.sys.RunSuperloopIteration();

  EXPECT_FALSE(h.adc.IsRunning());
  EXPECT_EQ(h.sys.GetDac().GetLastVolumeRegister(),
            drv::DbToPcm5122Register(drv::kInitialVolumeDb));
  EXPECT_NE(h.sys.GetDac().GetLastVolumeRegister(), drv::kVolumeMuteReg);
}

TEST_F(SystemIntegrationTest,
       DeferredStartDuringRailStartupStillAllowsWfeSleep) {
  Harness h{};
  h.sys.Initialize(0x22222222U);
  ASSERT_EQ(h.sys.GetPowerState(), PowerState::kRailsStabilizing);

  h.board.on_usb_poll_task = [&h]() {
    EXPECT_TRUE(
        usb::HandleSetInterface(usb::kItfAudioStreaming, usb::kAlt24BitPacked));
    h.board.on_usb_poll_task = nullptr;
  };
  h.sys.RunSuperloopIteration();

  EXPECT_FALSE(h.sys.IsStreaming());
  EXPECT_TRUE(h.sys.CanEnterSleep());
}

TEST_F(SystemIntegrationTest, SaiErrorIsrTriggersBoundedRecovery) {
  Harness h{};
  h.BootToSystemReady();
  h.StartActiveStream24BitPacked();
  ASSERT_TRUE(h.sys.IsStreaming());

  h.sys.OnSaiErrorIsr();
  EXPECT_EQ(h.sys.GetAudioController().GetSaiErrorCount(), 1U);
  EXPECT_TRUE(h.sys.GetAudioController().NeedsRecovery());

  h.sys.RunSuperloopIteration();
  EXPECT_FALSE(h.sys.GetAudioController().NeedsRecovery());
  EXPECT_TRUE(h.sys.IsStreaming());
  EXPECT_EQ(h.sys.GetAudioController().GetSaiErrorCount(), 1U);
  EXPECT_TRUE(h.board.dma_running);
  EXPECT_TRUE(h.board.sai_enabled);
  EXPECT_TRUE(h.board.dac_xsmt);
  EXPECT_EQ(h.board.TotalViolations(), 0U);
}

TEST_F(SystemIntegrationTest,
       WatchdogStartFailureRetriesOnNextSuperloopIteration) {
  Harness h{};
  h.watchdog.fail_next_start = true;
  h.sys.Initialize(0x13579BDFU);
  EXPECT_FALSE(h.watchdog.IsStarted());

  h.sys.RunSuperloopIteration();
  EXPECT_TRUE(h.watchdog.IsStarted());
  EXPECT_EQ(h.watchdog.last_timeout_ms,
            SystemManager<test::MockPlatformTraits>::kWatchdogTimeoutMs);
}

TEST_F(SystemIntegrationTest,
       UsbMountAfterSuspendAndExplicitStopAndUnmountedAltReset) {
  Harness h{};
  h.BootToSystemReady();

  // Explicit stream start then explicit USB stop (Alt 0).
  h.StartActiveStream24BitPacked();
  ASSERT_TRUE(h.sys.IsStreaming());
  h.board.on_usb_poll_task = [&h]() {
    EXPECT_TRUE(usb::HandleSetInterface(usb::kItfAudioStreaming,
                                        usb::kAltZeroBandwidth));
    h.board.on_usb_poll_task = nullptr;
  };
  h.sys.RunSuperloopIteration();
  EXPECT_FALSE(h.sys.IsStreaming());
  EXPECT_FALSE(h.board.dac_xsmt);

  // Suspend while actively streaming stops stream and enters kBoot standby.
  h.StartActiveStream24BitPacked();
  ASSERT_TRUE(h.sys.IsStreaming());
  h.board.on_usb_poll_task = [&h]() {
    usb::HandleSuspend();
    h.board.on_usb_poll_task = nullptr;
  };
  h.sys.RunSuperloopIteration();
  EXPECT_FALSE(h.sys.IsStreaming());
  EXPECT_EQ(h.sys.GetPowerState(), PowerState::kBoot);

  // HandleMount after suspend sets pending_.resume and re-sequences rails.
  h.board.on_usb_poll_task = [&h]() {
    usb::HandleMount();
    h.board.on_usb_poll_task = nullptr;
  };
  h.sys.RunSuperloopIteration();
  h.timer.AdvanceMs(bsp::kRailPwrSvSettleMs);
  h.sys.RunSuperloopIteration();
  h.timer.AdvanceMs(bsp::kRailEnSettleMs);
  h.sys.RunSuperloopIteration();
  EXPECT_EQ(h.sys.GetPowerState(), PowerState::kSystemReady);

  // Non-zero USB alt setting with !IsMounted() triggers unmount reset even when
  // streaming is not yet active.
  h.board.on_usb_poll_task = [&h]() {
    EXPECT_TRUE(
        usb::HandleSetInterface(usb::kItfAudioStreaming, usb::kAlt16Bit));
    h.board.on_usb_poll_task = nullptr;
  };
  h.usb_device.mounted = false;
  h.sys.RunSuperloopIteration();
  EXPECT_FALSE(h.sys.IsStreaming());
  EXPECT_EQ(usb::GetCurrentAltSetting(), usb::kAltZeroBandwidth);
  EXPECT_EQ(h.board.TotalViolations(), 0U);
}

TEST_F(SystemIntegrationTest,
       PendingStartWhileUnreadyDoesNotPreventSleepAfterFault) {
  Harness h{};
  h.sys.Initialize(0x2468ACE0U);
  // Queue a start while rails are stabilizing, then fault;
  // ServicePendingUsbEvents clears pending_.start cleanly.
  h.board.on_usb_poll_task = [&h]() {
    EXPECT_TRUE(
        usb::HandleSetInterface(usb::kItfAudioStreaming, usb::kAlt24BitPacked));
    h.board.on_usb_poll_task = nullptr;
  };
  h.sys.RunSuperloopIteration();
  h.sys.OnCompFaultIsr();
  h.sys.RunSuperloopIteration();
  EXPECT_FALSE(h.sys.IsStreaming());
  EXPECT_TRUE(h.sys.CanEnterSleep());
}

} // namespace
} // namespace clak2::app
