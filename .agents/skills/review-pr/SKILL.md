---
name: review-pr
description: Execute the 5-Layer CLAK2 Embedded Software Review Standard and convergent defect audit using Tier 0 deterministic CLI gates and a cache-friendly 3-Shard flash read-only review swarm.
---

# Authoritative 5-Layer Embedded Software Review Workflow (CLAK2)

Execute the Five-Layer Embedded Verification Standard (`firmware/docs/embedded_software_review_standard.md`) by pairing **9-gate deterministic CLI enforcement (Tier 0)** with a cache-friendly **3-Shard Read-Only (`model="flash"`) Audit Swarm (Tier 1)** and **Two-Gate Convergence Synthesis (Tier 2)**.

> **Model & Tooling Policy**:
> - **Coordinator**: Runs Tier 0 CLI gates once upfront, dispatches Tier 1 via `run_workflow` ([run_review_pr.py](./scripts/run_review_pr.py)), and performs Tier 2 live-source verification and ABCDEQ synthesis.
> - **Tier 1 Review Shards** run as read-only `type_name="research"` agents with **`model="flash"`** (enforced in code by [run_review_pr.py](./scripts/run_review_pr.py)). Because Tier 0 already proves Layer 1 & Layer 2 compliance, all 3 shards dedicate 100% of their tokens to adversarial **Layers 3, 4, and 5** source, concurrency, and vendor cross-checking.
> - **Incremental vs. Full Mode**: Pass `Args: {"shards": [1, 3], "diff_scope": "..."}` to `run_workflow` for targeted diffs affecting 1–2 subsystems, or omit `Args` to run all 3 shards in parallel.

---

## Tier 0 — Deterministic CLI Gates ("Never Find the Same Bug Twice with an LLM")

Run `cd firmware && ./scripts/verify_compliance.sh` **once in the coordinator** before launching any review agents. If any of the 9 gates fail (Zero Heap, Single-Precision FPU, Math Flags, `clang-format`, Host + ASan/UBSan tests, Modernization Scanner + host/ARM `clang-tidy`, ARM Full LTO Release build, Layer 2 ELF codegen/placement & `.stack_sizes` worst-case stack depth via `verify_elf.py`, Host Test Coverage via `check_coverage.py`), fix the deterministic failure immediately before spawning LLM review shards.

---

## Tier 1 — Automated `run_workflow` Dispatch

Launch the 3-Shard `flash` swarm in a single tool call via `run_workflow`. Authoritative shard rubrics, closed-set manifests, and JSON output schemas live in [run_review_pr.py](./scripts/run_review_pr.py); authoritative STM32H7B0 / PCM5122 / TinyUSB `0.21.0` register & quirk checklists live in `.agents/skills/clak2-hardware-register-audit/SKILL.md` and `firmware/scripts/query_hardware_docs.py`:

```python
# Replace <workspace_root> with the active workspace root path:
run_workflow(
    ScriptPath="<workspace_root>/.agents/skills/review-pr/scripts/run_review_pr.py",
    Description="Run 3-shard flash 5-Layer embedded firmware review (CLAK2)",
    Args={"shards": [1, 2, 3], "diff_scope": ""}
)
```

| Shard | Model / Type | Scope & Vendor Cross-Check |
| :--- | :--- | :--- |
| **Shard 1** | `model="flash"` (`research`) | Silicon target (`firmware/src/main.cpp`, `firmware/linker/stm32h7b0.ld`, `pal/`, `bsp/`, `target/stm32h7/` incl. `flash_nvm.{hpp,cpp}`, `ConfigureMpu8Regions()` 8-region MPU, pure-ITCM Region 5/`DTCM_RO`/`FLASH_NVM`, `LPUART1` TX+RX, `ADC_VER_V5_3` `/2`, `test/{pal,hw,mocks}/`) vs. `firmware/ext/stm32h7xx-hal-driver`, `firmware/ext/cmsis-device-h7`, `.agents/skills/clak2-hardware-register-audit/SKILL.md`, and `query_hardware_docs.py`. |
| **Shard 2** | `model="flash"` (`research`) | External drivers, Power FSM, LED & services (`drv/`, `pwr/`, `svc/`, `test/{drv,pwr,svc}/`): `PCM5122` `SPI2` contracts, `PowerState` CAS & `< 1 us` `COMP_IRQHandler`, USB suspend standby, volume hysteresis, non-blocking `LPUART1` telemetry & `DspCommandProcessor`, `WebUsbDspService`, `dsp_codec.hpp`, `PresetNvmStore` (2-sector ping-pong, CRC-32, dedup, `2 s` cooldown), and Layer 5 fault injection. |
| **Shard 3** | `model="flash"` (`research`) | DSP, USB middleware & app orchestration (`dsp/`, `usb/`, `app/`, `test/{dsp,usb,app,support}/`, `docs/architecture_map.md` §3): 4-stage `DspChain` (`DcBlocker`, `SvfEq<10>`, `Bs2bCrossfeed`, `SoftClipper`) + 2-slot `coeff_slots_`, composite UAC1+IAD+Vendor Bulk (`208 B` config, `57 B` BOS, `178 B` MS OS 2.0), `TinyUsbVendorBulkDriver` vs. `firmware/ext/tinyusb/src/{device/usbd.c,class/audio/audio_device.c,class/vendor/vendor_device.c,portable/synopsys/dwc2/dcd_dwc2.c}`. |

---

## Tier 2 — Two-Gate Synthesis & Convergence Protocol

Cross-check shard findings against live source files to eliminate false positives, then present:
1. **Gate 1 — Mandatory Layer 1–5 Correctness Defects (Release-Blocking)**: Ranked by real-silicon impact with exact `file:line`, failure mechanism, and C++23 fix direction. Declare **Defect-Complete** when Gate 1 has zero `[FAIL]` items and Tier 0 passes.
2. **Gate 2 — Optional Architectural Trade-offs (Non-Blocking / ROI-Filtered via ABCDEQ)**.
