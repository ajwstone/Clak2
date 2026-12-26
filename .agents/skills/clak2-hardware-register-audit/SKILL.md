---
name: clak2-hardware-register-audit
description: Reference manual for auditing STM32H7B0VBT6 Low-Layer (LL) registers, DMA1/DMAMUX1 streams, NVIC priorities, BASEPRI/WFE locking, PCM5122 SPI2 sequences, SAI2_A timing, Bank 1 Flash NVM, and TinyUSB 0.21.0 DWC2/Vendor quirks (Layers 3 & 4).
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
| **2** | `kSaiAudioDma` / `kSaiError` | `DMA1_Stream1_IRQHandler` (`DMAMUX1` req 89) & `SAI2_IRQHandler` | Circular `192` stereo frames (`1536 B`, `96` frames/half: `2.0 ms @ 48 kHz`, `1.0 ms @ 96 kHz`). Processes 4-stage `DspChain` (`DspPipeline`) + direct `ep_out_ff` reads under `ScopedUsbBasepriLock` (`BASEPRI = 0x10`). Must clear `HT`/`TC`/`TE`/`DME`/`FE`. |
| **3** | `kDtsThermal` | `DTS_IRQHandler` | Pulls `RAIL_EN = 0` & `DAC_XSMT = 0`, disables DTS IRQs, and CAS-latches `PowerState::kThermalFault`. |
| **4** | `kSysTick` | `SysTick_Handler` (`1 ms`) | Lock-free `1 ms` monotonic counter. |
| **5** | `kAdcDma` | `DMA1_Stream0_IRQHandler` (`DMAMUX1` req 9) | Clears `ADC1` DMA flags/errors only; volume taper and bounded `SPI2` writes run strictly in superloop. |
| **6 (reserved)** | — | `LPUART1` | Non-blocking TX+RX (`PB6`/`PB7` `AF8`, `115200 8N1`, TX FIFO telemetry + RX `TryReadByte()` with sticky `ORE`/`FE`/`NE` clear) is strictly superloop-polled; no IRQ enabled. |

- **Dual-Lock Order**: Outer `DMA1_Stream1` (Prio 2) -> inner `OTG_HS` (Prio 1) via `ScopedUsbBasepriLock` (`BASEPRI = 0x10`).
- **`tud_task()` Lock**: Superloop MUST run `tud_task()` under `ScopedSaiDmaBasepriLock` (`BASEPRI = 0x20`), masking `DMA1_Stream1` (Prio 2) while leaving `OTG_HS_IRQn` (Prio 1) and `COMP_IRQn` (Prio 0) unmasked. Zero `SPI2` transactions inside `tud_task()`.
- **Sleep Contract (`EnterSleepIfIdle()`)**: Check idle + `!tud_task_event_ready()` under `BASEPRI = 0x10`, release `BASEPRI = 0`, then execute `__WFE()` (never `__WFI()` under non-zero `BASEPRI`).

## 2. Boot, Memory Domains, Clocks, 8-Region MPU & Fault Setup (`[REQ-BOOT-01..03]`, `[REQ-CLK-01..03]`)
- `Reset_Handler` (naked) executes `ExitRun0Mode()` (`PWR_CR3_LDOEN = 1`, clear SMPS/BYPASS bits, poll `PWR_CSR1_ACTVOSRDY`) strictly in registers **before** any RAM or stack write.
- Enable `RCC->AHB2ENR |= AHBSRAM1EN | AHBSRAM2EN` + readback + `__DSB()` **before** zeroing `.dma_buffers` (`0x30000000`).
- Configure 8-region MPU (`ConfigureMpu8Regions()`) **strictly before** `SCB_EnableICache()` / `SCB_EnableDCache()` (with `MPU_CTRL_PRIVDEFENA_Msk`):
  - **Region 0**: `0x00000000` `4 GB` hole guard (`SRD=0x87`, `NO_ACCESS`, `XN`, faults `0x60000000..0xDFFFFFFF`).
  - **Region 1**: `0x08000000` `112 KB` Flash Sectors 0..13 (`128 KB` w/ `SRD=0x80` disabling subregion 7, WT `0/1/0/0`, `PRIV_RO`, Exec).
  - **Region 2**: `0x20000000` `1 KB` DTCM stack guard (`NO_ACCESS`, `XN`).
  - **Region 3**: `0x24000000` `1 MB` AXI SRAM (`WBWA` `1/1/1/0`, `FULL_ACCESS`, `XN`; `0 B` used at runtime).
  - **Region 4**: `0x30000000` `128 KB` AHB SRAM1+2 (Non-Cacheable DMA1 `TEX=1, C=0, B=0, S=0`, `FULL_ACCESS`, `XN`).
  - **Region 5**: `0x00000000` `64 KB` ITCM (`.itcm_vector` + all runtime code `.itcm_text`, Normal Non-Cacheable `1/0/0/0`, `PRIV_RO`, Exec; locked W^X after boot copy, zero-Flash-fetch safe during NVM write/erase).
  - **Region 6**: `0x2001C000` `8 KB` `DTCM_RO` (`.rodata`, `1/0/0/0`, `PRIV_RO`, `XN`, 0-wait).
  - **Region 7**: `0x0801C000` `16 KB` `FLASH_NVM` Sectors 14–15 (Normal Non-Cacheable `1/0/0/0`, `FULL_ACCESS`, `XN`).
- Enable `SCB_SHCSR_BUSFAULTENA_Msk | SCB_SHCSR_USGFAULTENA_Msk` (`SCB->SHCSR = 0x00070000` with `MEMFAULTENA` from `ARM_MPU_Enable`) so faults report exact `FaultKind` in `DTCM_NOINIT` `g_fault_diag` (`0x2001FDC0`, `64 B`) using `512 B` `DTCM_EMERGENCY` stack (`0x2001FE00`).
- Clock tree: `12.288 MHz` HSE bypass (`PH0`) -> `PLL1` (`M=1, N=40, VCO=491.52 MHz, P=4 -> 122.88 MHz SYSCLK VOS2, FLASH_LATENCY_3 | WRHIGHFREQ_0, APB1..4 = 61.44 MHz, Q=10 -> 49.152 MHz SAI2_A <= 80 MHz VOS2 limit`); `PLL3` (`M=4, N=125, VCO=384.00 MHz, P=Q=R=8 -> 48.000 MHz` for `SPI2`, `USB_OTG_HS`, `LPUART1`, `ADC1 / 4 / 2 = 6.0 MHz`).
- Relocate `.itcm_vector` (`SCB->VTOR = 0`) and all post-boot runtime `.text`/`.itcm_text` into zero-wait `64 KB` ITCM (locked `PRIV_RO` via MPU Region 5), and `.rodata` into `DTCM_RO` (`0x2001C000`); keep `startup.cpp` in `.boot_text` in Flash. Zero Flash fetches occur after boot.

## 3. Peripheral Register Contracts
- **`PCM5122PWR` (`U17`) over `SPI2`** (`PB12..15`, `AF5`, Mode 1 `CPOL=0/CPHA=1`, `/32` = `1.5 Mbps`, bounded timeout, superloop-only): Init requires rails settled (`RAIL_PWR_SV=0` `100 ms` + `RAIL_EN=1` `250 ms`), software standby/reset/wake, writes + readback verifies `0x28 = 0x03`, `0x2B = 0x01`, `0x3C = 0x01`. Volume register `0x3D`: `0x00` (`+24 dB`), `0x30` (`0 dB`), `0xFE` (`-103 dB`), `0xFF` (Mute).
- **`SAI2_Block_A` Master TX** (`PD11..13`, `PE0`, `AF10`): 32-bit I2S, 2 slots, `CKSTR = 1`, `OUTDRIV = 1`, `MCKEN = 1`, even `MCKDIV = 4` (`48 kHz`, `MCLK = 12.288 MHz`) or `MCKDIV = 2` (`96 kHz`, `MCLK = 24.576 MHz`). Always disable `SAIEN` (bounded poll) **before** disabling `DMAEN` or stopping `DMA1_Stream1`.
- **`DMA1_Stream1` (`SAI2_A`, req 89) & `DMA1_Stream0` (`ADC1`, req 9)**: Buffers live exclusively in `.dma_buffers` (`0x30000000`, `alignas(32)`). Always clear `TE`/`DME`/`FE` (plus `HT`/`TC`) flags in ISRs and bound-poll stream disable before reconfiguration.
- **`OPAMP1` + `ADC1_IN4` + `TIM6`**: `OPAMP1` follower (`PB0`), `ADC1` `LL_ADC_CLOCK_ASYNC_DIV4` with STM32H7B0 (`ADC_VER_V5_3`) mandatory internal `/2` divider (`48 MHz / 4 / 2 = 6.0 MHz <= 6.25 MHz`), `LL_ADC_BOOST_MODE_6MHZ25` (`RM0455 §27.4.3 & §27.6.3`), offset calibration, 16-bit, `64x` oversampling `>> 6`, `TIM6` (`PSC=12287, ARR=99` = `100 Hz`) with forced `TIM6->EGR = TIM_EGR_UG`.
- **`LPUART1` TX+RX** (`PB6`/`PB7` `AF8`, `115200 8N1`, FIFO enabled, `TEACK` + `REACK` bounded poll): Superloop-only `PumpTx()` (`TXE_TXFNF`) and `TryReadByte()` which MUST clear sticky `ORE`/`FE`/`NE` flags (`LL_LPUART_ClearFlag_{ORE,FE,NE}`) before polling `RXNE_RXFNE`.
- **`COMP1`/`COMP2` & `DTS` & `DAC2` & `IWDG1`**: `DAC1_CH1/2 = 1042` internal references; `COMP1` (`PB2`) / `COMP2` (`PE9`) EXTI 20/21 falling-edge masked until rails stabilize, and **disarmed before lowering `RAIL_EN`** in `EnterLowPowerStandby()`. `DTS` thresholds `+85 °C` (`LITTHD`) / `-10 °C` (`HITTHD`) verified valid before enabling `DTS_IRQn`. `DAC2_CH1` (`PA6`) drives dynamic status LED (`0..4095`). `IWDG1` `500 ms` timeout; halt feeding in latched fault or DMA stall.
- **STM32H7B0 Bank 1 Flash NVM (`Sectors 14–15`, `Stm32H7FlashNvm`)**:
  - **No `PSIZE` / No `OPERR`**: STM32H7B0 Flash Bank 1 programs strictly 128-bit words (`FLASH_NB_32BITWORD_IN_FLASHWORD == 4`); `FLASH_CR1` has no `PSIZE` field and `FLASH_SR1` has no `OPERR` flag.
  - **Guarded `KEYR1` Unlock**: Always check `(FLASH->CR1 & FLASH_CR_LOCK) != 0U` before writing `kFlashKey1`/`kFlashKey2` (`0x45670123` / `0xCDEF89AB`); double-unlocking an already-unlocked `CR1` permanently locks Bank 1 until system reset (`RM0455 §4.3.9`).
  - **Queue Polling & Flag Clear**: Clear `FLASH->CCR1` (`CLR_EOP | CLR_WRPERR | CLR_PGSERR | CLR_STRBERR | CLR_INCERR | CLR_RDPERR | CLR_RDSERR | CLR_SNECCERR | CLR_DBECCERR`) before new writes/erases (latched errors block programming), and bound-poll `FLASH_SR_QW == 0` before and after operations.
  - **128-bit Auto-Trigger**: Set `FLASH_CR_PG` + `ISB`/`DSB`, then issue 4 sequential 32-bit stores (`dst[0..3]`) to the aligned 16-byte address in Sectors 14–15 (`0x0801C000..0x0801FFFF`); AXI write buffer auto-triggers Flash programming without `FLASH_CR_FW`.
  - **Boot-Only `BFHFNMIGN + FAULTMASK=1`**: `ReadWord128Safe()` enables `SCB_CCR_BFHFNMIGN_Msk` and `__disable_fault_irq()` (`FAULTMASK=1`, PM0253 §2.5.3 / RM0455 §4.7.6) to tolerate torn ECC BusFaults while latching `FLASH_SR1.DBECCERR`. MUST execute strictly at boot before `BeginRailStartup()`/`ArmComparators()`.
  - **Zero-Flash Execution & Region 7**: All `Stm32H7FlashNvm` methods MUST run from ITCM (locked `PRIV_RO` via MPU Region 5), with Sectors 14–15 mapped in MPU Region 7 as Normal Non-Cacheable (`FULL_ACCESS`, `XN`) for clean readback verification.

## 4. Verified STM32H7B0 & TinyUSB `0.21.0` Quirks
- **DWC2 `SGONAK`/`BOUTNAKEFF` Deadlock (`RM0455 §62.15.6 pp.2674–2675`, `dcd_dwc2.c`)**: `OTG_DCTL.SGONAK = 1` writes a Global OUT NAK word into the RX FIFO; `GONAKEFF` asserts **only after the application pops it** via `RXFLVL`. Masking `OTG_HS_IRQn` during `tud_task()` deadlocks `SET_INTERFACE` / `edpt_disable()`. Always use `ScopedSaiDmaBasepriLock` (`BASEPRI = 0x20`).
- **USB Embedded FS PHY Power (`PWR->CR3`, not `PWR->CSR1`)**: Keep `PWR_CR3_USBREGEN = 0`, set `PWR_CR3_USB33DEN = 1`, poll `PWR_CR3_USB33RDY`, `CFG_TUD_DWC2_SLAVE_ENABLE=1`, `CFG_TUD_DWC2_DMA_ENABLE=0`.
- **TinyUSB `AUDIO_FEEDBACK_METHOD_FIFO_COUNT`**: `audiod_fb_params_prepare()` does **not** initialize `audio->feedback.value`, so `tud_audio_feedback_params_cb()` MUST seed nominal `16.16` feedback (`(sample_freq / 1000) << 16`). `Alt 1` (`S24_3LE`, `96/48 kHz`, `96 kHz` listed first, `wMaxPacketSize=582 B`, `2328 B` DTCM `ep_out_ff`) targets `192` frames (`1152 B`) @ `96 kHz` and `120` frames (`720 B`) @ `48 kHz`; `Alt 2` (`S16_LE`, `48 kHz`, `196 B`) targets `120` frames (`480 B`).
- **`SET_CUR(SAMPLING_FREQ)` Ordering**: Hosts (e.g. Linux ALSA) may send `SET_CUR(SAMPLING_FREQ)` *after* `SET_INTERFACE(1, 1)`; `HandleSetSampleRate()` must re-invoke `on_stream_start` when rate changes during `kAlt24BitPacked` so `SAI2` `MCKDIV` updates.
- **USB Suspend/Resume**: `tud_suspend_cb()` disarms `COMP1/2` before dropping `RAIL_EN`, sets `RAIL_PWR_SV = 1`, stops `ADC1`, and marks `PCM5122` uninitialized (never clearing latched faults); `tud_resume_cb()` / `tud_mount_cb()` re-sequences rails and re-initializes `PCM5122`/`ADC1`.
- **TinyUSB `CFG_TUD_VENDOR=1` + BOS / MS OS 2.0 Quirks (`vendor_device.c`)**:
  - Composite UAC1 + IAD + Vendor Bulk config descriptor is `208 B` (`bcdUSB 2.10`, `0xEF/0x02/0x01` IAD over UAC1 Interfaces 0–1, Vendor Interface 2 with EP `0x02` OUT / `0x82` IN `64 B` bulk); `CFG_TUD_VENDOR_EPSIZE=64`, `CFG_TUD_VENDOR_RX_BUFSIZE=256`, `CFG_TUD_VENDOR_TX_BUFSIZE=256`.
  - BOS descriptor (`57 B`) advertises WebUSB (`bVendorCode = 0x01`) + MS OS 2.0 (`bVendorCode = 0x02`) platform capabilities; `tud_vendor_control_xfer_cb()` serves MS OS 2.0 (`178 B` `kMsOs20Descriptor`, WinUSB scoped strictly to Interface 2) by copying into a writable DTCM buffer (`g_ms_os_20_tx_buf`) before calling `tud_control_xfer()`.
  - `DMA1_Stream1_IRQHandler` never touches Vendor EP2 or `tud_vendor_*` ring buffers, so `TinyUsbVendorBulkDriver` / `WebUsbDspService::Poll()` runs in superloop without `BASEPRI = 0x20`.
