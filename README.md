# CLAK2 (`dac_stm32h7b`) USB DAC

Bare-metal **C++23** USB Audio Class 1 (UAC1) Full-Speed DAC and headphone amplifier firmware for the **STM32H7B0VBT6** (`CLAK2` PCB1), paired with a TI **PCM5122PWR** DAC, **OPA1622** headphone output stage, and **TPS65131** dual-rail supply.

No RTOS, zero heap allocation, STM32 Low-Layer (`LL`) + minimal CMSIS register drivers only, and full LTO with zero-wait-state ITCM execution.

## Key Specifications

| Subsystem | Detail |
| :--- | :--- |
| **MCU** | STM32H7B0VBT6 (`LQFP100`, Cortex-M7 r1p1 @ `122.88 MHz`, `VOS2`, LDO-only, `128 KB` Flash) |
| **Memory & Safety** | `64 KB` ITCM (relocated `.text` + vectors), `128 KB` DTCM (`1 KB` MPU `NO_ACCESS` stack guard + `8 KB` stack), `1 MB` AXI SRAM (D-Cached), `128 KB` AHB SRAM1+2 (Non-Cacheable `.dma_buffers`) |
| **Clocking** | External `12.288 MHz` CMOS oscillator (`HSE_BYPASS`); `PLL1` → `122.88 MHz` CPU / `49.152 MHz` `SAI2_A`; `PLL3` → `48.000 MHz` `USB` / `SPI2` / `LPUART1` / `ADC1` (`6.0 MHz`) |
| **Audio USB (UAC1 FS)** | `USB_OTG_HS` embedded FS PHY (`DWC2` Slave/FIFO), Async feedback (`AUDIO_FEEDBACK_METHOD_FIFO_COUNT`), stereo `Alt 1`: `S24_3LE` `96 kHz` (default) & `48 kHz`, `Alt 2`: `S16_LE` `48 kHz` |
| **DAC & Output Stage** | `PCM5122PWR` (`SPI2` Mode 1, `1.5 Mbps`, readback-verified) + `SAI2_Block_A` Master TX (`32-bit` I2S, `DMA1_Stream1` circular) + `OPA1622` (`6.35 mm` `J1` & `3.5 mm` `CN1`) |
| **Volume & Telemetry** | `10 kΩ` potentiometer → `OPAMP1` → `ADC1` (`DMA1_Stream0`, `TIM6` `100 Hz`) superloop-only `SPI2` volume taper; `PA6` (`DAC2_OUT1`) status LED; non-blocking `LPUART1` NDJSON (`115200 8N1`) |
| **Fault Protection** | `COMP1`/`COMP2` rail-drop trips (ITCM NVIC Prio `0`, `< 1 us` dual-`BSRR` shutdown & mute, latched `kRailFault`), `DTS` thermal trip (`85 °C` / `-10 °C`, Prio `3`), and `IWDG1` supervision |
| **v1 DSP Chain** | Bitwise non-finite sanitization → 1st-order DC-blocking HPF → branchless `vmaxnm`/`vminnm` Q31 saturation + 4-frame linear taper underrun concealment (hardware FPU `FZ`/`DN`) |

## Repository Layout

```text
.
├── firmware/
│   ├── inc/clak2/       # Portable headers (pal, bsp, dsp, drv, pwr, svc, usb, app, target)
│   ├── src/             # Implementations, startup, fast ITCM memcpy, syscall stubs, main
│   ├── test/            # Host Google Tests (standard + ASan/UBSan + coverage)
│   ├── linker/          # stm32h7b0.ld memory layout
│   ├── cmake/           # CompilerOptions.cmake and Dependencies.cmake
│   ├── ext/             # Git submodules (stm32h7xx-hal-driver, cmsis-device-h7, cmsis-core, tinyusb, googletest)
│   ├── scripts/         # Compliance checks, ELF/stack audit, coverage gate, hardware-doc query, HIL suite
│   └── docs/            # Normative specs, architecture map, bench baseline, review standard
├── hardware/            # PCB schematics, BOM, Gerbers, and reference PDFs
└── util/                # Supporting utilities
```

## Quick Start

```bash
# 1. Clone with pinned submodules
git submodule update --init --recursive

# 2. Run host unit tests & sanitizers (from firmware/)
cd firmware
ctest --preset host-tests
ctest --preset host-sanitizers

# 3. Build STM32H7B0 firmware (Release with Full LTO / Debug)
cmake --preset stm32h7b0-release && cmake --build --preset stm32h7b0-release
cmake --preset stm32h7b0-debug   && cmake --build --preset stm32h7b0-debug

# 4. Run full 9-check compliance gate (zero-heap, FPU, formatting, tests, clang-tidy, LTO ELF/stack, coverage)
./scripts/verify_compliance.sh

# 5. Flash via ST-LINK V3 / OpenOCD
openocd -f interface/stlink.cfg -f target/stm32h7x.cfg -c "program build/fw.elf verify reset exit"

# 6. Run automated Hardware-in-the-Loop (HIL) suite (8 checks)
python3 scripts/hil/run_hil.py --elf build/fw.elf

# 7. Optional: analog loopback & 12-segment time-sequenced L/R channel check
python3 scripts/hil/audio_loopback.py --lr-only
```

## Verified v2.0 Metrics (`122.88 MHz VOS2`, Full LTO)

| Metric | Measured | Budget / Limit |
| :--- | ---: | ---: |
| **Flash** | `37,452 B` (`28.6%`) | `131,072 B` |
| **ITCM** | `35,648 B` (`54.4%`) | `65,536 B` |
| **DTCM static** | `5,944 B` (`4.9%`) | `121,280 B` |
| **Main stack (static / live HIL)** | `1,528 B` / `472–656 B` | `8,192 B` (`4,096 B` budget) |
| **`DMA1_Stream1` peak (`96 kHz`)** | `5,715 cyc` (`46.5 us`, `4.65%`) | `122,880 cyc` (`1 ms`) |
| **`OTG_HS` peak** | `2,617 cyc` (`21.3 us`) | — |
| **Compliance gate** | `9 / 9 PASS` | — |
| **Host coverage (Line / Branch)** | `98.0%` / `85.7%` | `95.0%` / `80.0%` |
| **Automated HIL / L/R Routing** | `8 / 8 PASS` · `12 / 12 PASS` | `0` glitches, `0` swaps |

## Documentation

- [Requirements Specification (`reqs.md`)](firmware/docs/reqs.md) — normative `[REQ-*]` contract
- [Architecture & Concurrency Map (`architecture_map.md`)](firmware/docs/architecture_map.md) — layer DAG, MPU table, NVIC priorities, cross-ISR state
- [Bench Verification & Baseline (`bench_verification.md`)](firmware/docs/bench_verification.md) — telemetry contract, HIL acceptance criteria, loopback results
- [HIL Runner Guide (`scripts/hil/README.md`)](firmware/scripts/hil/README.md) — pytest/standalone HIL and `audio_loopback.py` usage
- [Agent & Execution Guidelines](AGENTS.md) · [Firmware Guidelines](firmware/AGENTS.md)
