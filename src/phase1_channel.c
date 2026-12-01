/* Phase 1 finale - read a whole BYTE out of the cache (Evict+Reload readout).
 *
 * 8 cache lines act as 8 bit-slots. To "send" byte b, we touch the lines whose
 * bit is 1 (they become cached). To "receive", we time all 8 lines: a fast line
 * means it was touched (bit=1), a slow line means it was not (bit=0).
 *
 * This is exactly how the AES attack reads which T-table line the victim used.
 * Here sender+receiver are one process so you see the mechanism with no noise.
 *
 * Build & run on the board:
 *     gcc -O2 phase1_channel.c -o phase1_channel
 *     taskset -c 1 ./phase1_channel
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define EVICT_BYTES (4*1024*1024)
#define LINE        64
#define SLOT_STRIDE 512         /* space the 8 slots 8 lines apart -> distinct  */
                                /* L1 sets, so they never evict each other.      */
#define NBITS       8
#define THRESHOLD   100         /* < this = cache hit (from Phase 1 histogram)   */
#define TRIALS      5000

static volatile uint8_t g_sink;

static inline uint64_t time_access(const volatile uint8_t *p){
    uint64_t t0,t1; uint8_t v;
    __asm__ volatile("rdcycle %0":"=r"(t0)::"memory");
    v = *p;
    __asm__ volatile("rdcycle %0":"=r"(t1):"r"(v):"memory");
    g_sink = v; return t1 - t0;
}

static uint8_t *evict_buf;
static void thrash_cache(void){                 /* evicts everything (our reset) */
    uint8_t s=0;
    for(size_t i=0;i<EVICT_BYTES;i+=LINE) s += evict_buf[i];
    g_sink = s;
}

int main(void){
    evict_buf = malloc(EVICT_BYTES); memset(evict_buf,1,EVICT_BYTES);

    /* channel buffer holds the 8 bit-slots */
    uint8_t *chan;
    if (posix_memalign((void**)&chan, 4096, NBITS*SLOT_STRIDE)) return 1;
    memset(chan, 7, NBITS*SLOT_STRIDE);
    volatile uint8_t *slot[NBITS];
    for (int i=0;i<NBITS;i++) slot[i] = chan + i*SLOT_STRIDE;

    srand(1234);
    int bit_errors = 0, byte_errors = 0;

    for (int t=0; t<TRIALS; t++){
        uint8_t secret = rand() & 0xFF;

        thrash_cache();                         /* reset: all slots uncached (=0) */

        /* ---- SENDER: touch a slot for each 1-bit of the secret ---- */
        for (int i=0;i<NBITS;i++)
            if (secret & (1u<<i)) (void)*slot[i];

        /* ---- RECEIVER: time each slot, fast = 1, slow = 0 ---- */
        uint8_t recv = 0;
        for (int i=0;i<NBITS;i++)
            if (time_access(slot[i]) < THRESHOLD) recv |= (1u<<i);

        /* score it */
        uint8_t diff = secret ^ recv;
        if (diff){ byte_errors++; for(int i=0;i<NBITS;i++) if(diff&(1u<<i)) bit_errors++; }

        if (t < 5)                              /* show the first few transmissions */
            printf("trial %d: sent 0x%02X  recv 0x%02X  %s\n",
                   t, secret, recv, diff? "MISMATCH":"ok");
    }

    long tot_bits = (long)TRIALS*NBITS;
    printf("\n%d bytes transmitted through the cache\n", TRIALS);
    printf("byte accuracy: %.3f%%   (%d wrong)\n",
           100.0*(TRIALS-byte_errors)/TRIALS, byte_errors);
    printf("bit  accuracy: %.4f%%   (%d / %ld bits wrong)\n",
           100.0*(tot_bits-bit_errors)/tot_bits, bit_errors, tot_bits);
    return 0;
}
