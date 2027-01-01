#!/usr/bin/env bash
set -euo pipefail

RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m'

echo -e "${BLUE}=== Starting CLAK2 (STM32H7B0) Firmware Automated Compliance Verification ===${NC}"

PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${PROJECT_ROOT}"

for ver in 1.23.0 1.22.0 1.21.0; do
    if [ -d "/opt/st/stm32cubeclt_${ver}/Ninja/bin" ]; then
        export PATH="/opt/st/stm32cubeclt_${ver}/Ninja/bin:${PATH}"
        break
    fi
done
for ver in 1.23.0 1.22.0 1.21.0; do
    if [ -d "/opt/st/stm32cubeclt_${ver}/st-arm-clang/bin" ]; then
        export PATH="/opt/st/stm32cubeclt_${ver}/st-arm-clang/bin:${PATH}"
        break
    fi
done

FAILURES=0
CLEAN_BUILD=0
for arg in "$@"; do
    if [ "${arg}" = "--clean" ] || [ "${arg}" = "--fresh" ]; then
        CLEAN_BUILD=1
    fi
done

scan_source_pattern() {
    local pattern="$1"
    local exclude_pattern="${2:-}"
    python3 - "$pattern" "$exclude_pattern" <<'PY'
import re
import sys
from pathlib import Path

pattern = re.compile(sys.argv[1])
exclude = re.compile(sys.argv[2]) if sys.argv[2] else None
hits = []
for root_name in ("inc", "src"):
    root = Path(root_name)
    if not root.exists():
        continue
    for p in sorted(root.rglob("*")):
        if p.suffix not in {".hpp", ".cpp", ".h", ".c"} or not p.is_file():
            continue
        raw = p.read_text(encoding="utf-8", errors="ignore")
        stripped = re.sub(
            r"/\*.*?\*/",
            lambda m: "\n" * m.group(0).count("\n"),
            raw,
            flags=re.DOTALL,
        )
        stripped = re.sub(r"//.*$", "", stripped, flags=re.MULTILINE)
        stripped = re.sub(r'"(?:\\.|[^"\\])*"', '""', stripped)
        for line_no, line in enumerate(stripped.splitlines(), start=1):
            if pattern.search(line) and (exclude is None or not exclude.search(line)):
                hits.append(f"{p}:{line_no}: {line.strip()}")

if hits:
    print("\n".join(hits))
    sys.exit(1)
sys.exit(0)
PY
}

# Check 1: Zero Heap
echo -n "Check 1 - Zero heap allocation... "
BANNED_MEM_PATTERNS="(\bmalloc\b|\bcalloc\b|\brealloc\b|\bfree\b|\bnew\b|\bdelete\b|std::vector\b|std::string\b|std::list\b|std::map\b|std::unordered_map\b|std::unique_ptr\b|std::shared_ptr\b)"
if MEM_HITS=$(scan_source_pattern "${BANNED_MEM_PATTERNS}" "=\s*delete\s*;"); then
    echo -e "${GREEN}[PASSED]${NC}"
else
    echo -e "${RED}[FAILED]${NC}"
    echo -e "${RED}${MEM_HITS}${NC}"
    FAILURES=$((FAILURES + 1))
fi

# Check 2: Single-Precision FPU Only
echo -n "Check 2 - Single-precision FPU (no double / unsuffixed float literals)... "
BANNED_DOUBLE_PATTERNS="(\bdouble\b|[0-9]+\.[0-9]+([eE][+-]?[0-9]+)?([^fFeEa-zA-Z0-9_]|$)|\b[0-9]+[eE][+-]?[0-9]+([^fFa-zA-Z0-9_]|$))"
UDL_LONG_DOUBLE_EXCLUDE='operator\s*""\s*_[A-Za-z0-9_]+\s*\(\s*long\s+double\b'
if DOUBLE_HITS=$(scan_source_pattern "${BANNED_DOUBLE_PATTERNS}" "${UDL_LONG_DOUBLE_EXCLUDE}"); then
    echo -e "${GREEN}[PASSED]${NC}"
else
    echo -e "${RED}[FAILED]${NC}"
    echo -e "${RED}${DOUBLE_HITS}${NC}"
    FAILURES=$((FAILURES + 1))
fi

# Check 3: Banned -ffast-math / Ofast / CMSIS-DSP Biquads
echo -n "Check 3 - No unsafe -ffast-math / Ofast / CMSIS-DSP biquads... "
if MATH_HITS=$(scan_source_pattern "(arm_biquad_cascade|optimize\s*\(\s*\"Ofast\"|-ffast-math|-ffinite-math-only)"); then
    echo -e "${GREEN}[PASSED]${NC}"
else
    echo -e "${RED}[FAILED]${NC}"
    echo -e "${RED}${MATH_HITS}${NC}"
    FAILURES=$((FAILURES + 1))
fi

# Check 4: Clang-Format
echo -n "Check 4 - clang-format style compliance... "
CPP_FILES=$(find inc src test -type f \( -name "*.hpp" -o -name "*.cpp" -o -name "*.h" -o -name "*.c" \) 2>/dev/null || true)
if [ -n "${CPP_FILES}" ]; then
    if FORMAT_OUT=$(echo "${CPP_FILES}" | xargs clang-format --dry-run -Werror 2>&1); then
        echo -e "${GREEN}[PASSED]${NC}"
    else
        echo -e "${RED}[FAILED]${NC}"
        echo "${FORMAT_OUT}" | tail -n 40
        echo -e "${YELLOW}Run 'clang-format -i \$(find inc src test -name \"*.hpp\" -o -name \"*.cpp\")' to fix.${NC}"
        FAILURES=$((FAILURES + 1))
    fi
else
    echo -e "${GREEN}[PASSED (no files)]${NC}"
fi

# Check 5: Host Google Tests & ASan/UBSan
echo -n "Check 5 - Host Google Tests (standard & ASan/UBSan)... "
if HOST_OUT=$("${PROJECT_ROOT}/scripts/run_host_tests.sh" 2>&1); then
    echo -e "${GREEN}[PASSED]${NC}"
else
    echo -e "${RED}[FAILED]${NC}"
    echo "${HOST_OUT}" | tail -n 60
    FAILURES=$((FAILURES + 1))
fi

# Check 6: Modernization Scanner & Clang-Tidy
echo -n "Check 6 - Modernization scanner & clang-tidy... "
if LINT_OUT=$(
    python3 "${PROJECT_ROOT}/scripts/scan_modernization_candidates.py" --strict 2>&1 && \
    "${PROJECT_ROOT}/scripts/run_clang_tidy.sh" 2>&1
); then
    echo -e "${GREEN}[PASSED]${NC}"
else
    echo -e "${RED}[FAILED]${NC}"
    echo "${LINT_OUT}" | tail -n 60
    FAILURES=$((FAILURES + 1))
fi

# Check 7: ARM Target Builds (default no-LPUART + LPUART, Full LTO)
echo -n "Check 7 - ARM Cortex-M7 Release builds (default no-LPUART + LPUART, Full LTO)... "
if [ -f "src/main.cpp" ] && [ -f "linker/stm32h7b0.ld" ]; then
    ARM_CFG_ARGS=(--preset stm32h7b0-release)
    LPUART_CFG_ARGS=(--preset stm32h7b0-release-lpuart)
    if [ ${CLEAN_BUILD} -eq 1 ] || [ ! -f "build/build.ninja" ]; then
        ARM_CFG_ARGS+=(--fresh)
    fi
    if [ ${CLEAN_BUILD} -eq 1 ] || [ ! -f "build_lpuart/build.ninja" ]; then
        LPUART_CFG_ARGS+=(--fresh)
    fi
    if ARM_OUT=$(
        ( [ -f "build/build.ninja" ] && [ ${CLEAN_BUILD} -eq 0 ] || cmake "${ARM_CFG_ARGS[@]}" 2>&1 ) && \
        cmake --build --preset stm32h7b0-release -j"$(nproc)" 2>&1 && \
        ( [ -f "build_lpuart/build.ninja" ] && [ ${CLEAN_BUILD} -eq 0 ] || cmake "${LPUART_CFG_ARGS[@]}" 2>&1 ) && \
        cmake --build --preset stm32h7b0-release-lpuart -j"$(nproc)" 2>&1
    ) && [ -f "build/fw.elf" ] && [ -f "build_lpuart/fw.elf" ]; then
        echo -e "${GREEN}[PASSED]${NC}"
    else
        echo -e "${RED}[FAILED]${NC}"
        echo "${ARM_OUT:-}" | tail -n 60
        FAILURES=$((FAILURES + 1))
    fi

    # Check 8: Layer 2 ELF Codegen, Placement & Stack Depth
    echo -n "Check 8 - Layer 2 ELF codegen, placement & stack depth... "
    if [ -f "build/fw.elf" ] && [ -f "build_lpuart/fw.elf" ]; then
        if ELF_OUT=$(python3 "${PROJECT_ROOT}/scripts/verify_elf.py" build/fw.elf --summary-only 2>&1) && \
           LPUART_ELF_OUT=$(python3 "${PROJECT_ROOT}/scripts/verify_elf.py" build_lpuart/fw.elf --summary-only 2>&1); then
            echo -e "${GREEN}[PASSED]${NC} (release: ${ELF_OUT} | lpuart: ${LPUART_ELF_OUT})"
        else
            echo -e "${RED}[FAILED]${NC}"
            echo "${ELF_OUT:-}" | tail -n 40
            echo "${LPUART_ELF_OUT:-}" | tail -n 40
            FAILURES=$((FAILURES + 1))
        fi
    else
        echo -e "${RED}[FAILED] (build/fw.elf or build_lpuart/fw.elf missing)${NC}"
        FAILURES=$((FAILURES + 1))
    fi
else
    echo -e "${YELLOW}[SKIPPED: target sources missing (src/main.cpp / linker/stm32h7b0.ld)]${NC}"
fi

# Check 9: Host Test Coverage Gate
echo -n "Check 9 - Host test coverage gate... "
COV_CFG_ARGS=(--preset host-coverage)
if [ ${CLEAN_BUILD} -eq 1 ] || [ ! -f "build_cov/build.ninja" ]; then
    COV_CFG_ARGS+=(--fresh)
fi
if COV_OUT=$(
    ( [ -f "build_cov/build.ninja" ] && [ ${CLEAN_BUILD} -eq 0 ] || cmake "${COV_CFG_ARGS[@]}" 2>&1 ) && \
    cmake --build --preset host-coverage -j"$(nproc)" 2>&1 && \
    find build_cov -name "*.gcda" -delete && \
    ctest --preset host-coverage --output-on-failure 2>&1
); then
    if COV_SUM=$(python3 "${PROJECT_ROOT}/scripts/check_coverage.py" --build-dir build_cov --min-line 95.0 --min-branch 80.0 --summary-only 2>&1); then
        echo -e "${GREEN}[PASSED]${NC} (${COV_SUM})"
    else
        echo -e "${RED}[FAILED]${NC}"
        echo "${COV_SUM}" | tail -n 40
        FAILURES=$((FAILURES + 1))
    fi
else
    echo -e "${RED}[FAILED]${NC}"
    echo "${COV_OUT}" | tail -n 60
    FAILURES=$((FAILURES + 1))
fi

# Check 10: WebUSB Studio Node Unit Tests
echo -n "Check 10 - WebUSB Studio Node unit tests... "
WEB_DIR="${PROJECT_ROOT}/../web"
if [ -d "${WEB_DIR}/test" ]; then
    if ! command -v node >/dev/null 2>&1; then
        echo -e "${RED}[FAILED] (node not found on PATH)${NC}"
        FAILURES=$((FAILURES + 1))
    elif WEB_OUT=$(cd "${WEB_DIR}" && CLAK2_REQUIRE_CONTRACT=1 node --test test/*.test.js 2>&1); then
        WEB_PASS=$(printf '%s\n' "${WEB_OUT}" | grep -E 'pass [0-9]+' | tail -n 1 | awk '{print $NF}' || true)
        WEB_TESTS=$(printf '%s\n' "${WEB_OUT}" | grep -E 'tests [0-9]+' | tail -n 1 | awk '{print $NF}' || true)
        if [ -n "${WEB_PASS}" ] && [ -n "${WEB_TESTS}" ]; then
            echo -e "${GREEN}[PASSED]${NC} (${WEB_PASS}/${WEB_TESTS} tests)"
        else
            echo -e "${GREEN}[PASSED]${NC}"
        fi
    else
        echo -e "${RED}[FAILED]${NC}"
        echo "${WEB_OUT}" | tail -n 60
        FAILURES=$((FAILURES + 1))
    fi
else
    echo -e "${YELLOW}[SKIPPED: web/test missing]${NC}"
fi

if [ ${FAILURES} -eq 0 ]; then
    echo -e "${GREEN}=== ALL COMPLIANCE CHECKS PASSED ===${NC}"
    exit 0
else
    echo -e "${RED}=== COMPLIANCE VERIFICATION FAILED WITH ${FAILURES} ISSUE(S) ===${NC}"
    exit 1
fi
