# 01 — Core primitives (the shared toolkit)

Every program in `src/` is built from the same handful of helpers. Understand these
and you understand 90% of the project. Read [ARCHITECTURE.md](ARCHITECTURE.md) first
for the map.

The toolkit has three jobs:
1. **Measure time precisely** → `rdcycle`, `time_access`
2. **Make a cache line cold (evict it)** → `thrash`, `make_evset` + `evict_l1`
3. **Stop the compiler cheating / control the CPU** → `g_sink`, `pin`

---

## 0. `g_sink` — the "black hole"

```c
static volatile uint8_t g_sink;
```

A single global byte. We write the result of every "useless" memory read into it.

**Why it exists.** A C compiler with `-O2` deletes code whose result is never used. If
we read a byte just to warm the cache and then ignore it, the compiler removes the read
— and our attack measures nothing. Writing the value to `g_sink` makes the read
"observable", so it is kept. `volatile` means "this variable can change unexpectedly,
never optimise accesses to it away."

> This is the exact bug that once gave a flat ~7% signal: the AES result was unused, so
> `-O2` deleted the whole encryption. The fix everywhere is "feed the result to a
> volatile sink."

---

## 1. `rdcycle` — the stopwatch

```c
static inline uint64_t rdcycle(void){
    uint64_t c;
    __asm__ volatile("rdcycle %0" : "=r"(c));
    return c;
}
```

- `rdcycle` is a **RISC-V instruction** that returns the CPU's cycle counter — how many
  clock cycles have elapsed. Resolution: **1 cycle**.
- `__asm__ volatile(...)` embeds that one raw instruction in C.
  - `"rdcycle %0"` — the instruction; `%0` is a placeholder for the first operand.
  - `"=r"(c)` — the operand: `=` write-only (output), `r` put it in a register, `(c)`
    then store that register into variable `c`.
  - `volatile` — forbids the compiler from moving, duplicating, or deleting it.
- `static inline` — paste the code at each call site (no function-call overhead, which
  would pollute the timing).

**On hardened systems this instruction is often disabled from user space** specifically
to stop timing attacks. On this board it's available — a precondition for the whole
project.

---

## 2. `time_access` — the core measurement

```c
static inline uint64_t time_access(const volatile uint8_t *p){
    uint64_t a, b;
    uint8_t v;
    __asm__ volatile("rdcycle %0" : "=r"(a) :: "memory");   // clock BEFORE
    v = *p;                                                  // the read we time
    __asm__ volatile("rdcycle %0" : "=r"(b) : "r"(v) : "memory"); // clock AFTER
    g_sink = v;                                              // keep the read alive
    return b - a;                                            // elapsed cycles
}
```

Returns how many cycles it took to read the byte at `p`. Small (~5) = cache hit; large
(~187) = miss. Every subtlety is about stopping the compiler from distorting the measurement:

| Piece | Why it's there |
|-------|----------------|
| `const volatile uint8_t *p` | `volatile` forces the read `*p` to actually happen |
| `"memory"` clobber (both asms) | compiler barrier — don't reorder memory ops around the timestamps |
| `"r"(v)` input on 2nd `rdcycle` | makes the 2nd timestamp **depend on** the loaded value → the load must finish before it |
| `g_sink = v;` | the read's result is "used", so it isn't deleted |
| `b - a` | after − before = the latency |

**The mental model:** start stopwatch → read one byte → stop stopwatch. The number is the
level the data came from. See [02_latency_levels.md](02_latency_levels.md) for how that
number maps to L1/L2/DRAM.

---

## 3. `thrash` — crude eviction (empty the whole cache)

```c
static uint8_t *big;                 // a buffer larger than the L2 (e.g. 4 MB)
static void thrash(void){
    uint8_t s = 0;
    for(size_t i = 0; i < BIG; i += 64) s += big[i];   // one read per 64-byte line
    g_sink = s;
}
```

- Reads a buffer **bigger than the 2 MB L2** (`BIG` = 3–4 MB). Pulling that much data
  through the cache displaces **everything** already in it — including whatever line we
  want to make cold.
- `i += 64` steps one cache line at a time (64-byte lines), so every line of `big` is
  touched once.
- `s += big[i]` and `g_sink = s` just make sure the reads aren't optimised away.

**Pros:** dead simple, guaranteed to evict. **Cons:** ~40,000–65,000 reads = milliseconds
— very slow on this in-order, blocking-cache core (misses can't overlap). That cost is
why we build the eviction set next.

---

## 4. `make_evset` + `evict_l1` — surgical eviction (L1 only)

```c
#define PAGE 4096
#define EV_N 24                         // a bit more than L1's 8 ways, for reliability
static uint8_t *evbuf;                  // our own buffer to draw addresses from
static volatile uint8_t *evset[EV_N];   // the chosen congruent addresses

static void make_evset(const volatile void *t){
    uintptr_t off = (uintptr_t)t & 0xFC0;            // bits 11:6 = the L1 set index
    for(int k = 0; k < EV_N; k++)
        evset[k] = evbuf + off + (size_t)k*PAGE;     // same set, different lines
}

static inline void evict_l1(void){
    uint8_t s = 0;
    for(int r = 0; r < 2; r++)                       // two passes = more reliable
        for(int k = 0; k < EV_N; k++) s += *evset[k];
    g_sink = s;
}
```

### The math (the part worth memorising)

The L1 cache has **64 sets**. Which set an address maps to is decided by **address bits
6–11**:

```
address:  [ .... tag .... ][ set index 11:6 ][ offset 5:0 ]
```

- `0xFC0` in binary is `1111 1100 0000` — exactly bits 6–11. So `t & 0xFC0` extracts the
  target's set index.
- `PAGE = 4096 = 2^12`. Adding 4096 to an address changes only bit 12 and up — it **never
  touches bits 6–11**. So `evbuf + off + k*4096` for `k = 0,1,2,…` are all addresses in
  the **same L1 set** as the target.
- The L1 set holds **8 lines (8 ways)**. Touching `EV_N = 24` colliding addresses fills
  the set and **evicts the target** — using ~24 reads instead of 40,000 (**~1000× faster**).

### Why L1 only (not L2)

Bits 6–11 sit *inside* the 4 KB page, so the OS's virtual→physical address translation
doesn't change them — the trick is exact for L1. The **L2** set index uses bits up to 15,
which **are** translated, so an L2 eviction set needs physical addresses (huge pages).
That is the Stage 2 work.

> `evict_l1` removes the line from L1 but it may still sit in L2. So after `evict_l1`, a
> "cold" line reads at **L2 speed (28)**, not DRAM (187). That's why the fast attacks set
> the hit/miss threshold *between L1 and L2* (≈16), while the thrash attacks (fully cold →
> DRAM) set it *between L2 and DRAM* (≈100). See
> [07_phase2_attack.md](07_phase2_attack.md).

---

## 5. `pin` — lock onto one CPU core

```c
static void pin(int core){
    cpu_set_t s; CPU_ZERO(&s); CPU_SET(core, &s);
    sched_setaffinity(0, sizeof(s), &s);
}
```

- Tells the OS "only run this process on CPU `core`."
- **Same-core attacks need this**: for two processes to share an **L1** cache they must be
  on the same core; for a single process, pinning (via `taskset -c 1` or this call) gives
  stable timing by avoiding migration between cores.
- Used explicitly in the two-process programs; for single-process ones we usually pin from
  the shell with `taskset -c 1`.

---

## 6. Small helpers you'll see

```c
static int cmp_u64(const void*a,const void*b){            // for qsort, to take a median
    uint64_t x=*(const uint64_t*)a, y=*(const uint64_t*)b; return (x>y)-(x<y);
}
```

- Used with `qsort` to sort timing samples so we can take the **median** (robust against a
  few outliers) instead of the noisy mean.

Common constants:

| Name | Value | Meaning |
|------|-------|---------|
| `LINE` | 64 | cache line size (bytes) |
| `PAGE` | 4096 | page size — the stride for L1-congruent addresses |
| `EV_N` | 16–24 | how many congruent lines we touch to evict (L1 is 8-way) |
| `THRESHOLD` / `thresh` | ~16 or ~100 | cycles cut-off: below = hit, above = miss |
| `BIG` / `EVICT_BYTES` | 3–4 MB | thrash buffer size (> 2 MB L2) |

---

## 7. How these combine (one line to remember)

> **evict → (victim runs) → `time_access`** = Evict+Reload.

`evict_l1()`/`thrash()` make a line cold; the victim maybe touches it; `time_access` tells
us whether it did. Every attack is that pattern in a loop. Next:
[02_latency_levels.md](02_latency_levels.md).
