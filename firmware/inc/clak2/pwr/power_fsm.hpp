#pragma once

#include <atomic>
#include <cstdint>

#include "clak2/bsp/board_config.hpp"
#include "clak2/common.hpp"
#include "clak2/pal/timer.hpp"
#include "clak2/platform.hpp"
#include "clak2/pwr/power.hpp"

/// @file power_fsm.hpp
/// @brief Lock-free power sequencing and fault-latching state machine for
/// CLAK2.

namespace clak2::pwr {

/// @brief Manages TPS65131 analog rail startup, streaming XSMT mute gating,
/// and ISR-safe latched rail/thermal faults.
template <PowerHardware TPowerHw, pal::SystemTimer TTimer>
class PowerStateMachine {
public:
  static_assert(std::atomic<PowerState>::is_always_lock_free,
                "PowerState must be lock-free atomic for COMP/DTS ISRs");

  constexpr PowerStateMachine(TPowerHw &hw, TTimer &timer) noexcept
      : hw_(hw), timer_(timer) {}

  PowerStateMachine(const PowerStateMachine &) = delete;
  PowerStateMachine &operator=(const PowerStateMachine &) = delete;
  PowerStateMachine(PowerStateMachine &&) = delete;
  PowerStateMachine &operator=(PowerStateMachine &&) = delete;

  /// @brief Transitions from boot into non-blocking TPS65131 rail startup,
  /// muting DAC XSMT and clearing TPS65131 power-save mode.
  bool BeginRailStartup() noexcept {
    PowerState expected = PowerState::kBoot;
    if (!state_.compare_exchange_strong(expected, PowerState::kRailsStabilizing,
                                        std::memory_order_acq_rel,
                                        std::memory_order_acquire)) {
      return false;
    }
    hw_.SetDacXsmt(false);
    hw_.SetRailEn(false);
    if (state_.load(std::memory_order_acquire) !=
        PowerState::kRailsStabilizing) {
      return false;
    }
    hw_.SetRailPwrSv(false); // PE3 = 0 enables TPS65131 non-power-save mode
    std::atomic_signal_fence(std::memory_order_seq_cst);
    DataSyncBarrier();
    if (state_.load(std::memory_order_acquire) !=
        PowerState::kRailsStabilizing) {
      hw_.EmergencyShutdown();
      return false;
    }
    step_start_ms_ = timer_.GetTickMs();
    rail_en_asserted_ = false;
    return true;
  }

  /// @brief Advances non-blocking rail power-save and RAIL_EN settle timers
  /// and arms COMP1/2 once analog rails stabilize.
  PowerState PollSequencing() noexcept {
    const PowerState cur = state_.load(std::memory_order_acquire);
    if (cur != PowerState::kRailsStabilizing) {
      return cur;
    }

    const uint32_t now_ms = timer_.GetTickMs();
    return rail_en_asserted_ ? AdvanceRailEnSettling(now_ms)
                             : AdvancePwrSvSettling(now_ms);
  }

  /// @brief Transitions from `kSystemReady` to `kStreamingPlaying` and
  /// unmutes DAC XSMT unless host-muted.
  bool RequestStartStreaming() noexcept {
    PowerState expected = PowerState::kSystemReady;
    if (!state_.compare_exchange_strong(expected, PowerState::kStreamingPlaying,
                                        std::memory_order_acq_rel,
                                        std::memory_order_acquire) &&
        expected != PowerState::kStreamingPlaying) {
      return false;
    }
    return host_muted_ ? true : ApplyUnmuteWithToctouGuard();
  }

  /// @brief Mutes DAC XSMT and transitions from `kStreamingPlaying` back to
  /// `kSystemReady`.
  void RequestStopStreaming() noexcept {
    hw_.SetDacXsmt(false); // Always mute first before leaving streaming state.
    PowerState expected = PowerState::kStreamingPlaying;
    (void)state_.compare_exchange_strong(expected, PowerState::kSystemReady,
                                         std::memory_order_acq_rel,
                                         std::memory_order_acquire);
  }

  /// @brief Safely powers down analog rails for USB suspend standby without
  /// clearing any latched fault. Disarms COMP1/2 before lowering RAIL_EN.
  bool EnterLowPowerStandby() noexcept {
    if (IsFaulted()) {
      return false;
    }
    hw_.SetDacXsmt(false);
    hw_.DisarmComparators();
    DataSyncBarrier();

    PowerState cur = state_.load(std::memory_order_acquire);
    while (!IsFaultState(cur)) {
      if (state_.compare_exchange_weak(cur, PowerState::kBoot,
                                       std::memory_order_acq_rel,
                                       std::memory_order_acquire)) {
        break;
      }
    }
    if (IsFaultState(cur)) {
      return false;
    }

    hw_.SetRailEn(false);
    hw_.SetRailPwrSv(true);
    rail_en_asserted_ = false;
    return true;
  }

  /// @brief Applies or clears the USB Audio host mute request with TOCTOU
  /// fault checking on unmute.
  void SetHostMute(bool muted) noexcept {
    host_muted_ = muted;
    if (muted) {
      hw_.SetDacXsmt(false);
    } else if (IsAudioPermitted(state_.load(std::memory_order_acquire))) {
      (void)ApplyUnmuteWithToctouGuard();
    }
  }

  /// @brief Executes emergency rail/mute shutdown and latches `kRailFault`
  /// from COMP1/2 ISR context.
  void OnRailFaultIsr() noexcept {
    hw_.EmergencyShutdown();
    LatchFault(PowerState::kRailFault);
  }

  /// @brief Executes emergency rail/mute shutdown and latches `kThermalFault`
  /// from DTS ISR context.
  void OnThermalFaultIsr() noexcept {
    hw_.EmergencyShutdown();
    LatchFault(PowerState::kThermalFault);
  }

  [[nodiscard]] PowerState GetState() const noexcept {
    return state_.load(std::memory_order_acquire);
  }

  [[nodiscard]] bool IsRailEnAsserted() const noexcept {
    return rail_en_asserted_;
  }

  [[nodiscard]] bool IsFaulted() const noexcept {
    return IsFaultState(state_.load(std::memory_order_acquire));
  }

  [[nodiscard]] bool IsWatchdogFeedPermitted() const noexcept {
    return !IsFaulted();
  }

  [[nodiscard]] bool IsHostMuted() const noexcept { return host_muted_; }

private:
  PowerState AdvancePwrSvSettling(uint32_t now_ms) noexcept {
    if (!pal::HasElapsedMs(now_ms, step_start_ms_, bsp::kRailPwrSvSettleMs)) {
      return state_.load(std::memory_order_acquire);
    }
    hw_.SetRailEn(true);
    std::atomic_signal_fence(std::memory_order_seq_cst);
    DataSyncBarrier();
    if (state_.load(std::memory_order_acquire) !=
        PowerState::kRailsStabilizing) {
      hw_.EmergencyShutdown();
      return state_.load(std::memory_order_acquire);
    }
    step_start_ms_ = now_ms;
    rail_en_asserted_ = true;
    return state_.load(std::memory_order_acquire);
  }

  PowerState AdvanceRailEnSettling(uint32_t now_ms) noexcept {
    if (!pal::HasElapsedMs(now_ms, step_start_ms_, bsp::kRailEnSettleMs)) {
      return state_.load(std::memory_order_acquire);
    }
    hw_.ArmComparators();
    std::atomic_signal_fence(std::memory_order_seq_cst);
    DataSyncBarrier();
    if (!hw_.IsRailsGood()) {
      hw_.DisarmComparators();
      OnRailFaultIsr();
      return state_.load(std::memory_order_acquire);
    }
    PowerState expected = PowerState::kRailsStabilizing;
    if (!state_.compare_exchange_strong(expected, PowerState::kSystemReady,
                                        std::memory_order_acq_rel,
                                        std::memory_order_acquire)) {
      // A fault raced in between ArmComparators()/IsRailsGood() and CAS.
      hw_.DisarmComparators();
      hw_.EmergencyShutdown();
    }
    return state_.load(std::memory_order_acquire);
  }

  void LatchFault(PowerState fault_state) noexcept {
    PowerState cur = state_.load(std::memory_order_acquire);
    while (!IsFaultState(cur)) {
      if (state_.compare_exchange_weak(cur, fault_state,
                                       std::memory_order_acq_rel,
                                       std::memory_order_acquire)) {
        break;
      }
    }
  }

  bool ApplyUnmuteWithToctouGuard() noexcept {
    if (!IsAudioPermitted(state_.load(std::memory_order_acquire)) ||
        host_muted_) {
      hw_.SetDacXsmt(false);
      return false;
    }
    hw_.SetDacXsmt(true);
    std::atomic_signal_fence(std::memory_order_seq_cst);
    DataSyncBarrier();
    if (!IsAudioPermitted(state_.load(std::memory_order_acquire))) {
      hw_.SetDacXsmt(false);
      return false;
    }
    return true;
  }

  std::atomic<PowerState> state_{PowerState::kBoot};
  bool rail_en_asserted_{false};
  bool host_muted_{false};
  uint32_t step_start_ms_{0U};
  TPowerHw &hw_;
  TTimer &timer_;
};

} // namespace clak2::pwr
