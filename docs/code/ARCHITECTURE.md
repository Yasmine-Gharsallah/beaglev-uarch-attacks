# Architecture — how the code fits together

This is the map. Read it first, then the per-file docs. The whole project is a small
set of **shared primitives** (a timer and some cache-eviction helpers), reused by a
series of programs that each add one new idea, building up to the AES key-recovery
attack.

---

## 1. The layers (what depends on what)

```
                         ┌────────────────────────────────────────────┐
LAYER 0  PRIMITIVES      │ rdcycle · time_access · make_evset ·        │
(shared by everything)   │ evict_l1 · thrash · pin · g_sink            │
                         └───────────────┬────────────────────────────┘
                                         │ used by
        ┌────────────────────────────────┼─────────────────────────────┐
        ▼                                 ▼                             ▼
LAYER 1  MEASURE               LAYER 2  CHANNEL              LAYER 3  VICTIM
 latency_levels.c               phase1_channel.c             aes_ttable.c
 phase1_hitmiss.c                      │  (1 process)        (aes_init, aes_set_key,
                                       ▼                      aes_encrypt, Te0..Te3)
                               phase1_covert.c                        │
                                  (2 processes)                       │
                                                                      ▼
                                                   LAYER 4  ATTACK (primitives + victim)
                                                    phase2_leak.c   (slow, 1 nibble)
                                                    phase2_fast.c   (eviction set)
                                                    phase2_all16.c  (all 16 bytes)
                                                    phase2_2proc.c  (two processes)
```

**Reading it:** Layer 0 is the toolkit. Layers 1–3 each exercise one capability
(measure the cache / build a channel / have a vulnerable victim). Layer 4 combines
the toolkit and the victim into the real attack. Each program in a layer is a small
step beyond the previous one.

---

## 2. The dependency / evolution graph (Mermaid)

On GitHub this renders as a diagram; elsewhere read it as "A --> B means B uses or
extends A".

```mermaid
graph TD
    subgraph L0[Layer 0: shared primitives]
        RC[rdcycle]
        TA[time_access]
        ME[make_evset]
        EL[evict_l1]
        TH[thrash]
        GS[g_sink]
    end

    RC --> TA
    GS --> TA
    ME --> EL
    GS --> EL
    GS --> TH

    TA --> LL[latency_levels.c]
    EL --> LL
    TH --> LL

    TA --> HM[phase1_hitmiss.c]
    TH --> HM

    TA --> CH[phase1_channel.c]
    TH --> CH
    CH --> CV[phase1_covert.c]

    AES[aes_ttable.c<br/>aes_init · aes_set_key · aes_encrypt]

    TA --> LEAK[phase2_leak.c]
    TH --> LEAK
    AES --> LEAK

    LEAK --> FAST[phase2_fast.c]
    EL --> FAST

    FAST --> ALL[phase2_all16.c]
    ALL --> TP[phase2_2proc.c]
    CV -.same handshake idea.-> TP
    AES --> ALL
    AES --> TP
```

---

## 3. The shared toolkit (functions used across files)

| Function | What it does | Defined using | Used by |
|----------|--------------|---------------|---------|
| `rdcycle()` | read the CPU cycle counter (the stopwatch) | inline asm | `time_access` |
| `time_access(p)` | return the cycles one read of `*p` takes (hit≈5, miss≈187) | `rdcycle`, `g_sink` | every program |
| `make_evset(target)` | fill `evset[]` with addresses that share `target`'s L1 set | address bits `& 0xFC0` | fast attacks, latency_levels |
| `evict_l1()` | read `evset[]` to push the target out of **L1** | `make_evset`, `g_sink` | fast attacks, latency_levels |
| `thrash()` | read a >L2 buffer to push the target out of **L1+L2** | `g_sink` | hitmiss, channel, covert, leak, latency_levels |
| `pin(core)` | tie this process to one CPU core | `sched_setaffinity` | covert, 2proc |
| `aes_encrypt(in,out)` | one AES-128 block encryption (the victim's work) | `Te0..Te3`, `RK`, `sbox` | all phase2 attacks |

**Key idea:** `time_access` answers *"is this line hot or cold?"*. `evict_l1`/`thrash`
answer *"make this line cold."* Those three are 90% of the project.

---

## 4. The key variables (and their scope)

| Variable | Type | Meaning | Where it lives |
|----------|------|---------|----------------|
| `g_sink` | `volatile uint8_t` (global) | a "black hole" we write reads into, so the compiler can't delete them | every file |
| `evbuf` | `uint8_t*` | our private buffer that holds the eviction-set addresses | fast attacks |
| `evset[]` | array of pointers | the ~24 congruent addresses for the target's L1 set | fast attacks |
| `big` / `evict_buf` | `uint8_t*` | the >L2 buffer read by `thrash` | hitmiss, leak, latency |
| `Te0..Te3` | `uint32_t[256]` | AES lookup tables — **the thing the attacker watches** | aes_ttable + attacks |
| `RK[44]` | `uint32_t` | the expanded AES round keys (secret) | victim only |
| `sbox[256]` | `uint8_t` const | AES substitution table (public constant) | aes_ttable + attacks |
| `slot[]` | pointers | the 8 cache lines used as 8 bits | channel, covert |
| `seq` | `volatile uint64_t` | turn-taking counter between the two covert-channel processes | covert |
| `ctrl` (req/ack/pt/truth) | shared struct | handshake + chosen plaintext + (for scoring) the key | 2proc |
| `THRESHOLD` / `thresh` | int | cycle cut-off: below = hit, above = miss | everywhere |

---

## 5. The data flow of ONE attack measurement

This single loop body is the heart of every phase2 attack. Trace the arrows:

```
  choose plaintext  ──►  ctrl->pt / pt[]        (attacker picks the input)
         │
         ▼
  evict the watched line  ──►  evict_l1()  or  thrash()      (make it cold)
         │
         ▼
  victim encrypts  ──►  aes_encrypt(pt, ct)                  (touches Te tables)
         │                        │
         │                        └─ if it reads the watched line, that line is now HOT
         ▼
  time the watched line  ──►  time_access(mon)               (hot? cold?)
         │
         ▼
  hot  ⇒ count a "hit" for this plaintext nibble
```

Repeat thousands of times; the plaintext nibble whose watched line is **always hot**
is the key nibble. This is **Evict + Reload**.

---

## 6. The evolution story (why each program exists)

1. **`latency_levels.c`** — prove we can measure L1 vs L2 vs DRAM latency.
2. **`phase1_hitmiss.c`** — prove we can tell a cached line from an uncached one.
3. **`phase1_channel.c`** — turn "one line hot/cold" into reading a whole byte.
4. **`phase1_covert.c`** — do that across two separate processes (add `fork` + `seq`).
5. **`aes_ttable.c`** — a real, verified AES-128 victim to attack.
6. **`phase2_leak.c`** — first key-nibble recovery (slow, full eviction).
7. **`phase2_fast.c`** — same, but with the surgical L1 eviction set (~300× faster).
8. **`phase2_all16.c`** — scale to all 16 key bytes (16/16).
9. **`phase2_2proc.c`** — split victim and attacker into two processes (the real threat model, 16/16).

Each per-file doc in this folder explains one of these in depth and points back to
the primitives here.

---

## 7. Where to start reading

- Never seen the code? → `01_core_primitives.md` (the toolkit), then `03_phase1_hitmiss.md`.
- Want the attack? → make sure `01_core_primitives.md` and `06_aes_ttable.md` are solid,
  then `07_phase2_attack.md`.
- Preparing to explain to someone? → this file + `01_core_primitives.md` are enough to
  sound fluent; the rest adds detail.
