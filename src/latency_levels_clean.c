/* Measure access latency at each cache level: L1, L2, DRAM — cleaned instrument.
 *
 * This is latency_levels.c with two latency-recalibration improvements (Stage 2 prep):
 *
 *   1. Isolate pure DRAM latency from the TLB page-table walk.
 *      thrash() reads ~1024 pages and flushes the dTLB, so a plain post-thrash
 *      probe pays DRAM + a page-table walk. We put the target on its own page and
 *      keep a sibling line on the SAME page (offset +2048, far enough that the
 *      prefetcher won't pull the target line back). After thrash we touch the
 *      sibling first: that reloads the page's TLB entry (the walk happens on the
 *      untimed sibling read) and caches the sibling's line, but NOT the target's.
 *      The timed target read is then a pure DRAM miss with a warm TLB.
 *      We also keep the old post-thrash probe ("DRAM+walk") for contrast.
 *
 *   2. Statistically meaningful output: 5000 samples, 2000-sample warm-up, and
 *      report() prints min / p5 / median / p95 / max / mean per level.
 *
 * Measured on the BeagleV Fire (idle board), 2026-12-08:
 *   L1 = 6, L2 = 33, DRAM = 151 (pure) / 317 (with TLB walk); page-walk ~166 cyc.
 *   See notes/LAB_NOTEBOOK.md.
 *
 * Build & run:
 *     gcc -O2 latency_levels_clean.c -o latency_levels_clean
 *     taskset -c 1 ./latency_levels_clean
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define PAGE 4096
#define LINE 64
#define EV_N 24
#define BIG (4*1024*1024)
#define SAMPLES 5000
#define WARMUP 2000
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
/* --- full eviction: read a buffer bigger than the L2 (also flushes the dTLB) - */
static uint8_t *big;
static void thrash(void){
    uint8_t s=0; for(size_t i=0;i<BIG;i+=LINE) s+=big[i]; g_sink=s;
}
static int cmp_u64(const void*a,const void*b){
    uint64_t x=*(const uint64_t*)a,y=*(const uint64_t*)b; return (x>y)-(x<y);
}
static void report(const char*name, uint64_t*v, int n, uint64_t hi){
    qsort(v,n,sizeof v[0],cmp_u64);
    double sum=0; for(int i=0;i<n;i++) sum+=v[i];
    printf("%-10s min=%llu  p5=%llu  median=%llu  p95=%llu  max=%llu  mean=%.1f\n",
        name,(unsigned long long)v[0],(unsigned long long)v[n/20],
        (unsigned long long)v[n/2],(unsigned long long)v[n*19/20],
        (unsigned long long)v[n-1],sum/n);
    int bins=20; double w=(double)hi/bins; int cnt[64]={0};
    for(int i=0;i<n;i++){ int b=(int)(v[i]/w); if(b>=bins)b=bins-1; if(b<0)b=0; cnt[b]++; }
    int mx=1; for(int b=0;b<bins;b++) if(cnt[b]>mx) mx=cnt[b];
    for(int b=0;b<bins;b++){
        printf("  %4llu | ",(unsigned long long)(uint64_t)(b*w));
        int bars=cnt[b]*40/mx; for(int k=0;k<bars;k++) putchar('#');
        printf("  %d\n",cnt[b]);
    }
    putchar('\n');
}
int main(void){
    /* dedicate one page to the target so we have a same-page sibling line to
       re-warm the TLB without re-caching the target's own line */
    uint8_t *page;
    if(posix_memalign((void**)&page,PAGE,PAGE)) return 1;
    memset(page,1,PAGE);
    volatile uint8_t *target  = page + 0;      /* line 0 of the page              */
    volatile uint8_t *tlbwarm = page + 2048;   /* far sibling line, SAME page     */
    if(posix_memalign((void**)&evbuf,PAGE,(size_t)(EV_N+2)*PAGE)) return 1;
    memset(evbuf,1,(size_t)(EV_N+2)*PAGE);
    big=malloc(BIG); memset(big,1,BIG);
    make_evset(target);
    static uint64_t l1[SAMPLES], l2[SAMPLES], dwalk[SAMPLES], dpure[SAMPLES];
    for(int i=0;i<WARMUP;i++) (void)time_access(target);
    for(int i=0;i<SAMPLES;i++){ (void)*target;              l1[i]=time_access(target); }
    for(int i=0;i<SAMPLES;i++){ (void)*target; evict_l1();  l2[i]=time_access(target); }
    /* DRAM, TLB entry evicted too: DRAM + page-table walk */
    for(int i=0;i<SAMPLES;i++){ (void)*target; thrash();                 dwalk[i]=time_access(target); }
    /* DRAM, but re-warm the page's TLB entry via a sibling line first -> pure DRAM */
    for(int i=0;i<SAMPLES;i++){ (void)*target; thrash(); (void)*tlbwarm; dpure[i]=time_access(target); }
    printf("=== Access latency by cache level (BeagleV Fire / U54), idle board ===\n\n");
    report("L1",        l1,    SAMPLES, 20);
    report("L2",        l2,    SAMPLES, 60);
    report("DRAM+walk", dwalk, SAMPLES, 400);
    report("DRAM pure", dpure, SAMPLES, 400);
    printf("Summary: L1=%llu  L2=%llu  DRAM+walk=%llu  DRAM pure=%llu cycles\n",
        (unsigned long long)l1[SAMPLES/2],(unsigned long long)l2[SAMPLES/2],
        (unsigned long long)dwalk[SAMPLES/2],(unsigned long long)dpure[SAMPLES/2]);
    return 0;
}
