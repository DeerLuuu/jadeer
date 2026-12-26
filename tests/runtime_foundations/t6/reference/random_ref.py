#!/usr/bin/env python3
"""Independent reference for the frozen std.random algorithm (contract 7.1/7.4).

Written directly from the equations in docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md
(not copied from the implementation). Emits one line per deterministic vector;
the Jadeer program tests/runtime_foundations/t6/cases/random_ind.jde prints the
same lines after calling the std.random builtins, and the driver diffs them.
Floats are rendered as little-endian IEEE-754 binary64 hex.
"""
import struct

MASK = (1 << 64) - 1

def rotl(x, k):
    return ((x << k) | (x >> (64 - k))) & MASK

class Rng:
    def __init__(self, seed):
        self.seed(seed)

    def seed(self, seed):
        st = seed & MASK
        def sm():
            nonlocal st
            st = (st + 0x9E3779B97F4A7C15) & MASK
            z = st
            z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & MASK
            z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & MASK
            return z ^ (z >> 31)
        self.s = [sm(), sm(), sm(), sm()]

    def u64(self):
        s = self.s
        result = (rotl((s[1] * 5) & MASK, 7) * 9) & MASK
        t = (s[1] << 17) & MASK
        s[2] ^= s[0]
        s[3] ^= s[1]
        s[1] ^= s[2]
        s[0] ^= s[3]
        s[2] ^= t
        s[3] = rotl(s[3], 45)
        return result

    def below(self, bound):
        assert 1 <= bound <= (1 << 64)
        threshold = ((1 << 64) - bound) % bound
        while True:
            x = self.u64()
            if x >= threshold:
                return x % bound

    def next_int(self, bound):
        return self.below(bound)

    def next_range(self, lo, hi):
        assert 1 <= hi - lo <= (1 << 64)
        return lo + self.below(hi - lo)

    def next_float(self):
        return (self.u64() >> 11) * (1.0 / 9007199254740992.0)

    def next_bool(self):
        return (self.u64() >> 63) != 0

    def choice(self, xs):
        return xs[self.below(len(xs))]

    def shuffle(self, xs):
        for i in range(len(xs) - 1, 0, -1):
            j = self.below(i + 1)
            xs[i], xs[j] = xs[j], xs[i]
        return xs

def bits(f):
    return struct.pack('<d', f).hex()

def main():
    lines = []
    for seed in (0, 1, 42):
        r = Rng(seed)
        lines.append('u64 %d ' % seed + ' '.join(str(r.u64()) for _ in range(8)))
        r = Rng(seed)
        lines.append('int10 %d ' % seed + ' '.join(str(r.next_int(10)) for _ in range(8)))
        r = Rng(seed)
        lines.append('floatbits %d ' % seed + ' '.join(bits(r.next_float()) for _ in range(5)))
        r = Rng(seed)
        lines.append('bool %d ' % seed + ''.join('T' if r.next_bool() else 'F' for _ in range(16)))
        r = Rng(seed)
        lines.append('choice %d ' % seed + ' '.join(str(r.choice([10, 20, 30, 40])) for _ in range(5)))
        r = Rng(seed)
        lines.append('shuffle %d ' % seed + ' '.join(str(v) for v in r.shuffle(list(range(10)))))
        r = Rng(seed)
        lines.append('int7 %d ' % seed + ' '.join(str(r.next_int(7)) for _ in range(8)))
        r = Rng(seed)
        lines.append('range %d ' % seed + ' '.join(str(r.next_range(-3, 4)) for _ in range(8)))
    r = Rng(42)
    a, b = r.u64(), r.u64()
    lines.append('mixed-u64 42 %d %d' % (a, b))
    lines.append('mixed-int10 42 ' + ' '.join(str(r.next_int(10)) for _ in range(4)))
    lines.append('mixed-range 42 ' + ' '.join(str(r.next_range(-5, 5)) for _ in range(4)))
    lines.append('mixed-floatbits 42 ' + ' '.join(bits(r.next_float()) for _ in range(4)))
    lines.append('mixed-bool 42 ' + ''.join('T' if r.next_bool() else 'F' for _ in range(8)))
    lines.append('wrap -1 ' + str(Rng(-1).u64()))
    lines.append('wrap 2p64minus1 ' + str(Rng((1 << 64) - 1).u64()))
    lines.append('wrap 7 ' + str(Rng(7).u64()))
    lines.append('wrap 2p64plus7 ' + str(Rng((1 << 64) + 7).u64()))
    print('\n'.join(lines))

if __name__ == '__main__':
    main()