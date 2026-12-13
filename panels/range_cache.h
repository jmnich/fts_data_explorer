#pragma once

// Cached display-space data range for plot axis suppliers and cursor
// transforms.
//
// Why this exists: the load-time stride decimation is gone, so every plot
// curve is now FULL resolution (10-100x more points than before) and the
// min-max decimation made the *drawing* cheap. The remaining per-frame O(n)
// work is the small set of full-array scans behind the axis suppliers
// (`SpectralPlotFrame::yDataRange` / `xDataRange`), the autoscale/tick blocks
// and the tracking-cursor normalisation factor — every one of them a
// std::minmax_element / std::max_element over an entire curve, run again on
// every mouse-move frame.
//
// RangeCacheEntry keeps the last computed (min, max) beside the source vector
// and rescans only when the KEY changes:
//
//   (source pointer, size, caller selector bits, O(1) content stamp)
//
// The content stamp (minmaxdec::displayFingerprint — 16 evenly spaced values
// plus the tail, O(1)) closes the in-place-rebuild hole the pointer alone
// leaves open: a cache refilled in place (`vec.resize(n); fill(...)`, a
// `std::move` assignment reusing the allocation) keeps its pointer AND its
// size, so pointer+size would happily serve a stale range. Same stamp idea as
// the decimation cache's `dataVersion`.
//
// DISPLAY-ONLY: nothing is ever mutated — the entry only remembers numbers
// derived from the source vector.

#include <cstddef>
#include <vector>

#include "minmax_decimation.h"

// Last computed (min, max) of one display curve, plus the key it was computed
// from. One entry per plotted curve; a panel that draws several curves keeps a
// small map of them.
struct RangeCacheEntry {
    const double* src = nullptr;   // source vector data pointer (key)
    std::size_t n = 0;             // source vector size (key)
    long bits = 0;                 // caller selector bits (key, e.g. y-scale)
    long stamp = 0;                // O(1) content stamp (key)
    bool valid = false;            // false = no range computed yet
    double lo = 0.0;               // cached min of the transformed values
    double hi = 0.0;               // cached max of the transformed values

    /// Cached (lo, hi) of `xf(v)` over `v`. `xf` is applied per point exactly
    /// like the inline loops this replaces (which also used std::min/
    /// std::max, so NaN handling is unchanged). O(1) when the key matches, one
    /// O(n) pass otherwise. Returns false for an empty vector.
    template <typename Xform>
    bool resolve(const std::vector<double>& v, long selectorBits, Xform xf) {
        if (v.empty()) {
            valid = false;
            return false;
        }
        const long now = minmaxdec::displayFingerprint(v, selectorBits);
        if (!valid || src != v.data() || n != v.size() || bits != selectorBits ||
            stamp != now) {
            rescan(v, selectorBits, now, xf);
        }
        return valid;
    }

    /// Cached (lo, hi) of the raw values — the minmax_element / max_element
    /// replacement (read `hi` for a plain max).
    bool resolve(const std::vector<double>& v, long selectorBits = 0) {
        return resolve(v, selectorBits, [](double d) { return d; });
    }

    /// Drop the cached range (the source was rebuilt wholesale).
    void invalidate() {
        valid = false;
        src = nullptr;
        n = 0;
    }
private:
    template <typename Xform>
    void rescan(const std::vector<double>& v, long selectorBits, long now,
                Xform xf) {
        bool have = false;
        double mn = 0.0, mx = 0.0;
        for (double raw : v) {
            const double d = xf(raw);
            if (!have) {
                mn = mx = d;
                have = true;
            } else {
                if (d < mn) mn = d;
                if (d > mx) mx = d;
            }
        }
        lo = mn;
        hi = mx;
        valid = have;
        src = v.data();
        n = v.size();
        bits = selectorBits;
        stamp = now;
    }
};

// Rebuild key for a draw-time display buffer (dB / max-normalize / V→W copy).
// The buffer is rebuilt only when the key changes, so ordinary hover / pan /
// tick frames reuse it — and, being untouched, its displayFingerprint stamp
// stays stable, which is what keeps the per-curve decimation cache warm.
//
// `stamp` (O(1) content stamp) is mandatory, not decoration: a rebuilt cache
// often lands in the SAME allocation with the SAME size (in-place refill, a
// move assignment reusing the buffer), so pointer+size alone would happily
// serve a stale buffer after a recompute.
struct DisplayBufferKey {
    const double* src = nullptr;
    std::size_t size = 0;
    int yScaleSelector = -1;
    float detectorSensitivity = -1.0f;
    long stamp = 0;

    /// True when `v` is not the source this key was built from (data changed,
    /// reallocated, or a display selector changed).
    bool stale(const std::vector<double>& v, int yScale,
               float sensitivity) const {
        if (src != v.data() || size != v.size() || yScaleSelector != yScale ||
            detectorSensitivity != sensitivity)
            return true;
        return stamp != minmaxdec::displayFingerprint(v);
    }

    /// Record `v` as the new source of the buffer about to be (re)built.
    void update(const std::vector<double>& v, int yScale, float sensitivity) {
        src = v.data();
        size = v.size();
        yScaleSelector = yScale;
        detectorSensitivity = sensitivity;
        stamp = minmaxdec::displayFingerprint(v);
    }
};
