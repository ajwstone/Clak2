#pragma once

#include <cstdint>
#include <span>
#include <utility>

#include "clak2/app/audio_stream_controller.hpp"
#include "clak2/app/platform_traits.hpp"
#include "clak2/common.hpp"
#include "clak2/drv/pcm5122.hpp"
#include "clak2/pal/dma.hpp"
#include "clak2/pal/nvic.hpp"
#include "clak2/platform.hpp"
#include "clak2/pwr/power_fsm.hpp"
#include "clak2/pwr/status_led.hpp"
#include "clak2/svc/volume_controller.hpp"
#include "clak2/usb/audio_callbacks.hpp"
#include "clak2/usb/usb_descriptors.hpp"

/// @file system_manager.hpp
/// @brief Top-level superloop and ISR coordinator for CLAK2 (STM32H7B0VBT6).

namespace clak2::app {

/// @brief Coordinates power sequencing, DAC SPI init, USB task serialization
/// under BASEPRI, audio streaming, superloop volume, and watchdog supervision.
template <PlatformTraits TPlatform> class SystemManager {
public:
  using PowerFsm = pwr::PowerStateMachine<typename TPlatform::PowerHw,
                                          typename TPlatform::Timer>;
  using DacDriver =
      drv::Pcm5122Driver<typename TPlatform::SpiBus, typename TPlatform::Timer>;
  using VolumeSvc = svc::VolumeController<DacDriver, typename TPlatform::Adc,
                                          typename TPlatform::Timer>;
  using StreamCtrl = AudioStreamController<TPlatform>;

  static constexpr uint32_t kWatchdogTimeoutMs = 500U;
  static constexpr uint32_t kMaxDacInitRetries = 3U;

  struct Deps {
    TPlatform::PowerHw &power_hw;
    TPlatform::Timer &timer;
    TPlatform::SpiBus &spi_bus;
    TPlatform::SaiTx &sai;
    TPlatform::SaiDma &sai_dma;
    std::span<SampleQ31> circular_dma_buffer;
    TPlatform::Adc &adc;
    TPlatform::Watchdog &watchdog;
    TPlatform::UsbSource &usb_source;
    TPlatform::UsbDevice &usb_device;
    AudioStreamScratch &audio_scratch;
  };

  explicit constexpr SystemManager(Deps deps) noexcept
      : power_hw_(deps.power_hw), timer_(deps.timer), adc_(deps.adc),
        watchdog_(deps.watchdog), usb_device_(deps.usb_device),
        power_fsm_(deps.power_hw, deps.timer), dac_(deps.spi_bus, deps.timer),
        volume_(dac_, deps.adc, deps.timer),
        audio_(deps.sai, deps.sai_dma, deps.circular_dma_buffer,
               deps.usb_source, deps.timer, deps.audio_scratch) {}

  SystemManager(const SystemManager &) = delete;
  SystemManager &operator=(const SystemManager &) = delete;
  SystemManager(SystemManager &&) = delete;
  SystemManager &operator=(SystemManager &&) = delete;

  /// @brief Configures UID-derived USB serial, registers USB hooks, begins
  /// non-blocking rail startup, and starts the watchdog.
  void Initialize(uint32_t uid0) noexcept {
    usb::SetSerialFromUid(uid0);

    usb::AudioSystemHooks hooks{};
    hooks.context = this;
    hooks.on_stream_start = &HandleStreamStartHook;
    hooks.on_stream_stop = &HandleStreamStopHook;
    hooks.on_host_mute = &HandleHostMuteHook;
    hooks.on_usb_suspend = &HandleUsbSuspendHook;
    hooks.on_usb_resume = &HandleUsbResumeHook;
    hooks.on_usb_mount = &HandleUsbMountHook;
    hooks.on_usb_unmount = &HandleUsbUnmountHook;
    usb::RegisterAudioSystemHooks(hooks);

    (void)power_fsm_.BeginRailStartup();
    watchdog_started_ = watchdog_.Start(kWatchdogTimeoutMs);
  }

  /// @brief Executes one non-blocking superloop iteration.
  void RunSuperloopIteration() noexcept {
    if (!watchdog_started_) {
      watchdog_started_ = watchdog_.Start(kWatchdogTimeoutMs);
    }
    (void)power_fsm_.PollSequencing();
    if (power_fsm_.IsFaulted()) {
      if (audio_.IsStreaming()) {
        audio_.StopStream(power_fsm_);
      }
      UpdateStatusLed();
      // [REQ-PWR-05]: Never feed watchdog in latched fault states.
      return;
    }

    if (power_fsm_.GetState() == PowerState::kSystemReady &&
        !dac_.IsInitialized() && dac_init_retries_ < kMaxDacInitRetries) {
      if (const auto init_res = dac_.Initialize(); !init_res) {
        ++dac_init_retries_;
      } else {
        (void)adc_.Start();
        volume_.Reset();
      }
    }

    // Serialize tud_task() against DMA1_Stream1 (Prio 2) under BASEPRI = 0x20
    // while leaving OTG_HS_IRQn (Prio 1) unmasked so DWC2 RXFLVL drains during
    // edpt_disable() SGONAK/BOUTNAKEFF handshakes; zero SPI calls inside hooks.
    {
      const pal::ScopedSaiDmaBasepriLock<typename TPlatform::Nvic> lock{};
      usb_device_.PollTask();
      if (!usb_device_.IsMounted() &&
          (audio_.IsStreaming() ||
           usb::GetCurrentAltSetting() != usb::kAltZeroBandwidth)) {
        usb::HandleUnmount();
      }
      if (std::exchange(pending_.stop, false)) {
        audio_.StopStream(power_fsm_);
      }
    }

    ServicePendingUsbEvents();
    (void)audio_.ServiceRecovery(power_fsm_);
    if (adc_.IsRunning()) {
      (void)volume_.Update(power_fsm_.GetState());
    }
    UpdateStatusLed();

    const bool dma_healthy = audio_.CheckDmaHealth(timer_.GetTickMs());
    if (watchdog_started_ && power_fsm_.IsWatchdogFeedPermitted() &&
        dma_healthy) {
      watchdog_.Feed();
    }
  }

  /// @brief Race-free WFE sleep eligibility check under BASEPRI = 0x10.
  [[nodiscard]] bool CanEnterSleep() const noexcept {
    const pal::ScopedUsbBasepriLock<typename TPlatform::Nvic> lock{};
    return IsIdleLocked();
  }

  /// @brief Checks idle state under BASEPRI = 0x10, restores BASEPRI = 0 so
  /// all enabled IRQs can wake the core, then executes WaitForEvent() (WFE).
  /// Any IRQ that executes between lock release and WFE sets the Cortex-M Event
  /// Register on EXC_RETURN, preventing a lost wakeup while keeping Priority 0
  /// (COMP_IRQn) permanently unmasked.
  [[nodiscard]] bool EnterSleepIfIdle() const noexcept {
    {
      const pal::ScopedUsbBasepriLock<typename TPlatform::Nvic> lock{};
      if (!IsIdleLocked()) {
        return false;
      }
    }
    WaitForEvent();
    return true;
  }

  // ISR entry points
  void OnCompFaultIsr() noexcept { power_fsm_.OnRailFaultIsr(); }

  void OnDtsFaultIsr() noexcept { power_fsm_.OnThermalFaultIsr(); }

  void OnSaiDmaHalfTransferIsr() noexcept {
    audio_.OnDmaHalfTransferIsr(power_fsm_);
  }

  void OnSaiDmaTransferCompleteIsr() noexcept {
    audio_.OnDmaTransferCompleteIsr(power_fsm_);
  }

  void OnSaiDmaErrorIsr(pal::DmaErrorFlags flags) noexcept {
    audio_.OnDmaErrorIsr(flags);
  }

  void OnSaiErrorIsr() noexcept { audio_.OnSaiErrorIsr(); }

  // Inspection getters
  [[nodiscard]] PowerState GetPowerState() const noexcept {
    return power_fsm_.GetState();
  }

  [[nodiscard]] bool IsDacInitialized() const noexcept {
    return dac_.IsInitialized();
  }

  [[nodiscard]] uint32_t GetDacInitRetries() const noexcept {
    return dac_init_retries_;
  }

  [[nodiscard]] bool IsStreaming() const noexcept {
    return audio_.IsStreaming();
  }

  [[nodiscard]] bool IsUsbSuspended() const noexcept { return usb_suspended_; }

  [[nodiscard]] PowerFsm &GetPowerFsm() noexcept { return power_fsm_; }

  [[nodiscard]] DacDriver &GetDac() noexcept { return dac_; }

  [[nodiscard]] VolumeSvc &GetVolumeController() noexcept { return volume_; }

  [[nodiscard]] StreamCtrl &GetAudioController() noexcept { return audio_; }

private:
  struct PendingUsbEvents {
    bool start{false};
    bool stop{false};
    bool mute_update{false};
    bool mute_value{true};
    bool suspend{false};
    bool resume{false};
    AudioFormat format{AudioFormat::kPcm24BitPacked};
    uint32_t rate_hz{kAudioSampleRate96k};
  };

  [[nodiscard]] bool HasActionablePendingEvents() const noexcept {
    const bool actionable_start = pending_.start && dac_.IsInitialized() &&
                                  IsRailsOperational(power_fsm_.GetState()) &&
                                  !usb_suspended_ &&
                                  dac_init_retries_ < kMaxDacInitRetries;
    return pending_.stop || actionable_start || pending_.mute_update ||
           pending_.suspend || pending_.resume;
  }

  [[nodiscard]] bool IsIdleLocked() const noexcept {
    return !usb_device_.IsEventReady() && !HasActionablePendingEvents() &&
           !audio_.NeedsRecovery();
  }

  void UpdateStatusLed() noexcept {
    const uint16_t code = pwr::ComputeStatusLedBrightness(
        power_fsm_.GetState(), usb_suspended_, power_fsm_.IsHostMuted(),
        timer_.GetTickMs());
    if (code != last_led_code_) {
      power_hw_.SetLedBrightness(code);
      last_led_code_ = code;
    }
  }

  void ServicePendingUsbEvents() noexcept {
    const bool ready_to_start =
        dac_.IsInitialized() && IsRailsOperational(power_fsm_.GetState());
    const bool do_mute = std::exchange(pending_.mute_update, false);
    const bool mute_val = pending_.mute_value;
    const bool do_stop = std::exchange(pending_.stop, false);
    const bool do_suspend = std::exchange(pending_.suspend, false);
    const bool do_resume = std::exchange(pending_.resume, false);

    bool do_start = false;
    AudioFormat start_fmt = AudioFormat::kPcm24BitPacked;
    uint32_t start_rate = kAudioSampleRate96k;
    if (power_fsm_.IsFaulted() || dac_init_retries_ >= kMaxDacInitRetries) {
      pending_.start = false;
    } else if (!do_suspend && !usb_suspended_ && ready_to_start &&
               std::exchange(pending_.start, false)) {
      do_start = true;
      start_fmt = pending_.format;
      start_rate = pending_.rate_hz;
    }

    if (do_stop) {
      audio_.StopStream(power_fsm_);
    }
    if (do_suspend && !power_fsm_.IsFaulted()) {
      if (audio_.IsStreaming()) {
        audio_.StopStream(power_fsm_);
      }
      adc_.Stop();
      dac_.MarkUninitialized();
      dac_init_retries_ = 0U;
      if (power_fsm_.EnterLowPowerStandby()) {
        usb_suspended_ = true;
      }
    }
    if (do_resume && !power_fsm_.IsFaulted()) {
      usb_suspended_ = false;
      dac_init_retries_ = 0U;
      if (power_fsm_.GetState() == PowerState::kBoot) {
        (void)power_fsm_.BeginRailStartup();
      }
    }
    if (do_mute) {
      power_fsm_.SetHostMute(mute_val);
    }
    if (do_start && !usb_suspended_) {
      (void)audio_.StartStream(start_fmt, start_rate, power_fsm_);
    }
  }

  static void HandleStreamStartHook(void *ctx, AudioFormat format,
                                    uint32_t sample_rate_hz) noexcept {
    auto *self = static_cast<SystemManager *>(ctx);
    self->pending_.format = format;
    self->pending_.rate_hz = sample_rate_hz;
    self->pending_.start = true;
  }

  static void HandleStreamStopHook(void *ctx) noexcept {
    auto *self = static_cast<SystemManager *>(ctx);
    self->pending_.start = false;
    self->pending_.stop = true;
  }

  static void HandleHostMuteHook(void *ctx, bool muted) noexcept {
    auto *self = static_cast<SystemManager *>(ctx);
    self->pending_.mute_value = muted;
    self->pending_.mute_update = true;
  }

  static void HandleUsbSuspendHook(void *ctx) noexcept {
    auto *self = static_cast<SystemManager *>(ctx);
    self->pending_.resume = false;
    self->pending_.start = false;
    self->pending_.stop = true;
    self->pending_.suspend = true;
  }

  static void HandleUsbResumeHook(void *ctx) noexcept {
    auto *self = static_cast<SystemManager *>(ctx);
    self->pending_.suspend = false;
    self->pending_.resume = true;
  }

  static void HandleUsbMountHook(void *ctx) noexcept {
    auto *self = static_cast<SystemManager *>(ctx);
    self->pending_.suspend = false;
    self->pending_.resume = true;
  }

  static void HandleUsbUnmountHook(void *ctx) noexcept {
    auto *self = static_cast<SystemManager *>(ctx);
    self->pending_.start = false;
    self->pending_.stop = true;
  }

  TPlatform::PowerHw &power_hw_;
  TPlatform::Timer &timer_;
  TPlatform::Adc &adc_;
  TPlatform::Watchdog &watchdog_;
  TPlatform::UsbDevice &usb_device_;

  PowerFsm power_fsm_;
  DacDriver dac_;
  VolumeSvc volume_;
  StreamCtrl audio_;

  uint32_t dac_init_retries_{0U};
  bool usb_suspended_{false};
  bool watchdog_started_{false};
  uint16_t last_led_code_{0xFFFFU};
  PendingUsbEvents pending_{};
};

} // namespace clak2::app
