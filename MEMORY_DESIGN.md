# File-Backed Memory System Design
## RISC-V Emulator (rvemu) - External Memory Architecture

Based on wraith-alpha / TPMOS principles: **"If it's not in a file, it's a lie"**

---

## 1. Core Principles

| Principle | Application |
|-----------|-------------|
| **File-backed truth** | All memory state persists in external .txt files |
| **Module/exe only** | Each memory operation is a discrete executable |
| **Read-only ledger** | Stack/memory writes append to immutable log |
| **Debug-first** | Every byte auditable via `cat`/`grep`/`xxd` |
| **No hidden state** | If it's not in a file, it doesn't exist |

---

## 2. Architecture Overview

```
┌─────────────────────────────────────────────────────────────────┐
│                         rvemu (CPU)                              │
│  ┌──────────┐  ┌──────────┐  ┌──────────┐  ┌──────────┐        │
│  │  LOAD    │  │  STORE   │  │  FETCH   │  │  SYSCALL │        │
│  └────┬─────┘  └────┬─────┘  └────┬─────┘  └────┬─────┘        │
│       │             │             │             │               │
│       ▼             ▼             ▼             ▼               │
│  ┌─────────────────────────────────────────────────────────┐    │
│  │              MEMORY INTERFACE (bus.c)                    │    │
│  └─────────────────────────────────────────────────────────┘    │
│       │             │             │             │               │
└───────┼─────────────┼─────────────┼─────────────┼───────────────┘
        │             │             │             │
        ▼             ▼             ▼             ▼
┌─────────────┐ ┌─────────────┐ ┌─────────────┐ ┌─────────────┐
│  dram.txt   │ │  stack.txt  │ │  ledger.txt │ │  regs.txt   │
│  (binary    │ │  (rw ledger)│ │  (ro log)   │ │  (snapshots)│
│   memory)   │ │             │ │             │ │             │
└─────────────┘ └─────────────┘ └─────────────┘ └─────────────┘
```

---

## 3. File Formats

### 3.1 dram.txt - Main Memory (Binary)
```
# Format: address (hex) + space + bytes (hex pairs)
# One line per 16-byte chunk
# Example:
80000000 7f 45 4c 46 02 01 01 00 00 00 00 00 00 00 00 00
80000010 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
...
```

**Properties:**
- Sorted by address ascending
- Sparse representation (only written pages)
- 16 bytes per line for alignment
- Comments allowed with `#`

### 3.2 stack.txt - Stack Ledger (Read-Write Ledger)
```
# Stack operations log - append only
# Format: timestamp|hart|operation|addr|value|sp_before|sp_after
# Operations: PUSH, POP, LOAD, STORE
00000001|0|PUSH|7ffffff0|0000000000000000|7ffffff8|7ffffff0
00000002|0|PUSH|7fffffe8|0000000080000000|7ffffff0|7fffffe8
00000003|0|STORE|7fffffe8|00000000800010d8|7fffffe8|7fffffe8
...
```

**Properties:**
- Append-only (immutable history)
- Every stack mutation logged
- Replayable for debugging
- Timestamp = instruction counter

### 3.3 ledger.txt - Global Memory Ledger (Read-Only Log)
```
# Complete memory access log - append only
# Format: timestamp|hart|pc|op|addr|bits|value|result
# Operations: LOAD, STORE, FETCH
00000001|0|80000000|FETCH|80000000|32|7f454c46|OK
00000002|0|80000004|FETCH|80000004|32|00000201|OK
00000003|0|80000008|FETCH|80000008|32|00000000|OK
00000004|0|8000000c|FETCH|8000000c|32|00000000|OK
00000005|0|80000010|FETCH|80000010|32|00000000|OK
...
```

**Properties:**
- Complete audit trail
- Read-only after write
- Queryable with standard tools
- `grep "0x8000110c" ledger.txt` = all accesses to calibration loop

### 3.4 regs.txt - Register Snapshots
```
# Register state at key points
# Format: timestamp|hart|pc|ra|sp|gp|tp|t0|t1|t2|s0|s1|a0|a1|a2|a3|a4|a5|a6|a7|s2|s3|s4|s5|s6|s7|s8|s9|s10|s11|t3|t4|t5|t6
00000001|0|80000000|00000000|7fffffe8|00000000|00000000|00000000|00000000|00000000|00000000|00000000|00000000|00000000|00000000|00000000|00000000|00000000|00000000|00000000|00000000|00000000|00000000|00000000|00000000|00000000|00000000|00000000|00000000|00000000|00000000|00000000|00000000|00000000
...
```

---

## 4. Module/Executable Design

### 4.1 Memory Access Executables

Each memory operation is a standalone executable:

```bash
# dram_load - Load from main memory
# Usage: dram_load dram.txt <addr> <bits>
# Output: <value> (hex) or ERROR

# dram_store - Store to main memory
# Usage: dram_store dram.txt <addr> <bits> <value>
# Output: OK or ERROR

# stack_push - Push to stack
# Usage: stack_push stack.txt <hart> <value>
# Output: <new_sp> (hex) or ERROR

# stack_pop - Pop from stack
# Usage: stack_pop stack.txt <hart>
# Output: <value> (hex) or ERROR

# ledger_append - Append to memory ledger
# Usage: ledger_append ledger.txt <hart> <pc> <op> <addr> <bits> <value> <result>
# Output: OK

# regs_snapshot - Write register snapshot
# Usage: regs_snapshot regs.txt <hart> <pc> <regs...>
# Output: OK
```

### 4.2 Bus Interface (bus.c) Integration

```c
// bus.c calls external executables instead of in-memory operations
Trap bus_load(BUS *bus, uint64_t addr, uint64_t bits, uint64_t *out) {
    char cmd[256];
    snprintf(cmd, sizeof(cmd), "dram_load %s 0x%lx %lu", bus->dram_file, addr, bits);
    FILE *fp = popen(cmd, "r");
    if (!fp) return trap_ex(EX_LOAD_ACCESS, addr);
    char buf[64];
    if (!fgets(buf, sizeof(buf), fp)) { pclose(fp); return trap_ex(EX_LOAD_ACCESS, addr); }
    pclose(fp);
    *out = strtoull(buf, NULL, 16);
    return trap_none();
}

Trap bus_store(BUS *bus, uint64_t addr, uint64_t bits, uint64_t value) {
    char cmd[256];
    snprintf(cmd, sizeof(cmd), "dram_store %s 0x%lx %lu 0x%lx", bus->dram_file, addr, bits, value);
    int ret = system(cmd);
    if (ret != 0) return trap_ex(EX_STORE_ACCESS, addr);
    // Also log to ledger
    ledger_append(bus->ledger_file, cpu->hart, cpu->pc, "STORE", addr, bits, value, "OK");
    return trap_none();
}
```

---

## 5. Stack Implementation (External)

### 5.1 Stack Pointer Management
- SP initialized at top of DRAM (e.g., `0x80000000 + dram_size - 16`)
- Stack grows DOWN (decreasing addresses)
- Each push/pop updates `stack.txt` ledger

### 5.2 Stack Operations
```bash
# stack_push dram.txt stack.txt 0 0x00000000800010d8
# Reads current SP from stack.txt last line
# Writes value to dram.txt at new SP
# Appends to stack.txt: timestamp|hart|PUSH|addr|value|sp_before|sp_after
# Returns new SP

# stack_pop stack.txt 0
# Reads current SP from stack.txt last line
# Reads value from dram.txt at SP
# Appends to stack.txt: timestamp|hart|POP|addr|value|sp_before|sp_after
# Returns value
```

---

## 6. Initialization

### 6.1 dram.txt Creation
```bash
# Convert ELF kernel to dram.txt
elf2dram kernel/Image > dram.txt
# Or during emulator init:
# 1. Load ELF segments
# 2. Write to dram.txt in format
# 3. Zero-fill BSS sections
```

### 6.2 Stack Initialization
```bash
# Initialize stack at top of DRAM
echo "00000000|0|INIT|7fffffe8|0000000000000000|80000000|7fffffe8" > stack.txt
```

### 6.3 Ledger Initialization
```bash
# Clear ledger
> ledger.txt
# Write header
echo "# timestamp|hart|pc|op|addr|bits|value|result" > ledger.txt
```

---

## 7. Debugging Commands

```bash
# View all memory accesses to calibration loop
grep "110c" ledger.txt

# View stack trace
cat stack.txt

# View current memory at address
grep "^8000110c" dram.txt

# Replay stack to current state
# (scriptable: replay stack.txt operations)

# Dump register state at instruction N
grep "^00001234|" regs.txt

# Find all STOREs to address
grep "|STORE|8000110c|" ledger.txt

# Find all LOADs from address
grep "|LOAD|8000110c|" ledger.txt
```

---

## 8. Performance Considerations

| Concern | Mitigation |
|---------|------------|
| File I/O overhead | Batch writes; mmap dram.txt; use tmpfs |
| Ledger size | Rotate ledger.txt periodically; keep last N entries |
| Stack lookup | Keep SP in memory; only append to stack.txt |
| Concurrent access | Single-threaded emulator = no locking needed |

---

## 9. Migration Path

### Phase 1: External dram.txt + ledger.txt
- Replace dram.c with file-backed dram_load/dram_store
- Add ledger_append for all memory ops
- Keep stack in memory, log to stack.txt

### Phase 2: External Stack
- Move stack pointer to stack.txt
- Implement stack_push/stack_pop executables
- Full ledger coverage

### Phase 3: Register Snapshots
- Add regs_snapshot at each exception/transition
- Enable full state replay

### Phase 4: Binary Format Optimization
- dram.txt → dram.bin (mmap)
- ledger.txt → ledger.idx (indexed)
- Stack → binary with text index

---

## 10. TPMOS Compliance Checklist

- [ ] All state in files (dram.txt, stack.txt, ledger.txt, regs.txt)
- [ ] No hidden in-memory state
- [ ] Operations via discrete executables
- [ ] Ledger is append-only, immutable
- [ ] Stack is replayable from ledger
- [ ] `grep`/`awk`/standard tools work for debugging
- [ ] "If it's not in a file, it's a lie" - enforced

---

## 11. Example: Calibration Loop Debugging

```bash
# The calibration loop at 0xffffffff8000110c
# Find all instructions executed there:
grep "|FETCH|ffffffff8000110c|" ledger.txt

# See the exact loop:
# FETCH 110c: auipc a4, 0x1a87
# FETCH 1104: addi a4, a4, -856
# FETCH 1108: bge a3, a4, 1116
# FETCH 110c: sd zero, 0(a3)
# FETCH 1110: addi a3, a3, 8
# FETCH 1112: blt a3, a4, 110c

# Count iterations:
grep "|FETCH|ffffffff8000110c|" ledger.txt | wc -l

# See stack usage during calibration:
grep "|110c|" stack.txt

# Find when loop exits:
grep -A5 "|FETCH|ffffffff80001116|" ledger.txt | head -20
```

---

*This design ensures: "If it's not in a file, it's a lie."*
*Every byte, every instruction, every register - auditable, replayable, true.*