#include "clak2/svc/telemetry.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>

#include <gtest/gtest.h>

#include "clak2/common.hpp"
#include "clak2/pal/uart.hpp"
#include "mocks/virtual_hardware.hpp"

namespace clak2::svc {
namespace {

class MockUartTx {
public:
  [[nodiscard]] size_t TryEnqueue(std::span<const uint8_t> data) noexcept {
    if (force_busy || reject_enqueue) {
      return 0U;
    }
    if (data.empty()) {
      return 0U;
    }
    pending_.insert(pending_.end(), data.begin(), data.end());
    return data.size();
  }

  void PumpTx() noexcept {
    ++pump_calls;
    if (force_busy || pending_.empty()) {
      return;
    }
    const size_t n = std::min(pending_.size(), max_drain_per_pump);
    for (size_t i = 0U; i < n; ++i) {
      output.push_back(static_cast<char>(pending_[i]));
    }
    pending_.erase(pending_.begin(),
                   pending_.begin() + static_cast<std::ptrdiff_t>(n));
  }

  [[nodiscard]] bool IsTxBusy() const noexcept {
    return force_busy || !pending_.empty();
  }

  std::string output{};
  std::vector<uint8_t> pending_{};
  size_t max_drain_per_pump{512U};
  uint32_t pump_calls{0U};
  bool force_busy{false};
  bool reject_enqueue{false};
};

static_assert(pal::UartTxDriver<MockUartTx>);

TEST(TelemetryTest, FormatTelemetryJsonLineProducesExactNdjson) {
  const TelemetrySnapshot snap{
      .tick_ms = 1234U,
      .power_state = PowerState::kStreamingPlaying,
      .rails_good = true,
      .dac_init = true,
      .dac_retries = 0U,
      .usb_mounted = true,
      .streaming = true,
      .vol_reg = 0x42U,
      .adc_raw = 32768U,
      .dma_hb = 500U,
      .dma_err = 0U,
      .sai_err = 1U,
      .underruns = 2U,
      .fifo_frames = 144U,
      .dma_isr_max_cycles = 4200U,
      .dma_cpu_max_cycles = 3100U,
      .usb_isr_max_cycles = 1100U,
      .stack_used_bytes = 2048U,
      .stack_total_bytes = 8192U,
      .fault_kind = 0U,
      .fault_resets = 0U,
  };

  std::array<char, 256U> buf{};
  const size_t len = FormatTelemetryJsonLine(snap, std::span<char>{buf});
  ASSERT_GT(len, 0U);
  const std::string_view line(buf.data(), len);
  EXPECT_EQ(
      line,
      "{\"ms\":1234,\"pwr\":3,\"rails\":1,\"dac\":1,\"dac_err\":0,\"usb\":1,"
      "\"stream\":1,\"vol\":66,\"adc\":32768,\"hb\":500,\"dma_err\":0,"
      "\"sai_err\":1,\"urun\":2,\"fifo\":144,\"isr_cyc\":4200,"
      "\"dma_cyc\":3100,\"usb_cyc\":1100,"
      "\"stk_used\":2048,\"stk_tot\":8192,\"flt\":0,\"flt_cnt\":0}\n");
}

TEST(TelemetryTest, FormatTelemetryJsonLineHandlesMaxUintAndSmallBuffer) {
  constexpr uint32_t kMax = std::numeric_limits<uint32_t>::max();
  const TelemetrySnapshot snap{
      .tick_ms = kMax,
      .power_state = PowerState::kThermalFault,
      .rails_good = false,
      .dac_init = false,
      .dac_retries = kMax,
      .usb_mounted = false,
      .streaming = false,
      .vol_reg = 0xFFU,
      .adc_raw = 0xFFFFU,
      .dma_hb = kMax,
      .dma_err = kMax,
      .sai_err = kMax,
      .underruns = kMax,
      .fifo_frames = kMax,
      .dma_isr_max_cycles = kMax,
      .dma_cpu_max_cycles = kMax,
      .usb_isr_max_cycles = kMax,
      .stack_used_bytes = kMax,
      .stack_total_bytes = kMax,
      .fault_kind = kMax,
      .fault_resets = kMax,
  };

  std::array<char,
             TelemetryReporter<MockUartTx, test::MockTimer>::kLineBufferBytes>
      full_buf{};
  const size_t full_len =
      FormatTelemetryJsonLine(snap, std::span<char>{full_buf});
  EXPECT_GT(full_len, 0U);
  EXPECT_LT(full_len, full_buf.size());
  EXPECT_EQ(full_buf[full_len - 1U], '\n');

  std::array<char, 64U> tiny_buf{};
  EXPECT_EQ(FormatTelemetryJsonLine(snap, std::span<char>{tiny_buf}), 0U);

  // Sweep every truncation boundary from 0 to full_len - 1 to cover both
  // AppendLiteral and AppendUint overflow guards.
  for (size_t cap = 0U; cap < full_len; ++cap) {
    EXPECT_EQ(
        FormatTelemetryJsonLine(snap, std::span<char>{full_buf.data(), cap}),
        0U);
  }
}

TEST(TelemetryTest, ReporterHandlesUndersizedBufferAndRejectedEnqueue) {
  test::VirtualBoardState board{};
  test::MockTimer timer{board};
  MockUartTx uart{};
  TelemetrySnapshot snap{};
  snap.power_state = PowerState::kSystemReady;

  // Undersized line buffer causes FormatTelemetryJsonLine to return 0.
  std::array<char, 16U> small_buf{};
  TelemetryReporter<MockUartTx, test::MockTimer> small_reporter{
      uart, timer, std::span<char>{small_buf}, 200U};
  small_reporter.Poll(snap);
  EXPECT_EQ(small_reporter.GetEmittedFrames(), 0U);
  EXPECT_EQ(small_reporter.GetSkippedBusyCount(), 0U);

  // Rejected enqueue increments skipped_busy_ without advancing emitted_frames.
  std::array<char,
             TelemetryReporter<MockUartTx, test::MockTimer>::kLineBufferBytes>
      line_buf{};
  TelemetryReporter<MockUartTx, test::MockTimer> reporter{
      uart, timer, std::span<char>{line_buf}, 200U};
  uart.reject_enqueue = true;
  reporter.Poll(snap);
  EXPECT_EQ(reporter.GetEmittedFrames(), 0U);
  EXPECT_EQ(reporter.GetSkippedBusyCount(), 1U);
}

TEST(TelemetryTest, ReporterPacesPeriodicallyAndEmitsOnStateChange) {
  test::VirtualBoardState board{};
  test::MockTimer timer{board};
  MockUartTx uart{};
  std::array<char,
             TelemetryReporter<MockUartTx, test::MockTimer>::kLineBufferBytes>
      line_buf{};
  TelemetryReporter<MockUartTx, test::MockTimer> reporter{
      uart, timer, std::span<char>{line_buf}, 200U};

  TelemetrySnapshot snap{};
  snap.tick_ms = 0U;
  snap.power_state = PowerState::kRailsStabilizing;

  // Initial poll emits immediately.
  reporter.Poll(snap);
  EXPECT_EQ(reporter.GetEmittedFrames(), 1U);
  EXPECT_EQ(reporter.GetSkippedBusyCount(), 0U);

  // Within period and same state: suppressed.
  timer.AdvanceMs(199U);
  snap.tick_ms = 199U;
  reporter.Poll(snap);
  EXPECT_EQ(reporter.GetEmittedFrames(), 1U);

  // PowerState change emits immediately even before period elapses.
  snap.power_state = PowerState::kSystemReady;
  reporter.Poll(snap);
  EXPECT_EQ(reporter.GetEmittedFrames(), 2U);

  // Full period elapses after state-change emission.
  timer.AdvanceMs(200U);
  snap.tick_ms = 399U;
  reporter.Poll(snap);
  EXPECT_EQ(reporter.GetEmittedFrames(), 3U);
}

TEST(TelemetryTest, ReporterAppliesNonBlockingBackpressureWhenBusy) {
  test::VirtualBoardState board{};
  test::MockTimer timer{board};
  MockUartTx uart{};
  std::array<char,
             TelemetryReporter<MockUartTx, test::MockTimer>::kLineBufferBytes>
      line_buf{};
  TelemetryReporter<MockUartTx, test::MockTimer> reporter{
      uart, timer, std::span<char>{line_buf}, 200U};

  TelemetrySnapshot snap{};
  snap.power_state = PowerState::kSystemReady;

  uart.force_busy = true;
  reporter.Poll(snap);
  EXPECT_EQ(reporter.GetEmittedFrames(), 0U);
  EXPECT_EQ(reporter.GetSkippedBusyCount(), 1U);
  EXPECT_TRUE(uart.output.empty());

  // Release busy: next poll emits cleanly without partial JSON.
  uart.force_busy = false;
  uart.max_drain_per_pump = 32U;
  reporter.Poll(snap);
  EXPECT_EQ(reporter.GetEmittedFrames(), 1U);
  EXPECT_TRUE(uart.IsTxBusy());

  // Busy during subsequent state change increments skipped_busy.
  snap.power_state = PowerState::kStreamingPlaying;
  reporter.Poll(snap);
  EXPECT_EQ(reporter.GetSkippedBusyCount(), 2U);

  // Pump until drained, then verify complete single NDJSON line.
  for (int i = 0; i < 10; ++i) {
    uart.PumpTx();
  }
  EXPECT_FALSE(uart.IsTxBusy());
  EXPECT_EQ(uart.output.front(), '{');
  EXPECT_EQ(uart.output.back(), '\n');
}

} // namespace
} // namespace clak2::svc
