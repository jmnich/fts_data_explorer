#pragma once

#include "pthread_compat.h"   // GCC 16+: must precede <mutex> (_GNU_SOURCE undefined)
#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "session_base.h"
#include "spectral_pool.h"
#include "spectral_plot.h"
#include "stale_overlay.h"   // StaleDetail + renderStaleDataOverlay
#include "range_cache.h"    // RangeCacheEntry (cached curve ranges)

#include <imgui.h>   // ImVec4 (ComparatorCurve::color)

struct AppState;
struct InterferogramMember;

// Phase-3 M3.2 — instantiable cross-workspace analysis tab.
// LIVE object, never folded: multiple instances of a type coexist, each owns
// its state + futures; tab switch only changes which instance renders.
// Picks use STABLE keys ("multi-workspace .h5#sourceId") resolved to
// live sessions at each use; a closed referenced session degrades the owning
// rows (marked unavailable, removable) — never re-pointed. POLICY: the
// pickers only ever offer sources embedded in the multi-workspace container —
// a standalone workspace file open in a tab is not selectable. Resolution
// stays tolerant so legacy persisted references to external files keep
// loading (degraded); new ones cannot be created from the UI.
enum class EnvType { Absorbance, Comparator };   // Pca removed (Phase-2 user decision)

// Comparator artifact types: what to overlay across the selected datasets.
// CorrectedInterferogram keeps value 4 so persisted configs from the merged
// "Interferogram" artifact (which preferred corrected) map faithfully.
// New members must be APPENDED — artifactSelector persists as a raw index.
enum class ComparatorArtifact {
    AverageSpectrum,       // session average spectrum (cachedAverageX/Y)
    RawSpectrum,           // individual spectra members (via the spectral pool)
    Snr,                   // SNR-per-wavelength (cachedSnrX/Y)
    T100,                  // 100% T transmittance curves (cachedTransX/Y per member)
    CorrectedInterferogram,// corrected interferograms (primary detector vs sample index)
    RawInterferogram,      // uncorrected interferograms (primary detector vs sample index)
    T100Stddev,            // 100% T std-dev curve (single instance per dataset)
};

const char* experimentTypeName(EnvType t);              // "Absorbance" / "Comparator"
const char* artifactLabel(ComparatorArtifact a); // "Average spectrum" / "SNR" / …
// True if `name` is one of the experiment type's docked panels (stable window
// names). Shared with app_loop.cpp's pre-DockSpace forced tab selection.
bool isExperimentPanelName(const char* name);

// One overlay curve: label + x/y already in the instance's display unit
// (or sample index for interferograms).
struct ComparatorCurve {
    std::string label;       // full label (legend / CSV headers)
    std::string shortLabel;  // compact label (cursor info box, no dataset name)
    std::vector<double> x, y;
    ImVec4 color;            // explicit line color — the legend row, the plotted
                             // line and the cursor all read this ONE value;
                             // w==0 → fall back to ImPlot's colormap
};

// One selectable member of an artifact type. `xUnit` is the member's STORED
// x-unit (0/1/2), or -1 for interferograms (sample-index / OPD X, no conversion).
struct ArtifactMember {
    std::string id;
    int xUnit = 0;
    std::vector<double> x, y;
    std::string config;   // persisted member @config (params + inputs)
    bool stale = false;
};

// Stale-data warning overlay state: the diagnostics rows are rendered by the
// shared overlay renderer (panels/stale_overlay.h).

struct ArtifactInfo {
    bool available = false;              // ≥1 member
    bool stale = false;                  // any member stale
    std::vector<ArtifactMember> members;
};

// One absorbance record: a reference artifact and a sample artifact, each an
// Average/Raw-spectrum member of some dataset, plus the computed result (the
// overlapping X grid in the display unit + clamped ratio + display curve).
// `status` is empty when the curve computed OK, else a short reason.
struct AbsorbanceCurve {
    std::string refKey;    int refArtifact = 0;    std::string refMember;
    std::string sampleKey; int sampleArtifact = 0; std::string sampleMember;
    std::vector<double> gridX, ratioY, curveY;
    std::string status;
    std::string name;          // "" = automatic "Curve N" (N = index+1)
    char nameBuf[128] = {};    // rename editor buffer (write-through to name)
};

// Correction parameters used to derive the corrected-IFG OPD axis from a raw
// interferogram (mirrors the interferogram view + spectrum pipeline).
struct IfgDeriveParams {
    double laserUm = 1.550;
    int method = 0;                      // 0 Hilbert, 1 peak-finding
    float prominence = 0.02f;
};

class EnvironmentSession : public SessionBase {
public:
    EnvType type = EnvType::Absorbance;
    std::string id;                      // stable experiment id in the multi-workspace .h5
                                         // ("" = transient, never saved)
    // HDF5 storage footprint of the persisted experiments/<id> group,
    // recomputed on every project load and save (in-memory only).
    uint64_t sizeBytes = 0;
    std::string instanceName;            // "Absorbance 1", ... (unique window title)
    // RENAME-STABLE identity (bugfix 2026-08-14): generated once at
    // construction, never changes. Tab-strip keys ("exp:<stripKey>") and the
    // ImPlot plot id ("##envPlot<stripKey>") use it, so renaming neither
    // shuffles the tab nor resets the plot's X range. Persisted experiments
    // are matched to the manifest order via their saved id.
    std::string stripKey;
    std::string comment;                 // free-text note (in-memory, Phase 3)
    char commentBuf[4096] = {};          // editor buffer, write-through to comment
    char nameBuf[256] = {};              // editor buffer for the inline rename
    // Phase 4: unsaved-changes flag (set by every mutating UI action, cleared
    // by [Save]) + result-staleness flag (member snapshots at compute time vs
    // the sources' current member state — data-grounded, window-aware params).
    bool dirty = false;
    bool stale = false;
    // Tooltip-only diagnostics for the current stale flag (rebuilt by
    // updateStaleness): one row per mismatched source.
    std::vector<StaleDetail> staleDetails;
    // Tab-strip visibility (bugfix 2026-08-14): closing the tab HIDES it from
    // the strip — the instance stays live in experiments[] and re-opens via
    // the Active Experiments panel row (activateExperiment clears it).
    bool tabHidden = false;
    // Member snapshots per referenced source at compute time (M4.1); the
    // staleness check compares these to the sources' current member state.
    // Key: sourceKey + "\x1f" + artifact + "\x1f" + memberId (two curves may
    // reference the same source with different members).
    std::map<std::string, MemberSnapshot> storedFingerprints;
    // Unified view/interaction state (zoom window, selectors, unit switch,
    // shift+drag, arrow pan) — see panels/spectral_plot.h for the phase
    // contract. Unit switching is owned by the env's own button handler
    // (xUnitEnabled = false in the frame config — no tick-time conversion).
    SpectralPlotView plot;
    int yMode = 0;                       // Absorbance only: 0 T%, 1 A
    // Tracking cursor (spectrum-view scheme): marks ALL displayed curves.
    bool showTrackingCursor = false;
    // HITRAN gas-marker settings (spectral artifacts only). enabled[i] <->
    // kHitranGases[i] (multi-select). thresholdLevel/smoothLevel index
    // kHitranThresholds / kHitranSmoothOptions. Persisted in the experiment
    // config.json. Display-only — never part of any export artifact.
    std::array<bool, 8> hitranGasEnabled{};
    int hitranThresholdLevel = 2;   // 2%
    int hitranSmoothLevel = 3;      // 10 cm-1
    // "Max at zero" (interferogram artifacts only, bugfix 2026-09-14): shift
    // each curve's X so its peak (center burst) sits at 0 — the
    // interferogram-view alignment. Applied in gatherCurves (display + CSV
    // export stay WYSIWYG). Meaningless for spectral artifacts (xUnit >= 0).
    bool maxAtZeroIfg = false;
    // "Normalize to 1" (Comparator, spectral artifacts 0-2 only): divide each
    // gathered curve's Y by its own maximum so every curve peaks at 1.0 —
    // overlays of spectra from instruments with arbitrary absolute Y scales.
    // Applied in gatherCurves: plot, tracking cursor, difference compute and
    // CSV export all see the normalized values (WYSIWYG, maxAtZeroIfg
    // contract). Never active for T100 (% has an absolute reference) or
    // interferograms (bipolar signal) — the toggle is gated off and the flag
    // force-cleared on artifact switch / config restore.
    bool normalizeTo1 = false;

    // Comparator selection.
    int artifactSelector = 0;            // ComparatorArtifact index
    std::vector<std::string> comparatorKeys;   // stable keys; empty = all embedded datasets
    // True once the user has toggled a checkbox: an empty comparatorKeys then
    // means "nothing selected", not "all embedded datasets".
    bool comparatorKeysExplicit = false;
    // Per-dataset member pick (multi-member artifacts: raw spectra / T100 / IFG).
    // key = dataset stable key, value = member id ("" / absent = first member).
    std::map<std::string, std::string> memberPicks;

    // Absorbance curves: one record per reference/sample pair. STABLE keys —
    // resolved per use; degraded, never re-pointed.
    std::vector<AbsorbanceCurve> curves;
    // True once a compute ran and produced a ratio for ≥1 curve.
    bool computed = false;
    // Set by any selector/curve mutation; consumed at the top of render() to
    // re-run the synchronous compute.
    bool resultsDirty_ = false;

    // Last-rendered plot X limits (captured each frame in renderPlot) — the
    // "current plot area" source for the export X-range mode.
    double viewXMin = 0.0, viewXMax = 0.0;
    // Export X-range mode: 0 all, 1 current plot area, 2 manual.
    int exportXRangeMode = 0;
    double exportXMin = 0.0, exportXMax = 0.0;

    // ── Difference (Comparator + Absorbance) ──
    // Difference between two of the currently visible curves. Config persists
    // in the experiment config.json (int selectors must NOT be renumbered —
    // JSON stability convention, same as xUnitSelector/yScaleSelector); the
    // curve itself is live-computed every render frame — no pool, no stale
    // overlay.
    bool differenceEnabled = false;
    int  differenceRefIdx = 0;        // index into the visible-curve list
    int  differenceSubIdx = 1;        // index into the visible-curve list
    int  differenceMode = 0;          // 0 signed, 1 absolute
    int  differenceStatsRegion = 0;   // 0 viewbox (current X window), 1 all
    // Live difference result (full-res, post-mode, recomputed every render
    // frame). Public: the experiment save/load free functions read/write the
    // archival copy in the .h5 results datasets.
    std::vector<double> differenceX, differenceY;

    // ── Gathered-curve cache (per-frame recompute elimination) ────────────
    // Revision counter bumped by every mutator of the Absorbance `curves`
    // DISPLAY content: applyYMode, convertXInPlace, applyCurveName (only on
    // an actual change) and computeAbsorbance. Additive — resultsDirty_
    // semantics are untouched.
    std::uint64_t curvesRevision_ = 0;
    // Cached gather of the display curves (full-res, display unit — cursor
    // + export are WYSIWYG). Comparator: re-gather when the fold-signature
    // of the comparatorSources walk changes (incl. each source Workspace's
    // memberRevision); Absorbance: re-copy on curvesRevision_ / yMode / name
    // changes. differenceCurveLabels_ is still rebuilt from the returned
    // vector every frame (renderViewWindow).
    std::vector<ComparatorCurve> gatheredCurves_;
    bool   gatheredValid_ = false;
    std::string gatheredSig_;          // signature gatheredCurves_ was built from
    // dB global reference max — pure function of the gathered curve Y,
    // computed unconditionally at every re-gather (NOT only in dB mode, so
    // toggling dB on with an otherwise-unchanged gather serves a value).
    double gatheredDbRefMax_ = 0.0;
    // dB-transformed display buffers (A2), parallel to gatheredCurves_;
    // keyed on (yScaleSelector==kYScaleDb, dBNormalize, dBRefMax) via the
    // gatheredDb* fields below. Display-only: the gathered curves stay full
    // resolution (the cursor and CSV export read those).
    std::vector<std::vector<double>> gatheredDbY_;
    bool   gatheredDbValid_ = false;
    bool   gatheredDbNormalize_ = false;
    double gatheredDbRefMaxKey_ = 0.0;
    // Cached display-space (min,max) per gathered curve for the Y-axis
    // supplier (RangeCacheEntry, see panels/range_cache.h), parallel to
    // gatheredCurves_. The supplier used to re-scan EVERY curve point by point
    // (with a dB transform per point) on every setupAxes call — i.e. on every
    // hover frame. Invalidated whenever the gather or the dB parameters
    // change; the entry key also carries the y-scale / dB bits, the source
    // pointer/size and an O(1) content stamp.
    std::vector<RangeCacheEntry> gatheredYRange_;
    bool   gatheredYRangeValid_ = false;
    int    gatheredYRangeScale_ = -1;
    bool   gatheredYRangeNormalize_ = false;
    double gatheredYRangeRefMax_ = 0.0;
    // Draw-time max-min decimation caches for the gathered curves, keyed by
    // curve POSITION (DecimationCacheSet::indexKey — see
    // panels/minmax_decimation.{h,cpp}; the drawn lines are decimated, the
    // sources are never touched).
    DecimationCacheSet gatheredDecimate_;
    // Difference cache (A2): the public differenceX/Y ARE the cache value;
    // recompute only when the A1 signature or a difference/dB param changes.
    // Stats stay per-frame (view-window-dependent region mode).
    bool   diffCacheValid_ = false;
    std::string diffSig_;              // gatheredSig_ the difference was built from
    bool   diffDbMode_ = false;        // plot.yScaleSelector == kYScaleDb
    bool   diffDbNormalize_ = false;
    double diffDbRefMax_ = 0.0;
    int    diffRef_ = -1, diffSub_ = -1, diffMode_ = -1;
    bool   diffEnabled_ = false;
    // Draw-time decimation cache for the difference curve (parallel to
    // differenceX/Y, which stay full resolution).
    MinMaxDecimateCache diffDecimate_;

    // Synchronous artifact-based compute (Average/Raw spectra, no FFT pool):
    // per curve, resample the sample onto the reference's overlapping X region
    // and divide (clamped). Idempotent; cheap enough to run on selector change.
    void computeAbsorbance(AppState& s);

    EnvironmentSession(EnvType t, const std::string& name);
    EnvironmentSession(const EnvironmentSession&) = delete;
    EnvironmentSession& operator=(const EnvironmentSession&) = delete;

    void tickAsync() override {}          // synchronous compute; no per-frame poll
    void render() override;              // config window + view window (docked)
    // Tab-selector close: DEACTIVATES the tab only (focus the Session tab) —
    // the instance stays live and listed in the Active Experiments panel.
    // Deletion happens exclusively via requestDelete() from that panel.
    void closeRequest() override;
    // Delete the instance: dirty or persisted experiments confirm via the
    // delete modal; transient clean instances remove directly.
    void requestDelete();
    bool isDirty() const override { return dirty; }
    std::string title() const override { return titleCache_; }
    void onActivate() override {}        // AppLoop sets needsRedraw
    void onDeactivate() override {}      // Phase 4: layout save

    // Rename the experiment (label + window title); marks dirty.
    void rename(const std::string& name);
    // Re-derive the staleness flag from storedFingerprints vs the sources'
    // current params (open tab → parked session; not open → persisted
    // workspace.json). Call at load and after [Compute].
    void updateStaleness(AppState& s);
    // Tab label with dirty star + staleness badge ("Name * ⚠").
    std::string tabLabel() const;

    // yMode toggle: rewrite every curve's curveY from its ratioY — instant.
    void applyYMode();
    // xUnit change: convert every curve's gridX in place (ratios are
    // unit-independent).
    void convertXInPlace();
    // Display label for a curve's source key (open-tab label, embedded-source
    // name, or the raw key).
    std::string sourceLabel(const std::string& key) const;
    // Legend/CSV label for one curve: the user-chosen name, or "Curve N"
    // (N = index+1) when unnamed.
    std::string curveLabel(const AbsorbanceCurve& c, size_t index) const;

    // Extract overlay curves for the selected artifact from the selected
    // datasets (public for the roundtrip test; pure data extraction).
    std::vector<ComparatorCurve> gatherCurves(AppState& s);

    // Comparator dataset-inclusion predicate — the single source of truth
    // shared by gatherCurves and buildCurveSignature (a drift between the
    // gather and its cache signature would freeze the plot on stale data).
    // Explicit keys match verbatim (legacy-tolerant); auto-all = every
    // source embedded in the container.
    bool comparatorIncludes(AppState& s, const std::string& key);

private:
    // Cached display curves for the Viewer (and, force-fresh, for exportCsv).
    // Re-gathers on signature change; renderPlot/difference consumers read
    // the same vector. Full-res, display unit — WYSIWYG.
    const std::vector<ComparatorCurve>& curvesForDisplay(bool forceFresh);
    // Signature of the inputs the gather depends on (fold of the
    // comparatorSources walk / the Absorbance curve records). Deterministic —
    // no point sampling.
    std::string buildCurveSignature();
    // (Re)build gatheredCurves_ + gatheredDbRefMax_; clears the A2 buffers
    // and the difference cache.
    void rebuildGatheredCurves();

    std::string titleCache_;
    // Difference statistics (computed together with the difference curve).
    double differenceMin = 0.0, differenceMax = 0.0;
    double differencePeakPeak = 0.0, differenceStddev = 0.0;
    bool   differenceStatsValid = false;
    // Subplot row-count transition latch (T100 stdWasAvailable_ pattern):
    // LinkAllX resets the shared X to (0,1) when BeginSubplots' row count
    // changes — re-arm the current X window on BOTH transitions.
    bool differenceWasShown_ = false;
    // Curve labels cached at the end of renderViewWindow (the curve vector is
    // local to it) so renderDifferenceWindow — which runs later in the SAME
    // frame — can populate the reference/subtracted comboboxes.
    std::vector<std::string> differenceCurveLabels_;
    // Corrected-IFG derivation (sourceKey#memberId -> OPD axis um, RAM only):
    // rebuilt per entry when the source's correction params change.
    std::map<std::string, std::vector<double>> derivedOpdCache_;
    std::map<std::string, IfgDeriveParams> derivedOpdParams_;
    // Members available in a workspace for one artifact type. For
    // CorrectedInterferogram the persisted group wins; datasets without it
    // fall back to deriving corrected IFGs from the raw group (cached).
    ArtifactInfo artifactInfo(const Workspace& ws, ComparatorArtifact a,
                              const std::string& sourceKey);
    // Correction params for a comparator source: live session when open,
    // else the persisted workspace params, else defaults.
    IfgDeriveParams ifgDeriveParamsFor(const std::string& sourceKey,
                                       const Workspace& ws);
    // OPD axis (um) for an uncorrected IFG member: mirror displacement ×2
    // from the reference detector (view/pipeline algorithm), cached.
    std::vector<double> derivedOpdAxis(const std::string& sourceKey,
                                       const InterferogramMember& m,
                                       const IfgDeriveParams& p);
    // Extract one artifact member (x/y/xUnit/config) for a source key; false
    // when the source is absent or the artifact has no members (mirrors
    // gatherCurves).
    bool extractArtifact(AppState& s, const std::string& key, ComparatorArtifact a,
                         const std::string& memberId, ArtifactMember& out);
    // Compute-time member snapshot for a source (same resolution as
    // extractArtifact); false when the member cannot be resolved.
    bool memberSnapshotForKey(AppState& s, const std::string& key, ComparatorArtifact a,
                              const std::string& memberId, MemberSnapshot& out);
    // Rebuild storedFingerprints (composite keys) from every curve's current
    // ref/sample members. Clears the map first. Called by computeAbsorbance
    // and by updateStaleness as the legacy-format migration (re-baseline).
    void captureSnapshots(AppState& s);
    // Stale-warning overlay on the plot (message box + Recompute button +
    // hover tooltip with staleDetails). Rendered after EndPlot in renderPlot
    // and in the empty-data branch.
    void renderStaleWarning(ImDrawList* dl, const ImVec2& rectMin,
                            const ImVec2& rectMax);
    void renderConfigWindow();           // instanceName (pickers/selectors/comment)
    void renderViewWindow();             // instanceName + " View" (plot)
    void renderAbsorbanceConfig();
    // Trim + commit a curve's nameBuf into its name ("" = back to the auto
    // "Curve N" label); marks dirty. Called on Enter and on focus loss.
    void applyCurveName(AbsorbanceCurve& c);
    void renderComparatorConfig();
    void renderDatasetSelector();        // comparator included-datasets checkbox list
    void renderXUnitButtons();
    void renderYModeButtons();           // Absorbance: T% / A toggle
    void renderYAxisControls();
    void renderYScaleButtons();          // lin/log/dB, gated off for T100/IFG
    void renderCursorToggle();
    // Docked "Plot Ranging" panel (comparator): X unit / Y scale / Y axis /
    // cursor — the spectrum-view navigation block, split into its own window.
    void renderRangingWindow();
    // Real-time difference compute from the visible curves (called inside
    // renderPlot, after the dB params). Synchronous; clears differenceX/Y and
    // invalidates stats on every refusing condition.
    void computeDifference(const std::vector<ComparatorCurve>& curves,
                         bool dBNormalize, double dBRefMax);
    // Min/max/peak-peak/stddev (sample N-1 via RunningStats) over the difference
    // curve; region = viewbox X window or all. Sets differenceStatsValid.
    void computeDifferenceStats();
    // Docked "Difference" panel: enable, reference/subtracted comboboxes,
    // signed/absolute, stats region + statistics display.
    void renderDifferenceWindow();
    // Docked "Export" panel (comparator): X-range mode + manual min/max.
    void renderExportWindow();
    void renderCommentEditor();
    // Comment box height in px: auto-sizes to the wrapped content, never
    // below 10 lines (recomputed every frame, so typing and dock resizes
    // reflow the box automatically).
    float commentBoxHeight() const;
    // Common overlay plot with spectrum-view navigation (locked/tight/all Y,
    // shift+drag range, ESC fit-all, arrows pan, wheel zoom).
    void renderPlot(const std::vector<ComparatorCurve>& curves,
                    const std::string& xLabel, const std::string& yLabel,
                    bool hasGuideline, double guideline, bool showLegend);
    void exportCsv();
};

// Registry ops (main thread). createExperiment auto-names from the monotonic
// counters and activates the new instance. removeExperiment erases + fixes
// activeExperimentIdx (== removed → focus the Session tab).
EnvironmentSession* createExperiment(AppState& s, EnvType t);
void activateExperiment(AppState& s, int idx);
void removeExperiment(AppState& s, int idx);
// Close ALL instances (project switch / go-home); resets the env tab state.
void clearExperiments(AppState& s);
// Project-open helper (main.cpp/session_tab/welcome open paths): load the
// manifest, clear the current experiments, then restore the persisted
// experiments from the file. Returns false on failure (err set).
bool multiWorkspaceOpenProject(AppState& s, const std::string& path, std::string& err);
