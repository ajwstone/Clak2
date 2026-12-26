#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <expected>
#include <span>
#include <utility>

#include "clak2/pal/spi.hpp"
#include "clak2/pal/timer.hpp"
#include "clak2/platform.hpp"

/// @file pcm5122.hpp
/// @brief PCM5122PWR SPI control driver for CLAK2 (STM32H7B0VBT6).

namespace clak2::drv {

/// @brief PCM5122 Page 0 SPI control register addresses.
enum class Pcm5122Reg : uint8_t {
  kPageSelect = 0x00U,
  kReset = 0x01U,
  kStandby = 0x02U,
  kI2sConfig = 0x28U,
  kFilterConfig = 0x2BU,
  kVolTrack = 0x3CU,
  kVolLeft = 0x3DU,
  kVolRight = 0x3EU,
};

/// @brief Error codes returned by Pcm5122Driver operations.
enum class Pcm5122Error : uint8_t {
  kSpiTimeout,
  kSpiBusError,
  kReadbackMismatch,
  kNotInitialized,
  kBusNotReady,
};

inline constexpr uint32_t kFloat32ExpMask = 0x7F800000U;
inline constexpr uint8_t kPageZero = 0x00U;
inline constexpr uint8_t kSpiRegAddrMask = 0x7FU;
inline constexpr uint8_t kSpiReadBit = 0x01U;
inline constexpr uint8_t kSpiDummyByte = 0x00U;

inline constexpr uint8_t kRegI2s32Bit = 0x03U;
inline constexpr uint8_t kRegFilterFirDeEmphasis = 0x01U;
inline constexpr uint8_t kRegVolTrackRightFollowsLeft = 0x01U;
inline constexpr uint8_t kRegStandby = 0x10U;
inline constexpr uint8_t kRegStandbyPowerdown = 0x11U;
inline constexpr uint8_t kRegExitStandby = 0x00U;
inline constexpr uint8_t kRegResetModules = 0x10U;
inline constexpr uint8_t kRegResetRegisters = 0x01U;

inline constexpr uint8_t kVolumeMaxReg = 0x00U;       // +24.0 dB
inline constexpr uint8_t kVolumeUnityReg = 0x30U;     // 0.0 dB
inline constexpr uint8_t kVolumeMinActiveReg = 0xFEU; // -103.0 dB
inline constexpr uint8_t kVolumeMuteReg = 0xFFU;      // Mute

inline constexpr float kInitialVolumeDb = -30.0f;
inline constexpr float kMaxVolumeDb = 24.0f;
inline constexpr float kMuteThresholdDb = -103.5f;

/// @brief Converts a volume level in dB to a PCM5122 register code.
[[nodiscard]] constexpr uint8_t DbToPcm5122Register(float decibels) noexcept {
  if ((std::bit_cast<uint32_t>(decibels) & kFloat32ExpMask) ==
      kFloat32ExpMask) {
    return kVolumeMuteReg;
  }
  if (decibels <= kMuteThresholdDb) {
    return kVolumeMuteReg;
  }
  const float steps = (kMaxVolumeDb - decibels) * 2.0f;
  const float clamped = std::clamp(steps, 0.0f, 254.0f);
  const auto floor_val = static_cast<uint8_t>(clamped);
  const uint8_t round_up =
      ((clamped - static_cast<float>(floor_val)) >= 0.5f) ? 1U : 0U;
  return static_cast<uint8_t>(floor_val + round_up);
}

/// @brief Non-copyable, immovable SPI control driver for the TI PCM5122 DAC.
template <pal::SpiBusDriver TSpiBus, pal::SystemTimer TTimer>
class Pcm5122Driver {
public:
  explicit constexpr Pcm5122Driver(TSpiBus &spi_bus, TTimer &timer) noexcept
      : spi_bus_(spi_bus), timer_(timer) {}

  Pcm5122Driver(const Pcm5122Driver &) = delete;
  Pcm5122Driver &operator=(const Pcm5122Driver &) = delete;
  Pcm5122Driver(Pcm5122Driver &&) = delete;
  Pcm5122Driver &operator=(Pcm5122Driver &&) = delete;

  [[nodiscard]] static constexpr uint8_t DbToRegister(float decibels) noexcept {
    return DbToPcm5122Register(decibels);
  }

  /// @brief Performs the PCM5122 standby/reset/wake sequence via SPI.
  [[nodiscard]] std::expected<void, Pcm5122Error> Reset() noexcept {
    initialized_ = false;
    last_volume_reg_ = kVolumeMuteReg;
    if (!spi_bus_.IsReady()) {
      return std::unexpected(Pcm5122Error::kBusNotReady);
    }

    struct ResetStep {
      Pcm5122Reg reg;
      uint8_t value;
      uint32_t delay_ms;
    };

    constexpr std::array<ResetStep, 6> kResetSteps{{
        {Pcm5122Reg::kPageSelect, kPageZero, 0U},
        {Pcm5122Reg::kStandby, kRegStandby, 0U},
        {Pcm5122Reg::kStandby, kRegStandbyPowerdown, 5U},
        {Pcm5122Reg::kReset, kRegResetModules, 0U},
        {Pcm5122Reg::kReset, kRegResetRegisters, 10U},
        {Pcm5122Reg::kStandby, kRegExitStandby, 50U},
    }};

    for (const auto &step : kResetSteps) {
      if (const auto res = WriteRegister(step.reg, step.value); !res) {
        return res;
      }
      if (step.delay_ms > 0U) {
        timer_.DelayMs(step.delay_ms);
      }
    }

    return {};
  }

  /// @brief Resets, configures, readback-verifies, and sets initial volume.
  [[nodiscard]] std::expected<void, Pcm5122Error> Initialize() noexcept {
    if (const auto res = Reset(); !res) {
      return res;
    }

    struct RegValue {
      Pcm5122Reg reg;
      uint8_t value;
    };

    constexpr std::array<RegValue, 3> kInitRegs{{
        {Pcm5122Reg::kI2sConfig, kRegI2s32Bit},
        {Pcm5122Reg::kFilterConfig, kRegFilterFirDeEmphasis},
        {Pcm5122Reg::kVolTrack, kRegVolTrackRightFollowsLeft},
    }};

    for (const auto &entry : kInitRegs) {
      if (const auto res = WriteRegister(entry.reg, entry.value); !res) {
        return res;
      }
    }

    for (const auto &entry : kInitRegs) {
      const auto rb = ReadRegister(entry.reg);
      if (!rb) {
        return std::unexpected(rb.error());
      }
      if (*rb != entry.value) {
        return std::unexpected(Pcm5122Error::kReadbackMismatch);
      }
    }

    constexpr uint8_t initial_vol = DbToRegister(kInitialVolumeDb);
    if (const auto res =
            WriteRegisterPage(kPageZero, Pcm5122Reg::kVolLeft, initial_vol);
        !res) {
      return res;
    }

    last_volume_reg_ = initial_vol;
    initialized_ = true;
    return {};
  }

  /// @brief Updates the PCM5122 digital volume register (Page 0, kVolLeft).
  [[nodiscard]] std::expected<void, Pcm5122Error>
  SetVolume(uint8_t reg_val) noexcept {
    if (!initialized_) {
      return std::unexpected(Pcm5122Error::kNotInitialized);
    }
    if (!spi_bus_.IsReady()) {
      return std::unexpected(Pcm5122Error::kBusNotReady);
    }
    if (const auto res =
            WriteRegisterPage(kPageZero, Pcm5122Reg::kVolLeft, reg_val);
        !res) {
      return res;
    }
    last_volume_reg_ = reg_val;
    return {};
  }

  /// @brief Mutes the PCM5122 digital volume (0xFF).
  [[nodiscard]] std::expected<void, Pcm5122Error> Mute() noexcept {
    return SetVolume(kVolumeMuteReg);
  }

  /// @brief Marks the DAC uninitialized so rails resume triggers SPI re-init.
  void MarkUninitialized() noexcept {
    initialized_ = false;
    last_volume_reg_ = kVolumeMuteReg;
  }

  [[nodiscard]] bool IsInitialized() const noexcept { return initialized_; }

  [[nodiscard]] uint8_t GetLastVolumeRegister() const noexcept {
    return last_volume_reg_;
  }

private:
  [[nodiscard]] static constexpr Pcm5122Error
  MapSpiError(pal::SpiError err) noexcept {
    switch (err) {
    case pal::SpiError::kTimeout:
      return Pcm5122Error::kSpiTimeout;
    case pal::SpiError::kNotReady:
      return Pcm5122Error::kBusNotReady;
    default:
      return Pcm5122Error::kSpiBusError;
    }
  }

  [[nodiscard]] static constexpr uint8_t
  EncodeSpiAddress(Pcm5122Reg reg, bool is_read) noexcept {
    const auto base =
        static_cast<uint8_t>((std::to_underlying(reg) & kSpiRegAddrMask) << 1U);
    return is_read ? static_cast<uint8_t>(base | kSpiReadBit) : base;
  }

  [[nodiscard]] std::expected<void, Pcm5122Error>
  WriteRegister(Pcm5122Reg reg, uint8_t value) noexcept {
    const std::array<uint8_t, 2> tx{
        EncodeSpiAddress(reg, false),
        value,
    };
    return spi_bus_
        .Transmit(std::span<const uint8_t>{tx}, pal::kDefaultSpiTimeoutMs)
        .transform_error(MapSpiError);
  }

  [[nodiscard]] std::expected<uint8_t, Pcm5122Error>
  ReadRegister(Pcm5122Reg reg) noexcept {
    const std::array<uint8_t, 2> tx{
        EncodeSpiAddress(reg, true),
        kSpiDummyByte,
    };
    std::array<uint8_t, 2> rx{};
    return spi_bus_
        .TransmitReceive(std::span<const uint8_t>{tx}, std::span<uint8_t>{rx},
                         pal::kDefaultSpiTimeoutMs)
        .transform_error(MapSpiError)
        .transform([&rx]() noexcept { return rx[1]; });
  }

  [[nodiscard]] CLAK2_AXI_COLD std::expected<void, Pcm5122Error>
  WriteRegisterPage(uint8_t page, Pcm5122Reg reg, uint8_t value) noexcept {
    return WriteRegister(Pcm5122Reg::kPageSelect, page)
        .and_then([this, reg, value]() noexcept {
          return WriteRegister(reg, value);
        });
  }

  TSpiBus &spi_bus_;
  TTimer &timer_;
  bool initialized_{false};
  uint8_t last_volume_reg_{kVolumeMuteReg};
};

} // namespace clak2::drv
