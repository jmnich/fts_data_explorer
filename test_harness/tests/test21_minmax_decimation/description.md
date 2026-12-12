---
test: test21_minmax_decimation
output_type: Max-min decimation library
requires_golden: false
---
# Test 21: Draw-time Max-Min Decimation Library
## What this test verifies
Standalone C++ assert test for the PURE decimation library
(`panels/minmax_decimation.h` declarations + `panels/minmax_decimation.cpp`
implementation — no ImGui/ImPlot includes, so it builds with a plain `g++`),
the display path every plot in the app goes through (`decimatePlotCurve` in
`panels/spectral_plot.h` is the thin ImPlot-aware wrapper around it):
- **Single-spike preservation** — one glitch sample in a 200k-point array is
  emitted as its own point, at (essentially) its own X, and stays the global
  maximum of the drawn curve (the "1-pixel spike" property)
- **High-frequency sine -> solid band** — the output's per-chunk min/max equal
  the data's true chunk extremes for every emitted pair, and near-full +-1
  excursions survive (the envelope is never attenuated)
- **Original index order** — each chunk emits its min and max in the order they
  appear in the data (rising ramp -> increasing values, falling ramp ->
  decreasing values, alternating data -> strictly increasing X)
- **Output budget** — `intervals = max(2*pixelWidth, 1)`, output count in
  `[intervals, 2*intervals + 2]`, first and last subrange points always kept
  (short/ragged final chunk included, checked with a non-multiple input size)
- **Small-input passthrough** — `subN <= 2*intervals` is a verbatim copy
  (every point, same order)
- **Empty and 1-point inputs**, plus mismatched `x`/`y` sizes (`n = min`)
- **Subrange location** — `minmaxdec::findSubrange` on ascending AND descending
  X, inverted (min/max-swapped) windows, and a window with no point (falls back
  to the whole array so the plot is never blank); a full descending-X
  decimation proves points outside the visible window are excluded
- **Single cache** — identical inputs reuse the cached vectors with NO recompute
  (proven by poisoning the source data while every key field is unchanged and
  comparing the buffer pointer + contents), and invalidation on every key field:
  `dataVersion`, `pixelWidth`, `visLo`, `visHi`, `n` and the source pointers
- **`DecimationCacheSet` (multi-curve store)** — two keys hold independent
  caches (`size()`, `contains()`, distinct result buffers, per-curve envelopes);
  re-decimating a key with unchanged inputs serves the warm buffers (poisoned
  source left untouched) while a new `dataVersion` recomputes; `prune(liveKeys)`
  drops stale keys and keeps live ones warm; `prune(liveByKey)` prunes from an
  adjacent per-file map (the panel pattern); `pruneIndexed(n)` +
  `indexKey(k)` bound index-ordered curve lists; `clear()` empties the set
- **`minmaxdec::displayFingerprint`** — same content -> same stamp, changed
  content or selector bits -> different stamp, empty vector still stamps
## Method
Compiles `test_minmax_decimation.cpp` together with
`panels/minmax_decimation.cpp` using `g++ -std=c++17 -I. -Ipanels` (the same
multi-file pattern as test19) against ONLY the decimation library — no ImGui,
no ImPlot, no build tree — and runs the binary. Exit 0 = all checks passed. The
test writes nothing outside its per-test workdir.
## Timeout
timeout: 120
## Dependencies
- **C++ compiler**: g++ 14+ (tested with GCC 16.2.1), C++17 standard
- **Include paths**: repo root (`-I.`) and `panels/` (`-Ipanels`)
- No build tree needed, no external data, no Python packages needed
