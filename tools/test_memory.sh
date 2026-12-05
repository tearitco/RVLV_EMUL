#!/usr/bin/env bash
# Test file-backed memory system

set -euo pipefail

TEST_DIR=$(mktemp -d)
trap "rm -rf $TEST_DIR" EXIT

DRAM_FILE="$TEST_DIR/dram.txt"
STACK_FILE="$TEST_DIR/stack.txt"
LEDGER_FILE="$TEST_DIR/ledger.txt"

# Initialize empty dram.txt (just a few lines for testing)
# Format: address byte0 byte1 ...
echo "80000000 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00" > "$DRAM_FILE"
echo "80000010 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00" >> "$DRAM_FILE"
echo "80000020 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00" >> "$DRAM_FILE"
echo "80000ff0 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00" >> "$DRAM_FILE"

# Initialize stack at top of test DRAM (0x80001000 - 8 = 0x80000ff8)
echo "00000001|0|INIT|80000ff8|0000000000000000|80001000|80000ff8" > "$STACK_FILE"

# Initialize ledger
echo "# timestamp|hart|pc|op|addr|bits|value|result" > "$LEDGER_FILE"

echo "=== Test 1: dram_load (zero memory) ==="
./dram_load.sh "$DRAM_FILE" 0x80000000 64
./dram_load.sh "$DRAM_FILE" 0x80000008 32
./dram_load.sh "$DRAM_FILE" 0x8000000c 16

echo ""
echo "=== Test 2: dram_store ==="
./dram_store.sh "$DRAM_FILE" 0x80000000 64 0x123456789abcdef0
./dram_load.sh "$DRAM_FILE" 0x80000000 64

echo ""
echo "=== Test 3: dram_store 32-bit ==="
./dram_store.sh "$DRAM_FILE" 0x80000008 32 0xdeadbeef
./dram_load.sh "$DRAM_FILE" 0x80000008 32

echo ""
echo "=== Test 4: ledger_append ==="
./ledger_append.sh "$LEDGER_FILE" 0 0x80000000 LOAD 0x80000000 64 0x123456789abcdef0 OK
./ledger_append.sh "$LEDGER_FILE" 0 0x80000004 STORE 0x80000008 32 0xdeadbeef OK
cat "$LEDGER_FILE"

echo ""
echo "=== Test 5: stack_push ==="
./stack_push.sh "$STACK_FILE" "$DRAM_FILE" 0 0x1122334455667788
./stack_push.sh "$STACK_FILE" "$DRAM_FILE" 0 0x99aabbccddeeff00
cat "$STACK_FILE"

echo ""
echo "=== Test 6: stack_pop ==="
./stack_pop.sh "$STACK_FILE" "$DRAM_FILE" 0
./stack_pop.sh "$STACK_FILE" "$DRAM_FILE" 0
cat "$STACK_FILE"

echo ""
echo "=== Test 7: Verify DRAM contents after stack ops ==="
./dram_load.sh "$DRAM_FILE" 0x80000fe8 64  # Second push at 80000fe8
./dram_load.sh "$DRAM_FILE" 0x80000ff0 64  # First push at 80000ff0

echo ""
echo "=== All tests passed! ==="