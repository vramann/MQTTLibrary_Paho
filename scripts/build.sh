#!/usr/bin/env bash
# Build the mqtt-library project.
# Usage: ./scripts/build.sh [debug|release|asan] [extra cmake args...]
set -euo pipefail

PRESET="${1:-debug}"
shift || true

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(dirname "$SCRIPT_DIR")"

echo "==> Configuring preset: ${PRESET}"
cmake --preset "${PRESET}" -S "${PROJECT_DIR}" "$@"

echo "==> Building..."
cmake --build "${PROJECT_DIR}/build" --parallel "$(nproc)"

echo "==> Build complete."
if [[ "${PRESET}" == "debug" ]]; then
    echo "==> Running tests..."
    ctest --preset debug --output-on-failure
fi
