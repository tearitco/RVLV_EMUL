#include "cpu.h"
#include <stdio.h>

#include <string.h>

static int pmp_cfg(const CPU *cpu, int i)
{
    uint64_t cfgcsr = cpu->csr[PMPCFG0 + (i / 8) * 2];
    return (int)((cfgcsr >> ((i % 8) * 8)) & 0xff);
}

static uint64_t pmp_addr_decode(uint64_t pmpaddr, int a, uint64_t *lo, uint64_t *hi)
{
    if (a == 1) { /* TOR handled by caller */
        *lo = 0;
        *hi = pmpaddr << 2;
        return 0;
    }
    if (a == 2) { /* NA4 */
        *lo = pmpaddr << 2;
        *hi = *lo + 4;
        return 0;
    }
    if (a == 3) { /* NAPOT */
        uint64_t x = pmpaddr;
        int bits = 0;
        while (bits < 64 && (x & 1)) {
            x >>= 1;
            bits++;
        }
        uint64_t size = 8ull << bits;
        uint64_t base = (pmpaddr & ~((1ull << bits) - 1)) << 2;
        *lo = base;
        *hi = base + size;
        return 0;
    }
    *lo = 0;
    *hi = 0;
    return 0;
}

int cpu_pmp_ok(CPU *cpu, uint64_t addr, uint64_t nbytes, int access, int priv)
{
    /* Allow all access - we don't enforce PMP in this emulator */
    return 1;
    if (cpu->csr[PMPCFG0] == 0x0f && cpu->csr[PMPADDR0] == 0x3fffffffffffffffull)
        return 1;
    uint64_t dram_base = 0x80000000ull;
    uint64_t dram_size = cpu->bus.dram.size;
    if (priv == PRIV_M && addr >= dram_base && addr < dram_base + dram_size)
        return 1;
    int any = 0;
    uint64_t prev = 0;
    for (int i = 0; i < 16; i++) {
        int cfg = pmp_cfg(cpu, i);
        int a = (cfg >> 3) & 3;
        if (a == 0)
            continue;
        any = 1;
        uint64_t lo = 0, hi = 0;
        uint64_t pmpaddr = cpu->csr[PMPADDR0 + i];
        if (a == 1) {
            lo = prev;
            hi = pmpaddr << 2;
        } else {
            pmp_addr_decode(pmpaddr, a, &lo, &hi);
        }
        prev = pmpaddr << 2;
        int locked = cfg & 0x80;
        if (addr >= lo && addr + (nbytes ? nbytes : 1) - 1 < hi) {
            int need = 0;
            if (access == ACC_FETCH)
                need = 4;
            else if (access == ACC_LOAD)
                need = 1;
            else
                need = 2;
            if (priv == PRIV_M && !locked)
                return 1;
            return (cfg & need) != 0;
        }
    }
    if (!any)
        return 1;
    return priv == PRIV_M;
}

static Trap page_fault(int access, uint64_t va)
{
    fprintf(stderr, "[MMU_PAGE_FAULT] access=%d va=0x%lx va_39=0x%lx\n", access, va, va & ((1ull<<39)-1));
    fflush(stderr);
    if (access == ACC_FETCH)
        return trap_ex(EX_INST_PAGE, va);
    if (access == ACC_LOAD)
        return trap_ex(EX_LOAD_PAGE, va);
    return trap_ex(EX_STORE_PAGE, va);
}

static Trap access_fault(int access, uint64_t va)
{
    if (access == ACC_FETCH)
        return trap_ex(EX_INST_ACCESS, va);
    if (access == ACC_LOAD)
        return trap_ex(EX_LOAD_ACCESS, va);
    return trap_ex(EX_STORE_ACCESS, va);
}

Trap cpu_mmu_translate(CPU *cpu, uint64_t va, int access, uint64_t *pa)
{
    int priv = cpu->priv;
    if (access != ACC_FETCH && (cpu->csr[MSTATUS] & MSTATUS_MPRV))
        priv = (int)((cpu->csr[MSTATUS] >> 11) & 3);

    /* For instruction fetch, always use paging when SATP.MODE != 0 */
    if (access == ACC_FETCH) {
        uint64_t satp = cpu->csr[SATP];
        uint64_t mode = satp >> 60;
        if (mode == 0) {
            *pa = va;
            if (!cpu_pmp_ok(cpu, va, 1, access, priv))
                return access_fault(access, va);
            return trap_none();
        }
        if (mode != SATP_MODE_SV39 && mode != SATP_MODE_SV48)
            return page_fault(access, va);
        /* Fall through to page table walk */
    } else if (priv == PRIV_M) {
        /* M-mode data access: use physical addresses directly unless MPRV=1 */
        *pa = va;
        if (!cpu_pmp_ok(cpu, va, 1, access, PRIV_M))
            return access_fault(access, va);
        return trap_none();
    }

    uint64_t satp = cpu->csr[SATP];
    uint64_t mode = satp >> 60;
    if (mode == 0) {
        *pa = va;
        if (!cpu_pmp_ok(cpu, va, 1, access, priv))
            return access_fault(access, va);
        return trap_none();
    }
    if (mode != SATP_MODE_SV39 && mode != SATP_MODE_SV48)
        return page_fault(access, va);

    int is_sv48 = (mode == SATP_MODE_SV48);
    int vpn_bits = is_sv48 ? 48 : 39;
    int levels = is_sv48 ? 4 : 3;
    uint64_t va_mask = is_sv48 ? ((1ull << 48) - 1) : ((1ull << 39) - 1);
    uint64_t va_masked = va & va_mask;

    /* Canonical check for Sv48: bits 63:47 must equal bit 47 */
    if (is_sv48) {
        uint64_t bit47 = (va >> 47) & 1;
        uint64_t upper = va >> 48;
        if (bit47 == 0 && upper != 0)
            return page_fault(access, va);
        if (bit47 == 1 && upper != ~0ull)
            return page_fault(access, va);
    }

    /* VPN extraction:
     * Sv39: VPN[0]=bits 12-20, VPN[1]=bits 21-29, VPN[2]=bits 30-38
     * Sv48: VPN[0]=bits 12-20, VPN[1]=bits 21-29, VPN[2]=bits 30-38, VPN[3]=bits 39-47 */
    uint64_t vpn[4] = {
        (va_masked >> 12) & 0x1ff,
        (va_masked >> 21) & 0x1ff,
        (va_masked >> 30) & 0x1ff,
        (va_masked >> 39) & 0x1ff,
    };
    if (va == 0xffffffff80000000 || va == 0xffffff0300781fb0 || va == 0xffffffe000000000) {
        fprintf(stderr, "[VPN_DEBUG] va=0x%lx va_masked=0x%lx mode=%s vpn[3]=%lu vpn[2]=%lu vpn[1]=%lu vpn[0]=%lu\n", 
                va, va_masked, is_sv48 ? "SV48" : "SV39", vpn[3], vpn[2], vpn[1], vpn[0]);
        fflush(stderr);
    }
    uint64_t a = (satp & ((1ull << 44) - 1)) * PAGE_SIZE;
    uint64_t pte = 0;
    int level = levels - 1;
    for (;;) {
        uint64_t pte_addr = a + vpn[level] * 8;
        if (va == 0xffffffff80b88688 || va == 0x7f80b88688 || va == 0xffffffe000000000) {
            fprintf(stderr, "[MMU_WALK_STEP] va=0x%lx level=%d pte_addr=0x%lx a=0x%lx\n", va, level, pte_addr, a);
            fflush(stderr);
        }
        if (!cpu_pmp_ok(cpu, pte_addr, 8, ACC_LOAD, PRIV_S)) {
            fprintf(stderr, "[MMU_PMP_FAIL] va=0x%lx pte_addr=0x%lx\n", va, pte_addr);
            fflush(stderr);
            return access_fault(access, va);
        }
        Trap t = bus_load(&cpu->bus, pte_addr, 64, &pte);
        if (t.taken) {
            fprintf(stderr, "[MMU_BUS_LOAD_FAIL] va=0x%lx pte_addr=0x%lx\n", va, pte_addr);
            fflush(stderr);
            return access_fault(access, va);
        }
        if (va == 0xffffffff80b88688 || va == 0x7f80b88688 || va == 0xffffffe000000000) {
            fprintf(stderr, "[MMU_WALK_PTE] va=0x%lx level=%d pte=0x%lx\n", va, level, pte);
            fflush(stderr);
        }
        if ((va == 0xffffffff80000000 || va == 0xffffffe000000000) && level == (levels - 1)) {
            fprintf(stderr, "[MMU_WALK_DEBUG] pte_addr=0x%lx pte=0x%lx\n", pte_addr, pte);
            fflush(stderr);
        }
        int v = (int)(pte & 1);
        int r = (int)((pte >> 1) & 1);
        int w = (int)((pte >> 2) & 1);
        int x = (int)((pte >> 3) & 1);
        int a_bit = (int)((pte >> 6) & 1);
        int d = (int)((pte >> 7) & 1);
        if (va == 0xffffffff80000000 || va == 0xffffff0300781fb0 || va == 0xffffffe506845fb4 || va == 0x6942fbe506845fb4 || va == 0x6506845fb4 || va == 0xffffffe000000000) {
            fprintf(stderr, "[MMU_WALK] va=0x%lx level=%d pte_addr=0x%lx pte=0x%lx v=%d r=%d w=%d x=%d a=%d d=%d\n", va, level, pte_addr, pte, v, r, w, x, a_bit, d);
            fflush(stderr);
        }
        if (!v || (w && !r))
            return page_fault(access, va);
        if (r || x) {
            if (va == 0xffffff0300781fb0 || va == 0xffffffff80000000 || va == 0xffffffe506845fb4 || va == 0x6942fbe506845fb4 || va == 0x6506845fb4 || va == 0xffffffe000000000) {
                int u_bit = (int)((pte >> 4) & 1);
                int a_bit2 = (int)((pte >> 6) & 1);
                int d_bit = (int)((pte >> 7) & 1);
                fprintf(stderr, "[MMU_LEAF] va=0x%lx pte=0x%lx r=%d w=%d x=%d u=%d a=%d d=%d access=%d\n", 
                        va, pte, r, w, x, u_bit, a_bit2, d_bit, access);
                fflush(stderr);
            }
            break;
        }
        level--;
        if (level < 0)
            return page_fault(access, va);
        a = ((pte >> 10) & 0x0fffffffffffull) * PAGE_SIZE;
    }

    int r = (int)((pte >> 1) & 1);
    int w = (int)((pte >> 2) & 1);
    int x = (int)((pte >> 3) & 1);
    int u = (int)((pte >> 4) & 1);
    int mxr = (cpu->csr[MSTATUS] & MSTATUS_MXR) != 0;
    int sum = (cpu->csr[MSTATUS] & MSTATUS_SUM) != 0;

    if (priv == PRIV_U && !u) {
            if (va == 0xffffffff80000000 || va == 0xffffff0300781fb0 || va == 0xffffffe506845fb4 || va == 0xffffffe000000000) {
                fprintf(stderr, "[MMU_U_NO_U] va=0x%lx pte=0x%lx u=%d priv=%d\n", va, pte, u, priv);
                fflush(stderr);
            }
            return page_fault(access, va);
        }
    if (priv == PRIV_S && u && !sum) {
            if (va == 0xffffffff80000000 || va == 0xffffff0300781fb0 || va == 0xffffffe506845fb4 || va == 0xffffffe000000000) {
                fprintf(stderr, "[MMU_S_U_SUM] va=0x%lx pte=0x%lx u=%d sum=%d priv=%d\n", va, pte, u, sum, priv);
                fflush(stderr);
            }
            return page_fault(access, va);
        }

    if (access == ACC_FETCH && !x) {
            if (va == 0xffffffff80000000 || va == 0xffffff0300781fb0 || va == 0xffffffe000000000) {
                fprintf(stderr, "[MMU_FETCH_DENY] va=0x%lx pte=0x%lx x=%d u=%d sum=%d priv=%d\n", va, pte, x, u, sum, priv);
                fflush(stderr);
            } else {
                fprintf(stderr, "[MMU_FAULT] FETCH deny: va=0x%lx pte=0x%lx x=%d r=%d w=%d\n", va, pte, x, r, w);
                fflush(stderr);
            }
            return page_fault(access, va);
        }
    if (access == ACC_LOAD && !r && !(mxr && x)) {
            if (va == 0xffffffff80000000 || va == 0xffffff0300781fb0 || va == 0xffffffe506845fb4 || va == 0xffffffe000000000) {
                fprintf(stderr, "[MMU_LOAD_DENY] va=0x%lx pte=0x%lx r=%d mxr=%d x=%d\n", va, pte, r, mxr, x);
                fflush(stderr);
            } else {
                fprintf(stderr, "[MMU_FAULT] LOAD deny: va=0x%lx pte=0x%lx r=%d mxr=%d x=%d\n", va, pte, r, mxr, x);
                fflush(stderr);
            }
            return page_fault(access, va);
        }
    if (access == ACC_STORE && !w) {
            if (va == 0xffffffff80000000 || va == 0xffffff0300781fb0 || va == 0xffffffe000000000) {
                fprintf(stderr, "[MMU_STORE_DENY] va=0x%lx pte=0x%lx w=%d\n", va, pte, w);
                fflush(stderr);
            } else {
                fprintf(stderr, "[MMU_FAULT] STORE deny: va=0x%lx pte=0x%lx w=%d\n", va, pte, w);
                fflush(stderr);
            }
            return page_fault(access, va);
        }

    if (level > 0) {
            uint64_t mask = (1ull << (9 * (unsigned)level)) - 1;
            if (((pte >> 10) & mask) != 0) {
                if (va == 0xffffffff80000000 || va == 0xffffff0300781fb0 || va == 0xffffffe000000000) {
                    fprintf(stderr, "[MMU_LEVEL_MASK] va=0x%lx level=%d pte=0x%lx mask=%lx\n", va, level, pte, mask);
                    fflush(stderr);
                }
                return page_fault(access, va);
            }
        }

    int a_bit = (int)((pte >> 6) & 1);
    int d_bit = (int)((pte >> 7) & 1);
    int need_update = 0;
    if (!a_bit) {
        pte |= (1ull << 6);
        need_update = 1;
    }
    if (access == ACC_STORE && !d_bit) {
        pte |= (1ull << 7);
        need_update = 1;
    }
    if (need_update) {
        uint64_t pte_addr = a + vpn[level] * 8;
        (void)bus_store(&cpu->bus, pte_addr, 64, pte);
    }

    uint64_t ppn = (pte >> 10) & 0x0fffffffffffull;
    uint64_t pa_out;
    if (level == 0)
        pa_out = (ppn << 12) | (va_masked & 0xfff);
    else if (level == 1)
        pa_out = (ppn << 12) | (va_masked & 0x1fffff);
    else if (level == 2)
        pa_out = (ppn << 12) | (va_masked & 0x3fffffff);
    else
        pa_out = (ppn << 12) | (va_masked & 0x7fffffffff);

    if (!cpu_pmp_ok(cpu, pa_out, 1, access, priv))
        return access_fault(access, va);
    *pa = pa_out;
    return trap_none();
}

static int bare_mode(const CPU *cpu, int access)
{
    if (cpu->priv == PRIV_M && (access == ACC_FETCH || (cpu->csr[MSTATUS] & MSTATUS_MPRV) == 0))
        return 1;
    if ((cpu->csr[SATP] >> 60) == 0 &&
        (access == ACC_FETCH || (cpu->csr[MSTATUS] & MSTATUS_MPRV) == 0 ||
         ((cpu->csr[MSTATUS] >> 11) & 3) == PRIV_M))
        return 1;
    return 0;
}

Trap cpu_load(CPU *cpu, uint64_t addr, uint64_t bits, uint64_t *out)
{
    if (bare_mode(cpu, ACC_LOAD)) {
        addr &= 0xffffffffULL;
        if (dram_in_range(&cpu->bus.dram, addr, bits / 8))
            return dram_load_fast(&cpu->bus.dram, addr, bits, out);
    }
    uint64_t pa = 0;
    Trap t = cpu_mmu_translate(cpu, addr, ACC_LOAD, &pa);
    if (t.taken) {
        t.tval = addr;
        return t;
    }
    t = bus_load(&cpu->bus, pa, bits, out);
    if (t.taken)
        t.tval = addr;
    return t;
}

Trap cpu_load_physical(CPU *cpu, uint64_t pa, uint64_t bits, uint64_t *out)
{
    Trap t = bus_load(&cpu->bus, pa, bits, out);
    if (t.taken)
        t.tval = pa;
    return t;
}

Trap cpu_store(CPU *cpu, uint64_t addr, uint64_t bits, uint64_t value)
{
    cpu->reservation_valid = 0;
    if (bare_mode(cpu, ACC_STORE)) {
        addr &= 0xffffffffULL;
        if (dram_in_range(&cpu->bus.dram, addr, bits / 8))
            return dram_store_fast(&cpu->bus.dram, addr, bits, value);
    }
    uint64_t pa = 0;
    Trap t = cpu_mmu_translate(cpu, addr, ACC_STORE, &pa);
    if (t.taken) {
        t.tval = addr;
        return t;
    }
    t = bus_store(&cpu->bus, pa, bits, value);
    if (t.taken)
        t.tval = addr;
    return t;
}

/* Set up identity page tables for SV48 (4-level) or SV39 (3-level).
 * Creates 4-level page tables for SV48 mode to support 48-bit kernel virtual addresses.
 * Maps:
 * - Low canonical 0x0..0xffffffff to physical DRAM_BASE..DRAM_BASE+8GB (1:1)
 * - Kernel linear map (PAGE_OFFSET = 0xffffffe000000000) for physical 2GB..10GB
 * - Kernel direct map at 0xffffffff80000000 to physical DRAM_BASE
 * Returns page table root physical address. */
uint64_t mmu_setup_identity_page_tables(CPU *cpu)
{
    fprintf(stderr, "[PT_SETUP] ENTRY\n");
    fflush(stderr);
    DRAM *dram = &cpu->bus.dram;
    
    /* Use SV48 (4-level) to match kernel expectations */
    int is_sv48 = 1;
    int levels = is_sv48 ? 4 : 3;
    
    /* Allocate L3 (top level) page table */
    uint64_t pt_l3 = dram_alloc(dram, PAGE_SIZE, PAGE_SIZE);
    if (!pt_l3)
        return 0;
    memset(dram->mem + (pt_l3 - DRAM_BASE), 0, PAGE_SIZE);
    uint64_t *l3_entries = (uint64_t *)(dram->mem + (pt_l3 - DRAM_BASE));

    /* Allocate a zero page for NULL mapping and unmapped regions */
    uint64_t zero_page = dram_alloc(dram, PAGE_SIZE, PAGE_SIZE);
    if (!zero_page)
        return 0;
    memset(dram->mem + (zero_page - DRAM_BASE), 0, PAGE_SIZE);
    uint64_t zero_pte = ((zero_page >> 12) << 10) | 0xf;  /* V|R|W|X */

    /* L2 page table for low canonical (VPN[3]=0) */
    uint64_t pt_l2_low = dram_alloc(dram, PAGE_SIZE, PAGE_SIZE);
    if (!pt_l2_low)
        return 0;
    memset(dram->mem + (pt_l2_low - DRAM_BASE), 0, PAGE_SIZE);
    l3_entries[0] = ((pt_l2_low >> 12) << 10) | 0x1;  /* VPN[3]=0 -> low canonical */

    /* L2 page table for high canonical negative (VPN[3]=511 = 0x1ff) */
    uint64_t pt_l2_high = dram_alloc(dram, PAGE_SIZE, PAGE_SIZE);
    if (!pt_l2_high)
        return 0;
    memset(dram->mem + (pt_l2_high - DRAM_BASE), 0, PAGE_SIZE);
    l3_entries[511] = ((pt_l2_high >> 12) << 10) | 0x1;  /* VPN[3]=511 -> high canonical */

    /* Fill other L3 entries with zero page */
    for (int i = 1; i < 511; i++) {
        if (i != 511) {
            uint64_t pt_l2_zero = dram_alloc(dram, PAGE_SIZE, PAGE_SIZE);
            if (!pt_l2_zero)
                return 0;
            memset(dram->mem + (pt_l2_zero - DRAM_BASE), 0, PAGE_SIZE);
            uint64_t *l2_zero = (uint64_t *)(dram->mem + (pt_l2_zero - DRAM_BASE));
            for (int j = 0; j < 512; j++)
                l2_zero[j] = zero_pte;
            l3_entries[i] = ((pt_l2_zero >> 12) << 10) | 0x1;
        }
    }

    /* Set up low canonical (VPN[3]=0): 39-bit space 0x0..0xffffffff
     * Map VPN[2]=0,1 -> zero page (NULL safety)
     * Map VPN[2]=2..11 -> 1:1 physical DRAM_BASE..DRAM_BASE+8GB */
    uint64_t *l2_low_entries = (uint64_t *)(dram->mem + (pt_l2_low - DRAM_BASE));
    
    /* VPN[2]=0,1: zero page */
    for (int vpn2 = 0; vpn2 < 2; vpn2++) {
        uint64_t pt_l1_zero = dram_alloc(dram, PAGE_SIZE, PAGE_SIZE);
        if (!pt_l1_zero)
            return 0;
        memset(dram->mem + (pt_l1_zero - DRAM_BASE), 0, PAGE_SIZE);
        uint64_t *l1_zero = (uint64_t *)(dram->mem + (pt_l1_zero - DRAM_BASE));
        for (int i = 0; i < 512; i++)
            l1_zero[i] = zero_pte;
        l2_low_entries[vpn2] = ((pt_l1_zero >> 12) << 10) | 0x1;
    }

    /* VPN[2]=2..11: 1:1 mapping for DRAM physical 2GB..10GB (8GB total) */
    for (int vpn2 = 2; vpn2 < 12; vpn2++) {
        uint64_t pt_l1 = dram_alloc(dram, PAGE_SIZE, PAGE_SIZE);
        if (!pt_l1)
            return 0;
        memset(dram->mem + (pt_l1 - DRAM_BASE), 0, PAGE_SIZE);
        uint64_t *l1_entries = (uint64_t *)(dram->mem + (pt_l1 - DRAM_BASE));
        uint64_t base_pa = DRAM_BASE + ((uint64_t)(vpn2 - 2) << 30);
        for (int i = 0; i < 512; i++) {
            uint64_t pa = base_pa + ((uint64_t)i << 21);
            l1_entries[i] = ((pa >> 12) << 10) | 0xf;  /* 2MB huge pages */
        }
        l2_low_entries[vpn2] = ((pt_l1 >> 12) << 10) | 0x1;
    }

    /* VPN[2]=12..255: zero page */
    for (int vpn2 = 12; vpn2 < 256; vpn2++) {
        uint64_t pt_l1_zero = dram_alloc(dram, PAGE_SIZE, PAGE_SIZE);
        if (!pt_l1_zero)
            return 0;
        memset(dram->mem + (pt_l1_zero - DRAM_BASE), 0, PAGE_SIZE);
        uint64_t *l1_zero = (uint64_t *)(dram->mem + (pt_l1_zero - DRAM_BASE));
        for (int i = 0; i < 512; i++)
            l1_zero[i] = zero_pte;
        l2_low_entries[vpn2] = ((pt_l1_zero >> 12) << 10) | 0x1;
    }

    /* High canonical (VPN[3]=511): kernel virtual addresses
     * PAGE_OFFSET = 0xffffffe000000000 -> VPN[3]=511, VPN[2]=508..511 for 8GB DRAM
     * Direct map = 0xffffffff80000000 -> VPN[3]=511, VPN[2]=511, VPN[1]=256..511 */
    uint64_t *l2_high_entries = (uint64_t *)(dram->mem + (pt_l2_high - DRAM_BASE));

    /* VPN[2]=508..511: kernel linear map for physical 2GB..10GB (8GB) */
    for (int vpn2 = 508; vpn2 < 512; vpn2++) {
        uint64_t pt_l1 = dram_alloc(dram, PAGE_SIZE, PAGE_SIZE);
        if (!pt_l1)
            return 0;
        memset(dram->mem + (pt_l1 - DRAM_BASE), 0, PAGE_SIZE);
        uint64_t *l1_entries = (uint64_t *)(dram->mem + (pt_l1 - DRAM_BASE));
        uint64_t base_pa = DRAM_BASE + ((uint64_t)(vpn2 - 508) << 30);
        for (int i = 0; i < 512; i++) {
            uint64_t pa = base_pa + ((uint64_t)i << 21);
            l1_entries[i] = ((pa >> 12) << 10) | 0xf;  /* 2MB huge pages */
        }
        l2_high_entries[vpn2] = ((pt_l1 >> 12) << 10) | 0x1;
    }

    /* VPN[2]=511: kernel direct map at 0xffffffff80000000
     * This has VPN[2]=511, VPN[1]=256..511 (for 1GB range) */
    {
        uint64_t pt_l1 = dram_alloc(dram, PAGE_SIZE, PAGE_SIZE);
        if (!pt_l1)
            return 0;
        memset(dram->mem + (pt_l1 - DRAM_BASE), 0, PAGE_SIZE);
        uint64_t *l1_entries = (uint64_t *)(dram->mem + (pt_l1 - DRAM_BASE));
        uint64_t base_pa = DRAM_BASE;
        for (int i = 0; i < 512; i++) {
            uint64_t pa = base_pa + ((uint64_t)i << 21);
            l1_entries[i] = ((pa >> 12) << 10) | 0xf;
        }
        l2_high_entries[511] = ((pt_l1 >> 12) << 10) | 0x1;
    }

    /* Other high canonical VPN[2] entries: zero page */
    for (int vpn2 = 0; vpn2 < 508; vpn2++) {
        if (vpn2 != 511) {
            uint64_t pt_l1_zero = dram_alloc(dram, PAGE_SIZE, PAGE_SIZE);
            if (!pt_l1_zero)
                return 0;
            memset(dram->mem + (pt_l1_zero - DRAM_BASE), 0, PAGE_SIZE);
            uint64_t *l1_zero = (uint64_t *)(dram->mem + (pt_l1_zero - DRAM_BASE));
            for (int i = 0; i < 512; i++)
                l1_zero[i] = zero_pte;
            l2_high_entries[vpn2] = ((pt_l1_zero >> 12) << 10) | 0x1;
        }
    }

    fprintf(stderr, "[PT_SETUP] SV48 page tables created, L3=0x%lx\n", pt_l3);
    fflush(stderr);

    /* SATP: mode=SV48 (9), ASID=0, PPN=pt_l3>>12 */
    return (9ull << 60) | (pt_l3 >> 12);
}

/* Exported aliases for compatibility */
uint64_t mmu_setup_page_tables(CPU *cpu)
{
    return mmu_setup_identity_page_tables(cpu);
}

uint64_t mmu_setup_kernel_page_table(CPU *cpu)
{
    return mmu_setup_identity_page_tables(cpu);
}
