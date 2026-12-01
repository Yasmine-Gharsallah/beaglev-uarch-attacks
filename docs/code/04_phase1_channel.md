# 04 — `phase1_channel.c` (read a whole byte out of the cache)

**Goal:** scale "one line = one bit" up to "eight lines = one byte." This is the
**readout mechanism** the AES attack later reuses ("which table line is hot?"). Still a
single process — sender and receiver are two code blocks, not two programs yet.

Depends on [01_core_primitives.md](01_core_primitives.md).

---

## The 8 slots

```c
#define SLOT_STRIDE 512          // 8 lines apart
uint8_t *chan;                   // one buffer holding the 8 slots
volatile uint8_t *slot[NBITS];   // NBITS = 8
for(int i=0;i<NBITS;i++) slot[i] = chan + i*SLOT_STRIDE;
```

- 8 pointers, each **512 bytes apart**. 512 / 64 = 8 lines apart → they land in
  **different L1 sets**, so warming one doesn't disturb another.
- Each slot is one cache line = one bit.

---

## Transmit and receive (one byte)

```c
thrash();                                  // 1. reset: all 8 slots cold (=0)

for(int i=0;i<NBITS;i++)                    // 2. SENDER: warm the 1-bit slots
    if(secret & (1u<<i)) (void)*slot[i];

uint8_t recv = 0;                           // 3. RECEIVER: time each slot
for(int i=0;i<NBITS;i++)
    if(time_access(slot[i]) < THRESHOLD) recv |= (1u<<i);   // fast = 1
```

Step by step:
- `thrash()` makes all 8 slots cold — so any slot found "hot" later really was touched by
  the sender (no leftovers).
- `if(secret & (1u<<i))` — test bit *i* of the secret byte. `1u<<i` is a mask with only
  bit *i* set; `&` is non-zero exactly when that bit is 1.
- `(void)*slot[i]` — read (warm) that slot's cache line.
- `time_access(slot[i]) < THRESHOLD` — fast read → the sender warmed it → bit *i* is 1.
- `recv |= (1u<<i)` — set bit *i* in the reconstructed byte.

The message never travels as data — only as **which lines are warm**.

---

## The test harness

```c
srand(1234);
for(int t=0;t<TRIALS;t++){          // TRIALS = 5000 random bytes
    uint8_t secret = rand() & 0xFF;
    // ... transmit + receive as above ...
    uint8_t diff = secret ^ recv;   // XOR: bits that differ
    if(diff){ byte_errors++; count set bits of diff -> bit_errors; }
}
```

- `secret ^ recv` → a byte whose set bits are exactly the **wrong** bits (XOR is 0 where
  they agree, 1 where they differ). Counting those set bits gives the bit-error count.
- Reports bit accuracy and byte accuracy.

---

## Result & meaning

**99.65 % bit accuracy** over 5000 bytes. The ~0.35 %/slot errors are almost all a
`0`-bit misread as `1` — occasionally the thrash didn't fully evict a slot, or the
hardware prefetcher pulled it back.

**Say this:** *"Eight cache lines act as eight bits. The sender warms the lines for the
1-bits; the receiver times all eight and rebuilds the byte from which are fast. This exact
'which line is hot' readout is what I later use to read the AES table access — the only
difference is that there the 'sender' is the victim's encryption."*

Next: [05_phase1_covert.md](05_phase1_covert.md) — doing this across two real processes.
