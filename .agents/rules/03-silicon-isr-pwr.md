---
trigger: glob
description: Layer 3 Cortex-M7 boot ordering, MPU, caches, DMA bus matrix, PCM5122 SPI2, SAI2_A, and COMP/DTS fault rules on STM32H7B0VBT6.
globs: firmware/inc/clak2/target/**, firmware/src/target/**, firmware/inc/clak2/pwr/**, firmware/src/pwr/**, firmware/inc/clak2/drv/**, firmware/src/drv/**, firmware/inc/clak2/bsp/**, inc/clak2/target/**, src/target/**, inc/clak2/pwr/**, src/pwr/**, inc/clak2/drv/**, src/drv/**, inc/clak2/bsp/**
---

# Layer 3: STM32H7B0 Silicon Lifecycle, Cache/MPU & ISR Safety

1. **`Run*` Mode & AHB SRAM Clocking**: `ExitRun0Mode()` (`PWR_CR3_LDOEN`, poll `PWR_CSR1_ACTVOSRDY`) MUST execute before ANY RAM write. Enable `RCC->AHB2ENR |= AHBSRAM1EN | AHBSRAM2EN` + readback + `__DSB()` before zeroing `.dma_buffers` (`0x30000000`).
2. **MPU Before Caches**: Zero-initialize `MPU_Region_InitTypeDef` for every region. Configure all 5 MPU regions (including `1 KB` `NO_ACCESS` DTCM stack guard at `0x20000000` and Normal Non-Cacheable `0x30000000`, `TEX=1, C=0, B=0, S=0`) strictly BEFORE calling `SCB_EnableICache()` / `SCB_EnableDCache()`. Never mutate live cacheability attributes while D-Cache is enabled without clean/invalidate.
3. **DMA Bus Matrix**: `DMA1`, `DMA2`, and `USB_OTG_HS` DMA CANNOT access `DTCM` (`0x20000000`) or `ITCM` (`0x00000000`). All `DMA1` buffers (`g_sai_circular_dma_buffer`, `g_adc_dma_sample`) MUST carry `CLAK2_DMA_BUFFER` (`.dma_buffers` in `0x30000000`, `alignas(32)`).
4. **Power Sequencing & Minimal Fault Latch**: Assert `RAIL_PWR_SV = 0` (`100 ms`), then `RAIL_EN = 1` (`250 ms`) non-blockingly before initializing `PCM5122` over `SPI2` or arming `COMP1`/`COMP2`. `COMP_IRQHandler` (ITCM, Priority 0, never masked by `BASEPRI = 0x10`) pulls `RAIL_EN = 0` and `DAC_XSMT = 0` in `< 1 us` and atomically latches `kRailFault`. `DTS_IRQHandler` (Priority 3) pulls `RAIL_EN = 0` and `DAC_XSMT = 0` and atomically latches `kThermalFault`.
5. **Bounded `SPI2` & Superloop Volume**: Never call blocking `SPI2` (or `HAL_MAX_DELAY`) from any ISR. Volume taper and `SPI2` writes execute strictly in the superloop with bounded timeouts.
6. **ISR Error Clearing & `SAI2` Stop Order**: Clear all DMA/SAI error flags (`TEIF`, `DMEIF`, `FEIF`, `OVRUDR`, `WCKCFG`) to prevent interrupt storms. On `SAI2_A` stop, disable `SAI` before disabling DMA requests.
7. **USB Supply & Pin AF**: Keep `PWR_CR3_USBREGEN = 0`, set `PWR_CR3_USB33DEN = 1`, poll `PWR_CR3_USB33RDY`, and configure `PA11`/`PA12` with `AF10` before `tusb_init()`.
