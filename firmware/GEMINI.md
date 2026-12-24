# CLAK2 Firmware Execution Contract & Model Routing

## 1. Native Plan/Execute & Model Tiers

- **Planning & Synthesis (Coordinator / Plan Mode)**: Maintains architectural context, writes Spec-First TDD plans (`Verify Upstream Spec/PDFs -> TDD Red Tests -> TDD Green Code -> Verify`), and runs `./scripts/verify_compliance.sh` once per wave.
- **One-Way Spec Authority**: `docs/reqs.md` and `docs/bench_verification.md` are human-gated normative contracts (`force_ask` in `.agents/hooks.json`). Never silently rewrite `[REQ-*]` specs to match code; sync implementation details in `docs/architecture_map.md`.
- **Direct Execution vs. Subagent Delegation**:
  - Handle routine single-module edits directly in the active execution turn.
  - Use `Model: "pro"` explicitly for multi-ISR preemption/lock-order audits, Cortex-M7 D-Cache/MPU/bus-matrix checks, and `COMP1/2` `< 1 us` fault state machines.
  - Use `Model: "flash"` explicitly for parallel read-only scouts, disjoint builder/test shards, and standard code reviews. Avoid `flash_lite`.
- **Hooks (`.agents/hooks.json`)**: Unified at repo root `.agents/`. Blocks raw `*.pdf` reads and unbounded `pdftotext` (use `firmware/scripts/query_hardware_docs.py` against `hardware/reference/`) and auto-formats edited `firmware/inc/`/`firmware/src/`/`firmware/test/` C++ files via `clang-format -i --style=file`.

## 2. Clean-Room Component Isolation

- **Zero-Accretion Single-API Policy**: Delete superseded APIs and migrate all callsites in the same atomic commit.
- **Strict One-Way Layer DAG**: `pal/` -> (`bsp/`, `dsp/`, `drv/`, `pwr/`, `target/stm32h7/`) -> `svc/` -> `usb/` / `app/` (`RULE-DAG-01`).
- **Parallel Builder Coordination**: Assign strictly disjoint file lists to parallel `Workspace: "inherit"` shards; do not run `cmake`/`ninja`/`ctest`/`verify_compliance.sh` concurrently across shards.

## 3. Tier 0 Deterministic Verification Gate

Always run `./scripts/verify_compliance.sh` before asking for human review:
1. Zero-heap allocation scanner.
2. Single-precision FPU scanner (no `double` / unsuffixed float literals).
3. No unsafe `-ffast-math` / `Ofast` / CMSIS-DSP biquads (`arm_biquad_cascade`).
4. `clang-format --dry-run -Werror` on `inc/`, `src/`, `test/`.
5. Host Google Tests (`host-tests` & `host-sanitizers` ASan/UBSan).
6. `scripts/scan_modernization_candidates.py --strict` + `scripts/run_clang_tidy.sh`.
7. ARM Cortex-M7 target build (`stm32h7b0-release`, Full LTO).
8. Layer 2 ELF codegen, memory placement & stack depth (`scripts/verify_elf.py` — zero soft-double/div64/heap, 32-byte `.dma_buffers` in AHB SRAM, ITCM/NOINIT/stack bounds, `COMP_IRQHandler` zero-VFP `< 1 us` dual-`BSRR` mute, audio hot-path VFP codegen, and `.stack_sizes` worst-case static stack depth).
9. Host test coverage gate (`scripts/check_coverage.py --min-line 95.0 --min-branch 80.0`).

## 4. 80/20 Hardware Priority & ABCDEQ Decisions

- Spend `> 80%` of manual review effort on **Layers 3, 4, and 5** (power sequencing, `ExitRun0Mode()` before RAM writes, `AHBSRAM1/2` clocking, MPU/D-Cache coherency, `SPI2` bounded timeouts, `SAI2_A` DMA stop order, TinyUSB DWC2 Slave/FIFO locking, power/clock-aware mock fault injection).
- Present architectural trade-offs and design ambiguities using **`A` (Recommended)**, **`B`..`E`** alternatives, and **`Q` (Query / Defer)**.
