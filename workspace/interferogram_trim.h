#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "interferogram_data.h"   // InterferogramData (workspace/interferogram_data.h)

// ── Interferogram trimming ──────────────────────────────────────────────────
// A per-workspace VIEW on the raw interferogram: only the window
// [first, first+count) of every channel is fed to the spectrum pipeline
// (FFT/Average/SNR/Allan/T100/exports). The stored IFG members are never
// touched — trimming is applied at read time (workspaceReadForCalc) and its
// settings live in view state only.
//
// Identity (trimIsIdentity) means "no trimming": the calc read path then
// returns exactly what workspaceRead returns, so a disabled trim is
// bit-identical to the pre-trim builds.

/// Where the trim window is centred.
constexpr int kTrimCenterMid = 0;   ///< geometric middle of the IFG: index (n-1)/2
constexpr int kTrimCenterMax = 1;   ///< the signal maximum (max_element index)

// ── Shared JSON key spellings ───────────────────────────────────────────────
// ONE spelling shared by the view-state writer/restore (workspace_reader.cpp),
// the recipe capture (batch_engine.h) and the @config staleness compare — a
// typo'd key would silently drop the window from any of those paths.
constexpr const char* kTrimJsonKey = "trimming";        ///< the trim object's key
constexpr const char* kIfgViewStateKey = "interferogramView";  ///< parent subtree

/// Persisted trimming settings (one per workspace session).
struct InterferogramTrim {
    bool  enabled       = false;
    int   center        = kTrimCenterMid;  // kTrimCenterMid | kTrimCenterMax
    float windowPercent = 100.0f;          // 0..100, window size as % of full sample count
    float asymPercent   = 50.0f;           // 0..100, share of the window LEFT of the center (20 => 20% left / 80% right)
};

/// Half-open [first, first+count) sample window produced by the trim math.
struct TrimIndexRange { std::size_t first = 0; std::size_t count = 0; };

/// True when the trim leaves the data untouched: `!enabled || windowPercent >= 100`.
bool trimIsIdentity(const InterferogramTrim& t);

/// Resolve `t` to a sample window of an `n`-sample IFG whose signal maximum is
/// at `peakIdx`.
///
/// - `n == 0` -> {0,0}; identity trim -> {0,n}.
/// - count = max(1, llround(n * clamp(windowPercent,0,100) / 100)).
/// - centre = `t.center == kTrimCenterMax ? min(peakIdx, n-1) : (n-1)/2`.
/// - left = min(count, llround(count * clamp(asymPercent,0,100) / 100)), then
///   first = centre - left clamped so the window stays inside [0, n).
TrimIndexRange computeTrimRange(std::size_t n, std::size_t peakIdx,
                                const InterferogramTrim& t);

/// Index of the largest sample of `primary` (the trim "Max" centre); 0 when empty.
std::size_t trimPeakIndex(const std::vector<double>& primary);

/// Apply `t` to `src`. Identity returns `src` unchanged (a plain copy — the
/// values are bit-identical to the untrimmed read); otherwise every vector
/// channel (referenceDetector, primaryDetector, opdAxis, when non-empty) is
/// sliced with the SAME window, clamped to the shortest non-empty channel so a
/// ragged source still yields channels of identical length; metadata is passed
/// through untouched.
InterferogramData applyTrim(const InterferogramData& src, const InterferogramTrim& t);

/// Slice `src` to `r` (an empty range returns `src`).
///
/// Ragged-safe: the window is clamped against the SHORTEST NON-EMPTY channel
/// (referenceDetector / primaryDetector / opdAxis) before any slicing —
/// first = min(r.first, nEff), count = min(r.count, nEff - first), and a window
/// that collapses to nothing keeps one sample at nEff-1. Every non-empty
/// channel is then sliced with that same window, so all of them come out at one
/// identical length; empty channels stay empty (no channel is ever cleared
/// while another is sliced).
InterferogramData applyTrimRange(const InterferogramData& src, TrimIndexRange r);

/// {"enabled":bool,"center":"Mid"|"Max","windowPercent":num,"asymPercent":num}
nlohmann::json trimToJson(const InterferogramTrim& t);

/// Tolerant reader of trimToJson's output: missing/invalid keys fall back to
/// the defaults (disabled, Mid, 100, 50), percents are clamped to 0..100 and an
/// unknown center string reads as Mid.
InterferogramTrim trimFromJson(const nlohmann::json& j);

/// "Mid" / "Max" — the persisted spelling of a kTrimCenter* value.
const char* trimCenterName(int center);

/// "Mid" -> 0, "Max" -> 1, anything else -> -1.
int trimCenterFromName(const std::string& s);
