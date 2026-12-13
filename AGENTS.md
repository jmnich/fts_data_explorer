# REQUIRED: Pre-work Reading

> **MUST read** [`IMGUI_GUIDE.md`](./IMGUI_GUIDE.md) **before modifying any file** that
> contains `ImGui::`, `ImPlot::`, `ImPlot3D::`, `glfwSet*Callback`, `io.MouseWheel`,
> or is a panel header/source.
>
> This includes: `main.cpp`, `core/app_state.h`, all panel files (`panels/`),
> scroll/zoom/pan/drag input, window/popup/modal management, plot rendering,
> async UI updates, docking, tables.
>
> **Before you start:** state which sections of IMGUI_GUIDE.md are relevant to your task.

# Project overview

FTS Data Explorer is a scientific GUI for rapid exploration of fourier spectrometer data. It presents a navigable file list with metadata, plots interferograms, and provides spectrum computation (FFT), average/SNR/Allan/100% T analysis pipelines — all driven by HDF5 workspaces (`fts_hdf` exchange layer). Foreign datasets enter via Python converter scripts (`converters/`), never via the engine. A `.h5` file is either a single-dataset workspace or a multi-workspace container; the app tells them apart by content (root `archive.json`, no root `@format`), never by the file extension.

# Toolchain

- C++17, CMake 3.18+ (HDF5 1.14.3 requires 3.18), GLFW/OpenGL3
- ImGui (docking branch), ImPlot (master), ImPlot3D (main)
- FFTW3 for FFT, pthread for thread pool and FFTW plan mutex
- HDF5 1.14.3 (FetchContent, static C lib) for the `fts_hdf` exchange layer (`hdf/`) — unconditional (`.h5` is the only runtime input); no `FTS_BUILD_HDF5` guards remain in the sources

# Layout & interaction

| Panel | Purpose |
|-------|---------|
| **Interferogram View** | 2 stacked plots (reference + primary), shared X. Zoom/pan/shift+drag/ESC. |
| **Interferogram controls** | X-axis base, Zero at (Start / Mid / Max), auto-fit Y. |
| **Metadata** | All metadata for selected file. |
| **Files** | File list, checkboxes for Average/SNR/Allan/T100, x to delete (confirm popup), Ctrl+click multi-select (max 5). |
| **Spectrum** | FFT controls + spectrum plot. |
| **Average** | Multi-file mean-spectrum + plot. |
| **SNR** | SNR-per-wavelength (>=2 files) + plot. |
| **Allan** | 3D Allan-Werle surface + 2D slice. |
| **100% T** | Transmittance curves, energy ratios, std dev. |
| **HITRAN Gas Markers** | Per-gas checkbox overlays (8 gases), strength threshold + smoothing; markers drawn on Spectrum/Average plots. |

**Interaction (all plots):** Shift+drag = X range select. Mouse wheel = zoom. Arrows = pan (10%) / navigate files. ESC = reset zoom. Ctrl+Y = auto-fit Y, Ctrl+A = cycle the IFG `Zero at` anchor Start → Mid → Max → Start.

**`Zero at`** (`WorkspaceSession::zeroAt`, constants `kZeroAtStart` / `kZeroAtMid` / `kZeroAtMax`) is the IFG X-axis zero anchor: `Start` = 0 at the start of the axis (historical `maxAtZero=false`), `Mid` = 0 at the GEOMETRIC MIDDLE of the axis — the same reference point the Manual apodization window centre uses (`Apodization::windowCenterIndex`: sample index `(n-1)/2`, or `(front+back)/2` of the OPD axis in OPD mode) — and `Max` = 0 at the signal maximum (historical `maxAtZero=true`). Every consumer (plot-X cache, autoscale windows, peak markers, apodization-window overlay) derives its offset from the two helpers in `panels/interferogram_view.cpp` (`sampleZeroOffset` / `opdZeroOffset`) so all of them land on the same axis. Persisted as `plotDefaults.zeroAt` (int); legacy workspaces' boolean `plotDefaults.maxAtZero` is still read (true → Max, false → Start). **Auto-flip:** switching the Spectrum panel's apodization `Window align` to `Manual` sets `zeroAt = Mid` once, in that click branch only (never on load/restore, never per-frame).

**RULE — every data curve is drawn through `decimatePlotCurve`.** This is binding for all current and future plot work; a plot that bypasses it is a bug.

- Any plot drawing a data curve (`ImPlot::PlotLine`/`PlotScatter` over an array that can reach hundreds of thousands of points) MUST call `decimatePlotCurve(x, y, dataVersion, cache)` (`panels/spectral_plot.h`) and plot the returned `DecimatedCurve` (`.x` / `.y` / `.count`). Never hand a source vector's `.data()` + `size()` straight to `PlotLine` — raw multi-100k arrays are not plotable.
- Call it INSIDE `BeginPlot`, AFTER the plot's last `Setup*` call: it reads `ImPlot::GetPlotSize()` and `ImPlot::GetPlotLimits()` for THIS plot (SetupLock rule, IMGUI_GUIDE §19).
- Core: `minmaxdec::minMaxDecimate` in `panels/minmax_decimation.{h,cpp}` (pure library, no ImGui/ImPlot includes in the .h, unit-tested by `test21`). The VISIBLE X window is split into ~2 × pixel-width intervals and each chunk emits its min and max in ORIGINAL INDEX ORDER (endpoints always kept) → ~4 points per pixel with the true envelope preserved.
- Cache: one `MinMaxDecimateCache` member per plotted curve, keyed by (source pointers, n, caller `dataVersion`, pixel width, visible X window) — zoom / resize / window shift / data change re-decimates exactly once, idle frames reuse the vectors. Stamp `dataVersion` with `displayFingerprint(...)` whenever the display buffer is rebuilt (dB / normalize / recompute).
- Never mutate the source vectors. Decimation is **display-only**: the drawn buffer is a decimated copy held in the plot's cache, so calculations, caches (`cachedSpectra`, T100 display caches, `rawDataCache`) and every export path (`-w`, CSV) stay at FULL resolution, and the tracking cursor reads the FULL-RESOLUTION arrays (never the decimated ones).
- Interaction is unaffected because zoom/pan/shift+drag/wheel act on axis limits; AutoFit/RangeFit Y are unaffected because max-min preserves the extremes. All plots stay fully interactive (AA on, no `NoInputs`) at any data size.
- Always on and silent: no config, no toggle, no indicator.

**Modal styling** (`core/popup_utils.h`): all dialogs use the "Saved"-toast look — rounded-8 corners, 2px accent border, dark fill, no title bar (`NoTitleBar`), plus the 3px accent ring via `drawModalAccentFrame`. Frame every modal with the `beginModal(width, accent, pinWidth)` / `endModal()` pair (`endModal()` unconditionally after the `BeginPopupModal` if-block so styles always pop; `pinWidth=false` for resizable dialogs like Convert). Titles move into a body label when the header is removed — never drop the title text. The Welcome screen and native FileBrowser dialogs are exempt.

# Directory layout

```
main.cpp                  entry + headless dispatch (~720 lines: open/save routing)
core/        app_state, config.h, version.h, imconfig_custom.h,
             popup_utils.h, pthread_compat.h, glibc_compat.cpp
ui/          app_loop, window, menu_bar, theme, file_browser, layout_persistence
panels/      spectrum, average_spectrum, snr_spectrum, allan_variance, t100,
             export, welcome, about, conversion_screen, files_panel,
             interferogram_view, metadata_panel, hitran_panel
             (+ spectral_plot, minmax_decimation, cursor_overlay,
             stale_overlay helpers)
session/     session_base, workspace_session, session_tab, environment_session,
             spectral_pool, multi_workspace_store, batch_engine, wrap_text,
             round-trip harnesses
workspace/   workspace_reader, interferogram_data.h, spectral_toolbox,
             apodization, thread_pool.h
io/          converter, app_dirs
headless/    headless
hdf/         fts_hdf exchange layer
hitran/      generated gas-band tables + generator (HITRAN panel data)
docs/        .h5 format specifications (single-dataset, multi-workspace)
```

All directories are on the CMake include path — `#include "app_state.h"` style bare
includes work from anywhere; `hdf/`, `session/`, `ui/`, `panels/` are also reachable
with a directory prefix. CMake keeps explicit source lists (no GLOB). `version.h` is
generated at the repo root (gitignored); `stb_image.h` is vendored at the root.

# Spectrum pipeline

Pipeline: Hilbert X correction, resample, remove mean, apodize, zero-pad, FFT, magnitude, unit conversion. Spectra cached per-file; invalidated on K/wavelength/apodization/raw data change (Y-scale/mode changes do NOT invalidate; xUnit converts in place and does NOT invalidate). First load: sync compute (no blink). Stale cache: async via `pollPendingSpectra()`.

**Apodization placement** is `ApodizationParams::apodMode` (any window):
`APOD_MODE_AUTO` (0, default) centres the window on the *detected peak* of the
interferogram — bit-exact historical behaviour; `APOD_MODE_MANUAL` (1) centres
it on the literal X-axis midpoint (index `(n-1)/2`) plus `apodShiftUm` of OPD
(converted with the uniform-grid spacing, clamped to the axis) and runs NO peak
detection. Both go through `Apodization::windowCenterIndex` → `createWindow`.
The same two settings are persisted as `mode` (`"Auto"`/`"Manual"`) and
`shiftUm` in the workspace.json apodization object, in a batch recipe's
`spectrum.apodization`, and as the headless `apodizationMode` /
`apodizationShiftUm` config keys — one vocabulary, no surface-specific spelling.
Switching `Window align` TO `Manual` also auto-flips the Interferogram View's
`Zero at` anchor to `Mid` once (the same midpoint reference; see
"Layout & interaction" above) — only in that click branch, never on
load/restore and never per-frame.

# Batch-computation panels (Average/SNR/Allan/T100)

All four share: file selection via Files panel checkboxes, independent X unit (cm-1/um/THz) and Y mode (all/tight/force) per panel, ESC/arrows/shift+drag/scroll interaction, batch-submit to thread pool on first `tickCalculation()`, poll on subsequent calls, cumulative `completedCount_`. Per-panel view state persists with the workspace session (`workspace.json` inside the .h5) — the legacy `[AverageWindow]`-style config keys were removed in the Phase-5 sweep. `applications["FTS Data Explorer"].spectrumView.apodization` carries the window, its parameter(s) and the placement keys `mode` (`"Auto"`/`"Manual"`) / `shiftUm` (µm of OPD); `effectiveApodizationJson` filters the compare to the active window's parameter(s) plus those two placement keys.

Panel-specific (see source headers for full detail):

| Panel | Key difference |
|-------|---------------|
| Average | Workers: `workspaceRead` + `processSpectrum()`. Main: interpolate, accumulate, divide. |
| SNR | Workers: same. Main: online variance (Welford `RunningStats`), SNR = mean/stddev. stddev uses sample variance N-1. |
| Allan | 3-phase: avg spectrum, T%, `computeAllanVariance()` per bin (always pool-parallel). MxN flat array. |
| 100% T | Ref source: file/CSV/Average. T% = interpY/refY*100. Std dev from all checked files. Transmittance noise floor: bins where `ref < max(ref)*1e-3` are masked to 0. Energy-ratio stddev uses sample variance N-1. |

# Dataset conversion (phase 5)

`.h5` is the **only** runtime input. Foreign formats enter through self-contained Python converter scripts discovered by `ConverterRegistry` (`io/converter.{h,cpp}`), which parse the magic-line manifest:

```
#FTS_CONVERTER {"id":"wust_mini_fts","name":"WUST Mini FTS CSV", ...}
#FTS_FORMAT ... #FTS_FORMAT_END        (prose, '# '-prefixed lines joined)
#FTS_FORMAT_SAMPLE ... #FTS_FORMAT_SAMPLE_END   (verbatim sample, monospace)
```

Invocation contract: `<interpreter> <script> <input> <output.h5> [--param v]`; the script must write atomically and exit 0 on success. The app validates every converted file with `H5Store::validate` before opening.

**Discovery** (`ConverterRegistry::refresh`): scan only the converter repository directory (`config.converterRepoDir`, default `appDataDir()/converter-repo`); it need not be a git clone. Broken manifests are listed with the parse error, never executed. Duplicate `id`s within the directory: first in alphabetical order wins.

**Repo sync** (`git` shell-out, `clone --depth 1` / `pull --ff-only`): clone dir defaults to `appDataDir()/converter-repo` (Linux `$XDG_DATA_HOME`, Windows `%LOCALAPPDATA%` — `io/app_dirs.{h,cpp}`). First clone is explicit only (button), never automatic; a non-empty non-repo dir is renamed to `.broken-<timestamp>` and re-cloned. Startup refresh pulls an existing clone silently.

**Conversion screen** (`panels/conversion_screen.{h,cpp}`): Setup group (repo URL / clone dir / interpreter, each persisted to `~/.fts_data_explorer_config` on edit — never to `workspace.json`), dependency banners (git/python/h5py probes, cached per session), converter list + format pane, Convert with live log tail, success → Open Workspace via `requestWorkspaceDiscard(OpenPath, …)`. Input and output paths are absolute-only; the output directory defaults to the input's parent directory when it is empty or not absolute. In the left column the log and the Input format pane split the remaining height 50/50 while the log is visible (40 px floors, adaptive line cap); with the log hidden the format pane keeps the `fmtH` height shared with the converter list so both columns stay level. Jobs run in `std::thread` + `popen` with a mutex-protected log; the frame loop joins on the `finished()` false edge (IMGUI_GUIDE §13).

**Built-in converters** (delivered by the separate [fts_data_explorer_converters](https://github.com/jmnich/fts_data_explorer_converters) repo — the app repo ships none): `wust_mini_fts.py` (raw_data/*.csv, dual IFG), `arcoptix_igms.py` (OPD vs IGM .txt, file or directory → `igm_corrected_x/`), `arcoptix_spectra.py` (spectra .txt, file or directory → `spectra/` originals). Playground harnesses also invoke these scripts directly via `FTS_CONVERTERS_DIR`.

# AppState & idle rendering

Key fields (`core/app_state.h`): file list, loaded data, axis limits, per-panel state structs, `filesSelectedForAveraging`, `computationPool`. `needsRedraw` (`std::atomic<bool>`) -- GLFW callbacks set it, main loop skips frame + sleeps 10ms when false. `scrollAccumX`/`scrollAccumY` (float) -- raw GLFW wheel deltas accumulated in the scroll callback and drained at one notch/frame by the rate limiter; `lastScrollEventTime` gates the drain (~80 ms grace) so zoom stops promptly after the wheel stops (see IMGUI_GUIDE.md 20).

Config stored at `~/.fts_data_explorer_config`.

# Parallel processing

Custom `ThreadPool` (`workspace/thread_pool.h`, header-only, raw pthreads):

```
Main: pollEvents -> pollSpectra -> tick -> render -> swap
       | enqueue / poll futures              ^
       v                                      |
ThreadPool (N workers) -> TaskQueue<std::packaged_task<void()>>
```

Worker count: `hardware_concurrency()`, configurable AUTO/1/2/4/8/16. FFTW plan creation serialised via `pthread_mutex_t` (execution is lock-free). Per-worker: `fftw_plan_with_nthreads(1)` once. Interpolation/accumulation on main thread -- no mutex needed.

# Headless mode

Fails -> "Error: <msg>" to stderr, non-zero exit.

| Flag | Effect |
|------|--------|
| (none) | Normal GUI |
| `-help` | Print usage, exit |
| `-v` | Print version, exit |
| `-l [type]` | List converters/output types/recent paths, exit |
| `-w <workspace.h5> <output type> <output dir> [<config.json>]` | Open workspace, compute artifact into it, save in place, export |
| `-c <converter> <input> <output.h5>` | Run converter (id from `-l converter`, or a direct `.py` path), validate, exit 0/1. Local clone as-is — no implicit network |
| `-cmp <sample.h5> <reference.h5> <output type> <output dir> [<config.json>]` | Compare two workspaces: compute average spectrum from each, export **both curves on the shared reference grid** (sample interpolated onto the reference axis — the same overlay the UI Comparator shows). Optional processing config applies to **both** workspaces. Output type: `Comparator spectra` |
| `-abs <sample.h5> <reference.h5> <output dir> [<config.json>]` | Absorbance experiment: average spectrum of each workspace, then T% and A = −log₁₀(T) on the reference grid via `computeAbsorbanceCurve` (`workspace/absorbance_math.h`) — the same math the Absorbance tab plots. Writes one CSV with both columns; `absorbance.xUnit` selects the X unit |
| `-sync-converters` | Clone (first) or pull the converter repo |
| `-t` | Create `template.json` (config template). The `spectrum` section includes the apodization keys: `apodizationWindow`, its parameter(s), and the placement pair `apodizationMode` (`"Auto"` default / `"Manual"`, unknown → warning + Auto) and `apodizationShiftUm` (µm, default 0.0, clamped to ±1e6) |
| `-r` | Reset: delete `~/.fts_data_explorer_config` and `imgui.ini` |

# Build

```
./build_script.sh [-c] [-j N] [-t Release|Debug]
```
Output: `build/linux-release/fts_data_explorer` (`build/linux-debug/` with `-t Debug`; `build/windows-mingw/fts_data_explorer.exe` with `-w`). `fts_hdf_roundtrip` lands alongside it. Fetches deps (ImGui/ImPlot/ImPlot3D/GLFW/FFTW3/HDF5), configures CMake, builds. `-c`: clean rebuild. `-j N`: jobs (default: nproc).

## MinGW cross-build with HDF5

`./build_script.sh -w` (or `-r` for release) cross-compiles with the `windows-mingw`
preset. HDF5 builds fine under MinGW, but its CMake needs three nudges that are
already baked into the root `CMakeLists.txt` — do not remove them:

- **try_run overrides.** HDF5's configure runs helper executables; cross-compiling
  can't run them, so CMake aborts. The `windows-mingw` block in `CMakeLists.txt`
  pre-seeds the x86-64-safe results for `H5_*_LDOUBLE*_RUN`/`HAVE_IOEO_EXITCODE`
  (both `<var>_RUN` and `<var>_RUN__TRYRUN_OUTPUT` must be set).
- **`-D_GNU_SOURCE` C flag.** HDF5 detects `vasprintf` at link time but MinGW's
  headers only declare it under `_GNU_SOURCE`; without it the build fails with
  "implicit declaration of function 'vasprintf'". Scoped to the HDF5 fetch only.
- **Global var hygiene.** HDF5's CMake force-caches the generic `BUILD_SHARED_LIBS`
  and `CMAKE_*_OUTPUT_DIRECTORY` to its own build tree. The root CMakeLists pins
  `BUILD_SHARED_LIBS=OFF`/`BUILD_STATIC_LIBS=ON` before the fetch (else FFTW/GLFW
  silently build as DLLs and the app link breaks with undefined `fftw_*` symbols)
  and restores the output dirs to `CMAKE_BINARY_DIR` afterwards.

Build both targets fresh to be sure (a pre-existing `build/windows-mingw` cache can
hide ordering bugs): `rm -rf build/windows-mingw && cmake --preset windows-mingw`.

# Coding style

camelCase vars/funcs, PascalCase classes. Functions <50 lines. Doxygen for public APIs. RAII, const-correct, move semantics. `core/imconfig_custom.h` sets 32-bit `ImDrawIdx` (ImPlot3D requirement).

# Versioning

Format: `<YY>.<MM>.<minor>` from `VERSION` file. `./build_script.sh` shows last release + `(dev)`. `./build_script.sh -release` bumps minor, produces Linux+Windows artifacts.

# Common pitfalls

| Pitfall | Remedy |
|---------|--------|
| `OpenPopup` before `NewFrame` | Must be between `NewFrame()` and `Render()` |
| Popup inside `PushID` -> ID mismatch | Use `##` unique label suffix |
| `this`/ref in thread lambdas | Capture by value |
| FFTW planner not thread-safe | Mutex around `fftw_plan_dft_1d` |
| Cumulative counters go local | Use member `std::atomic<int> completedCount_` |
| Submit inside `BeginPlot`/`EndPlot` | Submit/poll before `BeginPlot` |
| `std::mutex`/`condition_variable` on GCC 16+ | Include `core/pthread_compat.h` first; `_GNU_SOURCE` undefined |
| File delete cross button / Delete key | Workspace member deletion (`performWorkspaceMemberDeletion`, always confirms); cleans `csvFiles`, `sortedFiles`, selection, caches |
| `computeTransmittanceForFile` no cache | Must fall back to synchronous CSV load + compute |
| `waitAll()` before pool reconfigure | Destructor joins workers directly (stop flag); call `waitAll()` first |
| `SetKeyboardFocusHere` | Not used -- activates ImGui nav, conflicts with manual arrow-key handling |
| `std::stod`/`std::strtod` in data-parse loops | Windows CRT `strtod` is globally locked: more worker threads = slower parsing. Use `parseDoubleFromChars()` (workspace/interferogram_data.h, `std::from_chars`-based, exact `stod` semantics). Do NOT "simplify" it back to `std::stod` |
| Converter thread join | `startConverter`/`startRepoSync` spawn joinable `std::thread`s; the frame loop polls `finished()` and joins on the false edge — never detach |
| Manifest JSON parse | `#FTS_CONVERTER` line may span `#`-prefixed continuation lines; parse must stop at `#FTS_` markers |

# Testing

Test data lives in `playground/test_data/` (there is no `example_datasets/`). Visual plot verification is manual. See `playground/README.md` for the demo index. All regression tests live in `test_harness/` (tests 1-23). Converter-dependent tests (test18) need `FTS_CONVERTERS_DIR` pointing at a `fts_data_explorer_converters` checkout; Python tests need h5py/numpy/matplotlib:

- **Headless demos** (converter script invoked directly, then process `-w`): `python3 playground/headless_demo/basic_<name>/demo_<name>.py` (spectrum_hilbert, spectrum_peakfinding, average_spectrum, snr, t100, allan; outputs -> `playground/outputs/`). Batch-artifact outputs (Average/SNR/Allan/T100) are deterministic — the common grid is taken from the first file in natural sort order (`chooseCommonGrid`). Single-spectrum outputs are byte-stable.

## Regression harness

`test_harness/` is the regression harness (separate from the playground). It
drives the real headless binary on real datasets and compares against an
independent Python reimplementation + frozen golden `.h5` archives. Tests
11-13 drive the three roundtrip binaries (`fts_hdf_roundtrip`,
`fts_multi_workspace_roundtrip`, `fts_session_roundtrip`). Tests 14-17, 21 and
22 compile and run standalone C++ assert tests (batch recipes, HITRAN bands,
resample grid, text wrapping, max-min decimation, interferogram trimming;
test14 additionally links `workspace/apodization.cpp` + the built fftw3 for the
apodization placement math). Test 18 runs the HDF5
conformance closed loop (converter -> .h5 -> C++ -w -> validator); tests 19-20
cover the auto-updater, test 23 drives the headless binary through the
interferogram-trimming end-to-end checks. Tests 11-18 are skipped gracefully
when their binary/dependency is absent.

```
python3 test_harness/run_tests.py [-v] [--only test1,test4] [--list]
```

23 tests covering the full pipeline (spectrum, X-correction, parameter matrix,
average, SNR, T100, T100-stddev, Allan, absorbance experiment, comparator,
interferogram trimming), structural round-trips (HDF5 exchange layer,
multi-workspace container, session park/resume), standalone unit checks (batch
recipes, HITRAN bands, resample grid, text wrapping, max-min decimation,
trimming library), the auto-updater and HDF5 conformance (converter closed
loop).
See `test_harness/test_instruction.md` for the canonical standards and the
how-to-add-a-test recipe. `reference_input/` and `reference_output/` hold
git-tracked data; `output/` and `temporary/` are gitignored runtime artifacts.

# Working with the codebase

1. Converter/conversion code: `io/converter.{h,cpp}`, `panels/conversion_screen.{h,cpp}`, `io/app_dirs.{h,cpp}`, and `headless/headless.cpp` (`-c`/`-sync-converters`).
2. Spectrum logic: read `panels/spectrum.h`, `workspace/spectral_toolbox.h`, and the Spectrum panel together.
3. Batch-calculation panels: batch-submit to pool on first `tickCalculation()`, poll `wait_for(0s)` + `get()` on subsequent frames, track with cumulative `completedCount_`, finalize when `completedCount_ >= totalSubmitted_`.
