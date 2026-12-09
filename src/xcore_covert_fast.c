/* xcore_covert_fast.c — Stage 2: cross-core covert channel, SURGICAL L2 eviction.
 *
 * Same channel as xcore_covert.c, but the 4 MB thrash (65,536 reads/byte) is
 * replaced by 8 per-slot L2 eviction sets (EV_N=64 congruent lines each, ~1,024
 * reads/byte). The shared region and the eviction pool are HUGE pages, so the L2
 * set index [15:6] is known from the virtual address and the slots sit under one
 * TLB entry (no page-walk noise). Congruent candidates stride 64 KB (fix [15:0]);
 * 64 lines spanning 2 huge pages cover the 4-bank interleave (Phase 2).
 *
 * Needs huge pages (3: 1 shared + 2 pool):
 *   sudo sh -c 'sync; echo 3 > /proc/sys/vm/drop_caches; echo 1 > /proc/sys/vm/compact_memory; echo 16 > /proc/sys/vm/nr_hugepages'
 *
 * Measured (BeagleV Fire, 2026-12-09): warm(L2)=38, cold=149 -> thr ~93.
 * Throughput ~24,000 bit/s (~52x the thrash version's 460 b/s); 1000 bytes in
 * ~0.33 s. Accuracy slightly lower & more variable: bit 98.2-99.1 %, byte
 * 86.5-92.6 % (vs thrash 99.3/94.4) — occasional eviction-set misses (64 lines
 * ~= but not exactly 100 % eviction). Speed/reliability trade-off; a bank-aware
 * set or larger EV_N recovers accuracy.
 *
 * Build & run:  gcc -O2 xcore_covert_fast.c -o xcore_covert_fast && ./xcore_covert_fast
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
#ifndef MAP_HUGETLB
#define MAP_HUGETLB 0x40000
#endif
#define N 1000
#define CAL 200
#define NBITS 8
#define LINE 64
#define HPAGE (2*1024*1024)
#define SLOT_STRIDE 512
#define EV_PAGES 2
#define EV_PER_HP 32
#define EV_N (EV_PAGES*EV_PER_HP)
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
    void*shared=mmap(NULL,HPAGE,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS|MAP_HUGETLB,-1,0);
    if(shared==MAP_FAILED){perror("mmap shared HUGETLB");return 1;}
    memset(shared,1,HPAGE);
    ctrl_t *c=(ctrl_t*)shared;
    volatile uint8_t *base=(volatile uint8_t*)shared + 4096;
    volatile uint8_t *slot[NBITS];
    for(int i=0;i<NBITS;i++) slot[i]=base + (size_t)i*SLOT_STRIDE;
    volatile uint8_t *tlbwarm=base + 4032;
    c->req=0;c->ack=0;c->fin=0;
    pid_t pid=fork();
    if(pid<0){perror("fork");return 1;}
    if(pid==0){
        pin(CORE_TX); srand(SEED);
        uint64_t last=0;
        for(int r=0;r<CAL+N;r++){
            uint8_t byte=(r<CAL)?((r&1)?0xFF:0x00):(uint8_t)(rand()&0xFF);
            while(c->req==last){ if(c->fin) _exit(0); sched_yield(); }
            last=c->req; __sync_synchronize();
            for(int b=0;b<NBITS;b++) if(byte&(1u<<b)) (void)*slot[b];
            __sync_synchronize();
            c->ack=last;
        }
        _exit(0);
    }
    pin(CORE_RX);
    uint8_t*pool=mmap(NULL,(size_t)EV_PAGES*HPAGE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_HUGETLB,-1,0);
    if(pool==MAP_FAILED){perror("mmap pool HUGETLB");return 1;}
    memset(pool,1,(size_t)EV_PAGES*HPAGE);
    static volatile uint8_t *evset[NBITS][EV_N];
    for(int i=0;i<NBITS;i++){
        size_t so=4096 + (size_t)i*SLOT_STRIDE;
        int idx=0;
        for(int hp=0;hp<EV_PAGES;hp++)
            for(int k=0;k<EV_PER_HP;k++)
                evset[i][idx++]=pool + (size_t)hp*HPAGE + so + (size_t)k*0x10000;
    }
    srand(SEED);
    static uint64_t warm[CAL*4+64], cold[CAL*4+64]; int nw=0,nc=0;
    uint64_t thresh=0;
    int bit_err=0, byte_err=0; long bits=(long)N*NBITS;
    struct timespec t0,t1;
    uint64_t rc=0;
    for(int r=0;r<CAL+N;r++){
        uint8_t s=0;
        for(int i=0;i<NBITS;i++) for(int pass=0;pass<2;pass++) for(int k=0;k<EV_N;k++) s+=*evset[i][k];
        g_sink=s;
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
                printf("calibration: warm(shared L2)=%llu  cold(evicted)=%llu  -> threshold=%llu cyc\n",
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
    printf("\n%d bytes across TWO CORES via shared L2, surgical L2 eviction (EV_N=%d/slot)\n", N, EV_N);
    printf("byte accuracy: %.2f%%  (%d wrong)\n", 100.0*(N-byte_err)/N, byte_err);
    printf("bit  accuracy: %.3f%%  (%d/%ld bits)\n", 100.0*(bits-bit_err)/bits, bit_err, bits);
    printf("time: %.3f s  throughput: %.0f bits/s\n", secs, bits/secs);
    return 0;
}
