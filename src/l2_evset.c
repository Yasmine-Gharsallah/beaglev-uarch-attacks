/* l2_evset.c — Stage 2 characterization: build + verify a surgical L2 eviction set, and measure
 * the effective L2 associativity.
 *
 * L2 set index = physical bits [15:6]; bits [15:12] are above the 4 KB page
 * offset -> physically determined. A 2 MB huge page makes bits [20:0] known, so
 * the full L2 set index is known from the virtual address. Candidates stride by
 * 64 KB (keeps bits [15:0] fixed -> same L2 set). We sweep the set size N and
 * measure how often reading N congruent lines pushes the target out of L2
 * (target goes from ~33 "still in L2" to ~150 "in DRAM").
 *
 * Needs huge pages:  sudo sh -c 'echo 24 > /proc/sys/vm/nr_hugepages'
 * Build & run:       gcc -O2 l2_evset.c -o l2_evset && ./l2_evset
 *
 * Measured (BeagleV Fire, 2026-12-09): eviction onsets at N=16 (42%), ~100% at
 * N>=64. -> effective associativity 16 (4 banks x 16 ways, per SiFive docs;
 * sysfs "32-way/1024-set" is the aggregated view). Practical set ~48-64 lines
 * (non-ideal replacement + 4-bank interleave dilute a plain 64 KB stride).
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sched.h>
#include <sys/mman.h>
#ifndef MAP_HUGETLB
#define MAP_HUGETLB 0x40000
#endif
#define LINE 64
#define HPAGE (2*1024*1024)
#define NHP 8
#define STRIDE 0x10000
#define TRIALS 2000
#define THRESH 90
static volatile uint8_t g_sink;
static inline uint64_t time_access(const volatile uint8_t *p){
    uint64_t a,b; uint8_t v;
    __asm__ volatile("rdcycle %0":"=r"(a)::"memory");
    v=*p;
    __asm__ volatile("rdcycle %0":"=r"(b):"r"(v):"memory");
    g_sink=v; return b-a;
}
static void pin(int core){ cpu_set_t s; CPU_ZERO(&s); CPU_SET(core,&s); sched_setaffinity(0,sizeof s,&s); }
int main(void){
    pin(1);
    size_t rsz=(size_t)NHP*HPAGE;
    void*region=mmap(NULL,rsz,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_HUGETLB,-1,0);
    if(region==MAP_FAILED){ perror("mmap HUGETLB"); return 1; }
    memset(region,1,rsz);
    volatile uint8_t *target=(volatile uint8_t*)region + 13*LINE;
    static volatile uint8_t *cand[300]; int nc=0;
    for(uintptr_t off=STRIDE; off+(uintptr_t)(13*LINE) < rsz && nc<300; off+=STRIDE)
        cand[nc++]=target+off;
    printf("huge region=%zu MB, %d congruent candidates (stride 64KB)\n", rsz>>20, nc);
    printf(" N    evict-to-DRAM rate   (<%d=still in L2, >%d=evicted)\n", THRESH, THRESH);
    int sizes[]={4,8,12,14,16,18,20,24,28,32,40,48,64,96,128};
    for(unsigned si=0; si<sizeof(sizes)/sizeof(sizes[0]); si++){
        int N=sizes[si]; if(N>nc) break;
        int succ=0;
        for(int t=0;t<TRIALS;t++){
            (void)*target;
            uint8_t s=0;
            for(int k=0;k<N;k++) s+=*cand[k];
            for(int k=0;k<N;k++) s+=*cand[k];
            g_sink=s;
            if(time_access(target)>THRESH) succ++;
        }
        printf(" %3d   %5.1f%%\n", N, 100.0*succ/TRIALS);
    }
    return 0;
}
