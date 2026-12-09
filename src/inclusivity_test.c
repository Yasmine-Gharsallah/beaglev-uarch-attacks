/* inclusivity_test.c — Stage 2 characterization: is the shared L2 inclusive of the private L1D?
 *
 * Holder on core 0 keeps a line in its L1D. Evictor on core 1 thrashes the
 * shared L2. Core 1 cannot touch core 0's private L1 directly, so the ONLY way
 * core 0's L1 copy can disappear is L2 inclusion back-invalidation.
 *   CONTROL (no cross-core evict) : core 0 keeps its L1 hit (~6)
 *   TEST    (core 1 evicts L2)    : slow => inclusive ; fast => non-inclusive
 *
 * Measured (BeagleV Fire, 2026-12-09): CONTROL=6, TEST=169 cyc
 *   -> L2 is INCLUSIVE of L1D (matches SiFive docs, confirmed on silicon).
 *
 * Build & run:  gcc -O2 inclusivity_test.c -o inclusivity_test && ./inclusivity_test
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
#define SAMPLES 2000
#define CORE_HOLD 0
#define CORE_EVICT 1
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
    volatile uint8_t *target=(volatile uint8_t*)region + 4096 + 512;
    c->req=0; c->ack=0; c->fin=0;
    pid_t pid=fork();
    if(pid<0){perror("fork");return 1;}
    if(pid==0){
        pin(CORE_EVICT);
        uint8_t *big=malloc(BIG); memset(big,1,BIG);
        uint64_t last=0;
        for(;;){
            while(c->req==last){ if(c->fin) _exit(0); sched_yield(); }
            if(c->fin) _exit(0);
            last=c->req; __sync_synchronize();
            uint8_t s=0; for(size_t i=0;i<BIG;i+=LINE) s+=big[i]; g_sink=s;
            __sync_synchronize();
            c->ack=last;
        }
    }
    pin(CORE_HOLD);
    static uint64_t ctrl_hit[SAMPLES], after_evict[SAMPLES];
    for(int i=0;i<300;i++){ (void)*target; (void)time_access(target); }
    uint64_t rc=0;
    for(int i=0;i<SAMPLES;i++){
        (void)*target; ctrl_hit[i]=time_access(target);
        (void)*target; __sync_synchronize();
        uint64_t r=++rc; c->req=r;
        while(c->ack!=r) sched_yield();
        __sync_synchronize();
        after_evict[i]=time_access(target);
    }
    c->fin=1; __sync_synchronize();
    waitpid(pid,NULL,0);
    uint64_t a=med(ctrl_hit,SAMPLES), b=med(after_evict,SAMPLES);
    printf("L2 inclusivity test (holder=core %d, evictor=core %d), %d samples\n",CORE_HOLD,CORE_EVICT,SAMPLES);
    printf("  CONTROL (core0 L1, no cross-core evict)   median = %llu cyc\n",(unsigned long long)a);
    printf("  TEST    (after core1 evicts shared L2)    median = %llu cyc\n",(unsigned long long)b);
    printf("  => %s\n", b>60 ?
        "L2 appears INCLUSIVE of L1D (core1's L2 eviction knocked the line out of core0's L1)" :
        "L2 appears NON-inclusive (core0 kept its L1 copy despite the L2 eviction)");
    return 0;
}
