# CLAK2 Firmware Agent Guidelines & Project Instructions

## Project Overview

Embedded **C++23** bare-metal firmware for **CLAK2 (`dac_stm32h7b`)** on **STM32H7B0VBT6** (LQFP100, ARM Cortex-M7 @ `122.88 MHz`, `VOS2`, LDO-only `PWR_CR3_LDOEN`, `128 KB` internal Flash, `16 KB` I-Cache + `16 KB` D-Cache, MPU): a composite UAC1 Full-Speed + WebUSB Vendor Bulk USB DAC with `PCM5122PWR` (`SPI2` control, `SAI2_Block_A` Master TX + `DMA1_Stream1`), 4-stage `DspPipeline`, internal Bank 1 `FLASH_NVM` preset persistence, `OPAMP1`/`ADC1`/`TIM6` potentiometer volume (superloop-only), `COMP1`/`COMP2` + `DTS` latched fault protection, and `IWDG1`.

## Core Architectural & Hardware Constraints

1. **Zero Heap, Single-Precision FPU & Safe Math** *(Enforced by `./scripts/verify_compliance.sh`)*:
   - Dynamic allocation (`new`, `delete`, `malloc`, `free`, `std::vector`, `std::string`, `std::unique_ptr`, `std::shared_ptr`), runtime `double` / unsuffixed float literals (`1.0`), `-ffast-math` / `[[gnu::optimize("Ofast")]]`, and CMSIS-DSP biquads (`arm_biquad_cascade`) are strictly forbidden.
   - Use static allocations (`std::array`, `std::span`, `constinit` on mutable statics), `float` literals (`1.0f`), single-precision `<cmath>`, safe hardware-FPU flags (`-fno-math-errno -fno-trapping-math -ffp-contract=fast`), and bitwise `clak2::dsp::fast_math` (`is_finite`, `is_nan`, `sanitize_non_finite`).
2. **STM32H7B0 Memory Map, Bus Matrix, Caches & MPU**:
   - **Boot Order (RM0455)**: `ExitRun0Mode()` (`PWR_CR3_LDOEN`, poll `PWR_CSR1_ACTVOSRDY`) **MUST** run before any RAM write. Enable `RCC->AHB2ENR |= AHBSRAM1EN | AHBSRAM2EN` (+ readback + `__DSB()`) **before** zeroing `.dma_buffers`. Configure the **MPU once before enabling I-Cache/D-Cache** (zero-initialized structs; never mutate live cache attributes after `SCB_EnableDCache()` without clean/invalidate).
   - **Flash (`0x08000000`, `128 KB`)**: `112 KB` app partition (Sectors 0–13, MPU Region 1 `PRIV_RO`) + `16 KB` `FLASH_NVM` (Sectors 14–15 @ `0x0801C000`, MPU Region 7 Normal Non-Cacheable RW `XN`). Zero Flash fetches occur after boot.
   - **ITCM (`0x00000000`, `64 KB`)**: `1 KB` `.itcm_vector` (`SCB->VTOR = 0x00000000`) + `.itcm_text` hot ISR/DSP code (`COMP_IRQHandler` `< 1 us`, `DMA1_Stream1_IRQHandler`). No DMA master access.
   - **DTCM (`0x20000000`, `128 KB`)**: CPU-private, zero-wait, **NO DMA1/2 or OTG_HS DMA access**. `0x20000000..0x200003FF` (`1 KB` MPU `NO_ACCESS` stack guard replacing Cortex-M33 `MSPLIM`), `0x20000400..0x200023FF` (`8 KB` Main Stack), `.data`/`.bss`/`ep_out_sw_buf`, `8 KB` `DTCM_RO` (`.rodata` @ `0x2001C000`), `64 B` `.noinit` fault diagnostics (`0x2001FDC0`), `512 B` `DTCM_EMERGENCY` fault stack (`0x2001FE00`).
   - **AXI SRAM (`0x24000000`, `1 MB`)**: Bottom `64 KB` `AXISRAM_RX` (`.axi_text` cold non-ISR code, MPU Region 5 `PRIV_RO` Exec); remaining `960 KB` D-Cached WBWA (`TEX=1, C=1, B=1, S=0`), CPU-only large buffers.
   - **AHB SRAM1+2 (`0x30000000`, `128 KB`)**: Normal Non-Cacheable (`TEX=1, C=0, B=0, S=0`, `XN`), holds `alignas(32)` `.dma_buffers` (`g_sai_circular_dma_buffer`, `g_adc_dma_sample`).
   - **USB Supply & Mode**: Keep `PWR_CR3_USBREGEN = 0`, set `PWR_CR3_USB33DEN = 1`, and poll `PWR_CR3_USB33RDY` before USB init. Run `USB_OTG_HS` embedded FS PHY (`PA11`/`PA12` **`AF10`**) in **UAC1 Full-Speed DWC2 Slave/FIFO mode** (`CFG_TUD_DWC2_SLAVE_ENABLE=1`, `CFG_TUD_DWC2_DMA_ENABLE=0`).
3. **Drivers, Namespaces & One-Way Layer DAG (`RULE-DAG-01`)**:
   - **STM32 Low-Layer (`stm32h7xx_ll_*.h`) + minimal CMSIS registers** for peripherals without H7 LL headers (`SAI2_Block_A`, `DTS`, `IWDG1`). STM32 HAL is forbidden in new firmware.
   - **Root namespace `clak2`**: `pal` (portable concepts/engines/locks/timers) -> (`bsp`, `dsp`, `drv`, `pwr`, `target::stm32h7`) -> `svc` -> `usb` / `app`. Lower layers (`pal/`) never `#include` higher or target layers.
4. **C++23 Idioms & Hardware Safety Contracts**:
   - Explicit single-load/single-store on `volatile` MMIO (`RULE-VOLATILE-01`); Rule-of-Zero uncopyable/immovable hardware drivers (`RULE-ROZ-01`); `if constexpr (kIsArmTarget)` in function bodies with `#if CLAK2_ARM_TARGET` (`RULE-GUARD-01`, defined once in `inc/clak2/platform.hpp`) reserved strictly for vendor `#include`s/ABI/MMIO; ARM `.cpp` `static_assert` parity for host-visible CMSIS/LL constants (`RULE-PARITY-01`).
   - Current v2.1 scope: 4-stage `DspPipeline` (`DcBlocker` → 10-band Cytomic/ZDF `SvfEq<10>` → BS2B/ITD crossfeed → `SoftClipper`), composite WebUSB Vendor Bulk control, and internal Bank 1 `FLASH_NVM` single-preset persistence (no 8192-tap FFT convolution, no external I2C EEPROM).
   - Normative specs live in `docs/reqs.md`; architecture & concurrency invariants live in `docs/architecture_map.md`.

## Strict TDD & 5-Layer Verification

1. **TDD Cycle**: Design C++23 header in `inc/clak2/...` -> write failing Google Tests in `test/...` -> implement `src/...` -> pass `ctest --preset host-tests` & `ctest --preset host-sanitizers` -> pass `./scripts/verify_compliance.sh`.
2. **NVIC Priority Hierarchy (`BASEPRI = 0x10` keeps Priority 0 unmasked)**:
   - **Prio 0**: `COMP_IRQn` (ITCM `< 1 us`: `RAIL_EN=0`, `DAC_XSMT=0`, atomic `kRailFault`).
   - **Prio 1**: `OTG_HS_IRQn` (explicitly set before `tusb_init()`; no float/DSP in ISR).
   - **Prio 2**: `DMA1_Stream1_IRQn` (`SAI2_A` half/full) + `SAI2_IRQn` (error recovery).
   - **Prio 3**: `DTS_IRQn` (latched `kThermalFault` + `RAIL_EN=0`, `DAC_XSMT=0`).
   - **Prio 4**: `SysTick_IRQn` (1 ms lock-free monotonic tick).
   - **Prio 5**: `DMA1_Stream0_IRQn` (`ADC1` flag/error only — volume taper & `SPI2` run strictly in superloop).
