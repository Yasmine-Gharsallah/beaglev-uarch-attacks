# 06 — `aes_ttable.c` (the AES victim) + AES internals

**Goal:** a correct, standard **table-based AES-128** to attack. "Table-based" is the
vulnerable kind: it uses lookup tables whose access pattern depends on the key. We verify
correctness against the official FIPS-197 test vector before attacking it.

This file also defines the `Te0..Te3` tables, `RK` round keys, and `aes_encrypt` that the
phase2 attacks reuse.

---

## 1. What AES-128 is (one paragraph)

AES encrypts a 16-byte block with a 16-byte key in **10 rounds**. The 16 bytes are a 4×4
**state**. Each round does: **SubBytes** (byte substitution via the S-box),
**ShiftRows** (rotate rows), **MixColumns** (mix each column), **AddRoundKey** (XOR the
round key). Fast AES precomputes SubBytes+ShiftRows+MixColumns into four 1 KB tables
`Te0..Te3`, so each round is 16 table reads + XORs. Round 10 omits MixColumns.

---

## 2. The constants

```c
static const uint8_t sbox[256] = { 0x63,0x7c,... };   // AES S-box (standard constant)
static const uint8_t Rcon[11]  = {0,0x01,0x02,...};   // round constants
uint32_t Te0[256], Te1[256], Te2[256], Te3[256];      // the lookup tables (built at init)
static uint32_t RK[44];                                // expanded round keys (secret)
```

- `sbox` — the **substitution box**, a fixed 256-byte table from the AES spec (the
  non-linear step). We use the published values; nothing to compute.
- `Rcon` — round constants used in the key schedule.
- `Te0..Te3` — the four lookup tables, **the thing the attacker watches**.
- `RK` — the 44 round-key words derived from the key (secret).

---

## 3. `aes_init` — build the tables

```c
static inline uint8_t xtime(uint8_t x){ return (uint8_t)((x<<1) ^ ((x>>7)*0x1b)); }

static void aes_init(void){
    for(int x=0;x<256;x++){
        uint8_t s  = sbox[x];      // SubBytes output
        uint8_t s2 = xtime(s);     // 2*s   (MixColumns coefficient)
        uint8_t s3 = s2 ^ s;       // 3*s = 2*s XOR s
        uint32_t t = ((uint32_t)s2<<24)|((uint32_t)s<<16)|((uint32_t)s<<8)|s3;  // (2s,s,s,3s)
        Te0[x]=t;
        Te1[x]=ROTR32(t,8);        // same column, rotated 8 bits
        Te2[x]=ROTR32(t,16);
        Te3[x]=ROTR32(t,24);
    }
}
```

- **`xtime` = multiply by 2 in GF(2⁸)** (AES's byte arithmetic): shift left 1; if the top
  bit overflowed, XOR `0x1b` to fold it back. `3*s = 2*s XOR s`.
- `Te0[x] = (2·S[x], S[x], S[x], 3·S[x])` packed into 32 bits = SubBytes **and** one
  MixColumns column in one table entry.
- `Te1..Te3` are `Te0` **rotated** (`ROTR32`), because the MixColumns matrix is circulant
  and ShiftRows rotates the bytes — so one table generates the other three.

---

## 4. `aes_set_key` — the key schedule

```c
static void aes_set_key(const uint8_t key[16]){
    for(int i=0;i<4;i++) RK[i] = GETU32(key+4*i);   // first 4 words = the key
    for(int i=4;i<44;i++){
        uint32_t t = RK[i-1];
        if(i%4==0){
            t = ROTR32(t,24);                        // RotWord: rotate the 4 bytes
            t = sbox-substitute each byte of t;      // SubWord
            t ^= (uint32_t)Rcon[i/4]<<24;            // XOR the round constant
        }
        RK[i] = RK[i-4] ^ t;                         // each word depends on 4 words back
    }
}
```

- 11 round keys × 4 words = 44 words. `RK[0..3]` = the key itself.
- Each later word = `RK[i-4] XOR (previous word)`. Every 4th word first gets **RotWord**
  (byte rotate), **SubWord** (S-box each byte), **XOR Rcon** (a per-round constant so the
  rounds differ). `RK[40..43]` is the last round key.

---

## 5. `aes_encrypt` — one block

```c
s0 = GETU32(in)^RK[0]; ... s3 = GETU32(in+12)^RK[3];   // load + first AddRoundKey
for(int r=1;r<10;r++){                                  // rounds 1..9
    t0 = Te0[s0>>24] ^ Te1[(s1>>16)&0xff] ^ Te2[(s2>>8)&0xff] ^ Te3[s3&0xff] ^ RK[4*r+0];
    t1 = Te0[s1>>24] ^ Te1[(s2>>16)&0xff] ^ Te2[(s3>>8)&0xff] ^ Te3[s0&0xff] ^ RK[4*r+1];
    t2 = Te0[s2>>24] ^ ... ; t3 = Te0[s3>>24] ^ ... ;
    s0=t0; s1=t1; s2=t2; s3=t3;
}
// round 10: S-box directly (no MixColumns), then final AddRoundKey -> ciphertext
t0 = (sbox[s0>>24]<<24) ^ (sbox[(s1>>16)&0xff]<<16) ^ ... ^ RK[40];
PUTU32(out, t0); ...
```

- `GETU32` reads 4 bytes as one big-endian 32-bit word; `PUTU32` writes one back.
- **Round 1 is the leak point:** the state is `plaintext ⊕ key`, so `Te0[s0>>24]` reads at
  index `plaintext_byte ⊕ key_byte`. See [07_phase2_attack.md](07_phase2_attack.md).
- Which key byte maps to which table: bytes `{0,4,8,12}`→Te0, `{1,5,9,13}`→Te1,
  `{2,6,10,14}`→Te2, `{3,7,11,15}`→Te3.
- Round 10 uses the S-box directly (AES omits MixColumns in the last round).

---

## 6. Self-test (why we trust it)

```c
// FIPS-197 vector: key 000102..0f, plaintext 0011..ff -> ciphertext 69c4e0d8..c55a
aes_set_key(key); aes_encrypt(pt, ct);
// compare ct to the known-correct value -> "SELF-TEST PASSED"
```

Encrypting the standard test vector reproduced the official ciphertext exactly, so our
"ground truth" key in the attack is real AES, not a toy.

**Say this:** *"The victim is standard table-based AES-128. The tables fold SubBytes,
ShiftRows and MixColumns into lookups; the key schedule expands the 16-byte key into 11
round keys. I verified it against the FIPS test vector. The attack targets its first-round
table reads, where the index is simply plaintext XOR key."*

Next: [07_phase2_attack.md](07_phase2_attack.md) — recovering the key.
