"""
Antigravity `run_workflow` orchestrator for `/audit-readability` (CLAK2 Hotspot Audit).

Targets CLAK2's densest production files in tight, bounded `model="flash"` shards
specifically looking for human cognitive-load smells that `/review-pr` and `/review-deep`
filter out in favor of Gate 1 silicon defects.

Usage:
  run_workflow(
      ScriptPath="<workspace_root>/.agents/skills/audit-readability/scripts/run_audit_readability.py",
      Description="Run flash hotspot readability and cognitive-load audit (CLAK2)",
      Args={"shards": [1, 2, 3], "files": []}
  )
"""

import json

# Runtime primitives injected by Antigravity `run_workflow`:
phase = globals()["phase"]
parallel = globals()["parallel"]
agent = globals()["agent"]
log = globals()["log"]

READABILITY_RUBRIC_PREFIX = """You are a stateless Goldfish C++23 embedded firmware readability auditor on CLAK2 (STM32H7B0VBT6 bare-metal composite UAC1+WebUSB DAC @ 122.88 MHz VOS2).
Assume `cd firmware && ./scripts/verify_compliance.sh` (10/10 gates) already passes. Do NOT report formatting, clang-tidy, or speculative micro-optimizations.

Your sole mission is finding high-ROI **human comprehension & maintainability** improvements in the assigned files:
1. Mixed responsibilities or loose file-scope `g_*` globals that belong in one cohesive class.
2. Vestigial concurrency noise (`std::atomic`, `Locked` suffixes, redundant double-checks) on single-threaded superloop state.
3. Patch scar tissue: 3-4+ level nested `if/else` pyramids or repeated fault/state guards that can be flattened into linear early-return helpers WITHOUT weakening any ISR/preemption guard.
4. Duplicated reset, teardown, or recovery blocks manually clearing subsets of state in multiple places.
5. Ad-hoc enum range math (`>=` / `<`) or raw hex protocol literals that should be named `constexpr` predicates/constants.
6. Long boilerplate (e.g., callback wiring or register setup) burying boot/superloop control flow.
7. Redundant static scratch buffers, unused formatters, or copies left over from an older design.

Strict Constraints:
- Cite exact `file:line` and symbol names for every proposal.
- Prefer **subtraction and consolidation**—never propose adding new boolean flags or speculative abstractions.
- Explicitly note which ISR, `BASEPRI`, lock-order, or hardware invariants must be preserved verbatim.
- If a file is already clean and easy to read, put it in `clean_files` instead of inventing churn.
- Keep findings crisp (at most 5 highest-ROI proposals per shard) and return structured JSON via `finish`.
"""

HOTSPOT_SHARDS = {
    1: {
        "role": "Readability Shard 1: Silicon Target & LL Drivers",
        "files": [
            "firmware/src/target/stm32h7/startup.cpp",
            "firmware/src/target/stm32h7/clock.cpp",
            "firmware/src/target/stm32h7/power.cpp",
            "firmware/src/target/stm32h7/dma.cpp",
            "firmware/src/target/stm32h7/sai.cpp",
            "firmware/src/target/stm32h7/spi.cpp",
            "firmware/src/target/stm32h7/adc.cpp",
            "firmware/src/target/stm32h7/lpuart.cpp",
            "firmware/src/target/stm32h7/usb.cpp",
            "firmware/src/target/stm32h7/flash_nvm.cpp",
        ],
    },
    2: {
        "role": "Readability Shard 2: External Drivers, Power FSM & Services",
        "files": [
            "firmware/inc/clak2/drv/pcm5122.hpp",
            "firmware/inc/clak2/pwr/power.hpp",
            "firmware/inc/clak2/pwr/power_fsm.hpp",
            "firmware/inc/clak2/pwr/status_led.hpp",
            "firmware/inc/clak2/svc/volume_controller.hpp",
            "firmware/inc/clak2/svc/telemetry.hpp",
            "firmware/inc/clak2/svc/dsp_codec.hpp",
            "firmware/inc/clak2/svc/dsp_command.hpp",
            "firmware/inc/clak2/svc/webusb_protocol.hpp",
            "firmware/inc/clak2/svc/preset_nvm_store.hpp",
        ],
    },
    3: {
        "role": "Readability Shard 3: DSP, USB & App Coordination",
        "files": [
            "firmware/inc/clak2/dsp/sample_conversion.hpp",
            "firmware/inc/clak2/dsp/dsp_chain.hpp",
            "firmware/inc/clak2/dsp/bs2b_crossfeed.hpp",
            "firmware/inc/clak2/dsp/soft_clipper.hpp",
            "firmware/inc/clak2/dsp/svf_eq.hpp",
            "firmware/inc/clak2/dsp/simple_dsp_pipeline.hpp",
            "firmware/src/dsp/dsp_coeffs.cpp",
            "firmware/src/dsp/simple_dsp_pipeline.cpp",
            "firmware/inc/clak2/usb/vendor_bulk_driver.hpp",
            "firmware/src/usb/audio_callbacks.cpp",
            "firmware/src/usb/audio_source.cpp",
            "firmware/src/usb/usb_descriptors.cpp",
            "firmware/inc/clak2/app/audio_stream_controller.hpp",
            "firmware/inc/clak2/app/system_manager.hpp",
            "firmware/src/main.cpp",
        ],
    },
}

READABILITY_SCHEMA = {
    "type": "object",
    "required": ["shard_name", "proposals", "clean_files"],
    "properties": {
        "shard_name": {"type": "string"},
        "proposals": {
            "type": "array",
            "items": {
                "type": "object",
                "required": [
                    "title",
                    "location",
                    "smell_category",
                    "what_gets_deleted",
                    "proposed_shape",
                    "safety_invariants_to_preserve",
                    "risk_level",
                ],
                "properties": {
                    "title": {"type": "string"},
                    "location": {"type": "string"},
                    "smell_category": {
                        "type": "string",
                        "enum": [
                            "mixed_responsibilities",
                            "vestigial_concurrency",
                            "deep_nesting_scar_tissue",
                            "duplicated_reset_teardown",
                            "enum_math_or_magic_literals",
                            "boilerplate_burying_flow",
                            "redundant_buffer_or_copy",
                        ],
                    },
                    "what_gets_deleted": {"type": "string"},
                    "proposed_shape": {"type": "string"},
                    "safety_invariants_to_preserve": {"type": "string"},
                    "risk_level": {"type": "string", "enum": ["LOW", "MEDIUM"]},
                },
            },
        },
        "clean_files": {"type": "array", "items": {"type": "string"}},
    },
}

wf_args = globals().get("args") or {}
custom_files = wf_args.get("files") or []
selected_shards = wf_args.get("shards") or [1, 2, 3]

items = []
if custom_files:
    manifest = "\n".join(f"- `{path}`" for path in custom_files)
    items.append(
        {
            "role": "Readability Audit: Targeted Files",
            "prompt": f"{READABILITY_RUBRIC_PREFIX}\n\nShard Name: Targeted Files\nAssigned Files:\n{manifest}",
        }
    )
else:
    for sid in selected_shards:
        spec = HOTSPOT_SHARDS[int(sid)]
        manifest = "\n".join(f"- `{path}`" for path in spec["files"])
        items.append(
            {
                "role": spec["role"],
                "prompt": f"{READABILITY_RUBRIC_PREFIX}\n\nShard Name: {spec['role']}\nAssigned Files:\n{manifest}",
            }
        )

phase("Tier 1: Flash Hotspot Readability Audit (CLAK2)")
results = await parallel(  # noqa: F704
    items,
    lambda item: agent(
        prompt=item["prompt"],
        schema=READABILITY_SCHEMA,
        role=item["role"],
        type_name="research",
        workspace="inherit",
        model="flash",
    ),
)

for res in results:
    log(
        f"{res['shard_name']}: {len(res['proposals'])} proposal(s), "
        f"{len(res['clean_files'])} clean file(s)"
    )

print(json.dumps({"shards": results}, indent=2))
