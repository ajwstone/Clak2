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

if [ ! -f "build/compile_commands.json" ]; then
    echo "Configuring stm32h7b0-release to generate build/compile_commands.json..."
    cmake --preset stm32h7b0-release >/dev/null
fi

ARM_TIDY_TMPDIR=$(mktemp -d)
trap 'rm -rf "${ARM_TIDY_TMPDIR:-}"' EXIT

ARM_PROBE_CMD=()
while IFS= read -r -d '' tok; do
    ARM_PROBE_CMD+=("${tok}")
done < <(python3 - "${ARM_TIDY_TMPDIR}" <<'PY'
import json
import shlex
import sys
from pathlib import Path

out_dir = Path(sys.argv[1])
with open("build/compile_commands.json", "r", encoding="utf-8") as f:
    db = json.load(f)

if not db:
    raise SystemExit("build/compile_commands.json is empty")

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

ARM_EXTRA_ARGS=(
    -extra-arg=--target=thumbv7em-none-eabihf
    -extra-arg=-nostdlibinc
    -extra-arg=-Wno-unknown-warning-option
    -extra-arg=-Wno-unknown-attributes
)
while IFS= read -r inc_dir; do
    if [ -d "${inc_dir}" ]; then
        ARM_EXTRA_ARGS+=("-extra-arg=-isystem${inc_dir}")
    fi
done < <("${ARM_PROBE_CMD[@]}" -E -x c++ - -v </dev/null 2>&1 | awk '/#include <\.\.\.> search starts here:/{flag=1;next}/End of search list/{flag=0}flag{print $1}')

ARM_TARGET_REGEX="${PROJECT_ROOT}/(src/main\.cpp|src/target/stm32h7/.*\.cpp)"
echo "Running clang-tidy static analysis (ARM) on: ${ARM_TARGET_REGEX}"
run-clang-tidy -p "${ARM_TIDY_TMPDIR}" -j "$(nproc)" "${ARM_EXTRA_ARGS[@]}" -quiet "${ARM_TARGET_REGEX}"
echo "clang-tidy check completed successfully."
