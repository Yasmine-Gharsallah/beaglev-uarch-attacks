/* =============================================================================
 * phase1_covert.c  —  TWO-PROCESS covert channel (Stage 1 milestone)
 * =============================================================================
 * Two SEPARATE processes (made with fork), pinned to the same core so they
 * share one L1 cache, exchange a message purely through cache state. There is
 * NO pipe, socket, or shared data value carrying the message — the bits ride
 * on "which cache lines are warm". A shared counter 'seq' only coordinates
 * whose turn it is (sender vs receiver); it never holds the message.
 *
 *     gcc -O2 phase1_covert.c -o phase1_covert
 *     ./phase1_covert        (it pins itself to core 1)
 * ---------------------------------------------------------------------------*/
#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>      /* fork            */
#include <sched.h>       /* sched_setaffinity, sched_yield */
#include <time.h>
#include <sys/mman.h>    /* mmap            */
#include <sys/wait.h>    /* waitpid         */

#define N           2000           /* bytes to transmit                        */
#define NBITS       8
#define EVICT_BYTES (4*1024*1024)
#define LINE        64
#define THRESHOLD   100            /* < this cycles = hit                      */
#define SEED        9999           /* both sides use it -> same message to score*/
#define CORE        1              /* both processes run on this core          */

static volatile uint8_t g_sink;

static inline uint64_t time_access(const volatile uint8_t *p){
    uint64_t t0,t1; uint8_t v;
    __asm__ volatile("rdcycle %0":"=r"(t0)::"memory");
    v=*p;
    __asm__ volatile("rdcycle %0":"=r"(t1):"r"(v):"memory");
    g_sink=v; return t1-t0;
}

/* lock this process to one CPU core (so both processes share one L1)          */
static void pin(int core){
    cpu_set_t s; CPU_ZERO(&s); CPU_SET(core,&s);
    if (sched_setaffinity(0,sizeof(s),&s)) perror("setaffinity");
}

int main(void){
    /* a memory region SHARED across fork (same physical pages in both procs) */
    size_t rsz = 8192;
    void *region = mmap(NULL, rsz, PROT_READ|PROT_WRITE,
                        MAP_SHARED|MAP_ANONYMOUS, -1, 0);
    if (region == MAP_FAILED){ perror("mmap"); return 1; }
    memset(region, 1, rsz);

    volatile uint64_t *seq = (volatile uint64_t*)region;   /* turn counter      */
    *seq = 0;
    volatile uint8_t *slot[NBITS];                         /* 8 data slots      */
    for (int i=0;i<NBITS;i++) slot[i] = (volatile uint8_t*)region + 512*(i+1);

    pid_t pid = fork();                 /* split into two processes            */
    if (pid < 0){ perror("fork"); return 1; }

    if (pid == 0){
        /* ---------- SENDER (child) ---------- */
        pin(CORE);
        srand(SEED);
        for (int i=0;i<N;i++){
            uint8_t byte = rand() & 0xFF;                /* byte i to send      */
            while (*seq != (uint64_t)(2*i+1)) sched_yield();  /* wait "go" (odd) */
            __sync_synchronize();                        /* memory fence        */
            for (int b=0;b<NBITS;b++)
                if (byte & (1u<<b)) (void)*slot[b];      /* transmit via cache  */
            __sync_synchronize();
            *seq = 2*i+2;                                /* signal "done" (even)*/
        }
        _exit(0);
    }

    /* ---------- RECEIVER (parent) ---------- */
    pin(CORE);
    uint8_t *evict = malloc(EVICT_BYTES); memset(evict,1,EVICT_BYTES);
    srand(SEED);                                         /* same stream -> truth*/
    int bit_err=0, byte_err=0;
    struct timespec t0,t1; clock_gettime(CLOCK_MONOTONIC,&t0);

    for (int i=0;i<N;i++){
        uint8_t s=0;                                     /* evict all 8 slots   */
        for (size_t k=0;k<EVICT_BYTES;k+=LINE) s += evict[k];
        g_sink = s;
        __sync_synchronize();
        *seq = 2*i+1;                                    /* tell sender "go"    */
        while (*seq != (uint64_t)(2*i+2)) sched_yield(); /* wait "done"         */
        __sync_synchronize();

        uint8_t recv = 0;                                /* decode by timing    */
        for (int b=0;b<NBITS;b++)
            if (time_access(slot[b]) < THRESHOLD) recv |= (1u<<b);

        uint8_t truth = rand() & 0xFF;                   /* same PRNG as sender */
        uint8_t diff = truth ^ recv;
        if (diff){ byte_err++; for(int b=0;b<NBITS;b++) if(diff&(1u<<b)) bit_err++; }
        if (i<5) printf("byte %d: sent 0x%02X  recv 0x%02X  %s\n",
                        i, truth, recv, diff? "MISMATCH":"ok");
    }

    clock_gettime(CLOCK_MONOTONIC,&t1);
    double secs = (t1.tv_sec-t0.tv_sec)+(t1.tv_nsec-t0.tv_nsec)/1e9;
    waitpid(pid,NULL,0);                                 /* reap the child      */

    long bits = (long)N*NBITS;
    printf("\n%d bytes across TWO processes (same core %d)\n", N, CORE);
    printf("byte accuracy: %.2f%%   (%d wrong)\n", 100.0*(N-byte_err)/N, byte_err);
    printf("bit  accuracy: %.3f%%   (%d/%ld bits)\n", 100.0*(bits-bit_err)/bits, bit_err, bits);
    printf("time: %.3f s   throughput: %.0f bits/s\n", secs, bits/secs);
    return 0;
}
