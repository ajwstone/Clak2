"""
Antigravity `run_workflow` orchestrator for `/review-pr` (CLAK2 3-Shard Flash Audit Swarm).

Usage from the Coordinator (after `cd firmware && ./scripts/verify_compliance.sh` passes):
  run_workflow(
      ScriptPath="<workspace_root>/.agents/skills/review-pr/scripts/run_review_pr.py",
      Description="Run 3-shard flash 5-Layer embedded firmware review (CLAK2)",
      Args={"shards": [1, 2, 3], "diff_scope": "optional git diff / touched files note"}
  )
"""

import json

# Runtime primitives injected by Antigravity `run_workflow`:
phase = globals()["phase"]
parallel = globals()["parallel"]
agent = globals()["agent"]
log = globals()["log"]

SHARED_RUBRIC_PREFIX = """You are a stateless Goldfish embedded firmware auditor executing Layers 3, 4, and 5 of `firmware/docs/embedded_software_review_standard.md` on CLAK2 (STM32H7B0VBT6 C++23 bare-metal UAC1 DAC @ 122.88 MHz VOS2).
Tier 0 deterministic gates (`cd firmware && ./scripts/verify_compliance.sh` — 8/8 checks: zero heap, FPU, math flags, clang-format, Host + ASan/UBSan tests, modernization scanner + host/ARM clang-tidy, ARM Full LTO Release build, and `verify_elf.py` Layer 2 ELF codegen/placement/VFP/`.stack_sizes` depth) have ALREADY passed. Do NOT waste tokens re-auditing Layer 1/2 codegen, formatting, or syntax.

Audit Rules:
1. Focus 100% on Layer 3 (LDO/VOS2 ExitRun0Mode before RAM writes, AHBSRAM1/2EN before zeroing `.dma_buffers`, MPU before I/D-Cache, `SCB->SHCSR`, rail sequencing, `SAI2` `MCKDIV=4/2` & disable `SAIEN` before `DMAEN`, ISR error flag clears, `BASEPRI` / `__WFE()` sleep, atomic/IRQ preemption races), Layer 4 (direct line-by-line cross-check against ST LL or TinyUSB `0.21.0` DWC2 vendor source), and Layer 5 (power/clock-aware mock constraints and fault-injection test coverage).
2. Spec-Laundering Guard: If `git diff` modifies `firmware/docs/reqs.md` or `firmware/docs/bench_verification.md`, audit every changed `[REQ-*]` / acceptance criterion against `python3 firmware/scripts/query_hardware_docs.py` (`RM0455`, `DS13196`, `PM0253`, `PCM5122`) and flag unapproved requirement softening as Gate 1 `FAIL`.
3. Cite exact `file:line` and register/symbol names for every claim.
4. Keep `PASS` evidence <= 15 words per file; emit full root-cause and C++23 fix ONLY for objective `FAIL` defects, and Gate 2 proposals ONLY when saving measurable RAM/Flash/ITCM or eliminating a bug class.
"""

SHARD_SPECS = {
    1: {
        "role": "Shard 1: Silicon, Boot/ISRs & Mocks",
        "manifest": (
            "Shard 1 — Silicon Target, Boot/ISRs, PAL/BSP & Hardware Mocks:\n"
            "- Manifest: `firmware/src/main.cpp`, `firmware/linker/stm32h7b0.ld`, "
            "`firmware/inc/clak2/{common,platform,audio_profile}.hpp`, `firmware/inc/clak2/pal/*`, "
            "`firmware/inc/clak2/bsp/*`, `firmware/inc/clak2/target/stm32h7/*`, "
            "`firmware/src/target/stm32h7/*`, `firmware/test/pal/*`, `firmware/test/hw/*`, "
            "`firmware/test/mocks/*`.\n"
            "- Mandatory Vendor & Reference Cross-Check: Read `.agents/skills/clak2-hardware-register-audit/SKILL.md` "
            "for the authoritative STM32H7B0VBT6 register/quirk checklist, cross-read `firmware/src/target/stm32h7/*` "
            "against `firmware/ext/stm32h7xx-hal-driver/Inc/*` and `firmware/ext/cmsis-device-h7/Include/stm32h7b0xx.h`, "
            "query `python3 firmware/scripts/query_hardware_docs.py` for `RM0455`/`DS13196`/`PM0253` edge cases, "
            "and verify `ScopedUsbBasepriLock`/`ScopedSaiDmaBasepriLock` restore plus `firmware/test/mocks/*` parity."
        ),
    },
    2: {
        "role": "Shard 2: Drivers, Power FSM & Services",
        "manifest": (
            "Shard 2 — External Drivers, Power FSM, Status LED & Services:\n"
            "- Manifest: `firmware/inc/clak2/drv/*`, `firmware/inc/clak2/pwr/*`, "
            "`firmware/inc/clak2/svc/*`, `firmware/test/drv/*`, `firmware/test/pwr/*`, "
            "`firmware/test/svc/*`.\n"
            "- Focus: Read `.agents/skills/clak2-hardware-register-audit/SKILL.md` Section 3 (and query "
            "`python3 firmware/scripts/query_hardware_docs.py` for `PCM5122` edge cases) to verify `PCM5122` "
            "standby/reset/readback (`0x28=0x03`, `0x2B=0x01`, `0x3C=0x01`) & bounded `SPI2` timeouts, "
            "`PowerState` CAS preemption safety, `< 1 us` `COMP_IRQHandler` fault override, "
            "`EnterLowPowerStandby()` comparator disarm ordering, `status_led.hpp` mapping, volume hysteresis, "
            "non-blocking zero-heap `TelemetryReporter`, and Layer 5 fault-injection tests."
        ),
    },
    3: {
        "role": "Shard 3: DSP, USB & App Orchestration",
        "manifest": (
            "Shard 3 — DSP Pipeline, USB Middleware & Application Orchestration:\n"
            "- Manifest: `firmware/inc/tusb_config.h`, `firmware/inc/clak2/dsp/*`, "
            "`firmware/src/dsp/*`, `firmware/inc/clak2/usb/*`, `firmware/src/usb/*`, "
            "`firmware/inc/clak2/app/*`, `firmware/test/dsp/*`, `firmware/test/usb/*`, "
            "`firmware/test/app/*`, `firmware/test/support/*`, "
            "`firmware/docs/architecture_map.md` (Section 3 Concurrency Matrix).\n"
            "- Mandatory Vendor Cross-Check: Cross-read `firmware/inc/clak2/usb/*` and `firmware/src/usb/*` "
            "against `firmware/ext/tinyusb/src/{device/usbd.c,class/audio/audio_device.c,portable/synopsys/dwc2/dcd_dwc2.c}` "
            "(DWC2 `SGONAK`/`BOUTNAKEFF` RX FIFO drain under `BASEPRI=0x20`, `AUDIO_FEEDBACK_METHOD_FIFO_COUNT` "
            "initial seed & `192`/`120` thresholds, `SET_CUR(SAMPLING_FREQ)` dynamic `96/48 kHz` restart, "
            "suspend/resume/mount handling, whole-frame `ep_out_ff` reads), plus `SimpleDspPipeline` NaN flush "
            "and 4-frame taper underrun concealment."
        ),
    },
}

SHARD_SCHEMA = {
    "type": "object",
    "required": ["shard_id", "manifest_rows", "gate1_defects", "gate2_proposals"],
    "properties": {
        "shard_id": {"type": "integer"},
        "manifest_rows": {
            "type": "array",
            "items": {
                "type": "object",
                "required": ["file", "status", "evidence"],
                "properties": {
                    "file": {"type": "string"},
                    "status": {"type": "string", "enum": ["PASS", "FAIL", "UNVERIFIED"]},
                    "evidence": {"type": "string"},
                },
            },
        },
        "gate1_defects": {
            "type": "array",
            "items": {
                "type": "object",
                "required": ["severity", "layer", "location", "mechanism", "fix"],
                "properties": {
                    "severity": {"type": "string", "enum": ["CRITICAL", "MAJOR", "MINOR"]},
                    "layer": {"type": "integer"},
                    "req_id": {"type": "string"},
                    "location": {"type": "string"},
                    "mechanism": {"type": "string"},
                    "fix": {"type": "string"},
                },
            },
        },
        "gate2_proposals": {
            "type": "array",
            "items": {
                "type": "object",
                "required": ["title", "location", "roi_rationale"],
                "properties": {
                    "title": {"type": "string"},
                    "location": {"type": "string"},
                    "roi_rationale": {"type": "string"},
                },
            },
        },
    },
}

wf_args = globals().get("args") or {}
selected_ids = wf_args.get("shards") or [1, 2, 3]
diff_scope = (wf_args.get("diff_scope") or "").strip()

items = []
for sid in selected_ids:
    spec = SHARD_SPECS[int(sid)]
    scope_suffix = f"\n\nIncremental Diff Focus:\n{diff_scope}" if diff_scope else ""
    items.append(
        {
            "id": int(sid),
            "role": spec["role"],
            "prompt": f"{SHARED_RUBRIC_PREFIX}\n\nShard ID: {sid}\n{spec['manifest']}{scope_suffix}",
        }
    )

phase("Tier 1: 3-Shard Flash 5-Layer Audit (CLAK2)")
results = await parallel(  # noqa: F704
    items,
    lambda item: agent(
        prompt=item["prompt"],
        schema=SHARD_SCHEMA,
        role=item["role"],
        type_name="research",
        workspace="inherit",
        model="flash",
    ),
)

for res in results:
    log(
        f"Shard {res['shard_id']}: {len(res['manifest_rows'])} files audited, "
        f"{len(res['gate1_defects'])} Gate 1 defect(s), {len(res['gate2_proposals'])} Gate 2 proposal(s)"
    )

print(json.dumps({"shards": results}, indent=2))
