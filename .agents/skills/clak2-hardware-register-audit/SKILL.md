---
name: clak2-hardware-register-audit
description: Reference manual for auditing STM32H7B0VBT6 Low-Layer (LL) registers, DMA1/DMAMUX1 streams, NVIC priorities, BASEPRI/WFE locking, PCM5122 SPI2 sequences, SAI2_A timing, and TinyUSB 0.21.0 DWC2 quirks (Layers 3 & 4).
---
# CLAK2 Hardware Register & Peripheral Protocol Audit (Layers 3 & 4)

## 0. Authoritative Hardware PDF & Silicon Errata Oracle (`firmware/scripts/query_hardware_docs.py`)
Never rely on LLM memory when verifying STM32H7B0VBT6 registers (`RM0455`), electrical limits (`DS13196`), Cortex-M7 rules (`PM0253`), or analog parts (`PCM5122`, `OPA1622`, `TPS65131`, `TPS7A8300`), and **never** call `read_file` directly on `*.pdf` files (blocked by `.agents/hooks.json`). Query the indexed SQLite `FTS5` database (`firmware/.cache/hw_docs.sqlite`, manifest in `hardware/reference/manifest.json`) with bounded slices:
- `python3 firmware/scripts/query_hardware_docs.py list` — List indexed documents, revisions, and page counts.
- `python3 firmware/scripts/query_hardware_docs.py toc RM0455 "USB"` — Find section numbers and PDF pages.
- `python3 firmware/scripts/query_hardware_docs.py search "SGONAK GONAKEFF" --doc RM0455` — Top BM25 snippets with `[DOC p.N | §Section]` citations.
- `python3 firmware/scripts/query_hardware_docs.py page DS13196 90 --span 2` — Read `1..2` layout-preserved pages.
- `python3 firmware/scripts/query_hardware_docs.py render RM0455 2674` — Render a single timing/register diagram page to PNG.

## 1. NVIC Preemption Hierarchy (4 Preemption Bits, 0 Sub-Priority) & `BASEPRI` Rules
| Priority | Enum Name | IRQ / Peripheral | Mandatory Audit Requirement |
| :--- | :--- | :--- | :--- |
| **0 (Highest)** | `kCompFault` | `COMP_IRQHandler` (`COMP1`/`COMP2`, EXTI lines 20/21, ITCM-resident) | Pulls `RAIL_EN` (`PE2`) and `DAC_XSMT` (`PD9`) LOW in `< 1 us` via atomic `BSRR`, disarms comparators, and CAS-latches `PowerState::kRailFault`. Never masked by `BASEPRI`. |
| **1** | `kUsbOtgHs` | `OTG_HS_IRQHandler` (`PA11`/`PA12` `AF10`) | Explicitly set **before** `tusb_init()`. TinyUSB DWC2 Slave/FIFO ISR; zero float/DSP/SPI. |
| **2** | `kSaiAudioDma` / `kSaiError` | `DMA1_Stream1_IRQHandler` (`DMAMUX1` req 89) & `SAI2_IRQHandler` | Circular `192` stereo frames (`1536 B`, `96` frames/half: `2.0 ms @ 48 kHz`, `1.0 ms @ 96 kHz`). Processes `SimpleDspPipeline` + direct `ep_out_ff` reads under `ScopedUsbBasepriLock` (`BASEPRI = 0x10`). Must clear `HT`/`TC`/`TE`/`DME`/`FE`. |
| **3** | `kDtsThermal` | `DTS_IRQHandler` | Pulls `RAIL_EN = 0` & `DAC_XSMT = 0`, disables DTS IRQs, and CAS-latches `PowerState::kThermalFault`. |
| **4** | `kSysTick` | `SysTick_Handler` (`1 ms`) | Lock-free `1 ms` monotonic counter. |
| **5** | `kAdcDma` | `DMA1_Stream0_IRQHandler` (`DMAMUX1` req 9) | Clears `ADC1` DMA flags/errors only; volume taper and bounded `SPI2` writes run strictly in superloop. |
| **6 (reserved)** | — | `LPUART1` | Non-blocking TX telemetry (`PB6`/`PB7` `AF8`, `115200 8N1`) is strictly superloop-polled; no IRQ enabled. |

- **Dual-Lock Order**: Outer `DMA1_Stream1` (Prio 2) -> inner `OTG_HS` (Prio 1) via `ScopedUsbBasepriLock` (`BASEPRI = 0x10`).
- **`tud_task()` Lock**: Superloop MUST run `tud_task()` under `ScopedSaiDmaBasepriLock` (`BASEPRI = 0x20`), masking `DMA1_Stream1` (Prio 2) while leaving `OTG_HS_IRQn` (Prio 1) and `COMP_IRQn` (Prio 0) unmasked. Zero `SPI2` transactions inside `tud_task()`.
- **Sleep Contract (`EnterSleepIfIdle()`)**: Check idle + `!tud_task_event_ready()` under `BASEPRI = 0x10`, release `BASEPRI = 0`, then execute `__WFE()` (never `__WFI()` under non-zero `BASEPRI`).

## 2. Boot, Memory Domains, Clocks, MPU & Fault Setup (`[REQ-BOOT-01..03]`, `[REQ-CLK-01..03]`)
- `Reset_Handler` (naked) executes `ExitRun0Mode()` (`PWR_CR3_LDOEN = 1`, clear SMPS/BYPASS bits, poll `PWR_CSR1_ACTVOSRDY`) strictly in registers **before** any RAM or stack write.
- Enable `RCC->AHB2ENR |= AHBSRAM1EN | AHBSRAM2EN` + readback + `__DSB()` **before** zeroing `.dma_buffers` (`0x30000000`).
- Configure 5-region MPU (`0x00000000` 4 GB hole guard `SRD=0x87`, Flash `128 KB` WT RO, `1 KB` DTCM stack guard `0x20000000` `NO_ACCESS`, `1 MB` AXI SRAM WBWA, `128 KB` AHB SRAM1+2 Non-Cacheable `TEX=1, C=0, B=0, S=0, XN=1`) **strictly before** `SCB_EnableICache()` / `SCB_EnableDCache()`.
- Enable `SCB_SHCSR_BUSFAULTENA_Msk | SCB_SHCSR_USGFAULTENA_Msk` (`SCB->SHCSR = 0x00070000` with `MEMFAULTENA` from `ARM_MPU_Enable`) so faults report exact `FaultKind` in `.noinit` `g_fault_diag` (`0x2001FDC0`, `64 B`) using `512 B` `EMERGENCY_RAM` stack.
- Clock tree: `12.288 MHz` HSE bypass (`PH0`) -> `PLL1` (`M=1, N=40, VCO=491.52 MHz, P=4 -> 122.88 MHz SYSCLK VOS2, FLASH_LATENCY_3 | WRHIGHFREQ_0, APB1..4 = 61.44 MHz, Q=10 -> 49.152 MHz SAI2_A <= 80 MHz VOS2 limit`); `PLL3` (`M=4, N=125, VCO=384.00 MHz, P=Q=R=8 -> 48.000 MHz` for `SPI2`, `USB_OTG_HS`, `LPUART1`, `ADC1 / 4 = 12 MHz`).
- Relocate `.itcm_vector` (`SCB->VTOR = 0`) and all runtime `.text` into zero-wait `64 KB` ITCM; keep `startup.cpp` in `.boot_text` in Flash.

## 3. Peripheral Register Contracts
- **`PCM5122PWR` (`U17`) over `SPI2`** (`PB12..15`, `AF5`, Mode 1 `CPOL=0/CPHA=1`, `/32` = `1.5 Mbps`, bounded timeout, superloop-only): Init requires rails settled (`RAIL_PWR_SV=0` `100 ms` + `RAIL_EN=1` `250 ms`), software standby/reset/wake, writes + readback verifies `0x28 = 0x03`, `0x2B = 0x01`, `0x3C = 0x01`. Volume register `0x3D`: `0x00` (`+24 dB`), `0x30` (`0 dB`), `0xFE` (`-103 dB`), `0xFF` (Mute).
- **`SAI2_Block_A` Master TX** (`PD11..13`, `PE0`, `AF10`): 32-bit I2S, 2 slots, `CKSTR = 1`, `OUTDRIV = 1`, `MCKEN = 1`, even `MCKDIV = 4` (`48 kHz`, `MCLK = 12.288 MHz`) or `MCKDIV = 2` (`96 kHz`, `MCLK = 24.576 MHz`). Always disable `SAIEN` (bounded poll) **before** disabling `DMAEN` or stopping `DMA1_Stream1`.
- **`DMA1_Stream1` (`SAI2_A`, req 89) & `DMA1_Stream0` (`ADC1`, req 9)**: Buffers live exclusively in `.dma_buffers` (`0x30000000`, `alignas(32)`). Always clear `TE`/`DME`/`FE` (plus `HT`/`TC`) flags in ISRs and bound-poll stream disable before reconfiguration.
- **`OPAMP1` + `ADC1_IN4` + `TIM6`**: `OPAMP1` follower (`PB0`), `ADC1` `ASYNC_DIV4 = 12.0 MHz`, `LL_ADC_BOOST_MODE_12MHZ5` (`RM0455 p.1019`), offset calibration, 16-bit, `64x` oversampling `>> 6`, `TIM6` (`PSC=12287, ARR=99` = `100 Hz`) with forced `TIM6->EGR = TIM_EGR_UG`.
- **`COMP1`/`COMP2` & `DTS` & `DAC2` & `IWDG1`**: `DAC1_CH1/2 = 1042` internal references; `COMP1` (`PB2`) / `COMP2` (`PE9`) EXTI 20/21 falling-edge masked until rails stabilize, and **disarmed before lowering `RAIL_EN`** in `EnterLowPowerStandby()`. `DTS` thresholds `+85 °C` (`LITTHD`) / `-10 °C` (`HITTHD`) verified valid before enabling `DTS_IRQn`. `DAC2_CH1` (`PA6`) drives dynamic status LED (`0..4095`). `IWDG1` `500 ms` timeout; halt feeding in latched fault or DMA stall.

## 4. Verified STM32H7B0 & TinyUSB `0.21.0` Quirks
- **DWC2 `SGONAK`/`BOUTNAKEFF` Deadlock (`RM0455 §62.15.6 pp.2674–2675`, `dcd_dwc2.c`)**: `OTG_DCTL.SGONAK = 1` writes a Global OUT NAK word into the RX FIFO; `GONAKEFF` asserts **only after the application pops it** via `RXFLVL`. Masking `OTG_HS_IRQn` during `tud_task()` deadlocks `SET_INTERFACE` / `edpt_disable()`. Always use `ScopedSaiDmaBasepriLock` (`BASEPRI = 0x20`).
- **USB Embedded FS PHY Power (`PWR->CR3`, not `PWR->CSR1`)**: Keep `PWR_CR3_USBREGEN = 0`, set `PWR_CR3_USB33DEN = 1`, poll `PWR_CR3_USB33RDY`, `CFG_TUD_DWC2_SLAVE_ENABLE=1`, `CFG_TUD_DWC2_DMA_ENABLE=0`.
- **TinyUSB `AUDIO_FEEDBACK_METHOD_FIFO_COUNT`**: `audiod_fb_params_prepare()` does **not** initialize `audio->feedback.value`, so `tud_audio_feedback_params_cb()` MUST seed nominal `16.16` feedback (`(sample_freq / 1000) << 16`). `Alt 1` (`S24_3LE`, `96/48 kHz`, `96 kHz` listed first, `wMaxPacketSize=582 B`, `2328 B` DTCM `ep_out_ff`) targets `192` frames (`1152 B`) @ `96 kHz` and `120` frames (`720 B`) @ `48 kHz`; `Alt 2` (`S16_LE`, `48 kHz`, `196 B`) targets `120` frames (`480 B`).
- **`SET_CUR(SAMPLING_FREQ)` Ordering**: Hosts (e.g. Linux ALSA) may send `SET_CUR(SAMPLING_FREQ)` *after* `SET_INTERFACE(1, 1)`; `HandleSetSampleRate()` must re-invoke `on_stream_start` when rate changes during `kAlt24BitPacked` so `SAI2` `MCKDIV` updates.
- **USB Suspend/Resume**: `tud_suspend_cb()` disarms `COMP1/2` before dropping `RAIL_EN`, sets `RAIL_PWR_SV = 1`, stops `ADC1`, and marks `PCM5122` uninitialized (never clearing latched faults); `tud_resume_cb()` / `tud_mount_cb()` re-sequences rails and re-initializes `PCM5122`/`ADC1`.
