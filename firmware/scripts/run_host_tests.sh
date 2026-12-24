#!/usr/bin/env bash
set -euo pipefail

PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${PROJECT_ROOT}"

FRESH_ARGS=()
for arg in "$@"; do
    case "${arg}" in
        --fresh|--clean)
            FRESH_ARGS=(--fresh)
            ;;
    esac
done

echo "=== Configuring & Running CLAK2 Host Unit Tests (host-tests + host-sanitizers) ==="
cmake --preset host-tests "${FRESH_ARGS[@]}"
cmake --build --preset host-tests -j"$(nproc)"
ctest --preset host-tests -j"$(nproc)" --output-on-failure

cmake --preset host-sanitizers "${FRESH_ARGS[@]}"
cmake --build --preset host-sanitizers -j"$(nproc)"
ctest --preset host-sanitizers -j"$(nproc)" --output-on-failure
