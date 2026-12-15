/* =============================================================================
 * pp_common.h  —  THE ENGINE for the shared-nothing cache covert channel
 * =============================================================================
 * BEGINNER-ANNOTATED COPY. Same code as src/pp_common.h; the extra comments
 * explain both the idea and the C. See docs/code/10_xcore_pp_clk.md for the
 * full design writeup.
 *
 * This header is #included at COMPILE TIME by both the sender and the receiver.
 * That is NOT shared memory: each program gets its own private copy of these
 * constants and, at run time, its own private huge pages. The two processes
 * share only KNOWLEDGE (the same cache-set offsets) plus the hardware cache.
 * ---------------------------------------------------------------------------*/
#ifndef PP_COMMON_H          /* include guard: don't paste this twice          */
#define PP_COMMON_H
#define _GNU_SOURCE          /* unlock Linux-only calls (sched_setaffinity...)  */

#include <stdio.h>           /* printf, perror                                  */
#include <stdint.h>          /* uint8_t, uint64_t                               */
#include <stdlib.h>          /* qsort, rand, srand                              */
#include <string.h>          /* memset                                          */
#include <unistd.h>          /* (misc POSIX)                                    */
#include <sched.h>           /* sched_setaffinity (pin to a core)               */
#include <time.h>            /* clock_gettime                                   */
#include <sys/mman.h>        /* mmap                                            */
#ifndef MAP_HUGETLB
#define MAP_HUGETLB 0x40000  /* the flag that asks mmap for a 2 MB huge page    */
#endif

/* ---- cache geometry -------------------------------------------------------
 * A "set" is one slot of the L2 cache. Each set we use owns 64 "congruent"
 * lines (addresses that all map to that same physical set). We split the 64
 * into two DISJOINT groups so eviction is real:                              */
#define HPAGE     (2*1024*1024)        /* 2 MB huge page                       */
#define EV_PAGES  2                    /* each process mmaps 2 private huge pages */
#define EV_PER_HP 32                   /* 32 congruent lines per huge page      */
#define EV_N      (EV_PAGES*EV_PER_HP) /* = 64 congruent lines per set          */
#define PRIME_N   16                   /* lines the receiver PRIMES + PROBES    */
#define EVICT_BASE 16                  /* the EVICT group starts here...        */
#define EVICT_N   48                   /* ...48 lines (16+48 = 64), DISJOINT    */

/* ---- which sets we use ----------------------------------------------------
 * 8 data sets (one per bit) + a couple of leftovers + a neutral calibration
 * set. SET_REQ/SET_ACK were used by the old cache-handshake attempts; the
 * clocked channel uses only the 8 data sets and SET_CAL.                     */
#define NBITS   8
#define SET_REQ (NBITS)      /* 8  (unused in the clocked version)             */
#define SET_ACK (NBITS+1)    /* 9  (unused in the clocked version)             */
#define SET_CAL (NBITS+2)    /* 10 neutral set: ONLY used for self-calibration */
#define NSETS   (NBITS+3)    /* 11 sets total                                  */

/* The AGREEMENT: both programs compile this same table, so both compute the
 * same physical L2 sets with zero communication. Offsets are 0x400 apart (so
 * each has a distinct set index) and < 0x10000 (so the 64 congruent lines fit
 * inside the huge page). Same offset in two different huge pages => same set. */
static const size_t SET_OFF[NSETS] = {
    0x1000,0x1400,0x1800,0x1C00,0x2000,0x2400,0x2800,0x2C00, /* data bits 0..7 */
    0x0400,                                                   /* REQ (unused)   */
    0x0800,                                                   /* ACK (unused)   */
    0x3000                                                    /* CAL (neutral)  */
};

#define CORE_RX 0            /* receiver pins to core 0                         */
#define CORE_TX 1            /* sender   pins to core 1 (a DIFFERENT core)      */
#define SEED    1234         /* both seed rand() the same -> same byte stream   */
#define WARMUP  100          /* leading bytes that settle the channel (unscored)*/
#define NBYTES  1000         /* scored data bytes                               */
#define SPIN_GUARD 50000000u /* safety cap for the old handshake's spin-loops   */

/* a global "sink": storing read results here stops -O2 from deleting the
 * timing reads as dead code (the reads ARE the measurement).                 */
static volatile uint8_t g_sink;

/* read the RISC-V cycle counter (our 1-cycle stopwatch) */
static inline uint64_t rdcycle(void){
    uint64_t a; __asm__ volatile("rdcycle %0":"=r"(a)::"memory"); return a;
}
/* lock THIS process onto one CPU core so the OS can't move it */
static void pin(int core){
    cpu_set_t s; CPU_ZERO(&s); CPU_SET(core,&s);
    if(sched_setaffinity(0,sizeof s,&s)) perror("pin");
}
/* qsort comparator + median helper (median ignores outliers) */
static int cmp_u64(const void*a,const void*b){
    uint64_t x=*(const uint64_t*)a,y=*(const uint64_t*)b; return (x>y)-(x<y);
}
static uint64_t med(uint64_t*v,int n){ qsort(v,n,sizeof v[0],cmp_u64); return v[n/2]; }

/* ---- this process's PRIVATE pool + the 11 line groups --------------------- */
static uint8_t *g_pool;                       /* our own huge pages            */
static volatile uint8_t *g_set[NSETS][EV_N];  /* 11 sets x 64 line pointers    */

/* allocate the private huge-page pool and build every set's 64 congruent lines */
static int pp_init(void){
    g_pool = mmap(NULL,(size_t)EV_PAGES*HPAGE,PROT_READ|PROT_WRITE,
                  MAP_PRIVATE|MAP_ANONYMOUS|MAP_HUGETLB,-1,0);  /* PRIVATE, not SHARED */
    if(g_pool==MAP_FAILED){ perror("mmap pool HUGETLB (reserve huge pages first!)"); return -1; }
    memset(g_pool,1,(size_t)EV_PAGES*HPAGE);   /* touch every page -> fault it in */
    for(int s=0;s<NSETS;s++){
        int idx=0;
        for(int hp=0;hp<EV_PAGES;hp++)          /* across both huge pages        */
            for(int k=0;k<EV_PER_HP;k++)        /* 32 lines each, 64 KB apart     */
                /* +k*0x10000 (64 KB) changes only bits >=16, so the set index
                 * [15:6] stays fixed -> all 64 lines map to the SAME set.      */
                g_set[s][idx++]=(volatile uint8_t*)g_pool
                    + (size_t)hp*HPAGE + SET_OFF[s] + (size_t)k*0x10000;
    }
    return 0;
}

/* PRIME: read our 16 prime lines -> fill the set, warm them in L2            */
static inline void prime_set(int s){
    uint8_t v=0; for(int k=0;k<PRIME_N;k++) v+=*g_set[s][k]; g_sink=v;
}
/* EVICT: read the 48 DISJOINT evict lines -> push the prime lines out of the set */
static inline void evict_set(int s){
    uint8_t v=0; for(int k=EVICT_BASE;k<EVICT_BASE+EVICT_N;k++) v+=*g_set[s][k]; g_sink=v;
}
/* PROBE: re-read the 16 prime lines and TIME it. High total => they were
 * evicted => someone touched this set since we primed it.                    */
static inline uint64_t probe_set(int s){
    uint64_t t0=rdcycle(); uint8_t v=0;
    for(int k=0;k<PRIME_N;k++) v+=*g_set[s][k];
    uint64_t t1=rdcycle(); g_sink=v; return t1-t0;
}

/* ---- clocked synchronization (CLOCK_MONOTONIC is system-wide = one shared
 * timeline, so the two processes never drift apart) ------------------------- */
#define FRAME_NS  100000ull            /* 100 us budget for ONE bit            */
#define REPEAT    3                    /* send each bit 3x; receiver votes      */
#define ALIGN_NS  5000000000ull        /* 5 s rendezvous quantum               */

/* wall-clock time in nanoseconds, from the shared monotonic clock */
static inline uint64_t now_ns(void){
    struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000000000ull + (uint64_t)t.tv_nsec;
}
/* spin (don't sleep!) until a given absolute time -> no cache pollution */
static inline void busy_until(uint64_t deadline_ns){ while(now_ns() < deadline_ns){ } }
/* next 5-second boundary in the future: both programs, launched within the
 * same 5 s window, compute the SAME value -> they start frame 0 together,
 * with no handshake.                                                         */
static inline uint64_t rendezvous_ns(void){ return (now_ns()/ALIGN_NS + 1)*ALIGN_NS; }

/* ---- LOCAL self-calibration (no communication needed) ---------------------
 * Measure this process's own "resident" (fast) vs "evicted" (slow) probe time
 * on the NEUTRAL set (nobody signals there, so the measurement is clean), and
 * return the midpoint threshold. fast ~470, slow ~2900 -> thresh ~1680.      */
static uint64_t self_calibrate(int s){
    enum{C=500}; static uint64_t f[C],sl[C];
    for(int i=0;i<C;i++){ prime_set(s);                 f[i]=probe_set(s); }  /* resident  */
    for(int i=0;i<C;i++){ prime_set(s); evict_set(s);   sl[i]=probe_set(s); } /* evicted   */
    uint64_t mf=med(f,C), ms=med(sl,C);
    uint64_t thr=(mf+ms)/2; if(thr<=mf+2) thr=mf+3;
    fprintf(stderr,"[cal set %d] probe fast(resident)=%llu  slow(evicted)=%llu  -> thresh=%llu\n",
        s,(unsigned long long)mf,(unsigned long long)ms,(unsigned long long)thr);
    return thr;
}
#endif /* PP_COMMON_H */
