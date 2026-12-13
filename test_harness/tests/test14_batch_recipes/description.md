---
test: test14_batch_recipes
output_type: Batch recipe model
requires_golden: false
---
# Test 14: Batch Recipe Model
## What this test verifies
Standalone C++ assert test for `session/batch_engine.h` (header-only logic):
- `recipeFromJson` accept/reject table: name required, artifacts required/
  non-empty/known, zeroPadK bounds (0-16), all 10 apodization window names
  accepted + unknown rejected, Norton-Beer FWHM range (1.0-2.0),
  apodization placement `mode` (`"Auto"` default / `"Manual"`, exact spelling
  like the headless key; `manual`, `AUTO`, typos and non-strings rejected) and
  `shiftUm` (numeric,
  |shift| <= 1e6 um, non-numeric and out-of-range rejected),
  xCorrectionMethod case-sensitivity, override absent/null/-1.0 handling,
  Allan decimation/xRange/calcBase validation, T100 energyRatios band validation
- `recipeToJson` round-trip identity for all 6 built-ins + a custom override
  (including a Manual placement + shiftUm), and that every emitted
  `spectrum.apodization` object carries `mode`/`shiftUm` in canonical form
- Built-ins sanity: count=6, NB window, zeroPadK=2, FWHM ladder, Auto
  placement (mode 0, shiftUm 0), artifact vectors
- `recipeFromWorkspace` capture: derivative groups → canonical artifact order,
  spectrum/Allan/T100 params extracted (including apodization mode/shiftUm),
  override checkboxes pin values
- `stripAllDerivatives`: strips derivative members, keeps originals

Second stage - `test_apod_center.cpp` (links `workspace/apodization.cpp`):
- `Apodization::windowCenterIndex` Auto semantics: the window centre is the
  DETECTED PEAK index, independent of the OPD spacing and of `apodShiftUm`
- Manual semantics: centre = literal X-axis midpoint `(n-1)/2` (odd and even n)
  + `apodShiftUm / deltaUm` samples, no peak detection; `-shift` moves left,
  `+shift` moves right, unknown spacing (`deltaUm <= 0`) leaves the midpoint
  unshifted, the result is clamped to `[0, n-1]`, sub-sample shifts stay
  fractional, and `n = 0/1` do not crash
## Method
Compiles `test_batch_recipes.cpp` with g++ (header-only, nothing to link) and
runs the binary; each `RUN_SECTION` group must report its own
`section <name>: pass` line (the wrapper fails when one is missing). Then
compiles `test_apod_center.cpp` together with `workspace/apodization.cpp`
against the repo's `libfftw3.a` and runs it; that stage is reported as
`skip` when no fftw3 library is present. Exit 0 = all checks passed.
## Timeout
timeout: 120
## Dependencies
- **C++ compiler**: g++ 14+ (tested with GCC 16.2.1), C++17 standard
- **Include paths**: repo root (`-I.`), `workspace/` (`-Iworkspace`),
  `fftw-3.3.10/api`, and `build/<config>/_deps/nlohmann_json-src/include`
- **Build tree**: at least one build must exist (for the nlohmann_json include);
  skip if not found. For the second stage, `libfftw3.a` under
  `build/linux-release`, `build/linux-debug` or `build/fftw-3.3.10`
  (skipped when absent); `workspace/apodization.cpp` links `-lpthread` and
  defines the one symbol it needs from `spectral_toolbox.cpp` itself
  (`fftwPlanMutex`)
- No external data, no Python packages needed
