#include "jit.h"
#include "jit_x86_64.h"
#include "cpu.h"
#include "opcodes.h"
#include "dram.h"
#include "memmap.h"
#include <sys/mman.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>

#define REG_CPU_PTR X_RDI   /* RDI = pointer to CPU */
#define REG_TMP1    X_RAX   /* RAX = scratch */
#define REG_TMP2    X_RCX   /* RCX = scratch */

static size_t g_regs_offset;   /* offsetof(CPU, regs) */
static size_t g_pc_offset;     /* offsetof(CPU, pc) */
static size_t g_dram_size_offset; /* offsetof(CPU, bus.dram.size) */

/* ---------- hash table ---------- */

static uint64_t jit_hash_pc(uint64_t pc)
{
    return pc % JIT_CACHE_SIZE;
}

static jit_piece_t *jit_lookup_locked(jit_module_t *m, uint64_t pc)
{
    uint64_t h = jit_hash_pc(pc);
    jit_piece_t *p = m->cache[h];
    while (p) {
        if (p->valid && p->rv_pc == pc)
            return p;
        p = p->next;
    }
    return NULL;
}

static void jit_insert_locked(jit_module_t *m, jit_piece_t *p)
{
    uint64_t h = jit_hash_pc(p->rv_pc);
    p->next = m->cache[h];
    m->cache[h] = p;
    m->cache_count++;
}

/* ---------- piece allocation ---------- */

static jit_piece_t *jit_piece_alloc(uint64_t rv_pc,
                                    uint64_t rv_size,
                                    uint64_t host_addr, uint64_t host_size)
{
    jit_piece_t *p = calloc(1, sizeof(*p));
    if (!p)
        return NULL;
    p->rv_pc = rv_pc;
    p->rv_size = rv_size;
    p->host_addr = host_addr;
    p->host_size = host_size;
    p->valid = 1;
    p->exec_count = 0;
    p->hot = 0;
    return p;
}

/* ---------- exit stub ---------- */

/* Exit stub:
 *   mov rax, [rdi + CPU.jit]          ; rax = jit_runtime_t *
 *   mov [rax + exit_reason_off], r10d ; store exit reason
 *   mov [rax + exit_target_off], r11  ; store exit target
 *   ret
 */
static uint64_t jit_emit_exit_stub(jit_module_t *m, size_t reason_off,
                                    size_t target_off)
{
    uint64_t start = jit_here(m);

    /* mov rax, [rdi + CPU.jit] */
    jit_emit_byte(m, 0x48);
    jit_emit_byte(m, 0x8B);
    jit_emit_byte(m, 0x87);  /* mod=10, reg=000(rax), r/m=111(rdi) */
    jit_emit_u32(m, 0);  /* placeholder: CPU.jit offset */

    /* mov [rax + reason_off], r10d */
    jit_emit_byte(m, 0x44);  /* REX.W=0, REX.R=1 */
    jit_emit_byte(m, 0x89);
    jit_emit_byte(m, 0x90);  /* mod=10, reg=010(r10d), r/m=000(rax) */
    jit_emit_u32(m, (uint32_t)reason_off);

    /* mov [rax + target_off], r11d */
    jit_emit_byte(m, 0x44);  /* REX.W=0, REX.R=1 */
    jit_emit_byte(m, 0x89);
    jit_emit_byte(m, 0x98);  /* mod=10, reg=011(r11d), r/m=000(rax) */
    jit_emit_u32(m, (uint32_t)target_off);

    /* ret */
    jit_emit_byte(m, 0xC3);

    /* patch CPU.jit displacement */
    {
        uint8_t *code = (uint8_t *)m->code_pool + start + 3;
        int32_t disp = (int32_t)offsetof(CPU, jit);
        *(int32_t *)code = disp;
    }

    return start;
}

/* ---------- register access helpers ---------- */

/* hreg = cpu->regs[greg]  (hreg is RAX or RCX, both < 8) */
static void jit_emit_load_greg(jit_module_t *m, int greg, int hreg)
{
    jit_emit_mov_reg_disp32(m, hreg, REG_CPU_PTR,
                            (int32_t)(g_regs_offset + (uint64_t)greg * 8));
}

/* cpu->regs[greg] = hreg */
static void jit_emit_store_greg(jit_module_t *m, int hreg, int greg)
{
    jit_emit_mov_disp32_reg(m, REG_CPU_PTR,
                            (int32_t)(g_regs_offset + (uint64_t)greg * 8), hreg);
}

static void jit_emit_inc_pc(jit_module_t *m)
{
    /* add qword [rdi + g_pc_offset], 4 */
    jit_emit_byte(m, jit_rex(0, REG_CPU_PTR));
    jit_emit_byte(m, 0x83);
    jit_emit_byte(m, 0x87);  /* mod=10, reg=000, r/m=111 ([rdi + disp32]) */
    jit_emit_u32(m, (uint32_t)g_pc_offset);
    jit_emit_byte(m, 4);
}

/* ---------- instruction emitters ---------- */

/* addi rd, rs1, imm: regs[rd] = regs[rs1] + imm */
static void jit_emit_addi(jit_module_t *m, int rd, int rs1, int64_t imm)
{
    /* rax = regs[rs1] */
    jit_emit_load_greg(m, rs1, REG_TMP1);
    /* rax += imm32 (sign-extended from 12-bit) */
    int32_t imm32 = (int32_t)imm;
    if (imm32 >= -128 && imm32 <= 127) {
        jit_emit_byte(m, jit_rex(0, REG_TMP1));
        jit_emit_byte(m, 0x83);
        jit_emit_byte(m, 0xC0 | (REG_TMP1 & 7));
        jit_emit_byte(m, (uint8_t)imm32);
    } else {
        jit_emit_movabs_reg_imm(m, REG_TMP2, imm32);
        jit_emit_add_reg_reg(m, REG_TMP1, REG_TMP2);
    }
    /* regs[rd] = rax */
    jit_emit_store_greg(m, REG_TMP1, rd);
    jit_emit_inc_pc(m);
}

/* add rd, rs1, rs2: regs[rd] = regs[rs1] + regs[rs2] */
static void jit_emit_add(jit_module_t *m, int rd, int rs1, int rs2)
{
    /* rax = regs[rs1] */
    jit_emit_load_greg(m, rs1, REG_TMP1);
    /* rcx = regs[rs2] */
    jit_emit_load_greg(m, rs2, REG_TMP2);
    /* rax += rcx */
    jit_emit_add_reg_reg(m, REG_TMP1, REG_TMP2);
    /* regs[rd] = rax */
    jit_emit_store_greg(m, REG_TMP1, rd);
    jit_emit_inc_pc(m);
}

/* sub rd, rs1, rs2: regs[rd] = regs[rs1] - regs[rs2] */
static void jit_emit_sub(jit_module_t *m, int rd, int rs1, int rs2)
{
    /* rax = regs[rs1] */
    jit_emit_load_greg(m, rs1, REG_TMP1);
    /* rcx = regs[rs2] */
    jit_emit_load_greg(m, rs2, REG_TMP2);
    /* rax -= rcx */
    jit_emit_sub_reg_reg(m, REG_TMP1, REG_TMP2);
    /* regs[rd] = rax */
    jit_emit_store_greg(m, REG_TMP1, rd);
    jit_emit_inc_pc(m);
}

/* sll rd, rs1, rs2: regs[rd] = regs[rs1] << (regs[rs2] & 0x3f) */
static void jit_emit_sll(jit_module_t *m, int rd, int rs1, int rs2)
{
    jit_emit_load_greg(m, rs1, REG_TMP1);
    jit_emit_load_greg(m, rs2, REG_TMP2);
    /* rcx &= 0x3f (shift count masked to 6 bits) */
    jit_emit_and_reg_imm8(m, REG_TMP2, 0x3F);
    /* shl rax, cl */
    jit_emit_byte(m, jit_rex(REG_TMP1, REG_TMP2));
    jit_emit_byte(m, 0xD3);
    jit_emit_byte(m, 0xE0 | (REG_TMP1 & 7));
    jit_emit_store_greg(m, REG_TMP1, rd);
    jit_emit_inc_pc(m);
}

/* slt rd, rs1, rs2: regs[rd] = (int64_t)regs[rs1] < (int64_t)regs[rs2] */
static void jit_emit_slt(jit_module_t *m, int rd, int rs1, int rs2)
{
    jit_emit_load_greg(m, rs1, REG_TMP1);
    jit_emit_load_greg(m, rs2, REG_TMP2);
    /* cmp rax, rcx (signed) */
    jit_emit_cmp_reg_reg(m, REG_TMP1, REG_TMP2);
    /* setl al */
    jit_emit_byte(m, 0x48);
    jit_emit_byte(m, 0x0F);
    jit_emit_byte(m, 0x9C);
    jit_emit_byte(m, 0xC0 | (REG_TMP1 & 7));
    /* movzx rax, al */
    jit_emit_byte(m, 0x48);
    jit_emit_byte(m, 0x0F);
    jit_emit_byte(m, 0xB6);
    jit_emit_byte(m, 0xC0 | (REG_TMP1 & 7));
    jit_emit_store_greg(m, REG_TMP1, rd);
    jit_emit_inc_pc(m);
}

/* sltu rd, rs1, rs2: regs[rd] = (uint64_t)regs[rs1] < (uint64_t)regs[rs2] */
static void jit_emit_sltu(jit_module_t *m, int rd, int rs1, int rs2)
{
    jit_emit_load_greg(m, rs1, REG_TMP1);
    jit_emit_load_greg(m, rs2, REG_TMP2);
    /* cmp rax, rcx (unsigned) */
    jit_emit_cmp_reg_reg(m, REG_TMP1, REG_TMP2);
    /* setb al */
    jit_emit_byte(m, 0x48);
    jit_emit_byte(m, 0x0F);
    jit_emit_byte(m, 0x92);
    jit_emit_byte(m, 0xC0 | (REG_TMP1 & 7));
    /* movzx rax, al */
    jit_emit_byte(m, 0x48);
    jit_emit_byte(m, 0x0F);
    jit_emit_byte(m, 0xB6);
    jit_emit_byte(m, 0xC0 | (REG_TMP1 & 7));
    jit_emit_store_greg(m, REG_TMP1, rd);
    jit_emit_inc_pc(m);
}

/* xor rd, rs1, rs2: regs[rd] = regs[rs1] ^ regs[rs2] */
static void jit_emit_xor(jit_module_t *m, int rd, int rs1, int rs2)
{
    jit_emit_load_greg(m, rs1, REG_TMP1);
    jit_emit_load_greg(m, rs2, REG_TMP2);
    jit_emit_xor_reg_reg(m, REG_TMP1, REG_TMP2);
    jit_emit_store_greg(m, REG_TMP1, rd);
    jit_emit_inc_pc(m);
}

/* srl rd, rs1, rs2: regs[rd] = regs[rs1] >> (regs[rs2] & 0x3f) */
static void jit_emit_srl(jit_module_t *m, int rd, int rs1, int rs2)
{
    jit_emit_load_greg(m, rs1, REG_TMP1);
    jit_emit_load_greg(m, rs2, REG_TMP2);
    jit_emit_and_reg_imm8(m, REG_TMP2, 0x3F);
    /* shr rax, cl */
    jit_emit_byte(m, jit_rex(REG_TMP1, REG_TMP2));
    jit_emit_byte(m, 0xD3);
    jit_emit_byte(m, 0xE8 | (REG_TMP1 & 7));
    jit_emit_store_greg(m, REG_TMP1, rd);
    jit_emit_inc_pc(m);
}

/* or rd, rs1, rs2: regs[rd] = regs[rs1] | regs[rs2] */
static void jit_emit_or(jit_module_t *m, int rd, int rs1, int rs2)
{
    jit_emit_load_greg(m, rs1, REG_TMP1);
    jit_emit_load_greg(m, rs2, REG_TMP2);
    jit_emit_or_reg_reg(m, REG_TMP1, REG_TMP2);
    jit_emit_store_greg(m, REG_TMP1, rd);
    jit_emit_inc_pc(m);
}

/* and rd, rs1, rs2: regs[rd] = regs[rs1] & regs[rs2] */
static void jit_emit_and(jit_module_t *m, int rd, int rs1, int rs2)
{
    jit_emit_load_greg(m, rs1, REG_TMP1);
    jit_emit_load_greg(m, rs2, REG_TMP2);
    jit_emit_and_reg_reg(m, REG_TMP1, REG_TMP2);
    jit_emit_store_greg(m, REG_TMP1, rd);
    jit_emit_inc_pc(m);
}

/* sra rd, rs1, rs2: regs[rd] = (int64_t)regs[rs1] >> (regs[rs2] & 0x3f) */
static void jit_emit_sra(jit_module_t *m, int rd, int rs1, int rs2)
{
    jit_emit_load_greg(m, rs1, REG_TMP1);
    jit_emit_load_greg(m, rs2, REG_TMP2);
    jit_emit_and_reg_imm8(m, REG_TMP2, 0x3F);
    /* sar rax, cl */
    jit_emit_byte(m, jit_rex(REG_TMP1, REG_TMP2));
    jit_emit_byte(m, 0xD3);
    jit_emit_byte(m, 0xF8 | (REG_TMP1 & 7));
    jit_emit_store_greg(m, REG_TMP1, rd);
    jit_emit_inc_pc(m);
}

/* mov r32, imm32 with correct REX encoding for r8-r15 */
static void jit_emit_mov_reg_imm32(jit_module_t *m, int reg, uint32_t imm)
{
    uint8_t rex = 0x40 | ((reg >> 3) & 1);  /* W=0, B=bit3 */
    jit_emit_byte(m, rex);
    jit_emit_byte(m, 0xB8 | (reg & 7));
    jit_emit_u32(m, imm);
}

/* Generic branch emitter: takes condition code for taken path */
static void jit_emit_branch(jit_module_t *m, int rs1, int rs2, int64_t offset,
                            uint64_t next_pc, uint64_t exit_stub, uint8_t cc_taken)
{
    /* rax = regs[rs1] */
    jit_emit_load_greg(m, rs1, REG_TMP1);
    /* rcx = regs[rs2] */
    jit_emit_load_greg(m, rs2, REG_TMP2);
    /* rax -= rcx, set flags */
    jit_emit_sub_reg_reg(m, REG_TMP1, REG_TMP2);

    /* jcc taken -> jump to BRANCH exit setup */
    uint64_t jcc_pos = jit_here(m);
    jit_emit_byte(m, 0x0F);
    jit_emit_byte(m, 0x80 | cc_taken);  /* Jcc rel32 */
    jit_emit_u32(m, 0);  /* placeholder */

    /* ----- not-taken path ----- */
    /* pc += 4 */
    jit_emit_inc_pc(m);
    /* mov r10d, JIT_EXIT_NORMAL */
    jit_emit_mov_reg_imm32(m, X_R10, JIT_EXIT_NORMAL);
    /* mov r11d, next_pc */
    jit_emit_mov_reg_imm32(m, X_R11, (uint32_t)next_pc);
    /* jmp exit_stub */
    jit_emit_byte(m, 0xE9);
    uint64_t jmp_normal_pos = jit_here(m);
    jit_emit_u32(m, 0);  /* patch */

    /* ----- taken path (branch target) ----- */
    uint64_t branch_target_pos = jit_here(m);
    /* mov r10d, JIT_EXIT_BRANCH */
    jit_emit_mov_reg_imm32(m, X_R10, JIT_EXIT_BRANCH);
    /* mov r11d, next_pc + offset */
    jit_emit_mov_reg_imm32(m, X_R11, (uint32_t)(next_pc + offset));
    /* jmp exit_stub */
    jit_emit_byte(m, 0xE9);
    uint64_t jmp_branch_pos = jit_here(m);
    jit_emit_u32(m, 0);  /* patch */

    /* Patch jcc: jump to branch_target_pos */
    {
        uint8_t *code = (uint8_t *)m->code_pool + jcc_pos + 2;
        int32_t rel = (int32_t)((int64_t)branch_target_pos - (int64_t)(jcc_pos + 6));
        *(int32_t *)code = rel;
    }
    /* Patch jmp after NORMAL: jump to exit_stub */
    {
        uint8_t *code = (uint8_t *)m->code_pool + jmp_normal_pos + 1;
        int32_t rel = (int32_t)((int64_t)exit_stub - (int64_t)(jmp_normal_pos + 5));
        *(int32_t *)code = rel;
    }
    /* Patch jmp after BRANCH: jump to exit_stub */
    {
        uint8_t *code = (uint8_t *)m->code_pool + jmp_branch_pos + 1;
        int32_t rel = (int32_t)((int64_t)exit_stub - (int64_t)(jmp_branch_pos + 5));
        *(int32_t *)code = rel;
    }
}

/* beq rs1, rs2, offset */
static void jit_emit_beq(jit_module_t *m, int rs1, int rs2, int64_t offset,
                         uint64_t next_pc, uint64_t exit_stub)
{
    jit_emit_branch(m, rs1, rs2, offset, next_pc, exit_stub, 0x4);  /* je */
}

/* bne rs1, rs2, offset */
static void jit_emit_bne(jit_module_t *m, int rs1, int rs2, int64_t offset,
                         uint64_t next_pc, uint64_t exit_stub)
{
    jit_emit_branch(m, rs1, rs2, offset, next_pc, exit_stub, 0x5);  /* jne */
}

/* blt rs1, rs2, offset (signed) */
static void jit_emit_blt(jit_module_t *m, int rs1, int rs2, int64_t offset,
                         uint64_t next_pc, uint64_t exit_stub)
{
    jit_emit_branch(m, rs1, rs2, offset, next_pc, exit_stub, 0xC);  /* jl */
}

/* bge rs1, rs2, offset (signed) */
static void jit_emit_bge(jit_module_t *m, int rs1, int rs2, int64_t offset,
                         uint64_t next_pc, uint64_t exit_stub)
{
    jit_emit_branch(m, rs1, rs2, offset, next_pc, exit_stub, 0xD);  /* jge */
}

/* bltu rs1, rs2, offset (unsigned) */
static void jit_emit_bltu(jit_module_t *m, int rs1, int rs2, int64_t offset,
                          uint64_t next_pc, uint64_t exit_stub)
{
    jit_emit_branch(m, rs1, rs2, offset, next_pc, exit_stub, 0x2);  /* jb */
}

/* bgeu rs1, rs2, offset (unsigned) */
static void jit_emit_bgeu(jit_module_t *m, int rs1, int rs2, int64_t offset,
                          uint64_t next_pc, uint64_t exit_stub)
{
    jit_emit_branch(m, rs1, rs2, offset, next_pc, exit_stub, 0x3);  /* jae */
}

/* Emit a DRAM bounds check before a memory access.
 * rax holds the guest address. If out of range, exit with JIT_EXIT_TRAP
 * so the interpreter handles it via cpu_load/cpu_store (proper MMU/PMP). */
static void jit_emit_bounds_check(jit_module_t *m, uint32_t access_size,
                                   uint64_t cur_pc, uint64_t exit_stub)
{
    /* cmp rax, DRAM_BASE ; jb trap */
    jit_emit_movabs_reg_imm(m, X_RCX, DRAM_BASE);        /* rcx = DRAM_BASE */
    jit_emit_cmp_reg_reg(m, X_RCX, REG_TMP1);            /* cmp rax, rcx (rax - DRAM_BASE) */
    uint64_t jb_pos = jit_here(m);
    jit_emit_byte(m, 0x0F);
    jit_emit_byte(m, 0x82);                              /* jb rel32 (cc=0010) */
    jit_emit_u32(m, 0);                                  /* placeholder */

    /* mov rcx, [rdi + g_dram_size_offset] */
    jit_emit_mov_reg_disp32(m, X_RCX, REG_CPU_PTR,
                            (int32_t)g_dram_size_offset);/* rcx = dram_size */

    /* add rcx, DRAM_BASE */
    jit_emit_byte(m, jit_rex(0, X_RCX));
    jit_emit_byte(m, 0x81);
    jit_emit_byte(m, 0xC0 | (X_RCX & 7));
    jit_emit_u32(m, (uint32_t)DRAM_BASE);                /* rcx = DRAM_BASE + dram_size */

    /* sub rcx, access_size */
    jit_emit_byte(m, jit_rex(0, X_RCX));
    jit_emit_byte(m, 0x83);
    jit_emit_byte(m, 0xE8 | (X_RCX & 7));                /* sub rcx, imm8 */
    jit_emit_byte(m, (uint8_t)access_size);              /* rcx = DRAM_BASE + dram_size - size */

    /* cmp rax, rcx ; ja trap */
    jit_emit_cmp_reg_reg(m, X_RCX, REG_TMP1);            /* cmp rax, rcx (rax - limit) */
    uint64_t ja_pos = jit_here(m);
    jit_emit_byte(m, 0x0F);
    jit_emit_byte(m, 0x87);                              /* ja rel32 */
    jit_emit_u32(m, 0);                                  /* placeholder */

    /* fall through: address is in DRAM range */

    /* trap_label: */
    uint64_t trap_pos = jit_here(m);

    /* mov r10d, JIT_EXIT_TRAP */
    jit_emit_mov_reg_imm32(m, X_R10, JIT_EXIT_TRAP);
    /* mov r11d, cur_pc */
    jit_emit_mov_reg_imm32(m, X_R11, (uint32_t)cur_pc);
    /* jmp exit_stub */
    jit_emit_byte(m, 0xE9);
    jit_emit_u32(m, (uint32_t)((int64_t)exit_stub - (int64_t)(jit_here(m) + 4)));

    /* Patch jb: jump to trap_pos */
    {
        uint8_t *code = (uint8_t *)m->code_pool + jb_pos + 2;
        int32_t rel = (int32_t)((int64_t)trap_pos - (int64_t)(jb_pos + 6));
        *(int32_t *)code = rel;
    }
    /* Patch ja: jump to trap_pos */
    {
        uint8_t *code = (uint8_t *)m->code_pool + ja_pos + 2;
        int32_t rel = (int32_t)((int64_t)trap_pos - (int64_t)(ja_pos + 6));
        *(int32_t *)code = rel;
    }
}

/* Load from memory: funct3 = 0:lb, 1:lh, 2:lw, 4:lbu, 5:lhu */
static void jit_emit_load_mem(jit_module_t *m, int rd, int rs1, int64_t imm,
                               uint32_t funct3, uint64_t cur_pc,
                               uint64_t exit_stub)
{
    uint32_t access_size = 0;
    switch (funct3) {
    case 0x0: case 0x4: access_size = 1; break;  /* lb, lbu */
    case 0x1: case 0x5: access_size = 2; break;  /* lh, lhu */
    case 0x2:           access_size = 4; break;  /* lw */
    default:            access_size = 4; break;
    }

    /* rax = regs[rs1] + imm */
    jit_emit_load_greg(m, rs1, REG_TMP1);
    if (imm != 0) {
        jit_emit_byte(m, jit_rex(0, REG_TMP1));
        jit_emit_byte(m, 0x83);
        jit_emit_byte(m, 0xC0 | (REG_TMP1 & 7));
        jit_emit_byte(m, (uint8_t)imm);
    }

    /* Bounds check: trap if address outside DRAM */
    jit_emit_bounds_check(m, access_size, cur_pc, exit_stub);

    /* Load from [rax] based on funct3 */
    switch (funct3) {
    case 0x0: /* lb - sign-extend byte */
        jit_emit_byte(m, 0x48);
        jit_emit_byte(m, 0x0F);
        jit_emit_byte(m, 0xBE);
        jit_emit_byte(m, 0x00 | (REG_TMP1 & 7));
        break;
    case 0x1: /* lh - sign-extend half */
        jit_emit_byte(m, 0x48);
        jit_emit_byte(m, 0x0F);
        jit_emit_byte(m, 0xBF);
        jit_emit_byte(m, 0x00 | (REG_TMP1 & 7));
        break;
    case 0x2: /* lw - sign-extend word (mov eax, [rax] zero-extends to 64-bit) */
        jit_emit_byte(m, 0x8B);
        jit_emit_byte(m, 0x00 | (REG_TMP1 & 7));
        break;
    case 0x4: /* lbu - zero-extend byte */
        jit_emit_byte(m, 0x48);
        jit_emit_byte(m, 0x0F);
        jit_emit_byte(m, 0xB6);
        jit_emit_byte(m, 0x00 | (REG_TMP1 & 7));
        break;
    case 0x5: /* lhu - zero-extend half */
        jit_emit_byte(m, 0x48);
        jit_emit_byte(m, 0x0F);
        jit_emit_byte(m, 0xB7);
        jit_emit_byte(m, 0x00 | (REG_TMP1 & 7));
        break;
    }
    jit_emit_store_greg(m, REG_TMP1, rd);
    jit_emit_inc_pc(m);
}

/* Store to memory: funct3 = 0:sb, 1:sh, 2:sw */
static void jit_emit_store_mem(jit_module_t *m, int rs1, int rs2, int64_t imm,
                                uint32_t funct3, uint64_t cur_pc,
                                uint64_t exit_stub)
{
    uint32_t access_size = 0;
    switch (funct3) {
    case 0x0: access_size = 1; break;  /* sb */
    case 0x1: access_size = 2; break;  /* sh */
    case 0x2: access_size = 4; break;  /* sw */
    default:  access_size = 4; break;
    }

    /* rax = regs[rs1] + imm */
    jit_emit_load_greg(m, rs1, REG_TMP1);
    if (imm != 0) {
        jit_emit_byte(m, jit_rex(0, REG_TMP1));
        jit_emit_byte(m, 0x83);
        jit_emit_byte(m, 0xC0 | (REG_TMP1 & 7));
        jit_emit_byte(m, (uint8_t)imm);
    }

    /* Bounds check: trap if address outside DRAM */
    jit_emit_bounds_check(m, access_size, cur_pc, exit_stub);

    /* rcx = regs[rs2] */
    jit_emit_load_greg(m, rs2, REG_TMP2);
    /* Store [rax] = rcx based on funct3 */
    switch (funct3) {
    case 0x0: /* sb - store byte */
        jit_emit_byte(m, 0x88);
        jit_emit_byte(m, 0x00 | ((REG_TMP2 & 7) << 3) | (REG_TMP1 & 7));
        break;
    case 0x1: /* sh - store half */
        jit_emit_byte(m, 0x66);
        jit_emit_byte(m, 0x89);
        jit_emit_byte(m, 0x00 | ((REG_TMP2 & 7) << 3) | (REG_TMP1 & 7));
        break;
    case 0x2: /* sw - store word */
        jit_emit_byte(m, 0x89);
        jit_emit_byte(m, 0x00 | ((REG_TMP2 & 7) << 3) | (REG_TMP1 & 7));
        break;
    }
    jit_emit_inc_pc(m);
}

/* ecall -> exit with SYSCALL reason */
static void jit_emit_ecall(jit_module_t *m, uint64_t exit_stub, uint64_t cur_pc)
{
    /* mov r10d, JIT_EXIT_SYSCALL */
    jit_emit_mov_reg_imm32(m, X_R10, JIT_EXIT_SYSCALL);
    /* mov r11d, cur_pc + 4 */
    jit_emit_mov_reg_imm32(m, X_R11, (uint32_t)(cur_pc + 4));
    /* jmp exit_stub */
    jit_emit_byte(m, 0xE9);
    jit_emit_u32(m, (uint32_t)((int64_t)exit_stub - (int64_t)(jit_here(m) + 4)));
}

/* ---------- translation ---------- */

static int jit_translate_inst(jit_module_t *m, uint32_t inst, uint64_t pc,
                               uint64_t exit_stub, int *done)
{
    /* Reject compressed (16-bit) instructions: opcode & 3 != 3 */
    if ((inst & 3) != 3) {
        return -1;
    }
    uint32_t opcode = inst & 0x7f;
    uint32_t rd = rd_f(inst);
    uint32_t rs1 = rs1_f(inst);
    uint32_t rs2 = rs2_f(inst);
    uint32_t funct3 = f3(inst);
    uint32_t funct7 = f7(inst);
    int64_t imm;

    *done = 0;

    switch (opcode) {
    case 0x13: {  /* I_TYPE: addi */
        imm = imm_i(inst);
        jit_emit_addi(m, rd, rs1, imm);
        break;
    }
    case 0x33: {  /* R_TYPE */
        if (funct7 == 0x00) {
            switch (funct3) {
            case 0x0:  jit_emit_add(m, rd, rs1, rs2); break;      /* add */
            case 0x1:  jit_emit_sll(m, rd, rs1, rs2); break;       /* sll */
            case 0x2:  jit_emit_slt(m, rd, rs1, rs2); break;       /* slt */
            case 0x3:  jit_emit_sltu(m, rd, rs1, rs2); break;      /* sltu */
            case 0x4:  jit_emit_xor(m, rd, rs1, rs2); break;       /* xor */
            case 0x5:  jit_emit_srl(m, rd, rs1, rs2); break;       /* srl */
            case 0x6:  jit_emit_or(m, rd, rs1, rs2); break;        /* or */
            case 0x7:  jit_emit_and(m, rd, rs1, rs2); break;       /* and */
            default: return -1;
            }
        } else if (funct7 == 0x20) {
            switch (funct3) {
            case 0x0:  jit_emit_sub(m, rd, rs1, rs2); break;      /* sub */
            case 0x5:  jit_emit_sra(m, rd, rs1, rs2); break;       /* sra */
            default: return -1;
            }
        } else {
            return -1;
        }
        break;
    }
    case 0x63: {  /* B_TYPE */
        imm = imm_b(inst);
        switch (funct3) {
        case 0x0:  jit_emit_beq(m, rs1, rs2, imm, pc + 4, exit_stub); break;   /* beq */
        case 0x1:  jit_emit_bne(m, rs1, rs2, imm, pc + 4, exit_stub); break;   /* bne */
        case 0x4:  jit_emit_blt(m, rs1, rs2, imm, pc + 4, exit_stub); break;   /* blt */
        case 0x5:  jit_emit_bge(m, rs1, rs2, imm, pc + 4, exit_stub); break;   /* bge */
        case 0x6:  jit_emit_bltu(m, rs1, rs2, imm, pc + 4, exit_stub); break;  /* bltu */
        case 0x7:  jit_emit_bgeu(m, rs1, rs2, imm, pc + 4, exit_stub); break;  /* bgeu */
        default: return -1;
        }
        *done = 1;
        break;
    }
    case 0x17: {  /* AUIPC */
        imm = imm_u(inst);
        /* rax = pc + (imm << 12) */
        jit_emit_movabs_reg_imm(m, REG_TMP1, pc + ((uint64_t)imm << 12));
        jit_emit_store_greg(m, REG_TMP1, rd);
        jit_emit_inc_pc(m);
        break;
    }
    case 0x37: {  /* LUI */
        imm = imm_u(inst);
        /* rax = imm << 12 */
        jit_emit_movabs_reg_imm(m, REG_TMP1, (uint64_t)imm << 12);
        jit_emit_store_greg(m, REG_TMP1, rd);
        jit_emit_inc_pc(m);
        break;
    }
    case 0x03: {  /* I_TYPE load: lb, lh, lw, lbu, lhu */
        imm = imm_i(inst);
        switch (funct3) {
        case 0x0: /* lb */
        case 0x1: /* lh */
        case 0x2: /* lw */
        case 0x4: /* lbu */
        case 0x5: /* lhu */
            jit_emit_load_mem(m, rd, rs1, imm, funct3, pc, exit_stub);
            break;
        default:
            return -1;
        }
        break;
    }
    case 0x23: {  /* S_TYPE store: sb, sh, sw */
        imm = imm_s(inst);
        switch (funct3) {
        case 0x0: /* sb */
        case 0x1: /* sh */
        case 0x2: /* sw */
            jit_emit_store_mem(m, rs1, rs2, imm, funct3, pc, exit_stub);
            break;
        default:
            return -1;
        }
        break;
    }
    case 0x6F: {  /* JAL */
        imm = imm_j(inst);
        /* rax = pc + 4 */
        jit_emit_movabs_reg_imm(m, REG_TMP1, pc + 4);
        jit_emit_store_greg(m, REG_TMP1, rd);
/* pc = pc + imm */
    jit_emit_byte(m, jit_rex(0, REG_CPU_PTR));  /* REX.W=1 */
    jit_emit_byte(m, 0x81);                      /* ADD r/m32, imm32 */
    jit_emit_byte(m, 0x87);                      /* mod=10, reg=000(ADD), r/m=111([rdi+disp32]) */
    jit_emit_u32(m, (uint32_t)g_pc_offset);     /* displacement = offsetof(CPU, pc) */
    uint64_t imm_pos = jit_here(m);
    jit_emit_u32(m, 0);  /* placeholder for immediate */
    {
        uint8_t *code = (uint8_t *)m->code_pool + imm_pos;
        *(int32_t *)code = (int32_t)imm;
    }
        /* exit NORMAL with target = pc + imm */
        jit_emit_mov_reg_imm32(m, X_R10, JIT_EXIT_NORMAL);
        jit_emit_mov_reg_imm32(m, X_R11, (uint32_t)(pc + (uint64_t)imm));
        /* jmp exit_stub */
        jit_emit_byte(m, 0xE9);
        jit_emit_u32(m, (uint32_t)((int64_t)exit_stub - (int64_t)(jit_here(m) + 4)));
        *done = 1;
        break;
    }
    case 0x67: {  /* JALR */
        imm = imm_i(inst);
        /* rax = pc + 4 */
        jit_emit_movabs_reg_imm(m, REG_TMP1, pc + 4);
        jit_emit_store_greg(m, REG_TMP1, rd);
        /* rax = regs[rs1] */
        jit_emit_load_greg(m, rs1, REG_TMP1);
        /* rax += imm */
        jit_emit_byte(m, jit_rex(0, REG_TMP1));
        jit_emit_byte(m, 0x83);
        jit_emit_byte(m, 0xC0 | (REG_TMP1 & 7));
        jit_emit_byte(m, (uint8_t)imm);
        /* rax &= ~1 */
        jit_emit_and_reg_imm8(m, REG_TMP1, 0xFE);
        /* pc = rax */
        jit_emit_mov_disp32_reg(m, REG_CPU_PTR, (int32_t)g_pc_offset, REG_TMP1);
        /* exit NORMAL: r10d = JIT_EXIT_NORMAL */
        jit_emit_mov_reg_imm32(m, X_R10, JIT_EXIT_NORMAL);
        /* r11 = cpu->pc (load from memory, 64-bit) */
        jit_emit_byte(m, jit_rex(X_R11, REG_CPU_PTR));  /* REX.W=1, REX.R=1 */
        jit_emit_byte(m, 0x8B);
        jit_emit_byte(m, 0x5F);  /* mod=10, reg=011(r11), r/m=111(rdi) */
        jit_emit_u32(m, (uint32_t)g_pc_offset);
        /* jmp exit_stub */
        jit_emit_byte(m, 0xE9);
        jit_emit_u32(m, (uint32_t)((int64_t)exit_stub - (int64_t)(jit_here(m) + 4)));
        *done = 1;
        break;
    }
    case 0x73: {  /* SYSTEM */
        if (funct3 == 0 && rs1 == 0 && rd == 0) {  /* ecall */
            jit_emit_ecall(m, exit_stub, pc);
            *done = 1;
        } else {
            return -1;
        }
        break;
    }
    default:
        return -1;
    }
    return 0;
}

static jit_piece_t *jit_translate_block(jit_module_t *m, DRAM *dram,
                                        uint64_t start_pc, uint64_t exit_stub)
{
    uint64_t code_start = m->code_pool_used;
    uint64_t pc = start_pc;
    int done = 0;
    int inst_count = 0;

    while (!done && (m->code_pool_used - code_start < 512) && inst_count < 16) {
        uint64_t inst_val = 0;
        Trap t = dram_load(dram, pc, 32, &inst_val);
        if (t.taken)
            return NULL;
        uint32_t inst = (uint32_t)inst_val;
        fprintf(stderr, "[JIT] translate pc=%llx inst=%08x opcode=%x\n", pc, inst, inst & 0x7f);

        if (jit_translate_inst(m, inst, pc, exit_stub, &done) != 0)
            return NULL;

        inst_count++;
        pc += 4;
    }

    if (m->code_pool_used == code_start)
        return NULL;

    /* If block didn't end with a terminator (branch/ecall/jal/jalr),
     * emit exit NORMAL at the end. */
    if (!done) {
        /* mov r10d, JIT_EXIT_NORMAL */
        jit_emit_mov_reg_imm32(m, X_R10, JIT_EXIT_NORMAL);
        /* mov r11d, pc */
        jit_emit_mov_reg_imm32(m, X_R11, (uint32_t)pc);
        /* jmp exit_stub */
        jit_emit_byte(m, 0xE9);
        jit_emit_u32(m, (uint32_t)((int64_t)exit_stub - (int64_t)(jit_here(m) + 4)));
    }

    uint64_t host_size = m->code_pool_used - code_start;
    jit_piece_t *p = jit_piece_alloc(start_pc, pc - start_pc,
                                     (uintptr_t)m->code_pool + code_start, host_size);
    if (!p)
        return NULL;

    /* Serialize instruction stream so CPU sees new code */
    __builtin_cpu_init();
    asm volatile("cpuid" ::: "rax", "rbx", "rcx", "rdx");

    jit_insert_locked(m, p);
    m->total_translated++;
    /* Dump generated code for debugging */
    fprintf(stderr, "[JIT] code dump at %p (size=%zu):\n", (void*)p->host_addr, p->host_size);
    for (size_t i = 0; i < p->host_size && i < 64; i++) {
        fprintf(stderr, "%02x ", ((uint8_t*)p->host_addr)[i]);
        if ((i + 1) % 16 == 0) fprintf(stderr, "\n");
    }
    fprintf(stderr, "\n");
    return p;
}

/* ---------- runtime ---------- */

jit_runtime_t *jit_runtime_create(CPU *cpu)
{
    jit_runtime_t *rt = calloc(1, sizeof(*rt));
    if (!rt)
        return NULL;

    jit_module_t *m = calloc(1, sizeof(*m));
    if (!m) {
        free(rt);
        return NULL;
    }

    void *pool = mmap(NULL, JIT_CODE_POOL_SIZE,
                      PROT_READ | PROT_WRITE | PROT_EXEC,
                      MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
    if (pool == MAP_FAILED) {
        free(m);
        free(rt);
        return NULL;
    }
    m->code_pool = pool;
    m->code_pool_size = JIT_CODE_POOL_SIZE;
    m->code_pool_used = 0;
    m->hot_threshold = JIT_HOT_THRESHOLD;

    size_t reason_off = offsetof(jit_runtime_t, exit_reason);
    size_t target_off = offsetof(jit_runtime_t, exit_target);
    m->exit_stub_addr = jit_emit_exit_stub(m, reason_off, target_off);

    rt->module = m;
    rt->cpu = cpu;
    rt->enabled = 0;
    rt->entry_pc = 0;
    rt->tick = 0;
    rt->exit_reason = 0;
    rt->exit_target = 0;

    g_regs_offset = offsetof(CPU, regs);
    g_pc_offset = offsetof(CPU, pc);
    g_dram_size_offset = offsetof(CPU, bus.dram.size);

    cpu->jit = rt;
    return rt;
}

void jit_runtime_destroy(jit_runtime_t *rt)
{
    if (!rt)
        return;
    if (rt->module && rt->module->code_pool)
        munmap(rt->module->code_pool, rt->module->code_pool_size);
    free(rt->module);
    free(rt);
}

void jit_runtime_enable(jit_runtime_t *rt)
{
    if (rt)
        rt->enabled = 1;
}

void jit_runtime_disable(jit_runtime_t *rt)
{
    if (rt)
        rt->enabled = 0;
}

void jit_flush_all(jit_runtime_t *rt)
{
    if (!rt || !rt->module)
        return;
    memset(rt->module->cache, 0, sizeof(rt->module->cache));
    rt->module->cache_count = 0;
    rt->flushes++;
}

void jit_flush_pc(jit_runtime_t *rt, uint64_t rv_pc)
{
    if (!rt || !rt->module)
        return;
    uint64_t h = jit_hash_pc(rv_pc);
    jit_piece_t *p = rt->module->cache[h];
    jit_piece_t *prev = NULL;
    while (p) {
        if (p->valid && p->rv_pc == rv_pc) {
            p->valid = 0;
            if (prev)
                prev->next = p->next;
            else
                rt->module->cache[h] = p->next;
            rt->module->cache_count--;
            rt->flushes++;
            return;
        }
        prev = p;
        p = p->next;
    }
}

void jit_invalidate_range(jit_runtime_t *rt, uint64_t addr, uint64_t len)
{
    (void)addr; (void)len;
    jit_flush_all(rt);
}

void jit_print_stats(jit_runtime_t *rt)
{
    if (!rt)
        return;
    printf("[JIT] enabled=%d hits=%llu misses=%llu flushes=%llu "
           "translations=%llu pieces=%llu\n",
           rt->enabled,
           (unsigned long long)rt->hits,
           (unsigned long long)rt->misses,
           (unsigned long long)rt->flushes,
           (unsigned long long)rt->translations,
           (unsigned long long)rt->module->cache_count);
}

/* ---------- step dispatch ---------- */

int jit_step(CPU *cpu)
{
    jit_runtime_t *rt = cpu->jit;
    jit_module_t *m = rt->module;

jit_piece_t *p = jit_lookup_locked(m, cpu->pc);
    if (!p) {
        rt->misses++;
        fprintf(stderr, "[JIT] miss pc=%llx\n", cpu->pc);
        p = jit_translate_block(m, &cpu->bus.dram, cpu->pc,
                                m->exit_stub_addr);
        if (!p)
            return -1;
        rt->translations++;
        fprintf(stderr, "[JIT] translated pc=%llx -> host=%p size=%zu\n", p->rv_pc, (void*)p->host_addr, p->host_size);
    }

rt->hits++;
    p->exec_count++;
    if (p->exec_count >= m->hot_threshold && !p->hot)
        p->hot = 1;

    m->total_executed++;

    typedef void (*jit_code_fn)(CPU *);
    jit_code_fn fn = (jit_code_fn)(uintptr_t)p->host_addr;
    fprintf(stderr, "[JIT] exec pc=%llx host=%p (size=%zu) instret=%llu\n", p->rv_pc, (void*)p->host_addr, p->host_size, cpu->instret);
    fn(cpu);

    fprintf(stderr, "[JIT] after exec: exit_reason=%d exit_target=%llx pc=%llx instret=%llu\n",
            rt->exit_reason, rt->exit_target, cpu->pc, cpu->instret);

    switch (rt->exit_reason) {
    case JIT_EXIT_NORMAL:
    case JIT_EXIT_BRANCH:
        cpu->pc = rt->exit_target;
        return 0;
    case JIT_EXIT_SYSCALL:
        return -1;
    case JIT_EXIT_TRAP:
        return -1;
    case JIT_EXIT_FLUSH:
        jit_flush_pc(rt, cpu->pc);
        return -1;
    case JIT_EXIT_STOP:
        cpu->halt = 1;
        return 0;
    default:
        return -1;
    }
}
