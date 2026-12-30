# CLAK2

CLAK2 is an open-source USB-C audio DAC and headphone amplifier built around an **STM32H7B0**, a **TI PCM5122** DAC, and an **OPA1622** output stage. It runs bare-metal C++23 firmware with real-time onboard DSP that you can tune directly from a Chromium-based browser over WebUSB.

<p align="center">
  <img src="hardware/pcb/3D_PCB1_2026-04-25.png" alt="CLAK2 PCB 3D Render" width="520">
</p>

## Highlights

- **Plug-and-Play USB Audio:** Driverless UAC1 Full-Speed stereo audio up to `24-bit / 96 kHz` (plus `16-bit / 48 kHz`) with asynchronous clock feedback across Linux, macOS, and Windows.
- **Real-Time Onboard DSP:** 10-band parametric EQ, headphone crossfeed (BS2B presets plus speaker ITD), DC blocking, and soft clipping running in single-precision hardware FPU.
- **Browser DSP Studio (`web/`):** Zero-dependency WebUSB app featuring a live Bode plot, AutoEQ profile import, and preset saving straight to internal Flash — no desktop installer or custom driver required.
- **Analog Stage & Protection:** Hardware potentiometer volume control, dual-rail `±9 V` supply for `OPA1622` headphone drive (`6.35 mm` and `3.5 mm` jacks), plus sub-microsecond rail-fault and thermal shutdown protection.
- **Bare-Metal C++23 Firmware:** No RTOS, zero heap allocation, and STM32 Low-Layer drivers only, backed by host unit tests (ASan/UBSan + coverage) and automated hardware-in-the-loop verification.

## Hardware at a Glance

| Part | Details |
| :--- | :--- |
| **MCU** | STM32H7B0VBT6 (`LQFP100`, Cortex-M7 @ `122.88 MHz`, `128 KB` Flash) |
| **DAC** | TI PCM5122PWR (`SPI2` control, `SAI2_A` I2S Master TX) |
| **Headphone Amp** | TI OPA1622 (`6.35 mm` `J1` and `3.5 mm` `CN1` outputs) |
| **Power** | USB-C `5 V` → TPS7A8300 `3.3 V` LDO + TPS65131 `±9 V` split rail |
| **Design Files** | [Schematic](hardware/pcb/Clak2-schematic.pdf) · [BOM](hardware/pcb/BOM_ProductBoard_PCB1_2026-04-25.csv) · [Gerbers](hardware/pcb/Gerber_PCB1_2026-04-25.zip) · [Datasheet Manifest](hardware/reference/README.md) |

## Quick Start

### Run the WebUSB DSP Studio

Requires Node.js >= 22 and Chromium, Chrome, or Edge (on Linux, install [web/99-clak2-webusb.rules](web/99-clak2-webusb.rules) for non-root access):

```bash
cd web
npm run serve
```

Open `http://127.0.0.1:8080/` in your browser to connect, adjust EQ/crossfeed, and save presets.

### Build & Test Firmware

```bash
# Clone pinned submodules
git submodule update --init --recursive

# Run host unit tests
cd firmware
ctest --preset host-tests

# Build production STM32H7B0 firmware (build/fw.elf)
cmake --preset stm32h7b0-release && cmake --build --preset stm32h7b0-release

# Optional: run the full compliance check suite
./scripts/verify_compliance.sh
```

### Flash via ST-LINK / OpenOCD

```bash
openocd -f interface/stlink.cfg -f target/stm32h7x.cfg \
  -c "adapter speed 1000; reset_config srst_only srst_nogate connect_assert_srst; program build/fw.elf verify reset exit"
```

For LPUART debug builds, automated HIL suites, and analog loopback measurements, see [scripts/hil/README.md](firmware/scripts/hil/README.md).

## Repository Structure

```text
.
├── firmware/   # Bare-metal C++23 firmware, linker script, tests, and HIL tooling
├── web/        # Zero-dependency WebUSB DSP Studio (native ES modules + Node tests)
├── hardware/   # PCB schematic, BOM, Gerbers, 3D render, and datasheet manifest
└── util/       # Supporting clock-tree utilities
```

## Technical Documentation

- [Requirements Specification (`reqs.md`)](firmware/docs/reqs.md) — normative `[REQ-*]` contract
- [Architecture & Concurrency Map (`architecture_map.md`)](firmware/docs/architecture_map.md) — memory map, 8-region MPU, NVIC priorities, and cross-ISR state
- [Bench Verification & Baseline (`bench_verification.md`)](firmware/docs/bench_verification.md) — measured cycle counts, stack depth, HIL, and loopback baselines
- [HIL Runner Guide (`scripts/hil/README.md`)](firmware/scripts/hil/README.md) — automated HIL, WebUSB NVM tests, and loopback checks
- [WebUSB DSP Studio (`web/README.md`)](web/README.md) — browser studio setup, udev rule, and module architecture
- [Hardware Reference Datasheets](hardware/reference/README.md) — official vendor datasheet links, revisions, and SHA-256 manifest
- [Agent & Execution Guidelines](AGENTS.md) · [Firmware Guidelines](firmware/AGENTS.md) — contributor and coding-agent conventions

## License

- **Software** (`firmware/`, `web/`, `util/`): [MIT License](LICENSE-MIT) (`Copyright (c) 2026 ajwstone`).
- **Hardware** (`hardware/` — schematics, BOM, Gerbers, PCB assets): [CERN Open Hardware Licence Version 2 – Permissive (`CERN-OHL-P-2.0`)](hardware/LICENSE).
- **Third-party submodules** (`firmware/ext/`): governed by their respective upstream licenses (ST CMSIS/HAL, TinyUSB, GoogleTest).
