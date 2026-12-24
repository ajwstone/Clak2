# dac_stm32h7b (CLAK2) Agent Guidelines

Firmware lives in [`firmware/`](firmware/). Read [`firmware/AGENTS.md`](firmware/AGENTS.md) and [`firmware/GEMINI.md`](firmware/GEMINI.md) before modifying code, specs, or build files.

- Target: **STM32H7B0VBT6** (`LQFP100`, Cortex-M7 @ `122.88 MHz`, `VOS2`, LDO-only, `128 KB` Flash, 16 KB I-Cache + 16 KB D-Cache, MPU).
- Hardware reference PDFs and schematics live in `hardware/reference/` and `hardware/pcb/` (never read raw `*.pdf` directly; use `firmware/scripts/query_hardware_docs.py`).
- Preserve `firmware/firmware.ioc`, `firmware/ext/` submodules (`stm32h7xx-hal-driver`, `cmsis-device-h7`, `cmsis-core`, `tinyusb`, `googletest`), `hardware/`, and `util/`.
- Run builds, tests, and compliance checks from `firmware/`: `ctest --preset host-tests`, `ctest --preset host-sanitizers`, and `./scripts/verify_compliance.sh`.
