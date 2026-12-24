#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "clak2/bsp/board_config.hpp"
#include "clak2/common.hpp"
#include "clak2/target/stm32h7/adc.hpp"
#include "clak2/target/stm32h7/diagnostics.hpp"
#include "clak2/target/stm32h7/fault_diag.hpp"
#include "clak2/target/stm32h7/power.hpp"
#include "clak2/target/stm32h7/sai.hpp"
#include "clak2/target/stm32h7/watchdog.hpp"

namespace clak2::target::stm32h7 {
namespace {

TEST(TargetConstantsTest, FaultDiagnosticsMatchesReservedNoinitSlot) {
  EXPECT_EQ(sizeof(FaultDiagnostics), 64U);
  EXPECT_EQ(alignof(FaultDiagnostics), 4U);
  EXPECT_EQ(kFaultDiagMagic, 0x434C4B32U);
  EXPECT_EQ(static_cast<uint32_t>(FaultKind::kUnexpectedIrq), 6U);
  EXPECT_EQ(offsetof(FaultDiagnostics, icsr), 48U);
}

TEST(TargetConstantsTest, ComputeDtsThresholdSamplesMatchesInverseMfreq) {
  constexpr uint32_t kPclk4Hz = bsp::kApbFrequencyHz;
  constexpr uint32_t kSmpCycles = 1U;
  constexpr int32_t kT0Deg = 30;
  constexpr int32_t kT0FreqHz = 600'000;
  constexpr int32_t kRampCoeff = 1'600;

  const uint32_t hot_85c =
      ComputeDtsThresholdSamples(bsp::kDtsOverTempCelsius, kPclk4Hz, kSmpCycles,
                                 kT0Deg, kT0FreqHz, kRampCoeff);
  const uint32_t cold_n10c =
      ComputeDtsThresholdSamples(bsp::kDtsUnderTempCelsius, kPclk4Hz,
                                 kSmpCycles, kT0Deg, kT0FreqHz, kRampCoeff);

  EXPECT_GT(hot_85c, 0U);
  EXPECT_GT(cold_n10c, 0U);
  // Higher temperature raises oscillator frequency -> fewer MFREQ samples ->
  // LITTHD (85 C) MUST be strictly less than HITTHD (-10 C).
  EXPECT_LT(hot_85c, cold_n10c);

  constexpr uint32_t kSmpCycles15 = 15U;
  const uint32_t hot_85c_15 =
      ComputeDtsThresholdSamples(bsp::kDtsOverTempCelsius, kPclk4Hz,
                                 kSmpCycles15, kT0Deg, kT0FreqHz, kRampCoeff);
  const uint32_t cold_n10c_15 =
      ComputeDtsThresholdSamples(bsp::kDtsUnderTempCelsius, kPclk4Hz,
                                 kSmpCycles15, kT0Deg, kT0FreqHz, kRampCoeff);
  EXPECT_GT(hot_85c_15, 0U);
  EXPECT_LT(hot_85c_15, cold_n10c_15);
  EXPECT_LT(cold_n10c_15, 0xFFFFU);

  // Division-by-zero and non-positive frequency guards.
  EXPECT_EQ(ComputeDtsThresholdSamples(85, 0U, 1U, 30, 600'000, 1'600), 0U);
  EXPECT_EQ(ComputeDtsThresholdSamples(85, kPclk4Hz, 0U, 30, 600'000, 1'600),
            0U);
  EXPECT_EQ(ComputeDtsThresholdSamples(85, kPclk4Hz, 1U, 30, 600'000, 0), 0U);
  EXPECT_EQ(ComputeDtsThresholdSamples(-500, kPclk4Hz, 1U, 30, 100'000, 1'600),
            0U);

  // Saturation clamp at 16-bit register maximum.
  EXPECT_EQ(ComputeDtsThresholdSamples(30, kPclk4Hz, 1U, 30, 500, 1'600),
            0xFFFFU);
}

TEST(TargetConstantsTest, ComputeIwdgReloadClampsSafely) {
  EXPECT_EQ(ComputeIwdgReload(0U), 1U);
  EXPECT_EQ(ComputeIwdgReload(1U), 1U);
  EXPECT_EQ(ComputeIwdgReload(500U), 500U);
  EXPECT_EQ(ComputeIwdgReload(4'095U), kIwdgMaxReload);
  EXPECT_EQ(ComputeIwdgReload(100'000U), kIwdgMaxReload);
  EXPECT_EQ(ComputeIwdgReload(UINT32_MAX), kIwdgMaxReload);
}

TEST(TargetConstantsTest, SaiAndTim6DividersAreExact) {
  EXPECT_EQ(bsp::kSaiKernelClockHz / (kAudioSampleRate48k * 256U),
            Stm32H7Sai2Tx::kSaiMckDiv48k);
  EXPECT_EQ(bsp::kSaiKernelClockHz / (kAudioSampleRate96k * 256U),
            Stm32H7Sai2Tx::kSaiMckDiv96k);
  EXPECT_EQ((2U * bsp::kApbFrequencyHz) / ((12287U + 1U) * (99U + 1U)),
            bsp::kTim6TriggerHz);
  EXPECT_EQ(bsp::kAdcClockHz, 6'000'000U);
  EXPECT_EQ(kSaiDmaBufferBytes, 1536U);
  EXPECT_EQ(kSaiDmaBufferBytes % 32U, 0U);
}

TEST(TargetConstantsTest, StackWatermarkAndLpuartBrrAreValid) {
  std::array<uint32_t, 8U> stack{};
  EXPECT_EQ(ComputeStackWatermarkBytes(std::span<const uint32_t>{}), 0U);

  stack.fill(kStackCanaryWord);
  EXPECT_EQ(ComputeStackWatermarkBytes(stack), 0U);

  stack[5] = 0x12345678U;
  EXPECT_EQ(ComputeStackWatermarkBytes(stack), 12U);

  stack[0] = 0x00000001U;
  EXPECT_EQ(ComputeStackWatermarkBytes(stack), 32U);

  constexpr uint64_t kBrr =
      (256ULL * bsp::kLpuart1KernelClockHz) / bsp::kLpuart1BaudRate;
  EXPECT_GE(kBrr, 0x300ULL);
  EXPECT_LE(kBrr, 0xFFFFFULL);
}

TEST(TargetConstantsTest, ComputeIsolatedIsrCyclesHandlesPreemptionAndWrap) {
  // Zero preemption returns full wall-clock duration.
  EXPECT_EQ(ComputeIsolatedIsrCycles(1000U, 5500U, 200U, 200U), 4500U);

  // Partial preemption subtracts higher-priority cycles.
  EXPECT_EQ(ComputeIsolatedIsrCycles(1000U, 17000U, 500U, 13500U), 3000U);

  // uint32_t wrap-around on both CYCCNT and preemption counter.
  EXPECT_EQ(ComputeIsolatedIsrCycles(0xFFFFF000U, 0x00001000U, 0xFFFFFF00U,
                                     0x00000300U),
            0x1C00U);

  // Saturates to 0U if preemption >= wall-clock elapsed.
  EXPECT_EQ(ComputeIsolatedIsrCycles(100U, 500U, 0U, 400U), 0U);
  EXPECT_EQ(ComputeIsolatedIsrCycles(100U, 500U, 0U, 600U), 0U);
}

TEST(TargetConstantsTest, IsrCycleTrackerRecordsWallIsolatedAndUsbMax) {
  IsrCycleTracker tracker{};
  EXPECT_EQ(tracker.GetDmaWallMaxCycles(), 0U);
  EXPECT_EQ(tracker.GetDmaCpuMaxCycles(), 0U);
  EXPECT_EQ(tracker.GetUsbMaxCycles(), 0U);

  const auto snap0 = tracker.CaptureSnapshot();
  EXPECT_EQ(snap0.cyc, 0U);
  EXPECT_EQ(snap0.usb_total, 0U);

  // Zero-cycle USB ISR still advances usb_total by 1 cycle for readers.
  tracker.RecordUsbIsr(100U, 100U);
  EXPECT_EQ(tracker.GetUsbMaxCycles(), 0U);
  EXPECT_EQ(tracker.CaptureSnapshot().usb_total, 1U);

  // Non-zero USB ISR updates both usb_total and peak max (smaller ignored).
  tracker.RecordUsbIsr(200U, 700U);
  EXPECT_EQ(tracker.GetUsbMaxCycles(), 500U);
  EXPECT_EQ(tracker.CaptureSnapshot().usb_total, 501U);
  tracker.RecordUsbIsr(1000U, 1200U);
  EXPECT_EQ(tracker.GetUsbMaxCycles(), 500U);
  EXPECT_EQ(tracker.CaptureSnapshot().usb_total, 701U);

  // Clean DMA ISR (zero preemption) sets both wall and isolated CPU peaks.
  tracker.RecordDmaIsr({.cyc = 1000U, .usb_total = 701U},
                       {.cyc = 6000U, .usb_total = 701U});
  EXPECT_EQ(tracker.GetDmaWallMaxCycles(), 5000U);
  EXPECT_EQ(tracker.GetDmaCpuMaxCycles(), 5000U);

  // Preempted DMA ISR raises wall max without raising isolated CPU max.
  tracker.RecordDmaIsr({.cyc = 10000U, .usb_total = 701U},
                       {.cyc = 18000U, .usb_total = 4701U});
  EXPECT_EQ(tracker.GetDmaWallMaxCycles(), 8000U);
  EXPECT_EQ(tracker.GetDmaCpuMaxCycles(), 5000U);

  // Non-monotonic / over-subtracted preemption saturates CPU delta to 0U.
  tracker.RecordDmaIsr({.cyc = 20000U, .usb_total = 1000U},
                       {.cyc = 21000U, .usb_total = 3000U});
  EXPECT_EQ(tracker.GetDmaWallMaxCycles(), 8000U);
  EXPECT_EQ(tracker.GetDmaCpuMaxCycles(), 5000U);

  // Larger isolated CPU duration updates CPU peak while keeping higher wall.
  tracker.RecordDmaIsr({.cyc = 30000U, .usb_total = 3000U},
                       {.cyc = 36000U, .usb_total = 3500U});
  EXPECT_EQ(tracker.GetDmaWallMaxCycles(), 8000U);
  EXPECT_EQ(tracker.GetDmaCpuMaxCycles(), 5500U);
}

} // namespace
} // namespace clak2::target::stm32h7
