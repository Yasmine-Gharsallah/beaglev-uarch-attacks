# Micro-architectural Attacks on a RISC-V Computer (BeagleV Fire)

Replicating — and adapting to RISC-V — the classic cache side-channel attacks that
were originally demonstrated on x86, on a **BeagleV Fire** (Microchip PolarFire SoC,
SiFive U54 cores). Target deliverable: the **180–200 hour** version (replicate known
attacks across three isolation levels, then design new attacks and countermeasures).

> **What works so far (Stages 1 & 2 complete):** a full cache-timing toolchain on
> RISC-V (hit/miss discrimination, L1 + huge-page L2 eviction sets), two-process
> **covert channels** (same-core 98.98 %; cross-core over the shared L2), and a
> **first-round AES-128 key-recovery attack** — recovering the top nibble of **all
> 16 key bytes (16/16)** in one process (4.8 s), **16/16 across a real process
> boundary** (58 s), and the headline **16/16 across the core boundary** (49.6 s,
> `src/xcore_aes.c`): a victim on core 1 and an attacker on core 0 that never reads
> the victim's memory, leaking through the shared **inclusive L2**. The key never
> leaves the victim. **Stage 3 started:** a **shared-nothing** covert channel —
> two independent processes, **no shared memory**, **clock-synchronized** (no
> handshake) — moves bytes cross-core at **99.4 %** via Prime+Probe (`src/xcore_pp_clk_*.c`).

A detailed, explained write-up with figures is in [`docs/report.html`](docs/report.html)
(open it and "Save as PDF" to get the PDF). The running experimental log is in
[`notes/LAB_NOTEBOOK.md`](notes/LAB_NOTEBOOK.md).

---

## 1. What this project is

A **micro-architectural side-channel attack** recovers a secret from a victim program
*without reading its memory*, by observing side effects of hardware both programs
share. Here the shared hardware is the **cache**: a cache *hit* is fast, a *miss* is
slow, so by timing our own memory accesses we learn **which cache lines the victim
touched**. Table-based AES touches tables at indices that depend on
`plaintext XOR key`, so the leaked access pattern reveals the key.

The professor's three-stage progression (each stage tightens isolation; we show the
leak survives):

| Stage | Setup | Shared resource | What it proves |
|-------|-------|-----------------|----------------|
| 1 | 2 processes, **same core** | private **L1** cache | attack works in the easiest case |
| 2 | 2 processes, **different cores** | shared **L2** (LLC) | leak survives when L1 is not shared |
| 3 | different cores **+ containers** | still the shared **L2** | OS/namespace isolation is not a hardware boundary |

For each stage we first build a **covert channel** (both ends are our code — proves
the channel and measures it), then the real **side-channel** key recovery.

---

## 2. Hardware platform (measured in Phase 0)

| Property | Value |
|----------|-------|
| SoC | Microchip PolarFire SoC MPFS |
| Cores | 4 × SiFive U54 (RV64GC, in-order) usable, ids 0–3 (+1 hidden E51 monitor) |
| ISA | `rv64imafdc` — **no `zicbom`** (no flush instr.), **no crypto ext** (AES is software) |
| L1 I/D | 32 KB each, 8-way, 64 B line, 64 sets, **private per core** |
| L2 | 2 MB, 32-way, 64 B line, 1024 sets, **shared by all 4 cores** |
| Cycle counter | `rdcycle` readable from user space (1-cycle resolution) |
| Latency ladder | **L1 ≈ 6, L2 ≈ 33, DRAM ≈ 151 cyc** (pure) / **≈ 317** with a TLB page-walk — recalibrated 2026-12-08, see `notes/LAB_NOTEBOOK.md` |

### RISC-V adaptations (differences from the x86 literature — themselves results)
1. **No `clflush`** → no textbook Flush+Reload. We use **eviction-based** methods
   (thrash, then surgical **L1 eviction sets**).
2. **In-order U54** → no Spectre/Meltdown; this is a pure **cache** side-channel project.
3. **`rdcycle` works from user space** → excellent 1-cycle timer (often disabled on
   hardened systems).
4. No hardware virtualization (H-ext) → Stage 3 "VMs" are **containers** (Docker).

---

## 3. Repository structure

```
recon/     Phase 0 scripts (board characterization)
src/       attack / victim C sources (built on the board)
notes/     LAB_NOTEBOOK.md — running experimental log
docs/      report.html — full write-up (Save as PDF)
results/   captured outputs / data
```

### Source files
| File | What it is |
|------|-----------|
| `recon/recon.sh`, `recon/rdcycle_test.c` | Phase 0 board characterization |
| `src/phase1_hitmiss.c` | measures cache HIT vs MISS latency → the "see the cache" histogram |
| `src/phase1_channel.c` | reads a byte out of the cache (8 lines = 8 bits) — the readout primitive |
| `src/phase1_covert.c` | **two-process covert channel** (fork, shared mmap, same core) |
| `src/aes_ttable.c` | verified table-based AES-128 victim (passes FIPS-197 vector) |
| `src/phase2_leak.c` | round-1 AES key-nibble recovery (full-eviction, slow, strong signal) |
| `src/phase2_fast.c` | same attack with an **L1 eviction set** (~300× faster) + latency calibration |
| `src/phase2_all16.c` | recover the top nibble of **all 16 key bytes** (16/16, single process) |
| `src/phase2_2proc.c` | **two-process** victim/attacker sharing the `Te` tables — true Stage 1 |

---

## 4. Build & run (on the board)

All C files are standalone. Copy a file to the board (or paste via the Cockpit
terminal), then:

```bash
# Phase 0 - characterize the machine
sh recon.sh | tee recon_output.txt
gcc -O2 rdcycle_test.c -o rdcycle_test && ./rdcycle_test

# Phase 1 - see the cache, then read bytes out of it
gcc -O2 phase1_hitmiss.c -o phase1_hitmiss && taskset -c 1 ./phase1_hitmiss
gcc -O2 phase1_channel.c -o phase1_channel && taskset -c 1 ./phase1_channel
gcc -O2 phase1_covert.c  -o phase1_covert  && ./phase1_covert

# Phase 2 - AES attack
gcc -O2 -DSELFTEST aes_ttable.c -o aes_ttable && ./aes_ttable   # expect SELF-TEST PASSED
gcc -O2 phase2_fast.c  -o phase2_fast  && taskset -c 1 ./phase2_fast    # 1 key nibble, fast
gcc -O2 phase2_all16.c -o phase2_all16 && taskset -c 1 ./phase2_all16   # all 16 nibbles (~5 s)
gcc -O2 phase2_2proc.c -o phase2_2proc && ./phase2_2proc               # two processes (slow)
```

`taskset -c 1` pins the process to core 1 for stable timing.

---

## 5. Results so far

| Experiment | Result |
|-----------|--------|
| Cache hit/miss discrimination | latency ladder L1 = 5, L2 = 28, DRAM ≈ 187 cyc |
| Cache readout (1 process, 8-bit) | 99.65 % bit accuracy over 5000 bytes |
| **Covert channel (2 processes, same core)** | **98.98 % bit / 92.15 % byte accuracy**, 228 bit/s |
| AES-128 victim correctness | matches FIPS-197 test vector (SELF-TEST PASSED) |
| AES round-1 recovery, 1 byte | correct; spike at matching nibble clearly above baseline |
| Eviction-set optimization | **169,000 encryptions/s**, ~300× faster than full-thrash |
| **AES round-1 recovery, all 16 bytes (1 process)** | **16/16 nibbles** in 4.8 s (128→64-bit key) |
| **AES recovery across two processes (Stage 1)** | **16/16 nibbles** in 58 s; key stays in victim's memory |
| Eviction strategy (cross-process) | thrash 13/16 in ~22 min → L1 eviction set 16/16 in 58 s |
| **Latency recalibration (2026-12-08, clean)** | L1 = 6, L2 = 33, DRAM = 151 (pure) / 317 (with TLB walk); measured page-walk ≈ 166 cyc; `thrash` evicts ~97 % of the time |
| **Cross-core covert channel (2 proc, different cores, shared L2)** | **99.3 % bit / 94.4 % byte**, ~460 bit/s (thrash) — comparable accuracy to same-core Stage 1, ~2× throughput |
| **Cross-core covert channel — fast (L2 eviction set, huge pages)** | **~24,000 bit/s (~52×)**; bit ~99.0 % / byte ~92.6 % (speed/reliability trade-off) |
| **Cross-core AES round-1 recovery (Stage 2 headline)** | **16/16 nibbles across the core boundary** (64/128 key bits) in 49.6 s; victim core 1, attacker core 0, shared-huge-page tables + L2 eviction set (Evict+Reload). Calibration L2-hit=28 / DRAM=173; matching-nibble hot-rate 100 % vs ~90 % floor (+9–10 % round-1 margin) |
| **Cross-core Prime+Probe detection (no shared memory)** | **97.9 %** eviction detected / **0 %** false alarm — core 0 sees core 1 touch a shared L2 set with zero shared memory (`src/pp_diag_*.c`) |
| **Shared-nothing covert channel (2 proc, 2 cores)** | **99.4 % bit / 98.2 % byte**, ~3.3 kbit/s — **no fork, no shared memory, clock-synchronized** (no handshake). Serial Prime+Probe on one set + 3× majority vote (`src/xcore_pp_clk_*.c`). Removes all three "crutches" of the earlier channels |

### Stage 2 — hardware characterization (measured 2026-12-09)

| Question | Measured answer |
|----------|-----------------|
| Private vs shared caches | L1 **private** (per core), L2 **shared** by all 4 cores; cross-core access 68 cyc vs 493 cold |
| L2 inclusive of L1D? | **Yes** — core 1 evicting the shared L2 knocks the line out of core 0's private L1 (6 → 169). Enables cross-core Evict+Reload. |
| Coherence cost | cross-core L2 hit ≈ 68 cyc = local L2 (33) + **~35 cyc** |
| Hardware data prefetcher | **none detectable** (~0% across distance/stride/train sweeps) — channel is prefetch-quiet |
| L2 geometry / eviction set | effective associativity **16** (4 banks × 512 sets × 16 ways; sysfs "32-way" is the aggregate). Huge-page L2 eviction set works; **~64 congruent lines** for reliable eviction |

Programs: `src/xcore_share.c`, `src/inclusivity_test.c`, `src/l2_evset.c`, `src/prefetch_probe.c`, and the headline `src/xcore_aes.c` (cross-core AES recovery). Details in `notes/LAB_NOTEBOOK.md`.

### Notable methodological finding
At `-O2`, a victim whose output is unused is **optimized away**, giving a flat ~7 %
signal and wrong recovery. Fix: consume the ciphertext into a `volatile` sink so the
table accesses survive optimization. (This cost real debugging time and is worth a
paragraph in the final report.)

---

## 6. Roadmap

**Stage 1 (two processes, same core, shared L1) — complete:**
- [x] Phase 0 — setup & microarchitecture recon
- [x] Phase 1 — timing primitive, cache readout, two-process covert channel
- [x] Phase 2 — AES victim + round-1 key recovery + fast eviction set (single process)
- [x] Phase 2b — all 16 key bytes (16/16, single process); two-process shared-table attack (16/16, 58 s)

**Stage 2 (two processes, different cores, shared L2) — in progress:**
- [x] Latency recalibration — clean L1/L2/DRAM ladder (6 / 33 / 151 cyc) + isolated the TLB page-walk
- [x] Hardware characterization — L2 **shared** + **inclusive of L1D** (6→169), coherence ~35 cyc, **no data prefetcher**, L2 16-way/4-bank, working huge-page **L2 eviction set** (~64 lines)
- [x] Cross-core covert channel over the shared L2 — 99.3 % bit / 94.4 % byte, ~460 bit/s (`src/xcore_covert.c`); L2-eviction-set version ~24,000 bit/s (`src/xcore_covert_fast.c`)
- [x] Cross-core AES round-1 key recovery — **16/16 nibbles across cores** in 49.6 s (`src/xcore_aes.c`): victim core 1, attacker core 0, shared-huge-page tables, L2-eviction-set Evict+Reload

**Stage 3 (different cores + containers) — in progress:**
- [x] **Shared-nothing covert channel** — no fork, **no shared memory**, **clock-synchronized** (no handshake): two independent programs on two cores communicate via **Prime+Probe** over the shared inclusive L2. **99.4 % bit / 98.2 % byte** (`src/xcore_pp_clk_*.c`, engine `src/pp_common.h`, diagnostic `src/pp_diag_*.c`). Cross-core Prime+Probe measured at 97.9 %/0 %. Finding: 8 parallel sets interfere via the L2 4-bank structure → serial on one proven set; bank-aware set = path back to high bandwidth. Full writeup: `docs/code/10_xcore_pp_clk.md`.
- [ ] Prime+Probe **AES key recovery** with no shared tables (reuse the covert-channel primitive)
- [ ] Cross-container attack (Docker): prove isolation violation + measure capacity
- [ ] Beyond — new attacks, software + hardware countermeasures (180–200 h extensions)

> Note: `phaseN_*.c` filenames and the "Phase 0–2b" labels above are the original
> Stage 1 work units; the Stage 2 steps are named descriptively to avoid reusing
> those numbers.

---

## 7. How the covert channel works (plain-language)

A **covert channel** lets two programs communicate through a mechanism never meant
to carry information — here, cache timing — bypassing the isolation the OS thinks it
has. It is the Stage 1 milestone.

**The one idea.** You can tell whether memory was recently used just by timing your
own read of it: used → it's in the fast cache → fast read; unused → slow read. Like a
chair that's warm if someone just sat in it. `warm` = cached = fast (5 cyc), `cold` =
uncached = slow (~187 cyc). Timing your read reveals whether *someone else* touched a
location — one bit — without seeing their data.

**One bit.** Pick one cache line ("mailbox"). Sender sends `1` by reading it (warming
it), `0` by doing nothing. Receiver times it: fast → `1`, slow → `0`. Before each bit
the receiver resets the line to cold with `thrash()` (a 4 MB read — our stand-in for
the missing flush instruction).

**One byte.** Use 8 cache lines as 8 bit-slots (spaced into different cache sets). The
sender warms the lines for the `1`-bits; the receiver times all 8 and reads the
pattern. E.g. `'A'` = `0100 0001` → warm slots 0 and 6, cold the rest.

**Two processes + `seq`.** The real channel uses two separate processes (`fork`:
child = sender, parent = receiver), both pinned to the same core (shared L1), sharing
one `mmap` page. One core runs one process at a time, so they must take turns in the
order: receiver resets slots → sender warms slots → receiver times slots. They
coordinate with **`seq`**, a single `volatile` 64-bit counter in the shared page used
as a traffic light: receiver writes an odd value ("go"), sender writes the next even
value ("done"), each spins (`sched_yield`) until it sees its expected value. `seq`
carries only turn numbers (`0→1→2→3…`), **never the message** — the data rides entirely
on which cache lines are warm. That separation is the point: in the real attack the
victim (AES) never cooperates with signals, yet still warms cache lines as a side
effect.

**Covert vs side channel.** In a *covert* channel both sides cooperate (our sender +
receiver). In a *side* channel the victim is innocent and leaks by accident while the
attacker only observes (the AES attack). We build the covert channel first at each
stage: if a bit can't cross even when both sides cooperate, no attack can extract one
from an uncooperative victim.

## 8. Conclusion (so far)

The classic cache side-channel attacks **do** transfer to RISC-V. On the BeagleV Fire's
in-order U54 cores we measured a clean latency ladder (L1 = 5, L2 = 28, DRAM ≈ 187
cycles), built a cross-process covert channel (98.98 %), and recovered a table-based
AES-128 key through the cache — **16/16 round-1 nibbles in a single process**, and
**16/16 across a real process boundary** (58 s) with the key confined to the victim. Three
RISC-V-specific findings stand out: (1) no flush instruction (`zicbom` absent) rules
out textbook Flush+Reload, forcing eviction-based methods; (2) the in-order pipeline
makes timing *more* stable for the attacker while removing Spectre/Meltdown from scope;
(3) the blocking cache makes naïve full eviction expensive (~21 ms/sample), which is
the concrete motivation for the L2 eviction sets built next. **Stage 1 is complete** —
the leak is demonstrated end to end on real hardware. Building physical-address L2
eviction sets will clean Stage 1 to a fast 16/16 and unlock Stages 2 and 3.

## 9. References
- D. J. Bernstein, *Cache-timing attacks on AES* (2005).
- D. Osvik, A. Shamir, E. Tromer, *Cache Attacks and Countermeasures: the Case of AES* (CT-RSA 2006).
- Y. Yarom, K. Falkner, *FLUSH+RELOAD* (USENIX Security 2014).
- Y. Yarom, *Mastik: A Micro-Architectural Side-Channel Toolkit*.
- FIPS-197, *Advanced Encryption Standard (AES)* (NIST, 2001).
- BeagleV Fire / Microchip PolarFire SoC and SiFive U54 documentation.
