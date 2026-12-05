#ifndef EFI_H
#define EFI_H

#include <stdint.h>

/* EFI boot kernel entry */
int efi_boot_kernel(CPU *cpu, const char *kernel_path, const char *initrd_path,
                     uint64_t dtb_addr, const char *bootargs);

#endif