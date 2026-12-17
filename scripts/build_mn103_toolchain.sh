#!/usr/bin/env bash
# Builds a freestanding mn10300-elf GNU binutils + GCC C/C++ cross-compiler
# into $HOME/opt/mn10300-elf (~5 minutes on a multi-core machine).
#
# Prerequisites (Ubuntu/Debian):
#   sudo apt install build-essential bison flex texinfo libgmp-dev libmpfr-dev libmpc-dev wget

set -euo pipefail

BINUTILS_VER="2.42"
GCC_VER="13.3.0"
PREFIX="${PREFIX:-$HOME/opt/mn10300-elf}"
BUILD_DIR="${BUILD_DIR:-/tmp/mn10300-toolchain-build}"
JOBS="$(nproc)"

mkdir -p "$BUILD_DIR" "$PREFIX"
cd "$BUILD_DIR"

echo "=== 1. Downloading binutils-${BINUTILS_VER} and gcc-${GCC_VER} ==="
[ -f "binutils-${BINUTILS_VER}.tar.xz" ] || \
    wget -q --show-progress "https://ftp.gnu.org/gnu/binutils/binutils-${BINUTILS_VER}.tar.xz"
[ -f "gcc-${GCC_VER}.tar.xz" ] || \
    wget -q --show-progress "https://ftp.gnu.org/gnu/gcc/gcc-${GCC_VER}/gcc-${GCC_VER}.tar.xz"

[ -d "binutils-${BINUTILS_VER}" ] || tar -xf "binutils-${BINUTILS_VER}.tar.xz"
[ -d "gcc-${GCC_VER}" ]           || tar -xf "gcc-${GCC_VER}.tar.xz"

echo "=== 2. Building mn10300-elf binutils ==="
mkdir -p build-binutils
cd build-binutils
"../binutils-${BINUTILS_VER}/configure" \
    --target=mn10300-elf \
    --prefix="$PREFIX" \
    --disable-nls \
    --disable-werror
make -j"$JOBS"
make install

export PATH="$PREFIX/bin:$PATH"

echo "=== 3. Building freestanding mn10300-elf GCC (C + C++, no libc/libstdc++) ==="
cd "$BUILD_DIR"
mkdir -p build-gcc
cd build-gcc
"../gcc-${GCC_VER}/configure" \
    --target=mn10300-elf \
    --prefix="$PREFIX" \
    --enable-languages=c,c++ \
    --without-headers \
    --disable-shared \
    --disable-threads \
    --disable-libssp \
    --disable-libquadmath \
    --disable-libstdc++-v3 \
    --disable-nls
make -j"$JOBS" all-gcc all-target-libgcc
make install-gcc install-target-libgcc

echo ""
echo "=== DONE ==="
echo "Add to PATH: export PATH=\"$PREFIX/bin:\$PATH\""
echo "Verify:      $PREFIX/bin/mn10300-elf-g++ --version"
