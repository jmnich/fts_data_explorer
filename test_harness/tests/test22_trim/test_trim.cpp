// Interferogram trimming LIBRARY contract check
// (workspace/interferogram_trim.{h,cpp}).
// PURE library, no ImGui/ImPlot/FFTW: builds with plain g++ against the repo
// root + workspace include paths. The runner compiles this file together with
// workspace/interferogram_trim.cpp and executes the binary from its per-test
// workdir.
//
// Covers: the identity predicate (disabled / windowPercent >= 100), the
// computeTrimRange window math for both centers (Mid matrix incl. asymmetric
// shares, Max with a known peak and both edge clamps, w = 0 => count >= 1,
// n = 0), trimPeakIndex, applyTrim (same range on every channel, opdAxis only
// when non-empty, metadata untouched, identity returns the input unchanged),
// applyTrimRange, the RAGGED-channel clamp (a non-empty channel shorter than
// the window — e.g. an opdAxis shorter than the detectors — yields every
// non-empty channel at one identical, clamped length; empty channels stay
// empty), trimToJson/trimFromJson round-trip + garbage-in defaults + percentage
// clamping, and the center name vocabulary.
#include "interferogram_trim.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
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

InterferogramTrim makeTrim(int center, float windowPercent, float asymPercent) {
    InterferogramTrim t;
    t.enabled = true;
    t.center = center;
    t.windowPercent = windowPercent;
    t.asymPercent = asymPercent;
    return t;
}

// A full-length InterferogramData: ref/prim ramps plus (optionally) an OPD axis.
InterferogramData makeData(size_t n, bool withOpd) {
    InterferogramData d;
    d.metadata = "meta-text";
    for (size_t i = 0; i < n; ++i) {
        d.referenceDetector.push_back(static_cast<double>(i));
        d.primaryDetector.push_back(1000.0 + static_cast<double>(i));
        if (withOpd) d.opdAxis.push_back(0.5 * static_cast<double>(i));
    }
    return d;
}

// ── 1. identity predicate ───────────────────────────────────────────────────
void testIdentityPredicate() {
    InterferogramTrim off;                       // default: disabled
    CHECK(!off.enabled);
    CHECK(trimIsIdentity(off));

    InterferogramTrim full = makeTrim(kTrimCenterMid, 100.0f, 50.0f);
    CHECK(trimIsIdentity(full));                 // 100 % == the whole member

    // Above 100 % also normalizes to the identity (clamped upstream).
    CHECK(trimIsIdentity(makeTrim(kTrimCenterMax, 140.0f, 10.0f)));

    CHECK(!trimIsIdentity(makeTrim(kTrimCenterMid, 99.0f, 50.0f)));
    CHECK(!trimIsIdentity(makeTrim(kTrimCenterMax, 0.0f, 0.0f)));
    // Disabled always wins, whatever the numbers say.
    InterferogramTrim offOdd;
    offOdd.enabled = false;
    offOdd.windowPercent = 10.0f;
    CHECK(trimIsIdentity(offOdd));
}

// ── 2. computeTrimRange: Mid center ─────────────────────────────────────────
void testRangeMid() {
    const size_t n = 101;
    const std::size_t mid = (n - 1) / 2;         // 50

    // 50 % window, symmetric: count = llround(101*0.5) = 51, left = 26.
    TrimIndexRange r = computeTrimRange(n, 0, makeTrim(kTrimCenterMid, 50.0f, 50.0f));
    CHECK(r.count == 51);
    CHECK(r.first == 24);                        // 50 - 26
    CHECK(r.first + r.count <= n);
    CHECK(r.first <= mid && mid < r.first + r.count);   // window holds the center

    // 50 % window, 20 % left / 80 % right: count = 51, left = llround(51*0.2) = 10.
    r = computeTrimRange(n, 0, makeTrim(kTrimCenterMid, 50.0f, 20.0f));
    CHECK(r.count == 51);
    CHECK(r.first == 40);                        // 50 - 10
    CHECK(r.first + r.count <= n);

    // 100 % window is the identity: [0, n).
    r = computeTrimRange(n, 0, makeTrim(kTrimCenterMid, 100.0f, 50.0f));
    CHECK(r.first == 0 && r.count == n);

    // Mid ignores peakIdx entirely (only Max uses it).
    TrimIndexRange withPeak = computeTrimRange(n, 5, makeTrim(kTrimCenterMid, 50.0f, 50.0f));
    CHECK(withPeak.first == 24 && withPeak.count == 51);

    // asymmetric share is clamped: 0 % left => the window starts AT the center.
    r = computeTrimRange(n, 0, makeTrim(kTrimCenterMid, 50.0f, 0.0f));
    CHECK(r.count == 51);
    CHECK(r.first == mid);
    // 100 % left => the window ENDS at the center (clamped to the start).
    r = computeTrimRange(n, 0, makeTrim(kTrimCenterMid, 50.0f, 100.0f));
    CHECK(r.count == 51);
    CHECK(r.first == 0);
    CHECK(r.first + r.count <= n);

    // n == 0 has no window at all.
    r = computeTrimRange(0, 0, makeTrim(kTrimCenterMid, 50.0f, 50.0f));
    CHECK(r.first == 0 && r.count == 0);

    // An actual identity trim reports the whole member on every n.
    for (size_t k = 1; k < 8; ++k)
        CHECK(computeTrimRange(k, 0, InterferogramTrim{}).count == k);
}

// ── 3. computeTrimRange: Max center (known peak + both edge clamps) ─────────
void testRangeMax() {
    const size_t n = 101;
    const size_t peak = 90;
    const std::size_t count = 51;                 // llround(101*0.5)
    const std::size_t left = 26;                  // llround(51*0.5)

    // Interior-ish peak that still needs the right-edge clamp:
    // first = 90-26 = 64, 64+51 > 101 => first = 101-51 = 50.
    TrimIndexRange r = computeTrimRange(n, peak, makeTrim(kTrimCenterMax, 50.0f, 50.0f));
    CHECK(r.count == count);
    CHECK(r.first == n - count);
    CHECK(r.first + r.count <= n);
    CHECK(r.first <= peak && peak < r.first + r.count);   // the peak stays inside

    // Left-edge clamp: a peak closer to the start than `left`.
    r = computeTrimRange(n, 5, makeTrim(kTrimCenterMax, 50.0f, 50.0f));
    CHECK(r.count == count);
    CHECK(r.first == 0);
    CHECK(r.first <= 5 && 5 < r.first + r.count);

    // Unclamped interior window: peak = 50 => first = 50 - 26 = 24.
    r = computeTrimRange(n, 50, makeTrim(kTrimCenterMax, 50.0f, 50.0f));
    CHECK(r.first == 50 - left && r.count == count);

    // A peak index past the end is clamped to n-1 before the math.
    r = computeTrimRange(n, 500, makeTrim(kTrimCenterMax, 50.0f, 50.0f));
    CHECK(r.first == n - count && r.count == count);

    // Smaller window keeps the peak centred without touching the edges:
    // count = llround(101*0.2) = 20, left = 10, first = 60-10 = 50.
    r = computeTrimRange(n, 60, makeTrim(kTrimCenterMax, 20.0f, 50.0f));
    CHECK(r.count == 20);
    CHECK(r.first == 50);

    // w = 0 still yields one sample, and it is a valid index.
    for (int c : {kTrimCenterMid, kTrimCenterMax}) {
        r = computeTrimRange(n, peak, makeTrim(c, 0.0f, 50.0f));
        CHECK(r.count >= 1);
        CHECK(r.count == 1);
        CHECK(r.first < n);
        CHECK(r.first + r.count <= n);
    }
}

// ── 4. trimPeakIndex ────────────────────────────────────────────────────────
void testPeakIndex() {
    CHECK(trimPeakIndex({1.0, -5.0, 3.0, 7.0, 2.0}) == 3);
    CHECK(trimPeakIndex({-9.0, -3.0, -5.0}) == 1);      // negatives: max is -3
    CHECK(trimPeakIndex({1.0, 5.0, 5.0}) == 1);         // tie -> first maximum
    CHECK(trimPeakIndex({42.0}) == 0);
    CHECK(trimPeakIndex({}) == 0);                      // empty -> safe default
    // The value at the returned index really is the maximum.
    const std::vector<double> v = {0.1, 0.9, 0.4, 0.9, 0.2};
    const std::size_t idx = trimPeakIndex(v);
    CHECK(idx < v.size());
    CHECK(v[idx] == *std::max_element(v.begin(), v.end()));
}

// ── 5. applyTrim / applyTrimRange ───────────────────────────────────────────
void testApplyTrim() {
    const size_t n = 101;
    const InterferogramTrim t = makeTrim(kTrimCenterMid, 50.0f, 50.0f);
    const TrimIndexRange r = computeTrimRange(n, 0, t);
    CHECK(r.first == 24 && r.count == 51);

    // Reference + primary are sliced with the SAME range; metadata is untouched.
    {
        const InterferogramData src = makeData(n, false);
        const InterferogramData out = applyTrim(src, t);
        CHECK(out.referenceDetector.size() == r.count);
        CHECK(out.primaryDetector.size() == r.count);
        CHECK(out.opdAxis.empty());                     // empty stays empty
        CHECK(out.metadata == src.metadata);
        CHECK(out.referenceDetector.front() == src.referenceDetector[r.first]);
        CHECK(out.referenceDetector.back() ==
              src.referenceDetector[r.first + r.count - 1]);
        CHECK(out.primaryDetector.front() == src.primaryDetector[r.first]);
        CHECK(out.primaryDetector.back() ==
              src.primaryDetector[r.first + r.count - 1]);
        CHECK(out.dataSize() == r.count);
        CHECK(src.referenceDetector.size() == n);       // source never mutated
    }
    // A non-empty OPD axis is sliced with the same range.
    {
        const InterferogramData src = makeData(n, true);
        const InterferogramData out = applyTrim(src, t);
        CHECK(out.opdAxis.size() == r.count);
        CHECK(out.opdAxis.front() == src.opdAxis[r.first]);
        CHECK(out.opdAxis.back() == src.opdAxis[r.first + r.count - 1]);
        CHECK(out.referenceDetector.size() == out.primaryDetector.size());
        CHECK(out.opdAxis.size() == out.referenceDetector.size());
    }
    // Max center uses the detected peak; every channel is the same length.
    {
        const InterferogramData src = makeData(n, true);
        const std::size_t peak = trimPeakIndex(src.primaryDetector);
        const InterferogramTrim mt = makeTrim(kTrimCenterMax, 40.0f, 50.0f);
        const TrimIndexRange mr = computeTrimRange(n, peak, mt);
        const InterferogramData out = applyTrim(src, mt);
        CHECK(out.referenceDetector.size() == mr.count);
        CHECK(out.primaryDetector.size() == mr.count);
        CHECK(out.opdAxis.size() == mr.count);
        CHECK(out.primaryDetector.front() == src.primaryDetector[mr.first]);
    }
    // Identity (disabled) returns the input unchanged.
    {
        const InterferogramData src = makeData(n, true);
        const InterferogramData out = applyTrim(src, InterferogramTrim{});
        CHECK(out.referenceDetector == src.referenceDetector);
        CHECK(out.primaryDetector == src.primaryDetector);
        CHECK(out.opdAxis == src.opdAxis);
        CHECK(out.metadata == src.metadata);
    }
    // Identity (windowPercent 100, still ENABLED) is the identity too.
    {
        const InterferogramData src = makeData(n, true);
        const InterferogramData out = applyTrim(src, makeTrim(kTrimCenterMax, 100.0f, 10.0f));
        CHECK(out.referenceDetector == src.referenceDetector);
        CHECK(out.primaryDetector == src.primaryDetector);
        CHECK(out.opdAxis == src.opdAxis);
        CHECK(out.metadata == src.metadata);
    }
    // applyTrimRange is the raw slicing primitive.
    {
        const InterferogramData src = makeData(n, true);
        const InterferogramData out = applyTrimRange(src, TrimIndexRange{10, 5});
        CHECK(out.referenceDetector.size() == 5);
        CHECK(out.primaryDetector.size() == 5);
        CHECK(out.opdAxis.size() == 5);
        CHECK(out.referenceDetector[0] == src.referenceDetector[10]);
        CHECK(out.primaryDetector[4] == src.primaryDetector[14]);
        CHECK(out.opdAxis[4] == src.opdAxis[14]);
        CHECK(out.metadata == src.metadata);
    }
    // Empty input never crashes and stays empty.
    {
        InterferogramData empty;
        const InterferogramData out = applyTrim(empty, t);
        CHECK(out.dataSize() == 0);
        CHECK(out.referenceDetector.empty() && out.primaryDetector.empty());
    }
}

// ── 5b. ragged channels (opdAxis shorter than the detectors) ───────────────
void testRaggedChannels() {
    const size_t n = 101;
    // ref/prim are n samples, the OPD axis only 40 -> nEff = 40.
    const InterferogramData src = [] {
        InterferogramData d;
        for (size_t i = 0; i < 101; ++i) {
            d.referenceDetector.push_back(static_cast<double>(i));
            d.primaryDetector.push_back(1000.0 + static_cast<double>(i));
            if (i < 40) d.opdAxis.push_back(0.5 * static_cast<double>(i));
        }
        return d;
    }();
    CHECK(src.opdAxis.size() == 40);

    // The window is clamped against the SHORTEST non-empty channel, and every
    // non-empty channel comes out at that identical length.
    {
        const InterferogramData out = applyTrimRange(src, TrimIndexRange{10, 50});
        CHECK(out.referenceDetector.size() == 30);
        CHECK(out.primaryDetector.size() == 30);
        CHECK(out.opdAxis.size() == 30);            // was cleared before the fix
        CHECK(out.referenceDetector[0] == src.referenceDetector[10]);
        CHECK(out.primaryDetector[0] == src.primaryDetector[10]);
        CHECK(out.opdAxis[0] == src.opdAxis[10]);
        CHECK(out.opdAxis.back() == src.opdAxis[39]);
        CHECK(src.referenceDetector.size() == n);   // source never mutated
    }
    // A window that collapses to nothing keeps ONE sample at the last valid
    // index of the shortest channel (never an empty channel beside a full one).
    {
        const InterferogramData out = applyTrimRange(src, TrimIndexRange{100, 5});
        CHECK(out.referenceDetector.size() == 1);
        CHECK(out.primaryDetector.size() == 1);
        CHECK(out.opdAxis.size() == 1);
        CHECK(out.opdAxis[0] == src.opdAxis[39]);
        CHECK(out.referenceDetector[0] == src.referenceDetector[39]);
    }
    // A window longer than the shortest channel is capped at it.
    {
        const InterferogramData out = applyTrimRange(src, TrimIndexRange{0, 500});
        CHECK(out.opdAxis.size() == 40);
        CHECK(out.referenceDetector.size() == 40);
        CHECK(out.primaryDetector.size() == 40);
    }
    // applyTrim on the same ragged data: the trim window (computed on the
    // 101-sample reference) is clamped to nEff too.
    {
        const InterferogramData out = applyTrim(src, makeTrim(kTrimCenterMid, 50.0f, 50.0f));
        CHECK(out.opdAxis.size() == 16);            // min(51, 40 - 24)
        CHECK(out.referenceDetector.size() == out.opdAxis.size());
        CHECK(out.primaryDetector.size() == out.opdAxis.size());
        CHECK(out.opdAxis[0] == src.opdAxis[24]);
    }
    // Channels that are empty stay empty (nothing to clamp, nothing to slice).
    {
        InterferogramData refOnly;
        for (size_t i = 0; i < 50; ++i) refOnly.referenceDetector.push_back(static_cast<double>(i));
        const InterferogramData out = applyTrimRange(refOnly, TrimIndexRange{5, 10});
        CHECK(out.referenceDetector.size() == 10);
        CHECK(out.referenceDetector[0] == 5.0);
        CHECK(out.primaryDetector.empty());
        CHECK(out.opdAxis.empty());
    }
    // Every channel empty: the source is handed straight back.
    {
        InterferogramData none;
        none.metadata = "meta-text";
        const InterferogramData out = applyTrimRange(none, TrimIndexRange{0, 5});
        CHECK(out.dataSize() == 0);
        CHECK(out.metadata == none.metadata);
    }
}

// ── 6. JSON round-trip + tolerance ──────────────────────────────────────────
void testJson() {
    InterferogramTrim t = makeTrim(kTrimCenterMax, 60.0f, 30.0f);
    const nlohmann::json j = trimToJson(t);
    CHECK(j.is_object());
    CHECK(j["enabled"].get<bool>());
    CHECK(j["center"].get<std::string>() == "Max");
    CHECK(j["windowPercent"].get<double>() == 60.0);
    CHECK(j["asymPercent"].get<double>() == 30.0);

    const InterferogramTrim back = trimFromJson(j);
    CHECK(back.enabled == t.enabled);
    CHECK(back.center == t.center);
    CHECK(back.windowPercent == t.windowPercent);
    CHECK(back.asymPercent == t.asymPercent);

    // The disabled default round-trips as well (identity stays identity).
    const InterferogramTrim def = trimFromJson(trimToJson(InterferogramTrim{}));
    CHECK(!def.enabled);
    CHECK(def.center == kTrimCenterMid);
    CHECK(def.windowPercent == 100.0f);
    CHECK(def.asymPercent == 50.0f);

    // Garbage in -> defaults (never a throw, never a half-applied window).
    auto checkDefaults = [](const InterferogramTrim& g) {
        CHECK(!g.enabled);
        CHECK(g.center == kTrimCenterMid);
        CHECK(g.windowPercent == 100.0f);
        CHECK(g.asymPercent == 50.0f);
    };
    checkDefaults(trimFromJson(nlohmann::json::object()));
    checkDefaults(trimFromJson(nlohmann::json(42)));              // not an object
    checkDefaults(trimFromJson(nlohmann::json("Max")));
    checkDefaults(trimFromJson(nlohmann::json{
        {"enabled", "yes"}, {"center", 7},
        {"windowPercent", "wide"}, {"asymPercent", nullptr}}));
    // An unknown center NAME falls back to Mid instead of failing.
    {
        const InterferogramTrim g = trimFromJson(nlohmann::json{
            {"enabled", true}, {"center", "Middle"},
            {"windowPercent", 50.0}, {"asymPercent", 50.0}});
        CHECK(g.enabled);
        CHECK(g.center == kTrimCenterMid);
        CHECK(g.windowPercent == 50.0f);
    }
    // Percentages clamp into 0..100 (out-of-range configs must not widen a
    // window beyond the member or invert the asymmetry).
    {
        const InterferogramTrim g = trimFromJson(nlohmann::json{
            {"enabled", true}, {"center", "Max"},
            {"windowPercent", 500.0}, {"asymPercent", -20.0}});
        CHECK(g.enabled && g.center == kTrimCenterMax);
        CHECK(g.windowPercent == 100.0f);
        CHECK(g.asymPercent == 0.0f);
        const InterferogramTrim lo = trimFromJson(nlohmann::json{
            {"windowPercent", -3.0}, {"asymPercent", 250.0}});
        CHECK(lo.windowPercent == 0.0f);
        CHECK(lo.asymPercent == 100.0f);
    }
}

// ── 7. center-name vocabulary ───────────────────────────────────────────────
void testCenterNames() {
    CHECK(std::string(trimCenterName(kTrimCenterMid)) == "Mid");
    CHECK(std::string(trimCenterName(kTrimCenterMax)) == "Max");
    CHECK(trimCenterFromName("Mid") == kTrimCenterMid);
    CHECK(trimCenterFromName("Max") == kTrimCenterMax);
    // Exact spelling, like every other persisted enum name (no case folding).
    CHECK(trimCenterFromName("mid") == -1);
    CHECK(trimCenterFromName("MAX") == -1);
    CHECK(trimCenterFromName("") == -1);
    CHECK(trimCenterFromName("Middle") == -1);
    // Name <-> index agree in both directions for the known centers.
    for (int c : {kTrimCenterMid, kTrimCenterMax})
        CHECK(trimCenterFromName(trimCenterName(c)) == c);
}

}  // namespace

int main() {
    testIdentityPredicate();
    testRangeMid();
    testRangeMax();
    testPeakIndex();
    testApplyTrim();
    testRaggedChannels();
    testJson();
    testCenterNames();
    std::printf("trim: all %d checks passed\n", g_checks);
    return 0;
}
