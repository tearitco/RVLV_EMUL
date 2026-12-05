#ifndef JIT_H
#define JIT_H

#include <stdint.h>
#include <stdbool.h>
#include "trap.h"

struct CPU;  /* forward declaration */
typedef struct CPU CPU;

/* Maximum number of compiled pieces in the code cache */
#define JIT_CACHE_SIZE 4096
#define JIT_CODE_POOL_SIZE (16ull * 1024 * 1024)  /* 16 MB executable pool */
#define JIT_HOT_THRESHOLD 8

/* Exit reasons from compiled code back to interpreter */
typedef enum {
    JIT_EXIT_NORMAL   = 0,  /* fell through end of block */
    JIT_EXIT_BRANCH   = 1,  /* direct/indirect branch taken */
    JIT_EXIT_SYSCALL  = 2,  /* ecall encountered */
    JIT_EXIT_TRAP     = 3,  /* memory fault / illegal instruction */
    JIT_EXIT_FLUSH    = 4,  /* piece invalidated (self-modifying code) */
    JIT_EXIT_STOP     = 5,  /* halt / exit */
} jit_exit_reason_t;

/* A compiled basic block (a "piece" in TPMOS terminology) */
typedef struct jit_piece {
    uint64_t rv_pc;           /* guest PC (block entry, hash key) */
    uint64_t rv_size;         /* guest block size in bytes */
    uint64_t host_addr;       /* host code address */
    uint64_t host_size;       /* host code size in bytes */
    uint64_t exec_count;      /* times this piece has executed */
    uint64_t last_ts;         /* last execution timestamp */
    uint8_t  valid;           /* cache validity flag */
    uint8_t  hot;             /* hot-block flag */
    uint8_t  exit_reason;     /* last exit reason */
    uint64_t exit_target;     /* target PC on exit (for branches) */
    struct jit_piece *next;   /* hash chain */
} jit_piece_t;

/* JIT compilation module (owns the code cache) */
typedef struct jit_module {
    jit_piece_t *cache[JIT_CACHE_SIZE];
    uint64_t cache_count;
    uint64_t total_translated;
    uint64_t total_executed;
    uint64_t hot_threshold;
    uint64_t exit_stub_addr;   /* address of exit stub in code pool */
    void *code_pool;            /* mmap'd executable memory */
    uint64_t code_pool_used;
    uint64_t code_pool_size;
} jit_module_t;

/* JIT runtime (owns canonical execution mode state, Wraith-style) */
typedef struct jit_runtime {
    jit_module_t *module;
    CPU *cpu;
    uint64_t entry_pc;
    uint64_t tick;
    int enabled;
    int trace;
    uint64_t hits;
    uint64_t misses;
    uint64_t flushes;
    uint64_t translations;
    /* Exit info from compiled code (set by exit stub, read by jit_step) */
    uint64_t exit_reason;
    uint64_t exit_target;
} jit_runtime_t;

/* Public API */
jit_runtime_t *jit_runtime_create(CPU *cpu);
void jit_runtime_destroy(jit_runtime_t *rt);
void jit_runtime_enable(jit_runtime_t *rt);
void jit_runtime_disable(jit_runtime_t *rt);
void jit_flush_all(jit_runtime_t *rt);
void jit_flush_pc(jit_runtime_t *rt, uint64_t rv_pc);

/* Called from cpu_step: dispatch to JIT or interpreter */
int jit_step(CPU *cpu);

/* Called on any store to guest memory that may invalidate code */
void jit_invalidate_range(jit_runtime_t *rt, uint64_t addr, uint64_t len);

/* Statistics */
void jit_print_stats(jit_runtime_t *rt);

#endif /* JIT_H */
