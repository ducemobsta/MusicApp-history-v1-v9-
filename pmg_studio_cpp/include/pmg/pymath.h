#pragma once
// Python numeric semantics the ports rely on for exact parity with the original studio.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace pmg::py {

// round(x): half to even.
inline double round0(double x) { return std::nearbyint(x); }

// round(x, n): CPython rounds the exact binary value, ties to even -- the same as glibc's "%.*f", so the
// printed digits are read back. (x * 10**n rounding differs from Python near ties.)
inline double round(double x, int n) {
    if (!std::isfinite(x)) return x;
    char buf[400];
    std::snprintf(buf, sizeof buf, "%.*f", n, x);
    return std::strtod(buf, nullptr);
}

// a % m for floats with Python's sign rule (the result takes the sign of m).
inline double mod(double a, double m) {
    double r = std::fmod(a, m);
    if (r != 0.0 && ((r < 0.0) != (m < 0.0))) r += m;
    return r;
}
inline long long mod(long long a, long long m) {
    long long r = a % m;
    if (r != 0 && ((r < 0) != (m < 0))) r += m;
    return r;
}
inline int mod(int a, int m) { return int(mod(static_cast<long long>(a), static_cast<long long>(m))); }

// int(x) for a value read from outside: truncates toward zero like Python, but clamps to +-limit (NaN -> 0)
// instead of the undefined behaviour of an out-of-range float-to-integer cast.
inline long long to_ll(double x, double limit = 1e15) {
    if (std::isnan(x)) return 0;
    if (x > limit) return (long long)limit;
    if (x < -limit) return -(long long)limit;
    return (long long)x;
}
inline int to_int(double x) { return int(to_ll(x, 2147483647.0)); }

// a // m for integers (floor division).
inline long long floordiv(long long a, long long m) {
    long long q = a / m;
    if ((a % m != 0) && ((a < 0) != (m < 0))) --q;
    return q;
}

// str(x) / repr(x) for a float, as Python prints it into a salt string (f"808oct-{b}"): the shortest digits
// that read back to x, ".0" on a whole number, exponent form outside 1e-4 <= |x| < 1e16.
inline std::string repr_float(double x) {
    if (std::isnan(x)) return "nan";
    if (std::isinf(x)) return x > 0 ? "inf" : "-inf";
    char buf[64];
    int prec = 1;
    for (; prec <= 17; ++prec) {
        std::snprintf(buf, sizeof buf, "%.*e", prec - 1, x);
        if (std::strtod(buf, nullptr) == x) break;
    }
    // buf: d.ddde[+-]XX with prec significant digits
    std::string s(buf);
    size_t epos = s.find('e');
    int exp = std::atoi(s.c_str() + epos + 1);
    std::string mant = s.substr(0, epos);
    bool neg = mant[0] == '-';
    if (neg) mant.erase(0, 1);
    std::string digits;
    for (char c : mant)
        if (c != '.') digits += c;
    while (digits.size() > 1 && digits.back() == '0') digits.pop_back();
    std::string out;
    if (exp < -4 || exp >= 16) {
        out = digits.substr(0, 1);
        if (digits.size() > 1) out += "." + digits.substr(1);
        char e[16];
        std::snprintf(e, sizeof e, "e%c%02d", exp < 0 ? '-' : '+', exp < 0 ? -exp : exp);
        out += e;
    } else if (exp < 0) {
        out = "0." + std::string(static_cast<size_t>(-exp - 1), '0') + digits;
    } else if (static_cast<int>(digits.size()) <= exp + 1) {
        out = digits + std::string(static_cast<size_t>(exp + 1) - digits.size(), '0') + ".0";
    } else {
        out = digits.substr(0, static_cast<size_t>(exp + 1)) + "." + digits.substr(static_cast<size_t>(exp + 1));
    }
    return neg ? "-" + out : out;
}

}  // namespace pmg::py
