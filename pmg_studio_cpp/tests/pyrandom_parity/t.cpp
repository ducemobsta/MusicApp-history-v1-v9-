#include "pmg/pyrandom.h"
#include <cstdio>
int main() {
    const long long seeds[] = {0, 1, 42, -7, 4294967296LL, 123456789012345LL, 2654435761LL * 99 % (1LL << 31)};
    for (long long s : seeds) {
        pmg::PyRandom r(s);
        printf("%lld", s);
        for (int i = 0; i < 3; ++i) printf(" %.17g", r.random());
        { unsigned long long a = r.getrandbits(40); unsigned long long b = r.getrandbits(64); printf(" %llu %llu", a, b); }
        for (int i = 0; i < 4; ++i) printf(" %lld", (long long)r.randrange(1000003));
        { long long a = r.randint(-5, 5); long long b = r.randrange(3, 100, 7); long long c = r.randrange(50, 2, -3); printf(" %lld %lld %lld", a, b, c); }
        std::vector<int> v{1,2,3,4,5,6,7,8,9,10};
        r.shuffle(v); for (int x : v) printf(" %d", x);
        std::vector<int> pop(100); for (int i = 0; i < 100; ++i) pop[i] = i;
        for (int x : r.sample(pop, 7)) printf(" %d", x);
        for (int x : r.sample(pop, 40)) printf(" %d", x);
        { double a = r.uniform(-2, 3); double b = r.gauss(1, 2); double c = r.gauss(1, 2); double d = r.triangular(0, 10, 3); printf(" %.17g %.17g %.17g %.17g", a, b, c, d); }
        printf(" %d\n", r.choice(v));
    }
    printf("crc %u %u %u\n", pmg::crc32("craft-key"), pmg::crc32(""), pmg::crc32("hello", 12345));
}
