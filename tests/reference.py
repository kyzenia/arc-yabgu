# Independent Python model of the Yabgu v3.0 format, used only for testing.
# It re-implements everything separately from yabgu.c (one block at a time,
# no threads), so if both give the same output, both are right.
# Usage: reference.py e|d seed key infile outfile [block size [blocks per segment]]
#   (defaults 4096 and 256, as in yabgu.c; test builds use smaller ones)
# Needs argon2-cffi (pip install argon2-cffi).
import sys, os, hashlib
mode, seedtxt, key, inp, outp = sys.argv[1:6]
B = int(sys.argv[6]) if len(sys.argv) > 6 else 4096
G = int(sys.argv[7]) if len(sys.argv) > 7 else 256
HEAD, LIGHT, HEAVY = 64, 2, 13
ROUNDS = LIGHT + HEAVY
M = 2**64 - 1
def sm(x):  # returns (new_state, output)
    x = (x + 0x9E3779B97F4A7C15) & M; z = x
    z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & M
    z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & M
    return x, z ^ (z >> 31)
def rotl(x, k): return ((x << k) | (x >> (64 - k))) & M
class Rng:
    def __init__(s, st): s.s = list(st)
    def next(s):
        a = s.s; r = (rotl((a[1] * 5) & M, 7) * 9) & M; t = (a[1] << 17) & M
        a[2] ^= a[0]; a[3] ^= a[1]; a[1] ^= a[2]; a[0] ^= a[3]; a[2] ^= t; a[3] = rotl(a[3], 45)
        return r
    def below(s, n):
        lim = M - (M % n)
        while True:
            x = s.next()
            if x < lim: return x % n
def absorb(l, v):
    for j in range(4):
        _, l[j] = sm(l[j] ^ v)
def rng_from(l, tag, n):
    st = [sm(((l[j] ^ tag) + n) & M)[1] for j in range(4)]
    if not any(st): st[0] = 1
    return Rng(st)
TAG_KEY, TAG_SECOND, TAG_DICE, TAG_CHAIN = 0xD1B54A32D192ED03, 0x8CB92BA72F3D8DD7, 0x6A09E667F3BCC909, 0x3C6EF372FE94F82B
TAG_SINGLE, TAG_HEAD1, TAG_HEAD2 = 0xCBBB9D5DC1059ED8, 0x9B05688C2B3E6C1F, 0x1F83D9ABFB41BD6B
TAG_LIGHT, TAG_HEAVY, TAG_FP = 0xA54FF53A5F1D36F1, 0x510E527FADE682D1, 0x5BE0CD19137E2179
# seed + key -> Argon2id -> 4 lanes (KDF_T/KDF_M match quick test builds)
from argon2.low_level import hash_secret_raw, Type
neg = seedtxt.startswith('-'); d = seedtxt.lstrip('+-')
parts = [int(x) for x in key.split('.')]
pw = ('-' if neg else '+') + d + ':' + '.'.join(str(p) for p in parts)
h = hash_secret_raw(pw.encode(), b'Yabgu v3.0 KDF', int(os.environ.get('KDF_T', '2')),
                    int(os.environ.get('KDF_M', str(256 * 1024))), 1, 32, Type.ID)
L = [int.from_bytes(h[8 * j:8 * j + 8], 'little') for j in range(4)]
def table(r):
    p = list(range(256))
    for j in range(255, 0, -1):
        k = r.below(j + 1); p[j], p[k] = p[k], p[j]
    return p
def inv(t):
    r = [0] * 256
    for j, v in enumerate(t): r[v] = j
    return r
K = [table(rng_from(L, TAG_KEY, n)) for n in parts]
r = rng_from(L, TAG_SECOND, 0); S = [table(r) for _ in range(100)]
CH = [table(rng_from(L, TAG_CHAIN, i)) for i in range(4)]
Ki = [inv(t) for t in K]; Si = [inv(t) for t in S]
D = list(L)   # dice state: seed + every key number + key length
for p in parts: absorb(D, p + 1)
absorb(D, len(parts))

def shuf(x, pos, dice, dec):
    n = len(parts)
    if dec: return [Ki[(pos + i) % n][Si[dice.below(100)][v]] for i, v in enumerate(x)]
    return [S[dice.below(100)][K[(pos + i) % n][v]] for i, v in enumerate(x)]
def fwd(x, st, T, undo):
    p = st
    for i in range(len(x)):
        c = x[i]
        if undo: x[i] = (c - T[p]) % 256; p = c
        else: x[i] = (c + T[p]) % 256; p = x[i]
def bwd(x, st, T, undo):
    p = st
    for i in range(len(x) - 1, -1, -1):
        c = x[i]
        if undo: x[i] = (c - T[p]) % 256; p = c
        else: x[i] = (c + T[p]) % 256; p = x[i]
def mix(x, lanes, pos, rounds, dec):
    """rounds 0..rounds-1 on one block starting at byte pos, dice from lanes"""
    x = list(x)
    for rnd in (reversed(range(rounds)) if dec else range(rounds)):
        st = rng_from(lanes, TAG_DICE, 3 * rnd); dA = rng_from(lanes, TAG_DICE, 3 * rnd + 1); dB = rng_from(lanes, TAG_DICE, 3 * rnd + 2)
        sv = [st.below(256) for _ in range(4)]
        if not dec:
            x = shuf(x, pos, dA, 0); fwd(x, sv[0], CH[0], 0); bwd(x, sv[1], CH[1], 0)
            x = shuf(x, pos, dB, 0); fwd(x, sv[2], CH[2], 1); bwd(x, sv[3], CH[3], 1)
        else:
            bwd(x, sv[3], CH[3], 0); fwd(x, sv[2], CH[2], 0); x = shuf(x, pos, dB, 1)
            bwd(x, sv[1], CH[1], 1); fwd(x, sv[0], CH[0], 1); x = shuf(x, pos, dA, 1)
    return x
def seeded(base, *values):
    l = list(base)
    for v in values: absorb(l, v)
    return l
def words(b): return [int.from_bytes(bytes(b[i:i + 8]), 'little') for i in range(0, len(b), 8)]
def print_key(n):
    r = rng_from(D, TAG_FP, n)
    return b''.join(r.next().to_bytes(8, 'little') for _ in range(4))
def file_print(k, size, rest):
    """keyed BLAKE2b of the size and the fingerprints of all segments, in order"""
    seg = B * G
    prints = b''.join(hashlib.blake2b(s.to_bytes(8, 'little') + bytes(rest[o:o + seg]), key=k, digest_size=32).digest()
                      for s, o in enumerate(range(0, len(rest), seg)))
    return hashlib.blake2b(size.to_bytes(8, 'little') + prints, key=k, digest_size=32).digest()
def blocks(rest, base, rounds, dec):
    out = []
    for b, o in enumerate(range(0, len(rest), B)):
        out += mix(rest[o:o + B], seeded(base, b), HEAD + o, rounds, dec)
    return out

data = list(open(inp, 'rb').read()); size = len(data); dec = mode == 'd'
if size <= HEAD:     # all head: mixed on its own
    out = mix(data, seeded(D, TAG_SINGLE), 0, ROUNDS, dec)
else:
    k1, k2 = print_key(1), print_key(2)
    heavy = seeded(D, TAG_HEAVY)
    head, rest = data[:HEAD], data[HEAD:]
    if not dec:
        head = mix(head, seeded(D, TAG_HEAD1, *words(file_print(k1, size, rest))), 0, ROUNDS, 0)
        light = blocks(rest, seeded(D, TAG_LIGHT, *words(head)), LIGHT, 0)
        head = mix(head, seeded(D, TAG_HEAD2, *words(file_print(k2, size, light))), 0, ROUNDS, 0)
        head = mix(head, seeded(heavy, M), 0, HEAVY, 0)
        rest = blocks(light, heavy, HEAVY, 0)
    else:
        light = blocks(rest, heavy, HEAVY, 1)
        head = mix(head, seeded(heavy, M), 0, HEAVY, 1)
        head = mix(head, seeded(D, TAG_HEAD2, *words(file_print(k2, size, light))), 0, ROUNDS, 1)
        rest = blocks(light, seeded(D, TAG_LIGHT, *words(head)), LIGHT, 1)
        head = mix(head, seeded(D, TAG_HEAD1, *words(file_print(k1, size, rest))), 0, ROUNDS, 1)
    out = head + rest
open(outp, 'wb').write(bytes(out))
