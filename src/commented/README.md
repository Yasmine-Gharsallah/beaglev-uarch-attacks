# `src/commented/` — heavily-commented source

Line-by-line commented copies of the programs, meant to be read. They are
functionally identical to the originals in `src/` (same code, just with detailed
comments). Pair each with its explainer in [`docs/code/`](../../docs/code/).

| File | Explainer | What it is |
|------|-----------|------------|
| `phase1_hitmiss.c` | [03](../../docs/code/03_phase1_hitmiss.md) | prove hit vs miss by timing |
| `latency_levels.c` | [02](../../docs/code/02_latency_levels.md) | measure L1 / L2 / DRAM latency |
| `phase1_channel.c` | [04](../../docs/code/04_phase1_channel.md) | read a byte out of the cache |
| `phase1_covert.c` | [05](../../docs/code/05_phase1_covert.md) | two-process covert channel |
| `aes_ttable.c` | [06](../../docs/code/06_aes_ttable.md) | the AES victim (fully commented) |
| `phase2_all16.c` | [07](../../docs/code/07_phase2_attack.md) | recover all 16 key nibbles (1 process) |
| `phase2_2proc.c` | [08](../../docs/code/08_phase2_2proc.md) | recover the key across two processes |

## Note on `phase2_leak.c` and `phase2_fast.c`

These two are **earlier steps of the same attack** and are not duplicated here with
full comments, because `phase2_all16.c` is the finished single-process version and
contains all their logic:

- `phase2_leak.c` = the first working attack, using the slow `thrash` eviction and a
  threshold between **L2 and DRAM**. One key byte only.
- `phase2_fast.c` = the same, upgraded to the **L1 eviction set** + latency calibration
  (threshold between **L1 and L2**). One key byte.
- `phase2_all16.c` = `phase2_fast` looped over all 16 key bytes (the version commented here).

The differences between them are explained in
[07_phase2_attack.md](../../docs/code/07_phase2_attack.md).

## The shared AES block

The attack files embed a copy of the AES victim. To avoid repeating the same comments,
that block is marked `===== AES-128 victim — fully commented in aes_ttable.c =====` and
only the **attack-specific** code around it is commented in detail. Read
`aes_ttable.c` once for the AES internals.
