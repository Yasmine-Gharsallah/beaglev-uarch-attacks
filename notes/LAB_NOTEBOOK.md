# Lab Notebook

Running log of everything done, measured, and decided. Date each entry.
Paste the exact command and its output — future-you and your professor will thank you.

---

## Machine characterization (fill in during Phase 0)

| Property | Value | Source command |
|----------|-------|----------------|
| Cores (count, type) | **4 usable, ids 0-3**, SiFive U54 (in-order) | `lscpu`, `/proc/cpuinfo` |
| ISA string | **rv64imafdc** (no zicbom, no crypto ext) | `cat /proc/cpuinfo` (`isa:` line) |
| L1D size / line / ways / sets | **32K / 64B / 8-way / 64 sets**, private per core | `/sys/.../cache/index1/*` |
| L1I size / line / ways / sets | **32K / 64B / 8-way / 64 sets**, private per core | `/sys/.../cache/index0/*` |
| L2 size / line / ways / sets / shared | **2048K / 64B / 32-way / 1024 sets / shared by cpus 0-3** | `/sys/.../cache/index2/*` |
| `rdcycle` from user space works? | **YES** (1-cycle resolution, not trap-emulated; ~6.8 cyc/iter) | `rdcycle_test` |
| gcc / taskset / docker / perf present? | gcc/cc/make/taskset/docker/python3 **present**; perf missing (not needed) | `command -v ...` |
| Huge pages available? | ? | `/proc/meminfo` (HugePages_*) |
| Kernel version | ? | `uname -a` |

Key consequences:
- **No flush instruction** (no zicbom) -> use Prime+Probe / Evict+Reload, NOT Flush+Reload.
- **No hardware AES** -> AES uses vulnerable software T-tables. Good.
- **In-order U54** -> cache attacks only; no Spectre/Meltdown.

Derived quantities:
- Cache line = 64 B -> address bits [5:0] = line offset.
- L1D: 64 sets -> set chosen by address bits [11:6]. Need **8** congruent lines to fill/evict a set.
- L2: 1024 sets -> set chosen by address bits [15:6]. Need **32** congruent lines to fill/evict a set.
- Stage 1 (same core) exploits private **L1D**. Stage 2/3 (cross core) exploits shared **L2**.
- Timer resolution: 1 cycle (rdcycle).
- **L1/L2 HIT latency = 5 cycles (constant).** DRAM MISS latency ~187 cycles median
  (tail to ~350 on TLB miss). ~37x gap -> excellent signal.
- **HIT/MISS threshold: ~100 cycles** (slower = miss). Margin is huge (50-140 all work).
- Eviction method (no clflush): read a 4 MB buffer (> 2 MB L2) to thrash all caches.
  Confirmed to evict a target line reliably (~98% of samples).

Phase 1 status: timing primitive (time_access) + eviction (thrash) WORK. See
src/phase1_hitmiss.c.

Phase 1 readout (src/phase1_channel.c, single process, 8 lines = 8 bit-slots):
- bit accuracy 99.65%, byte accuracy 97.28% over 5000 bytes.
- Errors ~0.35%/slot, almost all 0-read-as-1 from imperfect eviction / prefetch.
- This is the same "which line is hot" readout the AES attack uses.

Stage 1 COVERT CHANNEL proven (src/phase1_covert.c): two processes (fork),
same core 1, shared mmap, Evict+Reload.
- byte accuracy 92.15%, bit accuracy 98.98% over 2000 bytes.
- throughput 228 bits/s (bottleneck = 4 MB thrash + scheduler ping-pong per byte;
  replace thrash with an 8-line eviction set later for ~1000x speedup).
- Data travels purely as cache presence; shared `seq` is sync only. Stage 3 will
  remove shared memory entirely (pure contention).

Next: Phase 2 = the real attack. First need a verified vulnerable AES (T-tables).

Phase 2 AES victim (src/aes_ttable.c): verified vs FIPS-197 vector -> SELF-TEST
PASSED. Te0 is 1024 B = 16 cache lines. Attacker shares these Te tables.

Phase 2 round-1 attack (src/phase2_leak.c): Evict+Reload on one Te0 line, sweep
plaintext-byte-0 top nibble; matching nibble -> guaranteed hit (spike above ~0.9
baseline) -> recover k0>>4.
- GOTCHA (report-worthy): at -O2 a victim whose ciphertext is unused is optimized
  AWAY -> flat ~7% signal, wrong recovery. Fix: consume ct into a volatile sink.
- Speed: 3 MB thrash per sample dominates (~1-3 min for 40k encryptions). To fix
  with a per-line L1 eviction set (~8 congruent addresses, stride 4096) later.
- RESULT: recovered k0>>4 correctly. Spike at matching nibble = 1.000 vs ~0.90
  baseline, clean. FIRST AES KEY BITS RECOVERED BY SIDE CHANNEL ON RISC-V. [milestone]

Phase 2 FAST (src/phase2_fast.c): L1 eviction set (16 congruent lines, stride
4096, bits[11:6] = target set) replaces the 3 MB thrash. L1-residency detection
with threshold between L1 and L2 latency.
- RESULT: recovered k0>>4 correctly in 0.378 s for 64000 encryptions
  (169k enc/s) vs ~2 min before. ~300x speedup.
- Spike 0.966 vs 0.87 baseline (lower than full-eviction's 1.000 because a later
  round can evict the line from the small 32 KB L1 before we measure). Tradeoff:
  L1-residency = fast but slightly noisier than DRAM-eviction detection.
- TODO: capture L2 latency from the calibration line for the report.

Measured full latency ladder: **L1 = 5, L2 = 28, DRAM = 187 cycles.**

Phase 2 ALL-16 (src/phase2_all16.c): key byte j -> table Te[j%4], vary plaintext
byte j, watch line 0. RESULT: **16/16 top nibbles correct** in 4.81 s
(128-bit key reduced to 64-bit). Single-process round-1 attack COMPLETE.

Phase 2 TWO-PROCESS (src/phase2_2proc.c): child=victim (secret key), parent=attacker,
same core, Te tables in shared mmap. Cross-process Evict+Reload, full eviction
(thrash) + threshold between L2 and DRAM.
- RESULT: **13/16 nibbles correct ACROSS PROCESSES** (52 key bits). Bytes 3,5,14
  wrong = cross-process noise (context-switch cache pollution) + only 250 samples.
- Runtime 1342 s (~22 min): ~21 ms/sample, dominated by the 2.5 MB thrash per
  encryption. Calibration here: L2=28, DRAM=327 (memory pressure).

CROSS-PROCESS CLEANUP: the slow thrash version plateaued at 13/16 even at 400
samples (too few affordable samples, not a variance issue). Switched to the FAST
L1 eviction set (EV_N=24) + L1-residency detection (threshold between L1 & L2) +
8000 samples + watching a MIDDLE table line (line 8, dodges context-switch-hot
set 0). RESULT: **16/16 nibbles ACROSS PROCESSES in 58.3 s** (vs 22 min for 13/16).
Lesson: cheap eviction -> many samples -> beats noise; robust-but-slow loses.

STAGE 1 COMPLETE: covert channel (98.98%) + first-round AES recovery, both
single-process (16/16) AND cross-process (16/16, true threat model).

Next (Stage 2): L2 eviction set via huge pages / pagemap -> cross-CORE attack.

---

## Log

### 2026-12-09 — Stage 2 MILESTONE: cross-core covert channel (`src/xcore_covert.c`)

First message sent between two DIFFERENT physical cores through the shared L2 only.
Sender core 1, receiver core 0, 8 shared lines = 8 bits. Per byte: receiver thrashes
(evicts shared L2 → all slots cold), signals sender, sender warms the 1-bit lines
into the shared L2, receiver re-warms the slots' page TLB (sibling-line read) then
times the 8 lines (shared-L2 hit = 1, DRAM = 0). req/ack sequences turns only; the
message rides on cache state. Threshold auto-calibrated from known 0xFF/0x00 rounds.

Calibration: **warm(shared L2)=38, cold(DRAM)=150 → threshold ~94** (clean 112-cyc gap).
Results (3 runs, 1000 bytes): **bit 99.29 / 99.29 / 98.99 %**, **byte 94.4 / 94.4 / 92.2 %**,
throughput **~460 bit/s**.

- vs Stage 1 same-core covert (98.98 % bit / 92.15 % byte, 228 bit/s): comparable
  accuracy, **~2× throughput** — two cores run in PARALLEL instead of ping-ponging
  on one core.
- Independent-bit-error check: 0.9929^8 ≈ 94.4 % = measured byte accuracy (consistent
  with independence; does not prove it).
- Coherence nuance: warm=38 ≈ local L2 (33), NOT the 68 from `xcore_share`. The sender
  only READS the slot → line left in **shared** state → receiver's read served by L2
  with ~minimal coherence cost. So the "~35 cyc coherence" is **state-dependent**:
  tiny for a read-shared line, larger for a line held dirty/exclusive elsewhere.
- Residual ~0.7 % bit errors: thrash eviction ~97 % reliable + scheduling/coherence jitter.
- Per-byte ~17 ms is dominated by the 4 MB thrash.

OPTIMIZED (`src/xcore_covert_fast.c`): replaced the 4 MB thrash with 8 per-slot L2
eviction sets (EV_N=64 congruent huge-page lines each; shared region + eviction pool
in huge pages → slots under one TLB entry, no page-walk). **Throughput 460 → ~24,000
bit/s (~52×)**; 1000 bytes 17.4 s → 0.33 s. Accuracy slightly lower & more variable:
bit 98.2–99.1 %, byte 86.5–92.6 % (vs thrash 99.3/94.4) — occasional eviction-set
misses (64 lines ≈ but not exactly 100 % eviction). Speed/reliability trade-off; a
bank-aware set or larger EV_N would recover accuracy. Note cold=149 here is clean DRAM
(huge page = one TLB entry), not the DRAM+walk seen with thrash.

### 2026-12-09 — Stage 2 prep: hardware characterization (cross-core)

Characterized the machine we're about to attack across cores. Four small programs
(`src/xcore_share.c`, `src/inclusivity_test.c`, `src/l2_evset.c`,
`src/prefetch_probe.c`), all pinned, idle board.

**Topology (sysfs, `/sys/.../cpu0/cache/index*`).** L1-I and L1-D: 32K, 8-way,
64 sets, `shared_cpu_list = 0` → **private per core**. L2: 2048K, "32-way",
1024 sets, `shared_cpu_list = 0-3` → **shared by all 4 cores**. Kernel 6.1.33.

**Cross-core sharing (`xcore_share.c`).** Observer core 0, toucher core 1, shared
mmap line. Medians: OWN=6, **XCORE=68**, COLD=493. Core 0 never touched the line
yet reads it in 68 cyc after core 1 touched it → **L2 is the shared channel**,
confirmed. Cross-core L2 hit ≈ 68 = local L2 (33) + **~35 cyc coherence** (line
still live in core 1's L1 → directory/snoop before L2 serves it). First measured
coherence cost. Cross-core "present vs DRAM" threshold ≈ 200–250.

**L2 inclusivity (`inclusivity_test.c`).** Holder core 0 keeps a line in L1D;
evictor core 1 thrashes the shared L2 (can't touch core 0's private L1 directly).
CONTROL=6, **TEST=169**. Core 1's L2 eviction knocked core 0's L1 copy out →
**L2 is INCLUSIVE of L1D** (matches SiFive docs: inclusive of L1D, not of L1I).
Consequence: cross-core Evict+Reload is viable — an attacker on another core
reaches the victim's private L1 via back-invalidation from the shared inclusive L2.
(Note: can't test this same-core — L1 index [11:6] ⊂ L2 index [15:6], so any
L2-congruent set is also L1-congruent; the test must be cross-core.)

**L2 eviction set + associativity (`l2_evset.c`).** Needs huge pages. GOTCHA:
`nr_hugepages` does NOT persist and got reclaimed to 0 between runs; re-reserve
with `sudo sh -c 'sync; echo 3 > /proc/sys/vm/drop_caches; echo 1 >
/proc/sys/vm/compact_memory; echo 24 > /proc/sys/vm/nr_hugepages'` right before
running. THP is unavailable (`no THP`); `/proc/self/pagemap` is readable but PFN
is zeroed for non-root — so huge pages are the route (2 MB page → bits [20:0]
known → full L2 set index [15:6] known from the virtual address). Candidates
stride 64 KB (fix bits [15:0]). Eviction-vs-N sweep: 0% for N<16, onset exactly
at **N=16 (42%)**, 97% at 32, **~100% at N≥64**. → **effective associativity 16**
(4 banks × 512 sets × 16 ways, per SiFive docs; sysfs "32-way/1024-set" is the
aggregate). Need ~48–64 congruent lines in practice (non-ideal replacement +
the 4-bank interleave dilutes a plain 64 KB stride; ~1/4 land in the target's
bank). Optimization for later: bank-aware set → ~16–24 lines.

**Prefetcher (`prefetch_probe.c`).** Train a stride pattern, then time a line we
never accessed; warm ⇒ prefetched. All within one 4 KB page (no TLB confound),
rolling 32 MB buffer for cold trials. Result: **~0% everywhere** — distance
d=1..24, train length T=1..8, strides 64/128/256 all cold. → **no detectable
hardware data prefetcher**; the channel is prefetch-quiet (warm genuinely means
"touched"). Corrects an earlier assumption: the 512-byte slot spacing in the
phase1 channel helps by avoiding same-set eviction, NOT by dodging a next-line
prefetcher (there isn't one).

**Stage 2 characterization: COMPLETE.** All five items (private/shared, inclusivity,
coherence, prefetcher, MMU/eviction set) measured. Stage 2 is unblocked: shared
inclusive L2 + a working (if blunt) L2 eviction set. Next: cross-core covert
channel, then cross-core AES recovery.

### 2026-12-08 — Stage 2 prep: latency recalibration (clean ladder + TLB finding)

Re-ran the L1/L2/DRAM latency calibration on an **idle** board (`free -m`: 1177 MB
free / 1393 available, `uptime` load 0.08) with a cleaned-up instrument
(`src/latency_levels_clean.c`): 5000 samples/level, 2000-sample warm-up, and the
`report()` now prints min / p5 / median / p95 / max / mean per level.

Command:
```
gcc -O2 latency_levels_clean.c -o latency_levels_clean && taskset -c 1 ./latency_levels_clean
```

Results (median):
- **L1   = 6 cycles** — all 5000 samples == 6, perfectly deterministic (in-order U54).
- **L2   = 33 cycles** — p5=27, p95=33; tight, with a small 27-cyc shoulder.
- **DRAM = 151 cycles (PURE, TLB warm)** vs **317 cycles (WITH page-table walk).**

**KEY FINDING (TLB / MMU).** The earlier "DRAM" number was inflated by a TLB miss.
`thrash()` reads ~1024 pages and flushes the dTLB, so the timed probe paid
*DRAM + a page-table walk*. Re-warming the target page's TLB entry via a sibling
line on the SAME page (offset +2048, far enough that the prefetcher doesn't pull
the target line back) isolates pure DRAM. Measured **page-walk cost = 317 − 151
≈ 166 cycles**. This reattributes the earlier "DRAM=327, memory pressure" note from
the `phase2_2proc` calibration — that board was almost certainly just paying the
TLB walk too, not under memory pressure (today's board is provably idle yet shows
the same ~317).

**PROBABILISTIC EVICTION, quantified.** 128/5000 ≈ **2.6 %** of pure-DRAM samples
came back at ~29 cyc (an L2 hit) → `thrash()` failed to evict the target from L2
in those cases. Confirms software eviction is not guaranteed (~97 % here).

**MEDIAN vs MEAN, in the data.** pure-DRAM had one 38,853-cyc outlier (a context
switch); it dragged the MEAN to 165 but left the MEDIAN at 151. Justifies
median-based calibration.

**THRESHOLDS (recalibrated).** Essentially zero overlap between levels:
- **L1 | L2 : ~19 cycles** (same-core L1-residency detection).
- **L2 | DRAM: ~90 cycles** — the cut the cross-core / Stage-2 attack needs, since
  two cores share only L2. L2 p95=33, DRAM p5≈149 → a huge clean gap.

Note: these refine the earlier ladder (L1=5, L2=28, DRAM≈187). The differences are
run-to-run board state + the cleaner TLB-controlled instrument, **not** a code
change (diffed `latency_levels.c` vs the re-typed version: functionally identical).
Report DRAM honestly as "~151 pure, ~317 with a TLB walk".

### 2026-12-09 — Stage 2 HEADLINE: cross-core AES round-1 key recovery (16/16)

The real threat model, working end to end. VICTIM pinned to **core 1** holds a
secret AES-128 key and encrypts attacker-chosen plaintexts via table-based AES;
ATTACKER on **core 0** never reads the victim's memory. The cross-core analogue
of Stage 1's `phase2_2proc.c`, with the two Stage-2 pieces swapped in: the Te
tables live in a **shared huge page** (so the attacker knows their L2 sets), and
eviction is the **surgical L2 eviction set** (64 congruent lines, 64 KB stride,
2 huge pages) instead of the L1 set. Program: `src/xcore_aes.c`.

Reserve 3 huge pages first (don't persist), then:
```
gcc -O2 xcore_aes.c -o xcore_aes && ./xcore_aes
```

**RESULT (first run): 16/16 top nibbles across the core boundary = 64 of 128
key bits, in 49.6 s.** `recovered = actual = A4D96B3A704C3186`.

Calibration: **L2-hit = 28, DRAM = 173 -> threshold = 100 cyc** (clean ~145-cyc
gap). This is the whole attack: the shared L2 is **inclusive**, so the victim's
core-1 access makes the line visible from core 0 at 28 instead of 173.

**KEY SCIENTIFIC POINT — the signal is a round-1 spike above a later-round floor.**
Matching nibble hot-rate = **100 %**; runner-up nibbles sit at **~90 %**, NOT ~0 %.
That ~90 % floor is rounds 2-10 touching the watched line anyway after our
eviction; the matching nibble is the only one pushed to 100 % because **round 1
touches it deterministically**. So the **+9-10 % margin IS the isolated round-1
leak** standing above the later-round noise. Confirms the dilution reasoning:
the discriminator is a statistical hot-rate spike, which is why it needs many
samples (SAMPLES=4000/nibble here).

**Minor:** Te3 bytes (3,7,11,15) read 97 % at the matching nibble vs 100 % for
Te0-Te2 — occasional eviction/reload miss even on the match (64-line set is
~98-100 % effective, consistent). Margins still ~+9 %, so every byte is
unambiguous; not worth chasing. Output captured in
`results/xcore_aes_2026-12-09.txt`.

**Stage 2 is now COMPLETE** (recalibration + characterization + cross-core covert
channel + cross-core AES recovery). Next: Stage 3 — Prime+Probe with NO shared
memory (the honest fit for containers, since cross-container shares no pages).

### 2026-12-15 — Stage 3: shared-nothing cross-core covert channel (99.4 %)

Rebuilt the cross-core covert channel to remove the three "crutches" the professor
flagged, **all at once**: (1) no `fork` — two fully independent programs; (2) **no
shared memory**; (3) sync **not** via shared memory — a shared-clock rendezvous, no
handshake. Files: engine `src/pp_common.h`, `src/xcore_pp_clk_{sender,receiver}.c`,
diagnostic `src/pp_diag_{sender,receiver}.c`, abandoned handshake attempts
`src/xcore_pp_{sender,receiver}.c`. Full writeup: `docs/code/10_xcore_pp_clk.md`.

**No shared memory → Evict+Reload is impossible → switched to Prime+Probe.** E+R
needs both sides to touch the same physical line (= shared memory). P+P shares only a
cache *set*: each process `mmap`s its **own private** huge pages and both use the same
offsets, so same-offset lines in different huge pages map to the **same physical L2
set** (set index = phys[15:6], and a 2 MB huge page pins virtual[20:0]==phys[20:0]).
Sender evicts its lines in set S → pushes out the receiver's primed lines in set S
(cross-core, via the inclusive L2) → receiver's probe is slow = bit 1.

**Clock sync.** `CLOCK_MONOTONIC` is system-wide, so both read one timeline (no drift).
Both compute the same rendezvous (next 5 s boundary) and then run fixed 100 µs frames;
frame `i` is at `start + i*FRAME_NS` for both, so they stay aligned with zero messages.

**THE DEBUGGING ARC (8 attempts — the result is the journey):**
1. Cache-based REQ/ACK handshake → 50 %. Bug: calibrated the threshold on a set the
   partner was already hammering → garbage threshold (3315 vs 3375).
2. Calibrate on a neutral set (clean 455 vs 3033) → still 50 %. Handshake *slipped*:
   nothing forced one sender step per receiver step.
3. 4-phase interlocked handshake → still 50 %. Root cause: **probing re-primes the
   set**, so a waiter reads "signal cleared" for an instant while it's still asserted.
   Lock-free mutual cache sync is genuinely nasty.
4. **DIAGNOSTIC** (`pp_diag_*`): sender hammers one set continuously, receiver watches.
   Alone → **0 %** evicted; with sender → **97.9 %** evicted, **0 %** false alarm.
   Proves cross-core P+P works perfectly → every failure above was *purely* the sync.
5. Abandon cache handshake → **clock sync** → **95.4 %**. Big jump.
6. "Improved" sampling (prime mid-frame) → **78 %** (worse!). Lesson: the receiver must
   **prime in the quiet, before the sender hammers** — priming during the hammer
   disturbs 0-bit sets → false 1s.
7. 3× majority vote → **94 %** (barely helped). Because errors were **systematic**, not
   random — same bytes failed the same way. The 8 parallel sets **interfere** (they
   share one L2 bank, per the Stage-2 4-bank finding); voting can't fix systematic errors.
8. **Serial, single set + 3× vote → 99.4 % bit / 98.2 % byte.** Only one set active →
   no inter-set interference → errors become random → voting works. **WORKING.**

**Self-calibration** is local (no comms): prime→probe = fast (~470), prime→self-evict→
probe = slow (~2900), threshold = midpoint (~1680), measured on the neutral set.

**Trade-off (honest):** 3.3 kbit/s — the cost of serial transmission + 3× voting. The
bandwidth lever is a **bank-aware set** (offsets in *different* L2 banks) so several
bits go in parallel without interference. That's the next optimization.

**Takeaways for the report:** (a) a cache side channel needs **no shared memory** —
P+P shares only a set, agreed via equal huge-page offsets; (b) sync can ride a **shared
clock** instead of shared memory; (c) parallel sets collide through the **4-bank L2**
as systematic errors redundancy can't fix; (d) when stuck, **build the one-variable
diagnostic** — 3 sync rewrites failed before a 10-line test localized the real problem.

Next: port this P+P primitive to **AES key recovery** (no shared tables), then containers.

### 2026-?? — Phase 0 start
- [ ] Booted board, logged in via SSH (`ssh beagle@192.168.7.2`).
- [ ] Ran recon script, pasted output below.
- [ ] Ran rdcycle test, result: ?

(paste outputs here)
