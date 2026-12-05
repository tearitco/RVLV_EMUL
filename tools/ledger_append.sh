#!/usr/bin/env bash
# ledger_append - Append to memory access ledger
# Usage: ledger_append <ledger_file> <hart> <pc> <op> <addr> <bits> <value> <result>
# Output: OK

set -euo pipefail

LEDGER_FILE="${1:-}"
HART="${2:-}"
PC="${3:-}"
OP="${4:-}"
ADDR="${5:-}"
BITS="${6:-}"
VALUE="${7:-}"
RESULT="${8:-}"

if [[ -z "$LEDGER_FILE" || -z "$HART" || -z "$PC" || -z "$OP" || -z "$ADDR" || -z "$BITS" || -z "$VALUE" || -z "$RESULT" ]]; then
    echo "Usage: $0 <ledger_file> <hart> <pc> <op> <addr> <bits> <value> <result>" >&2
    exit 1
fi

TIMESTAMP=$(date +%s%N)  # nanosecond timestamp
echo "${TIMESTAMP}|${HART}|${PC}|${OP}|${ADDR}|${BITS}|${VALUE}|${RESULT}" >> "$LEDGER_FILE"
echo "OK"