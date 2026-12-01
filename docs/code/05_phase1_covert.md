# 05 — `phase1_covert.c` (two-process covert channel)

**Goal:** the Stage 1 milestone — two **separate processes**, same core, exchange a
message through the cache alone (no pipe, socket, or shared data value carrying it).

Depends on [01_core_primitives.md](01_core_primitives.md) and the readout idea in
[04_phase1_channel.md](04_phase1_channel.md).

---

## The shared setup

```c
void *region = mmap(NULL, rsz, PROT_READ|PROT_WRITE,
                    MAP_SHARED|MAP_ANONYMOUS, -1, 0);   // shared between processes
volatile uint64_t *seq = (volatile uint64_t*)region;    // sync counter at offset 0
volatile uint8_t *slot[NBITS];                          // 8 data slots further in
for(int i=0;i<NBITS;i++) slot[i] = (volatile uint8_t*)region + 512*(i+1);
```

- `mmap(... MAP_SHARED|MAP_ANONYMOUS ...)` — a memory region that, after `fork`, is
  **shared** between parent and child (same physical pages). This holds the 8 cache-line
  slots (the channel) and one `seq` counter (the metronome).
- The slots are the shared lines both processes can touch and time.

---

## Fork into two processes

```c
pid_t pid = fork();
if(pid == 0){ /* CHILD = SENDER */ pin(CORE); ... }
else         { /* PARENT = RECEIVER */ pin(CORE); ... }
```

- `fork()` creates a second process (child). After it, both run the same program but take
  different branches. They are genuinely separate (different PIDs, separate memory —
  except the shared `mmap` region).
- `pin(CORE)` ties both to **core 1** so they share one L1 cache (the Stage 1 condition).

---

## The per-byte protocol (taking turns)

**Sender (child):**
```c
for(int i=0;i<N;i++){
    uint8_t byte = rand() & 0xFF;
    while(*seq != 2*i+1) sched_yield();        // wait for "go"
    for(int b=0;b<NBITS;b++)
        if(byte & (1u<<b)) (void)*slot[b];     // transmit via cache
    *seq = 2*i+2;                              // signal "done"
}
```

**Receiver (parent):**
```c
for(int i=0;i<N;i++){
    thrash();                                  // reset slots cold
    *seq = 2*i+1;                              // tell sender "go"
    while(*seq != 2*i+2) sched_yield();        // wait for "done"
    uint8_t recv=0;
    for(int b=0;b<NBITS;b++)
        if(time_access(slot[b]) < THRESHOLD) recv |= (1u<<b);  // decode
    // compare recv to the known byte (same srand seed) -> accuracy
}
```

Why the handshake is needed: on **one** core the two processes can't run at the same
instant — they alternate. The receiver must do its steps in strict order: **reset →
let sender transmit → decode.** The `seq` counter enforces that order.

- `*seq` is the traffic light: receiver writes an **odd** value (`2*i+1` = "go"), sender
  writes the next **even** value (`2*i+2` = "done"). Baking `i` into the value gives each
  byte unique turn tokens so a stale value can't be mistaken.
- `sched_yield()` — "I have nothing to do, let the other process run." Essential on one
  core.
- `volatile` on `seq` — so each process re-reads the real memory every time (the other
  process changes it behind its back).

**`seq` carries only turn numbers, never the message.** The data is entirely in which
slots are warm — that's what makes it a *cache* covert channel, not ordinary shared memory.

---

## Result & honest caveat

**98.98 % bit / 92.15 % byte accuracy**, 228 bit/s. Slightly noisier than the
single-process version (scheduler jitter). The modest speed is the per-byte `thrash`.

Honest caveat for the report: `seq` lives in shared memory, so synchronisation uses shared
memory — but the **data** rides on cache timing. Stage 3 (containers) removes shared memory
entirely, making even synchronisation go through the cache.

**Say this:** *"Two separate processes on one core, sharing one page. The sender warms
cache lines, the receiver times them. A shared counter only coordinates whose turn it is —
it never holds the message. So information crosses a process boundary through the cache
alone."*

Next: [06_aes_ttable.md](06_aes_ttable.md) — the victim we attack.
