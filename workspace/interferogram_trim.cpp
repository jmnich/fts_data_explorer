#include "interferogram_trim.h"

#include <algorithm>
#include <cmath>

namespace {

// Percent clamp that survives NaN/inf (a hand-edited workspace.json can carry
// anything): a non-finite value falls back to `fallback`, so llround() below
// never sees NaN.
float clampPercent(float v, float fallback) {
    if (!std::isfinite(v)) return fallback;
    return std::clamp(v, 0.0f, 100.0f);
}

// Round a percentage of `total` to a sample count (never negative, never > total).
std::size_t percentOf(std::size_t total, float percent, float fallback) {
    const double scaled = static_cast<double>(total) *
                          static_cast<double>(clampPercent(percent, fallback)) / 100.0;
    const long long rounded = std::llround(scaled);
    if (rounded <= 0) return 0;
    return std::min<std::size_t>(static_cast<std::size_t>(rounded), total);
}

// Trim one channel in place. `r` is already clamped to the SHORTEST non-empty
// channel (applyTrimRange / clampRangeToChannels), so this per-channel clamp is
// a pure defensive backstop: a channel can never be indexed past its own end.
void trimChannel(std::vector<double>& v, TrimIndexRange r) {
    if (v.empty()) return;
    const std::size_t first = std::min(r.first, v.size());
    const std::size_t count = std::min(r.count, v.size() - first);
    if (first == 0 && count == v.size()) return;   // already exactly the window
    if (count == 0) {
        v.clear();
        return;
    }
    v = std::vector<double>(v.begin() + first, v.begin() + first + count);
}

// Shortest NON-EMPTY channel of `d` (0 when every channel is empty). The trim
// window is clamped to it so a ragged InterferogramData (e.g. an opdAxis
// shorter than the detectors) still yields channels of IDENTICAL length —
// clearing one channel while slicing the others would hand the pipeline
// mismatched arrays.
std::size_t shortestNonEmptyChannel(const InterferogramData& d) {
    const std::vector<double>* channels[3] = {&d.referenceDetector,
                                              &d.primaryDetector, &d.opdAxis};
    std::size_t nEff = 0;
    for (const auto* c : channels) {
        if (c->empty()) continue;
        if (nEff == 0 || c->size() < nEff) nEff = c->size();
    }
    return nEff;
}

// Clamp a caller-supplied window into a non-empty channel of `nEff` samples:
// `first` stays inside the channel, `count` never runs past its end, and a
// window that collapses to nothing keeps ONE sample (a non-identity trim must
// stay well-defined, and the pipeline must never receive empty channels while
// others are non-empty).
TrimIndexRange clampRangeToChannels(TrimIndexRange r, std::size_t nEff) {
    TrimIndexRange c;
    if (nEff == 0) return c;                       // nothing to slice at all
    c.first = std::min(r.first, nEff);
    c.count = std::min(r.count, nEff - c.first);
    if (c.count == 0) {
        c.first = nEff - 1;
        c.count = 1;
    }
    return c;
}

// Percent key of a JSON object: absent/wrong-typed keeps `fallback`, valid
// values are clamped to the persisted 0..100 range.
float percentFromJson(const nlohmann::json& j, const char* key, float fallback) {
    auto it = j.find(key);
    if (it == j.end() || !it->is_number()) return fallback;
    const double v = it->get<double>();
    if (!std::isfinite(v)) return fallback;
    return static_cast<float>(std::clamp(v, 0.0, 100.0));
}

} // namespace

bool trimIsIdentity(const InterferogramTrim& t) {
    return !t.enabled || t.windowPercent >= 100.0f;
}

TrimIndexRange computeTrimRange(std::size_t n, std::size_t peakIdx,
                                const InterferogramTrim& t) {
    TrimIndexRange r;
    if (n == 0) return r;
    if (trimIsIdentity(t)) { r.first = 0; r.count = n; return r; }

    // Window size: a 1-sample floor keeps a non-identity trim well-defined for
    // tiny/asymmetric percentages.
    const std::size_t count = std::max<std::size_t>(1, percentOf(n, t.windowPercent, 100.0f));
    const std::size_t centerIdx = (t.center == kTrimCenterMax)
                                      ? std::min(peakIdx, n - 1)
                                      : (n - 1) / 2;
    const std::size_t left = std::min(count, percentOf(count, t.asymPercent, 50.0f));
    std::size_t first = (centerIdx >= left) ? centerIdx - left : 0;
    if (first + count > n) first = n - count;   // count <= n by construction
    r.first = first;
    r.count = count;
    return r;
}

std::size_t trimPeakIndex(const std::vector<double>& primary) {
    if (primary.empty()) return 0;
    const auto it = std::max_element(primary.begin(), primary.end());
    return static_cast<std::size_t>(std::distance(primary.begin(), it));
}

InterferogramData applyTrim(const InterferogramData& src, const InterferogramTrim& t) {
    if (trimIsIdentity(t)) return src;
    const std::size_t n = src.dataSize();
    if (n == 0) return src;
    return applyTrimRange(src, computeTrimRange(n, trimPeakIndex(src.primaryDetector), t));
}

InterferogramData applyTrimRange(const InterferogramData& src, TrimIndexRange r) {
    // An empty window means "nothing to cut" — hand the source through so a
    // caller that could not resolve a range never blanks the pipeline input.
    if (r.count == 0) return src;
    // Ragged-safe: clamp the window against the SHORTEST non-empty channel (see
    // clampRangeToChannels) and slice every non-empty channel with that SAME
    // window, so all non-empty channels come out at one identical length.
    const TrimIndexRange c = clampRangeToChannels(r, shortestNonEmptyChannel(src));
    if (c.count == 0) return src;                  // every channel is empty
    InterferogramData out = src;   // metadata (and any future scalar field) as-is
    trimChannel(out.referenceDetector, c);
    trimChannel(out.primaryDetector, c);
    trimChannel(out.opdAxis, c);
    return out;
}

nlohmann::json trimToJson(const InterferogramTrim& t) {
    nlohmann::json j;
    j["enabled"] = t.enabled;
    j["center"] = trimCenterName(t.center);
    j["windowPercent"] = static_cast<double>(t.windowPercent);
    j["asymPercent"] = static_cast<double>(t.asymPercent);
    return j;
}

InterferogramTrim trimFromJson(const nlohmann::json& j) {
    InterferogramTrim t;   // defaults: disabled, Mid, 100, 50
    if (!j.is_object()) return t;
    auto e = j.find("enabled");
    if (e != j.end() && e->is_boolean()) t.enabled = e->get<bool>();
    auto c = j.find("center");
    if (c != j.end() && c->is_string()) {
        const int parsed = trimCenterFromName(c->get<std::string>());
        if (parsed >= 0) t.center = parsed;   // unknown spelling keeps Mid
    }
    t.windowPercent = percentFromJson(j, "windowPercent", t.windowPercent);
    t.asymPercent = percentFromJson(j, "asymPercent", t.asymPercent);
    return t;
}

const char* trimCenterName(int center) {
    return center == kTrimCenterMax ? "Max" : "Mid";
}

int trimCenterFromName(const std::string& s) {
    if (s == "Mid") return kTrimCenterMid;
    if (s == "Max") return kTrimCenterMax;
    return -1;
}
