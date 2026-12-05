#!/usr/bin/env bash
# dram_load - Load from file-backed DRAM
# Usage: dram_load <dram_file> <addr> <bits>
# Output: hex value or ERROR

set -euo pipefail

DRAM_FILE="${1:-}"
ADDR="${2:-}"
BITS="${3:-}"

if [[ -z "$DRAM_FILE" || -z "$ADDR" || -z "$BITS" ]]; then
    echo "Usage: $0 <dram_file> <addr> <bits>" >&2
    exit 1
fi

# Convert addr to decimal if hex (with or without 0x prefix)
if [[ "$ADDR" =~ ^0x ]]; then
    ADDR_DEC=$((16#${ADDR#0x}))
elif [[ "$ADDR" =~ ^[0-9a-fA-F]+$ ]]; then
    ADDR_DEC=$((16#$ADDR))
else
    ADDR_DEC=$ADDR
fi

# Calculate offset from DRAM_BASE (0x80000000)
DRAM_BASE=2147483648  # 0x80000000
OFFSET=$((ADDR_DEC - DRAM_BASE))

if [[ $OFFSET -lt 0 ]]; then
    echo "ERROR: Address below DRAM_BASE" >&2
    exit 1
fi

BYTES=$((BITS / 8))
if [[ $BYTES -lt 1 || $BYTES -gt 8 ]]; then
    echo "ERROR: Invalid bits" >&2
    exit 1
fi

# Find line in dram.txt (16 bytes per line)
LINE_NUM=$((OFFSET / 16 + 1))
LINE_OFFSET=$((OFFSET % 16))

# Read the line
LINE=$(sed -n "${LINE_NUM}p" "$DRAM_FILE" 2>/dev/null)
if [[ -z "$LINE" ]]; then
    # Not found = zero
    printf "%0*lx\n" $((BYTES * 2)) 0
    exit 0
fi

# Parse hex bytes from line (format: addr byte0 byte1 ...)
# Skip address field (first token)
BYTES_ARR=($LINE)
if [[ ${#BYTES_ARR[@]} -lt 2 ]]; then
    printf "%0*lx\n" $((BYTES * 2)) 0
    exit 0
fi

# Extract requested bytes
VALUE=0
for ((i=0; i<BYTES; i++)); do
    BYTE_IDX=$((LINE_OFFSET + i + 1))  # +1 to skip address
    if [[ $BYTE_IDX -lt ${#BYTES_ARR[@]} ]]; then
        BYTE=${BYTES_ARR[$BYTE_IDX]}
    else
        BYTE="00"
    fi
    VALUE=$((VALUE | (0x${BYTE} << (8 * i))))
done

printf "%lx\n" $VALUE