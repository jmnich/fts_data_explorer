---
test: test23_trim_e2e
output_type: Uncorrected interferograms from selected files
requires_golden: false
---
# Test 23: Interferogram Trimming End-to-End

## What this test verifies
The whole trimming feature through the REAL headless binary
(`<bin> -w <workspace.h5> "<output type>" <outdir> [config.json]`) on
`reference_input/wust_mini.h5` (100 IFG members, 19533 samples each). There is
no golden data — every assertion is self-relative, so the test cannot drift with
a re-frozen golden. `-w` SAVES THE WORKSPACE IN PLACE, so **every run works on
its own fresh copy** of the reference input (`_common.h5io.strip_derivatives`
into `temporary/test23_trim_e2e/run_<tag>/work.h5`).

- **(a) untrimmed reference** — `Uncorrected interferograms from selected files`
  with NO config: count the data rows (`N` = 19533) and record the first data
  row.
- **(b) 50 % Mid window** — config
  `{"spectrum":{"interferogramTrimming":{"value":{"enabled":true,"center":"Mid","windowPercent":50,"asymPercent":50}}}}`:
  the IFG CSV must have `max(1, llround(N*50/100)) = 9767` data rows, the same
  columns as (a), and its first/last kept sample must be the untrimmed samples
  `#first` / `#first+count-1` with `first, count` recomputed independently in
  Python from `computeTrimRange` (Mid centre `(N-1)/2 = 9766`, left
  `llround(count*50/100) = 4884`, `first = 4882`). The CSV's first column is a
  0-based ROW counter (not the sample index), so the window is verified by
  sample VALUES against the untrimmed export. `llround` is reimplemented
  (half away from zero) because Python's `round()` is banker's rounding and
  would disagree on the half-way case a 50 % window hits.
- **(c) identity trim is byte-identical** — `enabled: true, center: "Max",
  windowPercent: 100`: `trimIsIdentity()` short-circuits, so the IFG CSV must be
  **byte-identical** to (a) (SHA-256 compare). This is the regression guard for
  "trimming DISABLED/null must stay bit-identical to the pre-feature build".
- **(d) the trim reaches the calculations** — `Spectra from selected files` with
  and without the 50 % trim: the two spectrum CSVs must DIFFER (a trim that only
  reached the plots would leave them identical).
- **(e) precomputed spectra are never trimmed (fix-1 guard)** — a spectra-only
  workspace must produce **byte-identical** `Average spectrum` and
  `Spectra from selected files` CSVs with trimming enabled vs disabled. The
  Average path is the reachable `workspaceReadForCalc` call site
  (`panels/average_spectrum.cpp`); before the guard, a 50 % trim sliced the
  stored spectrum X/Y and the average came out with half the samples. Each
  suffix is checked twice: two identical untrimmed runs must agree byte for byte
  (determinism self-check — without it a byte-identity assertion could pass or
  fail for the wrong reason), then the trimmed run must match the untrimmed one.
- **(f) the comparator path follows the trim (round-2 audit)** — `-cmp
  <sample.h5> <reference.h5> "Comparator spectra" <outdir> [config.json]` on a
  two-IFG pair (`reference_input/wust_mini.h5` as the sample,
  `reference_input/2025-04-15_11-52-54_ref1.h5` as the reference, both first
  proven to load with `-w`; the second candidate
  `2025-04-16_12-19-18_ceramicLPF.h5` is tried if the first does not). The pair
  is copied into `temporary/test23_trim_e2e/run_cmp_*/` (`-cmp` does not save in
  place, but the inputs stay pristine anyway). Three runs: `TRIM_OFF`, the
  identity trim, and the 50 % trim. The identity-trim CSV must be
  **byte-identical** to `TRIM_OFF`, and the 50 % trim CSV must **differ** —
  i.e. the comparator inherits the trimmed calc read instead of a pre-trim
  spectrum.
- **(g) the `-w` average spectrum follows the trim (round-2 audit)** — the same
  `TRIM_OFF` vs 50 % pair on `Average spectrum`: the two CSVs must **differ**.
  `-cmp`/average always compare **two config runs** (never config vs no config):
  a config run applies the section defaults (`zeroPadding` etc.), so mixing the
  two would make the outputs differ for reasons unrelated to trimming.

## Why (f)/(g) exist
A round-2 audit found consumers of `spectrum.cachedSpectra` that tested
**presence only** and could therefore serve **pre-trim** spectra after a trim
edit: `panels/export.cpp` `writeSpectraCsv` now calls `ensureSpectraFresh`,
`panels/t100.cpp` `acquireSpectrumForT100` now re-checks `isSpectrumDirty`
before serving a hit, and `session/spectral_pool.cpp` `poolPrepare` now gates
its panel-cache branch on `lastSpectrumParams` matching the session's current
params. The identity-trim half of (f) is the "no behaviour change when the trim
is unchanged" guard for that work.

## Provenance of the spectra-only fixture
No precomputed-spectra `.h5` is tracked under `playground/test_data/` or
`test_harness/reference_input/` (the only spectra-originals workspace in the
repo is a test18 runtime artifact that needs an external converter checkout), so
step (e) **synthesizes** one per run in
`temporary/test23_trim_e2e/precomputed/work.h5`: pure, deterministic
post-processing of the tracked `wust_mini.h5` — the first three IFG members'
primary columns (`abs + 1e-3`) become the member Y values, a linear
2000–4000 cm-1 ramp the X values, written as `spectra/<id>` member groups with
`@kind = "original"` and a `data` dataset (`@columns = ["x","y"]`), plus the
four mandatory root datasets copied verbatim — i.e. exactly what `workspaceRead`
hands the engine for a spectra original. If a real spectra-originals `.h5` is
ever added to `reference_input/` or `playground/test_data/`, the test finds and
uses it automatically instead (the synthesized file is only a fallback).

## Method
`temporary/test23_trim_e2e/` receives per-run directories (`run_<tag>/work.h5`,
`run_<tag>/config.json`, `run_<tag>/run.log`; the comparator runs add
`run_cmp_*/ref.h5`) and output directories (`out_<tag>/`) with the exported
CSVs. The test writes nothing outside its per-test workdir and asserts
everything in Python with explicit messages; any failed check exits 1 (fail),
missing input/binary or a non-zero headless exit exits 2 (error).

## Timeout
timeout: 900

## Dependencies
- The built headless binary (`build/linux-release/fts_data_explorer`)
- `test_harness/reference_input/wust_mini.h5` (git-tracked)
- `test_harness/reference_input/2025-04-15_11-52-54_ref1.h5` (git-tracked; the
  `-cmp` reference — `2025-04-16_12-19-18_ceramicLPF.h5` is the fallback)
- Python packages: `h5py`, `numpy` (fixture synthesis + `.h5` inspection);
  no matplotlib, no converters, no `FTS_CONVERTERS_DIR`
