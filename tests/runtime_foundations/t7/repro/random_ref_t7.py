MASK = (1<<64)-1
def splitmix(st):
    st = (st + 0x9E3779B97F4A7C15) & MASK
    z = st
    z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & MASK
    z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & MASK
    return st, z ^ (z >> 31)
class R:
    def __init__(s, seed):
        st = seed & MASK; s.s = []
        for i in range(4):
            st, v = splitmix(st); s.s.append(v)
    def rotl(s, x, k): return ((x << k) | (x >> (64-k))) & MASK
    def u64(s):
        a = s.s
        r = (s.rotl((a[1]*5) & MASK, 7) * 9) & MASK
        t = (a[1] << 17) & MASK
        a[2] ^= a[0]; a[3] ^= a[1]; a[1] ^= a[2]; a[0] ^= a[3]; a[2] ^= t; a[3] = s.rotl(a[3], 45)
        return r
    def below(s, b):
        if b == 1<<64: return s.u64()
        th = ((1<<64) - b) % b
        while True:
            x = s.u64()
            if x >= th: return x % b
import struct
for seed in (0, 1, 42, -1, 7):
    r = R(seed)
    st = ['%016x' % v for v in r.s]
    u = ['%016x' % r.u64() for _ in range(8)]
    print('seed', seed, 'state', st)
    print('  u64x8', u)
    r = R(seed); print('  int10x8', [r.below(10) for _ in range(8)])
    r = R(seed); print('  floatx5', [repr((r.u64()>>11) * (1.0/9007199254740992.0)) for _ in range(5)])
    r = R(seed); print('  boolx16', ''.join('T' if (r.u64()>>63) else 'F' for _ in range(16)))
    r = R(seed); print('  choice4x5', [[10,20,30,40][r.below(4)] for _ in range(5)])
    r = R(seed); xs=list(range(10))
    for i in range(9,0,-1):
        j = r.below(i+1); xs[i],xs[j]=xs[j],xs[i]
    print('  shuffle', xs)
    r = R(seed); print('  int7x8', [r.below(7) for _ in range(8)])
    r = R(seed); print('  range-3_4x8', [-3 + r.below(7) for _ in range(8)])
    r = R(seed); print('  int2^64 first', r.below(1<<64), 'int(2^64-1) first', R(seed).below((1<<64)-1))
# mixed seq seed 42
r = R(42); print('mixed: u64', '%016x'%r.u64(), '%016x'%r.u64(), 'int10x4', [r.below(10) for _ in range(4)], 'range-5,5x4', [-5+r.below(10) for _ in range(4)], 'floatx4', [repr((r.u64()>>11)*(1.0/9007199254740992.0)) for _ in range(4)], 'boolx8', ''.join('T' if (r.u64()>>63) else 'F' for _ in range(8)))
