# 09 — `xcore_covert.c` (cross-core covert channel)

**Goal:** the Stage 2 milestone — two **separate processes on two different CPU
cores** exchange a message through the **shared L2 cache** alone. No pipe, socket,
or shared data value carries the message; the bits ride on *which cache lines are
warm*.

This is the cross-core sequel to [05_phase1_covert.md](05_phase1_covert.md). Read
that first — this doc focuses on **what changed** when we moved from one core to two.
Depends on [01_core_primitives.md](01_core_primitives.md) and
[ARCHITECTURE.md](ARCHITECTURE.md).

A fully line-by-line annotated copy of the source is in
[`src/commented/xcore_covert.c`](../../src/commented/xcore_covert.c).

---

## The big picture in one paragraph

The sender on **core 1** warms some of 8 cache-line "slots"; the receiver on
**core 0** evicts the cache, lets the sender encode, then times the 8 slots —
fast = bit 1, slow = bit 0. Core 0 cannot see core 1's private L1 at all. The only
thing that makes this work is that the **L2 is shared by all cores AND inclusive**:
when core 1 touches a line, that line is forced into the shared L2, where core 0
can time it. **Inclusivity is the bridge across the core boundary.**

---

## What's the same as Stage 1

- **8 slots = 8 bits.** One byte rides on 8 cache lines spaced 512 bytes apart (so
  each lands in its own cache set). Warm a slot = send a 1.
- **`time_access()`** is the same ruler: read a byte, count cycles, fast vs slow.
- **Same PRNG seed on both sides** so the receiver knows the "truth" byte and can
  score itself.
- **The sync counter never carries the message** — only turn numbers. Data lives
  entirely in cache state.

## What changed for cross-core (the Stage 2 lessons)

### 1. Two cores, not one → a real request/ack handshake
Stage 1 pinned both processes to the *same* core, so they alternated and a single
`seq` counter sufficed. Here they run on **different cores in parallel**, so we use
a two-field handshake in a shared struct:

```c
typedef struct { volatile uint64_t req, ack; volatile int fin; } ctrl_t;
```
- Receiver bumps `req` → "I've evicted, encode now."
- Sender sees it, warms the slots, sets `ack = req` → "done."
- Receiver waits for `ack == req`, then times the slots.

We spin-wait on these (`while(... ) sched_yield();`) instead of using a semaphore
**on purpose**: a semaphore is a kernel call that sleeps/wakes the process and
pollutes the cache we're trying to measure. A spin on a `volatile` shared word is
the lowest-latency cross-core signal and keeps both processes hot on their cores.

### 2. The leak now travels through L2, not L1
`warm` here means the line is sitting in the **shared L2** (~38 cycles from the
other core), not a private L1. `cold` means it was evicted all the way to **DRAM**
(~150). The ~38-vs-150 gap is the signal.

### 3. The eviction is a 4 MB "thrash"
```c
for(size_t k=0;k<BIG;k+=LINE) s += big[k];   // BIG = 4 MB > 2 MB L2
```
Reading 4 MB (one byte per 64-byte line) flushes the whole 2 MB L2, forcing every
slot cold. RISC-V has no flush instruction, so this is our stand-in.
*Weakness:* it's slow (~17 ms/byte) — fixed in `xcore_covert_fast.c` with a surgical
L2 eviction set.

### 4. Re-warm the TLB after the thrash
```c
(void)*tlbwarm;   // one far byte on the slots' page
```
The 4 MB thrash also flushes the **TLB** (the virtual→physical address cache). If
we timed a slot now, the CPU would first do a slow page-table walk and we'd misread
it as cold. Reading one *far* byte on the same page reloads the translation without
pulling the slot lines back. (This is the same page-walk effect discussed in
[02_latency_levels.md](02_latency_levels.md): DRAM ≈ 150 pure vs ≈ 300 with a walk.)

### 5. Auto-calibrated threshold
Stage 1 hard-coded `THRESHOLD = 100`. Here the first `CAL = 200` rounds send **known**
bytes (`0xFF`/`0x00`), the receiver collects the warm and cold latencies, takes the
**median** of each (robust to outliers), and sets the cutoff at the midpoint:
```c
thresh = (median_warm + median_cold) / 2;   // measured ≈ (38+150)/2 ≈ 94
```

---

## The per-round protocol (receiver's view)

```c
for each round r:
    thrash();                 // A. evict: all slots now cold (DRAM)
    c->req = ++rc;            // B. tell sender "go"
    while(c->ack != req) ;    //    wait (sender warms slots in parallel on core 1)
    (void)*tlbwarm;           // C. reload the page translation
    for b in 0..7:            // D. decode: time each slot
        if time_access(slot[b]) < thresh:  recv |= 1<<b;
    // compare recv to the known byte -> accuracy
```

---

## Result & honest caveats

**~99.3 % bit / ~94.4 % byte accuracy, ~460 bit/s** over 1000 bytes
(calibration warm = 38, cold = 150, threshold ≈ 94).

- Byte accuracy ≈ `0.9929^8 ≈ 94.4 %`, exactly what independent single-bit errors
  predict — a nice consistency check that nothing weird is correlating the errors.
- ~2× the Stage-1 throughput because the two cores work in parallel instead of
  ping-ponging on one core.
- Honest caveat: `req`/`ack` still live in shared memory (synchronisation uses
  shared memory; only the *data* rides on cache timing). Stage 3 (containers) removes
  shared memory entirely.

**Say this:** *"Two processes on two different cores, sharing one page. The sender
warms cache lines; the receiver, on the other core, times them. They share no L1 —
the bits cross through the shared, inclusive L2. A counter only coordinates turns;
it never holds the message."*

Next: `xcore_covert_fast.c` — same channel, but the 4 MB thrash is replaced by a
surgical huge-page **L2 eviction set** (~52× faster), the exact primitive the
cross-core AES attack (`xcore_aes.c`) reuses.
