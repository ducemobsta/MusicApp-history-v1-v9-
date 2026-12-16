#pragma once
// PyRandom: a bit-exact clone of CPython's `random.Random` (MT19937 + CPython's seeding and sampling algorithms:
// random, getrandbits, randrange / randint / choice / shuffle / sample, uniform, gauss), and zlib's crc32.
//
// The studio's composer and performers draw from random.Random(seed); with this, the C++ port makes the SAME
// choices as the Python original for the same seed, so a port can be checked note for note.
#include <array>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace pmg {

class PyRandom {
public:
    explicit PyRandom(int64_t seed = 0) { seed_int(seed); }
    // random.Random(n) for any integer n: |n| as little-endian 32-bit words (CPython init_by_array).
    void seed_int(int64_t seed);
    void seed_words(const std::vector<uint32_t>& key);
    // Python ints are unbounded: seeds built as `seed * 1_000_003 ^ crc` can pass 64 bits. GCC/Clang __int128.
    void seed_i128(__int128 seed);

    double random();                          // [0, 1), 53 bits
    uint64_t getrandbits(int k);              // 0 <= k <= 64
    int64_t randbelow(int64_t n);             // [0, n), n > 0
    int64_t randrange(int64_t stop);
    int64_t randrange(int64_t start, int64_t stop, int64_t step = 1);
    int64_t randint(int64_t a, int64_t b) { return randrange(a, b + 1); }
    double uniform(double a, double b) { return a + (b - a) * random(); }
    double gauss(double mu = 0.0, double sigma = 1.0);
    double triangular(double low = 0.0, double high = 1.0);
    double triangular(double low, double high, double mode);

    template <class T> const T& choice(const std::vector<T>& v) {
        if (v.empty()) throw std::out_of_range("choice from an empty sequence");
        return v[size_t(randbelow(int64_t(v.size())))];
    }
    template <class T> void shuffle(std::vector<T>& v) {
        for (size_t i = v.size(); i-- > 1;) std::swap(v[i], v[size_t(randbelow(int64_t(i) + 1))]);
    }
    template <class T> std::vector<T> sample(const std::vector<T>& pop, size_t k) {
        const std::vector<size_t> idx = sample_indices(pop.size(), k);
        std::vector<T> out;
        out.reserve(k);
        for (size_t i : idx) out.push_back(pop[i]);
        return out;
    }
    std::vector<size_t> sample_indices(size_t n, size_t k);   // CPython's pool / set strategies

private:
    uint32_t genrand();
    std::array<uint32_t, 624> mt_{};
    int mti_ = 625;
    bool has_gauss_ = false;
    double gauss_next_ = 0.0;
};

uint32_t crc32(const std::string& data, uint32_t crc = 0);   // zlib.crc32(data, crc)

}  // namespace pmg
