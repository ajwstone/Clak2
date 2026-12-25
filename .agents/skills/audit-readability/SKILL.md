---
name: audit-readability
description: Audit CLAK2 (STM32H7B0VBT6) firmware hotspot files for human cognitive load, mixed responsibilities, vestigial concurrency noise, and defensive patch scar tissue using a fast parallel flash swarm, outputting a design-first ABCDEQ refactor menu.
---

# Readability & Cognitive-Load Refactor Audit Workflow (CLAK2)

Use `/review-pr` and `/review-deep` to hunt hardware bugs and verify silicon safety. Use `/audit-readability` **after** feature waves or bug-fix passes—once `cd firmware && ./scripts/verify_compliance.sh` is already green—to consolidate defensive patches back into clean, human-readable abstractions without altering hardware semantics.

> **Model & Scope Policy**:
> - **Default (`model="flash"`)**: All read-only audit shards in [run_audit_readability.py](./scripts/run_audit_readability.py) and bounded cleanup refactors (`<= 5` files per pass) run on `flash`.
> - **Escalation Rule**: Escalate explicitly to `model="pro"` *only* if a proposed refactor changes NVIC priorities, lock hierarchies (`BASEPRI = 0x10` / `0x20`), or cross-ISR atomic synchronization.
> - **Explicit ROI Shift**: Unlike `/review-pr` and `/review-deep` (which filter out non-bug Gate 2 churn), this workflow treats **human comprehension and maintainability** as primary ROI, while strictly forbidding regressions in ITCM, DTCM, stack, latency, or Layer 3–5 safety.

---

## Tier 0 — Baseline Confirmation

Confirm the working tree builds and passes `cd firmware && ./scripts/verify_compliance.sh` (10/10 gates) so readability refactors never mask functional bugs.

---

## Tier 1 — Focused Hotspot Audit (`run_workflow`)

Launch the 3-shard `flash` readability audit via `run_workflow` (each shard inspects only 6–9 dense production files line-by-line rather than skimming the entire repo):

```python
# Replace <workspace_root> with the active workspace root path:
run_workflow(
    ScriptPath="<workspace_root>/.agents/skills/audit-readability/scripts/run_audit_readability.py",
    Description="Run flash hotspot readability and cognitive-load audit (CLAK2)",
    Args={"shards": [1, 2, 3], "files": []}
)
```

Pass `Args: {"files": ["firmware/src/target/stm32h7/sai.cpp", "firmware/inc/clak2/target/stm32h7/sai.hpp"]}` to audit a single module instead of all 3 hotspot shards.

### The 7 Cognitive-Load Smells Audited

1. **Mixed Responsibilities / File-Scope Global Sprawl**: Single translation units combining unrelated state machines or loose `g_*` globals that belong in a cohesive class.
2. **Vestigial Concurrency Ceremony**: `std::atomic`, `Locked` suffixes, or redundant double-checks remaining on strictly single-threaded superloop state.
3. **Patch Scar Tissue & Deep Nesting**: 3–4+ level nested `if/else` pyramids or repeated fault/state guards that can be flattened into linear early-return helpers while keeping every preemption check intact.
4. **Duplicated Teardown, Reset & Recovery Blocks**: Multiple call sites manually clearing overlapping subsets of flags/hardware instead of one canonical helper.
5. **Ad-Hoc Enum Range Math & Magic Protocol Literals**: Raw `<`/`>=` comparisons on enums or raw hex protocol constants instead of named `constexpr` predicates/constants.
6. **Boilerplate Burying Core Flow**: Large callback tables or pass-through wrappers obscuring initialization or superloop flow.
7. **Redundant Scratch Buffers / Obsolete Copies**: Static `.bss` buffers or unused formatters kept only for an older design.

### Strict Non-Regression Guardrails

- **Prefer subtraction over addition**: Reject proposals that add new boolean flags or state variables to "simplify" control flow.
- **Zero lock/ISR drift**: Never change NVIC priorities, `ScopedUsbBasepriLock` / `ScopedSaiDmaBasepriLock` ordering, `EnterSleepIfIdle()` `__WFE()` release, or Priority-0 `COMP_IRQHandler` `< 1 us` shutdown.
- **Zero hot-path regression**: Never bloat or pessimize `CLAK2_HOT_DSP` (`SimpleDspPipeline::ProcessToQ31`) or `CLAK2_ITCMFUNC` (`COMP_IRQHandler`, `DMA1_Stream1_IRQHandler`).

---

## Tier 2 — Design-First ABCDEQ Refactor Menu (No Edits Before Approval)

1. Spot-check the top candidate proposals against live source to verify every `file:line` citation and confirm no subtle ISR/hardware invariant would be weakened.
2. Present a concise **ABCDEQ Decision Gate** ranking the top 3–4 highest-leverage, bounded refactors (`A` = Recommended, `B`–`D` = mutually exclusive targets or scopes, `Q` = inspect a specific file first). For each option state:
   - Exact files touched,
   - **What gets deleted** (globals, atomics, duplicated blocks, magic numbers, unused buffers),
   - Hardware/ISR risk level and expected ITCM/DTCM/Flash impact.
3. Wait for the user's choice before editing any code.
4. After implementing the approved refactor, run `cd firmware && ./scripts/verify_compliance.sh` (10/10 gates) and `python3 firmware/scripts/hil/run_hil.py --elf firmware/build/fw.elf` (8/8 checks) if target code changed.
