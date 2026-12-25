#pragma once

#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>

/// @file common.hpp
/// @brief Core system-wide constants, audio primitives, and minimal v1
/// PowerState FSM enums for CLAK2 (STM32H7B0VBT6).

namespace clak2 {

/// @brief USB Audio Class 1 supported sample rates (48 kHz and 96 kHz).
inline constexpr uint32_t kAudioSampleRate48k = 48'000U;
inline constexpr uint32_t kAudioSampleRate96k = 96'000U;
/// @brief Number of audio channels (Stereo).
inline constexpr size_t kAudioChannels = 2U;
/// @brief Main DTCM stack size in bytes (protected by 1 KB MPU guard below).
inline constexpr size_t kMaxStackBytes = 8'192U;

// ===========================================================================
// Memory Architecture & Cache Topology Specification (STM32H7B0 / Cortex-M7)
// ===========================================================================
// The STM32H7B0VBT6 incorporates a 16 KB L1 Instruction Cache and a 16 KB L1
// Data Cache (32-byte cache lines). DMA1, DMA2, and USB_OTG_HS DMA CANNOT
// master DTCM (0x20000000) or ITCM (0x00000000). All DMA1 audio/ADC buffers
// MUST be placed in `.dma_buffers` (AHB SRAM1+2 @ 0x30000000), configured as
// Normal Non-Cacheable (TEX=1, C=0, B=0, S=0, XN=1) via MPU Region 4 before
// enabling caches, and clocked via RCC->AHB2ENR (AHBSRAM1EN | AHBSRAM2EN)
// after ExitRun0Mode().
// ===========================================================================

/// @brief Fixed-point Q1.31 audio sample type.
using SampleQ31 = int32_t;

/// @brief 8-byte aligned stereo floating-point audio frame (Left, Right).
struct alignas(8) StereoFrame {
  float l{0.0f};
  float r{0.0f};

  [[nodiscard]] constexpr bool
  operator==(const StereoFrame &) const noexcept = default;
};

static_assert(sizeof(StereoFrame) == 8, "StereoFrame must be 8 bytes");
static_assert(alignof(StereoFrame) == 8,
              "StereoFrame must be 8-byte aligned for Cortex-M7");

// SAI2_A Circular DMA Buffer dimensions (192 stereo frames = 384 SampleQ31 =
// 1536 bytes). Provides clean integer half-buffer slices (96 frames per half:
// 2.0 ms @ 48 kHz, 1.0 ms @ 96 kHz) and exact 32-byte cache-line alignment
// (1536 % 32 == 0).
inline constexpr size_t kSaiDmaBufferStereoFrames = 192U;
inline constexpr size_t kSaiDmaHalfStereoFrames =
    kSaiDmaBufferStereoFrames / 2U; // 96.
inline constexpr size_t kSaiDmaBufferSamples =
    kSaiDmaBufferStereoFrames * kAudioChannels;                         // 384.
inline constexpr size_t kSaiDmaHalfSamples = kSaiDmaBufferSamples / 2U; // 192.
inline constexpr size_t kSaiDmaBufferBytes =
    kSaiDmaBufferSamples * sizeof(SampleQ31); // 1536.

static_assert(kSaiDmaHalfStereoFrames * 2U == kSaiDmaBufferStereoFrames,
              "SAI DMA buffer frames must split evenly into two halves");
static_assert(kSaiDmaBufferSamples % 2U == 0U,
              "SAI DMA buffer samples must be a multiple of stereo channels");
static_assert(kSaiDmaBufferBytes % 32U == 0U,
              "SAI DMA buffer bytes must be a multiple of 32-byte cache line");

/// @brief Supported USB audio format bit depths.
enum class AudioFormat : uint8_t {
  kPcm16Bit = 0,
  kPcm24BitPacked = 1,
};

/// @brief Minimal v1 System Power State Machine states [REQ-PWR-01].
enum class PowerState : uint8_t {
  kBoot = 0,
  kRailsStabilizing = 1,
  kSystemReady = 2,
  kStreamingPlaying = 3,
  kRailFault = 4,
  kThermalFault = 5,
};

/// @brief Returns true when analog rails have stabilized and DAC/volume
/// control are permitted (kSystemReady or kStreamingPlaying).
[[nodiscard]] constexpr bool IsRailsOperational(PowerState state) noexcept {
  return state == PowerState::kSystemReady ||
         state == PowerState::kStreamingPlaying;
}

/// @brief Returns true when a latched hardware fault has disabled rails/mute.
[[nodiscard]] constexpr bool IsFaultState(PowerState state) noexcept {
  return state == PowerState::kRailFault || state == PowerState::kThermalFault;
}

/// @brief Returns true only when active audio playback and XSMT unmute are
/// permitted.
[[nodiscard]] constexpr bool IsAudioPermitted(PowerState state) noexcept {
  return state == PowerState::kStreamingPlaying;
}

/// @brief Adds `step` to `current`, saturating cleanly at `limit` without
/// unsigned integer wrap-around.
[[nodiscard]] constexpr uint32_t
SaturatingAddClamped(uint32_t current, uint32_t step, uint32_t limit) noexcept {
  if (step >= limit || current >= limit - step) {
    return limit;
  }
  return current + step;
}

static_assert(std::endian::native == std::endian::little,
              "CLAK2 architecture requires Little-Endian byte order");
static_assert(sizeof(PowerState) == 1, "PowerState must be 1 byte");
static_assert(sizeof(AudioFormat) == 1, "AudioFormat must be 1 byte");

template <typename T>
concept IsStdSpan =
    requires {
      typename T::element_type;
      { T::extent } -> std::convertible_to<size_t>;
    } && std::same_as<std::remove_cv_t<T>,
                      std::span<typename T::element_type, T::extent>>;

/// @brief Safely obtains a read-only static-extent span of bytes from a
/// trivially copyable standard-layout object (excluding std::span descriptors).
template <typename T>
  requires(!IsStdSpan<T>)
[[nodiscard]] inline std::span<const uint8_t, sizeof(T)>
as_u8_span(const T &obj) noexcept {
  static_assert(std::is_trivially_copyable_v<T>,
                "T must be trivially copyable");
  static_assert(std::is_standard_layout_v<T>, "T must be standard layout");
  return std::span<const uint8_t, sizeof(T)>{
      reinterpret_cast<const uint8_t *>(&obj), sizeof(T)};
}

/// @brief Safely obtains a read-only span of bytes over the elements of a
/// std::span, preserving static byte extent when Extent is known.
template <typename E, size_t Extent>
[[nodiscard]] inline auto as_u8_span(std::span<E, Extent> s) noexcept {
  using Elem = std::remove_cv_t<E>;
  static_assert(std::is_trivially_copyable_v<Elem>,
                "Element type must be trivially copyable");
  static_assert(std::is_standard_layout_v<Elem>,
                "Element type must be standard layout");
  constexpr size_t kByteExtent = (Extent == std::dynamic_extent)
                                     ? std::dynamic_extent
                                     : (Extent * sizeof(Elem));
  return std::span<const uint8_t, kByteExtent>{
      reinterpret_cast<const uint8_t *>(s.data()), s.size_bytes()};
}

/// @brief Safely obtains a writable static-extent span of bytes from a
/// trivially copyable standard-layout object (excluding std::span descriptors).
template <typename T>
  requires(!IsStdSpan<T> && !std::is_const_v<T>)
[[nodiscard]] inline std::span<uint8_t, sizeof(T)>
as_writable_u8_span(T &obj) noexcept {
  static_assert(std::is_trivially_copyable_v<T>,
                "T must be trivially copyable");
  static_assert(std::is_standard_layout_v<T>, "T must be standard layout");
  return std::span<uint8_t, sizeof(T)>{reinterpret_cast<uint8_t *>(&obj),
                                       sizeof(T)};
}

/// @brief Safely obtains a writable span of bytes over the elements of a
/// mutable std::span, preserving static byte extent when Extent is known.
template <typename E, size_t Extent>
  requires(!std::is_const_v<E>)
[[nodiscard]] inline auto as_writable_u8_span(std::span<E, Extent> s) noexcept {
  static_assert(std::is_trivially_copyable_v<E>,
                "Element type must be trivially copyable");
  static_assert(std::is_standard_layout_v<E>,
                "Element type must be standard layout");
  constexpr size_t kByteExtent = (Extent == std::dynamic_extent)
                                     ? std::dynamic_extent
                                     : (Extent * sizeof(E));
  return std::span<uint8_t, kByteExtent>{reinterpret_cast<uint8_t *>(s.data()),
                                         s.size_bytes()};
}

} // namespace clak2
