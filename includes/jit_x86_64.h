#ifndef JIT_X86_64_H
#define JIT_X86_64_H

#include <stdint.h>
#include <stddef.h>
#include "jit.h"

/* Simple x86_64 macro assembler: emits bytes into jit_module_t code pool */

/* Host register assignments (all < 8 to avoid REX.R/B complexity):
 *  RDI (7) = pointer to CPU struct (guest registers array lives in cpu->regs)
 *  RAX (0) = temp1
 *  RCX (1) = temp2
 */

/* Register numbers (x86_64) */
#define X_RAX 0
#define X_RCX 1
#define X_RDX 2
#define X_RBX 3
#define X_RSP 4
#define X_RBP 5
#define X_RSI 6
#define X_RDI 7
#define X_R8  8
#define X_R9  9
#define X_R10 10
#define X_R11 11
#define X_R12 12
#define X_R13 13
#define X_R14 14
#define X_R15 15

#define REG_CPU_PTR X_RDI   /* host register holding pointer to CPU */
#define REG_TMP1    X_RAX   /* scratch */
#define REG_TMP2    X_RCX   /* scratch */

/* REX prefix: 0100WRAB. W=0x8, R=0x4, X=0x2, B=0x1 */
static inline uint8_t jit_rex(int a, int b)
{
    uint8_t rex = 0x40 | 0x8;  /* REX.W = 1 */
    if (a >= 8) rex |= 4;      /* REX.R */
    if (b >= 8) rex |= 1;      /* REX.B */
    return rex;
}

/* Emit raw bytes */
static inline void jit_emit_byte(jit_module_t *m, uint8_t b)
{
    if (m->code_pool_used + 1 > m->code_pool_size)
        return;
    ((uint8_t *)m->code_pool)[m->code_pool_used++] = b;
}

static inline void jit_emit_bytes(jit_module_t *m, const uint8_t *b, size_t n)
{
    if (m->code_pool_used + n > m->code_pool_size)
        return;
    for (size_t i = 0; i < n; i++)
        jit_emit_byte(m, b[i]);
}

static inline void jit_emit_u32(jit_module_t *m, uint32_t v)
{
    jit_emit_bytes(m, (const uint8_t *)&v, 4);
}

static inline void jit_emit_u64(jit_module_t *m, uint64_t v)
{
    jit_emit_bytes(m, (const uint8_t *)&v, 8);
}

/* Return current offset in code pool */
static inline uint64_t jit_here(jit_module_t *m)
{
    return m->code_pool_used;
}

/* RET */
static inline void jit_emit_ret(jit_module_t *m)
{
    jit_emit_byte(m, 0xC3);
}

/* PUSH r64 */
static inline void jit_emit_push_reg(jit_module_t *m, int reg)
{
    jit_emit_byte(m, jit_rex(0, reg));
    jit_emit_byte(m, 0x50 | (reg & 7));
}

/* POP r64 */
static inline void jit_emit_pop_reg(jit_module_t *m, int reg)
{
    jit_emit_byte(m, jit_rex(0, reg));
    jit_emit_byte(m, 0x58 | (reg & 7));
}

/* MOV r64, imm64  (movabs) */
static inline void jit_emit_movabs_reg_imm(jit_module_t *m, int reg, uint64_t imm)
{
    jit_emit_byte(m, jit_rex(0, reg));
    jit_emit_byte(m, 0xB8 | (reg & 7));
    jit_emit_u64(m, imm);
}

/* MOV r64, [r64 + disp32] */
static inline void jit_emit_mov_reg_disp32(jit_module_t *m, int dst, int base, int32_t disp)
{
    jit_emit_byte(m, jit_rex(dst, base));
    jit_emit_byte(m, 0x8B);
    jit_emit_byte(m, 0x80 | ((dst & 7) << 3) | (base & 7));  /* mod=10, disp32 */
    jit_emit_u32(m, (uint32_t)disp);
}

/* MOV [r64 + disp32], r64 */
static inline void jit_emit_mov_disp32_reg(jit_module_t *m, int base, int32_t disp, int src)
{
    jit_emit_byte(m, jit_rex(src, base));
    jit_emit_byte(m, 0x89);
    jit_emit_byte(m, 0x80 | ((src & 7) << 3) | (base & 7));  /* mod=10, disp32 */
    jit_emit_u32(m, (uint32_t)disp);
}

/* ADD r64, r64 */
static inline void jit_emit_add_reg_reg(jit_module_t *m, int dst, int src)
{
    jit_emit_byte(m, jit_rex(dst, src));
    jit_emit_byte(m, 0x01);
    jit_emit_byte(m, 0xC0 | ((src & 7) << 3) | (dst & 7));  /* mod=11, reg=src, r/m=dst */
}

/* ADD [r64 + disp32], r64 */
static inline void jit_emit_add_disp32_reg(jit_module_t *m, int base, int32_t disp, int src)
{
    jit_emit_byte(m, jit_rex(src, base));
    jit_emit_byte(m, 0x01 | ((src & 7) << 3) | (base & 7));
    jit_emit_u32(m, (uint32_t)disp);
}

/* SUB r64, r64 */
static inline void jit_emit_sub_reg_reg(jit_module_t *m, int dst, int src)
{
    jit_emit_byte(m, jit_rex(dst, src));
    jit_emit_byte(m, 0x29);
    jit_emit_byte(m, 0xC0 | ((src & 7) << 3) | (dst & 7));  /* mod=11, reg=src, r/m=dst */
}

/* XOR r64, r64 (two-operand: dst ^= src) */
static inline void jit_emit_xor_reg_reg(jit_module_t *m, int dst, int src)
{
    jit_emit_byte(m, jit_rex(dst, src));
    jit_emit_byte(m, 0x31);
    jit_emit_byte(m, 0xC0 | ((src & 7) << 3) | (dst & 7));  /* mod=11, reg=src, r/m=dst */
}

/* XOR r64, r64 (single-operand: reg ^= reg, for zeroing) */
static inline void jit_emit_xor_reg_self(jit_module_t *m, int reg)
{
    jit_emit_byte(m, jit_rex(reg, reg));
    jit_emit_byte(m, 0x31);
    jit_emit_byte(m, 0xC0 | ((reg & 7) << 3) | (reg & 7));  /* mod=11, reg=reg, r/m=reg */
}

/* OR r64, r64 */
static inline void jit_emit_or_reg_reg(jit_module_t *m, int dst, int src)
{
    jit_emit_byte(m, jit_rex(dst, src));
    jit_emit_byte(m, 0x09);
    jit_emit_byte(m, 0xC0 | ((src & 7) << 3) | (dst & 7));  /* mod=11, reg=src, r/m=dst */
}

/* AND r64, r64 */
static inline void jit_emit_and_reg_reg(jit_module_t *m, int dst, int src)
{
    jit_emit_byte(m, jit_rex(dst, src));
    jit_emit_byte(m, 0x21);
    jit_emit_byte(m, 0xC0 | ((src & 7) << 3) | (dst & 7));  /* mod=11, reg=src, r/m=dst */
}

/* CMP r64, r64  (computes b - a, sets flags) */
static inline void jit_emit_cmp_reg_reg(jit_module_t *m, int a, int b)
{
    jit_emit_byte(m, jit_rex(a, b));
    jit_emit_byte(m, 0x39);
    jit_emit_byte(m, 0xC0 | ((a & 7) << 3) | (b & 7));  /* mod=11, reg=a, r/m=b */
}

/* CMP r64, imm32 (sign-extended) */
static inline void jit_emit_cmp_reg_imm32(jit_module_t *m, int reg, int32_t imm)
{
    jit_emit_byte(m, jit_rex(0, reg));
    jit_emit_byte(m, 0x83 | ((reg & 7) << 3) | 7);
    jit_emit_byte(m, (uint8_t)imm);
}

/* JE rel32 */
static inline void jit_emit_je(jit_module_t *m, int32_t rel)
{
    jit_emit_byte(m, 0x0F);
    jit_emit_byte(m, 0x84);
    jit_emit_u32(m, (uint32_t)rel);
}

/* JNE rel32 */
static inline void jit_emit_jne(jit_module_t *m, int32_t rel)
{
    jit_emit_byte(m, 0x0F);
    jit_emit_byte(m, 0x85);
    jit_emit_u32(m, (uint32_t)rel);
}

/* JMP rel32 */
static inline void jit_emit_jmp(jit_module_t *m, int32_t rel)
{
    jit_emit_byte(m, 0xE9);
    jit_emit_u32(m, (uint32_t)rel);
}

/* JMP [r64 + disp32] */
static inline void jit_emit_jmp_ind_disp32(jit_module_t *m, int base, int32_t disp)
{
    jit_emit_byte(m, jit_rex(0, base));
    jit_emit_byte(m, 0xFF);
    jit_emit_byte(m, 0x20 | (base & 7));
    jit_emit_u32(m, (uint32_t)disp);
}

/* CALL rel32 */
static inline void jit_emit_call(jit_module_t *m, int32_t rel)
{
    jit_emit_byte(m, 0xE8);
    jit_emit_u32(m, (uint32_t)rel);
}

/* INT3 (breakpoint / trap) */
static inline void jit_emit_int3(jit_module_t *m)
{
    jit_emit_byte(m, 0xCC);
}

/* NOP */
static inline void jit_emit_nop(jit_module_t *m)
{
    jit_emit_byte(m, 0x90);
}

/* AND r64, imm8 */
static inline void jit_emit_and_reg_imm8(jit_module_t *m, int reg, uint8_t imm)
{
    jit_emit_byte(m, jit_rex(0, reg));
    jit_emit_byte(m, 0x83);
    jit_emit_byte(m, 0xE0 | (reg & 7));
    jit_emit_byte(m, imm);
}

#endif /* JIT_X86_64_H */
