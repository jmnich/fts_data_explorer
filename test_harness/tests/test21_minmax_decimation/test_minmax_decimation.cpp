// Max-min decimation LIBRARY contract check (panels/minmax_decimation.{h,cpp}).
// PURE library, no ImGui/ImPlot: builds with plain g++. The runner compiles
// this file together with panels/minmax_decimation.cpp and executes the binary
// from its per-test workdir.
//
// Covers: single-spike preservation, solid min/max band on a high-frequency
// sine, original-index emission order, output-count budget, short final chunk,
// small-input passthrough, empty / 1-point inputs, ascending + descending X
// subrange location, the single-cache contract (reuse without recompute +
// invalidation on every key field), the multi-curve DecimationCacheSet
// (independent per-key caches, warm reuse, every prune flavour), and the
// content stamp (displayFingerprint).
#include "minmax_decimation.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <vector>

static int g_checks = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            std::printf("FAILED %s:%d  %s\n", __FILE__, __LINE__, #cond);    \
            std::exit(1);                                                    \
        }                                                                    \
    } while (0)

namespace {

std::vector<double> ascendingX(size_t n, double step = 1.0) {
    std::vector<double> x(n);
    for (size_t i = 0; i < n; ++i) x[i] = static_cast<double>(i) * step;
    return x;
}

/// True when the (x, y) output is index-ordered (uses the ascending X ramp).
bool isIndexOrdered(const std::vector<double>& outX) {
    for (size_t i = 1; i < outX.size(); ++i)
        if (outX[i] <= outX[i - 1]) return false;
    return true;
}

// ── 1. A single-sample glitch survives as a 1-pixel spike ───────────────────
void testSingleSpike() {
    const size_t n = 200000;
    std::vector<double> x = ascendingX(n);
    std::vector<double> y(n, 1.0);
    const size_t spike = 123456;
    const double spikeVal = 1000.0;
    y[spike] = spikeVal;

    MinMaxDecimateCache cache;
    const int px = 400;                     // intervals = 800
    const std::vector<double>& outX =
        minMaxDecimate(x, y, px, x.front(), x.back(), 1, cache);
    const std::vector<double>& outY = cache.outY;
    CHECK(outX.size() == outY.size());
    // The spike is present and is the global maximum of the drawn curve.
    CHECK(*std::max_element(outY.begin(), outY.end()) == spikeVal);
    // ... and it is drawn at (essentially) the spike's own X position.
    const size_t at = static_cast<size_t>(
        std::max_element(outY.begin(), outY.end()) - outY.begin());
    CHECK(std::fabs(outX[at] - static_cast<double>(spike)) < 2.0 * (static_cast<double>(n) / 800.0));
    // Baseline still there, and the output is far smaller than the input.
    CHECK(outY[0] == 1.0);
    CHECK(outY.back() == 1.0);
    CHECK(outY.size() < 4 * static_cast<size_t>(px) + 8);
}

// ── 2. High-frequency sine -> solid band: per-chunk min/max == data extremes ─
void testHighFrequencyBand() {
    const size_t n = 40000;
    const int px = 200;                     // intervals = 400
    const size_t intervals = static_cast<size_t>(2 * px);
    std::vector<double> x = ascendingX(n);
    std::vector<double> y(n);
    for (size_t i = 0; i < n; ++i)
        y[i] = std::sin(static_cast<double>(i) * 0.9);   // ~7 samples/period

    MinMaxDecimateCache cache;
    minMaxDecimate(x, y, px, x.front(), x.back(), 7, cache);
    CHECK(cache.outY.size() >= intervals);              // the band is solid
    // Every emitted point IS a data point (no interpolation, no averaging).
    for (double v : cache.outY) CHECK(std::fabs(v) <= 1.0 + 1e-12);
    // The envelope is not attenuated: near-full +-1 excursions survive.
    CHECK(*std::max_element(cache.outY.begin(), cache.outY.end()) > 0.995);
    CHECK(*std::min_element(cache.outY.begin(), cache.outY.end()) < -0.995);

    // Per-chunk cross-check: for each output pair (or single) the emitted Y
    // must equal the true min/max of the data indices the pair came from,
    // i.e. re-deriving the chunk size from the algorithm reproduces them.
    const size_t chunk = (n + intervals - 1) / intervals;
    size_t i = 1;                                       // first chunk starts at 1
    size_t k = 1;                                       // out[0] is the first point
    while (i < n && k + 1 < cache.outY.size()) {
        const size_t end = std::min(i + chunk - 1, n - 1);
        double lo = y[i], hi = y[i];
        for (size_t j = i + 1; j <= end; ++j) {
            lo = std::min(lo, y[j]);
            hi = std::max(hi, y[j]);
        }
        const double a = cache.outY[k];
        const double b = (k + 1 < cache.outY.size()) ? cache.outY[k + 1] : a;
        CHECK(a == lo || a == hi);
        CHECK(b == lo || b == hi);
        k += 2;
        if (end >= n - 1) break;
        i = end + 1;
    }
}

// ── 3. Min/max emitted in ORIGINAL INDEX ORDER ──────────────────────────────
void testIndexOrder() {
    // Rising ramp: time (index) order == value order.
    {
        const size_t n = 10000;
        std::vector<double> x = ascendingX(n);
        std::vector<double> y(n);
        for (size_t i = 0; i < n; ++i) y[i] = static_cast<double>(i);
        MinMaxDecimateCache cache;
        minMaxDecimate(x, y, 100, x.front(), x.back(), 3, cache);
        CHECK(isIndexOrdered(cache.outX));
        // Rising: every pair is (min, max) -> strictly increasing values.
        for (size_t i = 1; i < cache.outY.size(); ++i)
            CHECK(cache.outY[i] > cache.outY[i - 1]);
    }
    // Falling ramp: the SAME rising+falling rule still emits the earlier index
    // first, so each pair is (max, min) -> the values stay index-ordered too.
    {
        const size_t n = 10000;
        std::vector<double> x = ascendingX(n);
        std::vector<double> y(n);
        for (size_t i = 0; i < n; ++i) y[i] = -static_cast<double>(i);
        MinMaxDecimateCache cache;
        minMaxDecimate(x, y, 100, x.front(), x.back(), 3, cache);
        CHECK(isIndexOrdered(cache.outX));
        for (size_t i = 1; i < cache.outY.size(); ++i)
            CHECK(cache.outY[i] < cache.outY[i - 1]);
    }
    // Alternating data: X still strictly increasing (original index order).
    {
        const size_t n = 9999;
        std::vector<double> x = ascendingX(n);
        std::vector<double> y(n);
        for (size_t i = 0; i < n; ++i) y[i] = (i % 2 == 0) ? 1.0 : -1.0;
        MinMaxDecimateCache cache;
        minMaxDecimate(x, y, 50, x.front(), x.back(), 3, cache);
        CHECK(isIndexOrdered(cache.outX));
    }
}

// ── 4. Output-count budget (+ short final chunk) ────────────────────────────
void testOutputBudget() {
    const size_t n = 100003;                // deliberately not a multiple
    std::vector<double> x = ascendingX(n);
    std::vector<double> y(n);
    for (size_t i = 0; i < n; ++i) y[i] = std::cos(static_cast<double>(i) * 0.05);
    const int px = 320;                     // intervals = 640
    const size_t intervals = static_cast<size_t>(2 * px);
    MinMaxDecimateCache cache;
    minMaxDecimate(x, y, px, x.front(), x.back(), 11, cache);
    // ~2 points per interval (+ first point + a possible trailing endpoint)
    CHECK(cache.outX.size() >= intervals);
    CHECK(cache.outX.size() <= 2 * intervals + 2);
    CHECK(cache.outY.size() == cache.outX.size());
    // Endpoints are always kept.
    CHECK(cache.outX.front() == x.front());
    CHECK(cache.outY.front() == y.front());
    CHECK(cache.outX.back() == x.back());
    CHECK(cache.outY.back() == y.back());
}

// ── 5. Small inputs: exact passthrough copy ─────────────────────────────────
void testPassthrough() {
    // n <= intervals -> identical copy (every point, same order).
    {
        const size_t n = 50;
        std::vector<double> x = ascendingX(n), y(n);
        for (size_t i = 0; i < n; ++i) y[i] = std::sin(static_cast<double>(i));
        MinMaxDecimateCache cache;
        minMaxDecimate(x, y, 100, x.front(), x.back(), 5, cache);
        CHECK(cache.outX == x);
        CHECK(cache.outY == y);
    }
    // intervals < subN <= 2*intervals -> still a verbatim copy.
    {
        const size_t n = 300;
        std::vector<double> x = ascendingX(n), y(n);
        for (size_t i = 0; i < n; ++i) y[i] = static_cast<double>(i % 17);
        MinMaxDecimateCache cache;
        minMaxDecimate(x, y, 100, x.front(), x.back(), 5, cache);   // 2*intervals = 400
        CHECK(cache.outX == x);
        CHECK(cache.outY == y);
    }
}

// ── 6. Empty and 1-point inputs ─────────────────────────────────────────────
void testDegenerate() {
    MinMaxDecimateCache cache;
    const std::vector<double> ex, ey;
    minMaxDecimate(ex, ey, 200, 0.0, 1.0, 1, cache);
    CHECK(cache.outX.empty());
    CHECK(cache.outY.empty());
    CHECK(cache.n == 0);
    CHECK(cache.pixelWidth == 200);          // key fields still stamped

    std::vector<double> x1 = {4.0}, y1 = {2.5};
    minMaxDecimate(x1, y1, 200, 0.0, 10.0, 2, cache);
    CHECK(cache.outX.size() == 1);
    CHECK(cache.outY.size() == 1);
    CHECK(cache.outX[0] == 4.0);
    CHECK(cache.outY[0] == 2.5);

    // Mismatched sizes: n = min(x, y) — never reads past either vector.
    std::vector<double> x2 = ascendingX(10), y2 = {1, 2, 3};
    minMaxDecimate(x2, y2, 100, 0.0, 9.0, 3, cache);
    CHECK(cache.n == 3);
    CHECK(cache.outY.size() == 3);
}

// ── 7. Zoomed subrange + descending X subrange logic ───────────────────────
void testSubrange() {
    // Ascending: visible window selects exactly the inner points.
    {
        std::vector<double> x = ascendingX(1000);
        size_t lo = 0, hi = 0;
        minmaxdec::findSubrange(x.data(), x.size(), 100.0, 199.0, lo, hi);
        CHECK(lo == 100);
        CHECK(hi == 199);
    }
    // Descending X (env um axis): same window, mirrored indices.
    {
        std::vector<double> x(1000);
        for (size_t i = 0; i < 1000; ++i) x[i] = 999.0 - static_cast<double>(i);
        size_t lo = 0, hi = 0;
        minmaxdec::findSubrange(x.data(), x.size(), 100.0, 199.0, lo, hi);
        CHECK(lo == 800);                    // x[800] == 199
        CHECK(hi == 899);                    // x[899] == 100
        CHECK(x[lo] == 199.0 && x[hi] == 100.0);
    }
    // Descending full decimation still respects the visible window.
    {
        std::vector<double> x(50000);
        for (size_t i = 0; i < 50000; ++i) x[i] = 50000.0 - static_cast<double>(i);
        std::vector<double> y(50000);
        for (size_t i = 0; i < 50000; ++i) y[i] = (i % 2 == 0) ? 1.0 : -1.0;
        y[1000] = 500.0;                     // outside the window below
        MinMaxDecimateCache cache;
        // Value window [10000, 11000] -> indices 39000..40000 (x is descending),
        // so the glitch at index 1000 (x = 49000) must NOT appear.
        minMaxDecimate(x, y, 100, 10000.0, 11000.0, 9, cache);
        CHECK(isIndexOrdered(cache.outX) == false);   // descending X
        CHECK(*std::max_element(cache.outY.begin(), cache.outY.end()) == 1.0);
        CHECK(cache.outX.front() == 11000.0);         // x[39000]
        CHECK(cache.outX.back() == 10000.0);          // x[40000]
        CHECK(cache.outX.size() >= 200);
    }
    // A window holding no point falls back to the whole array (never empty).
    {
        std::vector<double> x = ascendingX(5000), y(5000, 3.0);
        MinMaxDecimateCache cache;
        minMaxDecimate(x, y, 100, -1e9, -1e8, 4, cache);
        CHECK(!cache.outX.empty());
        CHECK(cache.outX.front() == x.front());
        CHECK(cache.outX.back() == x.back());
    }
    // Inverted window (dropped/panned limits) is normalized, not fatal.
    {
        std::vector<double> x = ascendingX(5000), y(5000, 1.0);
        MinMaxDecimateCache cache;
        minMaxDecimate(x, y, 100, 4000.0, 3000.0, 5, cache);
        CHECK(cache.outX.front() == 3000.0);
        CHECK(cache.outX.back() == 4000.0);
    }
}

// ── 8. Cache reuse + invalidation on every key field ───────────────────────
void testCache() {
    const size_t n = 20000;
    std::vector<double> x = ascendingX(n), y(n);
    for (size_t i = 0; i < n; ++i) y[i] = std::sin(static_cast<double>(i) * 0.01);
    const std::vector<double> pristine = y;

    MinMaxDecimateCache cache;
    minMaxDecimate(x, y, 300, x.front(), x.back(), 1, cache);
    const std::vector<double> firstX = cache.outX;
    const std::vector<double> firstY = cache.outY;
    const double* buf = cache.outY.data();
    CHECK(!firstY.empty());

    // Same inputs -> the cached vectors are served as-is (no recompute). The
    // proof: poison the SOURCE data without touching any key field (the source
    // pointers are unchanged) and confirm the output does not move.
    std::fill(y.begin(), y.end(), -99.0);
    minMaxDecimate(x, y, 300, x.front(), x.back(), 1, cache);
    CHECK(cache.outY.data() == buf);
    CHECK(cache.outY == firstY);
    CHECK(cache.outX == firstX);
    y = pristine;

    // Invalidation: dataVersion.
    minMaxDecimate(x, y, 300, x.front(), x.back(), 2, cache);
    CHECK(cache.dataVersion == 2);
    CHECK(cache.outY == firstY);              // same content, recomputed
    // Invalidation: pixelWidth (a coarser pixel grid re-chunks).
    minMaxDecimate(x, y, 1000, x.front(), x.back(), 2, cache);
    CHECK(cache.pixelWidth == 1000);
    CHECK(cache.outX.size() != firstX.size());
    const size_t wideCount = cache.outX.size();
    // Invalidation: visible range — lo, then hi, independently.
    minMaxDecimate(x, y, 1000, 5000.0, x.back(), 2, cache);
    CHECK(cache.visLo == 5000.0);
    CHECK(cache.outX.front() == 5000.0);
    minMaxDecimate(x, y, 1000, 5000.0, 15000.0, 2, cache);
    CHECK(cache.visHi == 15000.0);
    CHECK(cache.outX.back() == 15000.0);
    CHECK(cache.outX.size() < wideCount);
    // Invalidation: n / source pointers (a different vector of a different
    // length re-stamps both, so a heap-reused address cannot serve stale data).
    std::vector<double> shortX = ascendingX(10000), shortY(10000, 2.0);
    minMaxDecimate(shortX, shortY, 1000, 0.0, 9999.0, 2, cache);
    CHECK(cache.n == 10000);
    CHECK(cache.xSrc == shortX.data());
    CHECK(cache.ySrc == shortY.data());
}

// ── 9. DecimationCacheSet: one independent cache per curve key ──────────────
void testCacheSetCurves() {
    const size_t n = 5000;
    std::vector<double> x = ascendingX(n), ya(n), yb(n);
    for (size_t i = 0; i < n; ++i) {
        ya[i] = std::sin(static_cast<double>(i) * 0.02);
        yb[i] = std::cos(static_cast<double>(i) * 0.02) * 10.0;
    }
    const std::vector<double> aSrc = ya;

    DecimationCacheSet set;
    CHECK(set.empty());
    // First key: created on demand.
    const MinMaxDecimateCache& cacheA =
        set.decimate("fileA", x, ya, 200, x.front(), x.back(), 1);
    CHECK(set.size() == 1);
    CHECK(set.contains("fileA"));
    CHECK(!cacheA.outY.empty());
    CHECK(*std::max_element(cacheA.outY.begin(), cacheA.outY.end()) <= 1.0);
    const std::vector<double> aOutY = cacheA.outY;
    const double* aBuf = cacheA.outY.data();

    // Second key: a separate cache (never aliases the first curve's buffers).
    const MinMaxDecimateCache& cacheB =
        set.decimate("fileB", x, yb, 200, x.front(), x.back(), 1);
    CHECK(set.size() == 2);
    CHECK(set.contains("fileB"));
    CHECK(&cacheB != &cacheA);
    CHECK(cacheB.outY != aOutY);
    CHECK(*std::max_element(cacheB.outY.begin(), cacheB.outY.end()) > 5.0);

    // Cache reuse: the same key + the same inputs serve the warm buffers with
    // NO recompute — proven by poisoning the source while the key is unchanged.
    std::fill(ya.begin(), ya.end(), -99.0);
    const MinMaxDecimateCache& warm =
        set.decimate("fileA", x, ya, 200, x.front(), x.back(), 1);
    CHECK(warm.outY.data() == aBuf);
    CHECK(warm.outY == aOutY);
    // A fresh dataVersion re-decimates (and now sees the poisoned source).
    const MinMaxDecimateCache& fresh =
        set.decimate("fileA", x, ya, 200, x.front(), x.back(), 2);
    CHECK(fresh.dataVersion == 2);
    CHECK(fresh.outY.front() == -99.0);
    ya = aSrc;
}

// ── 10. DecimationCacheSet::prune / pruneIndexed / clear ────────────────────
void testCacheSetPrune() {
    const size_t n = 5000;
    std::vector<double> x = ascendingX(n), y(n);
    for (size_t i = 0; i < n; ++i) y[i] = std::sin(static_cast<double>(i) * 0.02);

    // prune(liveKeys): stale keys go, live keys keep their warm cache.
    DecimationCacheSet set;
    set.decimate("fileB", x, y, 200, x.front(), x.back(), 1);
    const double* bBuf = set.decimate("fileD", x, y, 200, x.front(), x.back(), 1)
                             .outY.data();
    std::set<std::string> live{"fileB", "fileD"};
    set.prune(live);
    CHECK(set.size() == 2);                    // nothing stale yet
    set.decimate("fileA", x, y, 200, x.front(), x.back(), 1);
    set.prune(live);                           // "fileA" is not live -> dropped
    CHECK(set.size() == 2);
    CHECK(!set.contains("fileA"));
    CHECK(set.contains("fileB") && set.contains("fileD"));
    // fileD's cache survived the prune (same buffers, no recompute).
    CHECK(set.decimate("fileD", x, y, 200, x.front(), x.back(), 1).outY.data() ==
          bBuf);

    // prune(liveByKey): the live keys are the keys of an adjacent map (the
    // per-file display buffers panels keep next to the caches).
    std::map<std::string, std::vector<double>> display{{"fileB", y}, {"fileC", y}};
    set.decimate("fileC", x, y, 200, x.front(), x.back(), 1);
    CHECK(set.size() == 3);
    display.erase("fileC");
    set.prune(display);
    CHECK(set.size() == 1);
    CHECK(set.contains("fileB"));
    CHECK(!set.contains("fileC"));

    // Index-keyed lists (environment gather): pruneIndexed keeps 0..count-1.
    DecimationCacheSet indexed;
    for (size_t k = 0; k < 3; ++k)
        indexed.decimate(DecimationCacheSet::indexKey(k), x, y, 200, x.front(),
                         x.back(), 1);
    CHECK(indexed.size() == 3);
    indexed.pruneIndexed(2);
    CHECK(indexed.size() == 2);
    CHECK(indexed.contains(DecimationCacheSet::indexKey(1)));
    CHECK(!indexed.contains(DecimationCacheSet::indexKey(2)));
    indexed.clear();
    CHECK(indexed.empty());
}

// ── 11. displayFingerprint (content stamp, library side) ────────────────────
void testFingerprint() {
    const std::vector<double> base = {1.0, 2.0, 3.0};
    std::vector<double> other = base;
    other[1] = 2.5;
    CHECK(minmaxdec::displayFingerprint(base) ==
          minmaxdec::displayFingerprint(base));
    CHECK(minmaxdec::displayFingerprint(base) !=
          minmaxdec::displayFingerprint(other));
    CHECK(minmaxdec::displayFingerprint(base) !=
          minmaxdec::displayFingerprint(base, 1));       // selector bits fold in
    CHECK(minmaxdec::displayFingerprint({}) !=
          minmaxdec::displayFingerprint({}, 1));         // empty still stamps
}

} // namespace

int main() {
    testSingleSpike();
    testHighFrequencyBand();
    testIndexOrder();
    testOutputBudget();
    testPassthrough();
    testDegenerate();
    testSubrange();
    testCache();
    testCacheSetCurves();
    testCacheSetPrune();
    testFingerprint();
    std::printf("minMaxDecimate: all %d checks passed\n", g_checks);
    return 0;
}
