#!/usr/bin/env python3
"""
CLAK2 Firmware Modernization & De-duplication Scanner.
Scans inc/clak2 and src/ for:
1. Functions in .cpp that could be constexpr in headers.
2. Duplicate algorithms between static and dynamic spans.
3. Channel-symmetric math that can be factored into a helper.
4. Manual strided indexing that could use C++23 ranges.
5. Magic-number profile branches.
6. Enum switches missing std::unreachable().
7. Missing [[nodiscard]] on const query getters.
8. Verbose static_cast<std::underlying_type_t<...>> instead of std::to_underlying.
9. Upward layer includes violating the one-way dependency DAG (RULE-DAG-01).
10. ARM/Thumb preprocessor guards missing CLAK2_HOST_BUILD consistency (RULE-GUARD-01).
11. Direct std::isnan/isinf/isfinite calls unsafe under -ffast-math (RULE-MATH-01).
12. Compound assignment (|=, &=, ^=, +=, -=) on volatile expressions (RULE-VOLATILE-01).
13. Hardware driver classes missing Rule-of-Zero deleted copy constructor (RULE-ROZ-01).
14. Host-visible CMSIS/LL hardware constants missing static_assert parity in src/target/stm32h7/ (RULE-PARITY-01).
15. Duplicated const and non-const member function overload pairs (RULE-DEDUP-03).
"""

import os
import re
import sys
from pathlib import Path

PROJECT_ROOT = Path(__file__).resolve().parent.parent
INC_DIR = PROJECT_ROOT / "inc" / "clak2"
SRC_DIR = PROJECT_ROOT / "src"

LAYER_FORBIDDEN = {
    "pal": {"bsp", "dsp", "drv", "pwr", "target", "svc", "usb", "app"},
    "dsp": {"drv", "pwr", "target", "svc", "usb", "app"},
    "drv": {"dsp", "pwr", "target", "svc", "usb", "app"},
    "pwr": {"dsp", "drv", "target", "svc", "usb", "app"},
    "svc": {"target", "usb", "app"},
    "target": {"svc", "usb", "app"},
    "usb": {"dsp", "drv", "pwr", "app"},
}

findings = []

MMIO_COMPOUND_ASSIGN_RE = re.compile(
    r"\b[A-Z][A-Z0-9_]*\s*->\s*[A-Z][A-Z0-9_]*\s*(\|=|&=|\^=|\+=|-=)"
)
DRIVER_CLASS_DEF_RE = re.compile(
    r"(?<!enum\s)\bclass\s+(?:alignas\([^)]*\)\s+)?([A-Za-z_][A-Za-z0-9_]*)\s*(?:final\s*)?(?::[^{;]+)?\{"
)


def strip_cpp_comments_preserving_lines(text: str) -> str:
    """Strips /* ... */ and // comments while preserving 1-based line numbers."""
    text = re.sub(
        r"/\*.*?\*/",
        lambda m: "\n" * m.group(0).count("\n"),
        text,
        flags=re.DOTALL,
    )
    return re.sub(r"//.*$", "", text, flags=re.MULTILINE)


def report(rule_id, severity, filepath, line_no, message, findings_out=None):
    rel_path = (
        filepath.relative_to(PROJECT_ROOT)
        if isinstance(filepath, Path) and filepath.is_absolute()
        else Path(filepath)
    )
    target = findings if findings_out is None else findings_out
    target.append({
        "rule_id": rule_id,
        "severity": severity,
        "file": str(rel_path),
        "line": line_no,
        "message": message
    })


def scan_text(content: str, filepath: Path, findings_out=None, target_cpp_corpus=None):
    content_no_comments = strip_cpp_comments_preserving_lines(content)
    lines = content.splitlines()
    lines_no_comments = content_no_comments.splitlines()

    # Determine layer from path: inc/clak2/<layer>/... or src/<layer>/...
    rel_path = (
        filepath.relative_to(PROJECT_ROOT)
        if filepath.is_absolute() and filepath.is_relative_to(PROJECT_ROOT)
        else filepath
    )
    rel_parts = rel_path.parts
    layer = None
    if len(rel_parts) > 3 and rel_parts[0] == "inc":
        layer = rel_parts[2]
    elif len(rel_parts) > 2 and rel_parts[0] == "src":
        layer = rel_parts[1]
    forbidden_includes = LAYER_FORBIDDEN.get(layer, set())

    def emit(rule_id, severity, line_no, message):
        report(rule_id, severity, rel_path, line_no, message, findings_out=findings_out)

    # Rule 1: Functions in .cpp with pure arithmetic / math logic (constexpr candidates)
    # Exclude PAL host-only link-time target seams (e.g. src/pal/crc32.cpp).
    is_pal_host_seam = layer == "pal" and (
        "CLAK2_HOST_BUILD" in content or "CLAK2_ARM_TARGET" in content
    )
    if filepath.suffix in [".cpp"] and not is_pal_host_seam:
        # Match multi-line or single-line functions returning float/uint32_t/size_t/void/struct
        fn_pattern = re.compile(
            r"^(?:float|uint32_t|uint8_t|size_t|void)\s+([A-Za-z0-9_:]+)\s*\(([^)]*)\)\s*(?:noexcept)?\s*\{",
            re.MULTILINE
        )
        for m in fn_pattern.finditer(content_no_comments):
            fn_name = m.group(1)
            start_pos = m.start()
            line_no = content_no_comments[:start_pos].count("\n") + 1
            # Check body (next 1000 characters)
            body_chunk = content_no_comments[start_pos:start_pos + 1200]
            # Exclude hardware driver routines, ISRs, constructors, and HAL/LL/volatile
            if not re.search(r"\b(volatile|NVIC_|CMSIS|DMAMUX|LPUART|SAI|COMP|DTS|IWDG|DWT|SCB|DMA|ADC|GPIO|PWR|RCC|reinterpret_cast)\b|LL_[A-Za-z0-9_]+", body_chunk):
                if any(k in fn_name for k in ["Compute", "Calculate", "Serialize", "WriteFloat", "Evaluate", "Convert"]):
                    emit("RULE-CONSTEXPR-01", "INFO", line_no, f"Function '{fn_name}': Pure math/conversion function in .cpp can be marked constexpr in header")

    # Rule 2: Dual Span Overload Duplication (headers)
    if filepath.suffix in [".hpp"]:
        dynamic_proc = re.search(
            r"void\s+Process(?:Block|InterleavedStereo)?\s*\(\s*std::span<\s*(?:const\s+)?(?:float|StereoFrame)\s*>[^)]*\)\s*(?:noexcept)?\s*\{([^}]*)\}",
            content_no_comments,
        )
        static_proc = re.search(
            r"template\s*<\s*size_t\s+[A-Za-z0-9_]+\s*>\s*(?:requires[^{]+)?\s*(?:inline\s+|constexpr\s+)*void\s+Process(?:Block|InterleavedStereo)?\s*\(\s*std::span<\s*(?:const\s+)?(?:float|StereoFrame)[^)]*\)\s*(?:noexcept)?\s*\{([^}]*)\}",
            content_no_comments,
        )
        if dynamic_proc and static_proc:
            # Only warn if both have non-trivial loop logic (i.e. not delegating to ProcessInternal)
            if "for" in dynamic_proc.group(1) and "for" in static_proc.group(1):
                emit(
                    "RULE-DEDUP-01",
                    "INFO",
                    1,
                    "Class defines duplicated algorithm loops in both dynamic and static span Process* overloads",
                )


    # Rule 3: Channel-Symmetric Math (both .hpp and .cpp)
    for line_idx, line in enumerate(lines, start=1):
        if line_idx + 10 < len(lines):
            block = "\n".join(lines[line_idx-1:line_idx+15])
            # Check for Left channel followed by Right channel with identical structure
            if "_l" in block and "_r" in block and ("ic1eq_l" in block or "s_l" in block):
                if "Left channel" in block and "Right channel" in block:
                    emit("RULE-DEDUP-02", "INFO", line_idx, "Stereo Left/Right channel processing equations duplicated across channels")
                    break

    # Rule 4: Manual Strided Indexing vs Ranges
    for line_idx, line in enumerate(lines_no_comments, start=1):
        # Look for loops stepping by 2 on float buffers without views::chunk
        if re.search(r"for\s*\([^;]+;\s*[^;]+;\s*[a-zA-Z0-9_]+\s*\+=\s*2\)", line):
            emit("RULE-MODERN-01", "INFO", line_idx, "Manual strided loop (i += 2) can use std::views::chunk(2)")

    # Rule 5: Legacy CrossfeedMode check removed (unused on STM32H7B0 CLAK2).

    # Rule 6: Enum Switches Missing std::unreachable()
    for line_idx, line in enumerate(lines_no_comments, start=1):
        if re.search(r"switch\s*\(\s*[a-zA-Z0-9_.]*(?:mode|type|verb|status)\s*\)", line):
            switch_body = "\n".join(lines_no_comments[line_idx:line_idx+35])
            if "default:" in switch_body and "std::unreachable" not in switch_body:
                emit("RULE-MODERN-03", "INFO", line_idx, "Enum switch contains default fallback; consider exhaustive switch with std::unreachable()")

    # Rule 7: Const / deducing-this getters missing [[nodiscard]]
    if filepath.suffix in [".hpp", ".h"]:
        for line_idx, line in enumerate(lines_no_comments, start=1):
            is_const_getter = re.search(
                r"^\s*(?:constexpr\s+)?(?:(?:const\s+)?(?:bool|uint[0-9]+_t|int[0-9]+_t|size_t|float|auto|[A-Z][a-zA-Z0-9_:<>]*)\s*[&*]?\s+)?(?:Is|Get|Has)[A-Za-z0-9_]*\s*\((?:this\s+auto\s*&[^)]*\)|[^)]*\)\s*const)\b",
                line,
            )
            if is_const_getter:
                prev1 = lines_no_comments[line_idx - 2] if line_idx >= 2 else ""
                prev2 = lines_no_comments[line_idx - 3] if line_idx >= 3 else ""
                if (
                    "[[nodiscard]]" not in line
                    and "[[nodiscard]]" not in prev1
                    and "[[nodiscard]]" not in prev2
                ):
                    emit("RULE-NODISCARD-01", "INFO", line_idx, f"Const query method missing [[nodiscard]]: '{line.strip()}'")

        # Rule 15: Duplicated const / non-const member function overload pairs (RULE-DEDUP-03)
        method_re = re.compile(
            r"(?<![.>])\b(?!return\b)([A-Za-z_][A-Za-z0-9_:<>]*)\s*[&*]?\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(([^;{}()]*)\)\s*(const\b)?\s*(?:noexcept\b)?\s*(?:;|\{)"
        )
        ignore_names = {"if", "for", "while", "switch", "requires", "return", "sizeof", "alignof", "static_assert"}
        seen_methods = []
        for m in method_re.finditer(content_no_comments):
            ret_tok = m.group(1)
            m_name = m.group(2)
            raw_params = re.sub(r"\s+", " ", m.group(3).strip())
            is_const = bool(m.group(4))
            if (
                ret_tok in ignore_names
                or m_name in ignore_names
                or raw_params.startswith("this ")
            ):
                continue
            line_no = content_no_comments[: m.start()].count("\n") + 1
            seen_methods.append((m_name, raw_params, is_const, line_no))

        reported_dups = set()
        for idx_a, (name_a, params_a, const_a, line_a) in enumerate(seen_methods):
            for name_b, params_b, const_b, line_b in seen_methods[idx_a + 1 :]:
                if abs(line_b - line_a) > 25:
                    break
                if (
                    name_a == name_b
                    and params_a == params_b
                    and const_a != const_b
                    and (name_a, line_a) not in reported_dups
                ):
                    reported_dups.add((name_a, line_a))
                    emit(
                        "RULE-DEDUP-03",
                        "INFO",
                        min(line_a, line_b),
                        f"Method '{name_a}' duplicates const and non-const overloads; use C++23 'this auto &self' or a const-only accessor",
                    )

    # Rule 8: static_cast to integer type that could use std::to_underlying
    for line_idx, line in enumerate(lines_no_comments, start=1):
        if re.search(r"static_cast<std::underlying_type_t<[^>]+>>", line):
            emit("RULE-UNDERLYING-01", "INFO", line_idx, "Cast using verbose std::underlying_type_t can use C++23 std::to_underlying()")

    for line_idx, stripped in enumerate(lines_no_comments, start=1):
        # Rule 9: Strict One-Way Layer Dependency DAG
        if forbidden_includes:
            inc_match = re.search(r'#\s*include\s*"clak2/([a-z0-9_]+)/', stripped)
            if inc_match and inc_match.group(1) in forbidden_includes:
                inc_layer = inc_match.group(1)
                emit(
                    "RULE-DAG-01",
                    "WARN",
                    line_idx,
                    f"Layer '{layer}' includes prohibited higher/peer layer 'clak2/{inc_layer}/'",
                )

        # Rule 10: ARM/Host Preprocessor Guard Consistency
        if ("__arm__" in stripped or "__thumb__" in stripped) and re.search(
            r"^\s*#\s*(?:if|elif)", stripped
        ):
            if "CLAK2_HOST_BUILD" not in stripped:
                emit(
                    "RULE-GUARD-01",
                    "WARN",
                    line_idx,
                    "ARM target preprocessor guard missing CLAK2_HOST_BUILD check",
                )

        # Rule 11: Prefer bitwise fast_math in hot DSP paths (RULE-MATH-01)
        if filepath.name != "fast_math.hpp" and re.search(
            r"\bstd::(?:isnan|isinf|isfinite)\s*\(", stripped
        ):
            emit(
                "RULE-MATH-01",
                "INFO",
                line_idx,
                "Prefer bitwise clak2::dsp::fast_math over std::isnan/isinf/isfinite in hot DSP paths",
            )

        # Rule 12: Compound assignment on volatile or target MMIO peripheral registers
        is_volatile_rmw = "volatile" in stripped and bool(re.search(r"(\|=|&=|\^=|\+=|-=)", stripped))
        is_target_mmio_rmw = layer == "target" and bool(MMIO_COMPOUND_ASSIGN_RE.search(stripped))
        if is_volatile_rmw or is_target_mmio_rmw:
            emit(
                "RULE-VOLATILE-01",
                "WARN",
                line_idx,
                "Compound assignment on volatile/MMIO register; use explicit single-load and single-store",
            )

    # Rule 13: Hardware driver classes in drv/ and target/ must enforce Rule of Zero
    # (deleted copy constructor, or deleted default constructor for static-only utility classes)
    if filepath.suffix in [".hpp"] and layer in {"target", "drv"}:
        for m in DRIVER_CLASS_DEF_RE.finditer(content_no_comments):
            cls_name = m.group(1)
            line_no = content_no_comments[: m.start()].count("\n") + 1
            has_deleted_copy = bool(
                re.search(
                    rf"\b{cls_name}\s*\(\s*const\s+{cls_name}\s*&\s*\)\s*=\s*delete",
                    content_no_comments,
                )
            )
            has_deleted_ctor = bool(
                re.search(
                    rf"\b{cls_name}\s*\(\s*\)\s*=\s*delete",
                    content_no_comments,
                )
            )
            if not (has_deleted_copy or has_deleted_ctor):
                emit(
                    "RULE-ROZ-01",
                    "WARN",
                    line_no,
                    f"Hardware driver class '{cls_name}' missing deleted copy constructor (Rule of Zero)",
                )

    # Rule 14: CMSIS / LL static_assert parity for host-visible hardware constants
    if filepath.suffix in [".hpp"] and layer in {"bsp", "target"}:
        if target_cpp_corpus is None:
            target_cpp_corpus = getattr(scan_file, "_target_cpp_corpus", None)
            if target_cpp_corpus is None:
                target_cpp_corpus = "\n".join(
                    p.read_text(encoding="utf-8", errors="ignore")
                    for p in (SRC_DIR / "target" / "stm32h7").glob("*.cpp")
                )
                setattr(scan_file, "_target_cpp_corpus", target_cpp_corpus)
        for m in re.finditer(
            r"constexpr\s+uint[0-9]+_t\s+(k(?:Dmamux1Req(?:Adc1|Sai2A)|Adc1Stream|Sai2AStream|HseFrequencyHz|IwdgMaxReload))\b",
            content_no_comments,
        ):
            const_name = m.group(1)
            line_no = content_no_comments[: m.start()].count("\n") + 1
            if not re.search(rf"static_assert\s*\([^;]*\b{const_name}\b", target_cpp_corpus):
                emit(
                    "RULE-PARITY-01",
                    "WARN",
                    line_no,
                    f"Hardware constant '{const_name}' missing CMSIS/LL static_assert parity in src/target/stm32h7/*.cpp",
                )

    # Rule 16: Boot safety invariants (RULE-BOOT-01)
    if layer == "bsp" and filepath.suffix in [".hpp", ".h"]:
        for line_idx, stripped in enumerate(lines_no_comments, start=1):
            if re.search(r"\bk[A-Za-z0-9_]*DelayIterations[A-Za-z0-9_]*\b", stripped):
                emit(
                    "RULE-BOOT-01",
                    "WARN",
                    line_idx,
                    "Busy-wait NOP delay iteration constant in bsp/; use SysTick + WaitForInterrupt() pacing",
                )

    if rel_path == Path("src/main.cpp"):
        app_main_match = re.search(
            r"\bclak2_app_main\s*\([^)]*\)\s*(?:noexcept\s*)?\{", content_no_comments
        )
        if app_main_match:
            depth = 1
            pos = app_main_match.end()
            while pos < len(content_no_comments) and depth > 0:
                ch = content_no_comments[pos]
                if ch == "{":
                    depth += 1
                elif ch == "}":
                    depth -= 1
                pos += 1
            app_main_body = content_no_comments[app_main_match.end() : pos]
            gpio_match = re.search(r"\bInitializeSafeBootGpios\s*\(", app_main_body)
            analog_match = re.search(r"\bInitializeAnalogAndMonitoring\s*\(", app_main_body)
            sys_init_match = re.search(r"\bg_system\.Initialize\s*\(", app_main_body)
            if analog_match and (gpio_match is None or gpio_match.start() > analog_match.start()):
                line_no = (
                    content_no_comments[
                        : app_main_match.end() + analog_match.start()
                    ].count("\n")
                    + 1
                )
                emit(
                    "RULE-BOOT-01",
                    "WARN",
                    line_no,
                    "clak2_app_main() must call InitializeSafeBootGpios() before InitializeAnalogAndMonitoring()",
                )
            if sys_init_match and (
                analog_match is None or analog_match.start() > sys_init_match.start()
            ):
                line_no = (
                    content_no_comments[
                        : app_main_match.end() + sys_init_match.start()
                    ].count("\n")
                    + 1
                )
                emit(
                    "RULE-BOOT-01",
                    "WARN",
                    line_no,
                    "clak2_app_main() must call InitializeAnalogAndMonitoring() before g_system.Initialize()",
                )


def scan_file(filepath):
    content = filepath.read_text(encoding="utf-8", errors="ignore")
    scan_text(content, filepath)


def main():
    print("=== CLAK2 Codebase Modernization & De-duplication Scanner ===")
    all_files = sorted(list(INC_DIR.rglob("*.hpp")) + list(INC_DIR.rglob("*.h")) +
                       list(SRC_DIR.rglob("*.cpp")) + list(SRC_DIR.rglob("*.c")))

    for f in all_files:
        scan_file(f)

    print(f"Scanned {len(all_files)} files.")
    print(f"Found {len(findings)} modernization / de-duplication opportunities:\n")

    for f in findings:
        color = "\033[1;33m" if f["severity"] == "WARN" else "\033[0;36m"
        reset = "\033[0m"
        print(f"[{f['rule_id']}] {color}{f['severity']}{reset} {f['file']}:{f['line']} - {f['message']}")

    # Exit code: 0 in report mode
    strict_mode = "--strict" in sys.argv
    warn_count = sum(1 for f in findings if f["severity"] == "WARN")
    if strict_mode and warn_count > 0:
        print(f"\nStrict mode enabled: {warn_count} warnings found!")
        sys.exit(1)
    
    print("\nScan completed successfully.")
    return 0

if __name__ == "__main__":
    sys.exit(main())
