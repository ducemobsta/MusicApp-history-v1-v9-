import random, zlib
for s in [0, 1, 42, -7, 4294967296, 123456789012345, 2654435761 * 99 % (1 << 31)]:
    r = random.Random(s); out = [str(s)]
    out += ["%.17g" % r.random() for _ in range(3)]
    out += [str(r.getrandbits(40)), str(r.getrandbits(64))]
    out += [str(r.randrange(1000003)) for _ in range(4)]
    out += [str(r.randint(-5, 5)), str(r.randrange(3, 100, 7)), str(r.randrange(50, 2, -3))]
    v = list(range(1, 11)); r.shuffle(v); out += map(str, v)
    pop = list(range(100)); out += map(str, r.sample(pop, 7)); out += map(str, r.sample(pop, 40))
    out += ["%.17g" % x for x in (r.uniform(-2, 3), r.gauss(1, 2), r.gauss(1, 2), r.triangular(0, 10, 3))]
    out.append(str(r.choice(v))); print(" ".join(out))
print("crc", zlib.crc32(b"craft-key"), zlib.crc32(b""), zlib.crc32(b"hello", 12345))
