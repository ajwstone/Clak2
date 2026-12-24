---
name: review-deep
description: Execute the 4-Lens Deep Architectural, Cross-Cut Preemption/FMEA (8 hostile scenarios), 5-Layer Vendor, and Numerical/Requirements Audit for CLAK2 milestone and pre-release sign-off.
---

# Authoritative 4-Lens Deep Firmware Review Workflow (CLAK2)

Use `/review-pr` for routine PRs and incremental diffs. Use `/review-deep` selectively for **pre-1.0 / release-milestone sign-off** and major architectural refactors to break checklist tunnel vision, expose cross-shard preemption bugs, and challenge architectural complexity.

> **Model & Orchestration Policy**:
> - **Tier 0 CLI Gate**: Run `cd firmware && ./scripts/verify_compliance.sh` (8/8 gates) once in the Coordinator before launching review lenses.
> - **Coordinator**: Invokes [run_review_deep.py](./scripts/run_review_deep.py) via `run_workflow`, performs cross-cut preemption synthesis, verifies every candidate finding against live source, and presents final ABCDEQ triage.
> - **Lens 2A & Lens 2B**: Run explicitly on **`model="pro"`** (pass `fast_only: true` to fall back to `"flash"` under quota limits; `portable_agents` defaults to `true` using built-in `research`—pass `false` to opt into global `egm-design` / `egm-zoom-out`).
> - **Lenses 1, 3A, 3B, 4**: Run explicitly on **`model="flash"`**.
> - **Automated 2-Wave Stagger (`run_workflow`)** (prevents API `429` burst exhaustion):
>   ```python
>   # Replace <workspace_root> with the active workspace root path:
>   run_workflow(
>       ScriptPath="<workspace_root>/.agents/skills/review-deep/scripts/run_review_deep.py",
>       Description="Run 2-wave 4-Lens deep architectural & 8-scenario FMEA audit (CLAK2)",
>       Args={"skip_lens3": False, "fast_only": False, "portable_agents": True}
>   )
>   ```
>   - **Wave 1**: `Lens 2A` (`pro`) + `Lens 1` (`flash`) + `Lens 3A` (`flash`).
>   - **Wave 2**: `Lens 2B` (`pro`) + `Lens 4` (`flash`) + `Lens 3B` (`flash`).
>
> **Coordinator & Scope Guardrails**:
> 1. **Zero Bulk Reading in the Coordinator**: Run `run_workflow`, read structured JSON outputs, and spot-check narrow `StartLine..EndLine` slices only on `[FAIL]` / `[DRIFT]` items.
> 2. **Interleaving Proof Rule (`Lens 2A` / `Lens 2B`)**: Every concurrency `FAIL` MUST include an explicit preemption-interleaving proof (`Context A @ file:line [locks held] -> preempted by Context B [Prio N] @ file:line -> violated invariant`).

---

## Tier 0 — Deterministic CLI Gate (Prerequisite)

Confirm `cd firmware && ./scripts/verify_compliance.sh` passes 8/8 gates before starting LLM lenses.

---

## Tier 1 — Four Orthogonal Review Lenses & 8 Hostile FMEA Scenarios

### Lens 1 — Adversarial Architecture & Simplicity Zoom-Out (`flash`)
Challenge state-space sprawl (`PowerState` vs. `seq_step_` vs. `usb_suspended_` vs. `dac_.IsInitialized()` vs. `IsStreaming()`), indirection/template ROI, test-vs-production parity, and populate the "Do Not Touch" `preserve_list`.

### Lens 2A — Hardware/Power/SPI2/DMA1/DTS Preemption & FMEA (`pro`, fallback `flash`)
Map `Prio 0 (COMP_IRQn)` -> `Prio 2 (DMA1_Stream1/SAI2)` -> `Prio 3 (DTS_IRQn)` -> `Prio 4 (SysTick)` -> `Prio 5 (DMA1_Stream0)` -> `Superloop`, and score:
- **Scenario 1 — Cold Boot / Unattached USB / USB Suspend > 500 ms**: `IWDG1` stays fed when rails are intentionally OFF in standby; pre-`IWDG1` init failures cannot brick startup.
- **Scenario 2 — Analog Rail Brownout / Ripple Bounce**: `COMP_IRQHandler` Prio-0 ITCM `< 1 us` `RAIL_EN=0` & `DAC_XSMT=0`, zero EXTI storm, and comparator disarm before intentional suspend shutdown.
- **Scenario 5 — Stuck `SPI2` Bus / Unresponsive `PCM5122`**: Bounded timeouts strictly in superloop, retry cap, zero `SPI2` calls inside ISRs or `tud_task()`.
- **Scenario 7 — Silent `DMA1` Error (`TE`/`DME`/`FE`) or `SAI2` `OVRUDR`/`WCKCFG`**: Error IRQs enabled, flags cleared, bounded recovery cap stops watchdog feeding on persistent stall.
- **Scenario 8 — `HardFault` / `BusFault` / `UsageFault` / `MemManage` (MPU Stack Guard) / `.noinit`**: `SCB->SHCSR = 0x00070000`, `EMERGENCY_RAM` stack switch, `< 1 us` mute, warm-reset `g_fault_diag` survival.

### Lens 2B — USB/TinyUSB <-> Audio ISR Preemption & FMEA (`pro`, fallback `flash`)
Map `Prio 1 (OTG_HS_IRQn)` <-> `Prio 2 (DMA1_Stream1)` <-> `Superloop` (`tud_task()` under `BASEPRI = 0x20` per RM0455 §62.15.6), and score:
- **Scenario 3 — USB Hot-Unplug / Bus Reset / Rapid `SET_INTERFACE` & `SET_CONFIGURATION` Burst**: `SGONAK`/`BOUTNAKEFF` never deadlocks; TinyUSB and `SystemManager` alt/rate/suspend states cannot desync.
- **Scenario 4 — Dynamic `SET_CUR(SAMPLING_FREQ)` `96 kHz ↔ 48 kHz` During Streaming**: Clean `SAI2` `MCKDIV` reconfiguration, FIFO clear, `AUDIO_FEEDBACK_METHOD_FIFO_COUNT` threshold update (`1152 B` vs `720 B`), and zero stale audio bursts.
- **Scenario 6 — `ep_out_ff` Underrun / Burst Sawtooth / Unread Suspend Edge**: Whole-frame reads under `ScopedUsbBasepriLock`, 4-frame linear taper concealment, no stale reads, and clean `EnterLowPowerStandby()` transition.

### Lens 3A & 3B — 5-Layer Vertical Vendor & Mock Fidelity Audit (`flash`)
- **Lens 3A** (Wave 1): Silicon target (`firmware/src/target/stm32h7/*`), boot/MPU/ISRs, ST LL (`firmware/ext/stm32h7xx-hal-driver`, `cmsis-device-h7`) cross-check, `query_hardware_docs.py` queries (`RM0455`/`DS13196`/`PM0253`), and mock fidelity.
- **Lens 3B** (Wave 2): External drivers (`PCM5122`), `PowerStateMachine`, `status_led`, `VolumeController`, `TelemetryReporter`, `SimpleDspPipeline`, and fault-injection tests.

### Lens 4 — Mathematical, Protocol, HIL & Requirements End-to-End Audit (`flash`)
Cross-check `firmware/docs/reqs.md`, `firmware/docs/architecture_map.md`, `firmware/docs/bench_verification.md`, DSP math (`DcBlocker`, `Pcm24BitPacked` unaligned loads, Q31 saturation), UAC1 descriptors (`177 B`, `96 kHz` first), `FIFO_COUNT` feedback math, and `firmware/scripts/hil/hil_checks.py` parity.

---

## Tier 2 — Coordinator Synthesis & ABCDEQ Triage

Verify every subagent finding against live source files before reporting:
1. **System Preemption & Concurrency Delta** (treat undocumented cross-ISR state first as a code defect, not merely a doc omission).
2. **Gate 1 — Release-Blocking Defects (`CRITICAL` / `MAJOR`)**.
3. **Gate 2 — Structural Simplifications + Preserve List**.
4. **8-Scenario FMEA Scorecard** (`PASS` / `PARTIAL` / `FAIL`).
5. **ABCDEQ Remediation Plan**.
