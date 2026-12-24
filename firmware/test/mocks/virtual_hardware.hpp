#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "clak2/app/platform_traits.hpp"
#include "clak2/bsp/board_config.hpp"
#include "clak2/common.hpp"
#include "clak2/drv/pcm5122.hpp"
#include "clak2/pal/adc.hpp"
#include "clak2/pal/dma.hpp"
#include "clak2/pal/nvic.hpp"
#include "clak2/pal/sai.hpp"
#include "clak2/pal/spi.hpp"
#include "clak2/pal/timer.hpp"
#include "clak2/pal/watchdog.hpp"
#include "clak2/pwr/power.hpp"
#include "clak2/usb/audio_source.hpp"

namespace clak2::test {

struct VirtualBoardState {
  // Time & power rails
  uint32_t now_ms{0U};
  bool rail_pwr_sv{true}; // PE3 = 1 means power-save (off)
  bool rail_en{false};    // PE2 = 0 means rails disabled
  bool dac_xsmt{false};   // PD9 = 0 means muted
  bool comparators_armed{false};
  bool rails_good{true};
  bool pwr_sv_low_seen{false};
  bool pwr_sv_settled_before_en{false};
  uint32_t pwr_sv_low_ms{0U};
  uint32_t rail_en_high_ms{0U};

  // Clocks & peripherals
  bool sai_clock_configured{false};
  bool sai_enabled{false};
  bool sai_dma_req_enabled{false};
  bool dma_running{false};
  bool in_usb_task{false};

  // Hardware constraint violation counters
  uint32_t spi_before_rails_settled_violations{0U};
  uint32_t spi_during_usb_task_violations{0U};
  uint32_t xsmt_unmute_before_rails_settled_violations{0U};
  uint32_t xsmt_unmute_before_sai_clock_violations{0U};
  uint32_t sai_disable_dma_before_sai_disable_violations{0U};
  uint32_t dma_stop_before_sai_disable_violations{0U};
  uint32_t rail_en_drop_with_armed_comparators_violations{0U};
  uint32_t xsmt_unmute_events{0U};
  uint32_t xsmt_mute_events{0U};
  uint32_t emergency_shutdown_calls{0U};
  uint32_t sai_error_clears{0U};
  uint32_t sai_error_irqs_disabled{0U};
  uint16_t led_brightness{0U};
  std::vector<std::string> call_log{};

  // Fault injection hooks
  std::function<void()> on_xsmt_high{};
  std::function<void()> on_rail_en_high{};
  std::function<void()> on_arm_comparators{};
  std::function<void()> on_usb_poll_task{};

  [[nodiscard]] bool IsRailsSettled() const noexcept {
    if (rail_pwr_sv || !rail_en || !pwr_sv_settled_before_en || !rails_good) {
      return false;
    }
    return pal::HasElapsedMs(now_ms, rail_en_high_ms, bsp::kRailEnSettleMs);
  }

  [[nodiscard]] uint32_t TotalViolations() const noexcept {
    return spi_before_rails_settled_violations +
           spi_during_usb_task_violations +
           xsmt_unmute_before_rails_settled_violations +
           xsmt_unmute_before_sai_clock_violations +
           sai_disable_dma_before_sai_disable_violations +
           dma_stop_before_sai_disable_violations +
           rail_en_drop_with_armed_comparators_violations;
  }

  void ForceRailsSettledForUnitTest() noexcept {
    now_ms = 500U;
    rail_pwr_sv = false;
    pwr_sv_low_seen = true;
    pwr_sv_low_ms = 0U;
    pwr_sv_settled_before_en = true;
    rail_en = true;
    rail_en_high_ms = 100U;
    rails_good = true;
  }
};

struct MockNvic {
  static inline uint32_t basepri{0U};
  static inline uint32_t priority0_mask_violations{0U};
  static inline uint32_t basepri_weakened_violations{0U};
  static inline uint32_t set_basepri_max_calls{0U};
  static inline std::array<uint8_t, 8> irq_priorities{};
  static inline std::array<bool, 8> irq_enabled{};

  static void Reset() noexcept {
    basepri = 0U;
    priority0_mask_violations = 0U;
    basepri_weakened_violations = 0U;
    set_basepri_max_calls = 0U;
    irq_priorities.fill(0xFFU);
    irq_enabled.fill(false);
  }

  static void SetPriority(pal::IrqId irq, uint8_t prio) noexcept {
    irq_priorities[static_cast<size_t>(irq)] = prio;
  }

  static void EnableIrq(pal::IrqId irq) noexcept {
    irq_enabled[static_cast<size_t>(irq)] = true;
  }

  static void DisableIrq(pal::IrqId irq) noexcept {
    irq_enabled[static_cast<size_t>(irq)] = false;
  }

  [[nodiscard]] static uint32_t GetBasepri() noexcept { return basepri; }

  static void SetBasepri(uint32_t val) noexcept { basepri = val; }

  static void SetBasepriMax(uint32_t val) noexcept {
    ++set_basepri_max_calls;
    if (val == 0U) {
      ++priority0_mask_violations;
      return;
    }
    if (basepri != 0U && val > basepri) {
      // Numerically higher BASEPRI is weaker (masks fewer IRQs).
      ++basepri_weakened_violations;
      return;
    }
    if (basepri == 0U || val < basepri) {
      basepri = val;
    }
  }
};

class MockTimer {
public:
  explicit MockTimer(VirtualBoardState &state) noexcept : state_(state) {}

  [[nodiscard]] uint32_t GetTickMs() const noexcept { return state_.now_ms; }

  void DelayMs(uint32_t ms) noexcept {
    state_.now_ms += ms;
    total_delay_ms += ms;
  }

  void AdvanceMs(uint32_t ms) noexcept { state_.now_ms += ms; }

  uint32_t total_delay_ms{0U};

private:
  VirtualBoardState &state_;
};

class MockSpiBus {
public:
  explicit MockSpiBus(VirtualBoardState &state) noexcept : state_(state) {
    regs_.fill(0U);
  }

  [[nodiscard]] std::expected<void, pal::SpiError>
  Transmit(std::span<const uint8_t> tx, uint32_t timeout_ms) noexcept {
    last_timeout_ms = timeout_ms;
    ++transmit_calls;
    if (!CheckBusContract()) {
      return std::unexpected(pal::SpiError::kNotReady);
    }
    if (inject_error.has_value()) {
      const pal::SpiError err = *inject_error;
      if (consume_injected_error) {
        inject_error.reset();
      }
      return std::unexpected(err);
    }
    if (tx.size() == 2U && (tx[0] & 0x01U) == 0U) {
      const uint8_t reg = static_cast<uint8_t>((tx[0] >> 1U) & 0x7FU);
      if (reg == 0x01U) {
        // PCM5122 software reset register pulse does not latch.
        regs_.fill(0U);
      } else {
        regs_[reg] = tx[1];
      }
      tx_history.emplace_back(reg, tx[1]);
    }
    return {};
  }

  [[nodiscard]] std::expected<void, pal::SpiError>
  TransmitReceive(std::span<const uint8_t> tx, std::span<uint8_t> rx,
                  uint32_t timeout_ms) noexcept {
    last_timeout_ms = timeout_ms;
    ++transmit_receive_calls;
    if (!CheckBusContract()) {
      return std::unexpected(pal::SpiError::kNotReady);
    }
    if (inject_error.has_value()) {
      const pal::SpiError err = *inject_error;
      if (consume_injected_error) {
        inject_error.reset();
      }
      return std::unexpected(err);
    }
    if (inject_txrx_error.has_value()) {
      const pal::SpiError err = *inject_txrx_error;
      if (consume_injected_error) {
        inject_txrx_error.reset();
      }
      return std::unexpected(err);
    }
    if (tx.size() != 2U || rx.size() != 2U) {
      return std::unexpected(pal::SpiError::kInvalidArgument);
    }
    const uint8_t reg = static_cast<uint8_t>((tx[0] >> 1U) & 0x7FU);
    rx[0] = 0x00U;
    uint8_t val = regs_[reg];
    if (corrupt_readback_reg.has_value() && *corrupt_readback_reg == reg) {
      val = static_cast<uint8_t>(val ^ 0xAAU);
    }
    rx[1] = val;
    return {};
  }

  [[nodiscard]] bool IsBusy() const noexcept { return busy; }

  [[nodiscard]] bool IsReady() const noexcept {
    return ready && state_.IsRailsSettled();
  }

  [[nodiscard]] uint8_t GetRegister(uint8_t reg) const noexcept {
    return regs_[reg];
  }

  bool ready{true};
  bool busy{false};
  bool consume_injected_error{false};
  uint32_t last_timeout_ms{0U};
  uint32_t transmit_calls{0U};
  uint32_t transmit_receive_calls{0U};
  std::optional<pal::SpiError> inject_error{};
  std::optional<pal::SpiError> inject_txrx_error{};
  std::optional<uint8_t> corrupt_readback_reg{};
  std::vector<std::pair<uint8_t, uint8_t>> tx_history{};

private:
  [[nodiscard]] bool CheckBusContract() noexcept {
    if (state_.in_usb_task) {
      ++state_.spi_during_usb_task_violations;
    }
    if (!state_.IsRailsSettled()) {
      ++state_.spi_before_rails_settled_violations;
      return false;
    }
    return ready;
  }

  VirtualBoardState &state_;
  std::array<uint8_t, 128> regs_{};
};

class MockSaiTx {
public:
  explicit MockSaiTx(VirtualBoardState &state) noexcept : state_(state) {}

  [[nodiscard]] std::expected<void, pal::SaiError>
  ConfigureMasterTx(const pal::SaiAudioConfig &cfg) noexcept {
    state_.call_log.emplace_back("sai_configure");
    if (inject_config_error.has_value()) {
      return std::unexpected(*inject_config_error);
    }
    if (!clock_initialized) {
      return std::unexpected(pal::SaiError::kClockNotReady);
    }
    if ((cfg.sample_rate_hz != kAudioSampleRate48k &&
         cfg.sample_rate_hz != kAudioSampleRate96k) ||
        cfg.slot_bits != 32U || cfg.channels != 2U) {
      return std::unexpected(pal::SaiError::kWrongClockConfig);
    }
    last_config = cfg;
    state_.sai_clock_configured = true;
    return {};
  }

  void EnableDmaRequest() noexcept {
    state_.call_log.emplace_back("sai_enable_dma_req");
    state_.sai_dma_req_enabled = true;
  }

  void DisableDmaRequest() noexcept {
    state_.call_log.emplace_back("sai_disable_dma_req");
    if (state_.sai_enabled) {
      ++state_.sai_disable_dma_before_sai_disable_violations;
    }
    state_.sai_dma_req_enabled = false;
  }

  void Enable() noexcept {
    state_.call_log.emplace_back("sai_enable");
    state_.sai_enabled = true;
  }

  void Disable() noexcept {
    state_.call_log.emplace_back("sai_disable");
    state_.sai_enabled = false;
  }

  [[nodiscard]] bool IsEnabled() const noexcept { return state_.sai_enabled; }

  void ClearErrorFlags() noexcept { ++state_.sai_error_clears; }

  void DisableErrorInterrupts() noexcept { ++state_.sai_error_irqs_disabled; }

  bool clock_initialized{true};
  std::optional<pal::SaiError> inject_config_error{};
  pal::SaiAudioConfig last_config{};

private:
  VirtualBoardState &state_;
};

class MockCircularDma {
public:
  explicit MockCircularDma(VirtualBoardState &state) noexcept : state_(state) {}

  [[nodiscard]] std::expected<void, pal::DmaError>
  StartCircular(std::span<SampleQ31> buf) noexcept {
    state_.call_log.emplace_back("dma_start");
    if (inject_start_error.has_value()) {
      return std::unexpected(*inject_start_error);
    }
    if (buf.empty()) {
      return std::unexpected(pal::DmaError::kInvalidBuffer);
    }
    remaining = static_cast<uint32_t>(buf.size());
    state_.dma_running = true;
    return {};
  }

  void Stop() noexcept {
    state_.call_log.emplace_back("dma_stop");
    if (state_.sai_enabled) {
      ++state_.dma_stop_before_sai_disable_violations;
    }
    state_.dma_running = false;
    remaining = 0U;
  }

  [[nodiscard]] bool IsRunning() const noexcept { return state_.dma_running; }

  [[nodiscard]] uint32_t GetRemainingTransfers() const noexcept {
    return remaining;
  }

  std::optional<pal::DmaError> inject_start_error{};
  uint32_t remaining{0U};

private:
  VirtualBoardState &state_;
};

class MockAdc {
public:
  [[nodiscard]] std::expected<void, pal::AdcError> Start() noexcept {
    if (inject_start_error.has_value()) {
      return std::unexpected(*inject_start_error);
    }
    running = true;
    return {};
  }

  void Stop() noexcept { running = false; }

  [[nodiscard]] uint16_t ReadLatestRaw() const noexcept { return raw_value; }

  [[nodiscard]] bool IsRunning() const noexcept { return running; }

  std::optional<pal::AdcError> inject_start_error{};
  uint16_t raw_value{0U};
  bool running{false};
};

class MockWatchdog {
public:
  bool Start(uint32_t timeout_ms) noexcept {
    if (fail_next_start) {
      fail_next_start = false;
      return false;
    }
    started = true;
    last_timeout_ms = timeout_ms;
    return true;
  }

  void Feed() noexcept { ++feed_count; }

  [[nodiscard]] bool IsStarted() const noexcept { return started; }

  bool fail_next_start{false};
  bool started{false};
  uint32_t last_timeout_ms{0U};
  uint32_t feed_count{0U};
};

class MockPowerHardware {
public:
  explicit MockPowerHardware(VirtualBoardState &state) noexcept
      : state_(state) {}

  void SetRailPwrSv(bool level) noexcept {
    state_.rail_pwr_sv = level;
    if (!level) {
      state_.pwr_sv_low_seen = true;
      state_.pwr_sv_low_ms = state_.now_ms;
    } else {
      state_.pwr_sv_low_seen = false;
      state_.pwr_sv_settled_before_en = false;
    }
  }

  void SetRailEn(bool enabled) noexcept {
    if (enabled) {
      state_.pwr_sv_settled_before_en =
          !state_.rail_pwr_sv && state_.pwr_sv_low_seen &&
          pal::HasElapsedMs(state_.now_ms, state_.pwr_sv_low_ms,
                            bsp::kRailPwrSvSettleMs);
      state_.rail_en_high_ms = state_.now_ms;
    } else if (state_.comparators_armed) {
      ++state_.rail_en_drop_with_armed_comparators_violations;
    }
    state_.rail_en = enabled;
    if (enabled && state_.on_rail_en_high) {
      auto cb = std::move(state_.on_rail_en_high);
      cb();
    }
  }

  void SetDacXsmt(bool unmuted) noexcept {
    if (unmuted) {
      if (!state_.IsRailsSettled()) {
        ++state_.xsmt_unmute_before_rails_settled_violations;
      }
      if (enforce_sai_clock_on_unmute && !state_.sai_clock_configured) {
        ++state_.xsmt_unmute_before_sai_clock_violations;
      }
      ++state_.xsmt_unmute_events;
      state_.dac_xsmt = true;
      state_.call_log.emplace_back("xsmt_unmute");
      if (state_.on_xsmt_high) {
        auto cb = std::move(state_.on_xsmt_high);
        cb();
      }
    } else {
      ++state_.xsmt_mute_events;
      state_.dac_xsmt = false;
      state_.call_log.emplace_back("xsmt_mute");
    }
  }

  void ArmComparators() noexcept {
    state_.comparators_armed = true;
    if (state_.on_arm_comparators) {
      auto cb = std::move(state_.on_arm_comparators);
      cb();
    }
  }

  void DisarmComparators() noexcept { state_.comparators_armed = false; }

  [[nodiscard]] bool IsRailsGood() const noexcept { return state_.rails_good; }

  void EmergencyShutdown() noexcept {
    ++state_.emergency_shutdown_calls;
    state_.rail_en = false;
    state_.dac_xsmt = false;
    state_.call_log.emplace_back("emergency_shutdown");
  }

  void SetLedBrightness(uint16_t code_12bit) noexcept {
    state_.led_brightness = (code_12bit > bsp::kDac2LedFullScale)
                                ? static_cast<uint16_t>(bsp::kDac2LedFullScale)
                                : code_12bit;
  }

  bool enforce_sai_clock_on_unmute{true};

private:
  VirtualBoardState &state_;
};

class MockUsbSource {
public:
  void PushBytes(std::span<const uint8_t> bytes) {
    fifo_.insert(fifo_.end(), bytes.begin(), bytes.end());
  }

  [[nodiscard]] size_t AvailableFrames(size_t bytes_per_frame) const noexcept {
    if (bytes_per_frame == 0U) {
      return 0U;
    }
    return fifo_.size() / bytes_per_frame;
  }

  [[nodiscard]] usb::UsbAudioReadResult
  ReadFramesWithLevel(std::span<uint8_t> dst, size_t bytes_per_frame) noexcept {
    const size_t avail_before = AvailableFrames(bytes_per_frame);
    if (bytes_per_frame == 0U || dst.empty()) {
      return {};
    }
    const size_t max_dst_frames = dst.size() / bytes_per_frame;
    if (max_dst_frames == 0U) {
      return {};
    }
    const size_t frames = std::min(avail_before, max_dst_frames);
    const size_t bytes_to_read = frames * bytes_per_frame;
    if (bytes_to_read > 0U) {
      std::copy_n(fifo_.begin(), bytes_to_read, dst.begin());
      fifo_.erase(fifo_.begin(),
                  fifo_.begin() + static_cast<std::ptrdiff_t>(bytes_to_read));
    }
    return usb::UsbAudioReadResult{
        .frames_read = frames,
        .available_frames_before = avail_before,
    };
  }

  [[nodiscard]] size_t ReadFrames(std::span<uint8_t> dst,
                                  size_t bytes_per_frame) noexcept {
    return ReadFramesWithLevel(dst, bytes_per_frame).frames_read;
  }

  void ClearFifo() noexcept { fifo_.clear(); }

  [[nodiscard]] bool IsMounted() const noexcept { return mounted; }

  [[nodiscard]] size_t RawBufferedBytes() const noexcept {
    return fifo_.size();
  }

  bool mounted{true};

private:
  std::vector<uint8_t> fifo_{};
};

class MockUsbDevice {
public:
  explicit MockUsbDevice(VirtualBoardState &state) noexcept : state_(state) {}

  void PollTask() noexcept {
    ++poll_count;
    last_basepri_during_poll = MockNvic::GetBasepri();
    state_.in_usb_task = true;
    if (state_.on_usb_poll_task) {
      state_.on_usb_poll_task();
    }
    state_.in_usb_task = false;
  }

  [[nodiscard]] bool IsEventReady() const noexcept { return event_ready; }

  [[nodiscard]] bool IsMounted() const noexcept { return mounted; }

  bool event_ready{false};
  bool mounted{true};
  uint32_t poll_count{0U};
  uint32_t last_basepri_during_poll{0U};

private:
  VirtualBoardState &state_;
};

struct MockPlatformTraits {
  using Nvic = MockNvic;
  using Timer = MockTimer;
  using SpiBus = MockSpiBus;
  using SaiTx = MockSaiTx;
  using SaiDma = MockCircularDma;
  using Adc = MockAdc;
  using Watchdog = MockWatchdog;
  using PowerHw = MockPowerHardware;
  using UsbSource = MockUsbSource;
  using UsbDevice = MockUsbDevice;
};

static_assert(app::PlatformTraits<MockPlatformTraits>);

} // namespace clak2::test
