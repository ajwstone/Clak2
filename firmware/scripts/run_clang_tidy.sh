#!/usr/bin/env bash
set -euo pipefail

PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${PROJECT_ROOT}"

if [ ! -f "build_host/compile_commands.json" ]; then
    echo "Configuring build_host to generate compile_commands.json..."
    cmake --preset host-tests >/dev/null
fi

CXX_COMPILER="${CXX:-g++}"
EXTRA_ARGS=(
    -extra-arg=-D__cpp_concepts=202002L
    -extra-arg=-Wno-builtin-macro-redefined
    -extra-arg=-Wno-unknown-warning-option
    -extra-arg=-Wno-unknown-attributes
)

while IFS= read -r inc_dir; do
    if [ -d "${inc_dir}" ]; then
        EXTRA_ARGS+=("-extra-arg=-I${inc_dir}")
    fi
done < <("${CXX_COMPILER}" -E -x c++ - -v </dev/null 2>&1 | awk '/#include <\.\.\.> search starts here:/{flag=1;next}/End of search list/{flag=0}flag{print $1}')

HOST_REGEX="${PROJECT_ROOT}/(src/(dsp|pal|svc|usb|target)/.*|test/support/test_header_compliance\.cpp)"
if [ "$#" -gt 0 ]; then
    HOST_REGEX="$1"
    shift
    echo "Running clang-tidy static analysis on: ${HOST_REGEX}"
    run-clang-tidy -p build_host -j "$(nproc)" "${EXTRA_ARGS[@]}" -quiet "$@" "${HOST_REGEX}"
    exit 0
fi

echo "Running clang-tidy static analysis (host) on: ${HOST_REGEX}"
run-clang-tidy -p build_host -j "$(nproc)" "${EXTRA_ARGS[@]}" -quiet "${HOST_REGEX}"

if [ ! -f "src/main.cpp" ] || [ ! -f "linker/stm32h7b0.ld" ]; then
    echo "Skipping ARM clang-tidy pass (target sources missing)."
    exit 0
fi

ARM_TIDY_TMPDIR=$(mktemp -d)
trap 'rm -rf "${ARM_TIDY_TMPDIR:-}"' EXIT

run_arm_tidy() {
    local preset="$1"
    local build_dir="$2"
    local target_regex="$3"
    local label="$4"
    local tmp_sub="${ARM_TIDY_TMPDIR}/${preset}"
    mkdir -p "${tmp_sub}"

    if [ ! -f "${build_dir}/compile_commands.json" ]; then
        echo "Configuring ${preset} to generate ${build_dir}/compile_commands.json..."
        cmake --preset "${preset}" >/dev/null
    fi

    local probe_cmd=()
    while IFS= read -r -d '' tok; do
        probe_cmd+=("${tok}")
    done < <(python3 - "${build_dir}/compile_commands.json" "${tmp_sub}" <<'PY'
import json
import shlex
import sys
from pathlib import Path

in_db = Path(sys.argv[1])
out_dir = Path(sys.argv[2])
with open(in_db, "r", encoding="utf-8") as f:
    db = json.load(f)

if not db:
    raise SystemExit(f"{in_db} is empty")

cpp_entry = next((e for e in db if e.get("file", "").endswith(".cpp")), db[0])
cpp_tokens = shlex.split(cpp_entry["command"])

VALUE_FLAGS = ("--target", "--config", "--sysroot")
EQ_PREFIXES = tuple(f"{flag}=" for flag in VALUE_FLAGS) + (
    "-mcpu=",
    "-mfpu=",
    "-mfloat-abi=",
    "-std=",
)
STANDALONE_FLAGS = {"-mthumb"}

probe_cmd = [cpp_tokens[0]]
i = 1
while i < len(cpp_tokens):
    tok = cpp_tokens[i]
    if tok in VALUE_FLAGS and i + 1 < len(cpp_tokens):
        probe_cmd.extend([tok, cpp_tokens[i + 1]])
        i += 2
        continue
    if tok in STANDALONE_FLAGS or tok.startswith(EQ_PREFIXES):
        probe_cmd.append(tok)
    i += 1

for entry in db:
    tokens = shlex.split(entry["command"])
    if not tokens:
        continue
    rewritten = ["clang++"]
    j = 1
    while j < len(tokens):
        tok = tokens[j]
        if tok == "--config" and j + 1 < len(tokens):
            j += 2
            continue
        if tok.startswith("--config="):
            j += 1
            continue
        rewritten.append(tok)
        j += 1
    entry["command"] = shlex.join(rewritten)

with open(out_dir / "compile_commands.json", "w", encoding="utf-8") as f:
    json.dump(db, f)

for tok in probe_cmd:
    sys.stdout.write(tok + "\0")
PY
    )

    local arm_extra_args=(
        -extra-arg=--target=thumbv7em-none-eabihf
        -extra-arg=-nostdlibinc
        -extra-arg=-Wno-unknown-warning-option
        -extra-arg=-Wno-unknown-attributes
    )
    while IFS= read -r inc_dir; do
        if [ -d "${inc_dir}" ]; then
            arm_extra_args+=("-extra-arg=-isystem${inc_dir}")
        fi
    done < <("${probe_cmd[@]}" -E -x c++ - -v </dev/null 2>&1 | awk '/#include <\.\.\.> search starts here:/{flag=1;next}/End of search list/{flag=0}flag{print $1}')

    echo "Running clang-tidy static analysis (${label}) on: ${target_regex}"
    run-clang-tidy -p "${tmp_sub}" -j "$(nproc)" "${arm_extra_args[@]}" -quiet "${target_regex}"
}

run_arm_tidy "stm32h7b0-release-lpuart" "build_lpuart" "${PROJECT_ROOT}/(src/main\.cpp|src/target/stm32h7/.*\.cpp)" "ARM LPUART=ON"
run_arm_tidy "stm32h7b0-release" "build" "${PROJECT_ROOT}/src/main\.cpp" "ARM LPUART=OFF"
echo "clang-tidy check completed successfully."
