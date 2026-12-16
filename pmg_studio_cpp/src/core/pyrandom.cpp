// CPython random.Random clone (Modules/_randommodule.c + Lib/random.py) and zlib crc32.
#include "pmg/pyrandom.h"

#include <cmath>
#include <set>

namespace pmg {

namespace {
constexpr int N = 624, M = 397;
constexpr uint32_t MATRIX_A = 0x9908b0dfU, UPPER = 0x80000000U, LOWER = 0x7fffffffU;
}  // namespace

void PyRandom::seed_int(int64_t seed) {
    // CPython: abs(n) as 32-bit words, least significant first; zero is the single word 0.
    uint64_t a = seed < 0 ? uint64_t(0) - uint64_t(seed) : uint64_t(seed);
    std::vector<uint32_t> key;
    do {
        key.push_back(uint32_t(a & 0xffffffffU));
        a >>= 32;
    } while (a);
    seed_words(key);
}

void PyRandom::seed_i128(__int128 seed) {
    unsigned __int128 a = seed < 0 ? (unsigned __int128)0 - (unsigned __int128)seed : (unsigned __int128)seed;
    std::vector<uint32_t> key;
    do {
        key.push_back(uint32_t(a & 0xffffffffU));
        a >>= 32;
    } while (a);
    seed_words(key);
}

void PyRandom::seed_words(const std::vector<uint32_t>& key_in) {
    const std::vector<uint32_t> key = key_in.empty() ? std::vector<uint32_t>{0} : key_in;
    // init_genrand(19650218)
    mt_[0] = 19650218U;
    for (int i = 1; i < N; ++i) mt_[i] = 1812433253U * (mt_[i - 1] ^ (mt_[i - 1] >> 30)) + uint32_t(i);
    // init_by_array
    int i = 1;
    size_t j = 0;
    const size_t len = key.size();
    for (int k = N > int(len) ? N : int(len); k; --k) {
        mt_[i] = (mt_[i] ^ ((mt_[i - 1] ^ (mt_[i - 1] >> 30)) * 1664525U)) + key[j] + uint32_t(j);
        ++i;
        ++j;
        if (i >= N) {
            mt_[0] = mt_[N - 1];
            i = 1;
        }
        if (j >= len) j = 0;
    }
    for (int k = N - 1; k; --k) {
        mt_[i] = (mt_[i] ^ ((mt_[i - 1] ^ (mt_[i - 1] >> 30)) * 1566083941U)) - uint32_t(i);
        ++i;
        if (i >= N) {
            mt_[0] = mt_[N - 1];
            i = 1;
        }
    }
    mt_[0] = 0x80000000U;
    mti_ = N;
    has_gauss_ = false;
    gauss_next_ = 0.0;
}

uint32_t PyRandom::genrand() {
    static const uint32_t mag01[2] = {0x0U, MATRIX_A};
    if (mti_ >= N) {
        int kk = 0;
        for (; kk < N - M; ++kk) {
            const uint32_t y = (mt_[kk] & UPPER) | (mt_[kk + 1] & LOWER);
            mt_[kk] = mt_[kk + M] ^ (y >> 1) ^ mag01[y & 1U];
        }
        for (; kk < N - 1; ++kk) {
            const uint32_t y = (mt_[kk] & UPPER) | (mt_[kk + 1] & LOWER);
            mt_[kk] = mt_[kk + (M - N)] ^ (y >> 1) ^ mag01[y & 1U];
        }
        const uint32_t y = (mt_[N - 1] & UPPER) | (mt_[0] & LOWER);
        mt_[N - 1] = mt_[M - 1] ^ (y >> 1) ^ mag01[y & 1U];
        mti_ = 0;
    }
    uint32_t y = mt_[mti_++];
    y ^= (y >> 11);
    y ^= (y << 7) & 0x9d2c5680U;
    y ^= (y << 15) & 0xefc60000U;
    y ^= (y >> 18);
    return y;
}

double PyRandom::random() {
    const uint32_t a = genrand() >> 5, b = genrand() >> 6;
    return (double(a) * 67108864.0 + double(b)) * (1.0 / 9007199254740992.0);
}

uint64_t PyRandom::getrandbits(int k) {
    if (k < 0 || k > 64) throw std::invalid_argument("getrandbits: 0 <= k <= 64 here");
    if (k == 0) return 0;
    if (k <= 32) return genrand() >> (32 - k);
    // CPython fills 32-bit words least significant first; the last word keeps its top bits.
    const uint64_t lo = genrand();
    const uint64_t hi = genrand() >> (64 - k);
    return lo | (hi << 32);
}

int64_t PyRandom::randbelow(int64_t n) {
    if (n <= 0) throw std::invalid_argument("randbelow: n must be > 0");
    int k = 0;   // n.bit_length()
    for (uint64_t v = uint64_t(n); v; v >>= 1) ++k;
    uint64_t r = getrandbits(k);
    while (r >= uint64_t(n)) r = getrandbits(k);
    return int64_t(r);
}

int64_t PyRandom::randrange(int64_t stop) {
    if (stop <= 0) throw std::invalid_argument("empty range for randrange()");
    return randbelow(stop);
}

int64_t PyRandom::randrange(int64_t start, int64_t stop, int64_t step) {
    const int64_t width = stop - start;
    if (step == 1) {
        if (width <= 0) throw std::invalid_argument("empty range for randrange()");
        return start + randbelow(width);
    }
    if (step == 0) throw std::invalid_argument("zero step for randrange()");
    // Python floor division: n = (width + step - 1) // step  (step > 0) or (width + step + 1) // step
    const int64_t num = step > 0 ? width + step - 1 : width + step + 1;
    int64_t n = num / step;
    if ((num % step != 0) && ((num < 0) != (step < 0))) --n;
    if (n <= 0) throw std::invalid_argument("empty range for randrange()");
    return start + step * randbelow(n);
}

double PyRandom::gauss(double mu, double sigma) {
    double z;
    if (has_gauss_) {
        z = gauss_next_;
        has_gauss_ = false;
    } else {
        const double x2pi = random() * 2.0 * 3.141592653589793;
        const double g2rad = std::sqrt(-2.0 * std::log(1.0 - random()));
        z = std::cos(x2pi) * g2rad;
        gauss_next_ = std::sin(x2pi) * g2rad;
        has_gauss_ = true;
    }
    return mu + z * sigma;
}

double PyRandom::triangular(double low, double high) { return triangular(low, high, (low + high) / 2.0); }

double PyRandom::triangular(double low, double high, double mode) {
    double u = random();
    double c = high == low ? 0.5 : (mode - low) / (high - low);
    if (u > c) {
        u = 1.0 - u;
        c = 1.0 - c;
        std::swap(low, high);
    }
    return low + (high - low) * std::sqrt(u * c);
}

std::vector<size_t> PyRandom::sample_indices(size_t n, size_t k) {
    if (k > n) throw std::invalid_argument("sample larger than population");
    std::vector<size_t> result(k);
    size_t setsize = 21;   // size of a small set minus size of an empty list
    if (k > 5) setsize += size_t(std::pow(4.0, std::ceil(std::log(double(k) * 3.0) / std::log(4.0))));
    if (n <= setsize) {
        std::vector<size_t> pool(n);
        for (size_t i = 0; i < n; ++i) pool[i] = i;
        for (size_t i = 0; i < k; ++i) {
            const size_t j = size_t(randbelow(int64_t(n - i)));
            result[i] = pool[j];
            pool[j] = pool[n - i - 1];
        }
    } else {
        std::set<size_t> selected;
        for (size_t i = 0; i < k; ++i) {
            size_t j = size_t(randbelow(int64_t(n)));
            while (selected.count(j)) j = size_t(randbelow(int64_t(n)));
            selected.insert(j);
            result[i] = j;
        }
    }
    return result;
}

uint32_t crc32(const std::string& data, uint32_t crc) {
    static const auto table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1U ? 0xEDB88320U ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    crc = ~crc;
    for (unsigned char ch : data) crc = table[(crc ^ ch) & 0xffU] ^ (crc >> 8);
    return ~crc;
}

}  // namespace pmg
