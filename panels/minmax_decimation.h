#pragma once

// Draw-time max-min decimation core (article "Displaying Large Data Sets").
//
// PURE header: no ImGui/ImPlot includes, no globals, no I/O — it compiles
// standalone (test_harness test21 builds it with plain g++). The ImPlot-aware
// wrapper lives in spectral_plot.h (`decimatePlotCurve`), which reads the plot
// pixel width and the visible X window and calls this core.
//
// Contract: decimation is DISPLAY-ONLY. Neither input vector is ever mutated;
// the output lives in the caller's MinMaxDecimateCache and is returned by
// reference. Every full-resolution consumer (caches, computations, exports,
// the tracking cursor) keeps reading the source vectors.
//
// Algorithm: split the VISIBLE index subrange into `2 * pixelWidth` intervals,
// then, per chunk of ceil(subN / intervals) points, emit the chunk's minimum
// and maximum in ORIGINAL INDEX ORDER (whichever came first in the data is
// emitted first, so the polyline keeps its true shape). The first and last
// point of the subrange are always kept. Result: ~4 points per pixel, with the
// true envelopes preserved — a single-sample glitch survives as a 1-pixel
// spike, and Y AutoFit/RangeFit still sees the global extremes.

#include <algorithm>
#include <cstddef>
#include <vector>

// Cache + result buffer for one plotted curve. The fields double as the cache
// key: the decimation is recomputed only when one of them changes (source
// pointers, point count, caller-supplied data version, pixel width, or the
// visible X window), so zoom / resize / data change re-decimates exactly once
// while idle frames reuse the vectors.
struct MinMaxDecimateCache {
    const double* xSrc = nullptr;
    const double* ySrc = nullptr;
    size_t n = 0;
    long dataVersion = 0;
    int pixelWidth = 0;
    double visLo = 0.0;
    double visHi = 0.0;
    std::vector<double> outX;
    std::vector<double> outY;
};

namespace minmaxdec {

/// True when `c` already holds the decimation of exactly these inputs.
inline bool cacheMatches(const MinMaxDecimateCache& c, const double* xPtr,
                         const double* yPtr, size_t n, long dataVersion,
                         int pixelWidth, double visLo, double visHi) {
    return c.xSrc == xPtr && c.ySrc == yPtr && c.n == n &&
           c.dataVersion == dataVersion && c.pixelWidth == pixelWidth &&
           c.visLo == visLo && c.visHi == visHi;
}

/// First index whose value is on the visible side of `v` (ascending: x >= v;
/// descending: x <= v). Returns n when no index qualifies.
inline size_t firstReaching(const double* x, size_t n, double v, bool ascending) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const bool ok = ascending ? (x[mid] >= v) : (x[mid] <= v);
        if (ok) hi = mid; else lo = mid + 1;
    }
    return lo;
}

/// One past the last index whose value is on the visible side of `v`
/// (ascending: x <= v; descending: x >= v).
inline size_t lastBeyond(const double* x, size_t n, double v, bool ascending) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const bool ok = ascending ? (x[mid] <= v) : (x[mid] >= v);
        if (ok) lo = mid + 1; else hi = mid;
    }
    return lo;
}

/// Index subrange [lo, hi] (inclusive, lo <= hi) of the points inside the
/// visible window [visLo, visHi]. X may be ascending OR descending. Falls back
/// to the whole array when the window holds no point (collapsed/not yet fitted
/// plot, non-monotonic X) so the caller always draws something.
inline void findSubrange(const double* x, size_t n, double visLo, double visHi,
                         size_t& lo, size_t& hi) {
    lo = 0;
    hi = n - 1;
    if (n < 2) return;
    double a = visLo, b = visHi;
    if (a > b) std::swap(a, b);
    const bool ascending = x[n - 1] >= x[0];
    // Descending X enters the window at the HIGH bound and leaves at the LOW
    // one, so the two search keys swap.
    const double startV = ascending ? a : b;
    const double endV = ascending ? b : a;
    const size_t first = firstReaching(x, n, startV, ascending);
    const size_t endExcl = lastBeyond(x, n, endV, ascending);
    if (first < endExcl) {
        lo = first;
        hi = endExcl - 1;
    }
}

/// Append points [lo, hi] verbatim (small-input passthrough).
inline void appendRange(const std::vector<double>& x, const std::vector<double>& y,
                        size_t lo, size_t hi, MinMaxDecimateCache& cache) {
    cache.outX.reserve(cache.outX.size() + (hi - lo + 1));
    cache.outY.reserve(cache.outY.size() + (hi - lo + 1));
    for (size_t i = lo; i <= hi; ++i) {
        cache.outX.push_back(x[i]);
        cache.outY.push_back(y[i]);
    }
}

/// Append the min/max envelope of [lo, hi] chunk by chunk (see file comment).
inline void appendChunked(const std::vector<double>& x, const std::vector<double>& y,
                          size_t lo, size_t hi, size_t subN, size_t intervals,
                          MinMaxDecimateCache& cache) {
    const size_t chunk = (subN + intervals - 1) / intervals;   // ceil
    cache.outX.reserve(2 * intervals + 2);
    cache.outY.reserve(2 * intervals + 2);
    cache.outX.push_back(x[lo]);            // always keep the first point
    cache.outY.push_back(y[lo]);
    size_t lastEmitted = lo;
    size_t i = lo + 1;
    while (i <= hi) {
        const size_t end = std::min(i + chunk - 1, hi);   // short final chunk OK
        size_t iMin = i, iMax = i;
        for (size_t j = i + 1; j <= end; ++j) {
            if (y[j] < y[iMin]) iMin = j;
            if (y[j] > y[iMax]) iMax = j;
        }
        const size_t firstIdx = std::min(iMin, iMax);   // original index order
        const size_t secondIdx = std::max(iMin, iMax);
        cache.outX.push_back(x[firstIdx]);
        cache.outY.push_back(y[firstIdx]);
        lastEmitted = firstIdx;
        if (secondIdx != firstIdx) {
            cache.outX.push_back(x[secondIdx]);
            cache.outY.push_back(y[secondIdx]);
            lastEmitted = secondIdx;
        }
        if (end >= hi) break;
        i = end + 1;
    }
    if (lastEmitted != hi) {                // always keep the last point
        cache.outX.push_back(x[hi]);
        cache.outY.push_back(y[hi]);
    }
}

/// Decimate `y` (paired with `x`) over the visible window [visLo, visHi] to
/// ~4 points per pixel. Returns a reference to the cache's X output; the Y
/// output is `cache.outY` (same length). Pure: reads its inputs only.
inline const std::vector<double>& minMaxDecimate(const std::vector<double>& x,
                                                 const std::vector<double>& y,
                                                 int pixelWidth, double visLo,
                                                 double visHi, long dataVersion,
                                                 MinMaxDecimateCache& cache) {
    const size_t n = std::min(x.size(), y.size());
    if (cacheMatches(cache, x.data(), y.data(), n, dataVersion, pixelWidth,
                     visLo, visHi))
        return cache.outX;
    cache.xSrc = x.data();
    cache.ySrc = y.data();
    cache.n = n;
    cache.dataVersion = dataVersion;
    cache.pixelWidth = pixelWidth;
    cache.visLo = visLo;
    cache.visHi = visHi;
    cache.outX.clear();
    cache.outY.clear();
    if (n == 0) return cache.outX;
    const size_t intervals = static_cast<size_t>(std::max(2 * pixelWidth, 1));
    size_t lo = 0, hi = 0;
    findSubrange(x.data(), n, visLo, visHi, lo, hi);
    const size_t subN = hi - lo + 1;
    // Fewer points than the output budget (or a tiny array): exact copy.
    if (subN <= 2 * intervals || subN < 4)
        appendRange(x, y, lo, hi, cache);
    else
        appendChunked(x, y, lo, hi, subN, intervals, cache);
    return cache.outX;
}

} // namespace minmaxdec

// The core entry point is used unqualified everywhere (panels + the g++ assert
// test) — the namespace only groups the helpers.
using minmaxdec::minMaxDecimate;
