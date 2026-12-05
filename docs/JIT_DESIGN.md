# RVLV_EMUL JIT Design Doc

**Project:** rvemu RISC-V emulator  
**Target:** JIT compiler accelerator for interpreted CPU loop  
**Inspiration:** TPMOS (PIECE→MODULE→OS), Wraith (manager-owns-canonical-state)  
**Location:** `docs/JIT_DESIGN.md`  
**Status:** Proposal

---

## 1. Problem

rvemu's interpreted CPU loop (`cpu_step` → `cpu_fetch` → `cpu_execute`) runs at ~1.8–2.3 MIPS. Linux boot stalls in early kernel initialization (~1B+ instructions to reach userspace = ~8–15 minutes). Modular loop accelerators (tight-loop time fast-forward, counted-loop skip) help but cannot overcome per-instruction interpreter overhead for straight-line code.

A JIT compiler translating RISC-V basic blocks to host x86_64 machine code is the next performance order-of-magnitude.

---

## 2. Architecture: PIECE → MODULE → OS (adapted from TPMOS)

### 2.1 PIECE — JIT Code Cache Entry (atomic unit)

Each compiled basic block is a **JIT Piece**. It owns its state exclusively:

```
jit_piece_t {
    uint64_t rv_pc;           // guest PC (key)
    uint64_t rv_size;         // guest block size (bytes)
    uint64_t host_addr;       // host code address
    uint64_t host_size;       // host code size (bytes)
    uint64_t exec_count;      // times executed
    uint64_t last_ts;         // last execution timestamp
    uint8_t  valid;           // cache validity flag
    uint8_t  hot;             // hot-block flag (>threshold executions)
    jit_exit_reason_t exit_reason; // why block ended (branch, syscall, trap)
    uint64_t exit_target;     // target PC on exit (for direct branches)
    jit_piece_t *next;        // hash chain
};
```

**PIECE principles applied:**
- **Data sovereignty:** Each piece owns its compiled code and metadata. No piece touches another's code.
- **RT Parity:** Flushing cache + re-executing yields identical guest behavior.
- **Slice-safe:** Flushing one piece doesn't invalidate others.

### 2.2 MODULE — JIT Compiler Module (the brain)

The JIT Module orchestrates pieces, translates guest basic blocks to host code, and manages execution:

```
jit_module_t {
    jit_piece_t *cache;         // hash table of compiled pieces
    uint64_t cache_size;        // max pieces
    uint64_t cache_count;       // live pieces
    uint64_t total_translated;  // cumulative blocks compiled
    uint64_t total_executed;    // cumulative host instructions run
    uint64_t hot_threshold;     // exec_count to mark hot
    jit_allocator_t code_pool;  // executable memory pool (mmap RWX)
    jit_ir_t ir;                // intermediate representation builder
};
```

**Module responsibilities:**
- **Translation:** Guest basic block → IR → host x86_64 machine code.
- **Cache management:** Lookup, insert, evict (LRU), flush.
- **Execution dispatch:** Enter compiled code, handle exit, resume at next block.
- **Patching:** Direct-threaded branch chaining between pieces.

The Module does **not** touch guest memory directly — it delegates loads/stores to the existing MMU (`cpu_load`/`cpu_store`), preserving rvemu's memory model.

### 2.3 OS — JIT Runtime / Execution Theater (adapted from Wraith)

The JIT Runtime owns canonical execution state, analogous to Wraith's manager owning desktop/window state:

```
jit_runtime_t {
    jit_module_t *module;
    CPU *cpu;                   // host rvemu CPU (guest state lives here)
    uint64_t entry_pc;          // guest entry point
    uint64_t tick;              // simulated time
    int enabled;                // JIT on/off toggle
    int trace;                  // JIT trace flag
    jit_stats_t stats;          // hits, misses, flushes, translations
};
```

**JIT Runtime principles (from Wraith):**
- **Manager owns canonical truth:** The runtime owns whether a guest PC is currently JIT-compiled or interpreted. No split-brain between interpreter and JIT.
- **Parser owns input semantics:** `cpu_fetch` remains the single source of guest instruction bytes. JIT never re-reads guest memory independently.
- **Composer renders canonical truth:** JIT executes compiled code and writes results back to guest registers/memory via rvemu's existing accessors.

**Execution mode switching:**
```
INTERPRETED → JIT (block hot enough)
JIT → INTERPRETED (exit_reason = syscall/trap/unmapped/flush)
```

---

## 3. Execution Flow

```
cpu_step()
  │
  ├─ JIT disabled? → cpu_execute (interpreted, existing path)
  │
  ├─ JIT enabled:
  │   ├─ jit_lookup(runtime, cpu->pc) → piece?
  │   │   ├─ YES → jit_enter(piece)  [run host code]
  │   │   │       ├─ exit_reason = NORMAL → chain to next piece
  │   │   │       ├─ exit_reason = BRANCH → jit_lookup(target)
  │   │   │       ├─ exit_reason = SYSCALL → syscall_handle()
  │   │   │       ├─ exit_reason = TRAP → take_trap()
  │   │   │       └─ exit_reason = FLUSH → jit_flush(piece), interpret
  │   │   └─ NO  → jit_translate(runtime, cpu->pc) → new piece
  │   │           → jit_enter(new_piece)
  │   │
  │   └─ jit_update_stats()
  │
  └─ cpu->regs[0] = 0   // x0 hardwired zero
```

### 3.1 Translation Pipeline

```
guest basic block (rvemu fetch)
        │
        ▼
   jit_ir_build()       ← decode RISC-V ops into IR (3-address code)
        │
        ▼
   jit_ir_optimize()    ← dead-store elimination, reg-pressure hints
        │
        ▼
   jit_codegen_x86_64() ← emit host machine code into code pool
        │
        ▼
   jit_piece_register() ← insert into cache hash table
        │
        ▼
   jit_enter()          → execute host code
```

IR is register-unbounded (virtual registers mapped to host registers via linear scan or simple mapping to RISC-V's 32 guest registers).

### 3.2 Exit Reasons

| Reason | Meaning | Action |
|--------|---------|--------|
| NORMAL | Block fell through | Chain to successor piece |
| BRANCH | Direct/indirect branch | Jump to target piece (or lookup) |
| SYSCALL | ecall encountered | Return to interpreter, run syscall |
| TRAP | Memory fault / illegal inst | Return to interpreter, take trap |
| FLUSH | Piece invalidated | Fall back to interpreter |
| STOP | HALT / EXIT | Halt CPU |

---

## 4. Integration with rvemu

### 4.1 Files

```
src/jit.h          — JIT public API + structures
src/jit.c          — JIT module, runtime, cache
src/jit_ir.h       — IR definitions
src/jit_ir.c       — IR builder + optimizer
src/jit_codegen.c  — x86_64 code emission
src/jit_x86_64.h   — host register mapping, emitter helpers
```

### 4.2 CPU struct changes (minimal)

```c
typedef struct CPU {
    ... existing fields ...
    jit_runtime_t *jit;   // NULL when JIT disabled
} CPU;
```

### 4.3 cpu_step integration point

Add JIT dispatch at the top of `cpu_step`, before the interpreter path:

```c
if (cpu->jit && cpu->jit->enabled && !cpu->wfi) {
    jit_step(cpu);
    return;
}
/* existing interpreter path */
```

### 4.4 Guest memory access from JIT code

Compiled host code calls rvemu's existing `cpu_load`/`cpu_store` (or fast variants `dram_load_fast`/`dram_store_fast` when address is provably in DRAM) for guest memory ops. This keeps one memory model and avoids split-brain.

---

## 5. In-Memory Code Cache (adapted from Wraith's state model)

Wraith's manager owns canonical session state in files (`state.txt`, `nav_state.txt`, `windows_state.pdl`). For the JIT, the equivalent is an **in-memory code cache** owned by `jit_module_t`:

- **Canonical owner:** `jit_module_t.cache` is the single source of truth for compiled blocks.
- **Persistence:** Cache can be serialized to disk (like TPMOS piece state) for warm restarts — optional Phase 2.
- **Eviction:** LRU eviction when `cache_count > cache_size`. Evicted pieces have their host memory reclaimed via `munmap`/`mprotect`.
- **Hot blocks:** Pieces exceeding `hot_threshold` executions are pinned from eviction.

No separate "in-memory DB" dependency is needed — the cache IS the DB, managed by the JIT Module. If wraith-alpha's wraith-refactor-backup contains a reusable in-memory key/value store, it could be swapped in as the cache backend, but the rvemu hash-table cache is simpler and sufficient.

---

## 6. Phased Rollout

### Phase 1: Interpreter-to-JIT trampoline (minimal)
- `jit.h`, `jit.c`: cache lookup/insert, basic enter/exit
- `jit_codegen.c`: compile only `addi`, `add`, `sub`, `li`, `jal`, `beq`, `bnez` to x86_64
- Unsupported instructions → fall back to interpreter
- Goal: 2–3× speedup on counted-loop benchmarks

### Phase 2: Full RV64I + memory ops
- Load/store via `cpu_load`/`cpu_store` (slow path initially, `dram_load_fast` when provably safe)
- System calls and traps → exit to interpreter
- Goal: 5–10× speedup on Linux boot

### Phase 3: Optimizations
- Register allocation (linear scan)
- Branch chaining (direct piece-to-piece jumps)
- Inline cache for memory accesses
- Code pool compaction / defrag
- Goal: 10–20× speedup

### Phase 4: Persistence (optional)
- Serialize cache to disk (TPMOS piece state pattern)
- Warm restart: skip re-translation of cached blocks

---

## 7. Correctness Rules

1. **Single fetch source:** `cpu_fetch` remains the only reader of guest instruction bytes. JIT never re-reads guest code memory.
2. **x0 hardwired:** JIT-generated code never writes to x0 (host register reserved).
3. **Exit on any side effect:** SYSCALL, TRAP, FPU, CSR writes that affect interpreter state → exit to interpreter immediately.
4. **Atomic cache mutation:** Insert/evict under a lock (or single-threaded during execution).
5. **RT parity:** `jit_flush_all()` + re-execution must match interpreter-only execution.

---

## 8. Non-Goals

- No LLVM / libjit dependency (hand-written x86_64 emitter only).
- No AOT compilation (everything JIT at runtime).
- No multi-threaded JIT (rvemu is single-threaded).
- No wraith-alpha 7z extraction required — the in-memory cache is self-contained.

---

## 9. Open Questions

- Code pool exhaustion strategy: stop-and-flush vs. incremental evict?
- How to handle self-modifying guest code (cache invalidation on store to executable pages)?
- Interactions with existing loop accelerators (do they still make sense with JIT?)

---

**References:** TPMOS README.md, TPMOS CODEBASE_MAP.txt, Wraith handoff-jun-5.txt (local Downloads).
