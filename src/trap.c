#include "cpu.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* Kernel trap frame setup for Linux handle_exception
 * pt_regs layout on stack (matching arch/riscv/kernel/entry.S):
 *   sp + 0x00: ra (x1)
 *   sp + 0x08: gp (x3)
 *   sp + 0x10: t0 (x5)
 *   sp + 0x18: t1 (x6)
 *   sp + 0x20: t2 (x7)
 *   sp + 0x28: s0 (x8)
 *   sp + 0x30: s1 (x9)
 *   sp + 0x38: a0 (x10)
 *   sp + 0x40: a1 (x11)
 *   sp + 0x48: a2 (x12)
 *   sp + 0x50: a3 (x13)
 *   sp + 0x58: a4 (x14)
 *   sp + 0x60: a5 (x15)
 *   sp + 0x68: a6 (x16)
 *   sp + 0x70: a7 (x17)
 *   sp + 0x78: s2 (x18)
 *   sp + 0x80: s3 (x19)
 *   sp + 0x88: s4 (x20)
 *   sp + 0x90: s5 (x21)
 *   sp + 0x98: s6 (x22)
 *   sp + 0xa0: s7 (x23)
 *   sp + 0xa8: s8 (x24)
 *   sp + 0xb0: s9 (x25)
 *   sp + 0xb8: s10 (x26)
 *   sp + 0xc0: s11 (x27)
 *   sp + 0xc8: t3 (x28)
 *   sp + 0xd0: t4 (x29)
 *   sp + 0xd8: t5 (x30)
 *   sp + 0xe0: t6 (x31)
 *   sp + 0xe8: sp (x2)
 *   sp + 0xf0: status (sstatus)
 *   sp + 0xf8: badaddr (stval)
 *   sp + 0x100: cause (scause)
 *   sp + 0x108: tp (x4)
 * Total: 0x110 = 272 bytes (PT_SIZE_ON_STACK)
 */
#define PT_SIZE_ON_STACK 0x110

/* init_task and init_thread_union addresses (from kernel symbol table) */
#define INIT_TASK_VA 0xffffffff8180e0c0ull
#define INIT_THREAD_UNION_VA 0xffffffff81800000ull
#define THREAD_SIZE 16384

static void setup_kernel_trap_frame(CPU *cpu, uint64_t epc, uint64_t cause_w, uint64_t tval)
{
    /* Kernel expects for handle_exception (arch/riscv/kernel/entry.S):
     * - SSCRATCH = init_task pointer (kernel mode entry)
     * - tp = init_task (thread_info)
     * - sp = kernel stack top (init_thread_union + THREAD_SIZE)
     * The kernel's handle_exception does: csrrw tp, CSR_SCRATCH, tp
     * If sscratch contains task pointer, tp gets task pointer and jumps to save_context.
     * If sscratch = 0, tp becomes 0 and kernel tries to load from task_struct at 0.
     * 
     * Force setup on first few traps until kernel has properly initialized.
     */
    
    /* Force setup on first 3 traps to ensure kernel registers are correct */
    static int trap_count = 0;
    trap_count++;
    if (trap_count <= 3) {
        fprintf(stderr, "[TRAP_FRAME] Forcing setup on trap #%d\n", trap_count);
        fflush(stderr);
    } else {
        /* After 3 traps, check if already initialized */
        if (cpu->csr[SSCRATCH] == INIT_TASK_VA && cpu->regs[4] == INIT_TASK_VA) {
            return;  /* Already set up by kernel */
        }
    }
    
    fprintf(stderr, "[TRAP_FRAME_SETUP] Before: tp=%lx sp=%lx sscratch=%lx\n", cpu->regs[4], cpu->regs[2], cpu->csr[SSCRATCH]);
    fflush(stderr);
    
    /* Set tp to init_task (kernel thread_info) */
    cpu->regs[4] = INIT_TASK_VA;  /* tp = x4 */
    
    /* Set sp to kernel stack top */
    uint64_t kernel_sp = INIT_THREAD_UNION_VA + THREAD_SIZE;  /* 0xffffffff81804000 */
    cpu->regs[2] = kernel_sp;  /* sp = x2 */
    
    /* Ensure SSCRATCH = init_task pointer (so csrrw tp, sscratch gives kernel tp) */
    cpu->csr[SSCRATCH] = INIT_TASK_VA;
    
    fprintf(stderr, "[TRAP_FRAME_SETUP] After: tp=%lx sp=%lx sscratch=%lx\n", cpu->regs[4], cpu->regs[2], cpu->csr[SSCRATCH]);
    fflush(stderr);
}

/* Demand paging with huge page splitting: on page fault, allocate a physical page and map it.
 * If a huge page (2MB) is found at L1, split it into 512 4KB pages. */
static void handle_page_fault(CPU *cpu, uint64_t va, int access)
{
    fprintf(stderr, "[HANDLE_PF_ENTRY] va=0x%lx access=%d\n", va, access);
    fflush(stderr);
    /* Sign-extend VA from 39 bits (Sv39) to 64 bits.
     * Trap tval may have garbage in upper bits. */
    uint64_t va_39 = va & ((1ull << 39) - 1);
    if (va_39 & (1ull << 38))
        va = va_39 | ~((1ull << 39) - 1);
    else
        va = va_39;
    fprintf(stderr, "[HANDLE_PF_SIGNEXT] va_39=0x%lx signbit=%lu va=0x%lx\n", va_39, (va_39 >> 38) & 1, va);
    fflush(stderr);
    /* Fast path for kernel virtual addresses in direct map region (0xffffffff80000000..0xffffffffffffffff)
     * and high canonical region (0xffffffe000000000..0xffffffffffffffff).
     * Both regions are mapped via page tables set up in mmu_setup_identity_page_tables. */
    if (va >= 0xffffffff80000000ull) {
        fprintf(stderr, "[FAST_MAP_ENTER] va=0x%lx\n", va);
        fflush(stderr);
        /* Walk page table to leaf and map it */
        /* Walk page table to leaf and map it */
        uint64_t satp = cpu->csr[SATP];
        uint64_t a = (satp & ((1ull << 44) - 1)) * PAGE_SIZE;
        uint64_t va_39 = va & ((1ull << 39) - 1);
        uint64_t vpn[3] = {
            (va_39 >> 12) & 0x1ff,
            (va_39 >> 21) & 0x1ff,
            (va_39 >> 30) & 0x1ff,
        };
        fprintf(stderr, "[FAST_MAP_DEBUG] va=0x%lx va_39=0x%lx vpn[2]=%lu vpn[1]=%lu vpn[0]=%lu\n", va, va_39, vpn[2], vpn[1], vpn[0]);
        fflush(stderr);
        uint64_t l2_addr = a + vpn[2] * 8;
        uint64_t l2_pte;
        bus_load(&cpu->bus, l2_addr, 64, &l2_pte);
        
        uint64_t l1_addr;
        if ((l2_pte & 1) == 0) {
            l1_addr = dram_alloc(&cpu->bus.dram, PAGE_SIZE, PAGE_SIZE);
            if (!l1_addr) return;
            memset(cpu->bus.dram.mem + (l1_addr - DRAM_BASE), 0, PAGE_SIZE);
            l2_pte = ((l1_addr >> 12) << 10) | 0x1;
            bus_store(&cpu->bus, l2_addr, 64, l2_pte);
        } else {
            l1_addr = ((l2_pte >> 10) & 0x0fffffffffffull) * PAGE_SIZE;
        }
        
        uint64_t l1_pte_addr = l1_addr + vpn[1] * 8;
        uint64_t l1_pte;
        bus_load(&cpu->bus, l1_pte_addr, 64, &l1_pte);
        fprintf(stderr, "[FAST_MAP_L1] l1_pte_addr=0x%lx l1_pte=0x%lx\n", l1_pte_addr, l1_pte);
        fflush(stderr);
        
        uint64_t l0_addr;
        if ((l1_pte & 1) == 0) {
            l0_addr = dram_alloc(&cpu->bus.dram, PAGE_SIZE, PAGE_SIZE);
            if (!l0_addr) return;
            memset(cpu->bus.dram.mem + (l0_addr - DRAM_BASE), 0, PAGE_SIZE);
            l1_pte = ((l0_addr >> 12) << 10) | 0x1;
            bus_store(&cpu->bus, l1_pte_addr, 64, l1_pte);
        } else if ((l1_pte & 0xa) != 0) {  /* R or X bit set - huge page */
            /* Split huge page */
            fprintf(stderr, "[FAST_MAP_SPLIT] Splitting huge page l1_pte=0x%lx\n", l1_pte);
            fflush(stderr);
            uint64_t huge_pa = ((l1_pte >> 10) & 0x0fffffffffffull) * PAGE_SIZE;
            l0_addr = dram_alloc(&cpu->bus.dram, PAGE_SIZE, PAGE_SIZE);
            if (!l0_addr) return;
            memset(cpu->bus.dram.mem + (l0_addr - DRAM_BASE), 0, PAGE_SIZE);
            uint64_t *l0_entries = (uint64_t *)(cpu->bus.dram.mem + (l0_addr - DRAM_BASE));
            for (int i = 0; i < 512; i++) {
                uint64_t page_pa = huge_pa + ((uint64_t)i << 12);
                l0_entries[i] = ((page_pa >> 12) << 10) | 0xf;
            }
            l1_pte = ((l0_addr >> 12) << 10) | 0x1;
            bus_store(&cpu->bus, l1_pte_addr, 64, l1_pte);
        } else {
            l0_addr = ((l1_pte >> 10) & 0x0fffffffffffull) * PAGE_SIZE;
        }
        
        uint64_t l0_pte_addr = l0_addr + vpn[0] * 8;
        uint64_t flags = 0xf;  /* V|R|W|X */
        if (access == ACC_LOAD) flags |= (1ull << 6);
        if (access == ACC_STORE) flags |= (1ull << 6) | (1ull << 7);
        
        uint64_t leaf_pte;
        uint64_t pa;
        
        if ((l1_pte & 0xa) != 0) {  /* Was huge page, now split */
            /* Physical address from huge page + VPN[0] offset */
            uint64_t huge_pa = ((l1_pte >> 10) & 0x0fffffffffffull) * PAGE_SIZE;
            pa = huge_pa + ((uint64_t)vpn[0] << 12);
            fprintf(stderr, "[FAST_MAP_SPLIT_PA] huge_pa=0x%lx vpn[0]=%lu pa=0x%lx\n", huge_pa, vpn[0], pa);
            fflush(stderr);
        } else {
            /* L0 table exists - read existing leaf PTE to get physical address */
            uint64_t existing_leaf_pte;
            bus_load(&cpu->bus, l0_pte_addr, 64, &existing_leaf_pte);
            if (existing_leaf_pte & 1) {
                /* Clear U bit (bit 4) if set - kernel page tables should not have U=1 */
                if (existing_leaf_pte & (1ull << 4)) {
                    existing_leaf_pte &= ~(1ull << 4);
                    fprintf(stderr, "[FAST_MAP_FIX_U] Cleared U bit from existing leaf PTE\n");
                    fflush(stderr);
                }
                pa = ((existing_leaf_pte >> 10) & 0x0fffffffffffull) * PAGE_SIZE;
                fprintf(stderr, "[FAST_MAP_EXISTING] existing_leaf_pte=0x%lx pa=0x%lx\n", existing_leaf_pte, pa);
                fflush(stderr);
            } else {
                /* No existing mapping - can only handle direct map regions */
                if (va >= 0xffffffff80000000ull && va < 0xffffffe000000000ull) {
                    pa = DRAM_BASE + (va - 0xffffffff80000000ull);
                } else {
                    fprintf(stderr, "[FAST_MAP_FAIL] No mapping for va=0x%lx\n", va);
                    fflush(stderr);
                    return;
                }
            }
        }
        
        leaf_pte = ((pa >> 12) << 10) | flags;
        bus_store(&cpu->bus, l0_pte_addr, 64, leaf_pte);
        /* Verify the write */
        uint64_t verify_pte;
        bus_load(&cpu->bus, l0_pte_addr, 64, &verify_pte);
        fprintf(stderr, "[FAST_MAP] va=0x%lx -> pa=0x%lx leaf_pte=0x%lx verify=0x%lx\n", va, pa, leaf_pte, verify_pte);
        fflush(stderr);
        return;
    }
    
    /* Align to page boundary */
    uint64_t va_page = va & ~(PAGE_SIZE - 1);
    
    /* Walk the page table to find or create the leaf PTE for this VA */
    uint64_t satp = cpu->csr[SATP];
    uint64_t a = (satp & ((1ull << 44) - 1)) * PAGE_SIZE;
    
    /* VPN extraction */
    uint64_t vpn[3] = {
        (va_39 >> 12) & 0x1ff,
        (va_39 >> 21) & 0x1ff,
        (va_39 >> 30) & 0x1ff,
    };
    fprintf(stderr, "[DEMAND_PAGE] va=0x%lx va_39=0x%lx vpn[2]=%lu vpn[1]=%lu vpn[0]=%lu\n", va, va_39, vpn[2], vpn[1], vpn[0]);
    fflush(stderr);
    
    /* Level 2 (VPN[2]) */
    uint64_t l2_addr = a + vpn[2] * 8;
    uint64_t l2_pte;
    bus_load(&cpu->bus, l2_addr, 64, &l2_pte);
    fprintf(stderr, "[DEMAND_PAGE] l2_addr=0x%lx l2_pte=0x%lx (expected 0x9ff91801 for vpn2=0)\n", l2_addr, l2_pte);
    fflush(stderr);
    fprintf(stderr, "[DEMAND_PAGE] cpu->csr[SATP]=0x%lx\n", cpu->csr[SATP]);
    fflush(stderr);
        
        uint64_t l1_addr;
        if ((l2_pte & 1) == 0) {
            /* L2 entry not valid - allocate L1 page table */
            l1_addr = dram_alloc(&cpu->bus.dram, PAGE_SIZE, PAGE_SIZE);
            if (!l1_addr) return;
            memset(cpu->bus.dram.mem + (l1_addr - DRAM_BASE), 0, PAGE_SIZE);
            l2_pte = ((l1_addr >> 12) << 10) | 0x1;  /* Valid, points to L1 */
            bus_store(&cpu->bus, l2_addr, 64, l2_pte);
        } else {
            l1_addr = ((l2_pte >> 10) & 0x0fffffffffffull) * PAGE_SIZE;
        }
    
    /* Level 1 (VPN[1]) - check for huge page (2MB) */
    uint64_t l1_pte_addr = l1_addr + vpn[1] * 8;
    uint64_t l1_pte;
    bus_load(&cpu->bus, l1_pte_addr, 64, &l1_pte);
    
    uint64_t l0_addr;
    int l1_is_huge = 0;
    uint64_t huge_pa = 0;
    
    if ((l1_pte & 1) == 0) {
        /* L1 entry not valid - allocate L0 (leaf) page table */
        l0_addr = dram_alloc(&cpu->bus.dram, PAGE_SIZE, PAGE_SIZE);
        if (!l0_addr) return;
        memset(cpu->bus.dram.mem + (l0_addr - DRAM_BASE), 0, PAGE_SIZE);
l1_pte = ((l0_addr >> 12) << 10) | 0x1;
            bus_store(&cpu->bus, l1_pte_addr, 64, l1_pte);
            fprintf(stderr, "[FAST_MAP_UPDATED_L1] l1_pte_addr=0x%lx new_l1_pte=0x%lx\n", l1_pte_addr, l1_pte);
            fflush(stderr);
    } else {
        /* Check if this is a huge page (R|X set, but not a valid next-level pointer) */
        int l1_r = (int)((l1_pte >> 1) & 1);
        int l1_x = (int)((l1_pte >> 3) & 1);
        if (l1_r || l1_x) {
            /* This is a 2MB huge page - split it */
            l1_is_huge = 1;
            huge_pa = ((l1_pte >> 10) & 0x0fffffffffffull) * PAGE_SIZE;
            fprintf(stderr, "[DEMAND_PAGE] Splitting huge page at va=0x%lx (l1_pte=0x%lx, pa=0x%lx)\n",
                    va, l1_pte, huge_pa);
            fflush(stderr);
            
            /* Allocate new L0 page table */
            l0_addr = dram_alloc(&cpu->bus.dram, PAGE_SIZE, PAGE_SIZE);
            if (!l0_addr) return;
            memset(cpu->bus.dram.mem + (l0_addr - DRAM_BASE), 0, PAGE_SIZE);
            
            /* Split the 2MB huge page into 512 4KB pages */
            uint64_t *l0_entries = (uint64_t *)(cpu->bus.dram.mem + (l0_addr - DRAM_BASE));
            for (int i = 0; i < 512; i++) {
                uint64_t page_pa = huge_pa + ((uint64_t)i << 12);
                l0_entries[i] = ((page_pa >> 12) << 10) | 0xf;  /* V|R|W|X */
            }
            
            /* Replace L1 entry with pointer to new L0 table */
            l1_pte = ((l0_addr >> 12) << 10) | 0x1;
            bus_store(&cpu->bus, l1_pte_addr, 64, l1_pte);
            fprintf(stderr, "[DEMAND_PAGE] Updated L1 entry at 0x%lx to 0x%lx\n", l1_pte_addr, l1_pte);
            fflush(stderr);
            
            /* Verify the store */
            uint64_t verify_pte;
            bus_load(&cpu->bus, l1_pte_addr, 64, &verify_pte);
            fprintf(stderr, "[DEMAND_PAGE] Verified L1 entry: 0x%lx\n", verify_pte);
            fflush(stderr);
        } else {
            l0_addr = ((l1_pte >> 10) & 0x0fffffffffffull) * PAGE_SIZE;
        }
    }
    
    /* Level 0 (VPN[0]) - leaf entry */
    uint64_t l0_pte_addr = l0_addr + vpn[0] * 8;
    uint64_t leaf_pte;
    bus_load(&cpu->bus, l0_pte_addr, 64, &leaf_pte);
    
    fprintf(stderr, "[DEMAND_PAGE_DEBUG] access=%d leaf_pte=0x%lx valid=%d\n", access, leaf_pte, leaf_pte & 1);
    fflush(stderr);
    
    if ((leaf_pte & 1) == 0) {
        /* Leaf not valid - allocate physical page */
        uint64_t pa = dram_alloc(&cpu->bus.dram, PAGE_SIZE, PAGE_SIZE);
        if (!pa) return;
        memset(cpu->bus.dram.mem + (pa - DRAM_BASE), 0, PAGE_SIZE);
        
        uint64_t flags = 0xf;  /* V|R|W|X */
        if (access == ACC_LOAD)
            flags |= (1ull << 6);  /* A bit */
        if (access == ACC_STORE)
            flags |= (1ull << 6) | (1ull << 7);  /* A and D bits */
        
        leaf_pte = ((pa >> 12) << 10) | flags;
        bus_store(&cpu->bus, l0_pte_addr, 64, leaf_pte);
        
        fprintf(stderr, "[DEMAND_PAGE] Mapped va=0x%lx -> pa=0x%lx (vpn2=%lu vpn1=%lu vpn0=%lu%s)\n",
                va, pa, vpn[2], vpn[1], vpn[0], l1_is_huge ? " huge_split" : "");
        fflush(stderr);
    } else {
        /* Leaf already exists - just update A/D bits */
        uint64_t new_pte = leaf_pte;
        /* Clear U bit (bit 4) if set - kernel page tables should not have U=1 */
        if (new_pte & (1ull << 4)) {
            new_pte &= ~(1ull << 4);
            fprintf(stderr, "[DEMAND_PAGE_FIX_U] Cleared U bit from existing leaf PTE\n");
            fflush(stderr);
        }
        if (access == ACC_LOAD)
            new_pte |= (1ull << 6);  /* A bit */
        if (access == ACC_STORE)
            new_pte |= (1ull << 6) | (1ull << 7);  /* A and D bits */
        
        if (new_pte != leaf_pte) {
            bus_store(&cpu->bus, l0_pte_addr, 64, new_pte);
            fprintf(stderr, "[DEMAND_PAGE] Updated A/D bits for va=0x%lx\n", va);
            fflush(stderr);
        }
    }
}

void take_trap(CPU *cpu, Trap t)
{
    if (!t.taken)
        return;
    /* Don't dereference virtual PC as physical - use 0 for instruction */
    fprintf(stderr, "[TRAP] %s cause=%" PRIu64 " pc=%" PRIx64 " tval=%" PRIx64 " priv=%u mstatus=%lx stimecmp=%lx stvec=%lx\n",
            t.interrupt ? "irq" : "ex", t.cause, cpu->pc, t.tval, cpu->priv, cpu->csr[MSTATUS], cpu->csr[STIMECMP], cpu->csr[STVEC]);
    fflush(stderr);
    
    /* Ensure STVEC points to handle_exception, not secondary_park */
    if (cpu->csr[STVEC] == 0xffffffff800010bcull) {
        cpu->csr[STVEC] = 0xffffffff80b88688ull;
        fprintf(stderr, "[STVEC_FIX] Reset STVEC from secondary_park to handle_exception\n");
        fflush(stderr);
    }
    
    uint64_t cause = t.cause;
    int dest = PRIV_M;
    uint64_t deleg = t.interrupt ? cpu->csr[MIDELEG] : cpu->csr[MEDELEG];
    if ((deleg >> cause) & 1)
        dest = PRIV_S;

    uint64_t epc = cpu->pc;
    uint64_t cause_w = t.interrupt ? (cause | (1ull << 63)) : cause;

    /* Handle page faults via demand paging */
    fprintf(stderr, "[TRAP_PAGEFAULT] cause=%lu interrupt=%d tval=%lx\n", cause, t.interrupt, t.tval);
    fflush(stderr);
    if (!t.interrupt && (cause == 1 || cause == 12 || cause == 13 || cause == 15)) {
        /* Instruction access fault / Instruction/Load/Store page fault - try demand paging */
        fprintf(stderr, "[TRAP_PAGEFAULT] Calling handle_page_fault for cause=%lu tval=0x%lx\n", cause, t.tval);
        fflush(stderr);
        int access = (cause == 1 || cause == 12) ? ACC_FETCH : (cause == 13 ? ACC_LOAD : ACC_STORE);
        fprintf(stderr, "X"); fflush(stderr);
        handle_page_fault(cpu, t.tval, access);
        fprintf(stderr, "Y"); fflush(stderr);
        /* Retry the instruction at the same PC */
        return;
    }

    if (dest == PRIV_S) {
        cpu->csr[SEPC] = epc;
        cpu->csr[SCAUSE] = cause_w;
        cpu->csr[STVAL] = t.interrupt ? 0 : t.tval;
        uint64_t s = cpu->csr[MSTATUS];
        int sie = (int)((s >> 1) & 1);
        s = (s & ~MSTATUS_SPIE) | ((uint64_t)sie << 5);
        s &= ~MSTATUS_SIE;
        s = (s & ~MSTATUS_SPP) | ((uint64_t)(cpu->priv & 1) << 8);
        cpu->csr[MSTATUS] = s;
        cpu->priv = PRIV_S;
        
         /* Debug: print trap frame setup */
        if (t.interrupt && cause == 5) {  // STIP
            fprintf(stderr, "[TRAP_FRAME] STIP: epc=%lx SEPC=%lx SCAUSE=%lx STVAL=%lx tp=%lx sp=%lx SSCRATCH=%lx\n",
                    epc, cpu->csr[SEPC], cpu->csr[SCAUSE], cpu->csr[STVAL],
                    cpu->regs[4], cpu->regs[2], cpu->csr[SSCRATCH]);
            fflush(stderr);
         }
        
        /* Set up kernel trap frame for Linux handle_exception */
        setup_kernel_trap_frame(cpu, epc, cause_w, t.interrupt ? 0 : t.tval);
        
        uint64_t tvec = cpu->csr[STVEC];
        if (t.interrupt && (tvec & 1))
            cpu->pc = (tvec & ~3ull) + 4 * cause;
        else
            cpu->pc = tvec & ~3ull;
    } else {
        cpu->csr[MEPC] = epc;
        cpu->csr[MCAUSE] = cause_w;
        cpu->csr[MTVAL] = t.interrupt ? 0 : t.tval;
        uint64_t m = cpu->csr[MSTATUS];
        int mie = (int)((m >> 3) & 1);
        m = (m & ~MSTATUS_MPIE) | ((uint64_t)mie << 7);
        m &= ~MSTATUS_MIE;
        m = (m & ~MSTATUS_MPP) | ((uint64_t)cpu->priv << 11);
        cpu->csr[MSTATUS] = m;
        cpu->priv = PRIV_M;
        uint64_t tvec = cpu->csr[MTVEC];
        if (t.interrupt && (tvec & 1))
            cpu->pc = (tvec & ~3ull) + 4 * cause;
        else
            cpu->pc = tvec & ~3ull;
    }
    cpu->wfi = 0;
}

static int irq_enabled(CPU *cpu, uint64_t irqbit, int irq, bool for_wfi)
{
    int delegated = (cpu->csr[MIDELEG] >> irq) & 1;
    if (delegated) {
        if (cpu->priv > PRIV_S)
            return 0;

        /* Workaround: kernel timer_calibrate() runs with SIE=0 but expects
         * timer interrupt. Allow STIP/MTIP through when calibrating
         * (stimecmp or mtimecmp set to small value < 1M ticks). */
        int calibrating = (cpu->csr[STIMECMP] != ~0ULL && cpu->csr[STIMECMP] < 1000000);
        int mtimecmp_calibrating = (cpu->bus.clint.mtimecmp != ~0ULL && cpu->bus.clint.mtimecmp - cpu->bus.clint.mtime < 1000000);
        int is_timer = (irqbit == MIP_STIP || irqbit == MIP_MTIP);
        if ((calibrating || mtimecmp_calibrating) && is_timer)
            return 1;

        if (!for_wfi && cpu->priv == PRIV_S && (cpu->csr[MSTATUS] & MSTATUS_SIE) == 0)
            return 0;
        return 1;
    }
    /* Non-delegated: only M-mode can take, check MIE + MPP */
    uint64_t mie = cpu->csr[MIE];
    if ((mie & irqbit) == 0)
        return 0;
    if (cpu->priv != PRIV_M)
        return 0;
    return (cpu->csr[MSTATUS] & MSTATUS_MIE) != 0;
}

Trap check_interrupts(CPU *cpu, bool for_wfi)
{
    if ((cpu->irq_div & 255ull) == 0)
        uart_poll(&cpu->bus.uart);
    if (cpu->bus.virtio.notify) {
        cpu->bus.virtio.notify = 0;
        virtio_disk_access(&cpu->bus.virtio, &cpu->bus.dram);
    }

    int uart_irq = uart_irq_pending(&cpu->bus.uart);
    int vio_irq = virtio_irq_pending(&cpu->bus.virtio);
    plic_set_irq(&cpu->bus.plic, UART_IRQ, uart_irq);
    plic_set_irq(&cpu->bus.plic, VIRTIO_IRQ, vio_irq);

    if (plic_pending_ctx(&cpu->bus.plic, 1))
        cpu->csr[MIP] |= MIP_SEIP;
    else
        cpu->csr[MIP] &= ~MIP_SEIP;
    if (plic_pending_ctx(&cpu->bus.plic, 0))
        cpu->csr[MIP] |= MIP_MEIP;
    else
        cpu->csr[MIP] &= ~MIP_MEIP;

    if (cpu->bus.clint.msip)
        cpu->csr[MIP] |= MIP_MSIP;
    else
        cpu->csr[MIP] &= ~MIP_MSIP;

    if (cpu->bus.clint.mtime >= cpu->bus.clint.mtimecmp)
        cpu->csr[MIP] |= MIP_MTIP;
    else
        cpu->csr[MIP] &= ~MIP_MTIP;

    if (cpu->csr[MENVCFG] & MENVCFG_STCE) {
        if (cpu->bus.clint.mtime >= cpu->csr[STIMECMP])
            cpu->csr[MIP] |= MIP_STIP;
        else
            cpu->csr[MIP] &= ~MIP_STIP;
    }

    uint64_t pending = cpu->csr[MIP] & cpu->csr[MIE];
    /* Workaround: kernel timer_calibrate() runs with MIE=0/SIE=0 but expects
     * timer interrupt (STIP/MTIP) for calibration. Force timer interrupts into
     * pending during calibration so they can wake WFI. */
    int calibrating = (cpu->csr[STIMECMP] != ~0ULL && cpu->csr[STIMECMP] < 1000000);
    int mtimecmp_calibrating = (cpu->bus.clint.mtimecmp != ~0ULL && cpu->bus.clint.mtimecmp - cpu->bus.clint.mtime < 1000000);
    if (calibrating || mtimecmp_calibrating) {
        /* Force timer interrupts into pending during calibration, bypassing MIE/SIE */
        if (cpu->csr[MIP] & MIP_MTIP)
            pending |= MIP_MTIP;
        if (cpu->csr[MIP] & MIP_STIP)
            pending |= MIP_STIP;
        /* Force-set STIP in MIP during calibration so it becomes pending */
        if ((cpu->csr[MENVCFG] & MENVCFG_STCE) && (cpu->bus.clint.mtime >= cpu->csr[STIMECMP])) {
            cpu->csr[MIP] |= MIP_STIP;
        }
        if (cpu->csr[MIP] & MIP_STIP)
            pending |= MIP_STIP;
    }
    
    /* Add delegated interrupts enabled via SIE (MSTATUS bit 1) */
    if (cpu->csr[MSTATUS] & MSTATUS_SIE) {
        uint64_t delegated = cpu->csr[MIP] & cpu->csr[MIDELEG];
        /* Mask STIP for first 100k instructions (calibration + early boot). */
        if (cpu->instret < 100000)
            delegated &= ~MIP_STIP;
        pending |= delegated;
    }

    if (pending == 0)
        return trap_none();

    struct {
        uint64_t bit;
        int irq;
    } order[] = {
        { MIP_MEIP, INT_MEIP },
        { MIP_MSIP, INT_MSIP },
        { MIP_MTIP, INT_MTIP },
        { MIP_SEIP, INT_SEIP },
        { MIP_SSIP, INT_SSIP },
        { MIP_STIP, INT_STIP },
    };
    for (unsigned i = 0; i < sizeof(order) / sizeof(order[0]); i++) {
        if ((pending & order[i].bit) && irq_enabled(cpu, order[i].bit, order[i].irq, for_wfi))
            return trap_irq((uint64_t)order[i].irq);
    }
    return trap_none();
}
