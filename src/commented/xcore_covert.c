/* =============================================================================
 * xcore_covert.c  —  CROSS-CORE covert channel (Stage 2 milestone)
 * =============================================================================
 * BEGINNER-ANNOTATED COPY. Logic is identical to src/xcore_covert.c; the extra
 * comments explain both the attack idea AND the C syntax, line by line.
 *
 * THE ONE-SENTENCE IDEA:
 *   Two separate programs on TWO DIFFERENT CPU cores send bytes to each other
 *   using nothing but cache timing. The sender (core 1) "warms" cache lines; the
 *   receiver (core 0) times them (fast = warm = bit 1, slow = cold = bit 0).
 *   They can only do this because the two cores share one L2 cache, and that L2
 *   is "inclusive" (anything a core uses is forced to also sit in the shared L2,
 *   where the other core can observe it).
 *
 * Build & run on the board:
 *     gcc -O2 xcore_covert.c -o xcore_covert
 *     ./xcore_covert            (it pins itself to cores 0 and 1)
 * ---------------------------------------------------------------------------*/

#define _GNU_SOURCE          /* must come BEFORE the includes: unlocks Linux-only
                                functions we use (sched_setaffinity, CPU_SET...). */

/* ---- standard library headers (each #include pulls in some functions) ---- */
#include <stdio.h>           /* printf                                         */
#include <stdint.h>          /* fixed-width integer types: uint8_t, uint64_t   */
#include <stdlib.h>          /* malloc, rand, srand, qsort                     */
#include <string.h>          /* memset                                         */
#include <unistd.h>          /* fork, _exit                                    */
#include <sched.h>           /* sched_setaffinity (pin to a core), sched_yield */
#include <time.h>            /* clock_gettime (measure wall-clock seconds)     */
#include <sys/mman.h>        /* mmap (allocate the shared memory region)       */
#include <sys/wait.h>        /* waitpid (parent waits for the child)           */

/* ---- compile-time constants. #define is a plain text substitution: the
 *      compiler replaces every "N" in the code with "1000" before compiling. --*/
#define N      1000          /* how many real data bytes to transmit           */
#define CAL    200           /* calibration rounds BEFORE the real data (below) */
#define NBITS  8             /* 8 bits per byte -> we use 8 cache-line "slots"  */
#define BIG    (4*1024*1024) /* 4 MB eviction buffer. Bigger than the 2 MB L2,  */
                             /* so reading all of it kicks everything out of L2.*/
#define LINE   64            /* a cache line is 64 bytes on this chip           */
#define SLOT_STRIDE 512      /* gap between slots: 512 B puts each in its own   */
                             /* cache set so they don't evict each other        */
#define SEED   1234          /* BOTH processes seed rand() with this same value */
                             /* -> they generate the SAME byte stream, so the   */
                             /* receiver already knows the "truth" and can score*/
#define CORE_RX 0            /* receiver runs on core 0                         */
#define CORE_TX 1            /* sender   runs on core 1 (a DIFFERENT core)      */

/* A struct bundles several variables into one object. This one lives in the
 * SHARED region so both processes see the same copy. It is the "traffic light"
 * that sequences turns; it NEVER carries the message bits.
 *   req  = receiver's request number ("round N, please encode now")
 *   ack  = sender's acknowledgement  ("round N done")
 *   fin  = "stop, we're finished" flag
 * 'volatile' = tell the compiler this memory can change on its own (the OTHER
 * process writes it), so always re-read it from memory, never cache it in a
 * CPU register. Without volatile the spin-loops below would loop forever. */
typedef struct { volatile uint64_t req, ack; volatile int fin; } ctrl_t;

/* A global "sink". We store read results into it so the compiler cannot decide
 * our timing reads are useless and delete them (optimization at -O2 would). */
static volatile uint8_t g_sink;

/* ---------------------------------------------------------------------------
 * time_access(p): read one byte at address p and return how many CPU cycles it
 * took. Fast (~38) = the line was in the shared L2. Slow (~150) = it came from
 * DRAM. This single function IS the "ruler" the whole attack measures with.
 * ------------------------------------------------------------------------- */
static inline uint64_t time_access(const volatile uint8_t *p){
    uint64_t a,b; uint8_t v;
    /* read the cycle counter BEFORE. 'rdcycle' is a RISC-V instruction that
     * returns the CPU's cycle count. The "memory" clobber stops the compiler
     * from moving memory operations across this point. */
    __asm__ volatile("rdcycle %0":"=r"(a)::"memory");
    v = *p;                 /* <-- the timed event: dereference p (read *p)     */
    /* read the cycle counter AFTER. Passing v as an input ("r"(v)) forces the
     * read above to finish before we take the second timestamp. */
    __asm__ volatile("rdcycle %0":"=r"(b):"r"(v):"memory");
    g_sink = v;             /* park the value so the read can't be optimized out */
    return b - a;           /* elapsed cycles = after - before                  */
}

/* pin(core): lock THIS process onto one specific CPU core, so it cannot be
 * moved around by the scheduler. We need the sender and receiver on known,
 * different cores to prove the leak crosses the core boundary. */
static void pin(int core){
    cpu_set_t s;            /* a bitmask of allowed cores                       */
    CPU_ZERO(&s);           /* start empty                                      */
    CPU_SET(core,&s);       /* allow exactly this one core                      */
    if(sched_setaffinity(0,sizeof s,&s)) perror("pin");  /* 0 = "me"; print err */
}

/* two tiny helpers for calibration (explained where they are used): */
/* cmp_u64: comparison function qsort needs, to sort 64-bit numbers ascending. */
static int cmp_u64(const void*a,const void*b){
    uint64_t x=*(const uint64_t*)a, y=*(const uint64_t*)b;
    return (x>y)-(x<y);     /* returns -1, 0, or +1                             */
}
/* med: sort the array, then return the middle element = the MEDIAN. Median is
 * robust: one weird outlier (e.g. a context switch) can't drag it around. */
static uint64_t med(uint64_t*v,int n){ qsort(v,n,sizeof v[0],cmp_u64); return v[n/2]; }

int main(void){
    /* ---- 1. allocate the SHARED memory region -------------------------------
     * mmap with MAP_SHARED means: after we fork(), parent and child see the
     * SAME physical memory here (changes by one are visible to the other).
     * rsz = 1<<16 = 65536 bytes = 64 KB. */
    size_t rsz = 1<<16;
    void *region = mmap(NULL, rsz, PROT_READ|PROT_WRITE,
                        MAP_SHARED|MAP_ANONYMOUS, -1, 0);
    if(region==MAP_FAILED){ perror("mmap"); return 1; }  /* bail out on failure */
    memset(region,1,rsz);   /* touch every byte once: forces the OS to actually
                               give us real physical pages up front             */

    /* lay the control struct at the very start of the shared region */
    ctrl_t *c = (ctrl_t*)region;

    /* ---- 2. the 8 data "slots" (the channel) --------------------------------
     * Put the slots on the SECOND page (offset 4096) so they're well away from
     * the control struct. Each slot is one cache line that carries one bit.
     * To send a byte the sender READS the slots whose bits are 1 (warming them
     * into the shared L2). The receiver TIMES all 8: fast = bit 1, slow = bit 0.
     * The 512-byte spacing lands each slot in a different cache set, so warming
     * one doesn't accidentally evict another. */
    volatile uint8_t *page1 = (volatile uint8_t*)region + 4096;
    volatile uint8_t *slot[NBITS];                 /* array of 8 pointers        */
    for(int i=0;i<NBITS;i++)
        slot[i] = page1 + (size_t)i*SLOT_STRIDE;   /* slot[i] at 4096 + i*512    */

    /* a "TLB warm" address: a byte far from the slots on the SAME page. Used by
     * the receiver after the big thrash (explained at its use site below). */
    volatile uint8_t *tlbwarm = page1 + 4032;

    c->req=0; c->ack=0; c->fin=0;                  /* initialize the traffic light*/

    /* ---- 3. split into two processes ---------------------------------------
     * fork() returns 0 inside the CHILD, and the child's PID (a positive number)
     * inside the PARENT. So the "if(pid==0)" block is the child; everything
     * after it is the parent. */
    pid_t pid = fork();
    if(pid<0){ perror("fork"); return 1; }

    if(pid==0){
        /* =====================================================================
         * SENDER  (child process, core 1)
         * ===================================================================*/
        pin(CORE_TX);       /* run on core 1                                    */
        srand(SEED);        /* same seed as receiver -> same byte stream        */
        uint64_t last=0;    /* the last request number we handled               */

        /* loop over CAL calibration rounds THEN N real rounds */
        for(int r=0; r<CAL+N; r++){
            /* choose the byte to send this round.
             * (r<CAL) ? A : B  is the ternary operator: "if r<CAL use A else B".
             * During calibration we send KNOWN bytes so the receiver can learn
             * the fast/slow threshold: 0xFF (all 1s) on odd rounds, 0x00 (all
             * 0s) on even rounds.  (r&1) is 1 on odd r.  After calibration we
             * send random bytes: rand()&0xFF keeps the low 8 bits = one byte. */
            uint8_t byte = (r<CAL) ? ((r&1)?0xFF:0x00) : (uint8_t)(rand()&0xFF);

            /* WAIT for the receiver's "go" for this round. Spin until req
             * changes from the value we last saw. If fin is set, quit. */
            while(c->req==last){ if(c->fin) _exit(0); sched_yield(); }
            last = c->req;              /* remember the new request number       */
            __sync_synchronize();       /* memory fence: make sure we read req
                                           before doing the writes below         */

            /* ENCODE the byte: for each bit b that is 1, read that slot. The
             * read pulls the line into the shared L2. 1u<<b is "1 shifted left
             * b places" = a mask selecting bit b. (void)*slot[b] = read it and
             * throw the value away; we only care about the cache side effect. */
            for(int b=0;b<NBITS;b++)
                if(byte & (1u<<b)) (void)*slot[b];

            __sync_synchronize();       /* fence: finish the reads...            */
            c->ack = last;              /* ...THEN tell the receiver "done"      */
        }
        _exit(0);           /* child is finished                                */
    }

    /* =========================================================================
     * RECEIVER  (parent process, core 0)
     * =======================================================================*/
    pin(CORE_RX);           /* run on core 0                                    */
    uint8_t *big = malloc(BIG); memset(big,1,BIG);  /* the 4 MB eviction buffer */
    srand(SEED);            /* same seed -> we can regenerate the true bytes    */

    /* 'static' arrays live for the whole program and start zeroed. These hold
     * the calibration latencies: warm[] = bits that were 1, cold[] = were 0.
     * nw, nc = how many we've stored in each. */
    static uint64_t warm[CAL*4+64], cold[CAL*4+64]; int nw=0, nc=0;
    uint64_t thresh=0;      /* the fast/slow cutoff we will compute             */
    int bit_err=0, byte_err=0;          /* error counters for scoring           */
    long bits=(long)N*NBITS;            /* total bits we will send (for stats)  */
    struct timespec t0,t1;              /* timestamps for throughput            */
    uint64_t rc=0;                      /* our running request counter          */

    for(int r=0; r<CAL+N; r++){
        /* ---- STEP A: EVICT. Read one byte per cache line across the whole
         * 4 MB buffer. Because 4 MB > 2 MB L2, this flushes the L2 completely,
         * so every slot is now guaranteed COLD (will come from DRAM). This is
         * our substitute for a flush instruction, which RISC-V doesn't have. */
        uint8_t s=0;
        for(size_t k=0;k<BIG;k+=LINE) s += big[k];
        g_sink = s;                     /* keep the loop from being optimized out */
        __sync_synchronize();

        /* ---- STEP B: HAND OFF. Tell the sender "go" (new request number) and
         * wait for its "done". While we spin here, the sender on the OTHER core
         * is warming the slots for this round's byte IN PARALLEL. */
        uint64_t req = ++rc;            /* next request number                   */
        c->req = req;
        while(c->ack != req) sched_yield();   /* wait until sender acks           */
        __sync_synchronize();

        /* ---- STEP C: re-warm the TLB. The 4 MB thrash above also flushed the
         * TLB (the table of virtual->physical address translations). Reading one
         * far-away byte on the SAME page reloads that translation WITHOUT pulling
         * the slot lines back, so the first timed slot doesn't pay a slow
         * page-table walk and get misread. */
        (void)*tlbwarm;

        /* ---- STEP D: DECODE. Time all 8 slots and remember the latencies. */
        uint64_t lat[NBITS];
        for(int b=0;b<NBITS;b++) lat[b] = time_access(slot[b]);

        if(r<CAL){
            /* ---- CALIBRATION round: we KNOW the byte, so sort each slot's
             * latency into the warm pile (bit was 1) or cold pile (bit was 0). */
            uint8_t byte = (r&1)?0xFF:0x00;
            for(int b=0;b<NBITS;b++){
                if(byte & (1u<<b)) warm[nw++]=lat[b];
                else               cold[nc++]=lat[b];
            }
            if(r==CAL-1){
                /* last calibration round: set the threshold at the midpoint
                 * between the typical warm latency and the typical cold one. */
                uint64_t mw=med(warm,nw), mc=med(cold,nc);
                thresh=(mw+mc)/2;
                printf("calibration: warm(shared L2)=%llu  cold(DRAM)=%llu  -> threshold=%llu cyc\n",
                    (unsigned long long)mw,(unsigned long long)mc,(unsigned long long)thresh);
                clock_gettime(CLOCK_MONOTONIC,&t0);   /* start the throughput clock*/
            }
        } else {
            /* ---- REAL data round: rebuild the byte from the 8 latencies.
             * If a slot was faster than the threshold, that bit is 1. */
            uint8_t recv=0;
            for(int b=0;b<NBITS;b++) if(lat[b]<thresh) recv |= (1u<<b);

            /* regenerate the byte the sender actually sent (same PRNG+seed) and
             * compare, to measure accuracy. XOR (^) gives a 1 in every bit that
             * differs; counting those 1s counts the bit errors. */
            uint8_t truth=(uint8_t)(rand()&0xFF);
            uint8_t diff=truth^recv;
            if(diff){ byte_err++; for(int b=0;b<NBITS;b++) if(diff&(1u<<b)) bit_err++; }
            if(r<CAL+5)             /* print the first 5 bytes as a sanity check  */
                printf("byte %d: sent 0x%02X recv 0x%02X %s\n",
                       r-CAL, truth, recv, diff?"MISMATCH":"ok");
        }
    }

    /* ---- 4. wrap up and report --------------------------------------------- */
    clock_gettime(CLOCK_MONOTONIC,&t1);     /* stop the clock                    */
    c->fin=1; __sync_synchronize();         /* tell the sender to exit           */
    waitpid(pid,NULL,0);                    /* wait for the child to finish      */

    double secs=(t1.tv_sec-t0.tv_sec)+(t1.tv_nsec-t0.tv_nsec)/1e9;  /* elapsed s */
    printf("\n%d bytes across TWO CORES (rx=core %d, tx=core %d) via shared L2\n", N, CORE_RX, CORE_TX);
    printf("byte accuracy: %.2f%%  (%d wrong)\n", 100.0*(N-byte_err)/N, byte_err);
    printf("bit  accuracy: %.3f%%  (%d/%ld bits)\n", 100.0*(bits-bit_err)/bits, bit_err, bits);
    printf("time: %.3f s  throughput: %.0f bits/s\n", secs, bits/secs);
    return 0;
}
