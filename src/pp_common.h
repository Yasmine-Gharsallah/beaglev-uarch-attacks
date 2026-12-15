/* pp_common.h — shared GEOMETRY + primitives for the no-shared-memory,
 * cache-synchronized cross-core covert channel (Prime+Probe).
 *
 * This header is #included at COMPILE TIME by both xcore_pp_sender.c and
 * xcore_pp_receiver.c. That is NOT shared memory: each program gets its own
 * private copy of these constants and its own private huge-page pool at run
 * time. The two processes share nothing in memory — they only agree, by
 * convention (these constants), on WHICH L2 cache sets to use.
 *
 * KEY IDEA — agreeing on a cache set without shared memory:
 *   The L2 set is chosen by physical address bits [15:6]. A 2 MB huge page is
 *   2 MB-aligned, so virtual[20:0] == physical[20:0]. Therefore the SAME offset
 *   inside two DIFFERENT huge pages (one per process) has the same bits [15:6]
 *   -> maps to the SAME physical L2 set. The sender touching its line and the
 *   receiver touching its line collide in that shared set, with no shared memory.
 *
 * Per set we keep two DISJOINT groups of congruent lines (all 64 KB-strided, so
 * all share bits [15:6] = same set):
 *   - PRIME lines  (indices [0, PRIME_N))        : the receiver fills+times these
 *   - EVICT lines  (indices [EVICT_BASE, EV_N))  : a sender uses these to evict
 * They are different ADDRESSES in the same SET, so eviction is real (touching the
 * evict group pushes the prime group out), yet neither process reads the other's.
 */
#ifndef PP_COMMON_H
#define PP_COMMON_H
#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sched.h>
#include <time.h>
#include <sys/mman.h>
#ifndef MAP_HUGETLB
#define MAP_HUGETLB 0x40000
#endif

#define HPAGE     (2*1024*1024)
#define EV_PAGES  2                 /* private huge pages per process (the pool)  */
#define EV_PER_HP 32                /* congruent lines per huge page (64 KB apart)*/
#define EV_N      (EV_PAGES*EV_PER_HP)   /* 64 congruent lines per set            */
#define PRIME_N   16                /* lines the receiver primes + probes per set */
#define EVICT_BASE 16               /* evict group starts here...                 */
#define EVICT_N   48                /* ...48 lines (16+48 = 64 = EV_N), DISJOINT   */

#define NBITS   8                   /* 8 data sets = 8 bits per byte               */
#define SET_REQ (NBITS)             /* set index 8: receiver->sender "go" strobe   */
#define SET_ACK (NBITS+1)           /* set index 9: sender->receiver "done" strobe */
#define SET_CAL (NBITS+2)           /* set index 10: NEUTRAL set, used ONLY for
                                     * self-calibration. Nobody ever signals here,
                                     * so a partner's strobing can't corrupt the
                                     * fast/slow threshold measurement.            */
#define NSETS   (NBITS+3)           /* 11 cache sets total                         */

/* Offsets within each process's own huge page. Spaced 0x400 (=bit 10) so every
 * set has a DISTINCT index [15:6] (independent sets), all < 0x10000 so the
 * 64 KB-strided congruent lines fit inside the huge page. Agreed by convention. */
static const size_t SET_OFF[NSETS] = {
    0x1000,0x1400,0x1800,0x1C00,0x2000,0x2400,0x2800,0x2C00, /* data bits 0..7 */
    0x0400,                                                   /* REQ            */
    0x0800,                                                   /* ACK            */
    0x3000                                                    /* CAL (neutral)  */
};

#define CORE_RX 0
#define CORE_TX 1
#define SEED    1234                /* both sides: identical known-byte stream    */
#define WARMUP  100                 /* rounds to let the handshake lock (unscored) */
#define NBYTES  1000                /* scored data bytes                           */
#define SPIN_GUARD 50000000u        /* break a spin-wait after this many tries     */

static volatile uint8_t g_sink;     /* defeats dead-code elimination at -O2        */

static inline uint64_t rdcycle(void){
    uint64_t a; __asm__ volatile("rdcycle %0":"=r"(a)::"memory"); return a;
}
static void pin(int core){
    cpu_set_t s; CPU_ZERO(&s); CPU_SET(core,&s);
    if(sched_setaffinity(0,sizeof s,&s)) perror("pin");
}
static int cmp_u64(const void*a,const void*b){
    uint64_t x=*(const uint64_t*)a,y=*(const uint64_t*)b; return (x>y)-(x<y);
}
static uint64_t med(uint64_t*v,int n){ qsort(v,n,sizeof v[0],cmp_u64); return v[n/2]; }

/* per-process private pool + the 10 congruent line groups */
static uint8_t *g_pool;
static volatile uint8_t *g_set[NSETS][EV_N];

static int pp_init(void){
    g_pool = mmap(NULL,(size_t)EV_PAGES*HPAGE,PROT_READ|PROT_WRITE,
                  MAP_PRIVATE|MAP_ANONYMOUS|MAP_HUGETLB,-1,0);
    if(g_pool==MAP_FAILED){ perror("mmap pool HUGETLB (reserve huge pages first!)"); return -1; }
    memset(g_pool,1,(size_t)EV_PAGES*HPAGE);
    for(int s=0;s<NSETS;s++){
        int idx=0;
        for(int hp=0;hp<EV_PAGES;hp++)
            for(int k=0;k<EV_PER_HP;k++)
                g_set[s][idx++]=(volatile uint8_t*)g_pool
                    + (size_t)hp*HPAGE + SET_OFF[s] + (size_t)k*0x10000;
    }
    return 0;
}

/* PRIME: fill the set with our prime lines (and warm them in L2).               */
static inline void prime_set(int s){
    uint8_t v=0; for(int k=0;k<PRIME_N;k++) v+=*g_set[s][k]; g_sink=v;
}
/* EVICT: touch the DISJOINT evict group -> pushes the prime lines out of the set */
static inline void evict_set(int s){
    uint8_t v=0; for(int k=EVICT_BASE;k<EVICT_BASE+EVICT_N;k++) v+=*g_set[s][k]; g_sink=v;
}
/* PROBE: re-read the prime lines, return TOTAL cycles. High => they were evicted
 * => someone touched this set since we primed it. (Also re-primes as a side
 * effect, which is fine: each use is the last touch of the set that round.)     */
static inline uint64_t probe_set(int s){
    uint64_t t0=rdcycle(); uint8_t v=0;
    for(int k=0;k<PRIME_N;k++) v+=*g_set[s][k];
    uint64_t t1=rdcycle(); g_sink=v; return t1-t0;
}

/* ---- clocked-synchronization helpers (CLOCK_MONOTONIC is system-wide, so both
 * processes share ONE timeline -> no relative drift, no handshake needed) ---- */
#define FRAME_NS  100000ull            /* 100 us per 1-bit frame                   */
#define REPEAT    3                    /* send each byte this many times; the
                                        * receiver majority-votes each bit across
                                        * the copies. Random single-shot errors
                                        * (~6%) collapse to ~1% after a 3-vote.    */
#define ALIGN_NS  5000000000ull        /* 5 s rendezvous quantum: both sides derive
                                        * the SAME start time from the shared clock */
static inline uint64_t now_ns(void){
    struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000000000ull + (uint64_t)t.tv_nsec;
}
static inline void busy_until(uint64_t deadline_ns){ while(now_ns() < deadline_ns){ } }
/* next multiple of ALIGN_NS strictly in the future: both sides compute the same
 * value if launched within the same ALIGN window (seconds apart is fine). */
static inline uint64_t rendezvous_ns(void){ return (now_ns()/ALIGN_NS + 1)*ALIGN_NS; }

/* LOCAL self-calibration (no communication): measure this process's own
 * fast (primed, resident) vs slow (primed then self-evicted) probe times on set
 * `s`, and return the midpoint threshold. Robust to run/board drift.            */
static uint64_t self_calibrate(int s){
    enum{C=500}; static uint64_t f[C],sl[C];
    for(int i=0;i<C;i++){ prime_set(s);                 f[i]=probe_set(s); }
    for(int i=0;i<C;i++){ prime_set(s); evict_set(s);   sl[i]=probe_set(s); }
    uint64_t mf=med(f,C), ms=med(sl,C);
    uint64_t thr=(mf+ms)/2; if(thr<=mf+2) thr=mf+3;
    fprintf(stderr,"[cal set %d] probe fast(resident)=%llu  slow(evicted)=%llu  -> thresh=%llu\n",
        s,(unsigned long long)mf,(unsigned long long)ms,(unsigned long long)thr);
    return thr;
}
#endif /* PP_COMMON_H */
