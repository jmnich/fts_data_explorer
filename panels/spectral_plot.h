#pragma once

// Unified spectral-plot interaction layer (x axis in cm-1/um/THz).
// One SpectralPlotView per plot owns ALL view/interaction state; the panel
// drives it through the four phases (see class comment). Allan (log-log) and
// Interferogram (OPD/sample X) are intentionally out of scope.

#include "imgui.h"
#include "implot.h"
#include "cursor_overlay.h"
#include "minmax_decimation.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

// Selector values (persisted as ints — do NOT renumber; JSON keys depend on them).
enum : int { kXUnitCmInv = 0, kXUnitUm = 1, kXUnitTHz = 2 };
enum : int { kYScaleLin = 0, kYScaleLog10 = 1, kYScaleDb = 2 };
enum : int { kYModeAll = 0, kYModeTight = 1, kYModeForce = 2 };

// Shared §12 toggle-button: pushes the 3 button colors per button and pops them
// again. Returns true exactly on the frame it is clicked. Used by the selector
// rows in SpectralPlotView and by panel-local toggle pairs (e.g. the Spectrum
// panel's apodization Auto/Manual switch).
inline bool renderToggleButton(const char* label, bool selected) {
    const ImVec4 colActive = ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive);
    const ImVec4 colInactive(0.22f, 0.22f, 0.22f, 0.7f);
    ImGui::PushStyleColor(ImGuiCol_Button,        selected ? colActive : colInactive);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, selected ? colActive : colInactive);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,  colActive);
    const bool clicked = ImGui::Button(label);
    ImGui::PopStyleColor(3);
    return clicked;
}

// ── draw-time max-min decimation (always on, silent) ────────────────────────
// Every data PlotLine is drawn from a frame-local decimated view of its display
// buffer: ~4 points per pixel over the VISIBLE X window, recomputed only when
// the window, the pixel width or the data changes (so zoom/resize are
// pixel-accurate at any scale). Display-only — the sources are never mutated,
// so computations, caches, CSV/-w exports and the tracking cursor keep full
// resolution.
//
// These helpers are the thin ImPlot-aware layer over the decimation LIBRARY in
// panels/minmax_decimation.{h,cpp}: the plot pixel width and the visible X
// window can only be read INSIDE BeginPlot, so they stay here, while every pure
// step (subrange search, chunked min/max envelope, cache key, content stamp)
// lives in the library.
struct DecimatedCurve {
    const double* x = nullptr;
    const double* y = nullptr;
    int count = 0;
};

// Frame-local view of one cached decimation. The pointers belong to the cache
// and stay valid until the next call that touches that same cache.
inline DecimatedCurve decimatedView(const MinMaxDecimateCache& cache) {
    DecimatedCurve out;
    out.x = cache.outX.data();
    out.y = cache.outY.data();
    out.count = static_cast<int>(std::min(cache.outX.size(), cache.outY.size()));
    return out;
}

// Pixel width + visible X window of the plot currently being drawn. MUST be
// called INSIDE BeginPlot, after the axes are set up.
inline void plotDrawWindow(int& pixelWidth, double& visLo, double& visHi) {
    const ImPlotRect lim = ImPlot::GetPlotLimits(ImAxis_X1, ImAxis_Y1);
    pixelWidth = static_cast<int>(ImPlot::GetPlotSize().x);
    visLo = lim.X.Min;
    visHi = lim.X.Max;
}

// Single-curve panels (Average, SNR, Allan slice, interferogram ref/prim/apod):
// decimates through one plain MinMaxDecimateCache. `dataVersion` is a
// caller-supplied content stamp (see displayFingerprint) that keeps the cache
// warm while the content is unchanged. MUST be called INSIDE BeginPlot.
inline DecimatedCurve decimatePlotCurve(const std::vector<double>& x,
                                        const std::vector<double>& y,
                                        long dataVersion,
                                        MinMaxDecimateCache& cache) {
    int pixelWidth = 0;
    double visLo = 0.0, visHi = 0.0;
    plotDrawWindow(pixelWidth, visLo, visHi);
    minMaxDecimate(x, y, pixelWidth, visLo, visHi, dataVersion, cache);
    return decimatedView(cache);
}

// Multi-curve panels (Spectrum per file, T100 per file + std dev, environment
// gather): `set` owns one cache per curve key (DecimationCacheSet, see
// panels/minmax_decimation.{h,cpp}), so the panel never hand-rolls a cache map
// + prune loop.
inline DecimatedCurve decimatePlotCurve(const std::vector<double>& x,
                                        const std::vector<double>& y,
                                        long dataVersion,
                                        DecimationCacheSet& set,
                                        const std::string& key) {
    int pixelWidth = 0;
    double visLo = 0.0, visHi = 0.0;
    plotDrawWindow(pixelWidth, visLo, visHi);
    const MinMaxDecimateCache& cache =
        set.decimate(key, x, y, pixelWidth, visLo, visHi, dataVersion);
    return decimatedView(cache);
}

// Cheap content stamp for decimatePlotCurve — a thin forwarder to the library's
// minmaxdec::displayFingerprint so every panel call site keeps the same name.
inline long displayFingerprint(const std::vector<double>& y, long selectorBits = 0) {
    return minmaxdec::displayFingerprint(y, selectorBits);
}

// Per-frame, panel-supplied configuration. Nothing here is stored.
struct SpectralPlotFrame {
    const char* xLabel = nullptr;   // null -> SpectralPlotView::defaultXLabel(xUnitSelector)
    const char* yLabel = "";        // "" -> no label
    ImPlotFlags plotFlags = ImPlotFlags_NoTitle | ImPlotFlags_NoLegend;
    bool windowFocused = false;     // ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)
    bool yScaleEnabled = true;      // false -> fixed linear Y (T100); log/dB gated off
    bool xUnitEnabled  = true;      // false -> env (owns unit switching) / non-spectral X

    // Data-range suppliers. Return false when there is no plottable data.
    // xDataRange returns the range in the panel's AXIS CONVENTION — may be
    // descending (x0 > x1, env um); the view passes it through as-is.
    // NOTE (L4): ImPlot normalizes every axis limit internally
    // (Range.Min = ImMin(v1, v2), Range.Max = ImMax(v1, v2) — implot_internal.h),
    // so a descending supplier range is rendered ASCENDING. The pass-through
    // preserves the values only; a true descending display would need
    // ImPlotAxisFlags_Invert (follow-up, out of scope).
    // yDataRange must return DISPLAY-space values (after dB/normalize).
    std::function<bool(double&, double&)> xDataRange;
    std::function<bool(double&, double&)> yDataRange;

    // Fired exactly once per X-unit change (after the view's own window
    // conversion): the panel converts cached X data and invalidates/stamps
    // in-flight async work.
    std::function<void(int fromUnit, int toUnit)> onXUnitChanged;

    // Fired on every user-driven view change (ESC / pan / select / unit switch).
    // Contract: the callback must keep FOLLOW-UP frames flowing (e.g.
    // AppState::requestViewChangeRedraw) — the pending X window applies on
    // the next frame and an EndPlot-time tight-Y refit only draws on the
    // frame after; a plain needsRedraw stalls one frame short and the
    // fitted Y waits for the next mouse event.
    std::function<void()> onViewChanged;
};

// Owns all persisted view configuration and transient interaction state for
// one spectral plot, plus the canonical behavior. The panel drives it through
// four phases per frame:
//
//   1. tickPrePlot(f)   — before BeginPlot: ESC, arrow pan, X-unit switch,
//                         Y-scale/Y-mode detection. No ImPlot calls — arming is
//                         deferred to armPendingLimits() so a data-gated early
//                         return can never leak a stale SetNextAxisLimits into
//                         the next plot (ImPlot's NextPlotData is global).
//   1b. armPendingLimits(f) — immediately before BeginPlot, after every early
//                         return: applies the pending X range / Y refit via
//                         ImPlot's SetNext* (SkipItems-guarded so hidden dock
//                         tabs keep the armed range).
//   2. setupAxes(f)     — inside BeginPlot, before data: axis flags, scale,
//                         forced-Y, first-load latch (data-gated), autoscale,
//                         unit-switch clamp, tick limiting.
//   3. tickInPlot(f)    — inside BeginPlot, after data: shift+drag detect/commit.
//   4. captureLimits()  — inside BeginPlot, before EndPlot: mirrors the actual
//                         limits into manualX*/savedY* (skipped while a pending
//                         range is armed).
//
// Between 2 and 3 the panel draws its data and any panel-specific overlays.
// drawSelectionOverlay renders the shift+drag visualization (call between
// tickInPlot and captureLimits). The abstraction never touches data vectors —
// it communicates through the frame's range suppliers and callbacks.
class SpectralPlotView {
public:
    // ── persisted view configuration (JSON keys unchanged) ─────────────────
    int xUnitSelector     = kXUnitCmInv;
    int prevXUnitSelector = kXUnitCmInv;   // change-detection latch (synced)
    int yScaleSelector     = kYScaleLin;
    int prevYScaleSelector = kYScaleLin;   // synced (matches current ctors)
    int yAxisMode          = kYModeAll;
    int prevYAxisMode      = kYModeAll;    // synced — NOT -1 (no spurious first refit)
    double forcedYMin = 0.0;
    double forcedYMax = 1.0;

    // ── zoom window (manualXMin/Max persisted; rest transient) ─────────────
    double manualXMin = 0.0;
    double manualXMax = 0.0;      // valid iff manualXMin < manualXMax
    bool shouldAutoscale    = true;
    bool firstLoadCompleted = false;
    double savedYMin = 0.0;       // last-rendered Y limits (tick limiting)
    double savedYMax = 0.0;

    // ── transient interaction state ─────────────────────────────────────────
    double pendingNextXMin = 0.0; // one-shot pre-BeginPlot X range; valid iff min < max
    double pendingNextXMax = -1.0;
    bool   xUnitSwitchedThisFrame = false;
    double convertedXMin = 0.0;   // converted window, clamped in-plot after data
    double convertedXMax = 0.0;
    bool   isSelectingXRange = false;
    double selectionStartX = 0.0;
    double selectionEndX   = 0.0;
    bool leftArrowPressedLastFrame  = false;
    bool rightArrowPressedLastFrame = false;
    bool leftArrowHandleFlag  = false;
    bool rightArrowHandleFlag = false;

    // NOTE: manualYMin/Max and showTrackingCursor are intentionally NOT here
    // (dead field removed; cursor flag stays panel-level).

    // ── phases ──────────────────────────────────────────────────────────────
    void reset();                                  // ALL members to defaults (incl. selectors)
    void tickPrePlot(const SpectralPlotFrame& f);  // before BeginPlot
    void armPendingLimits(const SpectralPlotFrame& f); // immediately before BeginPlot
    void setupAxes(const SpectralPlotFrame& f);    // inside BeginPlot, before data
    void tickInPlot(const SpectralPlotFrame& f);   // inside BeginPlot, after data
    void drawSelectionOverlay(const char* idSuffix);
    void captureLimits();                          // inside BeginPlot, before EndPlot

    // ── UI helpers (toggle-button rows, IMGUI_GUIDE §12) ────────────────────
    // Each returns true when the selector changed (panel sets needsRedraw).
    bool renderXUnitButtons(const char* idSuffix);
    bool renderYScaleButtons(const char* idSuffix, bool withDb);
    bool renderYModeButtons(const char* idSuffix);

    // ── cross-view helpers ("Match X to Spectrum View") ─────────────────────
    // Adopt newUnit WITHOUT arming the tick-time conversion (caller converts
    // its data). Returns true on change, previous unit in prevUnitOut.
    bool adoptXUnit(int newUnit, int& prevUnitOut);
    // Copy the source's zoom window (already in OUR unit space) and arm it.
    void copyXRangeFrom(const SpectralPlotView& src);
    // Clamp the manual + pending X window to [lo, hi] (ascending data range).
    // Empty intersection falls back to the full [lo, hi]. Call right after
    // copyXRangeFrom so a copied window that misses the panel's data shows the
    // data instead of empty space.
    void clampPendingToRange(double lo, double hi);

    // ── small utilities ─────────────────────────────────────────────────────
    bool hasManualX() const { return manualXMin < manualXMax; }
    double xViewLo() const { return manualXMin < manualXMax ? manualXMin : manualXMax; }
    double xViewHi() const { return manualXMin < manualXMax ? manualXMax : manualXMin; }
    bool yForceActive() const { return yAxisMode == kYModeForce && forcedYMin < forcedYMax; }

    static const char* defaultXLabel(int unit);   // cm-1 / µm / THz labels
    // "Nice" tick step limiting for one axis (labels only): shared by every
    // SpectralPlotView-driven panel so stacked sub-plots can match the
    // primary plot's X tick density (e.g. the difference plot).
    static void setupAxisTicksLimited(ImAxis axis, double min, double max,
                                      int maxTicks = 12);
    // Tracking-cursor header split into segments (CursorHeaderSeg in
    // cursor_overlay.h) so the overlay composes panel-specific headers.
    // Returns the number of segments written (<= maxSegs).
    static int formatCursorHeader(double x, int unit, CursorHeaderSeg* out, int maxSegs);
};
