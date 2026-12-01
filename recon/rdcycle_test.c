/* Phase 0: does the RISC-V cycle counter work from USER space?
 * This decides our whole timing strategy.
 *
 * Build & run ON THE BOARD:
 *     gcc -O2 rdcycle_test.c -o rdcycle_test && ./rdcycle_test
 *
 * Outcomes:
 *   - Prints two increasing numbers  -> great, use rdcycle everywhere.
 *   - "Illegal instruction" (SIGILL) -> counter blocked; we use a fallback timer.
 */
#include <stdio.h>
#include <stdint.h>

/* rdcycle reads the 64-bit cycle CSR on RV64. On some kernels this traps in
 * user mode (scounteren disabled) and the process dies with SIGILL. */
static inline uint64_t rdcycle(void) {
    uint64_t c;
    __asm__ volatile ("rdcycle %0" : "=r"(c));
    return c;
}

int main(void) {
    uint64_t a = rdcycle();
    /* a little work so the counter visibly advances */
    volatile uint64_t s = 0;
    for (int i = 0; i < 100000; i++) s += i;
    uint64_t b = rdcycle();

    printf("rdcycle works.\n");
    printf("  start  = %llu\n", (unsigned long long)a);
    printf("  end    = %llu\n", (unsigned long long)b);
    printf("  delta  = %llu cycles for 100000 adds\n", (unsigned long long)(b - a));
    return 0;
}
