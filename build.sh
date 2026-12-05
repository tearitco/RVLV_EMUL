#!/bin/bash
# Simple build script for rvemu - no ninja required

set -e

SRC_DIR="src"
INCLUDE_DIR="includes"
FPGA_DIR="XO.SFPGA.NN/src"

SRCS=(
    "main.c"
    "src/bus.c"
    "src/clint.c"
    "src/cpu.c"
    "src/csr.c"
    "src/dram.c"
    "src/dtb.c"
    "src/efi.c"
    "src/fpu.c"
    "src/jit.c"
    "src/mmu.c"
    "src/plic.c"
    "src/sbi.c"
    "src/selftest.c"
    "src/syscall.c"
    "src/trap.c"
    "src/uart.c"
    "src/virtio.c"
    "XO.SFPGA.NN/src/fpga.c"
)

echo "Building rvemu..."
gcc -O2 -std=gnu11 \
    -I"$INCLUDE_DIR" -I"$FPGA_DIR" \
    -o /tmp/rvemu \
    "${SRCS[@]}" -lm

echo "Build complete: /tmp/rvemu"
