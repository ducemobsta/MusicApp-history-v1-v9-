#pragma once
// The composer's melody-line helpers (composer.py's static _shift, _invert, _to_target, _join, _thin, _embellish),
// shared by the melody, the counter-line and the colour parts. Internal to src/compose.
#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

#include "pmg/compose/composer.h"
#include "pmg/pymath.h"

namespace pmg::compose::lines {

using Line = std::vector<MNote>;

inline int fdiv7(int g) { return static_cast<int>(py::floordiv(g, 7)); }
inline int mod7(int g) { return py::mod(g, 7); }

inline Line shift(const Line& notes, int k) {
    Line out;
    for (const auto& n : notes) out.push_back({n.t, n.d, n.g ? std::optional<int>(*n.g + k) : std::nullopt});
    return out;
}

inline Line invert(const Line& notes) {
    int piv = 0;
    for (const auto& n : notes)
        if (n.g) {
            piv = *n.g;
            break;
        }
    Line out;
    for (const auto& n : notes) out.push_back({n.t, n.d, n.g ? std::optional<int>(2 * piv - *n.g) : std::nullopt});
    return out;
}

inline Line to_target(const Line& in, int target, double span, double breath = 0.5) {
    Line notes;
    for (const auto& n : in)
        if (n.g) notes.push_back(n);
    if (notes.empty()) return notes;
    if (span - notes.back().t - breath < 1.5) {
        double half = span / 2.0;
        Line head;
        for (const auto& x : notes)
            if (x.t < half - 1e-9) head.push_back(x);
        if (head.size() >= 2) {
            for (auto& x : head) x.d = std::min(x.d, half - x.t);
            int last = *head.back().g;
            notes = head;
            notes.push_back({half, 1.0, last});
        }
    }
    int n = static_cast<int>(notes.size());
    int k = std::min(3, n - 1);
    int start = k ? *notes[static_cast<size_t>(n - 1 - k)].g : *notes[0].g;
    int tgt = target + 7 * static_cast<int>(py::round0((start - target) / 7.0));
    if (k && std::abs(start - tgt) < k) {
        start = tgt + k;
        notes[static_cast<size_t>(n - 1 - k)].g = start;
    }
    for (int j = 1; j <= k; ++j) {
        int idx = n - 1 - k + j;
        double frac = static_cast<double>(j) / k;
        notes[static_cast<size_t>(idx)].g = static_cast<int>(py::round0(start + (tgt - start) * frac));
    }
    notes.back().g = tgt;
    notes.back().d = std::max(0.5, span - notes.back().t - breath);
    return notes;
}

inline Line join(const Line& before, const Line& part) {
    std::optional<int> prev, first;
    for (auto it = before.rbegin(); it != before.rend(); ++it)
        if (it->g) {
            prev = it->g;
            break;
        }
    for (const auto& n : part)
        if (n.g) {
            first = n.g;
            break;
        }
    if (!prev || !first || std::abs(*first - *prev) <= 4) return part;
    int k = static_cast<int>(py::round0((*prev - *first) / 7.0));
    return shift(part, 7 * k);
}

inline Line thin(const Line& notes) {
    Line out;
    for (const auto& n : notes) {
        if (!out.empty() && n.d < 1.0 && out.back().d < 1.0 && n.g) {
            out.back().d += n.d;
            continue;
        }
        out.push_back(n);
    }
    return out;
}

inline Line embellish(const Line& notes) {
    Line out;
    for (size_t i = 0; i < notes.size(); ++i) {
        const auto& n = notes[i];
        const MNote* nx = i + 1 < notes.size() ? &notes[i + 1] : nullptr;
        if (n.g && n.d >= 2.0 && nx && nx->g && *nx->g != *n.g) {
            out.push_back({n.t, n.d - 0.5, n.g});
            out.push_back({n.t + n.d - 0.5, 0.5, *n.g + (*nx->g > *n.g ? 1 : -1)});
        } else {
            out.push_back(n);
        }
    }
    return out;
}

inline void append_at(Line& out, const Line& part, double offset, double limit = 1e300) {
    for (const auto& n : part)
        if (offset + n.t < limit) out.push_back({offset + n.t, n.d, n.g});
}

}  // namespace pmg::compose::lines
