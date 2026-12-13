---
test: test22_trim
output_type: Interferogram trimming library
requires_golden: false
---
# Test 22: Interferogram Trimming Library
## What this test verifies
Standalone C++ assert test for the PURE trimming library
(`workspace/interferogram_trim.h` declarations + `workspace/interferogram_trim.cpp`
implementation — no ImGui/ImPlot/FFTW, so it builds with a plain `g++`), the calc
read boundary every spectrum pipeline (Spectrum, Average, SNR, Allan, 100 % T,
the spectral pool behind `-cmp`/`-abs`, the batch engine and the CSV exports) now
goes through:
- **Identity predicate** — `trimIsIdentity` is true when trimming is disabled OR
  `windowPercent >= 100` (an over-100 window normalizes to the identity), false
  for any narrower enabled window; `enabled == false` always wins
- **`computeTrimRange` — Mid center** on `n = 101` (`(n-1)/2 = 50`):
  `w=50, a=50` -> `count 51, first 24` (symmetric), `w=50, a=20` ->
  `count 51, first 40` (20 % left / 80 % right), `w=100` -> `[0, n)`; Mid ignores
  the peak index; `asymPercent` 0 / 100 clamp to the center-anchored windows;
  `n = 0` -> `{0, 0}`
- **`computeTrimRange` — Max center**: a known peak (index 90) with the
  window/asym matrix produces `first = n - count` (right-edge clamp) while the
  peak stays inside the window; a peak near the start clamps `first` to 0
  (left-edge clamp); an interior peak is centred exactly
  (`first = peak - count*asym/100`); a peak index past the end is clamped to
  `n - 1`; `windowPercent = 0` still yields `count >= 1` at a valid index
- **`trimPeakIndex`** — index of the maximum (negatives, ties -> first maximum,
  1-point and empty inputs), and the value at that index really is the maximum
- **`applyTrim` / `applyTrimRange`** — reference AND primary (and a non-empty
  OPD axis) are sliced with the SAME `[first, first+count)` range, an empty
  `opdAxis` stays empty, `metadata` is untouched, the source vectors are never
  mutated, and the identity (disabled, or `windowPercent = 100`) returns the
  input unchanged; empty input never crashes
- **Ragged channels** — a non-empty channel SHORTER than the window (101-sample
  detectors with a 40-sample `opdAxis`) is the clamp reference: `nEff` = the
  shortest non-empty channel, `first = min(r.first, nEff)`,
  `count = min(r.count, nEff - first)`, and a window that collapses keeps ONE
  sample at `nEff - 1` — so every non-empty channel comes out at one IDENTICAL
  length (30 for `{10, 50}` on the 40-sample axis, 1 for `{100, 5}`, 40 for
  `{0, 500}`, 16 for `applyTrim`'s Mid 50 % window computed on 101 samples), no
  channel is ever cleared while another is sliced, and an empty window on an
  all-empty source hands the input back
- **`trimToJson` / `trimFromJson`** — the canonical
  `{enabled, center, windowPercent, asymPercent}` object round-trips (the
  disabled default included); garbage (non-object, wrong types, unknown center
  name) falls back to the disabled defaults instead of throwing; percentages
  clamp into `0..100`
- **Center vocabulary** — `trimCenterName` / `trimCenterFromName` agree in both
  directions for `Mid`/`Max`; the spelling is exact (`mid`, `MAX`, `Middle` are
  rejected)
## Method
Compiles `test_trim.cpp` together with `workspace/interferogram_trim.cpp` using
`g++ -std=c++17 -I. -Iworkspace -I<build>/_deps/nlohmann_json-src/include`
(the same multi-file pattern as test14/test21; the library needs only the
nlohmann single-header include path) and runs the binary. Exit 0 = all checks
passed. The test writes nothing outside its per-test workdir.
## Timeout
timeout: 120
## Dependencies
- **C++ compiler**: g++ 14+ (tested with GCC 16.2.1), C++17 standard
- **Include paths**: repo root (`-I.`), `workspace/` (`-Iworkspace`) and the
  `nlohmann_json` include dir from the configured build tree
  (`build/<preset>/_deps/nlohmann_json-src/include`) — the test is skipped when
  that directory is absent (build first)
- No external data, no Python packages needed
