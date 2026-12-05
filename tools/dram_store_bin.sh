#!/usr/bin/env bash
# dram_store_bin - Store to binary file-backed DRAM
# Usage: dram_store_bin <dram_file> <addr> <bits> <value>
# Output: OK or ERROR

set -euo pipefail

DRAM_FILE="${1:-}"
ADDR="${2:-}"
BITS="${3:-}"
VALUE="${4:-}"

if [[ -z "$DRAM_FILE" || -z "$ADDR" || -z "$BITS" || -z "$VALUE" ]]; then
    echo "Usage: $0 <dram_file> <addr> <bits> <value>" >&2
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

# Convert value to decimal if hex (with or without 0x prefix)
if [[ "$VALUE" =~ ^0x ]]; then
    VALUE_DEC=$((16#${VALUE#0x}))
elif [[ "$VALUE" =~ ^[0-9a-fA-F]+$ ]]; then
    VALUE_DEC=$((16#$VALUE))
else
    VALUE_DEC=$VALUE
fi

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

# Create temp file for atomic update
TMP_FILE=$(mktemp)
trap "rm -f $TMP_FILE" EXIT

# Copy original file to temp
cp "$DRAM_FILE" "$TMP_FILE"

# Write value as little-endian bytes at offset
for ((i=0; i<BYTES; i++)); do
    BYTE_VAL=$(((VALUE_DEC >> (8 * i)) & 0xff))
    printf "\\x%02x" $BYTE_VAL | dd of="$TMP_FILE" bs=1 seek=$((OFFSET + i)) count=1 conv=notrunc 2>/dev/null
done

# Atomic replace
mv "$TMP_FILE" "$DRAM_FILE"
echo "OK"