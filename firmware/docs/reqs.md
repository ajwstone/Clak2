# CLAK2 (`dac_stm32h7b`) Firmware Requirements Specification — v2.1

> **Normative Contract**: Changes to `[REQ-*]` items require explicit human approval (enforced by `.agents/hooks.json`). Implementation mapping lives in `docs/architecture_map.md`.

## 1. System & Language Constraints

- **[REQ-SYS-01]** Target MCU is **STM32H7B0VBT6** (`LQFP100`, ARM Cortex-M7 @ `122.88 MHz`, `VOS2`, LDO-only `PWR_CR3_LDOEN`, `128 KB` internal Flash, `16 KB` I-Cache, `16 KB` D-Cache, MPU).
- **[REQ-SYS-02]** Bare-metal **C++23** firmware compiled with zero heap allocation (`malloc`/`free`/`new`/`delete`/heap STL forbidden), single-precision hardware FPU (`-mfpu=fpv5-sp-d16 -mfloat-abi=hard -Wdouble-promotion -Werror`, no `double` or unsuffixed float literals), and safe math flags (`-fno-math-errno -fno-trapping-math -ffp-contract=fast`; `-ffast-math` / `Ofast` forbidden).
- **[REQ-SYS-03]** Drivers use STM32 Low-Layer (`stm32h7xx_ll_*.h`) and minimal CMSIS register wrappers (`SAI2_Block_A`, `DTS`, `IWDG1`). STM32 HAL is forbidden in `clak2` firmware.
- **[REQ-SYS-04]** One-way namespace dependency DAG (`RULE-DAG-01`): `pal` -> (`bsp`, `dsp`, `drv`, `pwr`, `target::stm32h7`) -> `svc` -> `usb` / `app`.

## 2. Boot, Memory Domains, Caches & MPU

- **[REQ-BOOT-01]** `Reset_Handler` MUST call `ExitRun0Mode()` (`PWR_CR3_LDOEN`, polling `PWR_CSR1_ACTVOSRDY`) **before** any RAM write, then enable `RCC->AHB2ENR |= AHBSRAM1EN | AHBSRAM2EN` (with readback + `__DSB()`) **before** zeroing `.dma_buffers` (`0x30000000`).
- **[REQ-BOOT-02]** The 8-region Cortex-M7 MPU (`ConfigureMpu8Regions()`, zero-initialized structs, `MPU_CTRL_PRIVDEFENA_Msk`) MUST be configured and enabled **strictly before** `SCB_EnableICache()` and `SCB_EnableDCache()`:
  - **Region 0 (`4 GB` unmapped guard)**: `NO_ACCESS`, `XN`, `SRD=0x87` (`PRIVDEFENA` covers remaining regions).
  - **Region 1 (`112 KB` Flash, `0x08000000..0x0801BFFF`, Sectors 0–13)**: WT, `PRIV_RO`, Exec, `SRD=0x80` (disables subregion 7).
  - **Region 2 (`1 KB` Stack Guard, `0x20000000..0x200003FF`)**: `NO_ACCESS`, `XN`, immediately below the `8 KB` DTCM Main Stack (`_sstack = 0x20000400`, `_estack = 0x20002400`).
  - **Region 3 (`1 MB` AXI SRAM, `0x24000000..0x240FFFFF`)**: WBWA, `FULL_ACCESS`, `XN` (`0 B` used at runtime).
  - **Region 4 (`128 KB` AHB SRAM1+2, `0x30000000..0x3001FFFF`)**: Normal Non-Cacheable (`TEX=1, C=0, B=0, S=0, XN=1`).
  - **Region 5 (`64 KB` ITCM, `0x00000000..0x0000FFFF`)**: Normal Non-Cacheable, `PRIV_RO`, Exec (locks `.itcm_vector` + all runtime code `.itcm_text` W^X after boot copy).
  - **Region 6 (`8 KB` `DTCM_RO`, `0x2001C000..0x2001DFFF`)**: Normal Non-Cacheable, `PRIV_RO`, `XN` for `.rodata`.
  - **Region 7 (`16 KB` `FLASH_NVM`, `0x0801C000..0x0801FFFF`, Bank 1 Sectors 14–15)**: Normal Non-Cacheable, `FULL_ACCESS`, `XN`.
- **[REQ-BOOT-03]** All `DMA1` buffers (`g_sai_circular_dma_buffer`, `g_adc_dma_sample`) MUST reside in `.dma_buffers` (`0x30000000`, `alignas(32)`), never in `DTCM` or `ITCM`. Fault diagnostics (`64 B` `.noinit` @ `0x2001FDC0`) and `512 B` `DTCM_EMERGENCY` fault stack (`0x2001FE00`) reside in reserved `DTCM` top addresses. Post-boot runtime execution MUST perform zero Flash fetches (all runtime code in `ITCM` locked `PRIV_RO` via Region 5, constants in `DTCM_RO`) so live Flash NVM erase/program incurs zero CPU stall or audio underrun.

## 3. Clock Tree

- **[REQ-CLK-01]** External `12.288 MHz` active CMOS oscillator drives `PH0-OSC_IN` in `HSE_BYPASS` mode (`PH1` analog).
- **[REQ-CLK-02]** `PLL1` (`M=1, N=40, FRACN=0, VCO=491.52 MHz`) drives `PLL1_P = 122.88 MHz` (`SYSCLK`/`CPU`/`AXI`/`HCLK`, `FLASH_LATENCY_3`, `WRHIGHFREQ=01`, `APB1..4 = 61.44 MHz`) and `PLL1_Q = 49.152 MHz` (`SAI2_A` kernel clock, `<= 80 MHz` VOS2 limit, giving even `MCKDIV = 4` @ `48 kHz` and even `MCKDIV = 2` @ `96 kHz`).
- **[REQ-CLK-03]** `PLL3` (`M=4, N=125, FRACN=0, VCO=384.00 MHz`) drives `PLL3_P = 48.000 MHz` (`SPI2`), `PLL3_Q = 48.000 MHz` (`USB_OTG_HS` and `LPUART1`), and `PLL3_R = 48.000 MHz` (`ADC1` with `ASYNC_DIV4 / 2 = 6.0 MHz`).

## 4. Power, Mute & Fault Protection

- **[REQ-PWR-01]** Minimal 6-state `PowerState` FSM: `kBoot (0)`, `kRailsStabilizing (1)`, `kSystemReady (2)`, `kStreamingPlaying (3)`, `kRailFault (4)`, `kThermalFault (5)`. Audio playback and `DAC_XSMT` unmute are permitted strictly in `kStreamingPlaying`.
- **[REQ-PWR-02]** Non-blocking rail sequencing asserts `RAIL_PWR_SV = 0` (`PE3`, `100 ms` settle), then `RAIL_EN = 1` (`PE2`, `250 ms` settle) before initializing `PCM5122` over `SPI2` or arming `COMP1`/`COMP2`. On USB suspend, `COMP1/2` are disarmed before lowering `RAIL_EN = 0` and asserting `RAIL_PWR_SV = 1` (low-power standby, never clearing latched faults); USB resume or re-mount re-sequences rails and re-initializes `PCM5122`/`ADC1`.
- **[REQ-PWR-03]** `COMP1` (`PB2` vs `DAC1_CH1 = 1042`) and `COMP2` (`PE9` vs `DAC1_CH2 = 1042`) run from ITCM at NVIC Priority `0` (never masked by `BASEPRI = 0x10`). On a rail drop, `COMP_IRQHandler` pulls `RAIL_EN = 0` and `DAC_XSMT = 0` in `< 1 us` and atomically latches `kRailFault`.
- **[REQ-PWR-04]** `DTS` (`85 °C` over-temp / `-10 °C` under-temp thresholds) runs at NVIC Priority `3`. On trip, it pulls `RAIL_EN = 0` and `DAC_XSMT = 0` and atomically latches `kThermalFault`. Neither fault state may be overwritten by superloop mute/resume calls.
- **[REQ-PWR-05]** `IWDG1` is armed early after `SysTick` initialization (prior to NVM scan and USB bring-up), supervises superloop and audio DMA health, and halts watchdog feeding on latched rail/thermal faults or sticky `stream_fault_stalled_` DMA/SAI error states for safe hardware reset recovery.

## 5. Peripherals

- **[REQ-PERIPH-01]** `PCM5122PWR` (`U17`) is controlled over **`SPI2`** (`PB12..15`, `AF5`, Mode 1, `1.5 Mbps`, bounded timeout — never `HAL_MAX_DELAY` and never from any ISR). Init verifies register readback for `0x28 = 0x03`, `0x2B = 0x01`, `0x3C = 0x01`.
- **[REQ-PERIPH-02]** `SAI2_Block_A` (`PD11..13`, `PE0`, `AF10`) runs as **Master TX** (`32-bit` I2S, 2 slots, `MCLK = 12.288 MHz` / `MCKDIV = 4` @ `48 kHz` or `MCLK = 24.576 MHz` / `MCKDIV = 2` @ `96 kHz`) fed by **`DMA1_Stream1`** (`DMAMUX1_REQ_SAI2_A = 89`, circular, `192` stereo frames = `1536 B`, `96` frames/half = `2.0 ms @ 48 kHz` / `1.0 ms @ 96 kHz`). On DMA or SAI error, ISRs disable `SAI2` error interrupts (`OVRUDRIE`/`WCKCFGIE`), skip half/full buffer refills while error flags are latched, and defer recovery to the superloop (latching sticky `stream_fault_stalled_` if recovery fails).
- **[REQ-PERIPH-03]** `OPAMP1` (`PB0` follower) feeds internal `ADC1_IN4` (16-bit, `64x` oversampled, `TIM6` `100 Hz` trigger with `EGR.UG`) via **`DMA1_Stream0`** (`DMAMUX1_REQ_ADC1 = 9`, circular). Volume taper and `SPI2` volume writes execute strictly in the superloop.
- **[REQ-PERIPH-04]** `PA6` (`DAC2_OUT1`) drives dynamic status LED brightness (`kLedOff` boot, pulsing during rail stabilization, `25%` ready/muted, `75%` streaming, `3%` USB suspend, `100%` blink on fault); `PB6`/`PB7` provide non-blocking superloop-polled `LPUART1` (`115200 8N1`) TX (NDJSON telemetry) and RX (optional single-byte / `:`-prefixed DSP CLI with sticky `ORE`/`FE`/`NE` clear). Persistent single-preset storage uses internal **Bank 1 Flash `FLASH_NVM`** (`Sectors 14–15`, `16 KB` @ `0x0801C000`, `PresetNvmStore` 2-sector ping-pong append-only log: `64 x 128 B` records/sector, IEEE 802.3 CRC-32 + commit-word-last `128-bit` Flash programming, `1.28M` save endurance, deduplication, `2 s` cooldown, and boot-only `SCB_CCR_BFHFNMIGN` + `FAULTMASK=1` safe ECC scan strictly before rails/comparators and USB are armed; no external I2C EEPROM). Host DSP/NVM control uses a composite **WebUSB Vendor Bulk** interface (`Interface 2`, `EP 0x02 OUT` / `EP 0x82 IN`, `64 B`, BOS WebUSB + MS OS 2.0 WinUSB) running the CRC-32-framed binary protocol (`WebUsbDspService`, canonical `88 B` `DspConfig` wire codec in `dsp_codec.hpp`).

## 6. Real-Time DSP Chain (`DspPipeline`)

- **[REQ-DSP-01]** Block-wise variadic `DspChain` (`DcBlocker` -> 10-band Cytomic/ZDF `SvfEq<10>` -> `Bs2bCrossfeed` -> `SoftClipper`) in single-precision hardware FPU with lock-free 2-slot double-buffered coefficients (`coeff_slots_[2]`, `active_slot_`), sample-rate adaptation across `48 kHz` and `96 kHz`, and default transparent bypass (`DspConfig{}`). No 8192-tap FFT convolution.
- **[REQ-DSP-02]** Processing order per `96`-frame DMA half-block: bitwise non-finite sanitization (`fast_math::sanitize_non_finite`) + sample-rate-aware ~2 Hz 1st-order `DcBlocker` -> 10-band Cytomic/ZDF `SvfEq<10>` (preamp `[-24, +6] dB`, frequency `[20, 22000] Hz` aligned across WebUSB/NVM/CLI, gain `[-24, +24] dB`, `Q [0.1, 20.0]`, Bypass/Peak/LowShelf/HighShelf/LPF/HPF, zero-cycle skip when bypassed) -> `Bs2bCrossfeed` (`0=Off`, `1=Default`, `2=CMoy`, `3=JMeier`, `4=Speaker ±30° ITD`) -> branchless C¹ cubic `SoftClipper` -> hard-saturated Q31 output formatting (`[-2147483648.0f, +2147483520.0f]`).
- **[REQ-DSP-03]** **TPDF Dither Removed**: 24-bit TPDF dither (`-144 dBFS` LSB) was removed because it sits ~`32 dB` below the `PCM5122` analog noise floor (`112 dB` SNR).
- **[REQ-DSP-04]** On USB FIFO underrun during `kStreamingPlaying`, apply a 4-frame linear taper to `0.0f` followed by zero-fill silence; never read stale memory or emit clicks.

## 7. USB Audio Class 1 Full-Speed

- **[REQ-USB-01]** `USB_OTG_HS` (`PA11`/`PA12` `AF10`, embedded FS PHY, `PWR_CR3_USBREGEN = 0`, `PWR_CR3_USB33DEN = 1`, poll `PWR_CR3_USB33RDY`) operates in **UAC1 Full-Speed** mode using **DWC2 Slave/FIFO** (`CFG_TUD_DWC2_SLAVE_ENABLE=1`, `CFG_TUD_DWC2_DMA_ENABLE=0`).
- **[REQ-USB-02]** Operates as a composite USB 2.10 Full-Speed device (`bcdUSB 0x0210`, IAD `0xEF/0x02/0x01`, `208 B` config descriptor = `177 B` UAC1 + `8 B` IAD + `23 B` Vendor Bulk Interface 2 `EP 0x02`/`0x82` `64 B`; `57 B` BOS WebUSB descriptor; `178 B` MS OS 2.0 WinUSB descriptor bound strictly to Interface 2). Supports stereo UAC1: `Alt 0` (zero bandwidth), `Alt 1` (`24-bit packed`, `bSubframeSize=3`, `6 B/frame`, `582 B` max packet, `96 kHz` listed first and default `GET_CUR` hint + `48 kHz`), and `Alt 2` (`16-bit`, `4 B/frame`, `196 B` max packet, `48 kHz`). Audio reads pull whole stereo frames directly from TinyUSB `ep_out_ff` (no intermediate `SPSCQueue`). Asynchronous feedback uses TinyUSB's built-in `AUDIO_FEEDBACK_METHOD_FIFO_COUNT` regulator via `tud_audio_feedback_params_cb()` (`192`-frame target = `1152 B` @ `96 kHz`, `120`-frame target = `720 B` Alt 1 / `480 B` Alt 2 @ `48 kHz`, `63/64` IIR smoothing, clamped to `±1` frame/ms matching `wMaxPacketSize`). `PresetNvmStore::Load()` and `SystemManager::Initialize()` MUST complete before `tusb_init()`. `current_sample_rate_hz` is preserved across `HandleCloseEndpoint()`, and a pending stream restart stops the active stream immediately under `BASEPRI = 0x20`. `OTG_HS_IRQn` is explicitly configured to Priority `1`, and `tud_task()` (including `TinyUsbVendorBulkDriver` I/O, requiring no additional `BASEPRI` lock) executes under `BASEPRI = 0x20` (`ScopedSaiDmaBasepriLock`, masking `DMA1_Stream1` Prio `2` while leaving `OTG_HS_IRQn` Prio `1` unmasked so DWC2 `RXFLVL` can pop the Global OUT NAK pattern per RM0455 §62.15.6 and `COMP_IRQn` Prio `0` unmasked) with zero SPI transactions.

## 8. Quality Assurance

- **[REQ-QA-01]** All portable layers (`pal`, `dsp`, `drv`, `pwr`, `svc`, `usb`, `app`) have host Google Tests running under `host-tests` and `host-sanitizers` (ASan/UBSan).
- **[REQ-QA-02]** Hardware mocks enforce rail-power and clock readiness invariants and inject faults (`SPI2` errors, `DMA1` errors, `COMP` drops, `DTS` trips, USB underruns).
- **[REQ-QA-03]** `./scripts/verify_compliance.sh` (10/10 gates, including `112 KB` firmware Flash partition, `4,096 B` stack budget, Check 9 host test coverage gate: `>= 95%` line, `>= 80%` branch, and Check 10 WebUSB Studio Node unit tests) and automated HIL verification (`run_hil.py` 8/8, `webusb_test.py` 5/5, `audio_loopback.py --eq-check`) pass before sign-off.
