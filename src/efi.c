#include "cpu.h"
#include "efi.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>

/* EFI constants */
#define EFI_SUCCESS 0
#define EFI_LOAD_ERROR 1
#define EFI_INVALID_PARAMETER 2
#define EFI_UNSUPPORTED 3
#define EFI_BUFFER_TOO_SMALL 5

/* EFI Memory Types */
#define EfiReservedMemoryType 0
#define EfiLoaderCode 1
#define EfiLoaderData 2
#define EfiBootServicesCode 3
#define EfiBootServicesData 4
#define EfiRuntimeServicesCode 5
#define EfiRuntimeServicesData 6
#define EfiConventionalMemory 7
#define EfiUnusableMemory 8
#define EfiACPIReclaimMemory 9
#define EfiACPIMemoryNVS 10
#define EfiMemoryMappedIO 11
#define EfiMemoryMappedIOPortSpace 12
#define EfiPalCode 13

/* EFI Table Headers */
typedef struct {
    uint64_t Signature;
    uint32_t Revision;
    uint32_t HeaderSize;
    uint32_t CRC32;
    uint32_t Reserved;
} EFI_TABLE_HEADER;

typedef struct {
    EFI_TABLE_HEADER Hdr;
    uint64_t FirmwareVendor;
    uint32_t FirmwareRevision;
    uint64_t ConsoleInHandle;
    uint64_t ConIn;
    uint64_t ConsoleOutHandle;
    uint64_t ConOut;
    uint64_t StandardErrorHandle;
    uint64_t StdErr;
    uint64_t RuntimeServices;
    uint64_t BootServices;
    uint64_t NumberOfTableEntries;
    uint64_t ConfigurationTable;
} EFI_SYSTEM_TABLE;

typedef struct {
    EFI_TABLE_HEADER Hdr;
    uint64_t RaiseTPL;
    uint64_t RestoreTPL;
    uint64_t AllocatePages;
    uint64_t FreePages;
    uint64_t GetMemoryMap;
    uint64_t AllocatePool;
    uint64_t FreePool;
    uint64_t CreateEvent;
    uint64_t SetTimer;
    uint64_t WaitForEvent;
    uint64_t SignalEvent;
    uint64_t CloseEvent;
    uint64_t CheckEvent;
    uint64_t InstallProtocolInterface;
    uint64_t ReinstallProtocolInterface;
    uint64_t UninstallProtocolInterface;
    uint64_t HandleProtocol;
    uint64_t RegisterProtocolNotify;
    uint64_t LocateHandle;
    uint64_t LocateDevicePath;
    uint64_t InstallConfigurationTable;
    uint64_t LoadImage;
    uint64_t StartImage;
    uint64_t Exit;
    uint64_t UnloadImage;
    uint64_t ExitBootServices;
    uint64_t GetNextMonotonicCount;
    uint64_t Stall;
    uint64_t SetWatchdogTimer;
    uint64_t ConnectController;
    uint64_t DisconnectController;
    uint64_t OpenProtocol;
    uint64_t CloseProtocol;
    uint64_t OpenProtocolInformation;
    uint64_t ProtocolsPerHandle;
    uint64_t LocateHandleBuffer;
    uint64_t LocateProtocol;
    uint64_t InstallMultipleProtocolInterfaces;
    uint64_t UninstallMultipleProtocolInterfaces;
    uint64_t CalculateCrc32;
    uint64_t CopyMem;
    uint64_t SetMem;
    uint64_t CreateEventEx;
} EFI_BOOT_SERVICES;

/* EFI Memory Descriptor */
typedef struct {
    uint32_t Type;
    uint32_t Pad;
    uint64_t PhysicalStart;
    uint64_t VirtualStart;
    uint64_t NumberOfPages;
    uint64_t Attribute;
} EFI_MEMORY_DESCRIPTOR;

/* Loaded Image Protocol */
typedef struct {
    uint64_t Revision;
    uint64_t ParentHandle;
    uint64_t SystemTable;
    uint64_t DeviceHandle;
    uint64_t FilePath;
    uint64_t Reserved;
    uint32_t LoadOptionsSize;
    uint64_t LoadOptions;
    uint64_t ImageBase;
    uint64_t ImageSize;
    uint64_t ImageCodeType;
    uint64_t ImageDataType;
    uint64_t Unload;
} EFI_LOADED_IMAGE_PROTOCOL;

/* Forward declarations */
static uint64_t efi_get_memory_map(CPU *cpu, uint64_t *MemoryMapSize,
                                    EFI_MEMORY_DESCRIPTOR *MemoryMap,
                                    uint64_t *MapKey,
                                    uint64_t *DescriptorSize,
                                    uint32_t *DescriptorVersion);
static uint64_t efi_exit_boot_services(CPU *cpu, uint64_t ImageHandle, uint64_t MapKey);
static uint64_t efi_stall(CPU *cpu, uint64_t Microseconds);
static uint64_t efi_allocate_pages(CPU *cpu, uint32_t Type, uint32_t MemoryType,
                                    uint64_t Pages, uint64_t *Memory);
static uint64_t efi_free_pages(CPU *cpu, uint64_t Memory, uint64_t Pages);

/* Simple EFI runtime data */
static struct {
    uint64_t system_table;
    uint64_t boot_services;
    uint64_t memory_map_key;
    uint64_t next_descriptor;
    uint64_t boot_services_exited;
} efi_data;

/* Memory map entries */
#define MAX_EFI_MEMORY_ENTRIES 32
static EFI_MEMORY_DESCRIPTOR efi_memory_map[MAX_EFI_MEMORY_ENTRIES];
static int efi_memory_entries = 0;

/* Initialize EFI memory map */
static void efi_init_memory_map(CPU *cpu)
{
    efi_memory_entries = 0;
    DRAM *dram = &cpu->bus.dram;

    /* Conventional memory: DRAM_BASE to DRAM_BASE + size */
    efi_memory_map[efi_memory_entries++] = (EFI_MEMORY_DESCRIPTOR){
        .Type = EfiConventionalMemory,
        .PhysicalStart = DRAM_BASE,
        .VirtualStart = DRAM_BASE,
        .NumberOfPages = dram->size / 4096,
        .Attribute = 0xF /* EFI_MEMORY_RUNTIME | EFI_MEMORY_WB */
    };

    /* Memory mapped I/O regions */
    efi_memory_map[efi_memory_entries++] = (EFI_MEMORY_DESCRIPTOR){
        .Type = EfiMemoryMappedIO,
        .PhysicalStart = 0x02000000, /* CLINT */
        .VirtualStart = 0x02000000,
        .NumberOfPages = 0x10000 / 4096,
        .Attribute = 0x0
    };

    efi_memory_map[efi_memory_entries++] = (EFI_MEMORY_DESCRIPTOR){
        .Type = EfiMemoryMappedIO,
        .PhysicalStart = 0x0C000000, /* PLIC */
        .VirtualStart = 0x0C000000,
        .NumberOfPages = 0x400000 / 4096,
        .Attribute = 0x0
    };

    efi_memory_map[efi_memory_entries++] = (EFI_MEMORY_DESCRIPTOR){
        .Type = EfiMemoryMappedIO,
        .PhysicalStart = 0x10000000, /* UART */
        .VirtualStart = 0x10000000,
        .NumberOfPages = 0x100 / 4096,
        .Attribute = 0x0
    };

    efi_memory_map[efi_memory_entries++] = (EFI_MEMORY_DESCRIPTOR){
        .Type = EfiMemoryMappedIO,
        .PhysicalStart = 0x10001000, /* VIRTIO */
        .VirtualStart = 0x10001000,
        .NumberOfPages = 0x1000 / 4096,
        .Attribute = 0x0
    };

    /* Kernel and initrd memory (will be filled later) */
}

/* EFI GetMemoryMap implementation */
static uint64_t efi_get_memory_map(CPU *cpu, uint64_t *MemoryMapSize,
                                    EFI_MEMORY_DESCRIPTOR *MemoryMap,
                                    uint64_t *MapKey,
                                    uint64_t *DescriptorSize,
                                    uint32_t *DescriptorVersion)
{
    uint64_t needed = efi_memory_entries * sizeof(EFI_MEMORY_DESCRIPTOR);
    if (*MemoryMapSize < needed) {
        *MemoryMapSize = needed;
        *DescriptorSize = sizeof(EFI_MEMORY_DESCRIPTOR);
        *DescriptorVersion = 1;
        return EFI_BUFFER_TOO_SMALL;
    }

    memcpy(MemoryMap, efi_memory_map, needed);
    *MemoryMapSize = needed;
    *MapKey = (uint64_t)(uintptr_t)efi_memory_map; /* Use address as key */
    *DescriptorSize = sizeof(EFI_MEMORY_DESCRIPTOR);
    *DescriptorVersion = 1;
    return EFI_SUCCESS;
}

/* EFI ExitBootServices implementation */
static uint64_t efi_exit_boot_services(CPU *cpu, uint64_t ImageHandle, uint64_t MapKey)
{
    if (MapKey != (uint64_t)(uintptr_t)efi_memory_map) {
        return EFI_INVALID_PARAMETER;
    }
    efi_data.boot_services_exited = 1;
    return EFI_SUCCESS;
}

/* EFI Stall implementation */
static uint64_t efi_stall(CPU *cpu, uint64_t Microseconds)
{
    /* No-op for now */
    return EFI_SUCCESS;
}

/* EFI AllocatePages implementation */
static uint64_t efi_allocate_pages(CPU *cpu, uint32_t Type, uint32_t MemoryType,
                                    uint64_t Pages, uint64_t *Memory)
{
    DRAM *dram = &cpu->bus.dram;
    uint64_t size = Pages * 4096;
    uint64_t pa = dram_alloc(dram, size, 4096);
    if (!pa) {
        return EFI_LOAD_ERROR;
    }
    *Memory = pa;
    return EFI_SUCCESS;
}

/* EFI FreePages implementation */
static uint64_t efi_free_pages(CPU *cpu, uint64_t Memory, uint64_t Pages)
{
    /* No-op for now */
    return EFI_SUCCESS;
}

/* EFI System Table setup */
static uint64_t efi_setup_system_table(CPU *cpu)
{
    DRAM *dram = &cpu->bus.dram;
    uint64_t st_addr = dram_alloc(&cpu->bus.dram, sizeof(EFI_SYSTEM_TABLE), 8);
    uint64_t bs_addr = dram_alloc(&cpu->bus.dram, sizeof(EFI_BOOT_SERVICES), 8);

    EFI_SYSTEM_TABLE st = {0};
    st.Hdr.Signature = 0x5453595320494249ULL; /* "IBI SYST" */
    st.Hdr.Revision = 0x20000; /* UEFI 2.0 */
    st.Hdr.HeaderSize = sizeof(EFI_SYSTEM_TABLE);
    st.BootServices = bs_addr;

    EFI_BOOT_SERVICES bs = {0};
    bs.Hdr.Signature = 0x5352544220494249ULL; /* "IBI BRT" */
    bs.Hdr.Revision = 0x20000;
    bs.Hdr.HeaderSize = sizeof(EFI_BOOT_SERVICES);
    bs.GetMemoryMap = (uint64_t)(uintptr_t)efi_get_memory_map;
    bs.ExitBootServices = (uint64_t)(uintptr_t)efi_exit_boot_services;
    bs.Stall = (uint64_t)(uintptr_t)efi_stall;
    bs.AllocatePages = (uint64_t)(uintptr_t)efi_allocate_pages;
    bs.FreePages = (uint64_t)(uintptr_t)efi_free_pages;

    /* Write to DRAM */
    memcpy(dram->mem + (st_addr - DRAM_BASE), &st, sizeof(st));
    memcpy(dram->mem + (bs_addr - DRAM_BASE), &bs, sizeof(bs));

    efi_data.system_table = st_addr;
    efi_data.boot_services = bs_addr;
    return st_addr;
}

/* Parse PE32+ executable and load segments */
static int efi_load_pe_image(CPU *cpu, const char *path, uint64_t *entry_out, uint64_t *base_out)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "unable to open %s\n", path);
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -1;
    }
    long sz = ftell(f);
    if (sz < 0) {
        fclose(f);
        return -1;
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    uint64_t size = (uint64_t)sz;
    uint8_t *buf = malloc((size_t)size);
    if (!buf) {
        fclose(f);
        return -1;
    }
    if (fread(buf, 1, (size_t)size, f) != (size_t)size) {
        free(buf);
        fclose(f);
        return -1;
    }
    fclose(f);

    /* Parse PE header */
    uint32_t pe_offset = *(uint32_t*)(buf + 60);
    if (pe_offset >= size - 4 || memcmp(buf + pe_offset, "PE\0\0", 4) != 0) {
        free(buf);
        return -1;
    }

    uint16_t machine = *(uint16_t*)(buf + pe_offset + 4);
    if (machine != 0x5064) { /* RISC-V */
        free(buf);
        return -1;
    }

    uint16_t num_sections = *(uint16_t*)(buf + pe_offset + 6);
    uint16_t opt_header_size = *(uint16_t*)(buf + pe_offset + 20);
    uint32_t entry_point = *(uint32_t*)(buf + pe_offset + 40);
    uint64_t image_base = *(uint64_t*)(buf + pe_offset + 48);
    uint32_t size_of_image = *(uint32_t*)(buf + pe_offset + 56);
    uint32_t size_of_headers = *(uint32_t*)(buf + pe_offset + 60);

    printf("[EFI] Image base: 0x%lx, entry: 0x%x, sections: %d, size: 0x%x\n",
           image_base, entry_point, num_sections, size_of_image);
    fflush(stdout);

    /* Choose load address in DRAM (identity mapping) */
    uint64_t load_base = DRAM_BASE + 0x200000; /* 2MB into DRAM */
    uint64_t base_delta = load_base - image_base;

    printf("[EFI] Loading at physical base: 0x%lx (delta 0x%lx)\n", load_base, base_delta);
    fflush(stdout);

    /* Load sections */
    uint8_t *sec_ptr = buf + pe_offset + 24 + opt_header_size;
    for (int i = 0; i < num_sections; i++) {
        char *name = (char*)(sec_ptr + i * 40);
        uint32_t vsize = *(uint32_t*)(sec_ptr + i * 40 + 8);
        uint32_t vaddr = *(uint32_t*)(sec_ptr + i * 40 + 12);
        uint32_t size = *(uint32_t*)(sec_ptr + i * 40 + 16);
        uint32_t offset = *(uint32_t*)(sec_ptr + i * 40 + 20);
        uint32_t flags = *(uint32_t*)(sec_ptr + i * 40 + 36);

        uint64_t pa = load_base + vaddr;
        if (size > 0 && offset < size) {
            if (pa - DRAM_BASE + size > cpu->bus.dram.size) {
                fprintf(stderr, "[EFI] Section %s exceeds DRAM\n", name);
                free(buf);
                return -1;
            }
            memcpy(cpu->bus.dram.mem + (pa - DRAM_BASE), buf + offset, size);
            printf("[EFI] Loaded section %s: vaddr=0x%x pa=0x%lx size=0x%x\n", name, vaddr, pa, size);
            fflush(stdout);
        }
    }

    free(buf);

    *entry_out = load_base + entry_point + 0xffffffff00000000ull;
    *base_out = load_base;
    return 0;
}

/* EFI boot kernel entry */
int efi_boot_kernel(CPU *cpu, const char *kernel_path, const char *initrd_path,
                     uint64_t dtb_addr, const char *bootargs)
{
    printf("[EFI] Setting up EFI boot services...\n");
    fflush(stdout);

    /* Initialize EFI data */
    memset(&efi_data, 0, sizeof(efi_data));
    efi_init_memory_map(cpu);

    /* Set up EFI system table */
    uint64_t st_addr = efi_setup_system_table(cpu);
    if (!st_addr) {
        fprintf(stderr, "Failed to setup EFI system table\n");
        return -1;
    }

    /* Load kernel PE image */
    uint64_t entry, base;
    if (efi_load_pe_image(cpu, kernel_path, &entry, &base) < 0) {
        fprintf(stderr, "Failed to load kernel PE image\n");
        return -1;
    }

    printf("[EFI] Kernel entry: 0x%lx, base: 0x%lx\n", entry, base);
    fflush(stdout);

    /* Load initrd if provided */
    uint64_t initrd_start = 0, initrd_end = 0;
    if (initrd_path) {
        initrd_start = DRAM_BASE + cpu->bus.dram.size - 8 * 1024 * 1024ull;
        uint64_t e = initrd_start;
        if (load_image(cpu, initrd_path, initrd_start, &e, NULL) < 0) {
            fprintf(stderr, "Failed to load initrd\n");
            return -1;
        }
        initrd_end = initrd_start + /* initrd size from load_image */ 0;
        /* Note: initrd size not returned by load_image, need to fix */
        FILE *f = fopen(initrd_path, "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            long n = ftell(f);
            fclose(f);
            if (n > 0) initrd_end = initrd_start + n;
        }
    }

    /* Generate DTB if needed */
    if (dtb_addr == 0) {
        dtb_addr = DRAM_BASE + cpu->bus.dram.size - 2 * 1024 * 1024ull;
        uint64_t dtsz = 0;
        if (generate_dtb(cpu, cpu->bus.dram.size, initrd_start, initrd_end, bootargs, dtb_addr, &dtsz) < 0) {
            fprintf(stderr, "Failed to generate DTB\n");
            return -1;
        }
    }

    /* Set up EFI boot arguments */
    /* System table virtual address = physical + 0xffffffff00000000 (identity mapping offset) */
    uint64_t system_table_virt = efi_data.system_table + 0xffffffff00000000ull;
    cpu->regs[10] = 0; /* ImageHandle */
    cpu->regs[11] = system_table_virt; /* SystemTable */

    /* Set up CPU for EFI entry */
    cpu->priv = PRIV_S;
    cpu->sbi = 1;
    cpu->csr[MSTATUS] = (2ULL << 32) | (2ULL << 34) | MSTATUS_FS_INITIAL | MSTATUS_SPIE | MSTATUS_SIE;
    cpu->csr[MIDELEG] = MIP_SSIP | MIP_STIP | MIP_SEIP | MIP_MTIP;
    cpu->csr[MEDELEG] = 0xffff;
    cpu->csr[MENVCFG] = MENVCFG_STCE | MENVCFG_ADUE;
    cpu->csr[MCOUNTEREN] = 0x7;
    cpu->csr[SATP] = mmu_setup_identity_page_tables(cpu);
    cpu->pc = entry; /* EFI entry point */

    printf("[EFI] Starting kernel at 0x%lx with SystemTable=0x%lx\n", entry, efi_data.system_table);
    return 0;
}