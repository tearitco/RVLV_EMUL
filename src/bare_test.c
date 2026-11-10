/* bare_test.c - Minimal bare-metal test for rvemu */
typedef unsigned long uint64_t;
typedef unsigned int uint32_t;
typedef unsigned char uint8_t;

/* UART base address (ns16550a at 0x10000000) */
#define UART_BASE 0x10000000
#define UART_THR (UART_BASE + 0)
#define UART_LSR (UART_BASE + 5)

static inline void uart_putc(char c) {
    while ((*(volatile unsigned char*)(0x10000000 + 5) & 0x20) == 0);
    *(volatile unsigned char*)(0x10000000 + 0) = c;
}

static void uart_puts(const char *s) {
    while (*s) {
        while ((*(volatile unsigned char*)(0x10000000 + 5) & 0x20) == 0);
        *(volatile unsigned char*)(0x10000000 + 0) = *s++;
    }
}

void main(void) {
    /* Test 1: Write hello message */
    const char *msg = "\n=== Bare-metal test starting ===\n";
    for (const char *p = msg; *p; p++) {
        while ((*(volatile unsigned char*)(0x10000000 + 5) & 0x20) == 0);
        *(volatile unsigned char*)(0x10000000 + 0) = *p;
    }

    /* Test 2: Simple loop */
    for (int i = 0; i < 5; i++) {
        const char *p = "Count: ";
        while (*p) {
            while ((*(volatile unsigned char*)(0x10000000 + 5) & 0x20) == 0);
            *(volatile unsigned char*)(0x10000000 + 0) = *p++;
        }
        char tmp[3]; int t = 0;
        int n = i;
        if (n == 0) {
            while ((*(volatile unsigned char*)(0x10000000 + 5) & 0x20) == 0);
            *(volatile unsigned char*)(0x10000000 + 0) = '0';
        } else {
            char tmp[3]; int t = 0;
            int n = i;
            while (n) { tmp[t++] = '0' + n % 10; n /= 10; }
            while (t--) {
                while ((*(volatile unsigned char*)(0x10000000 + 5) & 0x20) == 0);
                *(volatile unsigned char*)(0x10000000 + 0) = tmp[t];
            }
        }
        while ((*(volatile unsigned char*)(0x10000000 + 5) & 0x20) == 0);
        *(volatile unsigned char*)(0x10000000 + 0) = '\n';
    }

    /* Test 3: Memory test */
    volatile unsigned long long *mem = (volatile unsigned long long*)0x80000000;
    mem[100] = 0xDEADBEEFDEADBEEFull;
    if (mem[100] == 0xDEADBEEFDEADBEEFull) {
        const char *p = "Memory test: PASS\n";
        while (*p) {
            while ((*(volatile unsigned char*)(0x10000000 + 5) & 0x20) == 0);
            *(volatile unsigned char*)(0x10000000 + 0) = *p++;
        }
    } else {
        const char *p = "Memory test: FAIL\n";
        while (*p) {
            while ((*(volatile unsigned char*)(0x10000000 + 5) & 0x20) == 0);
            *(volatile unsigned char*)(0x10000000 + 0) = *p++;
        }
    }

    const char *p = "=== Bare-metal test complete ===\n";
    while (*p) {
        while ((*(volatile unsigned char*)(0x10000000 + 5) & 0x20) == 0);
        *(volatile unsigned char*)(0x10000000 + 0) = *p++;
    }

    /* Halt */
    asm volatile ("wfi");
    while (1) asm volatile ("wfi");
}