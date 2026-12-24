# CLAK2 Embedded Software Review Standard (STM32H7B0 / Cortex-M7)

Mandatory 5-layer review standard adapted from `clak_1v1` for **STM32H7B0VBT6 (Cortex-M7 with I-Cache, D-Cache, and MPU)**.

## Layer 1: Language, Memory Model & C++23 Contracts
- Zero heap (`malloc`, `free`, `new`, `delete`, `<vector>`, `<string>`, heap smart pointers).
- Single-precision hardware FPU only (`f` suffix, zero `double`, zero `-ffast-math`/`Ofast`).
- Explicit single-load/single-store on `volatile` MMIO (`RULE-VOLATILE-01`).
- Rule-of-Zero uncopyable/immovable hardware drivers (`RULE-ROZ-01`).
- Strict one-way layer DAG (`RULE-DAG-01`) and `CLAK2_ARM_TARGET` / `kIsArmTarget` guards (`RULE-GUARD-01`).
- No `[[assume(ptr % 32 == 0)]]` on arbitrarily sliced spans or ring-buffer views.

## Layer 2: Toolchain, Caches, MPU & ELF Codegen
- Release builds use ST Arm Clang (`-mcpu=cortex-m7 -mfpu=fpv5-sp-d16 -mfloat-abi=hard -mthumb -Os -flto=full`, `-O3` on DSP sources) with `-fno-math-errno -fno-trapping-math -ffp-contract=fast -Werror`.
- Verify zero soft-float `__aeabi_d*` and zero 64-bit software division calls.
- Verify `1 KB` MPU stack guard (`0x20000000`) below `8 KB` DTCM stack and `.dma_buffers` placed exclusively in non-cacheable AHB SRAM (`0x30000000`, `alignas(32)`).
- Verify MPU is configured once with zero-initialized structs strictly before enabling I-Cache/D-Cache.

## Layer 3: Silicon Lifecycle, Power Sequencing & ISR Safety
- `ExitRun0Mode()` (`PWR_CR3_LDOEN`, poll `ACTVOSRDY`) before ANY RAM write; `clak2_boot_init()` enables IRQs (`__enable_irq()`) after static init.
- Superloop sleep checks idle under `BASEPRI = 0x10`, restores `BASEPRI = 0`, and executes `__WFE()` (ARMv7E-M `WFI` suppresses wake-up on `BASEPRI`-masked IRQs).
- Enable `RCC->AHB2ENR |= AHBSRAM1EN | AHBSRAM2EN` + readback + `__DSB()` before zeroing `.dma_buffers`.
- `RAIL_PWR_SV = 0` (`100 ms`), then `RAIL_EN = 1` (`250 ms`) non-blockingly before `PCM5122` `SPI2` init or `COMP1/2` arming.
- `COMP_IRQn` (Prio 0, ITCM `< 1 us`) pulls `RAIL_EN = 0` & `DAC_XSMT = 0` and latches `kRailFault`; `DTS_IRQn` (Prio 3) latches `kThermalFault`.
- Bounded `SPI2` timeouts strictly in superloop (never from ISR, never `HAL_MAX_DELAY`).
- Clear all DMA/SAI error flags in ISRs; disable `SAI` before disabling DMA requests.
- `PWR_CR3_USBREGEN = 0`, `PWR_CR3_USB33DEN = 1`, poll `PWR_CR3_USB33RDY`, `PA11/12 AF10`.

## Layer 4: TinyUSB Middleware & Protocol Parity
- Inspect `ext/tinyusb` sources directly. Verify `CFG_TUD_DWC2_SLAVE_ENABLE=1` and `CFG_TUD_DWC2_DMA_ENABLE=0`.
- Whole stereo frame reads from `ep_out_ff` inside `UsbCriticalSection`.
- `OTG_HS_IRQn` explicitly at Priority 1; `tud_task()` wrapped in `BASEPRI = 0x20` (`ScopedSaiDmaBasepriLock`, leaving `OTG_HS_IRQn` Prio 1 unmasked per RM0455 §62.15.6 `SGONAK`/`GONAKEFF` RX FIFO pop requirement and `COMP_IRQn` Prio 0 unmasked).
- `Alt 1` (`24-bit packed`, `S24_3LE`, `96/48 kHz`, `96 kHz` first, `wMaxPacketSize=582 B`) and `Alt 2` (`16-bit`, `S16_LE`, `48 kHz`, `196 B`) use TinyUSB's built-in `AUDIO_FEEDBACK_METHOD_FIFO_COUNT` via `tud_audio_feedback_params_cb()` (`192`/`120`-frame targets, `±1` frame/ms clamp, seeded to nominal `16.16` feedback).

## Layer 5: Mock Fidelity & Fault Injection
- Power- and clock-aware mocks reject operations on unpowered `PCM5122` / unclocked `SAI2_A`.
- Exercise `SPI2` timeouts/NACKs, `DMA1` errors, `COMP1/2` rail drops, `DTS` trips, and USB underruns under `host-tests` and `host-sanitizers` (ASan/UBSan).
