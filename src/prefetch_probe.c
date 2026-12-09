/* prefetch_probe.c — Stage 2 characterization: is there a hardware data prefetcher?
 *
 * Read a short run of lines in a pattern (the "train"), then time a line further
 * along the pattern that we NEVER accessed. If it is already warm, a prefetcher
 * fetched it. Everything stays inside one 4 KB page (so a TLB miss can't look
 * like a cache miss), and we roll through a 32 MB buffer so each trial is cold.
 *   [A] depth: train 8 lines (stride 64), probe distance d ahead
 *   [B] trigger: how many trained lines before prefetch kicks in
 *   [C] stride sensitivity: 64 vs 128 vs 256
 *
 * Measured (BeagleV Fire, 2026-12-09): ~0% everywhere -> NO detectable data
 * prefetcher. The channel is prefetch-quiet: warm really means "touched".
 *
 * Build & run:  gcc -O2 prefetch_probe.c -o prefetch_probe && ./prefetch_probe
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sched.h>
#define LINE 64
#define BUFSZ (32*1024*1024)
#define TRIALS 3000
#define THRESH 100
static volatile uint8_t g_sink;
static inline uint64_t time_access(const volatile uint8_t*p){
    uint64_t a,b; uint8_t v;
    __asm__ volatile("rdcycle %0":"=r"(a)::"memory");
    v=*p;
    __asm__ volatile("rdcycle %0":"=r"(b):"r"(v):"memory");
    g_sink=v; return b-a;
}
static void pin(int core){ cpu_set_t s; CPU_ZERO(&s); CPU_SET(core,&s); sched_setaffinity(0,sizeof s,&s); }
static uint8_t *buf;
static size_t goff=0;
static int probe_one(int stride, int T, int d){
    goff += 4096; if(goff > BUFSZ-8192) goff=4096;
    volatile uint8_t *base=(volatile uint8_t*)(buf+goff);
    for(int k=0;k<T;k++) (void)*(base + (size_t)k*stride);
    return time_access(base + (size_t)(T-1+d)*stride) < THRESH;
}
static double rate(int stride,int T,int d){
    int h=0; for(int t=0;t<TRIALS;t++) h+=probe_one(stride,T,d); return 100.0*h/TRIALS;
}
int main(void){
    pin(1);
    if(posix_memalign((void**)&buf,4096,BUFSZ)) return 1;
    memset(buf,1,BUFSZ);
    printf("Prefetcher probe (U54): in-cache rate of a line we never accessed,\n");
    printf("after a stride-train. High => prefetched. THRESH=%d cyc, %d trials.\n\n",THRESH,TRIALS);
    printf("[A] Next-line (stride 64), train T=8, vs distance ahead d:\n");
    for(int d=1; d<=24; d+=(d<8?1:4)) printf("   d=%2d  %5.1f%%\n", d, rate(64,8,d));
    printf("\n[B] Trigger: stride 64, probe d=1, vs train length T:\n");
    for(int T=1;T<=8;T++) printf("   T=%d  %5.1f%%\n", T, rate(64,T,1));
    printf("\n[C] Stride sensitivity: train T=6, probe d=1:\n");
    int st[]={64,128,256};
    for(unsigned i=0;i<3;i++) printf("   stride=%3d  %5.1f%%\n", st[i], rate(st[i],6,1));
    return 0;
}
