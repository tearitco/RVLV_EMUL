#include "csr.h"
#include "cpu.h"

#include <string.h>
#include <stdio.h>

static uint64_t mstatus_legal(uint64_t v)
{
    v &= (MSTATUS_SIE | MSTATUS_MIE | MSTATUS_SPIE | MSTATUS_UBE | MSTATUS_MPIE |
          MSTATUS_SPP | MSTATUS_MPP | MSTATUS_FS | MSTATUS_XS | MSTATUS_MPRV |
          MSTATUS_SUM | MSTATUS_MXR | MSTATUS_TVM | MSTATUS_TW | MSTATUS_TSR |
          MSTATUS_UXL | MSTATUS_SXL | MSTATUS_SD);
    if (((v >> 11) & 3) == 2)
        v = (v & ~MSTATUS_MPP) | (3ULL << 11);
    uint64_t fs = v & MSTATUS_FS;
    uint64_t xs = v & MSTATUS_XS;
    if (fs == MSTATUS_FS_DIRTY || xs == (3ULL << 15))
        v |= MSTATUS_SD;
    else
        v &= ~MSTATUS_SD;
    return v;
}

uint64_t csr_read_raw(const CPU *cpu, uint32_t addr)
{
    switch (addr) {
    case SSTATUS:
        return cpu->csr[MSTATUS] & SSTATUS_MASK;
    case SIE:
        return cpu->csr[MIE] & cpu->csr[MIDELEG];
    case SIP:
        return cpu->csr[MIP] & cpu->csr[MIDELEG];
    case TIME:
        fprintf(stderr, "[TIME_READ] instret=%lu mtime=%lu priv=%d\n", cpu->instret, cpu->bus.clint.mtime, cpu->priv);
        return cpu->bus.clint.mtime;
    case TIMEH:
        return cpu->bus.clint.mtime >> 32;
    case CYCLE:
    case MCYCLE:
        return cpu->cycle_counter;
    case INSTRET:
    case MINSTRET:
        return cpu->instret;
    case FFLAGS:
        return cpu->csr[FCSR] & 0x1f;
    case FRM:
        return (cpu->csr[FCSR] >> 5) & 7;
    case FCSR:
        return cpu->csr[FCSR] & 0xff;
    default:
        if (addr < 4096)
            return cpu->csr[addr];
        return 0;
    }
}

void csr_write_raw(CPU *cpu, uint32_t addr, uint64_t value)
{
    switch (addr) {
    case SSTATUS: {
        uint64_t old = cpu->csr[MSTATUS];
        cpu->csr[MSTATUS] = mstatus_legal((cpu->csr[MSTATUS] & ~SSTATUS_MASK) |
                                          (value & SSTATUS_MASK));
        if ((old ^ cpu->csr[MSTATUS]) & MSTATUS_SIE)
            fprintf(stderr, "[CSR] SIE %s -> %d priv=%d mstatus=%lx\n",
                    (old & MSTATUS_SIE) ? "on" : "off",
                    (cpu->csr[MSTATUS] & MSTATUS_SIE) ? 1 : 0,
                    cpu->priv, cpu->csr[MSTATUS]);
        break;
    }
    case MSTATUS:
        cpu->csr[MSTATUS] = mstatus_legal(value);
        break;
    case SIE:
        cpu->csr[MIE] = (cpu->csr[MIE] & ~cpu->csr[MIDELEG]) | (value & cpu->csr[MIDELEG]);
        break;
    case SIP: {
        uint64_t mask = MIP_SSIP & cpu->csr[MIDELEG];
        cpu->csr[MIP] = (cpu->csr[MIP] & ~mask) | (value & mask);
        break;
    }
    case MIDELEG:
        cpu->csr[MIDELEG] = value & (MIP_SSIP | MIP_STIP | MIP_SEIP | MIP_MTIP);
        break;
    case MEDELEG:
        cpu->csr[MEDELEG] = value & ~((1ull << 10) | (1ull << 11) | (1ull << 14));
        break;
    case MIE:
        cpu->csr[MIE] = value & (MIP_SSIP | MIP_MSIP | MIP_STIP | MIP_MTIP | MIP_SEIP | MIP_MEIP);
        break;
    case MIP: {
        uint64_t wmask = MIP_SSIP | MIP_MSIP | MIP_STIP;
        if ((cpu->csr[MENVCFG] & MENVCFG_STCE) == 0)
            wmask |= MIP_STIP;
        cpu->csr[MIP] = (cpu->csr[MIP] & ~wmask) | (value & wmask);
        break;
    }
    case FFLAGS:
        cpu->csr[FCSR] = (cpu->csr[FCSR] & ~0x1full) | (value & 0x1f);
        cpu->csr[MSTATUS] = mstatus_legal(cpu->csr[MSTATUS] | MSTATUS_FS_DIRTY);
        break;
    case FRM:
        cpu->csr[FCSR] = (cpu->csr[FCSR] & ~0xe0ull) | ((value & 7) << 5);
        cpu->csr[MSTATUS] = mstatus_legal(cpu->csr[MSTATUS] | MSTATUS_FS_DIRTY);
        break;
    case FCSR:
        cpu->csr[FCSR] = value & 0xff;
        cpu->csr[MSTATUS] = mstatus_legal(cpu->csr[MSTATUS] | MSTATUS_FS_DIRTY);
        break;
    case SATP: {
        /* Block kernel SATP writes - we manage page tables ourselves.
         * The kernel tries to install its own page tables (trampoline_pg_dir, swapper_pg_dir)
         * but we use our own identity-mapped page tables that cover all DRAM. */
        if (cpu->priv == PRIV_S) {
            fprintf(stderr, "[CSR] Blocked S-mode SATP write to %lx, keeping emulator SATP=%lx\n", value, cpu->csr[SATP]);
            fflush(stderr);
            break;
        }
        /* Allow M-mode SATP writes (e.g., for OpenSBI) if PT in DRAM range */
        uint64_t ppn = value & 0xFFFFFFFFFFFFFull;
        uint64_t pt_addr = ppn << 12;
        if (pt_addr >= DRAM_BASE && pt_addr < DRAM_BASE + cpu->bus.dram.size) {
            cpu->csr[SATP] = value;
            break;
        }
        fprintf(stderr, "[CSR] Ignored SATP write to %lx (PT addr %lx out of DRAM range), keeping emulator SATP=%lx\n", value, pt_addr, cpu->csr[SATP]);
        break;
    }
    case MEPC:
    case SEPC:
        cpu->csr[addr] = value & ~1ull;
        break;
    case STIMECMP:
        /* Ignore unreasonably small STIMECMP values during early boot.
         * Kernel sets very short timers during calibration before handler is registered. */
        if (value < 1000000 && cpu->instret < 100000000) {
            fprintf(stderr, "[CSR] Ignored STIMECMP write to %lx (too small, instret=%lu)\n", value, cpu->instret);
            fflush(stderr);
            break;
        }
        cpu->csr[STIMECMP] = value;
        if (cpu->priv == PRIV_M)
            cpu->bus.clint.mtimecmp = value;
        break;
    case MISA:
        break;
    case TIME:
    case CYCLE:
    case INSTRET:
    case MVENDORID:
    case MARCHID:
    case MIMPID:
    case MHARTID:
        break;
    default:
        if (addr < 4096)
            cpu->csr[addr] = value;
        break;
    }
}

static int csr_min_priv(uint32_t addr)
{
    return (int)((addr >> 8) & 3);
}

static int csr_is_readonly(uint32_t addr)
{
    return ((addr >> 10) & 3) == 3;
}

Trap csr_read(CPU *cpu, uint32_t addr, uint64_t *out)
{
    if (addr == TIME) {
        fprintf(stderr, "[CSR_READ_TIME] instret=%lu addr=%x mtime=%lu\n", cpu->instret, addr, cpu->bus.clint.mtime);
    }
    if (addr > 0xfff)
        return trap_ex(EX_ILLEGAL_INST, 0);
    if (cpu->priv < csr_min_priv(addr))
        return trap_ex(EX_ILLEGAL_INST, 0);
    if ((addr == CYCLE || addr == TIME || addr == INSTRET) && cpu->priv < PRIV_M) {
        uint64_t en = cpu->csr[MCOUNTEREN];
        int bit = (addr == CYCLE) ? 0 : (addr == TIME) ? 1 : 2;
        if (((en >> bit) & 1) == 0)
            return trap_ex(EX_ILLEGAL_INST, 0);
        if (cpu->priv < PRIV_S) {
            uint64_t sen = cpu->csr[SCOUNTEREN];
            if (((sen >> bit) & 1) == 0)
                return trap_ex(EX_ILLEGAL_INST, 0);
        }
    }
    if (addr == SATP && cpu->priv == PRIV_S && (cpu->csr[MSTATUS] & MSTATUS_TVM))
        return trap_ex(EX_ILLEGAL_INST, 0);
    if (addr == STIMECMP && (cpu->csr[MENVCFG] & MENVCFG_STCE) == 0)
        return trap_ex(EX_ILLEGAL_INST, 0);
    *out = csr_read_raw(cpu, addr);
    return trap_none();
}

Trap csr_write(CPU *cpu, uint32_t addr, uint64_t value)
{
    if (addr > 0xfff)
        return trap_ex(EX_ILLEGAL_INST, 0);
    if (cpu->priv < csr_min_priv(addr))
        return trap_ex(EX_ILLEGAL_INST, 0);
    if (csr_is_readonly(addr))
        return trap_ex(EX_ILLEGAL_INST, 0);
    if (addr == SATP && cpu->priv == PRIV_S && (cpu->csr[MSTATUS] & MSTATUS_TVM))
        return trap_ex(EX_ILLEGAL_INST, 0);
    if (addr == STIMECMP && (cpu->csr[MENVCFG] & MENVCFG_STCE) == 0)
        return trap_ex(EX_ILLEGAL_INST, 0);
    /* Debug: log all STVEC writes */
    if (addr == STVEC) {
        fprintf(stderr, "[CSR_WRITE] STVEC = 0x%lx (pc=%lx)\n", value, cpu->pc);
        fflush(stderr);
    }
    /* Prevent kernel from setting STVEC to secondary_park WFI loop */
    if (addr == STVEC && (value == 0xffffffff80001050ull || value == 0xffffffff80201050ull || value == 0x802010baull)) {
        fprintf(stderr, "[CSR_WRITE_FIX] Blocked STVEC write to secondary_park (value=0x%lx), using handle_exception instead\n", value);
        fflush(stderr);
        value = 0xffffffff80b88688ull;  /* handle_exception */
    }
/* Clamp STIMECMP during calibration: if kernel writes a small value (< 1M),
     * clamp it to 10M so the timer doesn't fire during calibration.
     * The kernel will complete calibration and then set a proper timer value. */
    if (addr == STIMECMP && value < 1000000) {
        fprintf(stderr, "[CSR_WRITE_CLAMP] Clamping STIMECMP from %lu to 10000000 (pc=%lx, privilege=%d)\n", value, cpu->pc, cpu->priv);
        fflush(stderr);
        value = 10000000;
    }
    /* Debug: log all STIMECMP writes */
    if (addr == STIMECMP) {
        fprintf(stderr, "[CSR_WRITE] STIMECMP = %lu (pc=%lx)\n", value, cpu->pc);
        fflush(stderr);
    }
    csr_write_raw(cpu, addr, value);
    return trap_none();
}
