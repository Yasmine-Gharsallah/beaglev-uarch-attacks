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

### 2026-12-08 — Phase 1 recalibration (clean latency ladder + TLB finding)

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

### 2026-?? — Phase 0 start
- [ ] Booted board, logged in via SSH (`ssh beagle@192.168.7.2`).
- [ ] Ran recon script, pasted output below.
- [ ] Ran rdcycle test, result: ?

(paste outputs here)
