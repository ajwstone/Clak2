#pragma once

#include <cstdint>

#include "clak2/common.hpp"

/// @file board_config.hpp
/// @brief CLAK2 PCB1 clock-tree factors, peripheral frequencies, rail
/// thresholds, and settle timings.

namespace clak2::bsp {

// Board hardware revision identification (CLAK2 STM32H7B0VBT6 PCB1).
inline constexpr uint32_t kBoardRevisionMajor = 2U;
inline constexpr uint32_t kBoardRevisionMinor = 0U;

/// @brief External active CMOS oscillator frequency on PH0-OSC_IN (HSE_BYPASS).
inline constexpr uint32_t kHseFrequencyHz = 12'288'000U;

// PLL1 factors (VCO1 = 491.52 MHz, VCIRANGE_3, VCOWIDE).
inline constexpr uint32_t kPll1M = 1U;
inline constexpr uint32_t kPll1N = 40U;
inline constexpr uint32_t kPll1P = 4U;
inline constexpr uint32_t kPll1Q = 10U;
inline constexpr uint32_t kPll1R = 10U;

// PLL3 factors (VCO3 = 384.00 MHz, VCIRANGE_1, VCOWIDE).
inline constexpr uint32_t kPll3M = 4U;
inline constexpr uint32_t kPll3N = 125U;
inline constexpr uint32_t kPll3P = 8U;
inline constexpr uint32_t kPll3Q = 8U;
inline constexpr uint32_t kPll3R = 8U;

// Derived core, bus, and peripheral clock frequencies.
inline constexpr uint32_t kSysClkFrequencyHz = 122'880'000U;
inline constexpr uint32_t kApbFrequencyHz = 61'440'000U;
inline constexpr uint32_t kSaiKernelClockHz = 49'152'000U;
inline constexpr uint32_t kSaiMclk48kHz = 12'288'000U; ///< 256 * 48 kHz.
inline constexpr uint32_t kSaiBclk48kHz = 3'072'000U;  ///< 64 * 48 kHz.
inline constexpr uint32_t kSaiMclk96kHz = 24'576'000U; ///< 256 * 96 kHz.
inline constexpr uint32_t kSaiBclk96kHz = 6'144'000U;  ///< 64 * 96 kHz.
inline constexpr uint32_t kUsbClockHz = 48'000'000U;
inline constexpr uint32_t kSpi2KernelClockHz = 48'000'000U;
inline constexpr uint32_t kSpi2SckHz = 1'500'000U;
inline constexpr uint32_t kAdcClockHz = 6'000'000U;
inline constexpr uint32_t kLpuart1KernelClockHz = 48'000'000U;
inline constexpr uint32_t kLpuart1BaudRate = 115'200U;
inline constexpr uint32_t kTim6TriggerHz = 100U;

/// @brief Flash wait states for 122.88 MHz under VOS2 (RM0455 Table 16).
inline constexpr uint32_t kFlashLatency = 3U;

// Analog rail monitor & LED DAC reference constants.
inline constexpr uint32_t kDac1RailThresholdCode = 1042U;
inline constexpr uint32_t kDac2LedFullScale = 4095U;

// DTS thermal fault thresholds (Celsius).
inline constexpr int32_t kDtsOverTempCelsius = 85;
inline constexpr int32_t kDtsUnderTempCelsius = -10;

// Non-blocking TPS65131 rail sequencing settle intervals [REQ-PWR-02].
inline constexpr uint32_t kRailPwrSvSettleMs = 100U;
inline constexpr uint32_t kRailEnSettleMs = 250U;

// Compile-time clock-tree invariants.
static_assert((kHseFrequencyHz / kPll1M) * kPll1N / kPll1P ==
                  kSysClkFrequencyHz,
              "PLL1_P must yield exactly 122.88 MHz SYSCLK");
static_assert((kHseFrequencyHz / kPll1M) * kPll1N / kPll1Q == kSaiKernelClockHz,
              "PLL1_Q must yield exactly 49.152 MHz SAI2_A kernel clock");
static_assert(kSaiKernelClockHz <= 80'000'000U,
              "SAI2_A kernel clock must not exceed 80 MHz in VOS2");
static_assert(kSaiKernelClockHz / (kAudioSampleRate48k * 256U) == 4U,
              "SAI2_A MCKDIV must equal 4 (even) for 48 kHz");
static_assert(kSaiKernelClockHz / (kAudioSampleRate96k * 256U) == 2U,
              "SAI2_A MCKDIV must equal 2 (even) for 96 kHz");
static_assert(kSysClkFrequencyHz / 2U == kApbFrequencyHz,
              "APB1..4 must run at SYSCLK / 2 (61.44 MHz)");
static_assert((kHseFrequencyHz / kPll3M) * kPll3N / kPll3P ==
                  kSpi2KernelClockHz,
              "PLL3_P must yield exactly 48.00 MHz SPI2 clock");
static_assert((kHseFrequencyHz / kPll3M) * kPll3N / kPll3Q == kUsbClockHz,
              "PLL3_Q must yield exactly 48.00 MHz USB clock");
static_assert(((kHseFrequencyHz / kPll3M) * kPll3N / kPll3R) / 4U / 2U ==
                  kAdcClockHz,
              "PLL3_R / 4 / 2 must yield exactly 6.00 MHz ADC1 analog clock");
static_assert(kSaiMclk48kHz == 256U * kAudioSampleRate48k,
              "SAI2 MCLK must equal 256 * 48 kHz (12.288 MHz)");
static_assert(kSaiBclk48kHz == 64U * kAudioSampleRate48k,
              "SAI2 BCLK must equal 64 * 48 kHz (3.072 MHz)");
static_assert(kSaiMclk96kHz == 256U * kAudioSampleRate96k,
              "SAI2 MCLK must equal 256 * 96 kHz (24.576 MHz)");
static_assert(kSaiBclk96kHz == 64U * kAudioSampleRate96k,
              "SAI2 BCLK must equal 64 * 96 kHz (6.144 MHz)");
static_assert(kSpi2KernelClockHz / 32U == kSpi2SckHz,
              "SPI2 prescaler /32 must yield 1.5 Mbps SCK");
static_assert(kLpuart1KernelClockHz == kUsbClockHz,
              "LPUART1 and USB must share 48.00 MHz PLL3_Q clock");
static_assert(((256ULL * kLpuart1KernelClockHz) / kLpuart1BaudRate) >=
                      0x300ULL &&
                  ((256ULL * kLpuart1KernelClockHz) / kLpuart1BaudRate) <=
                      0xFFFFFULL,
              "LPUART1 BRR must fit within valid 20-bit hardware range");

} // namespace clak2::bsp
