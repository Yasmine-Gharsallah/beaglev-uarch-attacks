/* xcore_covert.c — Stage 2: cross-core covert channel through the shared L2.
 *
 * Sender on core 1, receiver on core 0 (DIFFERENT cores, no shared L1). A byte
 * rides on 8 shared cache lines: the sender warms the 1-bit lines into the SHARED
 * L2; the receiver evicts the L2 (thrash), lets the sender encode, then times the
 * 8 lines (shared-L2 hit = bit 1, DRAM = bit 0). Works because the L2 is shared
 * AND inclusive (Phase 2). The req/ack counter only sequences turns; the message
 * rides entirely on cache state. Both sides seed the same PRNG so the receiver
 * knows the correct bytes and can score accuracy.
 *
 * Refinements: after the thrash flushes the dTLB, the receiver reads one sibling
 * line on the slots' page to reload the translation before timing (else a TLB
 * walk blurs the first slot). The fast/slow threshold is auto-calibrated: the
 * first CAL rounds send known 0xFF/0x00 bytes, measure the warm/cold clusters,
 * and set the threshold at the midpoint.
 *
 * Measured (BeagleV Fire, 2026-12-09): calibration warm(shared L2)=38, cold(DRAM)
 * =150 -> threshold ~94. Over 1000 bytes: ~99.3% bit / ~94.4% byte accuracy,
 * ~460 bit/s. Comparable accuracy to same-core Stage 1 (98.98%/228 b/s) and ~2x
 * the throughput (two cores run in parallel vs same-core ping-pong). Byte accuracy
 * matches 0.9929^8 ~= 94.4% (consistent with independent bit errors). Per-byte
 * time (~17 ms) is dominated by the 4 MB thrash -> replace with an L2 eviction set.
 *
 * Build & run:  gcc -O2 xcore_covert.c -o xcore_covert && ./xcore_covert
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
#define N 1000
#define CAL 200
#define NBITS 8
#define BIG (4*1024*1024)
#define LINE 64
#define SLOT_STRIDE 512
#define SEED 1234
#define CORE_RX 0
#define CORE_TX 1
typedef struct { volatile uint64_t req, ack; volatile int fin; } ctrl_t;
static volatile uint8_t g_sink;
static inline uint64_t time_access(const volatile uint8_t *p){
    uint64_t a,b; uint8_t v;
    __asm__ volatile("rdcycle %0":"=r"(a)::"memory");
    v=*p;
    __asm__ volatile("rdcycle %0":"=r"(b):"r"(v):"memory");
    g_sink=v; return b-a;
}
static void pin(int core){ cpu_set_t s; CPU_ZERO(&s); CPU_SET(core,&s); if(sched_setaffinity(0,sizeof s,&s)) perror("pin"); }
static int cmp_u64(const void*a,const void*b){ uint64_t x=*(const uint64_t*)a,y=*(const uint64_t*)b; return (x>y)-(x<y); }
static uint64_t med(uint64_t*v,int n){ qsort(v,n,sizeof v[0],cmp_u64); return v[n/2]; }
int main(void){
    size_t rsz=1<<16;
    void*region=mmap(NULL,rsz,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);
    if(region==MAP_FAILED){perror("mmap");return 1;}
    memset(region,1,rsz);
    ctrl_t *c=(ctrl_t*)region;

    /*Each slot is one cache line used as one bit. 
    To send a byte, the sender touches (reads) the slots whose bits are 1. 
    The receiver later times all 8 slots: a fast slot = that line is cached = bit was 1;
    a slow slot = bit was 0. 
    The 512‑byte spacing puts each slot in a different cache set so they don't evict each other.*/
    
    volatile uint8_t *page1=(volatile uint8_t*)region+4096;
    volatile uint8_t *slot[NBITS];
    
    for(int i=0;i<NBITS;i++) slot[i]=page1 + (size_t)i*SLOT_STRIDE;
    volatile uint8_t *tlbwarm=page1 + 4032;
    c->req=0;c->ack=0;c->fin=0;
    pid_t pid=fork();
    if(pid<0){perror("fork");return 1;}
    if(pid==0){
        pin(CORE_TX); srand(SEED);
        uint64_t last=0;
        for(int r=0;r<CAL+N;r++){
            uint8_t byte = (r<CAL) ? ((r&1)?0xFF:0x00) : (uint8_t)(rand()&0xFF);
            while(c->req==last){ if(c->fin) _exit(0); sched_yield(); }
            last=c->req; __sync_synchronize();
            for(int b=0;b<NBITS;b++) if(byte&(1u<<b)) (void)*slot[b];
            __sync_synchronize();
            c->ack=last;
        }
        _exit(0);
    }
    pin(CORE_RX);
    uint8_t *big=malloc(BIG); memset(big,1,BIG);
    srand(SEED);
    static uint64_t warm[CAL*4+64], cold[CAL*4+64]; int nw=0,nc=0;
    uint64_t thresh=0;
    int bit_err=0, byte_err=0; long bits=(long)N*NBITS;
    struct timespec t0,t1;
    uint64_t rc=0;
    for(int r=0;r<CAL+N;r++){
        uint8_t s=0; for(size_t k=0;k<BIG;k+=LINE) s+=big[k]; g_sink=s;
        __sync_synchronize();
        uint64_t req=++rc; c->req=req;
        while(c->ack!=req) sched_yield();
        __sync_synchronize();
        (void)*tlbwarm;
        uint64_t lat[NBITS];
        for(int b=0;b<NBITS;b++) lat[b]=time_access(slot[b]);
        if(r<CAL){
            uint8_t byte=(r&1)?0xFF:0x00;
            for(int b=0;b<NBITS;b++){ if(byte&(1u<<b)) warm[nw++]=lat[b]; else cold[nc++]=lat[b]; }
            if(r==CAL-1){
                uint64_t mw=med(warm,nw), mc=med(cold,nc);
                thresh=(mw+mc)/2;
                printf("calibration: warm(shared L2)=%llu  cold(DRAM)=%llu  -> threshold=%llu cyc\n",
                    (unsigned long long)mw,(unsigned long long)mc,(unsigned long long)thresh);
                clock_gettime(CLOCK_MONOTONIC,&t0);
            }
        } else {
            uint8_t recv=0;
            for(int b=0;b<NBITS;b++) if(lat[b]<thresh) recv|=(1u<<b);
            uint8_t truth=(uint8_t)(rand()&0xFF);
            uint8_t diff=truth^recv;
            if(diff){ byte_err++; for(int b=0;b<NBITS;b++) if(diff&(1u<<b)) bit_err++; }
            if(r<CAL+5) printf("byte %d: sent 0x%02X recv 0x%02X %s\n", r-CAL, truth, recv, diff?"MISMATCH":"ok");
        }
    }
    clock_gettime(CLOCK_MONOTONIC,&t1);
    c->fin=1; __sync_synchronize();
    waitpid(pid,NULL,0);
    double secs=(t1.tv_sec-t0.tv_sec)+(t1.tv_nsec-t0.tv_nsec)/1e9;
    printf("\n%d bytes across TWO CORES (rx=core %d, tx=core %d) via shared L2\n", N, CORE_RX, CORE_TX);
    printf("byte accuracy: %.2f%%  (%d wrong)\n", 100.0*(N-byte_err)/N, byte_err);
    printf("bit  accuracy: %.3f%%  (%d/%ld bits)\n", 100.0*(bits-bit_err)/bits, bit_err, bits);
    printf("time: %.3f s  throughput: %.0f bits/s\n", secs, bits/secs);
    return 0;
}
