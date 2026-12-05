#!/usr/bin/env bash
# stack_pop - Pop value from stack
# Usage: stack_pop <stack_file> <dram_file> <hart>
# Output: value (hex)

set -euo pipefail

STACK_FILE="${1:-}"
DRAM_FILE="${2:-}"
HART="${3:-}"

if [[ -z "$STACK_FILE" || -z "$DRAM_FILE" || -z "$HART" ]]; then
    echo "Usage: $0 <stack_file> <dram_file> <hart>" >&2
    exit 1
fi

# Get current SP from last line of stack file
LAST_LINE=$(tail -n 1 "$STACK_FILE" 2>/dev/null)
if [[ -z "$LAST_LINE" ]]; then
    echo "ERROR: Stack not initialized" >&2
    exit 1
fi

# Parse last line for SP (handle both INIT and PUSH/POP formats)
# INIT format: timestamp|hart|INIT|addr|value|sp_before|sp_after
# PUSH/POP format: timestamp|hart|op|addr|value|sp_before|sp_after
IFS='|' read -r TS HART_OP OP ADDR VAL SP_BEFORE SP_AFTER <<< "$LAST_LINE"
if [[ "$OP" == "INIT" ]]; then
    SP=$SP_AFTER
else
    SP=$SP_AFTER
fi

# Convert SP from hex to decimal
if [[ "$SP" =~ ^0x ]]; then
    SP_DEC=$((16#${SP#0x}))
else
    SP_DEC=$((16#$SP))
fi
SP_HEX=$(printf "%x" $SP_DEC)

# Read value from DRAM at SP
VALUE_HEX=$(./dram_load.sh "$DRAM_FILE" "$SP" 64)
# dram_load.sh now outputs without 0x prefix
VALUE_DEC=$((16#$VALUE_HEX))

# Stack grows up when popping (increasing addresses)
NEW_SP_DEC=$((SP_DEC + 8))
NEW_SP_HEX=$(printf "%x" $NEW_SP_DEC)
NEW_SP="0x$NEW_SP_HEX"

# Append to stack ledger
TIMESTAMP=$(date +%s%N)
echo "${TIMESTAMP}|${HART}|POP|${SP_HEX}|${VALUE_HEX}|${SP_HEX}|${NEW_SP_HEX}" >> "$STACK_FILE"

echo "$VALUE_HEX"