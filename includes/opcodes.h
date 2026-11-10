#ifndef OPCODES_H
#define OPCODES_H

#include <stdint.h>

#define LUI     0x37
#define AUIPC   0x17
#define JAL     0x6f
#define JALR    0x67
#define B_TYPE  0x63
#define LOAD    0x03
#define S_TYPE  0x23
#define I_TYPE  0x13
#define R_TYPE  0x33
#define FENCE   0x0f
#define I_TYPE_64 0x1b
#define R_TYPE_64 0x3b
#define SYSTEM  0x73
#define AMO     0x2f
#define LOAD_FP 0x07
#define STORE_FP 0x27
#define MADD    0x43
#define MSUB    0x47
#define NMSUB   0x4b
#define NMADD   0x4f
#define OP_FP   0x53

static inline uint32_t rd_f(uint32_t i) { return (i >> 7) & 0x1f; }
static inline uint32_t rs1_f(uint32_t i) { return (i >> 15) & 0x1f; }
static inline uint32_t rs2_f(uint32_t i) { return (i >> 20) & 0x1f; }
static inline uint32_t f3(uint32_t i) { return (i >> 12) & 7; }
static inline uint32_t f7(uint32_t i) { return (i >> 25) & 0x7f; }
static inline int64_t imm_i(uint32_t i) { return (int64_t)(int32_t)i >> 20; }
static inline int64_t imm_s(uint32_t i)
{
    return ((int64_t)(int32_t)(i & 0xfe000000) >> 20) | ((i >> 7) & 0x1f);
}
static inline int64_t imm_b(uint32_t i)
{
    return ((int64_t)(int32_t)(i & 0x80000000) >> 19) | ((i & 0x80) << 4) |
           ((i >> 20) & 0x7e0) | ((i >> 7) & 0x1e);
}
static inline int64_t imm_u(uint32_t i) { return (int64_t)(int32_t)(i & 0xfffff000); }
static inline int64_t imm_j(uint32_t i)
{
    return ((int64_t)(int32_t)(i & 0x80000000) >> 11) | (i & 0xff000) |
           ((i >> 9) & 0x800) | ((i >> 20) & 0x7fe);
}

#endif
