/* xcore_share.c — Stage 2 characterization: prove the L2 is shared between cores, measure latency.
 *
 * Observer pinned to core 0, "toucher" pinned to core 1, sharing one mmap page.
 * Core 0 times a shared line under three conditions:
 *   OWN   : core 0 reads it itself      -> its own L1 hit
 *   XCORE : core 1 touches it, core 0 reads -> served from the SHARED L2 if shared
 *   COLD  : nobody touches it            -> DRAM
 * If XCORE << COLD, the cores share the L2. The gap XCORE - (local L2) is the
 * cross-core coherence cost.
 *
 * Measured (BeagleV Fire, 2026-12-09): OWN=6, XCORE=68, COLD=493 cyc.
 *   -> L2 shared; cross-core L2 hit ~68; coherence ~35 cyc (68 - local L2 33).
 *
 * Build & run:  gcc -O2 xcore_share.c -o xcore_share && ./xcore_share
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/wait.h>
#define LINE 64
#define BIG (4*1024*1024)
#define SAMPLES 3000
#define CORE_OBS 0
#define CORE_TOUCH 1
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
static uint8_t *big;
static void thrash(void){ uint8_t s=0; for(size_t i=0;i<BIG;i+=LINE) s+=big[i]; g_sink=s; }
int main(void){
    size_t rsz=1<<16;
    void*region=mmap(NULL,rsz,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);
    if(region==MAP_FAILED){perror("mmap");return 1;}
    memset(region,1,rsz);
    ctrl_t *c=(ctrl_t*)region;
    volatile uint8_t *target=(volatile uint8_t*)region + 4096;
    c->req=0; c->ack=0; c->fin=0;
    pid_t pid=fork();
    if(pid<0){perror("fork");return 1;}
    if(pid==0){
        pin(CORE_TOUCH);
        uint64_t last=0;
        for(;;){
            while(c->req==last){ if(c->fin) _exit(0); sched_yield(); }
            if(c->fin) _exit(0);
            last=c->req; __sync_synchronize();
            (void)*target;
            __sync_synchronize();
            c->ack=last;
        }
    }
    pin(CORE_OBS);
    big=malloc(BIG); memset(big,1,BIG);
    static uint64_t own[SAMPLES], xcore[SAMPLES], cold[SAMPLES];
    for(int i=0;i<300;i++){ (void)*target; (void)time_access(target); }
    uint64_t rc=0;
    for(int i=0;i<SAMPLES;i++){
        (void)*target; own[i]=time_access(target);
        thrash(); cold[i]=time_access(target);
        thrash(); __sync_synchronize();
        uint64_t r=++rc; c->req=r;
        while(c->ack!=r) sched_yield();
        __sync_synchronize();
        xcore[i]=time_access(target);
    }
    c->fin=1; __sync_synchronize();
    waitpid(pid,NULL,0);
    printf("Cross-core cache sharing: observer=core %d, toucher=core %d, %d samples\n",CORE_OBS,CORE_TOUCH,SAMPLES);
    printf("  OWN   (observer's own L1 hit)          median = %llu cyc\n",(unsigned long long)med(own,SAMPLES));
    printf("  XCORE (toucher core1 -> shared L2)     median = %llu cyc\n",(unsigned long long)med(xcore,SAMPLES));
    printf("  COLD  (nobody touched -> DRAM)         median = %llu cyc\n",(unsigned long long)med(cold,SAMPLES));
    return 0;
}
