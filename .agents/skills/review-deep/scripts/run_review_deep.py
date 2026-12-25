"""
Antigravity `run_workflow` orchestrator for `/review-deep` (CLAK2 2-Wave Deep Audit).

Enforces:
- Wave 1 -> Wave 2 rate-limit staggering (`pipeline` of `parallel` waves).
- Explicit `model="pro"` (or `"flash"` when `fast_only=True`) on `Lens 2A` and `Lens 2B`,
  with explicit `model="flash"` on Lenses `1`, `3A`, `3B`, and `4`.
- Focused core production manifests on `Lens 2A` (15 files) and `Lens 2B` (16 files).
- Portable subagent default (`portable_agents=True` uses built-in `research`;
  pass `portable_agents=False` to opt into global `egm-design` / `egm-zoom-out`).

Usage (after `cd firmware && ./scripts/verify_compliance.sh` passes):
  run_workflow(
      ScriptPath="<workspace_root>/.agents/skills/review-deep/scripts/run_review_deep.py",
      Description="Run 2-wave 4-Lens deep architectural & 10-scenario FMEA audit (CLAK2)",
      Args={"skip_lens3": False, "fast_only": False, "portable_agents": True}
  )
"""

import json

# Runtime primitives injected by Antigravity `run_workflow`:
phase = globals()["phase"]
parallel = globals()["parallel"]
pipeline = globals()["pipeline"]
agent = globals()["agent"]
log = globals()["log"]

STATIC_DEEP_PREFIX = """You are a stateless Goldfish embedded firmware auditor executing `/review-deep` on CLAK2 (STM32H7B0VBT6 C++23 bare-metal composite UAC1+WebUSB DAC @ 122.88 MHz VOS2).
Tier 0 deterministic gates (`cd firmware && ./scripts/verify_compliance.sh` — 10/10 checks including zero heap, float literals, math flags, clang-format, host/ASan/UBSan tests, modernization scanner + host/ARM clang-tidy, ARM Full LTO Release build, `verify_elf.py` Layer 2 ELF codegen/placement/VFP/`.stack_sizes` depth, `check_coverage.py` >=95% line / >=80% branch host coverage, and Check 10 WebUSB Node unit tests) have ALREADY passed. Do NOT re-audit Layer 1/2 syntax, codegen, or formatting.

Global Rules:
1. Cite exact `file:line` and register/symbol names for every claim.
2. Keep `PASS` findings concise; provide full multi-step failure traces and C++23 fixes ONLY for objective `FAIL` / `PARTIAL` / `DRIFT` findings.
3. Evaluate any undocumented cross-ISR shared state (`concurrency_deltas`) first as an architectural defect to eliminate in code (file under `gate1_defects` if unsafe), NOT merely a doc gap to silence in `firmware/docs/architecture_map.md`.
4. Keep your total narrative concise (`<= 75` lines equivalent) and return structured JSON via `finish`.
"""

LENS_SCHEMA = {
    "type": "object",
    "required": ["lens", "concurrency_deltas", "gate1_defects", "gate2_simplifications", "fmea_scores", "preserve_list"],
    "properties": {
        "lens": {"type": "string"},
        "concurrency_deltas": {"type": "array", "items": {"type": "string"}},
        "gate1_defects": {
            "type": "array",
            "items": {
                "type": "object",
                "required": ["severity", "location", "trace", "fix"],
                "properties": {
                    "severity": {"type": "string", "enum": ["CRITICAL", "MAJOR", "MINOR"]},
                    "scenario_or_req": {"type": "string"},
                    "location": {"type": "string"},
                    "trace": {"type": "string"},
                    "fix": {"type": "string"},
                },
            },
        },
        "gate2_simplifications": {
            "type": "array",
            "items": {
                "type": "object",
                "required": ["title", "location", "roi"],
                "properties": {
                    "title": {"type": "string"},
                    "location": {"type": "string"},
                    "roi": {"type": "string"},
                },
            },
        },
        "fmea_scores": {
            "type": "array",
            "items": {
                "type": "object",
                "required": ["scenario", "status", "evidence"],
                "properties": {
                    "scenario": {"type": "string"},
                    "status": {"type": "string", "enum": ["PASS", "PARTIAL", "FAIL", "N/A"]},
                    "evidence": {"type": "string"},
                },
            },
        },
        "preserve_list": {"type": "array", "items": {"type": "string"}},
    },
}

wf_args = globals().get("args") or {}
skip_lens3 = bool(wf_args.get("skip_lens3", False))
deep_model = "flash" if wf_args.get("fast_only", False) else "pro"
portable_agents = bool(wf_args.get("portable_agents", True))
design_agent = "research" if portable_agents else "egm-design"
zoom_agent = "research" if portable_agents else "egm-zoom-out"

wave1_tasks = [
    {
        "role": "Lens 2A: HW/Power/SPI2/DMA1/NVM Preemption & FMEA",
        "type_name": design_agent,
        "model": deep_model,
        "prompt": STATIC_DEEP_PREFIX + """
Persona: Hostile Design & Preemption Critic (assume every unguarded shared variable, lock inversion, Flash bus stall, and hardware fault path will fail on real silicon).
Lens: Lens 2A — Hardware/Power/SPI2/DMA1/DTS/NVM Preemption & FMEA (Scenarios 1, 2, 5, 7, 8, 9).
SCOPE GUIDELINE: Start from the 15 core production files below and use targeted searches only to trace callers, ISR handlers, or lock boundaries. Stay focused on production code rather than `test/*`.
INTERLEAVING PROOF RULE: Every concurrency/preemption `gate1_defects` entry MUST include an explicit interleaving proof (`Context A @ file:line [locks held] -> preempted by Context B [Prio N] @ file:line -> violated invariant`); drop any candidate that does not survive lock/priority verification.

Closed-Set Manifest (15 files):
1. `firmware/docs/architecture_map.md`
2. `firmware/src/target/stm32h7/startup.cpp`
3. `firmware/src/main.cpp`
4. `firmware/inc/clak2/pal/nvic.hpp`
5. `firmware/src/target/stm32h7/power.cpp`
6. `firmware/src/target/stm32h7/spi.cpp`
7. `firmware/src/target/stm32h7/sai.cpp`
8. `firmware/src/target/stm32h7/dma.cpp`
9. `firmware/src/target/stm32h7/adc.cpp`
10. `firmware/src/target/stm32h7/watchdog.cpp`
11. `firmware/inc/clak2/drv/pcm5122.hpp`
12. `firmware/inc/clak2/app/system_manager.hpp`
13. `firmware/src/target/stm32h7/flash_nvm.cpp`
14. `firmware/inc/clak2/svc/preset_nvm_store.hpp`
15. `firmware/inc/clak2/svc/dsp_codec.hpp`

Tasks:
- Audit preemption (`Prio 0 COMP_IRQn` -> `Prio 1 OTG_HS_IRQn` -> `Prio 2 DMA1_Stream1/SAI2` -> `Prio 3 DTS_IRQn` -> `Prio 4 SysTick` -> `Prio 5 DMA1_Stream0` -> `Superloop`), 8-region MPU (`ConfigureMpu8Regions()`), `BASEPRI=0x10` / `0x20`, `__WFE()` release, and `firmware/docs/architecture_map.md` Section 3 completeness.
- Score Hostile FMEA Scenarios 1 (Cold Boot / USB Suspend > 500 ms `IWDG1`), 2 (Rail brownout `< 1 us` `COMP_IRQHandler` & disarm ordering), 5 (Stuck `SPI2` / unresponsive `PCM5122`), 7 (`DMA1` `TE`/`DME`/`FE` & `SAI2` `OVRUDR`/`WCKCFG` recovery cap), 8 (`HardFault`/`BusFault`/`UsageFault`/`MemManage` `SHCSR=0x00070000`, `DTCM_EMERGENCY`, `.noinit`), and 9 (Live Flash NVM erase/program from `AXISRAM_RX`, guarded `KEYR1`, `FLASH_SR_QW`, `PresetNvmStore` ping-pong commit-last, boot-only `BFHFNMIGN+FAULTMASK=1` torn ECC recovery before `BeginRailStartup()`/`ArmComparators()`, zero audio underruns during live `NVM_SAVE`).
""",
    },
    {
        "role": "Lens 1: Architecture & Simplicity Zoom-Out",
        "type_name": zoom_agent,
        "model": "flash",
        "prompt": STATIC_DEEP_PREFIX + """
Persona: Skeptical Architect (prioritize high-altitude simplicity, minimalism, subtraction, and YAGNI).
Lens: Lens 1 — Adversarial Architecture & Simplicity Zoom-Out.
Inspect `firmware/inc/clak2/**`, `firmware/src/**`, and `firmware/docs/architecture_map.md` to challenge:
1. State-space sprawl (overlapping flags/enums/caches across `PowerState`, `seq_step_`, `usb_suspended_`, `dac_.IsInitialized()`, `AudioStreamController`, `SystemManager`, `WebUsbDspService`, `PresetNvmStore`).
2. Indirection/template complexity whose ITCM/DTCM/Flash/cognitive cost exceeds its ROI.
3. Test-vs-production codepath divergence hiding target behavior.
4. Populate `preserve_list` with high-leverage architectural choices that must NOT be regressed.
""",
    },
]

if not skip_lens3:
    wave1_tasks.append(
        {
            "role": "Lens 3A: Silicon Target & ST LL Vendor Audit",
            "type_name": "research",
            "model": "flash",
            "prompt": STATIC_DEEP_PREFIX + """
Lens: Lens 3A — 5-Layer Silicon Target, Boot/ISRs, Flash NVM & ST LL Vendor Cross-Check.
Read `.agents/skills/clak2-hardware-register-audit/SKILL.md` for the authoritative STM32H7B0VBT6 register, 8-region MPU, `ADC_VER_V5_3` `/2`, `LPUART1` TX+RX, Bank 1 Flash NVM, and silicon quirk checklist. Cross-read `firmware/inc/clak2/target/stm32h7/*`, `firmware/src/target/stm32h7/*`, and `firmware/test/mocks/*` directly against `firmware/ext/stm32h7xx-hal-driver` and `firmware/ext/cmsis-device-h7`, query `python3 firmware/scripts/query_hardware_docs.py` for any `RM0455`/`DS13196`/`PM0253` edge cases, and verify power/clock-aware mock fidelity.
""",
        }
    )

wave2_tasks = [
    {
        "role": "Lens 2B: USB/TinyUSB <-> Audio ISR FMEA",
        "type_name": design_agent,
        "model": deep_model,
        "prompt": STATIC_DEEP_PREFIX + """
Persona: Hostile Design & Preemption Critic (assume every unguarded shared variable, lock inversion, and USB/ISR race will fail under real host bursts).
Lens: Lens 2B — USB/TinyUSB <-> Audio ISR Preemption & FMEA (Scenarios 3, 4, 6, 10).
SCOPE GUIDELINE: Start from the 16 core files below plus targeted `StartLine..EndLine` slices in `firmware/ext/tinyusb/src/{device/usbd.c,class/audio/audio_device.c,portable/synopsys/dwc2/dcd_dwc2.c}`, using targeted searches only to trace callers or lock boundaries. Stay focused on production code rather than `test/*`.
INTERLEAVING PROOF RULE: Every concurrency/preemption `gate1_defects` entry MUST include an explicit interleaving proof (`Context A @ file:line [locks held] -> preempted by Context B [Prio N] @ file:line -> violated invariant`); drop any candidate that does not survive lock/priority verification.

Closed-Set Manifest (16 files):
1. `firmware/docs/architecture_map.md`
2. `firmware/inc/tusb_config.h`
3. `firmware/src/main.cpp`
4. `firmware/inc/clak2/usb/usb_descriptors.hpp`
5. `firmware/src/usb/usb_descriptors.cpp`
6. `firmware/inc/clak2/usb/audio_callbacks.hpp`
7. `firmware/src/usb/audio_callbacks.cpp`
8. `firmware/inc/clak2/usb/audio_source.hpp`
9. `firmware/src/usb/audio_source.cpp`
10. `firmware/inc/clak2/audio_profile.hpp`
11. `firmware/inc/clak2/app/audio_stream_controller.hpp`
12. `firmware/inc/clak2/app/system_manager.hpp`
13. `firmware/inc/clak2/usb/vendor_bulk_driver.hpp`
14. `firmware/inc/clak2/svc/webusb_protocol.hpp`
15. `firmware/inc/clak2/svc/dsp_codec.hpp`
16. `firmware/ext/tinyusb/src/class/vendor/vendor_device.c`

Tasks:
- Audit `Prio 1 (OTG_HS_IRQn)` <-> `Prio 2 (DMA1_Stream1)` <-> `Superloop` (`tud_task()` under `BASEPRI=0x20` vs inner `ScopedUsbBasepriLock` `0x10`, RM0455 §62.15.6 `SGONAK`/`BOUTNAKEFF`, `ep_out_ff` clears, `AUDIO_FEEDBACK_METHOD_FIFO_COUNT` seeding & updates, Vendor Bulk EP `0x02`/`0x82` isolation, and lock-free `coeff_slots_[2]` double-buffer swap).
- Score Hostile FMEA Scenarios 3 (Hot-unplug / bus reset / rapid `SET_INTERFACE` & `SET_CONFIGURATION` burst), 4 (Dynamic `SET_CUR(SAMPLING_FREQ)` `96 kHz <-> 48 kHz` while streaming), 6 (`ep_out_ff` underrun, 4-frame taper, burst sawtooth, suspend edge), and 10 (WebUSB bulk burst / malformed CRC-32 resync / disconnect during streaming).
""",
    },
    {
        "role": "Lens 4: Math, Protocol, HIL & Docs Parity",
        "type_name": "research",
        "model": "flash",
        "prompt": STATIC_DEEP_PREFIX + """
Lens: Lens 4 — Mathematical, Protocol, HIL & Requirements End-to-End Audit.
Cross-check `firmware/docs/reqs.md`, `firmware/docs/architecture_map.md`, `firmware/docs/bench_verification.md`, `firmware/inc/clak2/dsp/*`, `firmware/src/dsp/*`, `firmware/inc/clak2/usb/*`, `firmware/src/usb/*`, `firmware/inc/clak2/svc/*`, and `firmware/scripts/hil/{hil_checks.py,webusb_test.py,audio_loopback.py}`.
- Verify 4-stage `DspChain` (`DcBlocker` NaN sanitization, `SvfEq<10>` Cytomic ZDF stability & bounds, `Bs2bCrossfeed` pure-IIR/ITD 0 dB mono unity, `SoftClipper` C1 cubic bounds), `Pcm24BitPacked` unaligned load safety, Q31 saturation bounds, `PresetNvmStore` (`128 B` slot, CRC-32, commit word last, projected erase count), `dsp_codec.hpp` (`88 B` wire format), composite UAC1+IAD+Vendor Bulk descriptors (`208 B` config, `57 B` BOS, `178 B` MS OS 2.0, `96 kHz` first), `FIFO_COUNT` threshold math (`1152 B` / `720 B` / `480 B`), and documentation/HIL parity.
""",
    },
]

if not skip_lens3:
    wave2_tasks.append(
        {
            "role": "Lens 3B: Drivers, Power FSM, DSP & Mocks",
            "type_name": "research",
            "model": "flash",
            "prompt": STATIC_DEEP_PREFIX + """
Lens: Lens 3B — 5-Layer External Drivers, Power FSM, Status LED, Services, DSP & Test Mock Fidelity.
Audit `firmware/inc/clak2/{drv,pwr,svc,dsp}/*`, `firmware/src/dsp/*`, and `firmware/test/{drv,pwr,svc,dsp,usb,app,mocks,support}/*` for Layer 3–5 compliance, including NaN/underrun concealment tests, 4-stage `DspChain` math tests, `PresetNvmStore` torn-ECC & rotation tests, `WebUsbDspService` / `DspCommandProcessor` protocol tests, suspend/resume rail-gating tests, power/clock-aware mock rejection, and fault-injection coverage.
""",
        }
    )


async def run_wave(wave_info):
    phase(wave_info["name"])
    return await parallel(
        wave_info["tasks"],
        lambda t: agent(
            prompt=t["prompt"],
            schema=LENS_SCHEMA,
            role=t["role"],
            type_name=t["type_name"],
            workspace="inherit",
            model=t["model"],
        ),
    )


waves = [
    {"name": "Wave 1: Lens 2A + Lens 1" + ("" if skip_lens3 else " + Lens 3A"), "tasks": wave1_tasks},
    {"name": "Wave 2: Lens 2B + Lens 4" + ("" if skip_lens3 else " + Lens 3B"), "tasks": wave2_tasks},
]

wave_results = await pipeline(waves, run_wave)  # noqa: F704
flat_results = [res for wave in wave_results for res in wave]

for res in flat_results:
    log(
        f"{res['lens']}: {len(res['gate1_defects'])} Gate 1 defect(s), "
        f"{len(res['gate2_simplifications'])} Gate 2 item(s), "
        f"{len(res['concurrency_deltas'])} concurrency delta(s)"
    )

print(json.dumps({"lenses": flat_results}, indent=2))
