// Max-min decimation library — implementation.
//
// See panels/minmax_decimation.h for the contract (pure, display-only,
// ImGui/ImPlot-free). This translation unit holds every pure helper the
// ImPlot-aware wrapper in panels/spectral_plot.h delegates to: the visible
// subrange search, the chunked min/max envelope, the cache key check, the
// content stamp (displayFingerprint) and the multi-curve DecimationCacheSet.

#include "minmax_decimation.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace {

/// True when `c` already holds the decimation of exactly these inputs.
bool cacheMatches(const MinMaxDecimateCache& c, const double* xPtr,
                  const double* yPtr, size_t n, long dataVersion,
                  int pixelWidth, double visLo, double visHi) {
    return c.xSrc == xPtr && c.ySrc == yPtr && c.n == n &&
           c.dataVersion == dataVersion && c.pixelWidth == pixelWidth &&
           c.visLo == visLo && c.visHi == visHi;
}

/// First index whose value is on the visible side of `v` (ascending: x >= v;
/// descending: x <= v). Returns n when no index qualifies.
size_t firstReaching(const double* x, size_t n, double v, bool ascending) {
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
size_t lastBeyond(const double* x, size_t n, double v, bool ascending) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const bool ok = ascending ? (x[mid] <= v) : (x[mid] >= v);
        if (ok) lo = mid + 1; else hi = mid;
    }
    return lo;
}

/// Append points [lo, hi] verbatim (small-input passthrough).
void appendRange(const std::vector<double>& x, const std::vector<double>& y,
                 size_t lo, size_t hi, MinMaxDecimateCache& cache) {
    cache.outX.reserve(cache.outX.size() + (hi - lo + 1));
    cache.outY.reserve(cache.outY.size() + (hi - lo + 1));
    for (size_t i = lo; i <= hi; ++i) {
        cache.outX.push_back(x[i]);
        cache.outY.push_back(y[i]);
    }
}

/// Append the min/max envelope of [lo, hi] chunk by chunk (see file comment).
void appendChunked(const std::vector<double>& x, const std::vector<double>& y,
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

} // namespace

namespace minmaxdec {

void findSubrange(const double* x, size_t n, double visLo, double visHi,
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

const std::vector<double>& minMaxDecimate(const std::vector<double>& x,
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

long displayFingerprint(const std::vector<double>& y, long selectorBits) {
    const size_t n = y.size();
    unsigned long long h = static_cast<unsigned long long>(selectorBits) * 1099511628211ULL +
                           static_cast<unsigned long long>(n);
    if (n == 0) return static_cast<long>(h);
    const size_t step = n > 16 ? n / 16 : 1;
    for (size_t i = 0; i < n; i += step) {
        double v = y[i];
        unsigned long long bits = 0;
        std::memcpy(&bits, &v, sizeof(double));
        h = (h ^ bits) * 1099511628211ULL;
    }
    const double tail = y[n - 1];
    unsigned long long tailBits = 0;
    std::memcpy(&tailBits, &tail, sizeof(double));
    h = (h ^ tailBits) * 1099511628211ULL;
    return static_cast<long>(h);
}

} // namespace minmaxdec

const MinMaxDecimateCache& DecimationCacheSet::decimate(
    const std::string& key, const std::vector<double>& x,
    const std::vector<double>& y, int pixelWidth, double visLo, double visHi,
    long dataVersion) {
    MinMaxDecimateCache& cache = caches_[key];
    minmaxdec::minMaxDecimate(x, y, pixelWidth, visLo, visHi, dataVersion,
                              cache);
    return cache;
}

void DecimationCacheSet::prune(const std::set<std::string>& liveKeys) {
    for (auto it = caches_.begin(); it != caches_.end();) {
        if (liveKeys.find(it->first) == liveKeys.end())
            it = caches_.erase(it);
        else
            ++it;
    }
}

void DecimationCacheSet::pruneIndexed(size_t liveCount) {
    std::set<std::string> liveKeys;
    for (size_t i = 0; i < liveCount; ++i) liveKeys.insert(indexKey(i));
    prune(liveKeys);
}
