#!/usr/bin/env bash
# dram_load_bin - Load from binary file-backed DRAM
# Usage: dram_load_bin <dram_file> <addr> <bits>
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

# Read bytes from binary file
VALUE=$(dd if="$DRAM_FILE" bs=1 skip=$OFFSET count=$BYTES 2>/dev/null | od -An -tx1 -v | tr -d ' \n')
if [[ -z "$VALUE" ]]; then
    # Not found = zero
    printf "%0*lx\n" $((BYTES * 2)) 0
    exit 0
fi

# Convert from little-endian byte order to host value
RESULT=0
for ((i=0; i<BYTES; i++)); do
    BYTE_HEX="${VALUE:$((i*2)):2}"
    BYTE_VAL=$((16#$BYTE_HEX))
    RESULT=$((RESULT | (BYTE_VAL << (8 * i))))
done

printf "%lx\n" $RESULT