#!/usr/bin/env bash
# Compiles the Olympus OM-D E-M1 (v4.6) Dual I.S. C++20 shim for MN10300
# and links it to the unused section_0 code cave @ VA 0x6DBD0010.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
PREFIX="${PREFIX:-$HOME/opt/mn10300-elf}"
export PATH="$PREFIX/bin:$PATH"

command -v mn10300-elf-g++ >/dev/null 2>&1 || {
    echo "ERROR: mn10300-elf-g++ not found in PATH or $PREFIX/bin."
    echo "Run $ROOT/scripts/build_mn103_toolchain.sh first."
    exit 1
}

mkdir -p "$ROOT/build/mn103"

# Default to production live Dual I.S. build with clean stock EXIF.
EXTRA_CXXFLAGS="${EXTRA_CXXFLAGS:--DSTAGE3_LIVE_BLC_IS}"

echo "=== Compiling src/dual_is_shim.cpp for classic MN10300 ==="
# shellcheck disable=SC2086
mn10300-elf-g++ -std=c++20 -Os \
    -ffreestanding -fno-exceptions -fno-rtti \
    -fno-threadsafe-statics -fno-use-cxa-atexit -nostdlib \
    -Wall -Wextra -Werror \
    ${EXTRA_CXXFLAGS} \
    -I"$ROOT/include" \
    -c "$ROOT/src/dual_is_shim.cpp" \
    -o "$ROOT/build/mn103/dual_is_shim.o"

echo "=== Assembling src/mn103_hooks.S (classic MN10300) ==="
# shellcheck disable=SC2086
mn10300-elf-gcc -x assembler-with-cpp \
    ${EXTRA_CXXFLAGS} \
    -c "$ROOT/src/mn103_hooks.S" \
    -o "$ROOT/build/mn103/mn103_hooks.o"

echo "=== Linking code cave @ VA 0x6DBD0010 (section_0 offset 0x0DEFF0) ==="
mn10300-elf-ld -T "$ROOT/scripts/mn103_cave.ld" \
    "$ROOT/build/mn103/mn103_hooks.o" \
    "$ROOT/build/mn103/dual_is_shim.o" \
    -o "$ROOT/build/mn103/dual_is_shim.elf"

mn10300-elf-objcopy -O binary -j .text "$ROOT/build/mn103/dual_is_shim.elf" \
    "$ROOT/build/mn103/dual_is_shim.bin"

echo "=== Section Sizes ==="
mn10300-elf-size "$ROOT/build/mn103/dual_is_shim.elf"
ls -lh "$ROOT/build/mn103/dual_is_shim.bin"
echo "Done: $ROOT/build/mn103/dual_is_shim.bin"
