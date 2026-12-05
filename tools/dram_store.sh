#!/usr/bin/env bash
# dram_store - Store to file-backed DRAM
# Usage: dram_store <dram_file> <addr> <bits> <value>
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

# Convert addr to decimal if hex
if [[ "$ADDR" =~ ^0x ]]; then
    ADDR_DEC=$((16#${ADDR#0x}))
else
    ADDR_DEC=$ADDR
fi

# Convert value to decimal if hex
if [[ "$VALUE" =~ ^0x ]]; then
    VALUE_DEC=$((16#${VALUE#0x}))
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

LINE_NUM=$((OFFSET / 16 + 1))
LINE_OFFSET=$((OFFSET % 16))

# Create temp file for atomic update
TMP_FILE=$(mktemp)
trap "rm -f $TMP_FILE" EXIT

# Read dram.txt, update line, write back
LINE_COUNT=0
while IFS= read -r line; do
    LINE_COUNT=$((LINE_COUNT + 1))
    if [[ $LINE_COUNT -eq $LINE_NUM ]]; then
        # Update this line
        BYTES_ARR=($line)
        if [[ ${#BYTES_ARR[@]} -lt 2 ]]; then
            # Line doesn't exist or malformed, create new
            ADDR_HEX=$(printf "%08lx" $ADDR_DEC)
            # Build new line with zeros
            NEW_LINE="$ADDR_HEX"
            for ((i=0; i<16; i++)); do
                if [[ $i -ge $LINE_OFFSET && $i -lt $((LINE_OFFSET + BYTES)) ]]; then
                    BYTE_IDX=$((i - LINE_OFFSET))
                    BYTE_VAL=$(((VALUE_DEC >> (8 * BYTE_IDX)) & 0xff))
                    NEW_LINE="$NEW_LINE $(printf "%02x" $BYTE_VAL)"
                else
                    NEW_LINE="$NEW_LINE 00"
                fi
            done
            echo "$NEW_LINE" >> "$TMP_FILE"
        else
            # Update existing line
            ADDR_HEX=${BYTES_ARR[0]}
            NEW_LINE="$ADDR_HEX"
            for ((i=0; i<16; i++)); do
                if [[ $i -ge $LINE_OFFSET && $i -lt $((LINE_OFFSET + BYTES)) ]]; then
                    BYTE_IDX=$((i - LINE_OFFSET))
                    BYTE_VAL=$(((VALUE_DEC >> (8 * BYTE_IDX)) & 0xff))
                    NEW_LINE="$NEW_LINE $(printf "%02x" $BYTE_VAL)"
                else
                    NEW_LINE="$NEW_LINE ${BYTES_ARR[$((i + 1))]}"
                fi
            done
            echo "$NEW_LINE" >> "$TMP_FILE"
        fi
    else
        echo "$line" >> "$TMP_FILE"
    fi
done < "$DRAM_FILE"

# If line didn't exist, append
if [[ $LINE_COUNT -lt $LINE_NUM ]]; then
    for ((i=LINE_COUNT+1; i<LINE_NUM; i++)); do
        ADDR=$((DRAM_BASE + (i - 1) * 16))
        ADDR_HEX=$(printf "%08lx" $ADDR)
        echo "$ADDR_HEX 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00" >> "$TMP_FILE"
    done
    # Now add the target line
    ADDR_HEX=$(printf "%08lx" $ADDR_DEC)
    NEW_LINE="$ADDR_HEX"
    for ((i=0; i<16; i++)); do
        if [[ $i -ge $LINE_OFFSET && $i -lt $((LINE_OFFSET + BYTES)) ]]; then
            BYTE_IDX=$((i - LINE_OFFSET))
            BYTE_VAL=$(((VALUE_DEC >> (8 * BYTE_IDX)) & 0xff))
            NEW_LINE="$NEW_LINE $(printf "%02x" $BYTE_VAL)"
        else
            NEW_LINE="$NEW_LINE 00"
        fi
    done
    echo "$NEW_LINE" >> "$TMP_FILE"
fi

# Atomic replace
mv "$TMP_FILE" "$DRAM_FILE"
echo "OK"