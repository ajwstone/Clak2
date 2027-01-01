#pragma once

#include <algorithm>
#include <cmath>
#include <concepts>
#include <cstdint>
#include <expected>
#include <optional>

#include "clak2/common.hpp"
#include "clak2/drv/pcm5122.hpp"
#include "clak2/pal/adc.hpp"
#include "clak2/pal/timer.hpp"

/// @file volume_controller.hpp
/// @brief Potentiometer ADC smoothing, mute hysteresis, and PCM5122 volume
/// curve controller for CLAK2 (STM32H7B0VBT6).

namespace clak2::svc {

/// @brief Concept for DAC control drivers used by VolumeController.
template <typename T>
concept VolumeDacDriver = requires(T &dac, const T &cdac, uint8_t reg) {
  { cdac.IsInitialized() } noexcept -> std::same_as<bool>;
  {
    dac.SetVolume(reg)
  } noexcept -> std::same_as<std::expected<void, drv::Pcm5122Error>>;
  { dac.MarkUninitialized() } noexcept -> std::same_as<void>;
};

/// @brief Non-copyable, immovable service mapping potentiometer ADC readings
/// to PCM5122 digital attenuation registers with EMA smoothing and hysteresis.
template <VolumeDacDriver TDac, pal::AdcDriver TAdc, pal::SystemTimer TTimer>
class VolumeController {
public:
  static constexpr uint32_t kUpdateIntervalMs = 10U;
  static constexpr uint32_t kInitialErrorBackoffMs = 100U;
  static constexpr uint32_t kMaxErrorBackoffMs = 1000U;
  static constexpr uint32_t kMaxConsecutiveSpiErrors = 5U;
  static constexpr float kEmaAlpha = 0.1f;
  static constexpr float kMuteEnterThreshold = 0.01f;
  static constexpr float kMuteExitThreshold = 0.02f;
  static constexpr float kStepHysteresisRegs = 0.75f;
  static constexpr float kAdcMaxCode = 65535.0f;
  static constexpr uint8_t kMinVolumeReg = drv::DbToPcm5122Register(-80.0f);
  static constexpr uint8_t kUnityVolumeReg = drv::DbToPcm5122Register(0.0f);

  static_assert(kMinVolumeReg >= kUnityVolumeReg,
                "PCM5122 volume register decreases with increasing dB");

  constexpr VolumeController(TDac &dac, TAdc &adc, TTimer &timer) noexcept
      : dac_(dac), adc_(adc), timer_(timer) {}

  VolumeController(const VolumeController &) = delete;
  VolumeController &operator=(const VolumeController &) = delete;
  VolumeController(VolumeController &&) = delete;
  VolumeController &operator=(VolumeController &&) = delete;

  /// @brief Polls the latest ADC reading at 100 Hz, applies EMA + hysteresis,
  /// and updates DAC volume if changed.
  /// @return true if a new SPI volume write succeeded, false if skipped, or
  /// std::unexpected on SPI failure.
  [[nodiscard]] std::expected<bool, drv::Pcm5122Error>
  Update(PowerState power_state) noexcept {
    if (!IsRailsOperational(power_state) || !dac_.IsInitialized()) {
      return false;
    }

    const uint32_t now_ms = timer_.GetTickMs();
    if (has_initialized_sample_ &&
        !pal::HasElapsedMs(now_ms, last_update_ms_, retry_backoff_ms_)) {
      return false;
    }

    const uint16_t raw = adc_.ReadLatestRaw();
    const float norm =
        std::clamp(static_cast<float>(raw) / kAdcMaxCode, 0.0f, 1.0f);

    if (!has_initialized_sample_) {
      smoothed_norm_ = norm;
      has_initialized_sample_ = true;
    } else {
      smoothed_norm_ =
          (kEmaAlpha * norm) + ((1.0f - kEmaAlpha) * smoothed_norm_);
    }

    if (muted_) {
      if (smoothed_norm_ >= kMuteExitThreshold) {
        muted_ = false;
      }
    } else {
      if (smoothed_norm_ <= kMuteEnterThreshold) {
        muted_ = true;
      }
    }

    const std::optional<uint8_t> target_opt = ComputeTargetRegister();
    if (!target_opt.has_value() ||
        (has_sent_volume_ && *target_opt == last_sent_reg_)) {
      last_update_ms_ = now_ms;
      return false;
    }
    const uint8_t target_reg = *target_opt;

    const auto res = dac_.SetVolume(target_reg);
    last_update_ms_ = timer_.GetTickMs();
    if (!res) {
      ++spi_error_count_;
      ++consecutive_spi_errors_;
      retry_backoff_ms_ =
          (consecutive_spi_errors_ == 1U)
              ? kInitialErrorBackoffMs
              : std::min(retry_backoff_ms_ * 2U, kMaxErrorBackoffMs);
      if (consecutive_spi_errors_ >= kMaxConsecutiveSpiErrors) {
        dac_.MarkUninitialized();
      }
      return std::unexpected(res.error());
    }
    consecutive_spi_errors_ = 0U;
    retry_backoff_ms_ = kUpdateIntervalMs;
    last_sent_reg_ = target_reg;
    has_sent_volume_ = true;
    return true;
  }

  /// @brief Resets filter, hysteresis, pacing, and error tracking state.
  void Reset() noexcept {
    has_initialized_sample_ = false;
    has_sent_volume_ = false;
    muted_ = false;
    smoothed_norm_ = 0.0f;
    last_update_ms_ = 0U;
    last_sent_reg_ = drv::kVolumeMuteReg;
    spi_error_count_ = 0U;
    consecutive_spi_errors_ = 0U;
    retry_backoff_ms_ = kUpdateIntervalMs;
  }

  [[nodiscard]] uint8_t GetLastSentRegister() const noexcept {
    return last_sent_reg_;
  }

  [[nodiscard]] bool IsMuted() const noexcept { return muted_; }

  [[nodiscard]] uint32_t GetSpiErrorCount() const noexcept {
    return spi_error_count_;
  }

  [[nodiscard]] float GetSmoothedNormalized() const noexcept {
    return smoothed_norm_;
  }

  [[nodiscard]] bool HasSentVolume() const noexcept { return has_sent_volume_; }

private:
  [[nodiscard]] std::optional<uint8_t> ComputeTargetRegister() const noexcept {
    if (muted_) {
      return drv::kVolumeMuteReg;
    }
    constexpr auto kUnityF = static_cast<float>(kUnityVolumeReg);
    constexpr auto kMinF = static_cast<float>(kMinVolumeReg);
    const float inv = 1.0f - smoothed_norm_;
    const float mapped = std::lerp(kUnityF, kMinF, inv * inv);
    const float clamped = std::clamp(mapped, kUnityF, kMinF);
    if (has_sent_volume_ && last_sent_reg_ != drv::kVolumeMuteReg &&
        std::fabs(clamped - static_cast<float>(last_sent_reg_)) <
            kStepHysteresisRegs) {
      return std::nullopt;
    }
    const auto floor_val = static_cast<uint8_t>(clamped);
    const uint8_t round_up =
        ((clamped - static_cast<float>(floor_val)) >= 0.5f) ? 1U : 0U;
    return static_cast<uint8_t>(floor_val + round_up);
  }

  TDac &dac_;
  TAdc &adc_;
  TTimer &timer_;
  bool has_initialized_sample_{false};
  bool has_sent_volume_{false};
  bool muted_{false};
  uint8_t last_sent_reg_{drv::kVolumeMuteReg};
  float smoothed_norm_{0.0f};
  uint32_t last_update_ms_{0U};
  uint32_t spi_error_count_{0U};
  uint32_t consecutive_spi_errors_{0U};
  uint32_t retry_backoff_ms_{kUpdateIntervalMs};
};

} // namespace clak2::svc
