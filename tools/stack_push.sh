#!/usr/bin/env bash
# stack_push - Push value to stack
# Usage: stack_push <stack_file> <dram_file> <hart> <value>
# Output: new_sp (hex)

set -euo pipefail

STACK_FILE="${1:-}"
DRAM_FILE="${2:-}"
HART="${3:-}"
VALUE="${4:-}"

if [[ -z "$STACK_FILE" || -z "$DRAM_FILE" || -z "$HART" || -z "$VALUE" ]]; then
    echo "Usage: $0 <stack_file> <dram_file> <hart> <value>" >&2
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
    SP_DEC=$((SP))
else
    SP_DEC=$((16#$SP))
fi

# Convert VALUE to decimal if hex
if [[ "$VALUE" =~ ^0x ]]; then
    VALUE_DEC=$((VALUE))
else
    VALUE_DEC=$VALUE
fi

# Stack grows down (decreasing addresses)
NEW_SP_DEC=$((SP_DEC - 8))
NEW_SP_HEX=$(printf "%x" $NEW_SP_DEC)
NEW_SP="0x$NEW_SP_HEX"

# Write value to DRAM at NEW_SP
./dram_store.sh "$DRAM_FILE" "$NEW_SP" 64 "$VALUE" >/dev/null

# Append to stack ledger
TIMESTAMP=$(date +%s%N)
echo "${TIMESTAMP}|${HART}|PUSH|${NEW_SP_HEX}|${VALUE}|${SP}|${NEW_SP_HEX}" >> "$STACK_FILE"

printf "%s\n" $NEW_SP