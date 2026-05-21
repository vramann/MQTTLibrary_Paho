#!/usr/bin/env bash
# Install system prerequisites for building the mqtt-library.
# All library dependencies are fetched automatically by CMake FetchContent.
set -euo pipefail

if [[ "$(id -u)" -ne 0 ]]; then
    SUDO="sudo"
else
    SUDO=""
fi

echo "==> Installing build prerequisites..."
$SUDO apt-get update
$SUDO apt-get install -y --no-install-recommends \
    build-essential \
    cmake \
    git \
    libssl-dev \
    ca-certificates \
    pkg-config \
    ninja-build

echo "==> Prerequisites installed."
echo "    Run: ./scripts/build.sh debug"
