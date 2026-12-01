# 02 — `latency_levels.c` (measure L1 / L2 / DRAM latency)

**Goal:** show, with histograms, the latency of each cache level — the "hit/miss
through L1, L2, RAM" measurement. Depends entirely on the primitives in
[01_core_primitives.md](01_core_primitives.md).

**Output:** three histograms (one per level) and the line
`L1 hit = 5, L2 hit = 28, DRAM miss = 187 cycles`.

---

## The one idea

To measure a level's latency, keep the target line **resident in that level and no
faster one**, then time it. We control that with how much we evict first:

| Measure | Make the line be in… | How |
|---------|----------------------|-----|
| L1 | L1 | just access it, then time |
| L2 | L2 but not L1 | access, then `evict_l1()` (L1-only eviction) |
| DRAM | neither cache | access, then `thrash()` (evict L1+L2) |

---

## The three measurement loops (the heart of the file)

```c
for(int i=0;i<SAMPLES;i++){ (void)*target;              l1[i]=time_access(target); }  // L1
for(int i=0;i<SAMPLES;i++){ (void)*target; evict_l1();  l2[i]=time_access(target); }  // L2
for(int i=0;i<SAMPLES;i++){ (void)*target; thrash();  dram[i]=time_access(target); }  // DRAM
```

Every loop does the same three things — **access, maybe evict, time** — the only
difference is the eviction step:

- `(void)*target;` — read the target so it's loaded into L1 (and L2). `(void)` = "read
  it, discard the value."
- **L1 row:** nothing between load and timing → still in L1 → `time_access` returns ~5.
- **L2 row:** `evict_l1()` kicks it out of L1 but it stays in L2 → returns ~28.
- **DRAM row:** `thrash()` reads a 4 MB buffer (> 2 MB L2) → kicks it out of both → ~187.

Same `time_access` each time; only the "how cold" changes. That *is* the experiment.

---

## Setup code (before the loops)

```c
posix_memalign((void**)&target, LINE, LINE);   // one 64-byte-aligned line to probe
target[0] = 1;                                  // touch it so the page is mapped
posix_memalign((void**)&evbuf, PAGE, (EV_N+2)*PAGE);  // buffer for the L1 eviction set
big = malloc(BIG); memset(big,1,BIG);           // the >L2 buffer for thrash
make_evset(target);                             // build evset[] for target's L1 set
for(int i=0;i<500;i++) (void)time_access(target); // warm-up (stabilise the pipeline)
```

- `posix_memalign(..., LINE, LINE)` — allocate `target` **aligned to 64 bytes** so it
  sits exactly on one cache line (no straddling two lines).
- `make_evset(target)` — fills `evset[]` with the ~24 congruent addresses (see
  [01](01_core_primitives.md#4-make_evset--evict_l1--surgical-eviction-l1-only)).
- The warm-up loop runs the timer a few hundred times first so the very first
  measurements aren't skewed by cold instruction caches etc.

---

## Reporting

```c
static void report(const char*name, uint64_t*v, int n, uint64_t hi){
    qsort(v,n,sizeof v[0],cmp_u64);          // sort to get the median
    printf("%-5s  median = %llu cycles ...", name, v[n/2], ...);
    // then bucket v[] into 20 bins and print '#' bars
}
```

- `qsort` + `v[n/2]` → the **median** (middle value), robust to a few slow outliers.
- The histogram buckets the samples so you *see* a tight cluster at each level.

---

## What you'll see & how to read it

Three clusters: a spike near **5** (L1), near **28** (L2), near **187** (DRAM). They
don't overlap — that separation is what makes a simple threshold reliable.

**Say this:** *"I measure each level by keeping the line resident in exactly that level —
no eviction for L1, L1-only eviction for L2, full eviction for DRAM — and time the same
read. The three medians, 5 / 28 / 187 cycles, are the hit/miss latencies through L1, L2
and memory."*

Next: [03_phase1_hitmiss.md](03_phase1_hitmiss.md) — using this to tell hit from miss.
