#pragma once

// Max-min decimation LIBRARY (article "Displaying Large Data Sets").
//
//   panels/minmax_decimation.h    — this file: declarations only
//   panels/minmax_decimation.cpp  — implementation
//
// PURE library: no ImGui/ImPlot includes, no globals, no I/O, so it compiles
// standalone (test_harness test21 builds header + .cpp with plain g++). The
// ImPlot-aware wrapper lives in panels/spectral_plot.h (`decimatePlotCurve` /
// `displayFingerprint`), which reads the plot's pixel width and visible X
// window and calls into this library.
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

#include <cstddef>
#include <map>
#include <set>
#include <string>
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

/// Index subrange [lo, hi] (inclusive, lo <= hi) of the points inside the
/// visible window [visLo, visHi]. X may be ascending OR descending. Falls back
/// to the whole array when the window holds no point (collapsed/not yet fitted
/// plot, non-monotonic X) so the caller always draws something.
void findSubrange(const double* x, size_t n, double visLo, double visHi,
                  size_t& lo, size_t& hi);

/// Decimate `y` (paired with `x`) over the visible window [visLo, visHi] to
/// ~4 points per pixel. Returns a reference to the cache's X output; the Y
/// output is `cache.outY` (same length). Pure: reads its inputs only.
const std::vector<double>& minMaxDecimate(const std::vector<double>& x,
                                          const std::vector<double>& y,
                                          int pixelWidth, double visLo,
                                          double visHi, long dataVersion,
                                          MinMaxDecimateCache& cache);

/// Cheap content stamp for the decimation cache: folds up to 16 evenly spaced
/// values of `y` plus the caller's selector bits into a long. A rebuilt display
/// buffer (dB / normalize / recompute) gets a fresh stamp; an untouched curve
/// keeps its cached decimation. O(1) — never scans the whole buffer.
long displayFingerprint(const std::vector<double>& y, long selectorBits = 0);

} // namespace minmaxdec

// The core entry point is used unqualified everywhere (panels + the g++ assert
// test) — the namespace only groups the helpers.
using minmaxdec::minMaxDecimate;

// Per-curve cache store for panels that draw SEVERAL curves in one plot
// (per-file spectra / transmittance, gathered comparator curves, ...). Replaces
// the hand-rolled `std::map<std::string, MinMaxDecimateCache>` + erase loop
// each panel used to keep: `decimate()` inserts or reuses the entry for a key,
// and `prune()` drops the entries whose curve is gone. Display-only, like the
// core.
class DecimationCacheSet {
public:
    /// Decimate `y` (paired with `x`) into the cache slot of `key`, creating it
    /// on first use. Same contract as minmaxdec::minMaxDecimate: the inputs are
    /// never mutated and the cached buffers are reused while every key field
    /// (source pointers, n, dataVersion, pixelWidth, visible window) matches.
    const MinMaxDecimateCache& decimate(const std::string& key,
                                        const std::vector<double>& x,
                                        const std::vector<double>& y,
                                        int pixelWidth, double visLo,
                                        double visHi, long dataVersion);

    /// Cached curves currently held (one per live key).
    size_t size() const { return caches_.size(); }
    bool empty() const { return caches_.empty(); }
    /// True when `key` already has a cache slot (valid before the first draw).
    bool contains(const std::string& key) const {
        return caches_.find(key) != caches_.end();
    }
    /// Drop every curve — use when the source data was rebuilt wholesale.
    void clear() { caches_.clear(); }

    /// Drop every curve whose key is not in `liveKeys` (call once per frame
    /// before drawing so the set is bounded by the curves on screen).
    void prune(const std::set<std::string>& liveKeys);

    /// Convenience overload: the live keys ARE the keys of an adjacent map
    /// (e.g. the per-file display buffers the caches mirror).
    template <typename Value>
    void prune(const std::map<std::string, Value>& liveByKey) {
        std::set<std::string> liveKeys;
        for (const auto& entry : liveByKey) liveKeys.insert(entry.first);
        prune(liveKeys);
    }

    /// Index-keyed curve lists (environment comparator gather): the live keys
    /// are indexKey(0) ... indexKey(liveCount - 1).
    void pruneIndexed(size_t liveCount);

    /// Key for the k-th curve of an index-ordered list ("0", "1", ...).
    static std::string indexKey(size_t index) { return std::to_string(index); }

private:
    std::map<std::string, MinMaxDecimateCache> caches_;
};
