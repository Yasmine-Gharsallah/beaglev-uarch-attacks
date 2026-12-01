/* =============================================================================
 * phase1_channel.c  —  read a whole BYTE out of the cache (single process)
 * =============================================================================
 * 8 cache lines = 8 bit-slots. To "send" a byte, touch (warm) the lines whose
 * bit is 1. To "receive", time all 8 lines: fast = that bit was 1.
 * This is the exact readout the AES attack later uses ("which table line is
 * hot?"). Here sender and receiver are two code blocks in ONE process, so you
 * see the mechanism with almost no noise.
 *
 *     gcc -O2 phase1_channel.c -o phase1_channel
 *     taskset -c 1 ./phase1_channel
 * ---------------------------------------------------------------------------*/
#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define EVICT_BYTES (4*1024*1024)
#define LINE        64
#define SLOT_STRIDE 512     /* space slots 512 B = 8 lines apart -> distinct   */
                            /* L1 sets, so they never evict each other         */
#define NBITS       8       /* 8 slots = 8 bits = 1 byte                       */
#define THRESHOLD   100     /* < this many cycles = a cache hit                */
#define TRIALS      5000    /* how many random bytes to send                   */

static volatile uint8_t g_sink;          /* keep discarded reads alive         */

/* time one read of *p (hit ~5, miss ~187) — see 01_core_primitives.md        */
static inline uint64_t time_access(const volatile uint8_t *p){
    uint64_t t0,t1; uint8_t v;
    __asm__ volatile("rdcycle %0":"=r"(t0)::"memory");
    v = *p;
    __asm__ volatile("rdcycle %0":"=r"(t1):"r"(v):"memory");
    g_sink = v; return t1 - t0;
}

static uint8_t *evict_buf;
/* evict everything (reset all slots to "cold") by reading a >L2 buffer        */
static void thrash_cache(void){
    uint8_t s=0;
    for(size_t i=0;i<EVICT_BYTES;i+=LINE) s += evict_buf[i];
    g_sink = s;
}

int main(void){
    evict_buf = malloc(EVICT_BYTES); memset(evict_buf,1,EVICT_BYTES);

    /* allocate the channel buffer and point 8 slots into it                  */
    uint8_t *chan;
    if (posix_memalign((void**)&chan, 4096, NBITS*SLOT_STRIDE)) return 1;
    memset(chan, 7, NBITS*SLOT_STRIDE);
    volatile uint8_t *slot[NBITS];
    for (int i=0;i<NBITS;i++) slot[i] = chan + i*SLOT_STRIDE;

    srand(1234);
    int bit_errors = 0, byte_errors = 0;

    for (int t=0; t<TRIALS; t++){
        uint8_t secret = rand() & 0xFF;       /* the byte we will send         */

        thrash_cache();                       /* 1. reset: all slots cold (=0) */

        /* 2. SENDER: warm the slot for each 1-bit of 'secret'                 */
        for (int i=0;i<NBITS;i++)
            if (secret & (1u<<i)) (void)*slot[i];   /* 1u<<i = mask for bit i  */

        /* 3. RECEIVER: time each slot; fast (<THRESHOLD) => that bit is 1     */
        uint8_t recv = 0;
        for (int i=0;i<NBITS;i++)
            if (time_access(slot[i]) < THRESHOLD) recv |= (1u<<i);

        /* score: XOR gives 1 in every position where sent and received differ*/
        uint8_t diff = secret ^ recv;
        if (diff){
            byte_errors++;
            for (int i=0;i<NBITS;i++) if (diff & (1u<<i)) bit_errors++;
        }
        if (t < 5)
            printf("trial %d: sent 0x%02X  recv 0x%02X  %s\n",
                   t, secret, recv, diff ? "MISMATCH":"ok");
    }

    long tot_bits = (long)TRIALS*NBITS;
    printf("\n%d bytes transmitted through the cache\n", TRIALS);
    printf("byte accuracy: %.3f%%   (%d wrong)\n",
           100.0*(TRIALS-byte_errors)/TRIALS, byte_errors);
    printf("bit  accuracy: %.4f%%   (%d / %ld bits wrong)\n",
           100.0*(tot_bits-bit_errors)/tot_bits, bit_errors, tot_bits);
    return 0;
}
