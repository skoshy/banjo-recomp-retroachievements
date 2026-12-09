#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

BUILD_TYPE="${BUILD_TYPE:-Release}"
SKIP_TESTS="${SKIP_TESTS:-0}"

echo "==> Building native extlib ($BUILD_TYPE)..."
CMAKE_EXTRA_ARGS=()
if [[ "$(uname -s)" == "Darwin" ]]; then
    CMAKE_EXTRA_ARGS+=(-DCMAKE_OSX_ARCHITECTURES="${OSX_ARCHS:-arm64;x86_64}")
fi
cmake -S extlib -B extlib/build -DCMAKE_BUILD_TYPE="$BUILD_TYPE" "${CMAKE_EXTRA_ARGS[@]}"
cmake --build extlib/build -j

if [[ "$SKIP_TESTS" != "1" ]]; then
    echo "==> Running extlib verification tests..."
    ctest --test-dir extlib/build --output-on-failure
fi

echo "==> Building MIPS mod ELF..."
make

mkdir -p build
OS_NAME="$(uname -s)"
if [[ "$OS_NAME" == "Darwin" ]]; then
    EXTLIB_SRC="extlib/build/bk_retroachievements_extlib.dylib"
elif [[ "$OS_NAME" == "Linux" ]]; then
    EXTLIB_SRC="extlib/build/bk_retroachievements_extlib.so"
else
    EXTLIB_SRC="extlib/build/bk_retroachievements_extlib.dll"
fi

if [[ -f "$EXTLIB_SRC" ]]; then
    cp -f "$EXTLIB_SRC" build/
    echo "==> Copied $EXTLIB_SRC -> build/"
fi

RECOMP_MOD_TOOL="${RECOMP_MOD_TOOL:-$(command -v RecompModTool || true)}"
if [[ -z "$RECOMP_MOD_TOOL" && -x "$ROOT_DIR/tools/RecompModTool" ]]; then
    RECOMP_MOD_TOOL="$ROOT_DIR/tools/RecompModTool"
fi

if [[ -n "$RECOMP_MOD_TOOL" ]]; then
    echo "==> Packaging .nrm with $RECOMP_MOD_TOOL..."
    "$RECOMP_MOD_TOOL" mod.toml build
    echo "==> Output artifacts in build/:"
    ls -lh build/bk_retroachievements.nrm build/bk_retroachievements_extlib.*
    if [[ -d "$ROOT_DIR/recomp-test/mods" ]]; then
        cp -f build/bk_retroachievements.nrm build/bk_retroachievements_extlib.* "$ROOT_DIR/recomp-test/mods/"
        echo "==> Synced mod artifacts to recomp-test/mods/"
    fi
else
    echo "WARNING: RecompModTool not found in PATH or ./tools/RecompModTool."
    echo "         build/mod.elf was built; run 'RecompModTool mod.toml build' to package bk_retroachievements.nrm."
fi
