#pragma once

#include <cstdint>

/// @file dma_mapping.hpp
/// @brief STM32H7B0 DMA1 stream assignments and DMAMUX1 peripheral request IDs
/// for CLAK2.

namespace clak2::bsp::dma {

// DMA1 stream assignments for CLAK2 STM32H7B0VBT6 PCB1.
inline constexpr uint32_t kAdc1Stream = 0U;
inline constexpr uint32_t kSai2AStream = 1U;

// STM32H7B0 DMAMUX1 peripheral request IDs (verified against
// firmware/ext/stm32h7xx-hal-driver/Inc/stm32h7xx_ll_dmamux.h).
inline constexpr uint32_t kDmamux1ReqAdc1 = 9U;
inline constexpr uint32_t kDmamux1ReqSpi2Rx = 39U;
inline constexpr uint32_t kDmamux1ReqSpi2Tx = 40U;
inline constexpr uint32_t kDmamux1ReqSai2A = 89U;

} // namespace clak2::bsp::dma
