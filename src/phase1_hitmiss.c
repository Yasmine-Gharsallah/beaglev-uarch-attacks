/* Phase 1 - "see the cache": measure cache HIT vs MISS latency on the U54.
 *
 * Idea: time reading ONE memory line (`target`) in two situations:
 *   HIT  - we just accessed it, so it is in cache  -> fast
 *   MISS - we evicted it by thrashing the cache     -> slow
 * Then print a histogram of each. Two separated peaks == we can see the cache.
 *
 * No clflush exists on this RISC-V core, so a "miss" is produced by reading a
 * buffer larger than the 2 MB L2 (eviction by thrashing). This same eviction
 * trick is the basis of Prime+Probe / Evict+Reload later.
 *
 * Build & run on the board:
 *     gcc -O2 phase1_hitmiss.c -o phase1_hitmiss
 *     taskset -c 1 ./phase1_hitmiss      (pin to core 1 for stable timing)
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define SAMPLES     2000
#define EVICT_BYTES (4*1024*1024)   /* 4 MB > 2 MB L2 -> guarantees eviction   */
#define LINE        64              /* cache line size we measured in Phase 0  */

static volatile uint8_t g_sink;     /* stops the compiler deleting our reads   */

/* Read the 64-bit cycle counter. */
static inline uint64_t rdcycle(void){
    uint64_t c; __asm__ volatile("rdcycle %0":"=r"(c)); return c;
}

/* Time a single read of *p, in CPU cycles.
 * The "memory" clobbers stop the compiler reordering the two timer reads
 * around the load; feeding v into the 2nd asm keeps the load in between. */
static inline uint64_t time_access(const volatile uint8_t *p){
    uint64_t t0, t1; uint8_t v;
    __asm__ volatile("rdcycle %0":"=r"(t0)::"memory");
    v = *p;
    __asm__ volatile("rdcycle %0":"=r"(t1):"r"(v):"memory");
    g_sink = v;
    return t1 - t0;
}

static uint8_t *evict_buf;          /* big buffer used to thrash the caches    */

/* Touch one byte per line across a buffer bigger than the L2. Afterwards,
 * anything that was cached (including `target`) has been pushed out. */
static void thrash_cache(void){
    uint8_t s = 0;
    for (size_t i = 0; i < EVICT_BYTES; i += LINE) s += evict_buf[i];
    g_sink = s;
}

static int cmp_u64(const void *a, const void *b){
    uint64_t x = *(const uint64_t*)a, y = *(const uint64_t*)b;
    return (x > y) - (x < y);
}

/* sort, then print min / median / max */
static void stats(const char *name, uint64_t *v, int n){
    qsort(v, n, sizeof v[0], cmp_u64);
    printf("%-5s  min=%4llu  median=%4llu  max=%6llu  (cycles)\n", name,
        (unsigned long long)v[0], (unsigned long long)v[n/2],
        (unsigned long long)v[n-1]);
}

/* simple ASCII histogram between [lo, hi) */
static void histogram(const char *name, uint64_t *v, int n,
                      uint64_t lo, uint64_t hi, int bins){
    int *cnt = calloc(bins, sizeof(int));
    double w = (double)(hi - lo) / bins;
    for (int i = 0; i < n; i++){
        uint64_t x = v[i];
        int b = (x < lo) ? 0 : (x >= hi ? bins-1 : (int)((x - lo) / w));
        cnt[b]++;
    }
    int maxc = 1;
    for (int b = 0; b < bins; b++) if (cnt[b] > maxc) maxc = cnt[b];
    printf("--- %s histogram (x-axis = cycles) ---\n", name);
    for (int b = 0; b < bins; b++){
        uint64_t c0 = lo + (uint64_t)(b * w);
        int bars = cnt[b] * 40 / maxc;
        printf("%4llu | ", (unsigned long long)c0);
        for (int k = 0; k < bars; k++) putchar('#');
        printf("  %d\n", cnt[b]);
    }
    free(cnt);
}

int main(void){
    evict_buf = malloc(EVICT_BYTES);
    memset(evict_buf, 1, EVICT_BYTES);           /* fault in every page */

    uint8_t *target;
    if (posix_memalign((void**)&target, LINE, LINE)) { perror("memalign"); return 1; }
    target[0] = 42;

    uint64_t *hit  = malloc(SAMPLES * sizeof(uint64_t));
    uint64_t *miss = malloc(SAMPLES * sizeof(uint64_t));

    for (int i = 0; i < 1000; i++) (void)time_access(target);   /* warm up */

    /* HIT: access target so it is cached, then time it. */
    for (int i = 0; i < SAMPLES; i++){
        (void)*target;
        hit[i] = time_access(target);
    }
    /* MISS: evict everything, then time target (now uncached). */
    for (int i = 0; i < SAMPLES; i++){
        thrash_cache();
        miss[i] = time_access(target);
    }

    stats("HIT",  hit,  SAMPLES);
    stats("MISS", miss, SAMPLES);
    putchar('\n');
    histogram("HIT",  hit,  SAMPLES,   0, 120, 24);
    histogram("MISS", miss, SAMPLES,   0, 600, 24);

    uint64_t hmed = hit[SAMPLES/2], mmed = miss[SAMPLES/2];
    printf("\nSuggested HIT/MISS threshold ~ %llu cycles "
           "(anything slower than this = a miss)\n",
           (unsigned long long)((hmed + mmed) / 2));
    return 0;
}
