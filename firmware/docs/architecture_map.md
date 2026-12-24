# CLAK2 (`dac_stm32h7b`) Firmware Architecture & Concurrency Map

## 1. Namespace & Requirement Traceability Matrix

| Namespace | Path | Primary Responsibilities | Mapped Requirements | Tests |
| :--- | :--- | :--- | :--- | :--- |
| `clak2` (root) | `inc/clak2/{common,platform,audio_profile}.hpp` | Shared types (`SampleQ31`, `StereoFrame`, `AudioFormat`, 6-state `PowerState` + predicates, `AudioPlaybackProfile`), `as_u8_span()`, Cortex-M7 attributes & barriers. | `[REQ-SYS-02]`, `[REQ-PWR-01]`, `[REQ-USB-02]` | `test/support/`, `test/dsp/` |
| `clak2::bsp` | `inc/clak2/bsp/{board_config,pin_mapping,dma_mapping}.hpp` | Clak2 STM32H7B0VBT6 clock tree constants (`compile-time` verified), LQFP100 pin/AF map, `DMAMUX1` request IDs (`ADC1=9`, `SPI2_RX=39`, `SPI2_TX=40`, `SAI2_A=89`). | `[REQ-CLK-01..03]`, `[REQ-PERIPH-01..04]` | `test/support/` |
| `clak2::dsp` | `inc/clak2/dsp/`, `src/dsp/` | `fast_math`, `sample_conversion` (`Pcm16Bit`, `Pcm24BitPacked`, `I2sQ31OutputFormatter`), `StereoAudioTile`, v1 `SimpleDspPipeline` (`DcBlocker`, 4-frame linear taper underrun concealment; TPDF dither removed per `[REQ-DSP-03]`). | `[REQ-DSP-01..04]` | `test/dsp/` |
| `clak2::pal` | `inc/clak2/pal/` | Concepts (`SpiBusDriver`, `AdcDriver`, `Timer`, `Watchdog`, `NvicDriver`, `UartTxDriver`) & portable circular DMA/audio engines (`SaiAudioDmaEngine`, `ScopedBasepriLock`, no H5 `GpdmaLinkNode`). | `[REQ-SYS-04]` | `test/pal/` |
| `clak2::pwr` | `inc/clak2/pwr/` | Minimal 6-state `PowerStateMachine` with atomic `kRailFault` / `kThermalFault` latches, TOCTOU-guarded `RAIL_EN` / `DAC_XSMT` transitions, USB suspend `EnterLowPowerStandby()`, and `status_led.hpp` (`ComputeStatusLedBrightness()`). | `[REQ-PWR-01..04]`, `[REQ-PERIPH-04]` | `test/pwr/` |
| `clak2::drv` | `inc/clak2/drv/` | `Pcm5122Driver<TSpiBus, TTimer>` (`SPI2` Mode 1, readback verify, bounded timeout, `DbToPcm5122Register`). | `[REQ-PERIPH-01]` | `test/drv/` |
| `clak2::svc` | `inc/clak2/svc/` | `VolumeController` (16-bit ADC taper, EMA, mute/step hysteresis, superloop-only `SPI2` dispatch), `TelemetryReporter` (zero-heap NDJSON formatter & non-blocking superloop telemetry). | `[REQ-PERIPH-03]`, `[REQ-PERIPH-04]` | `test/svc/` |
| `clak2::usb` | `inc/clak2/usb/`, `src/usb/`, `inc/tusb_config.h` | UAC1 FS descriptors (`Alt 0`, `Alt 1` `24-bit packed` `96/48 kHz`, `Alt 2` `16-bit` `48 kHz`), `TinyUsbAudioSourceDriver` (direct `ep_out_ff`), `AudioSystemHooks`, and `tud_audio_feedback_params_cb()` (`AUDIO_FEEDBACK_METHOD_FIFO_COUNT`). | `[REQ-USB-01..02]` | `test/usb/` |
| `clak2::target::stm32h7` | `inc/clak2/target/stm32h7/`, `src/target/stm32h7/`, `linker/stm32h7b0.ld` | `startup.cpp` (`ExitRun0Mode` -> `AHBSRAM1/2EN` -> MPU -> caches -> `__enable_irq()`), `fast_memcpy.cpp` (ITCM word-wise `UnalignedU32` `__aeabi_memcpy{,4,8}` override), `gpio_util.hpp`, LL `clock`, `dma`, `sai`, `spi`, `usb`, `adc`, `power` (`COMP1/2`+`DTS`), `nvic`, `system_timer`, `watchdog`, `lpuart`, `diagnostics` (`DBGMCU` freeze, `DWT->CYCCNT`, `IsrCycleTracker`, stack watermark, fault diag). | `[REQ-BOOT-01..03]`, `[REQ-CLK-01..03]`, `[REQ-PERIPH-01..04]` | `test/hw/` |
| `clak2::app` | `inc/clak2/app/`, `src/main.cpp` | `PlatformTraits`, `Stm32H7PlatformTraits`, `AudioStreamController<TPlatform>`, & `SystemManager<TPlatform>`. | `[REQ-SYS-04]`, `[REQ-PWR-05]` | `test/app/` |

---

## 2. Target STM32H7B0VBT6 Memory Map & 5-Region MPU Table

| Region | Address Range | Size | MPU Attr (`TEX/C/B/S`, `AP`, `XN`) | Purpose |
| :--- | :--- | :--- | :--- | :--- |
| **MPU 0 (Guard)** | `0x00000000 - 0xFFFFFFFF` | `4 GB` | `0/0/0/1`, `NO_ACCESS`, `XN`, `SRD=0x87` | Faults unmapped hole `0x60000000..0xDFFFFFFF` (`PRIVDEFENA` covers rest). |
| **ITCM** | `0x00000000 - 0x0000FFFF` | `64 KB` | Default TCM (CPU private, no DMA) | `1 KB` vector table (`SCB->VTOR = 0`) + all relocated runtime `.text`/`.itcm` (0-wait-state deterministic execution). |
| **MPU 1 (Flash)** | `0x08000000 - 0x0801FFFF` | `128 KB` | `0/1/0/0` (WT), `PRIV_RO`, Exec | `.isr_vector`, `.boot_text`, `.rodata`, init arrays, and `.itcm`/`.data` LMA images (idle after boot). |
| **MPU 2 (Stack Guard)** | `0x20000000 - 0x200003FF` | `1 KB` | `0/0/0/0`, `NO_ACCESS`, `XN` | Hardware stack overflow trap (replaces Cortex-M33 `MSPLIM`). |
| **DTCM Stack** | `0x20000400 - 0x200023FF` | `8 KB` | Default TCM (CPU private, no DMA) | Main Stack (`_estack = 0x20002400`, `0xDEADBEEF` painted). |
| **DTCM Static** | `0x20002400 - 0x2001FDBF` | `~118 KB` | Default TCM (CPU private, no DMA) | `.data`, `.bss`, `ep_out_sw_buf`, DSP state. |
| **`.noinit` / `EMERGENCY_RAM`** | `0x2001FDC0 - 0x2001FFFF` | `64 B + 512 B` | Default TCM | Warm-reset fault diagnostics + emergency fault handler stack. |
| **MPU 3 (AXI SRAM)** | `0x24000000 - 0x240FFFFF` | `1 MB` | `1/1/1/0` (WBWA), `FULL_ACCESS`, `XN` | D-Cached CPU-only workspace/expansion memory. |
| **MPU 4 (AHB SRAM1+2)** | `0x30000000 - 0x3001FFFF` | `128 KB` | `1/0/0/0` (Non-Cacheable), `FULL_ACCESS`, `XN` | `.dma_buffers` (`g_sai_circular_dma_buffer` `1536 B`, `g_adc_dma_sample`, `alignas(32)`). Clocked via `RCC->AHB2ENR` before zero-fill. |

---

## 3. NVIC Priority Hierarchy & Concurrency Contract

4 priority bits (`0..15`); `BASEPRI = 0x10` masks priorities `1..15` for short RAM/FIFO critical sections, and `BASEPRI = 0x20` masks priorities `2..15` during `tud_task()`, while leaving **Priority 0 permanently unmasked**:

| Priority | IRQ | Owner / Allowed Operations |
| :---: | :--- | :--- |
| **0** | `COMP_IRQn` (`COMP1`/`COMP2`) | ITCM-resident `< 1 us` (`LL_COMP_HYSTERESIS_HIGH`): `ClearCompExtiFlags()` (`+ __DSB()`), `GPIOE->BSRR` (`RAIL_EN=0`) + `GPIOD->BSRR` (`DAC_XSMT=0`), `DisarmComparators()`, CAS-latches `PowerState::kRailFault`; `g_comp_bounce_trips` latches shutdown + `DisarmComparators()` at `>= 3` trips. Never masked by `BASEPRI`. |
| **1** | `OTG_HS_IRQn` | TinyUSB DWC2 Slave/FIFO ISR (explicitly set before `tusb_init()`). Zero float/DSP/SPI. |
| **2** | `DMA1_Stream1_IRQn`, `SAI2_IRQn` | `SAI2_A` half/full transfer (`SimpleDspPipeline` + `ReadFramesWithLevel()` single `BASEPRI = 0x10` critical section on `ep_out_ff`; feedback handled by TinyUSB `AUDIO_FEEDBACK_METHOD_FIFO_COUNT` in `audiod_rx_xfer_isr`). Error recovery deferred via `recovery_needed_` on `DMA1_Stream1_IRQn` / `SAI2_IRQn`. |
| **3** | `DTS_IRQn` | `ClearDtsFlags()`, `DisableDtsInterrupts()` (`+ __DSB()`), `DisarmComparators()`, latched `PowerState::kThermalFault` + `RAIL_EN=0` & `DAC_XSMT=0` (`kDtsSmpCycles = 15`). |
| **4** | `SysTick_IRQn` | Lock-free `1 ms` monotonic counter (`g_ticks_ms`). |
| **5** | `DMA1_Stream0_IRQn` | Error-only (`TE`/`DME`, no `TC` wakeups — `0 IRQs/s` in normal operation); `ADC1` DMA flag/error clear only. Volume taper and bounded `SPI2` writes run strictly in superloop. |
| **6** | `LPUART1_IRQn` *(reserved)* | Non-blocking `LPUART1` TX telemetry runs strictly superloop-polled (no IRQ enabled; Priority 6 reserved if RX/IRQ is added later). |

- **Cross-ISR Shared-State Inventory**:

| Symbol | Type / Placement | Producers ↔ Consumers |
| :--- | :--- | :--- |
| `PowerStateMachine::state_` | `std::atomic<PowerState>` (lock-free) | Prio 0 (`COMP_IRQn`), Prio 3 (`DTS_IRQn`), Superloop ↔ Prio 2 (`DMA1_Stream1_IRQn` reads `IsAudioPermitted()`). |
| `g_comp_bounce_trips` | `constinit std::atomic<uint32_t>` | Prio 0 (`COMP_IRQn` bounce counter latching shutdown at `>= 3`). |
| `g_isr_cycles` | `constinit IsrCycleTracker` (`dma_wall_max_cycles_`, `dma_cpu_max_cycles_`, `usb_total_cycles_`, `usb_max_cycles_`) | Prio 1 (`OTG_HS_IRQn`), Prio 2 (`DMA1_Stream1_IRQn` wall & preemption-isolated `DWT->CYCCNT`) → Superloop (telemetry snapshot). |
| `g_ticks_ms` | `constinit std::atomic<uint32_t>` | Prio 4 (`SysTick_Handler`) → Superloop (`GetTickMs()`). |
| `AudioStreamController::{active_profile_, recovery_needed_, underrun_count_, last_fifo_frames_}` | `std::atomic<...>` (lock-free) | Prio 2 (`DMA1_Stream1_IRQn`, `SAI2_IRQn`) ↔ Superloop (`StartStream()`, `StopStream()`, `ServiceRecovery()`, telemetry getters). |
| `SaiAudioDmaEngine::{heartbeat_, dma_error_count_, sai_error_count_, running_}` | `std::atomic<...>` (lock-free) | Prio 2 (`DMA1_Stream1_IRQn`, `SAI2_IRQn`) ↔ Superloop (`Start()`, `Stop()`, `CheckDmaHealth()`, telemetry getters). |
| `g_fault_diag` | `volatile FaultDiagnostics` (`.noinit`, `64 B`) | Fault / NMI / Default handlers (pre-reset write) → post-reset Superloop (`ReadFaultDiagnostics()`). |

- **Dual-Lock Order**: Outer `DMA1_Stream1` (Prio 2) -> inner `OTG_HS` (Prio 1).
- **`tud_task()` Serialization**: Executed in superloop under `ScopedSaiDmaBasepriLock` (`BASEPRI = 0x20`, masking `DMA1_Stream1` Prio 2 while leaving `OTG_HS_IRQn` Prio 1 unmasked so DWC2 `RXFLVL` can pop the Global OUT NAK pattern per RM0455 §62.15.6 during `edpt_disable()` and `COMP_IRQn` Prio 0 unmasked) with zero `SPI2` transactions.
- **Superloop Sleep Check**: Check both audio work and `!tud_task_ready()` under `BASEPRI = 0x10`, release `BASEPRI` to `0`, then execute `__WFE()` (prevents lost wakeup via the Cortex-M Event Register while keeping all IRQs able to wake and `COMP_IRQn` Prio 0 unmasked).
