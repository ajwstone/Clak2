#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>

#include "clak2/common.hpp"
#include "clak2/pal/timer.hpp"
#include "clak2/pal/uart.hpp"
#include "clak2/platform.hpp"

/// @file telemetry.hpp
/// @brief Zero-heap NDJSON telemetry formatter and non-blocking superloop
/// reporter [REQ-PERIPH-04].

namespace clak2::svc {

/// @brief Point-in-time snapshot serialized to one LPUART1 NDJSON line.
struct TelemetrySnapshot {
  uint32_t tick_ms{0U};
  PowerState power_state{PowerState::kBoot};
  bool rails_good{false};
  bool dac_init{false};
  uint32_t dac_retries{0U};
  bool usb_mounted{false};
  bool streaming{false};
  uint8_t vol_reg{0xFFU};
  uint16_t adc_raw{0U};
  uint32_t dma_hb{0U};
  uint32_t dma_err{0U};
  uint32_t sai_err{0U};
  uint32_t underruns{0U};
  uint32_t fifo_frames{0U};
  uint32_t dma_isr_max_cycles{0U};
  uint32_t dma_cpu_max_cycles{0U};
  uint32_t usb_isr_max_cycles{0U};
  uint32_t stack_used_bytes{0U};
  uint32_t stack_total_bytes{static_cast<uint32_t>(kMaxStackBytes)};
  uint32_t fault_kind{0U};
  uint32_t fault_resets{0U};
};

namespace detail {

class JsonCursor {
public:
  explicit constexpr JsonCursor(std::span<char> out) noexcept : out_(out) {}

  [[nodiscard]] bool AppendLiteral(std::string_view text) noexcept {
    if (text.size() > (out_.size() - pos_)) {
      ok_ = false;
      return false;
    }
    std::ranges::copy(text, out_.data() + pos_);
    pos_ += text.size();
    return true;
  }

  [[nodiscard]] CLAK2_AXI_COLD bool AppendUint(uint32_t value) noexcept {
    std::array<char, 10U> digits{};
    size_t count = 0U;
    do {
      digits[count] = static_cast<char>('0' + (value % 10U));
      value /= 10U;
      ++count;
    } while (value != 0U);
    if (count > (out_.size() - pos_)) {
      ok_ = false;
      return false;
    }
    for (size_t i = count; i > 0U; --i) {
      out_[pos_] = digits[i - 1U];
      ++pos_;
    }
    return true;
  }

  [[nodiscard]] bool AppendBool(bool value) noexcept {
    return AppendLiteral(value ? "1" : "0");
  }

  [[nodiscard]] size_t Finalize() const noexcept { return ok_ ? pos_ : 0U; }

private:
  std::span<char> out_;
  size_t pos_{0U};
  bool ok_{true};
};

} // namespace detail

/// @brief Formats a TelemetrySnapshot as a single newline-delimited JSON line.
/// @return Number of bytes written (including trailing '\n'), or 0 if `out` is
/// too small.
[[nodiscard]] inline size_t
FormatTelemetryJsonLine(const TelemetrySnapshot &snap,
                        std::span<char> out) noexcept {
  detail::JsonCursor cur(out);
  if (!cur.AppendLiteral("{\"ms\":") || !cur.AppendUint(snap.tick_ms) ||
      !cur.AppendLiteral(",\"pwr\":") ||
      !cur.AppendUint(
          static_cast<uint32_t>(std::to_underlying(snap.power_state))) ||
      !cur.AppendLiteral(",\"rails\":") || !cur.AppendBool(snap.rails_good) ||
      !cur.AppendLiteral(",\"dac\":") || !cur.AppendBool(snap.dac_init) ||
      !cur.AppendLiteral(",\"dac_err\":") ||
      !cur.AppendUint(snap.dac_retries) || !cur.AppendLiteral(",\"usb\":") ||
      !cur.AppendBool(snap.usb_mounted) || !cur.AppendLiteral(",\"stream\":") ||
      !cur.AppendBool(snap.streaming) || !cur.AppendLiteral(",\"vol\":") ||
      !cur.AppendUint(static_cast<uint32_t>(snap.vol_reg)) ||
      !cur.AppendLiteral(",\"adc\":") ||
      !cur.AppendUint(static_cast<uint32_t>(snap.adc_raw)) ||
      !cur.AppendLiteral(",\"hb\":") || !cur.AppendUint(snap.dma_hb) ||
      !cur.AppendLiteral(",\"dma_err\":") || !cur.AppendUint(snap.dma_err) ||
      !cur.AppendLiteral(",\"sai_err\":") || !cur.AppendUint(snap.sai_err) ||
      !cur.AppendLiteral(",\"urun\":") || !cur.AppendUint(snap.underruns) ||
      !cur.AppendLiteral(",\"fifo\":") || !cur.AppendUint(snap.fifo_frames) ||
      !cur.AppendLiteral(",\"isr_cyc\":") ||
      !cur.AppendUint(snap.dma_isr_max_cycles) ||
      !cur.AppendLiteral(",\"dma_cyc\":") ||
      !cur.AppendUint(snap.dma_cpu_max_cycles) ||
      !cur.AppendLiteral(",\"usb_cyc\":") ||
      !cur.AppendUint(snap.usb_isr_max_cycles) ||
      !cur.AppendLiteral(",\"stk_used\":") ||
      !cur.AppendUint(snap.stack_used_bytes) ||
      !cur.AppendLiteral(",\"stk_tot\":") ||
      !cur.AppendUint(snap.stack_total_bytes) ||
      !cur.AppendLiteral(",\"flt\":") || !cur.AppendUint(snap.fault_kind) ||
      !cur.AppendLiteral(",\"flt_cnt\":") ||
      !cur.AppendUint(snap.fault_resets) || !cur.AppendLiteral("}\n")) {
    return 0U;
  }
  return cur.Finalize();
}

/// @brief Non-blocking superloop telemetry reporter emitting NDJSON lines
/// periodically and immediately upon PowerState transitions.
template <pal::UartTxDriver TUart, pal::SystemTimer TTimer>
class TelemetryReporter {
public:
  static constexpr uint32_t kDefaultPeriodMs = 200U;
  static constexpr size_t kLineBufferBytes = 384U;

  explicit constexpr TelemetryReporter(
      TUart &uart, TTimer &timer, std::span<char> line_buf,
      uint32_t period_ms = kDefaultPeriodMs) noexcept
      : uart_(uart), timer_(timer), line_buf_(line_buf), period_ms_(period_ms) {
  }

  TelemetryReporter(const TelemetryReporter &) = delete;
  TelemetryReporter &operator=(const TelemetryReporter &) = delete;
  TelemetryReporter(TelemetryReporter &&) = delete;
  TelemetryReporter &operator=(TelemetryReporter &&) = delete;

  /// @brief Pumps any pending TX bytes and emits a new NDJSON snapshot if due.
  void Poll(const TelemetrySnapshot &snap) noexcept {
    uart_.PumpTx();

    const uint32_t now_ms = timer_.GetTickMs();
    const bool state_changed =
        has_emitted_ && (snap.power_state != last_power_state_);
    const bool period_elapsed =
        has_emitted_ && pal::HasElapsedMs(now_ms, last_emit_ms_, period_ms_);
    if (has_emitted_ && !state_changed && !period_elapsed) {
      return;
    }

    if (uart_.IsTxBusy()) {
      ++skipped_busy_;
      return;
    }

    const size_t len = FormatTelemetryJsonLine(snap, line_buf_);
    if (len == 0U) {
      return;
    }

    const auto bytes = as_u8_span(std::span<const char>{line_buf_.data(), len});
    if (uart_.TryEnqueue(bytes) == len) {
      has_emitted_ = true;
      last_emit_ms_ = now_ms;
      last_power_state_ = snap.power_state;
      ++emitted_frames_;
      uart_.PumpTx();
    } else {
      ++skipped_busy_;
    }
  }

  [[nodiscard]] uint32_t GetEmittedFrames() const noexcept {
    return emitted_frames_;
  }

  [[nodiscard]] uint32_t GetSkippedBusyCount() const noexcept {
    return skipped_busy_;
  }

private:
  TUart &uart_;
  TTimer &timer_;
  std::span<char> line_buf_;
  uint32_t period_ms_;
  bool has_emitted_{false};
  uint32_t last_emit_ms_{0U};
  PowerState last_power_state_{PowerState::kBoot};
  uint32_t emitted_frames_{0U};
  uint32_t skipped_busy_{0U};
};

} // namespace clak2::svc
