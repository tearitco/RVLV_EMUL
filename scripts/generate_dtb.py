#!/usr/bin/env python3
"""
DTB Generator - Generates src/dtb.c from dtb_topology.pdl
TPM Principle: Data Over Code, File-Based IPC Primary
"""

import sys
import os
import re
from pathlib import Path


def parse_pdl(pdl_content):
    """Parse PDL content into structured data"""
    data = {}

    # Metadata
    meta = re.search(r'<metadata>(.*?)</metadata>', pdl_content, re.DOTALL)
    if meta:
        meta_content = meta.group(1)
        data['compatible'] = re.search(r'<compatible>(.*?)</compatible>', meta_content).group(1) if re.search(r'<compatible>(.*?)</compatible>', meta_content) else 'riscv-virtio,qemu'
        data['model'] = re.search(r'<model>(.*?)</model>', meta_content).group(1) if re.search(r'<model>(.*?)</model>', meta_content) else 'riscv-virtio,emulator'
        data['address_cells'] = int(re.search(r'<address_cells>(\d+)</address_cells>', meta_content).group(1)) if re.search(r'<address_cells>(\d+)</address_cells>', meta_content) else 2
        data['size_cells'] = int(re.search(r'<size_cells>(\d+)</size_cells>', meta_content).group(1)) if re.search(r'<size_cells>(\d+)</size_cells>', meta_content) else 2

    # Chosen
    chosen = re.search(r'<chosen>(.*?)</chosen>', pdl_content, re.DOTALL)
    if chosen:
        chosen_content = chosen.group(1)
        data['bootargs'] = re.search(r'<bootargs>(.*?)</bootargs>', chosen_content).group(1) if re.search(r'<bootargs>(.*?)</bootargs>', chosen_content) else 'console=ttyS0 earlycon'
        data['stdout_path'] = re.search(r'<stdout-path>(.*?)</stdout-path>', chosen_content).group(1) if re.search(r'<stdout-path>(.*?)</stdout-path>', chosen_content) else '/soc/uart@10000000'

    # Memory
    mem = re.search(r'<memory>(.*?)</memory>', pdl_content, re.DOTALL)
    if mem:
        mem_content = mem.group(1)
        mem_reg = re.search(r'<reg>(.*?)</reg>', mem_content)
        mem_reg_vals = [int(x, 0) for x in mem_reg.group(1).split()] if mem_reg else [0, 0x80000000, 0, 0x8000000]
        data['memory'] = {
            'reg_high': mem_reg_vals[0] if len(mem_reg_vals) > 0 else 0,
            'reg_low': mem_reg_vals[1] if len(mem_reg_vals) > 1 else 0x80000000,
            'size_high': mem_reg_vals[2] if len(mem_reg_vals) > 2 else 0,
            'size_low': mem_reg_vals[3] if len(mem_reg_vals) > 3 else 0x8000000,
        }

    # CPUs
    cpus = re.search(r'<cpus>(.*?)</cpus>', pdl_content, re.DOTALL)
    if cpus:
        cpus_content = cpus.group(1)
        data['cpu_address_cells'] = int(re.search(r'<address_cells>(\d+)</address_cells>', cpus_content).group(1)) if re.search(r'<address_cells>(\d+)</address_cells>', cpus_content) else 1
        data['cpu_size_cells'] = int(re.search(r'<size_cells>(\d+)</size_cells>', cpus_content).group(1)) if re.search(r'<size_cells>(\d+)</size_cells>', cpus_content) else 0
        data['timebase_frequency'] = int(re.search(r'<timebase_frequency>(\d+)</timebase_frequency>', cpus_content).group(1)) if re.search(r'<timebase_frequency>(\d+)</timebase_frequency>', cpus_content) else 10000000

        cpu = re.search(r'<cpu>(.*?)</cpu>', cpus_content, re.DOTALL)
        if cpu:
            cpu_content = cpu.group(1)
            isa_match = re.search(r'<isa>(.*?)</isa>', cpu_content)
            mmu_match = re.search(r'<mmu_type>(.*?)</mmu_type>', cpu_content)
            data['cpu_isa'] = isa_match.group(1) if isa_match else 'rv64imafdcsu'
            data['cpu_mmu'] = mmu_match.group(1) if mmu_match else 'riscv,sv39'
            intc = re.search(r'<interrupt_controller>(.*?)</interrupt_controller>', cpu_content, re.DOTALL)
            intc_phandle = 2
            if intc:
                intc_content = intc.group(1)
                m = re.search(r'<phandle>(\d+)</phandle>', intc_content)
                if m:
                    intc_phandle = int(m.group(1))
            data['cpu_phandle'] = intc_phandle

    # SOC
    soc = re.search(r'<soc>(.*?)</soc>', pdl_content, re.DOTALL)
    if soc:
        soc_content = soc.group(1)
        data['soc_address_cells'] = int(re.search(r'<address_cells>(\d+)</address_cells>', soc_content).group(1)) if re.search(r'<address_cells>(\d+)</address_cells>', soc_content) else 2
        data['soc_size_cells'] = int(re.search(r'<size_cells>(\d+)</size_cells>', soc_content).group(1)) if re.search(r'<size_cells>(\d+)</size_cells>', soc_content) else 2

        # CLINT
        clint = re.search(r'<clint>(.*?)</clint>', soc_content, re.DOTALL)
        if clint:
            clint_content = clint.group(1)
            data['clint_reg'] = [int(x, 0) for x in re.search(r'<reg>(.*?)</reg>', clint_content).group(1).split()] if re.search(r'<reg>(.*?)</reg>', clint_content) else [0, 0x2000000, 0, 0x10000]
            data['clint_freq'] = int(re.search(r'<clock_frequency>(\d+)</clock_frequency>', clint_content).group(1)) if re.search(r'<clock_frequency>(\d+)</clock_frequency>', clint_content) else 100000000
            data['clint_irq'] = [int(x) for x in re.search(r'<interrupts_extended>(.*?)</interrupts_extended>', clint_content).group(1).split()] if re.search(r'<interrupts_extended>(.*?)</interrupts_extended>', clint_content) else [3, 7, 3, 3]

        # PLIC
        plic = re.search(r'<plic>(.*?)</plic>', soc_content, re.DOTALL)
        if plic:
            plic_content = plic.group(1)
            data['plic_reg'] = [int(x, 0) for x in re.search(r'<reg>(.*?)</reg>', plic_content).group(1).split()] if re.search(r'<reg>(.*?)</reg>', plic_content) else [0, 0x0c000000, 0, 0x4000000]
            data['plic_ndev'] = int(re.search(r'<ndev>(.*?)</ndev>', plic_content).group(1), 0) if re.search(r'<ndev>(.*?)</ndev>', plic_content) else 0x35
            data['plic_irq'] = [int(x) for x in re.search(r'<interrupts_extended>(.*?)</interrupts_extended>', plic_content).group(1).split()] if re.search(r'<interrupts_extended>(.*?)</interrupts_extended>', plic_content) else [2, 11, 2, 9]
            data['plic_phandle'] = int(re.search(r'<phandle>(\d+)</phandle>', plic_content).group(1)) if re.search(r'<phandle>(\d+)</phandle>', plic_content) else 3

        # UART
        uart = re.search(r'<uart>(.*?)</uart>', soc_content, re.DOTALL)
        if uart:
            uart_content = uart.group(1)
            data['uart_reg'] = [int(x, 0) for x in re.search(r'<reg>(.*?)</reg>', uart_content).group(1).split()] if re.search(r'<reg>(.*?)</reg>', uart_content) else [0, 0x10000000, 0, 0x100]
            data['uart_irq'] = int(re.search(r'<interrupts>(\d+)</interrupts>', uart_content).group(1)) if re.search(r'<interrupts>(\d+)</interrupts>', uart_content) else 10
            data['uart_parent'] = int(re.search(r'<interrupt_parent>(\d+)</interrupt_parent>', uart_content).group(1)) if re.search(r'<interrupt_parent>(\d+)</interrupt_parent>', uart_content) else 3
            data['uart_freq'] = int(re.search(r'<clock_frequency>(\d+)</clock_frequency>', uart_content).group(1)) if re.search(r'<clock_frequency>(\d+)</clock_frequency>', uart_content) else 3686400
            data['uart_shift'] = int(re.search(r'<reg_shift>(\d+)</reg_shift>', uart_content).group(1)) if re.search(r'<reg_shift>(\d+)</reg_shift>', uart_content) else 0
            data['uart_width'] = int(re.search(r'<reg_io_width>(\d+)</reg_io_width>', uart_content).group(1)) if re.search(r'<reg_io_width>(\d+)</reg_io_width>', uart_content) else 1

        # VirtIO
        vio = re.search(r'<virtio_mmio>(.*?)</virtio_mmio>', soc_content, re.DOTALL)
        if vio:
            vio_content = vio.group(1)
            data['vio_reg'] = [int(x, 0) for x in re.search(r'<reg>(.*?)</reg>', vio_content).group(1).split()] if re.search(r'<reg>(.*?)</reg>', vio_content) else [0, 0x10001000, 0, 0x1000]
            data['vio_irq'] = int(re.search(r'<interrupts>(\d+)</interrupts>', vio_content).group(1)) if re.search(r'<interrupts>(\d+)</interrupts>', vio_content) else 1
            data['vio_parent'] = int(re.search(r'<interrupt_parent>(\d+)</interrupt_parent>', vio_content).group(1)) if re.search(r'<interrupt_parent>(\d+)</interrupt_parent>', vio_content) else 3

    return data


def generate_dtb_c(d):
    """Generate the C source code for dtb.c"""

    template = r"""/* 
 * DTB Generation for RVEM
 * AUTO-GENERATED from pieces/rvemu/dtb_topology.pdl
 * DO NOT EDIT MANUALLY - Run scripts/generate_dtb.py to regenerate
 */

#include "cpu.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define FDT_MAGIC      0xd00dfeed
#define FDT_BEGIN_NODE 0x1u
#define FDT_END_NODE   0x2u
#define FDT_PROP       0x3u
#define FDT_END        0x9u

#define ADDRESS_CELLS    __ADDRESS_CELLS__
#define SIZE_CELLS       __SIZE_CELLS__
#define CPU_ADDRESS_CELLS __CPU_ADDRESS_CELLS__
#define CPU_SIZE_CELLS   __CPU_SIZE_CELLS__
#define SOC_ADDRESS_CELLS __SOC_ADDRESS_CELLS__
#define SOC_SIZE_CELLS   __SOC_SIZE_CELLS__
#define COMPATIBLE       "__COMPATIBLE__"
#define MODEL            "__MODEL__"
#define STDOUT_PATH      "__STDOUT_PATH__"
#define MEM_REG_HIGH     __MEM_REG_HIGH__
#define MEM_REG_LOW      __MEM_REG_LOW__
#define MEM_SIZE_HIGH    __MEM_SIZE_HIGH__
#define MEM_SIZE_LOW     __MEM_SIZE_LOW__
#define TIMEBASE_FREQUENCY __TIMEBASE_FREQUENCY__
#define CPU_PHANDLE      __CPU_PHANDLE__
#define CLINT_REG0       __CLINT_REG0__
#define CLINT_REG1       __CLINT_REG1__
#define CLINT_REG2       __CLINT_REG2__
#define CLINT_REG3       __CLINT_REG3__
#define CLINT_FREQ       __CLINT_FREQ__
#define CLINT_IRQ0       __CLINT_IRQ0__
#define CLINT_IRQ1       __CLINT_IRQ1__
#define CLINT_IRQ2       __CLINT_IRQ2__
#define CLINT_IRQ3       __CLINT_IRQ3__
#define CPU_ISA        "__CPU_ISA__"
#define CPU_MMU        "__CPU_MMU__"
#define PLIC_REG0        __PLIC_REG0__
#define PLIC_REG1        __PLIC_REG1__
#define PLIC_REG2        __PLIC_REG2__
#define PLIC_REG3        __PLIC_REG3__
#define PLIC_NDEV        __PLIC_NDEV__
#define PLIC_IRQ0        __PLIC_IRQ0__
#define PLIC_IRQ1        __PLIC_IRQ1__
#define PLIC_IRQ2        __PLIC_IRQ2__
#define PLIC_IRQ3        __PLIC_IRQ3__
#define PLIC_PHANDLE     __PLIC_PHANDLE__
#define UART_REG0        __UART_REG0__
#define UART_REG1        __UART_REG1__
#define UART_REG2        __UART_REG2__
#define UART_REG3        __UART_REG3__
#define UART_SHIFT       __UART_SHIFT__
#define UART_WIDTH       __UART_WIDTH__
#define UART_FREQ        __UART_FREQ__
#define UART_IRQ         __UART_IRQ__
#define UART_PARENT      __UART_PARENT__
#define VIO_REG0         __VIO_REG0__
#define VIO_REG1         __VIO_REG1__
#define VIO_REG2         __VIO_REG2__
#define VIO_REG3         __VIO_REG3__
#define VIO_PARENT       __VIO_PARENT__
#define VIO_IRQ          __VIO_IRQ__

typedef struct {
    uint8_t *buf;
    uint32_t cap;
    uint32_t struct_len;
    uint32_t strings_len;
    char *str;
    uint32_t str_cap;
} Fdt;

static uint32_t be32(uint32_t x)
{
    return ((x & 0xff) << 24) | ((x & 0xff00) << 8) | ((x >> 8) & 0xff00) | (x >> 24);
}

static int fdt_grow(Fdt *f, uint32_t need)
{
    if (f->struct_len + need <= f->cap)
        return 0;
    uint32_t ncap = f->cap ? f->cap : 4096;
    while (f->struct_len + need > ncap)
        ncap *= 2;
    uint8_t *n = realloc(f->buf, ncap);
    if (!n)
        return -1;
    f->buf = n;
    f->cap = ncap;
    return 0;
}

static int fdt_s32(Fdt *f, uint32_t v)
{
    if (fdt_grow(f, 4) < 0)
        return -1;
    uint32_t b = be32(v);
    memcpy(f->buf + f->struct_len, &b, 4);
    f->struct_len += 4;
    return 0;
}

static int fdt_bytes(Fdt *f, const void *p, uint32_t n)
{
    uint32_t pad = (n + 3) & ~3u;
    if (fdt_grow(f, pad) < 0)
        return -1;
    memcpy(f->buf + f->struct_len, p, n);
    memset(f->buf + f->struct_len + n, 0, pad - n);
    f->struct_len += pad;
    return 0;
}

static int str_add(Fdt *f, const char *s, uint32_t *off)
{
    uint32_t n = (uint32_t)strlen(s) + 1;
    for (uint32_t i = 0; i < f->strings_len;) {
        if (strcmp((char *)f->str + i, s) == 0) {
            *off = i;
            return 0;
        }
        i += (uint32_t)strlen((char *)f->str + i) + 1;
    }
    if (f->strings_len + n > f->str_cap) {
        uint32_t ncap = f->str_cap ? f->str_cap * 2 : 1024;
        while (f->strings_len + n > ncap)
            ncap *= 2;
        uint8_t *nb = realloc(f->str, ncap);
        if (!nb)
            return -1;
        f->str = nb;
        f->str_cap = ncap;
    }
    memcpy(f->str + f->strings_len, s, n);
    *off = f->strings_len;
    f->strings_len += n;
    return 0;
}

static int node_begin(Fdt *f, const char *name)
{
    if (fdt_s32(f, FDT_BEGIN_NODE) < 0)
        return -1;
    return fdt_bytes(f, name, (uint32_t)strlen(name) + 1);
}

static int node_end(Fdt *f)
{
    return fdt_s32(f, FDT_END_NODE);
}

static int prop(Fdt *f, const char *name, const void *val, uint32_t len)
{
    uint32_t off;
    if (str_add(f, name, &off) < 0)
        return -1;
    if (fdt_s32(f, FDT_PROP) < 0)
        return -1;
    if (fdt_s32(f, len) < 0)
        return -1;
    if (fdt_s32(f, off) < 0)
        return -1;
    return fdt_bytes(f, val, len);
}

static int prop_u32(Fdt *f, const char *name, uint32_t v)
{
    uint32_t b = be32(v);
    return prop(f, name, &b, 4);
}

static int prop_u32s(Fdt *f, const char *name, const uint32_t *v, int n)
{
    uint32_t tmp[16];
    if (n > 16)
        return -1;
    for (int i = 0; i < n; i++)
        tmp[i] = be32(v[i]);
    return prop(f, name, tmp, (uint32_t)n * 4);
}

static int prop_str(Fdt *f, const char *name, const char *s)
{
    return prop(f, name, s, (uint32_t)strlen(s) + 1);
}

static int prop_str_array(Fdt *f, const char *name, const char **strings, int count)
{
    size_t total = 0;
    for (int i = 0; i < count; i++)
        total += strlen(strings[i]) + 1;
    char *buf = malloc(total);
    if (!buf) return -1;
    char *p = buf;
    for (int i = 0; i < count; i++) {
        size_t len = strlen(strings[i]) + 1;
        memcpy(p, strings[i], len);
        p += len;
    }
    int ret = prop(f, name, buf, (uint32_t)total);
    free(buf);
    return ret;
}

static int prop_empty(Fdt *f, const char *name)
{
    return prop(f, name, "", 0);
}

int generate_dtb(CPU *cpu, uint64_t dram_size, uint64_t initrd_start, uint64_t initrd_end,
                 const char *bootargs, uint64_t dest, uint64_t *dtb_size)
{
    Fdt f = {};
    if (node_begin(&f, "") < 0)
        goto fail;
    if (prop_u32(&f, "#address-cells", ADDRESS_CELLS) < 0)
        goto fail;
    if (prop_u32(&f, "#size-cells", SIZE_CELLS) < 0)
        goto fail;
    if (prop_str(&f, "compatible", COMPATIBLE) < 0)
        goto fail;
    if (prop_str(&f, "model", MODEL) < 0)
        goto fail;

    if (node_begin(&f, "chosen") < 0)
        goto fail;
    if (prop_str(&f, "bootargs", bootargs ? bootargs : "console=ttyS0 earlycon") < 0)
        goto fail;
    if (prop_str(&f, "stdout-path", STDOUT_PATH) < 0)
        goto fail;
    if (initrd_end > initrd_start) {
        uint32_t s[2] = { (uint32_t)(initrd_start >> 32), (uint32_t)initrd_start };
        uint32_t e[2] = { (uint32_t)(initrd_end >> 32), (uint32_t)initrd_end };
        if (prop_u32s(&f, "linux,initrd-start", s, 2) < 0)
            goto fail;
        if (prop_u32s(&f, "linux,initrd-end", e, 2) < 0)
            goto fail;
    }
    if (node_end(&f) < 0)
        goto fail;

    char memname[64];
    snprintf(memname, sizeof(memname), "memory@%llx", (unsigned long long)DRAM_BASE);
    if (node_begin(&f, memname) < 0)
        goto fail;
    if (prop_str(&f, "device_type", "memory") < 0)
        goto fail;
    uint32_t memreg[4] = {
        (uint32_t)(MEM_REG_HIGH), (uint32_t)(MEM_REG_LOW),
        (uint32_t)(MEM_SIZE_HIGH), (uint32_t)(MEM_SIZE_LOW)
    };
    if (prop_u32s(&f, "reg", memreg, 4) < 0)
        goto fail;
    if (node_end(&f) < 0)
        goto fail;

    if (node_begin(&f, "cpus") < 0)
        goto fail;
    if (prop_u32(&f, "#address-cells", CPU_ADDRESS_CELLS) < 0)
        goto fail;
    if (prop_u32(&f, "#size-cells", CPU_SIZE_CELLS) < 0)
        goto fail;
    if (prop_u32(&f, "timebase-frequency", TIMEBASE_FREQUENCY) < 0)
        goto fail;
    if (node_begin(&f, "cpu@0") < 0)
        goto fail;
    if (prop_u32(&f, "phandle", 1) < 0)
        goto fail;
    if (prop_str(&f, "device_type", "cpu") < 0)
        goto fail;
    if (prop_u32(&f, "reg", 0) < 0)
        goto fail;
    if (prop_str(&f, "status", "okay") < 0)
        goto fail;
    if (prop_str(&f, "compatible", "riscv") < 0)
        goto fail;
    if (prop_str(&f, "riscv,isa", CPU_ISA) < 0)
        goto fail;
    if (prop_str(&f, "mmu-type", CPU_MMU) < 0)
        goto fail;
    if (node_begin(&f, "interrupt-controller") < 0)
        goto fail;
    if (prop_empty(&f, "interrupt-controller") < 0)
        goto fail;
    if (prop_u32(&f, "#interrupt-cells", 1) < 0)
        goto fail;
    if (prop_str(&f, "compatible", "riscv,cpu-intc") < 0)
        goto fail;
    if (prop_u32(&f, "phandle", CPU_PHANDLE) < 0)
        goto fail;
    if (node_end(&f) < 0)
        goto fail;
    if (node_end(&f) < 0)
        goto fail;
    if (node_end(&f) < 0)
        goto fail;

    if (node_begin(&f, "soc") < 0)
        goto fail;
    if (prop_u32(&f, "#address-cells", SOC_ADDRESS_CELLS) < 0)
        goto fail;
    if (prop_u32(&f, "#size-cells", SOC_SIZE_CELLS) < 0)
        goto fail;
    if (prop_str(&f, "compatible", "simple-bus") < 0)
        goto fail;
    if (prop_empty(&f, "ranges") < 0)
        goto fail;

    /* CLINT */
    if (node_begin(&f, "clint@2000000") < 0)
        goto fail;
    const char *clint_compat[] = { "riscv,timer", "sifive,clint0" };
    if (prop_str_array(&f, "compatible", clint_compat, 2) < 0)
        goto fail;
    uint32_t clint_reg[4] = { CLINT_REG0, CLINT_REG1, CLINT_REG2, CLINT_REG3 };
    if (prop_u32s(&f, "reg", clint_reg, 4) < 0)
        goto fail;
    if (prop_u32(&f, "clock-frequency", CLINT_FREQ) < 0)
        goto fail;
    uint32_t clint_irq[4] = { CLINT_IRQ0, CLINT_IRQ1, CLINT_IRQ2, CLINT_IRQ3 };
    if (prop_u32s(&f, "interrupts-extended", clint_irq, 4) < 0)
        goto fail;
    if (node_end(&f) < 0)
        goto fail;

    /* PLIC */
    if (node_begin(&f, "plic@c000000") < 0)
        goto fail;
    if (prop_str(&f, "compatible", "sifive,plic-1.0.0") < 0)
        goto fail;
    if (prop_empty(&f, "interrupt-controller") < 0)
        goto fail;
    if (prop_u32(&f, "#interrupt-cells", 1) < 0)
        goto fail;
    if (prop_u32(&f, "riscv,ndev", PLIC_NDEV) < 0)
        goto fail;
    uint32_t plic_reg[4] = { PLIC_REG0, PLIC_REG1, PLIC_REG2, PLIC_REG3 };
    if (prop_u32s(&f, "reg", plic_reg, 4) < 0)
        goto fail;
    uint32_t plic_irq[4] = { PLIC_IRQ0, PLIC_IRQ1, PLIC_IRQ2, PLIC_IRQ3 };
    if (prop_u32s(&f, "interrupts-extended", plic_irq, 4) < 0)
        goto fail;
    if (prop_u32(&f, "phandle", PLIC_PHANDLE) < 0)
        goto fail;
    if (node_end(&f) < 0)
        goto fail;

    /* UART */
    if (node_begin(&f, "uart@10000000") < 0)
        goto fail;
    if (prop_str(&f, "compatible", "ns16550a") < 0)
        goto fail;
    if (prop_str(&f, "device_type", "serial") < 0)
        goto fail;
    if (prop_str(&f, "status", "okay") < 0)
        goto fail;
    uint32_t uart_reg[4] = { UART_REG0, UART_REG1, UART_REG2, UART_REG3 };
    if (prop_u32s(&f, "reg", uart_reg, 4) < 0)
        goto fail;
    if (prop_u32(&f, "interrupt-parent", UART_PARENT) < 0)
        goto fail;
    if (prop_u32(&f, "interrupts", UART_IRQ) < 0)
        goto fail;
    if (prop_u32(&f, "clock-frequency", UART_FREQ) < 0)
        goto fail;
    if (prop_u32(&f, "reg-shift", UART_SHIFT) < 0)
        goto fail;
    if (prop_u32(&f, "reg-io-width", UART_WIDTH) < 0)
        goto fail;
    if (node_end(&f) < 0)
        goto fail;

    /* VirtIO MMIO */
    if (cpu->bus.virtio.present) {
        if (node_begin(&f, "virtio_mmio@10001000") < 0)
            goto fail;
        if (prop_str(&f, "compatible", "virtio,mmio") < 0)
            goto fail;
        if (prop_str(&f, "status", "okay") < 0)
            goto fail;
        if (prop_empty(&f, "dma-coherent") < 0)
            goto fail;
        uint32_t vio_reg[4] = { VIO_REG0, VIO_REG1, VIO_REG2, VIO_REG3 };
        if (prop_u32s(&f, "reg", vio_reg, 4) < 0)
            goto fail;
        if (prop_u32(&f, "interrupt-parent", VIO_PARENT) < 0)
            goto fail;
        if (prop_u32(&f, "interrupts", VIO_IRQ) < 0)
            goto fail;
        fprintf(stderr, "[DTB] virtio_mmio node added\n");
        if (node_end(&f) < 0)
            goto fail;
    }

    if (node_end(&f) < 0)
        goto fail;
    if (node_end(&f) < 0)
        goto fail;
    if (fdt_s32(&f, FDT_END) < 0)
        goto fail;

    uint32_t rsv = 40;
    uint32_t struct_off = 56;
    uint32_t strings_off = struct_off + f.struct_len;
    uint32_t total = strings_off + f.strings_len;
    total = (total + 7u) & ~7u;

    uint8_t *blob = calloc(1, total);
    if (!blob)
        goto fail;
    uint32_t hdr[10];
    hdr[0] = be32(FDT_MAGIC);
    hdr[1] = be32(total);
    hdr[2] = be32(struct_off);
    hdr[3] = be32(strings_off);
    hdr[4] = be32(rsv);
    hdr[5] = be32(17);
    hdr[6] = be32(16);
    hdr[7] = be32(0);
    hdr[8] = be32(f.strings_len);
    hdr[9] = be32(f.struct_len);
    memcpy(blob, hdr, 40);
    memcpy(blob + struct_off, f.buf, f.struct_len);
    memcpy(blob + strings_off, f.str, f.strings_len);

    int rc = dram_copy_in(&cpu->bus.dram, dest, blob, total);
    free(blob);
    free(f.buf);
    free(f.str);
    if (rc < 0)
        return -1;
    if (dtb_size)
        *dtb_size = total;
    return 0;
fail:
    free(f.buf);
    free(f.str);
    return -1;
}
"""


    values = {
        '__ADDRESS_CELLS__': d['address_cells'],
        '__SIZE_CELLS__': d['size_cells'],
        '__CPU_ADDRESS_CELLS__': d['cpu_address_cells'],
        '__CPU_SIZE_CELLS__': d['cpu_size_cells'],
        '__SOC_ADDRESS_CELLS__': d['soc_address_cells'],
        '__SOC_SIZE_CELLS__': d['soc_size_cells'],
        '__COMPATIBLE__': d['compatible'],
        '__MODEL__': d['model'],
        '__STDOUT_PATH__': d['stdout_path'],
        '__MEM_REG_HIGH__': d['memory']['reg_high'],
        '__MEM_REG_LOW__': d['memory']['reg_low'],
        '__MEM_SIZE_HIGH__': d['memory']['size_high'],
        '__MEM_SIZE_LOW__': d['memory']['size_low'],
        '__TIMEBASE_FREQUENCY__': d['timebase_frequency'],
        '__CPU_PHANDLE__': d['cpu_phandle'],
        '__CLINT_REG0__': d['clint_reg'][0], '__CLINT_REG1__': d['clint_reg'][1],
        '__CLINT_REG2__': d['clint_reg'][2], '__CLINT_REG3__': d['clint_reg'][3],
        '__CLINT_FREQ__': d['clint_freq'],
        '__CLINT_IRQ0__': d['clint_irq'][0], '__CLINT_IRQ1__': d['clint_irq'][1],
        '__CLINT_IRQ2__': d['clint_irq'][2], '__CLINT_IRQ3__': d['clint_irq'][3],
        '__PLIC_REG0__': d['plic_reg'][0], '__PLIC_REG1__': d['plic_reg'][1],
        '__PLIC_REG2__': d['plic_reg'][2], '__PLIC_REG3__': d['plic_reg'][3],
        '__PLIC_NDEV__': d['plic_ndev'],
        '__PLIC_IRQ0__': d['plic_irq'][0], '__PLIC_IRQ1__': d['plic_irq'][1],
        '__PLIC_IRQ2__': d['plic_irq'][2], '__PLIC_IRQ3__': d['plic_irq'][3],
        '__PLIC_PHANDLE__': d['plic_phandle'],
        '__UART_REG0__': d['uart_reg'][0], '__UART_REG1__': d['uart_reg'][1],
        '__UART_REG2__': d['uart_reg'][2], '__UART_REG3__': d['uart_reg'][3],
        '__UART_IRQ__': d['uart_irq'],
        '__UART_PARENT__': d['uart_parent'],
        '__UART_FREQ__': d['uart_freq'],
        '__UART_SHIFT__': d['uart_shift'],
        '__UART_WIDTH__': d['uart_width'],
        '__VIO_REG0__': d['vio_reg'][0], '__VIO_REG1__': d['vio_reg'][1],
        '__VIO_REG2__': d['vio_reg'][2], '__VIO_REG3__': d['vio_reg'][3],
        '__VIO_IRQ__': d['vio_irq'],
        '__VIO_PARENT__': d['vio_parent'],
        '__CPU_ISA__': d['cpu_isa'],
        '__CPU_MMU__': d['cpu_mmu'],
    }

    code = template
    for k, v in values.items():
        code = code.replace(k, str(v))

    return code


def main():
    pdl_path = Path(__file__).parent.parent / 'pieces' / 'rvemu' / 'dtb_topology.pdl'
    output_path = Path(__file__).parent.parent / 'src' / 'dtb.c'

    if not pdl_path.exists():
        print(f"Error: PDL file not found at {pdl_path}")
        sys.exit(1)

    pdl_content = pdl_path.read_text()
    data = parse_pdl(pdl_content)
    code = generate_dtb_c(data)

    output_path.write_text(code)
    print(f"Generated {output_path}")


if __name__ == '__main__':
    main()
