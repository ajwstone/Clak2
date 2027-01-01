#!/usr/bin/env python3
"""
CLAK2 Layer 2 Deterministic ELF Codegen, Memory Placement & Stack Depth Verifier.

Verifies compiled ARM Cortex-M7 firmware binary (build/fw.elf) for:
1. Zero forbidden runtime symbols (soft-double, 64-bit software div/mod, heap, C++ exceptions).
2. Flash, ITCM, DTCM, .noinit, stack bounds, and 32-byte aligned .dma_buffers placement.
3. Critical LTO symbol retention & active peripheral ISRs residing in ITCM (not Default_Handler).
4. COMP_IRQHandler zero-VFP, zero-Flash-branch, and < 1 us dual BSRR mute SLA (<= 28 insns).
5. Audio hot-path (DMA1_Stream1_IRQHandler + FillHalfBuffer) size and hardware VFP codegen.
6. Worst-case static stack depth via .stack_sizes + static call graph across main, 6 NVIC
   priority levels, and unreached TinyUSB indirect callbacks.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

FORBIDDEN_SYMBOLS = (
    # Soft-double helpers
    "__aeabi_dadd",
    "__aeabi_dsub",
    "__aeabi_dmul",
    "__aeabi_ddiv",
    "__aeabi_f2d",
    "__aeabi_d2f",
    "__aeabi_d2iz",
    "__aeabi_d2uiz",
    "__aeabi_i2d",
    "__aeabi_ui2d",
    "__aeabi_dcmpeq",
    "__aeabi_dcmplt",
    "__aeabi_dcmple",
    "__aeabi_dcmpge",
    "__aeabi_dcmpgt",
    "__aeabi_dcmpun",
    # 64-bit software div/mod helpers
    "__aeabi_ldivmod",
    "__aeabi_uldivmod",
    "__divdi3",
    "__udivdi3",
    "__moddi3",
    "__umoddi3",
    "__udivmoddi4",
    # Dynamic heap & C++ exceptions
    "malloc",
    "calloc",
    "realloc",
    "free",
    "_malloc_r",
    "_free_r",
    "_Znwj",
    "_Znaj",
    "_ZdlPv",
    "_ZdaPv",
    "__cxa_throw",
    "__cxa_begin_catch",
)

REQUIRED_SYMBOLS = (
    "Reset_Handler",
    "HardFault_Handler",
    "MemManage_Handler",
    "BusFault_Handler",
    "UsageFault_Handler",
    "g_pfnVectors",
    "g_fault_diag",
    "g_sai_circular_dma_buffer",
    "g_adc_dma_sample",
)

ACTIVE_ITCM_ISRS = (
    "COMP_IRQHandler",
    "OTG_HS_IRQHandler",
    "DMA1_Stream1_IRQHandler",
    "SAI2_IRQHandler",
    "DTS_IRQHandler",
    "SysTick_Handler",
    "DMA1_Stream0_IRQHandler",
)

NVIC_PRIORITY_GROUPS: tuple[tuple[str, tuple[str, ...]], ...] = (
    ("Prio 0 (COMP)", ("COMP_IRQHandler",)),
    ("Prio 1 (USB)", ("OTG_HS_IRQHandler",)),
    ("Prio 2 (SAI/DMA)", ("DMA1_Stream1_IRQHandler", "SAI2_IRQHandler")),
    ("Prio 3 (DTS)", ("DTS_IRQHandler",)),
    ("Prio 4 (SysTick)", ("SysTick_Handler",)),
    ("Prio 5 (ADC)", ("DMA1_Stream0_IRQHandler",)),
)

# Conservative Cortex-M7 lazy-FPU hardware exception stacking frame (bytes)
EXCEPTION_FRAME_BYTES = 104

MAX_FLASH_BYTES = 114688
MAX_ITCM_BYTES = 65536
MAX_DTCM_RO_BYTES = 8192
DTCM_RO_ADDR = 0x2001C000
MAX_DTCM_STATIC_BYTES = 105472
DTCM_DATA_ADDR = 0x20002400
ITCM_VEC_ADDR = 0x00000000
ITCM_VEC_SIZE = 1024
ITCM_CODE_ADDR = 0x00000400
ITCM_END_ADDR = 0x00010000
FLASH_START_ADDR = 0x08000000
FLASH_END_ADDR = 0x08020000
STACK_START_ADDR = 0x20000400
STACK_END_ADDR = 0x20002400
STACK_TOTAL_BYTES = STACK_END_ADDR - STACK_START_ADDR
NOINIT_ADDR = 0x2001FDC0
NOINIT_SIZE = 64
AHBSRAM_START = 0x30000000
AHBSRAM_END = 0x30020000

GPIOE_BSRR_ADDR = 0x58021018  # RAIL_EN = 0
GPIOD_BSRR_ADDR = 0x58020C18  # DAC_XSMT = 0
MAX_COMP_MUTE_INSTRUCTIONS = 28

MAX_AUDIO_HOT_BYTES = 16384
MIN_AUDIO_VFP_OPS = 16
MAX_SINGLE_FUNC_STACK_BYTES = 1024

INDIRECT_CB_PREFIXES = ("audiod_", "tud_", "dcd_", "usbd_", "vendord_")


def find_tool(tool_base: str) -> str:
    candidate_names = (f"starm-{tool_base}", f"llvm-{tool_base}")
    env_path = os.environ.get("STM32_TOOLCHAIN_PATH")
    if env_path:
        for name in candidate_names:
            env_candidate = os.path.join(env_path, name)
            if os.path.exists(env_candidate):
                return env_candidate
    for ver in ("1.23.0", "1.22.0", "1.21.0"):
        candidate = f"/opt/st/stm32cubeclt_{ver}/st-arm-clang/bin/starm-{tool_base}"
        if os.path.exists(candidate):
            return candidate
    for name in candidate_names:
        found = shutil.which(name)
        if found:
            return found
    return candidate_names[0]


def run_cmd(cmd: list[str]) -> str:
    res = subprocess.run(cmd, capture_output=True, text=True, check=False)
    if res.returncode != 0:
        stderr = res.stderr.strip() or res.stdout.strip()
        raise RuntimeError(f"Command failed ({' '.join(cmd)}): {stderr}")
    return res.stdout


def parse_sections(size_out: str) -> dict[str, tuple[int, int]]:
    """Returns {section_name: (size_bytes, addr)} from `size -A -d` output."""
    sections: dict[str, tuple[int, int]] = {}
    for line in size_out.splitlines():
        m = re.match(r"^(\.[A-Za-z0-9_]+)\s+([0-9]+)\s+([0-9]+)", line.strip())
        if m:
            sections[m.group(1)] = (int(m.group(2)), int(m.group(3)))
    return sections


def parse_symbols(nm_out: str) -> list[tuple[int, int | None, str, str]]:
    """Returns list of (addr, size_or_none, type_char, name) from `nm -C -S`."""
    syms: list[tuple[int, int | None, str, str]] = []
    # With size:    00000400 000000a0 T COMP_IRQHandler
    # Without size: 20004400 A _estack
    line_sized = re.compile(r"^([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+([A-Za-z?])\s+(.+)$")
    line_unsized = re.compile(r"^([0-9a-fA-F]+)\s+([A-Za-z?])\s+(.+)$")
    for line in nm_out.splitlines():
        m = line_sized.match(line.strip())
        if m:
            syms.append((int(m.group(1), 16), int(m.group(2), 16), m.group(3), m.group(4)))
            continue
        m = line_unsized.match(line.strip())
        if m:
            syms.append((int(m.group(1), 16), None, m.group(2), m.group(3)))
    return syms


def find_symbol(
    syms: list[tuple[int, int | None, str, str]], exact_or_suffix: str, exact: bool = False
) -> tuple[int, int | None, str, str] | None:
    for entry in syms:
        name = entry[3]
        if exact:
            if name == exact_or_suffix:
                return entry
        else:
            if name == exact_or_suffix or name.endswith(f"::{exact_or_suffix}"):
                return entry
    return None


def _extract_disasm_block(disasm_out: str, header_substring: str) -> str | None:
    for block in disasm_out.split("\n\n"):
        lines = block.splitlines()
        if lines and header_substring in lines[0]:
            return block
    return None


def _verify_forbidden_symbols(nm_out: str, errors: list[str]) -> None:
    for sym in FORBIDDEN_SYMBOLS:
        # Match full symbol token (avoid false positives like "free" inside "freestanding")
        if re.search(rf"(?:^|[\s:]){re.escape(sym)}(?:$|[\s(])", nm_out, re.MULTILINE):
            errors.append(f"Forbidden runtime symbol linked: {sym}")


def _verify_sections_and_placement(
    sections: dict[str, tuple[int, int]],
    syms: list[tuple[int, int | None, str, str]],
    errors: list[str],
) -> tuple[int, int, int]:
    def sec_size(name: str) -> int:
        return sections.get(name, (0, 0))[0]

    def sec_addr(name: str) -> int | None:
        return sections[name][1] if name in sections else None

    flash_used = (
        sec_size(".isr_vector")
        + sec_size(".boot_text")
        + sec_size(".itcm_text")
        + sec_size(".rodata")
        + sec_size(".preinit_array")
        + sec_size(".init_array")
        + sec_size(".fini_array")
        + sec_size(".data")
    )
    itcm_used = sec_size(".itcm_vector") + sec_size(".itcm_text")
    dtcm_ro_used = sec_size(".rodata")
    dtcm_static_used = sec_size(".data") + sec_size(".bss")

    if flash_used > MAX_FLASH_BYTES:
        errors.append(f"Flash usage ({flash_used} B) exceeds {MAX_FLASH_BYTES} B limit")
    if itcm_used > MAX_ITCM_BYTES:
        errors.append(f"ITCM usage ({itcm_used} B) exceeds {MAX_ITCM_BYTES} B limit")
    if sec_size(".axi_text") != 0:
        errors.append(
            f"Unexpected .axi_text section ({sec_size('.axi_text')} B); all runtime code must reside in ITCM"
        )
    if dtcm_ro_used > MAX_DTCM_RO_BYTES:
        errors.append(
            f"DTCM_RO (.rodata = {dtcm_ro_used} B) exceeds {MAX_DTCM_RO_BYTES} B limit"
        )
    if sec_size(".rodata") > 0 and sec_addr(".rodata") != DTCM_RO_ADDR:
        errors.append(
            f".rodata expected at 0x{DTCM_RO_ADDR:08x}, got {sec_addr('.rodata')}"
        )
    if dtcm_static_used > MAX_DTCM_STATIC_BYTES:
        errors.append(
            f"DTCM static (.data+.bss = {dtcm_static_used} B) exceeds {MAX_DTCM_STATIC_BYTES} B limit"
        )

    if sec_addr(".itcm_vector") != ITCM_VEC_ADDR or sec_size(".itcm_vector") != ITCM_VEC_SIZE:
        errors.append(
            f".itcm_vector expected at 0x{ITCM_VEC_ADDR:08x} ({ITCM_VEC_SIZE} B), "
            f"got addr={sec_addr('.itcm_vector')} size={sec_size('.itcm_vector')}"
        )
    if sec_addr(".itcm_text") != ITCM_CODE_ADDR:
        errors.append(
            f".itcm_text expected at 0x{ITCM_CODE_ADDR:08x}, got {sec_addr('.itcm_text')}"
        )
    if sec_addr(".data") != DTCM_DATA_ADDR:
        errors.append(f".data expected at 0x{DTCM_DATA_ADDR:08x}, got {sec_addr('.data')}")

    if sec_addr(".noinit") != NOINIT_ADDR or sec_size(".noinit") != NOINIT_SIZE:
        errors.append(
            f".noinit expected at 0x{NOINIT_ADDR:08x} ({NOINIT_SIZE} B), "
            f"got addr={sec_addr('.noinit')} size={sec_size('.noinit')}"
        )

    dma_addr = sec_addr(".dma_buffers")
    dma_size = sec_size(".dma_buffers")
    if dma_addr is None or dma_size <= 0:
        errors.append("Missing or empty .dma_buffers section")
    else:
        if not (AHBSRAM_START <= dma_addr and dma_addr + dma_size <= AHBSRAM_END):
            errors.append(
                f".dma_buffers (0x{dma_addr:08x}, {dma_size} B) outside "
                f"AHB SRAM (0x{AHBSRAM_START:08x}..0x{AHBSRAM_END - 1:08x})"
            )
        if dma_addr % 32 != 0 or dma_size % 32 != 0:
            errors.append(
                f".dma_buffers (addr=0x{dma_addr:08x}, size={dma_size} B) must be 32-byte aligned"
            )

    for sym_name in ("g_adc_dma_sample", "g_sai_circular_dma_buffer"):
        entry = find_symbol(syms, sym_name)
        if entry is None:
            errors.append(f"Missing DMA buffer symbol: {sym_name}")
            continue
        addr, sz, _, _ = entry
        sz_val = sz or 0
        if dma_addr is not None and not (dma_addr <= addr and addr + sz_val <= dma_addr + dma_size):
            errors.append(
                f"{sym_name} (0x{addr:08x}, {sz_val} B) is not contained in .dma_buffers "
                f"(0x{dma_addr:08x}..0x{dma_addr + dma_size - 1:08x})"
            )
        if addr % 32 != 0:
            errors.append(f"{sym_name} (0x{addr:08x}) is not 32-byte aligned")

    fault_entry = find_symbol(syms, "g_fault_diag", exact=True)
    if fault_entry is None:
        errors.append("Missing g_fault_diag symbol")
    elif fault_entry[0] != NOINIT_ADDR or fault_entry[1] != NOINIT_SIZE:
        errors.append(
            f"g_fault_diag expected at 0x{NOINIT_ADDR:08x} ({NOINIT_SIZE} B), "
            f"got 0x{fault_entry[0]:08x} ({fault_entry[1]} B)"
        )

    sstack = find_symbol(syms, "_sstack", exact=True)
    estack = find_symbol(syms, "_estack", exact=True)
    if sstack is None or sstack[0] != STACK_START_ADDR:
        errors.append(
            f"_sstack expected at 0x{STACK_START_ADDR:08x}, "
            f"got {f'0x{sstack[0]:08x}' if sstack else 'missing'}"
        )
    if estack is None or estack[0] != STACK_END_ADDR:
        errors.append(
            f"_estack expected at 0x{STACK_END_ADDR:08x}, "
            f"got {f'0x{estack[0]:08x}' if estack else 'missing'}"
        )

    return flash_used, itcm_used, dtcm_static_used


def _verify_symbols_and_isrs(syms: list[tuple[int, int | None, str, str]], errors: list[str]) -> None:
    for req in REQUIRED_SYMBOLS:
        entry = find_symbol(syms, req)
        if entry is None:
            errors.append(f"Missing required symbol under LTO: {req}")
        elif req == "g_pfnVectors" and entry[0] != FLASH_START_ADDR:
            errors.append(
                f"g_pfnVectors expected at 0x{FLASH_START_ADDR:08x}, got 0x{entry[0]:08x}"
            )

    default_entry = find_symbol(syms, "Default_Handler", exact=True)
    default_addr = default_entry[0] if default_entry else None
    if default_addr is None:
        errors.append("Missing Default_Handler symbol")

    app_main = find_symbol(syms, "clak2_app_main", exact=True)
    if app_main is None:
        errors.append("Missing clak2_app_main symbol")
    elif not (ITCM_CODE_ADDR <= app_main[0] < ITCM_END_ADDR):
        errors.append(
            f"clak2_app_main (0x{app_main[0]:08x}) is not in ITCM "
            f"(0x{ITCM_CODE_ADDR:08x}..0x{ITCM_END_ADDR - 1:08x})"
        )

    for isr in ACTIVE_ITCM_ISRS:
        entry = find_symbol(syms, isr, exact=True)
        if entry is None:
            errors.append(f"Missing active peripheral ISR symbol: {isr}")
            continue
        addr = entry[0]
        if default_addr is not None and addr == default_addr:
            errors.append(f"Active ISR {isr} aliases Default_Handler (0x{default_addr:08x})")
        if not (ITCM_CODE_ADDR <= addr < ITCM_END_ADDR):
            errors.append(
                f"Active ISR {isr} (0x{addr:08x}) is not in ITCM "
                f"(0x{ITCM_CODE_ADDR:08x}..0x{ITCM_END_ADDR - 1:08x})"
            )


def _verify_comp_irq(disasm_demangled: str, errors: list[str]) -> str:
    block = _extract_disasm_block(disasm_demangled, "<COMP_IRQHandler>:")
    if block is None:
        errors.append("COMP_IRQHandler disassembly block not found")
        return "missing"

    vfp_ops = re.findall(
        r"\b(vmla\.f32|vfma\.f32|vmul\.f32|vadd\.f32|vsub\.f32|vdiv\.f32|vsqrt\.f32|vldr|vstr|vpush|vpop)\b",
        block,
    )
    if vfp_ops:
        errors.append(f"COMP_IRQHandler emitted forbidden VFP instructions: {', '.join(vfp_ops)}")

    insn_re = re.compile(
        r"^\s*[0-9a-fA-F]+:\s+(?:[0-9a-fA-F]{2,8}(?:\s+[0-9a-fA-F]{2,8})*)\s+(\S+)(.*)$"
    )
    branch_mnem_re = re.compile(
        r"^(?:bl|blx|b(?:eq|ne|cs|hs|cc|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le|al)?)(?:\.[nw])?$"
    )
    mov_imm_re = re.compile(r"^\s*(r[0-9]+|ip|lr),\s*#(0x[0-9a-fA-F]+|[0-9]+)\b")
    str_addr_re = re.compile(r"\[\s*(r[0-9]+|ip|lr)(?:,\s*#(0x[0-9a-fA-F]+|[0-9]+))?\s*\]")
    dest_reg_re = re.compile(r"^\s*(r[0-9]+|ip|lr)\s*,")

    insn_idx = 0
    gpioe_idx: int | None = None
    gpiod_idx: int | None = None
    reg_vals: dict[str, int] = {}

    for line in block.splitlines()[1:]:
        m = insn_re.match(line)
        if not m:
            continue
        mnemonic = m.group(1)
        operands = m.group(2)
        if mnemonic.startswith("."):
            continue
        insn_idx += 1

        if branch_mnem_re.match(mnemonic):
            target_m = re.match(r"^\s*(?:0x)?([0-9a-fA-F]+)\b", operands)
            if target_m:
                target = int(target_m.group(1), 16)
                if FLASH_START_ADDR <= target < FLASH_END_ADDR:
                    errors.append(
                        f"COMP_IRQHandler branches/calls into Flash (0x{target:08x}): {line.strip()}"
                    )
            continue

        if mnemonic in {"mov", "movs", "mov.w", "movw"}:
            imm_m = mov_imm_re.match(operands)
            if imm_m:
                reg_vals[imm_m.group(1)] = int(imm_m.group(2), 0)
            else:
                dest_m = dest_reg_re.match(operands)
                if dest_m:
                    reg_vals.pop(dest_m.group(1), None)
            continue

        if mnemonic == "movt":
            imm_m = mov_imm_re.match(operands)
            if imm_m:
                reg = imm_m.group(1)
                reg_vals[reg] = (reg_vals.get(reg, 0) & 0xFFFF) | (
                    (int(imm_m.group(2), 0) & 0xFFFF) << 16
                )
            continue

        if mnemonic in {"str", "str.w"}:
            addr_m = str_addr_re.search(operands)
            if addr_m:
                base_reg = addr_m.group(1)
                offset = int(addr_m.group(2), 0) if addr_m.group(2) else 0
                if base_reg in reg_vals:
                    eff_addr = reg_vals[base_reg] + offset
                    if gpioe_idx is None and eff_addr == GPIOE_BSRR_ADDR:
                        gpioe_idx = insn_idx
                    if gpiod_idx is None and eff_addr == GPIOD_BSRR_ADDR:
                        gpiod_idx = insn_idx
            continue

        if not mnemonic.startswith(("cmp", "tst", "cbz", "cbnz", "push", "pop", "it")):
            dest_m = dest_reg_re.match(operands)
            if dest_m:
                reg_vals.pop(dest_m.group(1), None)

    if gpioe_idx is None:
        errors.append(
            f"COMP_IRQHandler missing GPIOE->BSRR (0x{GPIOE_BSRR_ADDR:08x}, RAIL_EN=0) mute store"
        )
    elif gpioe_idx > MAX_COMP_MUTE_INSTRUCTIONS:
        errors.append(
            f"COMP_IRQHandler GPIOE->BSRR mute at insn #{gpioe_idx} > {MAX_COMP_MUTE_INSTRUCTIONS}"
        )

    if gpiod_idx is None:
        errors.append(
            f"COMP_IRQHandler missing GPIOD->BSRR (0x{GPIOD_BSRR_ADDR:08x}, DAC_XSMT=0) mute store"
        )
    elif gpiod_idx > MAX_COMP_MUTE_INSTRUCTIONS:
        errors.append(
            f"COMP_IRQHandler GPIOD->BSRR mute at insn #{gpiod_idx} > {MAX_COMP_MUTE_INSTRUCTIONS}"
        )

    if gpioe_idx is not None and gpiod_idx is not None:
        return f"GPIOE#{gpioe_idx}/GPIOD#{gpiod_idx}"
    return "incomplete"


def _verify_audio_hot_path(
    syms: list[tuple[int, int | None, str, str]],
    disasm_demangled: str,
    errors: list[str],
) -> tuple[int, int]:
    dma_entry = find_symbol(syms, "DMA1_Stream1_IRQHandler", exact=True)
    dma_size = (dma_entry[1] or 0) if dma_entry else 0
    if dma_entry is None:
        errors.append("Missing DMA1_Stream1_IRQHandler symbol")

    fill_entries = [s for s in syms if "FillHalfBuffer" in s[3] and s[2].lower() == "t"]
    dsp_entries = [s for s in syms if "DspPipeline::" in s[3] and s[2].lower() == "t"]
    hot_entries = fill_entries + dsp_entries
    hot_size = sum(s[1] or 0 for s in hot_entries)
    total_size = dma_size + hot_size
    if not fill_entries:
        errors.append("Missing FillHalfBuffer symbol in audio hot path")
    elif total_size > MAX_AUDIO_HOT_BYTES:
        errors.append(
            f"Audio hot path size ({total_size} B) exceeds {MAX_AUDIO_HOT_BYTES} B I-Cache budget"
        )

    vfp_re = re.compile(
        r"\b(?:vfma\.f32|vmla\.f32|vmul\.f32|vadd\.f32|vsub\.f32|vdiv\.f32|vsqrt\.f32|vcvt\.[a-z0-9.]+)\b"
    )
    vfp_count = 0
    for block in disasm_demangled.split("\n\n"):
        lines = block.splitlines()
        if lines and ("FillHalfBuffer" in lines[0] or "DspPipeline::" in lines[0]):
            vfp_count += len(vfp_re.findall(block))

    if vfp_count < MIN_AUDIO_VFP_OPS:
        errors.append(
            f"Audio hot path emitted too few single-precision VFP ops ({vfp_count} < {MIN_AUDIO_VFP_OPS})"
        )
    return total_size, vfp_count


def _parse_stack_sizes_section(readobj_out: str) -> dict[str, int]:
    sizes: dict[str, int] = {}
    entry_re = re.compile(
        r"Entry\s*\{\s*Functions:\s*\[([^\]]*)\]\s*Size:\s*(0x[0-9a-fA-F]+|[0-9]+)\s*\}",
        re.DOTALL,
    )
    for m in entry_re.finditer(readobj_out):
        funcs_raw = m.group(1).strip()
        sz = int(m.group(2), 0)
        for fn in funcs_raw.split(","):
            name = fn.strip()
            if name:
                sizes[name] = max(sizes.get(name, 0), sz)
    return sizes


def _parse_disasm_call_graph(disasm_raw: str) -> tuple[dict[str, set[str]], dict[str, int]]:
    """Parses non-demangled objdump -d output into (calls_map, fallback_frame_sizes)."""
    calls: dict[str, set[str]] = {}
    fallback_sizes: dict[str, int] = {}
    current_func: str | None = None

    func_start_re = re.compile(r"^[0-9a-fA-F]+\s+<([^>]+)>:")
    push_re = re.compile(r"\b(?:push(?:\.[nw])?\s+|stmdb\s+sp!,\s*)\{([^}]+)\}")
    vpush_re = re.compile(r"\b(?:vpush(?:\.[a-z0-9]+)?\s+|vstmdb\s+sp!,\s*)\{([^}]+)\}")
    sub_sp_re = re.compile(r"\bsub(?:\.[nw])?\s+sp,\s*(?:sp,\s*)?#(0x[0-9a-fA-F]+|[0-9]+)")
    call_re = re.compile(
        r"\b(?:bl|b(?:eq|ne|cs|hs|cc|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le|al)?)(?:\.[nw])?\s+"
        r"(?:0x)?[0-9a-fA-F]+\s+<([^>]+)>"
    )

    def _reg_num(tok: str) -> int:
        tok = tok.strip().lower()
        return {"fp": 11, "ip": 12, "sp": 13, "lr": 14, "pc": 15}.get(
            tok, int(tok[1:]) if tok.startswith("r") and tok[1:].isdigit() else 0
        )

    for line in disasm_raw.splitlines():
        m = func_start_re.match(line)
        if m:
            current_func = m.group(1).split("+")[0]
            calls.setdefault(current_func, set())
            fallback_sizes.setdefault(current_func, 0)
            continue
        if current_func is None:
            continue

        m = push_re.search(line)
        if m:
            count = 0
            for item in m.group(1).split(","):
                if "-" in item:
                    lo, hi = item.split("-", 1)
                    count += max(0, _reg_num(hi) - _reg_num(lo) + 1)
                elif item.strip():
                    count += 1
            fallback_sizes[current_func] += count * 4

        m = vpush_re.search(line)
        if m:
            count = 0
            regs_str = m.group(1)
            for item in regs_str.split(","):
                if "-" in item:
                    lo, hi = item.split("-", 1)
                    count += max(0, int(hi.strip()[1:]) - int(lo.strip()[1:]) + 1)
                elif item.strip():
                    count += 1
            fallback_sizes[current_func] += count * (8 if "d" in regs_str else 4)

        m = sub_sp_re.search(line)
        if m:
            fallback_sizes[current_func] += int(m.group(1), 0)

        m = call_re.search(line)
        if m:
            raw_target = m.group(1)
            # Skip mid-function offsets (<sym+0x...>) produced by trap-padding disassembly.
            if "+" in raw_target:
                continue
            target = raw_target
            if target != current_func and not target.startswith(("_sitcm_text", "_etext", "_stext")):
                calls[current_func].add(target)

    # Add synthetic edge for ARM Thumb long branch thunks (__Thumbv7ABSLongThunk_<sym>)
    for fn in list(calls.keys()):
        if fn.startswith("__Thumbv7ABSLongThunk_"):
            target = fn[len("__Thumbv7ABSLongThunk_") :]
            if target:
                calls[fn].add(target)

    return calls, fallback_sizes


def _verify_stack_depth(
    readobj_out: str,
    disasm_raw: str,
    max_stack: int,
    errors: list[str],
    stack_report: bool,
) -> int:
    stack_sizes = _parse_stack_sizes_section(readobj_out)
    if not stack_sizes:
        errors.append("No entries found in .stack_sizes section (check -fstack-size-section flags)")

    oversized = [(fn, sz) for fn, sz in stack_sizes.items() if sz > MAX_SINGLE_FUNC_STACK_BYTES]
    for fn, sz in sorted(oversized, key=lambda x: -x[1]):
        errors.append(f"Single function frame exceeds {MAX_SINGLE_FUNC_STACK_BYTES} B: {fn} ({sz} B)")

    calls, fallback_sizes = _parse_disasm_call_graph(disasm_raw)

    # Prefer authoritative compiler-emitted .stack_sizes; fall back to disassembly scan otherwise.
    frame_sizes: dict[str, int] = dict(fallback_sizes)
    frame_sizes.update(stack_sizes)

    all_funcs = set(calls.keys()) | set(frame_sizes.keys())
    memo: dict[str, tuple[int, list[str]]] = {}
    visiting: set[str] = set()

    def dfs(node: str) -> tuple[int, list[str], bool]:
        if node in memo:
            d_m, p_m = memo[node]
            return (d_m, p_m, False)
        if node in visiting:
            return (0, [f"{node} (cycle)"], True)
        visiting.add(node)
        best_child = 0
        best_path: list[str] = []
        hit_cycle = False
        for child in sorted(calls.get(node, ())):
            if child not in all_funcs:
                continue
            d, p, cyc = dfs(child)
            if cyc:
                hit_cycle = True
            if d > best_child:
                best_child = d
                best_path = p
        visiting.remove(node)
        res_d = frame_sizes.get(node, 0) + best_child
        res_p = [node] + best_path
        if not hit_cycle:
            memo[node] = (res_d, res_p)
        return (res_d, res_p, hit_cycle)

    main_roots = [r for r in ("main", "clak2_app_main", "Reset_Handler") if r in all_funcs]
    main_depth = 0
    main_path: list[str] = []
    for r in main_roots:
        d, p, _ = dfs(r)
        if d > main_depth:
            main_depth, main_path = d, p

    # Track reachable nodes from main + active ISRs to find unreached indirect callbacks.
    reachable: set[str] = set()
    work = list(main_roots)
    for _, members in NVIC_PRIORITY_GROUPS:
        work.extend(m for m in members if m in all_funcs)
    while work:
        cur = work.pop()
        if cur in reachable:
            continue
        reachable.add(cur)
        for ch in sorted(calls.get(cur, ())):
            if ch in all_funcs and ch not in reachable:
                work.append(ch)

    irq_total = 0
    prio_summary: list[tuple[str, str, int, list[str]]] = []
    for label, members in NVIC_PRIORITY_GROUPS:
        best_d = 0
        best_name = ""
        best_p: list[str] = []
        for m in members:
            if m in all_funcs:
                d, p, _ = dfs(m)
                if d >= best_d:
                    best_d, best_name, best_p = d, m, p
        if best_name:
            irq_total += best_d + EXCEPTION_FRAME_BYTES
            prio_summary.append((label, best_name, best_d, best_p))

    indirect_max = 0
    indirect_root = ""
    indirect_path: list[str] = []
    for fn in sorted(all_funcs):
        if fn not in reachable and fn.startswith(INDIRECT_CB_PREFIXES):
            d, p, _ = dfs(fn)
            if d > indirect_max:
                indirect_max, indirect_root, indirect_path = d, fn, p

    worst_case = main_depth + indirect_max + irq_total
    if worst_case > max_stack:
        errors.append(
            f"Worst-case static stack depth ({worst_case} B) exceeds budget ({max_stack} B)"
        )

    if stack_report:
        print("=== Static Stack Depth Report (.stack_sizes + Call Graph) ===")
        print(f"  .stack_sizes entries: {len(stack_sizes)}, disassembled funcs: {len(calls)}")
        print(f"  Main thread max:      {main_depth} B ({' -> '.join(main_path[:6])})")
        if indirect_root:
            print(
                f"  Indirect CB max:      {indirect_max} B ({indirect_root}: "
                f"{' -> '.join(indirect_path[:5])})"
            )
        else:
            print("  Indirect CB max:      0 B (none unreached)")
        for label, name, d, p in prio_summary:
            print(
                f"  {label:<18}: {d:>4} B + {EXCEPTION_FRAME_BYTES} B frame = "
                f"{d + EXCEPTION_FRAME_BYTES:>4} B ({name}: {' -> '.join(p[:4])})"
            )
        print(
            f"  WORST-CASE TOTAL:     {worst_case} B / {STACK_TOTAL_BYTES} B DTCM stack "
            f"(budget {max_stack} B)"
        )

    return worst_case


def verify_elf(
    elf_path: Path, max_stack: int = 4096, summary_only: bool = False, stack_report: bool = False
) -> tuple[bool, str]:
    if not elf_path.exists():
        return False, f"ELF file not found: {elf_path}"

    nm_bin = find_tool("nm")
    size_bin = find_tool("size")
    readobj_bin = find_tool("readobj")
    objdump_bin = find_tool("objdump")

    nm_out = run_cmd([nm_bin, "-C", "-S", str(elf_path)])
    size_out = run_cmd([size_bin, "-A", "-d", str(elf_path)])
    readobj_out = run_cmd([readobj_bin, "--stack-sizes", str(elf_path)])

    objdump_base = [objdump_bin, "-d"]
    if "arm-none-eabi" not in os.path.basename(objdump_bin):
        objdump_base.append("--mcpu=cortex-m7")
    disasm_raw = run_cmd(objdump_base + [str(elf_path)])
    disasm_demangled = run_cmd(objdump_base + ["-C", str(elf_path)])
    disasm_comp = run_cmd(objdump_base + ["--disassemble=COMP_IRQHandler", str(elf_path)])

    errors: list[str] = []
    sections = parse_sections(size_out)
    syms = parse_symbols(nm_out)

    _verify_forbidden_symbols(nm_out, errors)
    flash_used, itcm_used, dtcm_static_used = _verify_sections_and_placement(sections, syms, errors)
    _verify_symbols_and_isrs(syms, errors)
    comp_info = _verify_comp_irq(disasm_comp, errors)
    audio_hot_size, vfp_ops = _verify_audio_hot_path(syms, disasm_demangled, errors)
    worst_stack = _verify_stack_depth(readobj_out, disasm_raw, max_stack, errors, stack_report)

    summary = (
        f"Flash: {flash_used}/{MAX_FLASH_BYTES} B, "
        f"ITCM: {itcm_used}/{MAX_ITCM_BYTES} B, "
        f"DTCM: {dtcm_static_used}/{MAX_DTCM_STATIC_BYTES} B, "
        f"Stack: {worst_stack}/{STACK_TOTAL_BYTES} B (budget {max_stack} B), "
        f"VFP: {vfp_ops} ops"
    )

    if errors:
        return False, "; ".join(errors)

    if summary_only:
        print(summary)
    else:
        print("=== CLAK2 Layer 2 Deterministic ELF & Stack Verifier ===")
        print(f"  [PASS] {summary}")
        print(
            f"  [PASS] Zero soft-double/div64/heap, DMA/NOINIT/ITCM placement, "
            f"COMP_IRQHandler ({comp_info}), audio hot path ({audio_hot_size} B)."
        )

    return True, summary


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Deterministic Layer 2 ELF codegen, placement, and stack verifier."
    )
    parser.add_argument(
        "elf", type=Path, nargs="?", default=Path("build/fw.elf"), help="Path to fw.elf"
    )
    parser.add_argument(
        "--max-stack",
        type=int,
        default=4096,
        help="Maximum allowable worst-case stack depth in bytes (default: 4096)",
    )
    parser.add_argument("--summary-only", action="store_true", help="Print single-line summary")
    parser.add_argument("--stack-report", action="store_true", help="Print full stack breakdown")
    args = parser.parse_args()

    ok, msg = verify_elf(
        args.elf,
        max_stack=args.max_stack,
        summary_only=args.summary_only,
        stack_report=args.stack_report,
    )
    if not ok:
        print(f"ERROR: {msg}", file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
