# 10 — The shared‑nothing cache covert channel (`xcore_pp_clk_*`)

**Goal:** a covert channel between two processes that removes all three "crutches"
the earlier channels used. This is the deep, everything‑explained reference for the
new version: the design, the logic, and a line‑by‑line code walkthrough.

| Crutch (old channels) | How we removed it | Section |
|---|---|---|
| one process `fork`s into two | **two independent programs** | §5 |
| both map the same page (shared memory) | **Prime+Probe + huge‑page set agreement** | §2, §6 |
| a shared counter coordinates turns | **shared‑clock synchronization** | §7 |

Fully annotated source: [`src/commented/pp_common.h`](../../src/commented/pp_common.h),
[`xcore_pp_clk_sender.c`](../../src/commented/xcore_pp_clk_sender.c),
[`xcore_pp_clk_receiver.c`](../../src/commented/xcore_pp_clk_receiver.c).
Result: **99.4 % bit / 98.2 % byte**, cross‑core, zero shared memory.

---

## 1. The three files and how they fit together

The channel is **three files** (contrast with the old single‑file `fork` channels):

```
pp_common.h              the engine: geometry + primitives, #included by both programs
xcore_pp_clk_sender.c    program A, pinned to core 1 — transmits
xcore_pp_clk_receiver.c  program B, pinned to core 0 — receives + scores
```

`pp_common.h` is a **header**, shared at *compile time*. That is **not** shared memory:
each program is compiled with its own private copy of the constants, and at run time
each `mmap`s its **own private** huge pages. The two processes never touch the same
byte of RAM. All they share is **knowledge** — the same cache‑set offsets, baked into
both binaries — plus the hardware cache itself.

There are also two tiny diagnostics, `pp_diag_sender.c` / `pp_diag_receiver.c` (§11),
that proved the core primitive works before we trusted it.

---

## 2. The mental model: a "set" is the unit of everything

The L2 cache is split into **1024 sets**. Any address is only allowed to live in one
set, chosen by physical address bits **[15:6]**. A set holds a few lines ("ways").

Everything in this channel is built on **one operation on one set**, in three verbs:

- **prime(S)** — read *my own* lines that map to set S, filling it with my data.
- **evict(S)** — read *other* lines of mine that also map to S, pushing the primed
  ones out.
- **probe(S)** — time re‑reading my primed lines. Slow ⇒ they were evicted ⇒
  *somebody touched set S since I primed it.*

The sender and receiver each have their own private lines, but if they use the
**same offset** inside their (different) huge pages, those lines map to the **same
physical set** (§6). So the sender's `evict(S)` pushes out the receiver's `prime(S)`
lines — across cores, through the shared inclusive L2 — and the receiver's `probe(S)`
sees it. That cross‑core eviction is the entire signal.

**One bit** = "was set S hammered during this time window?" 1 if the sender evicted
it, 0 if it left it alone.

---

## 3. The geometry in `pp_common.h`

### 3.1 Sizes and the set table

```c
#define HPAGE     (2*1024*1024)   // 2 MB huge page
#define EV_PAGES  2               // each process allocates 2 private huge pages
#define EV_PER_HP 32              // 32 congruent lines per huge page
#define EV_N      (EV_PAGES*EV_PER_HP)   // = 64 congruent lines per set
#define PRIME_N   16              // the receiver primes+probes 16 lines
#define EVICT_BASE 16             // the evict group starts at index 16...
#define EVICT_N   48              // ...and is 48 lines (16+48 = 64, DISJOINT)
```

Each **set** owns **64 congruent lines** (all mapping to that one physical L2 set).
Those 64 are split into two **disjoint** groups:

- lines `[0, 16)` — the **PRIME** group (the receiver fills + times these),
- lines `[16, 64)` — the **EVICT** group (a hammerer touches these to evict the set).

They are *different addresses in the same set*. That's the key to Prime+Probe working
within one process too: touching the evict group really does push the prime group out
(they compete for the same ways), yet neither process ever reads the other's lines.

### 3.2 The agreed offsets

```c
#define NBITS   8
#define SET_REQ (NBITS)     // 8  (only the old cache-handshake used these two)
#define SET_ACK (NBITS+1)   // 9
#define SET_CAL (NBITS+2)   // 10 — neutral set, used ONLY for calibration
#define NSETS   (NBITS+3)   // 11

static const size_t SET_OFF[NSETS] = {
  0x1000,0x1400,0x1800,0x1C00,0x2000,0x2400,0x2800,0x2C00,  // data bits 0..7
  0x0400,                                                    // REQ (unused here)
  0x0800,                                                    // ACK (unused here)
  0x3000                                                     // CAL (neutral)
};
```

These offsets are **the agreement**. Both programs compile the same table, so both
compute the same physical sets with no communication. They're spaced `0x400` apart so
each has a **distinct** set index, and each is `< 0x10000` so its 64 congruent lines
(spaced 64 KB) fit inside the huge page.

> **Historical note:** `SET_REQ`/`SET_ACK` are leftovers from the *cache‑handshake*
> attempts (§Journey, doc 09 / the report). The clocked version doesn't use them — it
> only uses the 8 data sets and the neutral `SET_CAL`. They're kept so the header still
> compiles for the diagnostic and the (abandoned) handshake programs.

### 3.3 Building the line sets — `pp_init()`

```c
static uint8_t *g_pool;                         // this process's private huge pages
static volatile uint8_t *g_set[NSETS][EV_N];    // 11 sets × 64 line pointers

static int pp_init(void){
    g_pool = mmap(NULL, EV_PAGES*HPAGE, PROT_READ|PROT_WRITE,
                  MAP_PRIVATE|MAP_ANONYMOUS|MAP_HUGETLB, -1, 0);   // PRIVATE huge pages
    if(g_pool==MAP_FAILED){ perror("mmap pool HUGETLB"); return -1; }
    memset(g_pool,1,EV_PAGES*HPAGE);            // fault the pages in now
    for(int s=0;s<NSETS;s++){
        int idx=0;
        for(int hp=0; hp<EV_PAGES; hp++)        // across both huge pages
            for(int k=0; k<EV_PER_HP; k++)      // 32 lines each, 64 KB apart
                g_set[s][idx++] = g_pool + hp*HPAGE + SET_OFF[s] + k*0x10000;
    }
    return 0;
}
```

For set `s`, line `k` in huge page `hp` lives at `pool + hp*HPAGE + SET_OFF[s] +
k*0x10000`. The `+ k*0x10000` (64 KB) is deliberate: 64 KB changes only bits ≥16, so
it leaves the set index [15:6] **unchanged** → every one of the 64 lines maps to the
same set as `SET_OFF[s]`. One huge page yields 32 such lines (2 MB ÷ 64 KB); we use two
pages to get 64 and to spread across the L2's 4 banks.

### 3.4 The three primitives

```c
static inline void prime_set(int s){            // fill the set with our 16 prime lines
    uint8_t v=0; for(int k=0;k<PRIME_N;k++) v+=*g_set[s][k]; g_sink=v;
}
static inline void evict_set(int s){            // touch the 48 DISJOINT evict lines
    uint8_t v=0; for(int k=EVICT_BASE;k<EVICT_BASE+EVICT_N;k++) v+=*g_set[s][k]; g_sink=v;
}
static inline uint64_t probe_set(int s){        // re-read the 16 primes, TIME it
    uint64_t t0=rdcycle(); uint8_t v=0;
    for(int k=0;k<PRIME_N;k++) v+=*g_set[s][k];
    uint64_t t1=rdcycle(); g_sink=v; return t1-t0;
}
```

- `g_sink` is a `volatile` global — assigning the read sum to it stops `-O2` from
  deleting these "useless" reads (the reads *are* the point).
- `probe_set` returns the **total cycles** to read all 16 prime lines. All resident ≈
  `16 × ~30 ≈ 470`; mostly evicted ≈ `16 × ~180 ≈ 2900`. A threshold in between decides
  "evicted or not" (§8).

---

## 4. Why these exact numbers (16 prime / 48 evict / 64 total)

- **64 to evict reliably.** Stage‑2's `l2_evset.c` measured that eviction becomes
  reliable (~100 %) around 64 congruent lines, because of the non‑ideal replacement
  policy and the 4‑bank interleave. Fewer lines evict only probabilistically.
- **16 to prime.** Priming ≈ the set's effective associativity (16 ways) fills it
  without the receiver evicting *itself*. Prime with far more and your own later primes
  knock out your earlier ones.
- **Disjoint groups.** Prime uses `[0,16)`, evict uses `[16,64)`. If they overlapped,
  "evicting" would just re‑read the primed lines (keeping them resident) instead of
  pushing them out.

---

## 5. Improvement 1 — two independent programs (no `fork`)

There is no `fork` anywhere. `xcore_pp_clk_sender.c` and `xcore_pp_clk_receiver.c`
each have their own `main`, are compiled to separate binaries, and are launched
separately (two terminals, or `./receiver & ./sender`). Each does:

```c
pin(CORE_x);     // lock to a fixed core (receiver→0, sender→1)
pp_init();       // allocate ITS OWN private huge pages, build ITS OWN line sets
```

`pin()` uses `sched_setaffinity` so the OS can't migrate them — essential both to prove
"cross‑core" and to keep each process's cache state stable. Because they're truly
separate processes, there is no parent/child relationship and no inherited memory.

---

## 6. Improvement 2 — no shared memory

This is the heart of it. Two facts combine:

**(a) The L2 set index is physical bits [15:6].** A normal 4 KB page only pins bits
[11:0] of an address (the page offset); bits [15:12] come from the physical frame the
OS picks, which user space can't see. So with 4 KB pages you can't know which set an
address lands in. A **2 MB huge page is 2 MB‑aligned**, so for any address inside it,
`virtual[20:0] == physical[20:0]` — the *entire* set index is known from the virtual
address, no root needed.

**(b) Same offset, different page, same set.** The receiver's line at
`its_pool + 0x1000` and the sender's line at `its_pool + 0x1000` are **different physical
addresses in different huge pages** — but both have offset `0x1000`, so both have the
same bits [15:6], so both map to the **same physical L2 set**.

Put together: the two processes **share no memory**, yet by using the same `SET_OFF[]`
values they contend in the same cache sets. The sender's `evict_set(0)` (its own lines)
pushes out the receiver's `prime_set(0)` lines (its own lines) — because they're the
same *set* — and the receiver detects it. No shared page, no `MAP_SHARED`, nothing.

The cross‑core part works because the **L2 is inclusive** (Stage 2 finding): the
sender's eviction in L2 forces the receiver's line out of the receiver's private L1 too,
so the receiver's probe really does see DRAM latency. We verified cross‑core Prime+Probe
directly at **97.9 % detection / 0 % false alarm** before building the channel (§11).

---

## 7. Improvement 3 — clock synchronization (no handshake)

### 7.1 Why not a cache handshake

We first tried to synchronize *through the cache* (a REQ/ACK strobe). It failed three
times (see the Journey). The fatal flaw: **probing re‑primes the set**, so a process
waiting for a signal to clear reads "cleared" for an instant even while it's still
asserted — the two sides slip out of lock‑step. Lock‑free mutual cache sync is nasty.

### 7.2 The clock trick

`CLOCK_MONOTONIC` is **one system‑wide clock** — both processes read the exact same
timeline, so there is **no relative drift**. They just agree on a schedule derived from
it, with no messages at all.

```c
#define FRAME_NS  100000ull        // 100 µs per 1-bit frame
#define ALIGN_NS  5000000000ull    // 5 s rendezvous quantum

static inline uint64_t now_ns(void){
    struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000000000ull + t.tv_nsec;
}
static inline void busy_until(uint64_t deadline){ while(now_ns() < deadline){} }
static inline uint64_t rendezvous_ns(void){ return (now_ns()/ALIGN_NS + 1)*ALIGN_NS; }
```

- **`rendezvous_ns()`** rounds "now" up to the next 5‑second boundary. If both
  programs are launched within the same 5‑second window (we launch them together), they
  compute the **identical** start time with no communication. Both then `busy_until`
  that time and begin frame 0 in lock‑step.
- **`FRAME_NS`** is the time budget for one bit. Within a frame, fixed fractions
  (20 % / 30–60 % / 70 %) carve out prime / hammer / probe slots (§9, §10).
- **`busy_until`** spin‑waits on the clock (no sleeping → no cache pollution, no
  descheduling).

Because every frame's absolute time is `start + frame_index * FRAME_NS`, computed the
same way on both sides, each frame `i` happens at the same instant for sender and
receiver — automatically, forever, with no handshake.

---

## 8. Self‑calibration (local, no communication)

Each process must know the "evicted vs resident" cycle threshold. It measures this
**locally**, on the **neutral set** `SET_CAL` that nobody ever signals on:

```c
static uint64_t self_calibrate(int s){
    enum{C=500}; static uint64_t f[C], sl[C];
    for(int i=0;i<C;i++){ prime_set(s);              f[i]=probe_set(s); }   // resident
    for(int i=0;i<C;i++){ prime_set(s); evict_set(s); sl[i]=probe_set(s); } // self-evicted
    uint64_t mf=med(f,C), ms=med(sl,C);
    uint64_t thr=(mf+ms)/2; if(thr<=mf+2) thr=mf+3;
    return thr;                                       // midpoint of the two medians
}
```

- **fast sample:** prime then probe → all resident → ~470 cycles.
- **slow sample:** prime, self‑evict (disjoint lines), probe → evicted → ~2900 cycles.
- threshold = midpoint ≈ 1680. **Median**, not mean, so a stray context‑switch outlier
  can't skew it.

Measured: `fast ≈ 470, slow ≈ 2900 → thresh ≈ 1680` — a clean ~6× gap. Using the
**neutral** set is important: an earlier bug calibrated on a set the partner was already
hammering, producing a garbage threshold (`3315 vs 3375`) and a 50 % coin‑flip.

---

## 9. The sender logic (`xcore_pp_clk_sender.c`)

```c
pin(CORE_TX);                 // core 1
pp_init();                    // its own huge pages + line sets
srand(SEED);                  // same seed as receiver -> same byte stream to score
uint64_t start = rendezvous_ns();   // same value the receiver computes

for(int r=0; r < WARMUP+NBYTES; r++){
    uint8_t byte = (r<WARMUP) ? ((r&1)?0xFF:0x00) : (rand()&0xFF);
    for(int bit=0; bit<NBITS; bit++){              // SERIAL: one bit per frame
        int one = (byte >> bit) & 1;
        for(int rep=0; rep<REPEAT; rep++){         // send each bit REPEAT (=3) times
            uint64_t fidx = ((uint64_t)r*NBITS + bit)*REPEAT + rep;   // global frame #
            uint64_t fs   = start + fidx*FRAME_NS;                    // its absolute time
            busy_until(fs + (FRAME_NS*3)/10);                        // wait to 30%
            uint64_t hammer_end = fs + (FRAME_NS*6)/10;              // hammer until 60%
            if(one) while(now_ns() < hammer_end) evict_set(0);       // HAMMER set 0
        }
    }
}
```

Reading it:

- **Byte stream:** the first `WARMUP` bytes are a known pattern (`0xFF`/`0x00`) to let
  everything settle (not scored). After that, `rand()&0xFF` — and because the receiver
  uses the **same seed**, it can regenerate every byte to score accuracy.
- **Serial, one set:** the 8 bits of a byte are sent **one at a time**, each in its own
  frame, and **always on set 0**. Only one set is ever active (§11 explains why).
- **Repetition:** each bit is sent `REPEAT = 3` times in 3 consecutive frames; the
  receiver majority‑votes them.
- **The global frame number** `fidx = (r*8 + bit)*3 + rep` is computed identically on
  both sides, so `fs` (the absolute frame time) matches the receiver's exactly.
- **Transmit = hammer or stay silent.** For a `1` bit, the sender *continuously* evicts
  set 0 during [30 %, 60 %] of the frame — continuous hammering is the regime measured
  at 97.9 %. For a `0` bit it does nothing; the receiver's primed lines stay resident.

---

## 10. The receiver logic (`xcore_pp_clk_receiver.c`)

```c
pin(CORE_RX);                 // core 0
pp_init();
uint64_t thr = self_calibrate(SET_CAL);   // local threshold, neutral set
srand(SEED);
uint64_t start = rendezvous_ns();          // same value the sender computes

for(int r=0; r < WARMUP+NBYTES; r++){
    uint8_t recv=0;
    for(int bit=0; bit<NBITS; bit++){
        int vote=0;
        for(int rep=0; rep<REPEAT; rep++){
            uint64_t fidx = ((uint64_t)r*NBITS + bit)*REPEAT + rep;
            uint64_t fs   = start + fidx*FRAME_NS;
            busy_until(fs + (FRAME_NS*2)/10);     // 20%: PRIME in the quiet
            prime_set(0);
            busy_until(fs + (FRAME_NS*7)/10);     // 70%: PROBE after the hammer
            if(probe_set(0) >= thr) vote++;       // slow -> this copy says "1"
        }
        if(vote*2 > REPEAT) recv |= (1u<<bit);    // majority of 3 -> the bit
    }
    uint8_t truth = (r<WARMUP) ? ((r&1)?0xFF:0x00) : (rand()&0xFF);
    // (for r>=WARMUP) compare recv vs truth, count bit/byte errors
}
```

The three timing points per frame are the crux:

1. **Prime at 20 %** — *before* the sender starts hammering at 30 %. Priming must
   happen in the **quiet**: priming while the sender hammers disturbs the baseline and
   creates false 1s (we learned this the hard way — it dropped accuracy to 78 %).
2. **Hammer window 30–60 %** (sender's side) — the receiver does nothing here.
3. **Probe at 70 %** — *after* the hammer. If set 0's primed lines are now slow, the
   sender hammered it ⇒ bit 1.

**Voting:** each bit is read 3 times; `vote*2 > REPEAT` is "≥2 of 3 said 1". With ~98 %
per‑read accuracy and *independent* errors, a 3‑vote pushes the bit error below ~1 %.

**Scoring:** the receiver regenerates `truth` from the same PRNG and XORs it with
`recv`; set bits in the XOR are errors. (Only `r ≥ WARMUP` is scored.)

---

## 11. Why serial + single‑set (the key finding)

The obvious design sends all **8 bits in parallel** (8 sets per frame) for 8× the
bandwidth. We tried it — and got a stubborn ~94 % with **systematic** errors: the same
bytes failed the same way every run, so **majority voting didn't help** (voting only
fixes *random* errors).

Systematic errors meant the 8 sets were **interfering with each other**. The likely
cause is the L2's **4‑bank** structure (characterized in Stage 2): our 8 data‑set
offsets, spaced `0x400`, all landed in one bank, so hammering some sets collaterally
disturbed others — deterministically.

The fix was to **remove the interference entirely**: send one bit at a time on the
**single set** (`set 0`) that the diagnostic had already proven clean at 97.9 %. With
only one set ever active, there's nothing to interfere, errors become **random**, and
voting works → **99.4 %**. The cost is 8× lower throughput (serial) — a deliberate,
honest trade.

**The bandwidth lever for later:** a *bank‑aware* set selection — pick offsets that land
in **different** banks so several bits can go in parallel without interference. That
would restore most of the parallel speed at the same accuracy.

### The diagnostic that unblocked everything

`pp_diag_sender.c` just hammers set 0 forever; `pp_diag_receiver.c` primes+probes set 0
in a tight loop and reports the fraction that look evicted. Run alone → **0 %** evicted
(baseline). Run with the sender → **97.9 %** evicted. That one measurement proved the
cross‑core Prime+Probe *primitive* was perfect and that every earlier failure was purely
the synchronization — which is what led us to abandon the cache handshake for the clock.

---

## 12. Results and trade‑offs

| Metric | Value |
|---|---|
| Bit accuracy | **99.44 %** (45 / 8000 bits) |
| Byte accuracy | **98.2 %** (18 / 1000) |
| Throughput | ~3.3 kbit/s (serial + 3× voting) |
| Shared memory | **0 bytes** |
| Synchronization | shared clock only (no handshake, no pipe) |
| Cross‑core detection (measured) | 97.9 % / 0 % false alarm |

**Say this:** *"Two independent processes on two cores, sharing no memory and exchanging
no messages, moved bytes at 99.4 % bit fidelity through the shared inclusive L2 — one
hammering a cache set, the other timing it, kept in step by a clock they both read.
Parallelizing across sets hit the L2 bank interleave as systematic interference, so we
transmit serially on one proven set; a bank‑aware set is the path back to high bandwidth."*

Next: port this same primitive to the **AES key‑recovery attack** (Prime+Probe,
no shared tables) — see the Stage 3 plan.
