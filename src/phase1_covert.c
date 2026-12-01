/* Stage 1 covert channel: two processes (fork), same core, shared mmap page.
 * The message travels ONLY through cache presence (Evict+Reload). The shared
 * `seq` counter is used just for turn-taking, not to carry data bits.
 *
 *   Parent  = receiver : evict slots, then time them -> decode byte
 *   Child   = sender   : touch slots for the 1-bits of each byte
 * Both pinned to core 1 so they share one L1. Both use the same PRNG seed so
 * the receiver knows ground truth and can report accuracy + throughput.
 *
 * Build & run on the board:
 *     gcc -O2 phase1_covert.c -o phase1_covert
 *     ./phase1_covert
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sched.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/wait.h>

#define N           2000            /* bytes to transmit                       */
#define NBITS       8
#define EVICT_BYTES (4*1024*1024)
#define LINE        64
#define THRESHOLD   100             /* < this cycles = cache hit               */
#define SEED        9999
#define CORE        1

static volatile uint8_t g_sink;

static inline uint64_t time_access(const volatile uint8_t *p){
    uint64_t t0,t1; uint8_t v;
    __asm__ volatile("rdcycle %0":"=r"(t0)::"memory");
    v = *p;
    __asm__ volatile("rdcycle %0":"=r"(t1):"r"(v):"memory");
    g_sink = v; return t1 - t0;
}

static void pin(int core){
    cpu_set_t s; CPU_ZERO(&s); CPU_SET(core,&s);
    if (sched_setaffinity(0,sizeof(s),&s)) perror("setaffinity");
}

int main(void){
    size_t rsz = 8192;
    void *region = mmap(NULL, rsz, PROT_READ|PROT_WRITE,
                        MAP_SHARED|MAP_ANONYMOUS, -1, 0);
    if (region == MAP_FAILED){ perror("mmap"); return 1; }
    memset(region, 1, rsz);

    volatile uint64_t *seq = (volatile uint64_t*)region;   /* sync token, line 0 */
    *seq = 0;
    volatile uint8_t *slot[NBITS];                         /* data lines, strided */
    for (int i=0;i<NBITS;i++) slot[i] = (volatile uint8_t*)region + 512*(i+1);

    pid_t pid = fork();
    if (pid < 0){ perror("fork"); return 1; }

    if (pid == 0){
        /* ---------- SENDER (child) ---------- */
        pin(CORE);
        srand(SEED);
        for (int i=0;i<N;i++){
            uint8_t byte = rand() & 0xFF;
            while (*seq != (uint64_t)(2*i+1)) sched_yield();   /* wait "go"      */
            __sync_synchronize();
            for (int b=0;b<NBITS;b++)
                if (byte & (1u<<b)) (void)*slot[b];            /* transmit       */
            __sync_synchronize();
            *seq = 2*i+2;                                      /* signal "done"  */
        }
        _exit(0);
    }

    /* ---------- RECEIVER (parent) ---------- */
    pin(CORE);
    uint8_t *evict = malloc(EVICT_BYTES); memset(evict,1,EVICT_BYTES);
    srand(SEED);
    int bit_err=0, byte_err=0;
    struct timespec t0,t1; clock_gettime(CLOCK_MONOTONIC,&t0);

    for (int i=0;i<N;i++){
        uint8_t s=0;                                          /* evict slots     */
        for (size_t k=0;k<EVICT_BYTES;k+=LINE) s += evict[k];
        g_sink = s;
        __sync_synchronize();
        *seq = 2*i+1;                                         /* tell sender go  */
        while (*seq != (uint64_t)(2*i+2)) sched_yield();      /* wait sent       */
        __sync_synchronize();

        uint8_t recv = 0;                                     /* decode          */
        for (int b=0;b<NBITS;b++)
            if (time_access(slot[b]) < THRESHOLD) recv |= (1u<<b);

        uint8_t truth = rand() & 0xFF;
        uint8_t diff = truth ^ recv;
        if (diff){ byte_err++; for(int b=0;b<NBITS;b++) if(diff&(1u<<b)) bit_err++; }
        if (i<5) printf("byte %d: sent 0x%02X  recv 0x%02X  %s\n",
                        i, truth, recv, diff? "MISMATCH":"ok");
    }

    clock_gettime(CLOCK_MONOTONIC,&t1);
    double secs = (t1.tv_sec-t0.tv_sec)+(t1.tv_nsec-t0.tv_nsec)/1e9;
    waitpid(pid,NULL,0);

    long bits = (long)N*NBITS;
    printf("\n%d bytes across TWO processes (same core %d) via shared-memory Evict+Reload\n", N, CORE);
    printf("byte accuracy: %.2f%%   (%d wrong)\n", 100.0*(N-byte_err)/N, byte_err);
    printf("bit  accuracy: %.3f%%   (%d/%ld bits)\n", 100.0*(bits-bit_err)/bits, bit_err, bits);
    printf("time: %.3f s   raw throughput: %.0f bits/s\n", secs, bits/secs);
    return 0;
}
