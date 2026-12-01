/* Measure access latency at each cache level: L1, L2, DRAM.
 *
 * To measure a level, we leave the target line resident in exactly that level:
 *   L1   : access it, time it (still in L1).
 *   L2   : access it, evict from L1 only (L1 eviction set), time it (served by L2).
 *   DRAM : access it, evict from L1 and L2 (read a buffer > L2), time it (DRAM).
 *
 * Prints median + a histogram for each level so the three peaks are visible.
 *
 * Build & run:
 *     gcc -O2 latency_levels.c -o latency_levels
 *     taskset -c 1 ./latency_levels
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define PAGE     4096
#define LINE     64
#define EV_N     24                 /* L1 is 8-way; extra for reliable eviction */
#define BIG      (4*1024*1024)      /* 4 MB > 2 MB L2 -> evicts L1 AND L2        */
#define SAMPLES  3000

static volatile uint8_t g_sink;

static inline uint64_t time_access(const volatile uint8_t *p){
    uint64_t a,b; uint8_t v;
    __asm__ volatile("rdcycle %0":"=r"(a)::"memory");
    v=*p;
    __asm__ volatile("rdcycle %0":"=r"(b):"r"(v):"memory");
    g_sink=v; return b-a;
}

/* --- L1 eviction set: 24 addresses sharing the target's L1 set (bits 11:6) --- */
static uint8_t *evbuf; static volatile uint8_t *evset[EV_N];
static void make_evset(const volatile void *t){
    uintptr_t off=(uintptr_t)t & 0xFC0;
    for(int k=0;k<EV_N;k++) evset[k]=evbuf+off+(size_t)k*PAGE;
}
static inline void evict_l1(void){
    uint8_t s=0; for(int r=0;r<2;r++) for(int k=0;k<EV_N;k++) s+=*evset[k]; g_sink=s;
}

/* --- full eviction: read a buffer bigger than the L2 --- */
static uint8_t *big;
static void thrash(void){
    uint8_t s=0; for(size_t i=0;i<BIG;i+=LINE) s+=big[i]; g_sink=s;
}

static int cmp_u64(const void*a,const void*b){
    uint64_t x=*(const uint64_t*)a,y=*(const uint64_t*)b; return (x>y)-(x<y);
}
static void report(const char*name, uint64_t*v, int n, uint64_t hi){
    qsort(v,n,sizeof v[0],cmp_u64);
    printf("%-5s  median = %3llu cycles   (min %llu, max %llu)\n",
        name,(unsigned long long)v[n/2],(unsigned long long)v[0],(unsigned long long)v[n-1]);
    int bins=20; double w=(double)hi/bins; int cnt[64]={0};
    for(int i=0;i<n;i++){ int b=(int)(v[i]/w); if(b>=bins)b=bins-1; cnt[b]++; }
    int mx=1; for(int b=0;b<bins;b++) if(cnt[b]>mx) mx=cnt[b];
    for(int b=0;b<bins;b++){
        printf("  %4llu | ",(unsigned long long)(uint64_t)(b*w));
        int bars=cnt[b]*40/mx; for(int k=0;k<bars;k++) putchar('#');
        printf("  %d\n",cnt[b]);
    }
    putchar('\n');
}

int main(void){
    uint8_t *target;
    if(posix_memalign((void**)&target,LINE,LINE)) return 1;
    target[0]=1;
    if(posix_memalign((void**)&evbuf,PAGE,(size_t)(EV_N+2)*PAGE)) return 1;
    memset(evbuf,1,(size_t)(EV_N+2)*PAGE);
    big=malloc(BIG); memset(big,1,BIG);
    make_evset(target);

    static uint64_t l1[SAMPLES], l2[SAMPLES], dram[SAMPLES];
    for(int i=0;i<500;i++) (void)time_access(target);         /* warm up */

    for(int i=0;i<SAMPLES;i++){ (void)*target;              l1[i]=time_access(target); }
    for(int i=0;i<SAMPLES;i++){ (void)*target; evict_l1();  l2[i]=time_access(target); }
    for(int i=0;i<SAMPLES;i++){ (void)*target; thrash();  dram[i]=time_access(target); }

    printf("=== Access latency by cache level (BeagleV Fire / U54) ===\n\n");
    report("L1",   l1,   SAMPLES, 20);
    report("L2",   l2,   SAMPLES, 60);
    report("DRAM", dram, SAMPLES, 400);
    printf("Summary: L1 hit = %llu, L2 hit = %llu, DRAM miss = %llu cycles\n",
        (unsigned long long)l1[SAMPLES/2],(unsigned long long)l2[SAMPLES/2],
        (unsigned long long)dram[SAMPLES/2]);
    return 0;
}
