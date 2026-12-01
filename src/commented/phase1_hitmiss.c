/* =============================================================================
 * phase1_hitmiss.c  —  PROOF OF CONCEPT: can we tell a cache hit from a miss?
 * =============================================================================
 * Idea: time ONE memory line twice —
 *    once while it is cached  (HIT  -> fast, ~5 cycles)
 *    once after we evict it   (MISS -> slow, ~187 cycles)
 * Collect 2000 samples of each and print a histogram. If the two histograms
 * do not overlap, then "timing reveals cache residency" — the basis of
 * everything else in this project.
 *
 * Build & run on the board:
 *     gcc -O2 phase1_hitmiss.c -o phase1_hitmiss
 *     taskset -c 1 ./phase1_hitmiss      (pin to one core for stable timing)
 * ---------------------------------------------------------------------------*/
#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define SAMPLES     2000            /* how many times we time each case        */
#define EVICT_BYTES (4*1024*1024)   /* 4 MB  — bigger than the 2 MB L2, so      */
                                    /* reading it all evicts EVERYTHING         */
#define LINE        64              /* cache line size (measured in Phase 0)    */

/* The "black hole": we store discarded reads here so the compiler cannot
 * delete them as useless. 'volatile' = never optimise accesses to it away.   */
static volatile uint8_t g_sink;

/* --- time one read of *p, in CPU cycles (hit ~5, miss ~187) --------------- */
static inline uint64_t time_access(const volatile uint8_t *p){
    uint64_t t0, t1;
    uint8_t v;
    /* read the cycle counter BEFORE the access; "memory" stops reordering    */
    __asm__ volatile("rdcycle %0" : "=r"(t0) :: "memory");
    v = *p;                                  /* <-- the single read we time    */
    /* read the counter AFTER; "r"(v) forces the load to finish first         */
    __asm__ volatile("rdcycle %0" : "=r"(t1) : "r"(v) : "memory");
    g_sink = v;                              /* keep the read alive            */
    return t1 - t0;                          /* elapsed cycles                 */
}

static uint8_t *evict_buf;          /* the big (>L2) buffer used to evict      */

/* --- make everything cold by reading a buffer larger than the whole cache - */
static void thrash_cache(void){
    uint8_t s = 0;
    for (size_t i = 0; i < EVICT_BYTES; i += LINE)   /* one read per 64B line  */
        s += evict_buf[i];
    g_sink = s;                                      /* keep the reads alive   */
}

/* comparison function so qsort can sort our timing samples (to take a median)*/
static int cmp_u64(const void *a, const void *b){
    uint64_t x = *(const uint64_t*)a, y = *(const uint64_t*)b;
    return (x > y) - (x < y);
}

/* print min / median / max of a sample array                                 */
static void stats(const char *name, uint64_t *v, int n){
    qsort(v, n, sizeof v[0], cmp_u64);
    printf("%-5s  min=%4llu  median=%4llu  max=%6llu  (cycles)\n", name,
        (unsigned long long)v[0], (unsigned long long)v[n/2],
        (unsigned long long)v[n-1]);
}

/* print a simple ASCII histogram of v[] between [lo,hi) using 'bins' buckets */
static void histogram(const char *name, uint64_t *v, int n,
                      uint64_t lo, uint64_t hi, int bins){
    int *cnt = calloc(bins, sizeof(int));
    double w = (double)(hi - lo) / bins;              /* width of one bucket   */
    for (int i = 0; i < n; i++){
        uint64_t x = v[i];
        int b = (x < lo) ? 0 : (x >= hi ? bins-1 : (int)((x - lo) / w));
        cnt[b]++;
    }
    int maxc = 1;                                     /* for scaling the bars  */
    for (int b = 0; b < bins; b++) if (cnt[b] > maxc) maxc = cnt[b];
    printf("--- %s histogram (x = cycles) ---\n", name);
    for (int b = 0; b < bins; b++){
        uint64_t c0 = lo + (uint64_t)(b * w);
        int bars = cnt[b] * 40 / maxc;                /* bar length, max 40    */
        printf("%4llu | ", (unsigned long long)c0);
        for (int k = 0; k < bars; k++) putchar('#');
        printf("  %d\n", cnt[b]);
    }
}

int main(void){
    evict_buf = malloc(EVICT_BYTES);
    memset(evict_buf, 1, EVICT_BYTES);        /* fault in every page up front  */

    /* one 64-byte-aligned target line to probe                               */
    uint8_t *target;
    if (posix_memalign((void**)&target, LINE, LINE)) { perror("memalign"); return 1; }
    target[0] = 42;

    uint64_t *hit  = malloc(SAMPLES * sizeof(uint64_t));
    uint64_t *miss = malloc(SAMPLES * sizeof(uint64_t));

    for (int i = 0; i < 1000; i++) (void)time_access(target);  /* warm up      */

    /* HIT: access the line (now cached), then time it                        */
    for (int i = 0; i < SAMPLES; i++){
        (void)*target;
        hit[i] = time_access(target);
    }
    /* MISS: evict everything, then time the (now cold) line                  */
    for (int i = 0; i < SAMPLES; i++){
        thrash_cache();
        miss[i] = time_access(target);
    }

    stats("HIT",  hit,  SAMPLES);
    stats("MISS", miss, SAMPLES);
    putchar('\n');
    histogram("HIT",  hit,  SAMPLES,   0, 120, 24);   /* hits live near 5      */
    histogram("MISS", miss, SAMPLES,   0, 600, 24);   /* misses near ~187      */

    /* a reasonable hit/miss threshold is the midpoint of the two medians     */
    uint64_t hmed = hit[SAMPLES/2], mmed = miss[SAMPLES/2];
    printf("\nSuggested HIT/MISS threshold ~ %llu cycles\n",
           (unsigned long long)((hmed + mmed) / 2));
    return 0;
}
