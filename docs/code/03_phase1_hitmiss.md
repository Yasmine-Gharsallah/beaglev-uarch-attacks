# 03 — `phase1_hitmiss.c` (prove we can tell hit from miss)

**Goal:** the project's proof-of-concept. Time one line when it's **cached** and when
it's **evicted**, 2000 times each, and histogram both. If the two histograms separate,
timing reveals cache residency — and everything else becomes possible.

Depends on [01_core_primitives.md](01_core_primitives.md).

---

## The two measurement loops

```c
// HIT: access the line (it is now cached), then time it
for(int i=0;i<SAMPLES;i++){
    (void)*target;              // ensure cached
    hit[i] = time_access(target);
}
// MISS: evict the whole cache, then time it (now uncached)
for(int i=0;i<SAMPLES;i++){
    thrash();                   // make target cold
    miss[i] = time_access(target);
}
```

- **HIT loop:** read the line, then time the next read → it's in L1 → ~5 cycles.
- **MISS loop:** `thrash()` reads a 4 MB buffer (> L2), evicting the target from all
  caches, then time → it comes from DRAM → ~187 cycles.

That contrast is the entire point of the program.

---

## Why `thrash` here (not the eviction set)

This is the very first program; it uses the simplest possible eviction (`thrash`) to
avoid introducing the eviction-set machinery yet. It's slow but crystal clear. The fast
eviction set arrives later in [07_phase2_attack.md](07_phase2_attack.md).

---

## The statistics / histogram

```c
stats("HIT",  hit,  SAMPLES);     // sort, print min / median / max
stats("MISS", miss, SAMPLES);
histogram("HIT",  hit,  SAMPLES, 0, 120, 24);   // bars between 0 and 120 cycles
histogram("MISS", miss, SAMPLES, 0, 600, 24);   // bars between 0 and 600 cycles
```

- `stats` sorts the array (`qsort` + `cmp_u64`) and prints min / **median** / max.
- `histogram` buckets samples into bins and prints `#` bars so the clusters are visible.
- Different x-ranges (120 for hits, 600 for misses) because the two live at very
  different scales.

At the end it prints a suggested threshold = midpoint of the two medians (~96).

---

## The measured result (what it printed on the board)

```
HIT    min=5  median=5  max=5           ← every hit was exactly 5 cycles
MISS   min=37 median=187 max=409        ← misses cluster ~150–210 (DRAM)
```

- **HIT = exactly 5 every time** → zero variance, thanks to the in-order U54. This
  stability is why a tiny signal is unambiguous.
- **MISS ≈ 187** with a tail to ~350 (those extra-slow ones also hit a TLB miss → a page
  table walk on top of the DRAM access).
- A ~37× gap. Any threshold around 50–140 cleanly separates them.

**Say this:** *"This is the proof of concept. I time one line cached versus evicted; the
histograms don't overlap — 5 versus ~187 cycles — so a threshold around 100 tells hit from
miss almost perfectly. Every later result rests on this."*

Next: [04_phase1_channel.md](04_phase1_channel.md) — turning one bit into a whole byte.
