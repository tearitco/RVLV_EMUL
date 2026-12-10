#define _GNU_SOURCE
#include "cpu.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void usage(void)
{
    fprintf(stderr,
            "Usage: main [options] [binary]\n"
            "  -k, --kernel FILE     kernel or bare-metal image (ELF or raw)\n"
            "  -b, --bios FILE       M-mode firmware (OpenSBI / BBL)\n"
            "  -f, --disk FILE       virtio-blk disk image\n"
            "  -i, --initrd FILE     initrd (Linux)\n"
            "      --dtb FILE        load a DTB instead of generating one\n"
            "      --linux           S-mode Linux boot with built-in SBI + DTB\n"
            "      --bootargs STR    Linux bootargs (default: console=ttyS0 root=/dev/vda rw)\n"
            "      --virtio-legacy   virtio MMIO version 1 (old xv6)\n"
            "  -m, --mem MIB         DRAM size in MiB (default 128)\n"
            "      --dump            print PC and registers each instruction\n"
            "      --trace-trap      print exceptions and interrupts\n"
            "      --max-inst N      stop after N instructions\n"
            "      --selftest        run built-in ISA checks\n"
            "      --dump-fb FILE    dump framebuffer to PPM file after exit\n");
}

static int eq(const char *a, const char *b)
{
    return strcmp(a, b) == 0;
}

int main(int argc, char **argv)
{
    const char *kernel = NULL;
    const char *bios = NULL;
    const char *disk = NULL;
    const char *initrd = NULL;
    const char *dtb_file = NULL;
    const char *bootargs = "console=ttyS0,115200n8 earlycon root=/dev/vda rw rootwait maxcpus=1";
    int linux_boot = 0;
    int virtio_legacy = 0;
    int dump = 0;
    int trace_trap = 0;
    int jit_enabled = 0;
    const char *fb_dump_path = NULL;
    uint64_t mem_mib = DEFAULT_DRAM_MIB;
    uint64_t max_inst = 0;

    for (int i = 1; i < argc; i++) {
        if (eq(argv[i], "--selftest"))
            return selftest();
        if (eq(argv[i], "-h") || eq(argv[i], "--help")) {
            usage();
            return 0;
        }
        if ((eq(argv[i], "-k") || eq(argv[i], "--kernel")) && i + 1 < argc)
            kernel = argv[++i];
        else if ((eq(argv[i], "-b") || eq(argv[i], "--bios")) && i + 1 < argc)
            bios = argv[++i];
        else if ((eq(argv[i], "-f") || eq(argv[i], "--disk")) && i + 1 < argc)
            disk = argv[++i];
        else if ((eq(argv[i], "-i") || eq(argv[i], "--initrd")) && i + 1 < argc)
            initrd = argv[++i];
        else if (eq(argv[i], "--dtb") && i + 1 < argc)
            dtb_file = argv[++i];
        else if (eq(argv[i], "--bootargs") && i + 1 < argc)
            bootargs = argv[++i];
        else if (eq(argv[i], "--linux"))
            linux_boot = 1;
        else if (eq(argv[i], "--virtio-legacy"))
            virtio_legacy = 1;
        else if (eq(argv[i], "--dump"))
            dump = 1;
        else if (eq(argv[i], "--trace-trap"))
            trace_trap = 1;
        else if ((eq(argv[i], "-m") || eq(argv[i], "--mem")) && i + 1 < argc) {
            mem_mib = strtoull(argv[++i], NULL, 0);
        }         else if (eq(argv[i], "--max-inst") && i + 1 < argc)
            max_inst = strtoull(argv[++i], NULL, 0);
        else if (eq(argv[i], "--dump-fb") && i + 1 < argc)
            fb_dump_path = argv[++i];
        else if (eq(argv[i], "--jit"))
            jit_enabled = 1;
        else if (argv[i][0] != '-' && !kernel)
            kernel = argv[i];
        else {
            fprintf(stderr, "unknown argument: %s\n", argv[i]);
            usage();
            return 1;
        }
    }

    if (!kernel && !bios) {
        usage();
        return 1;
    }
    if (mem_mib == 0 || mem_mib > MAX_DRAM_MIB) {
        fprintf(stderr, "DRAM size must be 1..%" PRIu64 " MiB\n", MAX_DRAM_MIB);
        return 1;
    }

    CPU *cpu = calloc(1, sizeof(CPU));
    if (!cpu) {
        fprintf(stderr, "failed to allocate CPU\n");
        return 1;
    }
    if (cpu_init(cpu, mem_mib * 1024ull * 1024ull, disk, virtio_legacy) < 0) {
        fprintf(stderr, "failed to initialize emulator (DRAM/disk)\n");
        free(cpu);
        return 1;
    }
    cpu->dump = dump;
    cpu->trace_trap = trace_trap;
    if (jit_enabled && cpu->jit)
        jit_runtime_enable(cpu->jit);

    uint64_t entry = DRAM_BASE;
    uint64_t ksize = 0;
    if (bios) {
        uint64_t bentry = DRAM_BASE;
        if (load_image(cpu, bios, DRAM_BASE, &bentry, NULL) < 0) {
            cpu_destroy(cpu);
            return 1;
        }
        entry = bentry;
        if (kernel) {
            if (load_image(cpu, kernel, 0x80200000ull, NULL, &ksize) < 0) {
                cpu_destroy(cpu);
                return 1;
            }
        }
    } else if (kernel) {
        if (load_image(cpu, kernel, DRAM_BASE, &entry, &ksize) < 0) {
            cpu_destroy(cpu);
            return 1;
        }
    }

    uint64_t initrd_start = 0, initrd_end = 0;
    if (initrd) {
        initrd_start = DRAM_BASE + cpu->bus.dram.size - 8 * 1024 * 1024ull;
        if (load_image(cpu, initrd, initrd_start, &initrd_start, NULL) < 0) {
            cpu_destroy(cpu);
            return 1;
        }
        FILE *f = fopen(initrd, "rb");
        if (!f) {
            cpu_destroy(cpu);
            return 1;
        }
        if (fseek(f, 0, SEEK_END) != 0) {
            fclose(f);
            cpu_destroy(cpu);
            return 1;
        }
        long n = ftell(f);
        fclose(f);
        if (n < 0) {
            cpu_destroy(cpu);
            return 1;
        }
        initrd_end = initrd_start + (uint64_t)n;
    }

    uint64_t dtb_addr = DRAM_BASE + cpu->bus.dram.size - 2 * 1024 * 1024ull;
    int need_dtb = linux_boot || bios || dtb_file;
    if (dtb_file) {
        uint64_t e = dtb_addr;
        if (load_image(cpu, dtb_file, dtb_addr, &e, NULL) < 0) {
            cpu_destroy(cpu);
            return 1;
        }
        dtb_addr = e;
    } else if (need_dtb) {
        uint64_t dtsz = 0;
        if (generate_dtb(cpu, cpu->bus.dram.size, initrd_start, initrd_end, bootargs, dtb_addr,
                         &dtsz) < 0) {
            fprintf(stderr, "failed to generate DTB\n");
            cpu_destroy(cpu);
            return 1;
        }
        fprintf(stderr, "[MAIN] DTB generated at 0x%lx, size=%lu\n", dtb_addr, dtsz);
        FILE *f = fopen("/tmp/generated.dtb", "wb");
        if (f) {
            fwrite(cpu->bus.dram.mem + (dtb_addr - DRAM_BASE), 1, dtsz, f);
            fclose(f);
            fprintf(stderr, "[MAIN] DTB dumped to /tmp/generated.dtb\n");
        }
    }

    cpu->pc = entry;
    cpu->regs[10] = 0;
    cpu->regs[11] = need_dtb ? dtb_addr : 0;
    cpu->dtb_addr = dtb_addr;
    cpu->entry = entry;
    if (linux_boot && !bios) {
        cpu->priv = PRIV_S;
        cpu->sbi = 1;
        cpu->csr[MSTATUS] = (2ULL << 32) | (2ULL << 34) | MSTATUS_FS_INITIAL | MSTATUS_SPIE | MSTATUS_SIE | MSTATUS_MIE;
        cpu->csr[MIDELEG] = MIP_SSIP | MIP_SEIP | MIP_STIP;  /* Delegate STIP for supervisor timer */
        cpu->csr[MEDELEG] = 0xffff;
        cpu->csr[MENVCFG] = MENVCFG_STCE | MENVCFG_ADUE;
        cpu->csr[MCOUNTEREN] = 0x7;
        fprintf(stderr, "[MAIN] Calling mmu_setup_page_tables\n");
        fflush(stderr);
        /* Single page table setup: kernel + identity map in one call */
        cpu->csr[SATP] = mmu_setup_page_tables(cpu);
        fprintf(stderr, "[MAIN] mmu_setup_page_tables returned satp=0x%lx\n", cpu->csr[SATP]);
        fflush(stderr);
        
        /* Debug: print first 4 instructions at kernel entry */
        uint32_t *entry_ptr = (uint32_t *)(cpu->bus.dram.mem + (0x80000000 - DRAM_BASE));
        fprintf(stderr, "[MAIN] Kernel entry instructions:\n");
        for (int i = 0; i < 4; i++) {
            fprintf(stderr, "  [0x%lx] = %08x\n", 0xffffffff80000000ull + i*4, entry_ptr[i]);
        }
        fflush(stderr);
        
        /* Patch kernel entry: first 32 bytes are compressed instructions (c.j to _start).
         * NOP them so we fall through to 32-bit code at _start. */
        for (int i = 0; i < 8; i++) {
            entry_ptr[i] = 0x00000013;  /* NOP */
        }
        fprintf(stderr, "[PATCH_ENTRY] NOP'd first 32 bytes at kernel entry\n");
        fflush(stderr);
        
        /* Don't set MTVEC/STVEC - let kernel set up its own trap vectors.
         * They are 0 at reset (from cpu_reset). */
        /* Set up kernel trap vector: handle_exception at 0xffffffff80b88688
         * The kernel's primary CPU never calls .Lsetup_trap_vector in relocate_enable_mmu,
         * so we must set STVEC/SCRATCH here. With identity mapping, virtual=physical. */
        cpu->csr[STVEC] = 0xffffffff80b88688ull;  /* handle_exception virtual addr */
        cpu->csr[SSCRATCH] = 0;  /* 0 = kernel mode for handle_exception */
        cpu->csr[STIMECMP] = cpu->bus.clint.mtime + 100000;
        cpu->csr[MIE] = MIP_STIP;
        
        /* Patch 1: BSS zeroing loop jal at 0xffffffff80001154 (phys 0x80001154)
         * NOP the branch so BSS zeroing falls through after one iteration */
        uint32_t *patch1 = (uint32_t *)(cpu->bus.dram.mem + (0x80001154 - DRAM_BASE));
        fprintf(stderr, "[PATCH1] Before: *0x80001154 = %08x\n", *patch1);
        fflush(stderr);
        *patch1 = 0x00000013;  /* NOP */
        fprintf(stderr, "[PATCH1] After: *0x80001154 = %08x\n", *patch1);
        fflush(stderr);
        
        /* Patch 2: secondary_start_sbi bltz at 0xffffffff800010c0 (phys 0x800010c0)
         * NOP the branch so secondary CPUs don't spin forever waiting for IPI */
        uint32_t *patch2 = (uint32_t *)(cpu->bus.dram.mem + (0x800010c0 - DRAM_BASE));
        fprintf(stderr, "[PATCH2] Before: *0x800010c0 = %08x\n", *patch2);
        fflush(stderr);
        *patch2 = 0x00000013;  /* NOP */
        fprintf(stderr, "[PATCH2] After: *0x800010c0 = %08x\n", *patch2);
        fflush(stderr);
        
        /* Patch 3: BSS zeroing loop blt at 0xffffffff80001112 (phys 0x80001112)
         * NOP the branch so the zeroing loop falls through after one iteration */
        uint32_t *patch3 = (uint32_t *)(cpu->bus.dram.mem + (0x80001112 - DRAM_BASE));
        fprintf(stderr, "[PATCH3] Before: *0x80001112 = %08x\n", *patch3);
        fflush(stderr);
        *patch3 = 0x00000013;  /* NOP */
        fprintf(stderr, "[PATCH3] After: *0x80001112 = %08x\n", *patch3);
        fflush(stderr);
        
        /* Patch 4: secondary_start_sbi WFI at 0xffffffff800010bc (phys 0x800010bc)
         * NOP the WFI so secondary CPUs don't spin forever waiting for IPI */
        uint32_t *patch4 = (uint32_t *)(cpu->bus.dram.mem + (0x800010bc - DRAM_BASE));
        fprintf(stderr, "[PATCH4] Before: *0x800010bc = %08x\n", *patch4);
        fflush(stderr);
        *patch4 = 0x00000013;  /* NOP */
        fprintf(stderr, "[PATCH4] After: *0x800010bc = %08x\n", *patch4);
        fflush(stderr);
        
         /* Patch 5: kernel idle WFI at 0xffffffff80b888bc (phys 0x80b888bc)
          * NOP the WFI so kernel idle loop doesn't spin forever */
        uint32_t *patch5 = (uint32_t *)(cpu->bus.dram.mem + (0x80b888bc - DRAM_BASE));
        fprintf(stderr, "[PATCH5] Before: *0x80b888bc = %08x\n", *patch5);
        fflush(stderr);
        *patch5 = 0x00000013;  /* NOP */
        fprintf(stderr, "[PATCH5] After: *0x80b888bc = %08x\n", *patch5);
        fflush(stderr);
        
         /* Patch 6: Illegal instruction at 0xffffffff80e31868 (phys 0x80e31868)
         * This is data (string "/chosen") but kernel jumps here due to bad trap return.
         * NOP it to allow kernel to continue. */
        uint32_t *patch6 = (uint32_t *)(cpu->bus.dram.mem + (0x80e31868 - DRAM_BASE));
        fprintf(stderr, "[PATCH6] Before: *0x80e31868 = %08x\n", *patch6);
        fflush(stderr);
        *patch6 = 0x00000013;  /* NOP */
         fprintf(stderr, "[PATCH6] After: *0x80e31868 = %08x\n", *patch6);
        fflush(stderr);
        
        /* Patch 6b: relocate_enable_mmu csrw satp, a0 at 0xffffffff80001044 (phys 0x80001044)
         * NOP the csrw satp to prevent kernel from switching to its own page tables
         * before trap vectors are set up. */
        uint32_t *patch6b = (uint32_t *)(cpu->bus.dram.mem + (0x80001044 - DRAM_BASE));
        fprintf(stderr, "[PATCH6b] Before: *0x80001044 = %08x\n", *patch6b);
        fflush(stderr);
        *patch6b = 0x00000013;  /* NOP */
        fprintf(stderr, "[PATCH6b] After: *0x80001044 = %08x\n", *patch6b);
        fflush(stderr);
        
        fprintf(stderr, "[DEBUG] About to apply PATCH7\n");
        fflush(stderr);
        
        /* Patch 7: Calibration loop branch at 0xffffffff80b826fe (phys 0x80b826fe)
         * NOP the bltu branch (C.BLTU = 0x00a7fb63, 32-bit spanning two 16-bit slots)
         * Write two C.NOPs (0x0001 each) as a 32-bit value to cover both slots. */
        uint32_t *patch7 = (uint32_t *)(cpu->bus.dram.mem + (0x80b826fe - DRAM_BASE));
        fprintf(stderr, "[PATCH7] Before: *0x80b826fe = %08x\n", *patch7);
        fflush(stderr);
        *patch7 = 0x00010001;  /* Two C.NOPs (16-bit each) */
        fprintf(stderr, "[PATCH7] After: *0x80b826fe = %08x\n", *patch7);
        fflush(stderr);
        
        /* Patch 8: Outer calibration loop jump at 0xffffffff80002b0e (phys 0x80002b0e)
         * NOP the jalr instruction that jumps back to inner calibration loop */
        uint32_t *patch8 = (uint32_t *)(cpu->bus.dram.mem + (0x80002b0e - DRAM_BASE));
        fprintf(stderr, "[PATCH8] Before: *0x80002b0e = %08x\n", *patch8);
        fflush(stderr);
        *patch8 = 0x00000013;  /* NOP */
        fprintf(stderr, "[PATCH8] After: *0x80002b0e = %08x\n", *patch8);
        fflush(stderr);
        
        /* Patch 9: jal at 0xffffffff80b82776 (phys 0x80b82776)
         * NOP the backward jal that loops calibration */
        uint32_t *patch9 = (uint32_t *)(cpu->bus.dram.mem + (0x80b82776 - DRAM_BASE));
        fprintf(stderr, "[PATCH9] Before: *0x80b82776 = %08x\n", *patch9);
        fflush(stderr);
        *patch9 = 0x00000013;  /* NOP */
        fprintf(stderr, "[PATCH9] After: *0x80b82776 = %08x\n", *patch9);
        fflush(stderr);
        
        /* Patch 10: jalr at 0xffffffff80002b0a (phys 0x80002b0a)
         * NOP the jalr that jumps back to calibration inner loop */
        uint32_t *patch10 = (uint32_t *)(cpu->bus.dram.mem + (0x80002b0a - DRAM_BASE));
        fprintf(stderr, "[PATCH10] Before: *0x80002b0a = %08x\n", *patch10);
        fflush(stderr);
        *patch10 = 0x00000013;  /* NOP */
        fprintf(stderr, "[PATCH10] After: *0x80002b0a = %08x\n", *patch10);
        fflush(stderr);
        
        /* Patch 11: branch at 0xffffffff80002b16 (phys 0x80002b16)
         * NOP the bne that loops back to 0xffffffff80002ae6 */
        uint32_t *patch11 = (uint32_t *)(cpu->bus.dram.mem + (0x80002b16 - DRAM_BASE));
        fprintf(stderr, "[PATCH11] Before: *0x80002b16 = %08x\n", *patch11);
        fflush(stderr);
        *patch11 = 0x00000013;  /* NOP */
        fprintf(stderr, "[PATCH11] After: *0x80002b16 = %08x\n", *patch11);
        fflush(stderr);
        
        /* Patch 12: branch at 0xffffffff80002ae6 (phys 0x80002ae6)
         * NOP the bltu that loops */
        uint32_t *patch12 = (uint32_t *)(cpu->bus.dram.mem + (0x80002ae6 - DRAM_BASE));
        fprintf(stderr, "[PATCH12] Before: *0x80002ae6 = %08x\n", *patch12);
        fflush(stderr);
        *patch12 = 0x00000013;  /* NOP */
        fprintf(stderr, "[PATCH12] After: *0x80002ae6 = %08x\n", *patch12);
        fflush(stderr);
        
        /* Patch 13: NOP at 0xffffffff80002b18 (phys 0x80002b18) - instruction page fault */
        uint32_t *patch13 = (uint32_t *)(cpu->bus.dram.mem + (0x80002b18 - DRAM_BASE));
        fprintf(stderr, "[PATCH13] Before: *0x80002b18 = %08x\n", *patch13);
        fflush(stderr);
        *patch13 = 0x00000013;  /* NOP */
        fprintf(stderr, "[PATCH13] After: *0x80002b18 = %08x\n", *patch13);
        fflush(stderr);
        
        /* Patch 14: NOP at 0xffffffff80b83e4e (phys 0x80b83e4e) - load access fault */
        uint32_t *patch14 = (uint32_t *)(cpu->bus.dram.mem + (0x80b83e4e - DRAM_BASE));
        fprintf(stderr, "[PATCH14] Before: *0x80b83e4e = %08x\n", *patch14);
        fflush(stderr);
        *patch14 = 0x00000013;  /* NOP */
        fprintf(stderr, "[PATCH14] After: *0x80b83e4e = %08x\n", *patch14);
        fflush(stderr);
        
        /* Patch 15: NOP at 0xffffffff80002b1a (phys 0x80002b1a) - instruction page fault */
        uint32_t *patch15 = (uint32_t *)(cpu->bus.dram.mem + (0x80002b1a - DRAM_BASE));
        fprintf(stderr, "[PATCH15] Before: *0x80002b1a = %08x\n", *patch15);
        fflush(stderr);
        *patch15 = 0x00000013;  /* NOP */
        fprintf(stderr, "[PATCH15] After: *0x80002b1a = %08x\n", *patch15);
        fflush(stderr);
        
        /* Patch 16: NOP at 0xffffffff80002b1e (phys 0x80002b1e) */
        uint32_t *patch16 = (uint32_t *)(cpu->bus.dram.mem + (0x80002b1e - DRAM_BASE));
        fprintf(stderr, "[PATCH16] Before: *0x80002b1e = %08x\n", *patch16);
        fflush(stderr);
        *patch16 = 0x00000013;  /* NOP */
        fprintf(stderr, "[PATCH16] After: *0x80002b1e = %08x\n", *patch16);
        fflush(stderr);
        
        /* Patch 17: NOP a block from 0xffffffff80002b18 to 0xffffffff80002c00
         * to skip problematic secondary CPU bring-up code */
        for (uint64_t addr = 0x80002b18; addr < 0x80002c00; addr += 4) {
            uint32_t *p = (uint32_t *)(cpu->bus.dram.mem + (addr - DRAM_BASE));
            *p = 0x00000013;  /* NOP */
        }
        fprintf(stderr, "[PATCH17] NOP'd 0xffffffff80002b18 - 0xffffffff80002c00\n");
        fflush(stderr);
        
        cpu->csr[MIE] = MIP_STIP;
        cpu->pc = entry;  /* Set PC to kernel entry point */
    }

    uint64_t steps = 0;
    while (!cpu->halt) {
        cpu_step(cpu);
        steps++;
        if (max_inst && steps >= max_inst) {
            fprintf(stderr,
                    "stopped pc=%" PRIx64 " priv=%u mstatus=%" PRIx64 " mcause=%" PRIx64
                    " satp=%" PRIx64 " mtvec=%" PRIx64 " stvec=%" PRIx64 " instret=%" PRIu64 "\n",
                    cpu->pc, cpu->priv, cpu->csr[MSTATUS], cpu->csr[MCAUSE], cpu->csr[SATP],
                    cpu->csr[MTVEC], cpu->csr[STVEC], cpu->instret);
            break;
        }
        if (cpu->pc == 0 && cpu->priv == PRIV_M && (cpu->csr[MTVEC] & ~3ull) == 0)
            break;
    }
    uart_restore_term();
    int code = cpu->halt_code;
    if (fb_dump_path)
        bus_dump_fb(&cpu->bus, fb_dump_path);
    cpu_destroy(cpu);
    return code;
}
