// Interferogram View + Interferogram config panel (Phase-1 M1.2c).
#include "panels.h"
#include "theme.h"
#include "app_state.h"
#include "ui/window.h"
#include "spectral_toolbox.h"
#include "apodization.h"
#include "workspace_reader.h"
#include "interferogram_trim.h"   // InterferogramTrim / computeTrimRange / trimIsIdentity
#include "cursor_overlay.h"
#include "spectral_plot.h"   // decimatePlotCurve / displayFingerprint
#include "hdf/workspace.h"
#include <imgui.h>
#include "imgui_internal.h"   // ImGui::GetActiveID (trim-slider drag/commit split)
#include "implot.h"
#include <algorithm>
#include <cstdio>
#include <iostream>
#include <limits>
#include <vector>

namespace {

// Hilbert (corrected) OPD axis in um of the first selected file, or nullptr
// when the file has no cached axis. Only meaningful in OPD X mode.
const std::vector<double>* hilbertXOfPrimary(const AppState& app) {
    if (app.active == nullptr || app.active->selectedFilenames.empty()) return nullptr;
    auto it = app.active->hilbertXCache.find(app.active->selectedFilenames[0]);
    if (it == app.active->hilbertXCache.end() || it->second.empty()) return nullptr;
    return &it->second;
}

// OPD (um) covered by ONE window sample — the factor that converts the Manual
// apodization shift into samples for the overlay:
//  - OPD X mode: the spacing of the displayed OPD axis (hilbX, um) times the
//    overlay's index ratio (window sample j is drawn at hilbX index j*ratio).
//  - sample-number X mode: the round-trip OPD per sample, refLaser/2 um
//    (refLaserTextbox is in um).
// A missing/absent axis falls back to the sample-number convention.
double overlayDeltaUm(std::size_t apodN, const AppState& app,
                      const std::vector<double>* hilbX) {
    if (app.active == nullptr) return 0.0;
    const double refLaserUm = static_cast<double>(app.active->spectrum.refLaserTextbox);
    const double nominalPerSample = (refLaserUm > 0.0) ? refLaserUm / 2.0 : 0.0;
    if (app.active->xAxisBase != 1 || hilbX == nullptr || hilbX->size() < 2 || apodN == 0) {
        // Sample-num mode: use the cached corrected axis (um) when present —
        // its spacing is the true um-per-sample (the reference fringe spacing,
        // not a nominal refLaser/2); fall back to the nominal value only when
        // no axis has been built yet.
        if (!app.active->selectedFilenames.empty()) {
            auto it = app.active->hilbertXCache.find(app.active->selectedFilenames.front());
            if (it != app.active->hilbertXCache.end() && it->second.size() >= 2)
                return (it->second.back() - it->second.front()) /
                       static_cast<double>(it->second.size() - 1);
        }
        return nominalPerSample;
    }
    const double spacing = (hilbX->back() - hilbX->front()) /
                           static_cast<double>(hilbX->size() - 1);
    const double ratio = static_cast<double>(hilbX->size()) / static_cast<double>(apodN);
    return spacing * ratio;
}

// Full-res peak index (raw primary if available, else loaded), cached per
// fileId — replaces the per-frame std::max_element over every file's raw
// detector. Keyed on the source vector sizes (content is immutable once
// loaded, so sizes are a sufficient change proxy — see the WorkspaceSession
// cache-declaration invariant).
size_t cachedPeakIdx(WorkspaceSession& ws, size_t i, const std::string& fileId) {
    const bool useRaw = i < ws.rawDataCache.size() && !ws.rawDataCache[i].primaryDetector.empty();
    const std::vector<double>& src = useRaw ? ws.rawDataCache[i].primaryDetector
                                            : ws.loadedData[i].primaryDetector;
    auto& e = ws.peakIdxCache[fileId];
    if (e.srcSize != src.size() || e.loadedSize != ws.loadedData[i].primaryDetector.size()) {
        auto peakIt = std::max_element(src.begin(), src.end());
        e.idx = static_cast<size_t>(std::distance(src.begin(), peakIt));
        e.srcSize = src.size();
        e.loadedSize = ws.loadedData[i].primaryDetector.size();
    }
    return e.idx;
}

// "Zero at" offset in SAMPLE-index space for file i (Start 0 / Mid (n-1)/2 /
// Max the full-res peak index). Extracted from the render lambda so EVERY
// consumer — plot-X cache, autoscale windows, peak markers, apodization
// overlay and the trim info labels — derives the offset from one definition
// and lands on exactly the same axis. `peakPositions` is filled only for the
// Max anchor (empty otherwise), as in the render function.
double sampleZeroOffsetAt(const WorkspaceSession& ws, size_t i,
                          const std::vector<size_t>& peakPositions) {
    if (ws.zeroAt == WorkspaceSession::kZeroAtMax && i < peakPositions.size())
        return static_cast<double>(peakPositions[i]);
    if (ws.zeroAt == WorkspaceSession::kZeroAtMid && i < ws.loadedData.size()) {
        const auto& d = ws.loadedData[i];
        // Primary length unless it is empty (reference-only record).
        const double n = static_cast<double>(d.primaryDetector.empty()
            ? d.referenceDetector.size() : d.primaryDetector.size());
        return (n > 0.0) ? (n - 1.0) * 0.5 : 0.0;
    }
    return 0.0;
}

// "Zero at" offset on the hilbert (corrected) OPD axis of file i (Start 0 /
// Mid (front+back)/2 / Max the peak's OPD value). Same extraction rationale
// as sampleZeroOffsetAt.
double opdZeroOffsetAt(const WorkspaceSession& ws, size_t i,
                       const std::vector<double>& hx,
                       const std::vector<size_t>& peakPositions) {
    if (hx.empty()) return 0.0;
    if (ws.zeroAt == WorkspaceSession::kZeroAtMax && i < peakPositions.size() &&
        peakPositions[i] < hx.size())
        return hx[peakPositions[i]];
    if (ws.zeroAt == WorkspaceSession::kZeroAtMid)
        return 0.5 * (hx.front() + hx.back());
    return 0.0;
}

// Evict plot-X / peak entries for files no longer selected. The caches are
// keyed per fileId and would otherwise grow for every file ever visited —
// each plot-X entry holds two full-length arrays (up to ~800 KB per file at
// 50k points). The selection is capped at MAX_SELECTABLE_FILES, so the
// per-frame scan is cheap. Re-selecting a file simply rebuilds its entry.
void pruneUnselectedIfgCaches(WorkspaceSession& ws) {
    const auto selected = [&ws](const std::string& id) {
        return std::find(ws.selectedFilenames.begin(), ws.selectedFilenames.end(), id) !=
               ws.selectedFilenames.end();
    };
    for (auto it = ws.ifgPlotXCache.begin(); it != ws.ifgPlotXCache.end();) {
        if (selected(it->first)) ++it;
        else it = ws.ifgPlotXCache.erase(it);
    }
    for (auto it = ws.peakIdxCache.begin(); it != ws.peakIdxCache.end();) {
        if (selected(it->first)) ++it;
        else it = ws.peakIdxCache.erase(it);
    }
}

// True when two apodization parameter sets build the same window: every field
// Apodization::createWindow / windowCenterIndex reads (shape parameters, the
// Rectangular symmetry mode and the placement pair mode + absolute shift).
bool sameApodParams(const ApodizationParams& a, const ApodizationParams& b) {
    return a.gaussSigma == b.gaussSigma && a.rectWidth == b.rectWidth &&
           a.nortonBeerFwhm == b.nortonBeerFwhm &&
           a.dolphChebyshevAt == b.dolphChebyshevAt &&
           a.hammingAlpha == b.hammingAlpha && a.kaiserBeta == b.kaiserBeta &&
           a.rectAsymMode == b.rectAsymMode && a.apodMode == b.apodMode &&
           a.apodShiftUm == b.apodShiftUm;
}

// True when two trim settings resolve to the same sample window: every field
// computeTrimRange (workspace/interferogram_trim.h) reads. Part of the overlay
// key, because the window is fitted to the TRIMMED fragment.
bool sameTrim(const InterferogramTrim& a, const InterferogramTrim& b) {
    return a.enabled == b.enabled && a.center == b.center &&
           a.windowPercent == b.windowPercent && a.asymPercent == b.asymPercent;
}

// Apodization parameters AS the overlay draws them: the stored shift is
// replaced by the live slider value while the shift widget is being dragged
// (Spectrum::apodShiftLive), so the key below tracks every drag frame while
// leaving the stored value — and the spectrum recompute — untouched.
ApodizationParams overlayApodParams(const AppState& app) {
    ApodizationParams params = app.active->spectrum.apodizationParams;
    if (app.active->spectrum.apodShiftLive)
        params.apodShiftUm = app.active->spectrum.apodShiftLiveUm;
    return params;
}

// Live trim-slider drag state (C8). The trim percent sliders edit these
// display values while dragged and commit into `active->ifgTrim` only on
// release, so the Spectrum panel's param fingerprint (slots 10-13) changes
// once per drag instead of every drag frame (which dropped + resubmitted a
// full FFT per displayed file per frame). The overlays read the dragged
// values through overlayTrim() below, so the red mask — and the apodization
// window fitted to the trimmed fragment — still tracks the drag live.
// File-local because the per-session equivalent would have to live in
// WorkspaceSession; `session` scopes the state to the workspace the drag
// started on (session tabs share this translation unit's state).
struct TrimSliderDragState {
    const WorkspaceSession* session = nullptr;
    float windowDisp = 100.0f;   // window-% slider display value
    float asymDisp = 50.0f;      // asym-% slider display value
    bool windowActive = false;   // window slider active at its last widget call
    bool asymActive = false;     // asym slider active at its last widget call
};
TrimSliderDragState trimDragState;

// `active->ifgTrim` as the overlays draw it: the stored trim with the live
// slider values substituted while a drag is in progress (mirrors
// overlayApodParams for the apod shift). The STORED trim — and with it every
// fingerprint and calc read path — still changes only on release.
InterferogramTrim overlayTrim(const AppState& app) {
    InterferogramTrim trim = app.active->ifgTrim;
    if (trimDragState.session == app.active) {
        if (trimDragState.windowActive) trim.windowPercent = trimDragState.windowDisp;
        if (trimDragState.asymActive) trim.asymPercent = trimDragState.asymDisp;
    }
    return trim;
}

/// Overlay X ramp: window sample j is drawn at the plot position of DATA
/// sample `first + j`, where `first` is the first sample of the TRIMMED
/// fragment the window is fitted to (0 when trimming is disabled), shifted by
/// the SAME "Zero at" offset the plot X arrays use (Start 0, Mid (n-1)/2 or
/// (front+back)/2, Max the peak). O(n) — it only runs when the overlay key
/// changes (see ensureApodOverlay).
void fillApodOverlayX(const AppState& app, const std::vector<double>* hilbX,
                      double zeroOffset, std::size_t first, std::size_t samples,
                      std::vector<double>& outX) {
    outX.resize(samples);
    const bool opdX = app.active->xAxisBase == 1 && hilbX != nullptr &&
                      !hilbX->empty();
    if (opdX) {
        const double ratio = static_cast<double>(hilbX->size()) /
            static_cast<double>(app.active->loadedData[0].primaryDetector.size());
        for (std::size_t j = 0; j < samples; j++) {
            std::size_t idx =
                static_cast<std::size_t>(static_cast<double>(first + j) * ratio);
            if (idx >= hilbX->size()) idx = hilbX->size() - 1;
            outX[j] = (*hilbX)[idx] - zeroOffset;
        }
    } else {
        // Sample-num X (the offset is 0 in the Start anchor, so with first == 0
        // this stays the historical plain index ramp).
        for (std::size_t j = 0; j < samples; j++)
            outX[j] = static_cast<double>(first + j) - zeroOffset;
    }
}

/// Window coefficients, data-scaled amplitude and X ramp of the apodization
/// overlay, fitted to the TRIMMED fragment of `primary` under `trim`.
///
/// The calc pipeline apodizes only the windowed samples (workspaceReadForCalc
/// slices before processSpectrum*), so the drawing follows the computation:
/// the window is `count` samples long, centred on the fragment's own peak
/// (Auto) or on the fragment midpoint (Manual, (n-1)/2 of the window length),
/// scaled by the fragment's maximum and drawn from data sample `first` on.
/// An identity trim resolves to {0, n} — full length, full-array peak and
/// maximum, ramp starting at 0 — so the overlay is bit-identical to the
/// untrimmed build.
void fitApodOverlayToTrim(WorkspaceSession::IfgApodOverlayEntry& e,
                          const AppState& app, const std::vector<double>& primary,
                          const std::vector<double>* hilbX,
                          const InterferogramTrim& trim, double zeroOffset,
                          ApodizationWindow window, const ApodizationParams& params) {
    const std::size_t n = primary.size();
    const std::size_t peakIdx = static_cast<std::size_t>(
        std::max_element(primary.begin(), primary.end()) - primary.begin());
    // Identity trim => {0, n}: window length, centre and ramp unchanged.
    const TrimIndexRange trimR = computeTrimRange(n, peakIdx, trim);
    const std::size_t wn = trimR.count;   // window length = trimmed sample count
    const auto segBegin = primary.begin() + trimR.first;
    const auto segEnd = segBegin + trimR.count;
    // Peak of the TRIMMED fragment (Auto centre), window-relative.
    const std::size_t peakTrimRel = static_cast<std::size_t>(
        std::max_element(segBegin, segEnd) - segBegin);
    const double centerIdx = Apodization::windowCenterIndex(
        wn, peakTrimRel, overlayDeltaUm(wn, app, hilbX), params);
    e.windowY = Apodization::createWindow(window, wn, centerIdx, params);
    const double scale = *std::max_element(segBegin, segEnd);
    if (scale > 0.0) {
        for (auto& v : e.windowY) v *= scale;
    }
    fillApodOverlayX(app, hilbX, zeroOffset, trimR.first, wn, e.overlayX);
}

/// (Re)build the apodization-window overlay when its key changed.
///
/// Everything here is O(n) — createWindow, the two data scans (peak index and
/// maximum amplitude) and the overlay X ramp — and the old code rebuilt all of
/// it (plus a per-frame-local decimation call that could never hit) on EVERY
/// frame. Cached in WorkspaceSession::IfgApodOverlayEntry, keyed on the data
/// pointer/size/content stamp, the full apodization setting (including the
/// live drag value), the "Zero at" anchor, the X-axis mode, the plotted-X
/// offset, the corrected OPD axis the overlay maps onto AND the interferogram
/// trim: the overlay key includes the trim because the window is fitted to the
/// TRIMMED fragment (only that fragment is apodized by the calc pipeline).
/// `zeroOffset` is the O(1) "Zero at" offset the plot X arrays use.
void ensureApodOverlay(const AppState& app, double zeroOffset) {
    WorkspaceSession& ws = *app.active;
    const std::vector<double>& primary = ws.loadedData[0].primaryDetector;
    const std::vector<double>* hilbX = hilbertXOfPrimary(app);
    const ApodizationParams params = overlayApodParams(app);
    const InterferogramTrim trimView = overlayTrim(app);   // live drag value
    const auto window = static_cast<ApodizationWindow>(ws.spectrum.apodizationSelector);
    const bool hasHilb = hilbX != nullptr;
    const size_t hilbSize = hasHilb ? hilbX->size() : 0;
    const double* hilbSrc = hasHilb ? hilbX->data() : nullptr;
    const float refLaserUm = ws.spectrum.refLaserTextbox;
    const long stamp = displayFingerprint(primary);

    WorkspaceSession::IfgApodOverlayEntry& e = ws.ifgApodOverlay;
    const bool reusable = e.src == primary.data() && e.srcSize == primary.size() &&
        e.srcStamp == stamp && e.window == window &&
        sameApodParams(e.params, params) && e.zeroAt == ws.zeroAt &&
        e.axisBase == ws.xAxisBase && e.zeroOffset == zeroOffset &&
        e.hasHilb == hasHilb && e.hilbSize == hilbSize &&
        e.hilbSrc == hilbSrc && e.refLaserUm == refLaserUm &&
        sameTrim(e.trim, trimView);
    if (reusable) return;

    e.src = primary.data();
    e.srcSize = primary.size();
    e.srcStamp = stamp;
    e.window = window;
    e.params = params;
    e.zeroAt = ws.zeroAt;
    e.axisBase = ws.xAxisBase;
    e.zeroOffset = zeroOffset;
    e.hasHilb = hasHilb;
    e.hilbSize = hilbSize;
    e.hilbSrc = hilbSrc;
    e.refLaserUm = refLaserUm;
    e.trim = trimView;

    fitApodOverlayToTrim(e, app, primary, hilbX, trimView, zeroOffset,
                         window, params);
    e.decimate = MinMaxDecimateCache();
}

/// Red "trimmed away" mask for ONE interferogram plot.
///
/// The two slabs outside the trim window are drawn as translucent fills between
/// the plot's current Y limits — annotation only. `plotX` is this plot's cached
/// FULL-RESOLUTION plot-X array (already shifted by the "Zero at" offset, i.e.
/// exactly what the curve is drawn against) and `n` the sample count the trim
/// range is computed on; every index is clamped into `plotX` so a reference
/// axis shorter than the primary one stays in bounds. `primaryFull` supplies the
/// trim "Max" centre — no drawing data is ever sliced (display stays untrimmed,
/// full resolution). The fills carry ImPlotItemFlags_NoFit so AutoFit/RangeFit Y
/// and the X autoscale never see them (IMGUI_GUIDE §19: an annotation must not
/// perturb the fitted extents).
void drawTrimMaskOverlay(const std::vector<double>& plotX, std::size_t n,
                         const InterferogramTrim& trim,
                         const std::vector<double>& primaryFull) {
    if (trimIsIdentity(trim) || n == 0 || plotX.empty()) return;
    const TrimIndexRange r = computeTrimRange(n, trimPeakIndex(primaryFull), trim);
    const std::size_t first = std::min(r.first, plotX.size() - 1);
    const std::size_t last =
        std::min(std::min(r.first + r.count, n), plotX.size()) - 1;
    if (last <= first) return;
    // Same precedent as the selection fill: the current Y span of THIS plot.
    const double plotYMin = ImPlot::GetPlotLimits().Y.Min;
    const double plotYMax = ImPlot::GetPlotLimits().Y.Max;
    const double plotXMin = ImPlot::GetPlotLimits().X.Min;
    const double plotXMax = ImPlot::GetPlotLimits().X.Max;
    if (plotYMin >= plotYMax) return;
    const double yLow[2] = {plotYMin, plotYMin};
    const double yUp[2] = {plotYMax, plotYMax};
    ImPlotSpec spec;
    spec.FillColor = ImVec4(1.0f, 0.0f, 0.0f, 0.18f);   // red = trimmed away
    spec.Flags = ImPlotItemFlags_NoFit;
    const double leftX[2] = {plotXMin, plotX[first]};
    if (leftX[0] < leftX[1])
        ImPlot::PlotShaded("##TrimMaskL", leftX, yLow, yUp, 2, spec);
    const double rightX[2] = {plotX[last], plotXMax};
    if (rightX[0] < rightX[1])
        ImPlot::PlotShaded("##TrimMaskR", rightX, yLow, yUp, 2, spec);
}

// Concrete trim-window positions on the PLOTTED X axis of the first selected
// file (file 0) — the read-only labels shown under the trim sliders. The X
// mapping mirrors plotXFor()'s PRIMARY-curve construction exactly (sample
// index minus the "Zero at" offset, or the proportional hilbert-OPD map minus
// its offset, indices clamped into the plotted array like drawTrimMaskOverlay
// does), so the numbers line up with the red trim mask the view panel draws.
// Display-only: nothing here feeds the calc path or any cache.
struct TrimInfoPositions {
    bool   valid = false;
    double maxPos = 0.0;      ///< plotted X of the signal maximum
    double centerPos = 0.0;   ///< plotted X of the trim centre (Mid / Max)
    double leftPos = 0.0;     ///< plotted X of the first kept sample
    double rightPos = 0.0;    ///< plotted X of the last kept sample
    double windowSize = 0.0;  ///< rightPos - leftPos, in axis units
};

TrimInfoPositions computeTrimInfoPositions(AppState& app,
                                           const InterferogramTrim& trim) {
    TrimInfoPositions out;
    if (app.active == nullptr) return out;
    WorkspaceSession& ws = *app.active;
    if (ws.loadedData.empty() || ws.selectedFilenames.empty()) return out;
    const auto& prim = ws.loadedData[0].primaryDetector;
    if (prim.empty()) return out;
    const size_t n = prim.size();
    const size_t peakIdx = trimPeakIndex(prim);
    const TrimIndexRange r = computeTrimRange(n, peakIdx, trim);
    if (r.count == 0) return out;

    // plotXFor()'s primary-X length: min(ref_end, primary size), with ref_end
    // taken from file 0 (the render function uses file 0's ref_end for every
    // file's plot-X arrays).
    const size_t refEnd = ws.datasetInfo.hasReferenceChannel
        ? ws.loadedData[0].referenceDetector.size()
        : ws.loadedData[0].dataSize();
    const size_t xN = std::min(refEnd, n);
    if (xN == 0) return out;

    // "Zero at" peak positions — filled only for the Max anchor, as in the
    // render function (raw primary if available, else loaded: cachedPeakIdx).
    std::vector<size_t> peakPositions;
    if (ws.zeroAt == WorkspaceSession::kZeroAtMax)
        peakPositions.push_back(cachedPeakIdx(ws, 0, ws.selectedFilenames[0]));

    // OPD mode plots nothing without a cached hilbert axis (plotXFor's
    // hasHilb gate) — the labels stay invalid in that case too.
    const bool opdMode = (ws.xAxisBase == 1);
    const std::vector<double>* hilbX = nullptr;
    if (opdMode) {
        hilbX = hilbertXOfPrimary(app);
        if (hilbX == nullptr) return out;
    }
    const double ratio = opdMode
        ? static_cast<double>(hilbX->size()) / static_cast<double>(n) : 0.0;
    const double zeroOff = opdMode ? opdZeroOffsetAt(ws, 0, *hilbX, peakPositions)
                                   : sampleZeroOffsetAt(ws, 0, peakPositions);
    const auto plotXAt = [&](size_t j) -> double {
        j = std::min(j, xN - 1);
        if (!opdMode) return static_cast<double>(j) - zeroOff;
        size_t idx = static_cast<size_t>(static_cast<double>(j) * ratio);
        if (idx >= hilbX->size()) idx = hilbX->size() - 1;
        return (*hilbX)[idx] - zeroOff;
    };

    const size_t first = std::min(r.first, xN - 1);
    const size_t last = std::min(r.first + r.count - 1, xN - 1);
    // Same centre formula computeTrimRange uses (Max = signal peak, Mid =
    // geometric middle index).
    const size_t centerIdx = (trim.center == kTrimCenterMax)
        ? std::min(peakIdx, n - 1) : (n - 1) / 2;
    out.maxPos = plotXAt(peakIdx);
    out.centerPos = plotXAt(centerIdx);
    out.leftPos = plotXAt(first);
    out.rightPos = plotXAt(last);
    out.windowSize = out.rightPos - out.leftPos;
    out.valid = true;
    return out;
}

/// Batch-panel recompute kick after an interferogram-trim edit.
///
/// Trimming changes the FFT input of every batch artifact, so they go stale.
/// requestRecomputeChain accepts ONE target at a time (it ignores requests
/// while a chain is already running), so the first already-outdated panel is
/// recomputed here and the others keep their in-plot "Stale data: Recompute"
/// button. The Spectrum panel needs no kick — it invalidates through its param
/// fingerprint.
void kickTrimRecompute(AppState& app) {
    if (!app.hasWorkspace() || app.active == nullptr) return;
    const PanelKind panels[4] = {PanelKind::Average, PanelKind::Snr,
                                 PanelKind::Allan, PanelKind::T100};
    for (PanelKind kind : panels) {
        bool outdated = false;
        switch (kind) {
            case PanelKind::Average: outdated = averageOutdated(app); break;
            case PanelKind::Snr:     outdated = snrOutdated(app);     break;
            case PanelKind::Allan:   outdated = allanOutdated(app);   break;
            case PanelKind::T100:    outdated = t100Outdated(app);    break;
            default: break;
        }
        if (!outdated) continue;
        requestRecomputeChain(app, kind);
        return;
    }
}

/// Every trim edit takes the same follow-up: kick the downstream recompute and
/// ask for a redraw (the mask overlay and the plot need the new frame).
void trimEdited(AppState& app) {
    kickTrimRecompute(app);
    app.requestViewChangeRedraw();
}

/// One trim percentage slider row (label already drawn by the caller) plus the
/// precision textbox directly below it.
///
/// Drag/commit split (C8): the slider edits the file-local display value in
/// trimDragState, NOT `active->ifgTrim` — the stored field changes once, on
/// ImGui::IsItemDeactivatedAfterEdit() (release or keyboard commit), so the
/// Spectrum panel's param fingerprint (slots 10-13, currentSpectrumParams)
/// invalidates once per drag instead of every drag frame (which dropped and
/// resubmitted a full FFT per displayed file per frame). While the drag is
/// active the value stays published in trimDragState and overlayTrim()
/// substitutes it for the overlays, so the red mask keeps tracking the drag
/// (the same pattern as the Spectrum apod-shift slider, panels/spectrum.cpp).
/// The batch recompute kick runs on the commit frame only.
///
/// The textbox (inputId) edits the SAME display value with 4 significant
/// digits (%.4g) at the slider's exact left edge and width. It commits on
/// Enter/defocus only (IsItemDeactivatedAfterEdit) — never per keystroke, so
/// typing cannot retrigger the fingerprint per character — and clamps to the
/// persisted 0..100 range. While EITHER widget is active the live value stays
/// published (wasActive -> overlayTrim()), so the mask and the info labels
/// track typing as well as dragging.
void renderTrimPercentRow(AppState& app, const char* sliderId,
                          const char* inputId,
                          const char* tooltip, float InterferogramTrim::*field,
                          float TrimSliderDragState::*dispField,
                          bool TrimSliderDragState::*activeField) {
    if (trimDragState.session != app.active) {
        // First frame / session switch: adopt the stored values, no drag.
        trimDragState.session = app.active;
        trimDragState.windowDisp = app.active->ifgTrim.windowPercent;
        trimDragState.asymDisp = app.active->ifgTrim.asymPercent;
        trimDragState.windowActive = trimDragState.asymActive = false;
    }
    float& stored = app.active->ifgTrim.*field;
    float& disp = trimDragState.*dispField;
    bool& wasActive = trimDragState.*activeField;
    const ImGuiID id = ImGui::GetID(sliderId);
    const ImGuiID inputWidgetId = ImGui::GetID(inputId);
    const ImGuiID activeId = ImGui::GetActiveID();
    // Resync the display value from the stored trim only when NEITHER widget
    // is active now nor was active at its last widget call — on a release
    // frame the dragged/typed value is still needed for the commit below.
    // The idle-frame resync is also what picks up external ifgTrim writes
    // (workspace restore, session park/resume).
    if (activeId != id && activeId != inputWidgetId && !wasActive)
        disp = stored;
    const float rowX = ImGui::GetCursorPosX();
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
    ImGui::SliderFloat(sliderId, &disp, 0.0f, 100.0f, "%.1f %%");
    const bool released = ImGui::IsItemDeactivatedAfterEdit();
    const float sliderW = ImGui::GetItemRectSize().x;
    if (ImGui::GetActiveID() == id) {
        // Drag in progress: the overlays read disp via overlayTrim(); only a
        // redraw is needed — the stored trim stays untouched until release.
        app.requestViewChangeRedraw();
    }
    if (released) {
        stored = disp;     // one fingerprint change per drag, on release
        trimEdited(app);   // batch recompute kick + redraw
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tooltip);

    // Precision textbox: next line, same left edge and width as the slider.
    ImGui::SetCursorPosX(rowX);
    ImGui::SetNextItemWidth(sliderW);
    ImGui::InputFloat(inputId, &disp, 0.0f, 0.0f, "%.4g %%");
    const bool inputCommitted = ImGui::IsItemDeactivatedAfterEdit();
    if (ImGui::GetActiveID() == inputWidgetId)
        app.requestViewChangeRedraw();
    if (inputCommitted) {
        stored = std::clamp(disp, 0.0f, 100.0f);
        disp = stored;
        trimEdited(app);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tooltip);
    // "Active" now covers both widgets: overlayTrim() publishes the live
    // value while either is being edited, and the resync above stays off
    // until the edit commits.
    wasActive = (ImGui::GetActiveID() == id ||
                 ImGui::GetActiveID() == inputWidgetId);
}

} // namespace

void renderInterferogramPanel() {
        bool isMainWindowFocused = false;
        ImGui::Begin("Interferogram View");
        isMainWindowFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);

        // Release the cached apodization overlay (two full-length vectors) as
        // soon as its source data is gone — the workspace-reset path clears
        // loadedData, so the overlay can never be reused and would otherwise
        // hold a full-resolution copy of a closed workspace for the session's
        // lifetime.
        if ((!appState.active->dataLoaded || appState.active->loadedData.empty()) &&
            !appState.active->ifgApodOverlay.windowY.empty()) {
            appState.active->ifgApodOverlay = WorkspaceSession::IfgApodOverlayEntry();
        }
        
        // Handle ESC key to reset zoom (only when main window is focused)
        if (isMainWindowFocused && appState.active->dataLoaded && ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            // Reset X-axis zoom when ESC is pressed (only for main window)
            appState.active->zoomRange = {0, 0};
            appState.active->shouldAutoscale = true; // Always force redraw with full range when ESC is pressed
            appState.active->pendingIfgXRestore = false; // explicit reset beats a not-yet-applied restore
            // X resets same-frame (SetupAxisLimits), but the Auto-fit-Y refit
            // (RangeFit — "on") lands at EndPlot and only draws on the NEXT
            // frame — arm it so the fitted Y shows without a mouse move.
            appState.requestViewChangeRedraw();
        }

        // A restored window is only meaningful in the axis convention it was
        // captured under. If that changed before the first data-bearing render
        // (hidden dock tab + user toggle), drop the latch so the autoscale owns
        // the view instead of applying a stale frame. A forced X refit beats the
        // restore outright — otherwise the !pendingIfgXRestore guard below would
        // skip the branch that clears forceXAutofit and strand it for the next
        // frame.
        if (appState.active->pendingIfgXRestore &&
            (appState.active->forceXAutofit ||
             appState.active->xAxisBase != appState.active->ifgRestoreAxisBase ||
             appState.active->zeroAt != appState.active->ifgRestoreZeroAt)) {
            appState.active->pendingIfgXRestore = false;
        }
        
        if (appState.active->dataLoaded && !appState.active->loadedData.empty()) {
            if (!appState.active->datasetInfo.hasInterferograms) {
                ImGui::Text("Interferograms not available for this data type.");
            } else {
            // Y-axis limits are now handled by the auto-fit toggle
            // When autoFitYAxis is true, ImPlot will auto-calculate Y-axis limits
            // When autoFitYAxis is false, we use the manually calculated limits
            pruneUnselectedIfgCaches(*appState.active);

            // Determine zoom range
            size_t ref_start =  0;
            size_t ref_end =  appState.active->datasetInfo.hasReferenceChannel
                              ? appState.active->loadedData[0].referenceDetector.size()
                              : appState.active->loadedData[0].dataSize();
            // Compute peak positions for the "Max" zero anchor (from raw data
            // for OPD accuracy) — cached per fileId (cachedPeakIdx); same
            // source selection (raw if non-empty, else loaded) as the old
            // per-frame max_element. Start/Mid never need it.
            std::vector<size_t> peakPositions;
            if (appState.active->zeroAt == WorkspaceSession::kZeroAtMax) {
                peakPositions.reserve(appState.active->loadedData.size());
                for (size_t i = 0; i < appState.active->loadedData.size(); i++)
                    peakPositions.push_back(
                        cachedPeakIdx(*appState.active, i, appState.active->selectedFilenames[i]));
            }
            // ── "Zero at" offset helpers ────────────────────────────────────
            // The display X of sample j is x(j) - offset, where the offset is
            //   Start: 0                       (0 at the start of the axis)
            //   Mid:   (n-1)/2 sample index, or (front+back)/2 of the OPD axis
            //          — the SAME reference point the Manual apodization window
            //          centre uses (Apodization::windowCenterIndex)
            //   Max:   the full-res peak index / its OPD value
            // Every consumer (plot X cache, autoscale windows, peak markers,
            // apodization overlay) goes through these two so all of them land
            // on exactly the same axis.
            // Sample mode: n is the PRIMARY detector length (the interferogram
            // length the peak and the Manual window centre are defined on), so
            // ref and prim traces keep one shared axis.
            auto sampleZeroOffset = [&](size_t i) -> double {
                return sampleZeroOffsetAt(*appState.active, i, peakPositions);
            };
            // True when the axis is shifted at all (Mid or Max) — the Start
            // case keeps the historical 0 .. n-1 window on both branches.
            const bool zeroShift =
                (appState.active->zeroAt != WorkspaceSession::kZeroAtStart);
            // OPD mode: offset in the hilbert (corrected) OPD axis of file i.
            auto opdZeroOffset = [&](size_t i, const std::vector<double>& hx) -> double {
                return opdZeroOffsetAt(*appState.active, i, hx, peakPositions);
            };
            // Cached plotted-X accessor: returns file i's ref/prim X arrays
            // under the current axis conventions, rebuilding once per (file,
            // convention) change — the old code rebuilt both arrays for both
            // subplots every frame. Mirrors the historical construction
            // exactly (same proportional mapX + clamping, same peak-offset
            // formulas). The key comparison is the mandatory defensive
            // backstop for any future mutator that misses touchIfgView().
            auto plotXFor = [&](size_t i, const std::string& fileId)
                -> WorkspaceSession::IfgPlotXEntry& {
                WorkspaceSession& ws = *appState.active;
                auto hxit = ws.hilbertXCache.find(fileId);
                const bool hasHilb = hxit != ws.hilbertXCache.end() && !hxit->second.empty();
                auto& e = ws.ifgPlotXCache[fileId];
                const size_t rawRefSize = (i < ws.rawDataCache.size())
                    ? ws.rawDataCache[i].referenceDetector.size() : 0;
                const size_t rawPrimSize = (i < ws.rawDataCache.size())
                    ? ws.rawDataCache[i].primaryDetector.size() : 0;
                const size_t peakIdx = (ws.zeroAt == WorkspaceSession::kZeroAtMax)
                    ? peakPositions[i] : 0;
                const size_t hilbSize = hasHilb ? hxit->second.size() : 0;
                if (e.rev == ws.ifgViewRevision &&
                    e.axisBase == ws.xAxisBase &&
                    e.zeroAt == ws.zeroAt &&
                    e.laserWavelength == ws.hilbertCacheLaserWavelength &&
                    e.correctionMethod == ws.hilbertCacheMethod &&
                    e.prominence == ws.hilbertCacheProminence &&
                    e.refEnd == ref_end &&
                    e.refSize == ws.loadedData[i].referenceDetector.size() &&
                    e.primSize == ws.loadedData[i].primaryDetector.size() &&
                    e.rawRefSize == rawRefSize &&
                    e.rawPrimSize == rawPrimSize &&
                    e.peakIdx == peakIdx &&
                    e.hasHilb == hasHilb &&
                    e.hilbSize == hilbSize) {
                    return e;
                }
                e.rev = ws.ifgViewRevision;
                e.axisBase = ws.xAxisBase;
                e.zeroAt = ws.zeroAt;
                e.laserWavelength = ws.hilbertCacheLaserWavelength;
                e.correctionMethod = ws.hilbertCacheMethod;
                e.prominence = ws.hilbertCacheProminence;
                e.refEnd = ref_end;
                e.refSize = ws.loadedData[i].referenceDetector.size();
                e.primSize = ws.loadedData[i].primaryDetector.size();
                e.rawRefSize = rawRefSize;
                e.rawPrimSize = rawPrimSize;
                e.peakIdx = peakIdx;
                e.hasHilb = hasHilb;
                e.hilbSize = hilbSize;
                e.refX.clear();
                e.primX.clear();
                e.decRef = MinMaxDecimateCache();
                e.decPrim = MinMaxDecimateCache();
                if (ws.xAxisBase == 1) {
                    // OPD mode: map the plotted index onto the full-res OPD
                    // cache proportionally; without a hilbert entry nothing
                    // is plotted (as before — no index fallback).
                    if (hasHilb) {
                        const auto& hilbX = hxit->second;
                        // "Zero at" offset on the OPD axis (Start 0 / Mid
                        // (front+back)/2 / Max the peak's OPD value).
                        const double zeroOff = opdZeroOffset(i, hilbX);
                        {
                            const auto& refData = ws.loadedData[i].referenceDetector;
                            const size_t n = std::min(ref_end, refData.size());
                            double ratio = static_cast<double>(hilbX.size()) / refData.size();
                            e.refX.resize(n);
                            for (size_t j = 0; j < n; j++) {
                                size_t idx = static_cast<size_t>(j * ratio);
                                if (idx >= hilbX.size()) idx = hilbX.size() - 1;
                                e.refX[j] = hilbX[idx] - zeroOff;
                            }
                        }
                        {
                            const auto& primData = ws.loadedData[i].primaryDetector;
                            const size_t n = std::min(ref_end, primData.size());
                            double ratio = static_cast<double>(hilbX.size()) / primData.size();
                            e.primX.resize(n);
                            for (size_t j = 0; j < n; j++) {
                                size_t idx = static_cast<size_t>(j * ratio);
                                if (idx >= hilbX.size()) idx = hilbX.size() - 1;
                                e.primX[j] = hilbX[idx] - zeroOff;
                            }
                        }
                    }
                } else {
                    // Sample-num mode: index X (the old implicit xscale=1
                    // plot) minus the "Zero at" offset (0 / (n-1)/2 / peak).
                    const double zeroOff = sampleZeroOffset(i);
                    {
                        const auto& refData = ws.loadedData[i].referenceDetector;
                        const size_t n = std::min(ref_end, refData.size());
                        e.refX.resize(n);
                        for (size_t j = 0; j < n; j++)
                            e.refX[j] = static_cast<double>(j) - zeroOff;
                    }
                    {
                        const auto& primData = ws.loadedData[i].primaryDetector;
                        const size_t n = std::min(ref_end, primData.size());
                        e.primX.resize(n);
                        for (size_t j = 0; j < n; j++)
                            e.primX[j] = static_cast<double>(j) - zeroOff;
                    }
                }
                return e;
            };
            
            if (appState.active->loadedData.size() > 1) {
                ImGui::BeginGroup(); // Start horizontal group
                for (size_t i = 0; i < appState.active->loadedData.size(); i++) {
                    ImVec4 color;
                    // Assign same colors as used in plots
                    if (i == 0) {
                        color = ImVec4(0.6f, 0.5f, 0.1f, 1.0f); // Dark yellow - FIRST
                    } else if (i == 1) {
                        color = ImVec4(0.75f, 0.05f, 0.05f, 1.0f); // #C00E0E - Red
                    } else if (i == 2) {
                        color = ImVec4(0.15f, 0.45f, 0.28f, 1.0f); // #257448 - Green
                    } else if (i == 3) {
                        color = ImVec4(0.07f, 0.29f, 0.59f, 1.0f); // #114A97 - Blue
                    } else if (i == 4) {
                        color = ImVec4(0.5f, 0.5f, 0.5f, 1.0f); // Grey
                    }

                    std::string displayName = shortenFilename(appState.active->selectedFilenames[i]);

                    // Wrap to next line if this item won't fit on the current line
                    if (i > 0) {
                        float itemWidth = 12.0f + 2.0f * ImGui::GetStyle().ItemSpacing.x +
                                          ImGui::CalcTextSize(displayName.c_str()).x;
                        if (i < appState.active->loadedData.size() - 1)
                            itemWidth += ImGui::CalcTextSize("  ").x + ImGui::GetStyle().ItemSpacing.x;
                        // SameLine() would place the item after the previous item's end
                        float itemStartX = ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x;
                        float rightEdge = ImGui::GetWindowPos().x + ImGui::GetContentRegionMax().x;
                        if (itemStartX + itemWidth <= rightEdge)
                            ImGui::SameLine();
                    }

                    // Draw colored square patch
                    ImDrawList* draw_list = ImGui::GetWindowDrawList();
                    ImVec2 cursor_pos = ImGui::GetCursorScreenPos();
                    ImVec2 square_size(12, 12); // Size of the color square
                    
                    // Draw square patch
                    draw_list->AddRectFilled(cursor_pos, ImVec2(cursor_pos.x + square_size.x, cursor_pos.y + square_size.y), ImGui::ColorConvertFloat4ToU32(color));
                    draw_list->AddRect(cursor_pos, ImVec2(cursor_pos.x + square_size.x, cursor_pos.y + square_size.y), ImGui::ColorConvertFloat4ToU32(ImVec4(0.2f, 0.2f, 0.2f, 1.0f))); // Border
                    
                    // Move cursor forward and add text
                    ImGui::Dummy(square_size);
                    ImGui::SameLine();
                    std::string legendLabel = appState.active->selectedFilenames[i];
                    // "Show timestamps": append hh:mm:ss for original members.
                    if (appState.hasWorkspace() && appState.showTimestamps) {
                        std::string ts = memberTimestampHMS(appState.active->workspace, appState.active->selectedFiles[i]);
                        if (!ts.empty()) legendLabel += " [" + ts + "]";
                    }
                    ImGui::Text("%s", legendLabel.c_str());
                    if (i < appState.active->loadedData.size() - 1) {
                        ImGui::SameLine();
                        ImGui::Text("  "); // Add some spacing between items
                    }
                }
                ImGui::EndGroup(); // End horizontal group
                ImGui::Separator();
            }
            
            // Create ImPlot subplots - two vertically stacked plots with custom height ratio
            // Reference plot: 1 unit height, Primary plot: 2 units height (2x taller)
            const bool hasRef = appState.active->datasetInfo.hasReferenceChannel;
            float row_ratios[2] = {1.0f, 2.0f};
            float row_ratios1[1] = {1.0f};
            int numRows = hasRef ? 2 : 1;
            
            // Pre-allocate plot specs to avoid repeated construction in rendering loop
            std::vector<ImPlotSpec> plotSpecs;
            if (appState.active->dataLoaded) {
                plotSpecs.resize(appState.active->loadedData.size());
                for (size_t i = 0; i < appState.active->loadedData.size(); i++) {
                    plotSpecs[i].LineWeight = 2.0f;
                    
                    // Assign specific colors based on the requested scheme (yellow first)
                    if (i == 0) {
                        plotSpecs[i].LineColor = ImVec4(0.6f, 0.5f, 0.1f, 1.0f); // Dark yellow - FIRST
                    } else if (i == 1) {
                        plotSpecs[i].LineColor = ImVec4(0.75f, 0.05f, 0.05f, 1.0f); // #C00E0E - Red
                    } else if (i == 2) {
                        plotSpecs[i].LineColor = ImVec4(0.15f, 0.45f, 0.28f, 1.0f); // #257448 - Green
                    } else if (i == 3) {
                        plotSpecs[i].LineColor = ImVec4(0.07f, 0.29f, 0.59f, 1.0f); // #114A97 - Blue
                    } else if (i == 4) {
                        plotSpecs[i].LineColor = ImVec4(0.5f, 0.5f, 0.5f, 1.0f); // Grey
                    }
                }
            }

            // Handle box selection zoom manually using ImGui mouse input
            // This completely bypasses ImPlot's input system
            bool isOverPlot = ImGui::IsWindowHovered();
            appState.active->isMouseOverPlot = isOverPlot;

            // Handle X-range selection with Shift key - state management only (only when main window is focused)
            bool shiftPressed = ImGui::GetIO().KeyShift;
            if (isMainWindowFocused && isOverPlot && shiftPressed && !appState.active->isSelectingXRange) {
                // Start selection when Shift is pressed over plot
                appState.active->isSelectingXRange = true;
                // Reset selection positions
                appState.active->selectionStartX = 0.0;
                appState.active->selectionEndX = 0.0;
            } else if (!shiftPressed && appState.active->isSelectingXRange) {
                // End selection when Shift is released
                appState.active->isSelectingXRange = false;
                
                // Only finalize if we have valid selection
                if(appState.active->selectionStartX != appState.active->selectionEndX) {
                    appState.active->applyXRangeSelection = true;
                    // New X applies same-frame (SetupAxisLimits), but the
                    // Auto-fit-Y refit (RangeFit — "on") lands at EndPlot and
                    // only draws on the NEXT frame; nothing else arms it.
                    appState.requestViewChangeRedraw();
                    
                    if(appState.active->selectionStartX > appState.active->selectionEndX)
                    {
                        // make sure start is always smaller
                        double dum = appState.active->selectionStartX;
                        appState.active->selectionStartX = appState.active->selectionEndX;
                        appState.active->selectionEndX = dum;
                    }
                } else {
                }
            }

            
            // Ensure the corrected X-axis cache is populated whenever data is
            // loaded (runs before subplots regardless of hasRef). It is needed in
            // sample-num mode too: the Manual apodization shift slider converts
            // um <-> samples with this axis's true spacing, and the nominal
            // refLaser/2 fallback overshoots the real OPD span (out-of-bounds
            // window centres) whenever samples-per-fringe != 1.
            if (appState.active->dataLoaded) {
                if (appState.active->datasetInfo.axisIsCorrected) {
                    for (size_t i = 0; i < appState.active->loadedData.size(); i++) {
                        const std::string& fileId = appState.active->selectedFilenames[i];
                        if (appState.active->hilbertXCache.find(fileId) == appState.active->hilbertXCache.end()) {
                            const auto& opd = appState.active->loadedData[i].opdAxis;
                            if (!opd.empty()) {
                                std::vector<double> hilbX(opd.size());
                                for (size_t j = 0; j < opd.size(); j++)
                                    hilbX[j] = opd[j] * 1e6;
                                appState.active->hilbertXCache[fileId] = std::move(hilbX);
                            }
                        }
                    }
                } else {
                    // invalidate on (wavelength, method, prominence) change,
                    // not just wavelength — peak-finding mode shows the wrong
                    // axis if the method/prominence changed without a wavelength
                    // change.
                    if (appState.active->hilbertCacheLaserWavelength != appState.active->spectrum.refLaserTextbox ||
                        appState.active->hilbertCacheMethod != appState.active->xCorrectionMethod ||
                        appState.active->hilbertCacheProminence != appState.active->peakProminenceThreshold) {
                        appState.active->touchIfgView();
                        appState.active->hilbertXCache.clear();
                        appState.active->peakPositionsCache.clear();
                        appState.active->hilbertCacheLaserWavelength = appState.active->spectrum.refLaserTextbox;
                        appState.active->hilbertCacheMethod = appState.active->xCorrectionMethod;
                        appState.active->hilbertCacheProminence = appState.active->peakProminenceThreshold;
                    }
                    for (size_t i = 0; i < appState.active->loadedData.size(); i++) {
                        const std::string& fileId = appState.active->selectedFilenames[i];
                        if (appState.active->hilbertXCache.find(fileId) == appState.active->hilbertXCache.end()) {
                            std::vector<double> hilbX;
                            // Always use full-resolution raw data for computation
                            const auto& refDet = (i < appState.active->rawDataCache.size())
                                ? appState.active->rawDataCache[i].referenceDetector
                                : appState.active->loadedData[i].referenceDetector;
                            if (appState.active->xCorrectionMethod == 1) {
                                std::vector<size_t> peakIdxs;
                                SpectralToolbox::xAxisFromPeaks(
                                    refDet, appState.active->hilbertCacheLaserWavelength,
                                    appState.active->peakProminenceThreshold,
                                    hilbX, &peakIdxs);
                                if (!hilbX.empty()) {
                                    appState.active->peakPositionsCache[fileId] = std::move(peakIdxs);
                                }
                            } else {
                                SpectralToolbox::xAxisFromHilbert(refDet, appState.active->hilbertCacheLaserWavelength, hilbX);
                            }
                            if (!hilbX.empty()) {
                                // Axis from Hilbert/peaks is mirror displacement;
                                // double to round-trip OPD (matches processSpectrum).
                                for (double& v : hilbX) v *= 2.0;
                                appState.active->hilbertXCache[fileId] = std::move(hilbX);
                            }
                        }
                    }
                }
            }

            // Shared tracking cursor: reuse the workspace cursor flag (Ctrl+Q /
            // the Spectrum panel toggle). The cursor X/Y arrays are the
            // FULL-RESOLUTION plotted arrays (the plot-X cache below + the
            // loaded detectors) — no per-frame copies. The plot line itself is
            // drawn from a decimated frame-local buffer, so the cursor must not
            // read what is drawn: nearestIndex works on exact full-res values.
            const bool cursorOn = appState.active->spectrum.showTrackingCursor;
            std::vector<const std::vector<double>*> refCursorX(appState.active->loadedData.size(), nullptr);
            std::vector<const std::vector<double>*> primCursorX(appState.active->loadedData.size(), nullptr);

            if (ImPlot::BeginSubplots(workspacePlotId("Detector Plots").c_str(), numRows, 1, ImVec2(-1, -1), ImPlotSubplotFlags_NoTitle | ImPlotSubplotFlags_LinkAllX | ImPlotSubplotFlags_NoLegend, hasRef ? row_ratios : row_ratios1)) {

                if (hasRef) {
                // Reference detector plot (top)
                ImPlotFlags ref_flags = ImPlotFlags_NoTitle | ImPlotFlags_NoLegend;
                // Never show crosshairs
                {
                    ImVec4 refGridCol = ImPlot::GetStyle().Colors[ImPlotCol_AxisGrid];
                    refGridCol.w *= appState.gridAlpha;
                    ImPlot::PushStyleColor(ImPlotCol_AxisGrid, refGridCol);
                }
                if (ImPlot::BeginPlot(workspacePlotId("Reference").c_str(), ImVec2(-1, -1), ref_flags)) {
                    // Set up axes: Y is ALWAYS auto-fitted (bugfix: with the
                    // flag off the Y range was manually zoomable). The toggle
                    // only picks the fit mode, mirroring the spectral panels:
                    //   off  = "all"   (AutoFit — full data extents, Y locked)
                    //   on   = "tight" (AutoFit|RangeFit — visible X range)
                    ImPlotAxisFlags y_flags = ImPlotAxisFlags_NoLabel | ImPlotAxisFlags_NoTickMarks |
                                              ImPlotAxisFlags_AutoFit;
                    if (appState.active->autoFitYAxis) {
                        y_flags |= ImPlotAxisFlags_RangeFit;
                    }
                    const char* refXLabel = (appState.active->xAxisBase == 1) ? "OPD [\xC2\xB5m]" : "Sample num";
                    ImPlot::SetupAxes(refXLabel, "Voltage [V]", ImPlotAxisFlags_NoTickMarks, y_flags);


                    if ((appState.active->shouldAutoscale || appState.active->forceXAutofit)
                        && !appState.active->pendingIfgXRestore) {
                        // Set initial view to show all data when new data is loaded
                        if (appState.active->xAxisBase == 1 && appState.active->dataLoaded) {
                            double xMin = std::numeric_limits<double>::max();
                            double xMax = std::numeric_limits<double>::lowest();
                            for (size_t i = 0; i < appState.active->loadedData.size(); i++) {
                                auto hxit = appState.active->hilbertXCache.find(appState.active->selectedFilenames[i]);
                                if (hxit == appState.active->hilbertXCache.end()) continue;
                                const auto& hx = hxit->second;
                                if (!hx.empty()) {
                                    double off = opdZeroOffset(i, hx);
                                    xMin = std::min(xMin, hx.front() - off);
                                    xMax = std::max(xMax, hx.back() - off);
                                }
                            }
                            if (xMin < xMax) {
                                // X-only: Y is always auto-fitted now — a
                                // Cond_Always Y limit here would lock the
                                // range and defeat the AutoFit flag.
                                ImPlot::SetupAxisLimits(ImAxis_X1, xMin, xMax, ImPlotCond_Always);
                            }
                        } else {
                            if (zeroShift) {
                                double xMin = std::numeric_limits<double>::max();
                                double xMax = std::numeric_limits<double>::lowest();
                                for (size_t i = 0; i < appState.active->loadedData.size(); i++) {
                                    double N = static_cast<double>(appState.active->loadedData[i].referenceDetector.size());
                                    double off = sampleZeroOffset(i);
                                    xMin = std::min(xMin, -off);
                                    xMax = std::max(xMax, N - 1.0 - off);
                                }
                                if (xMin < xMax) {
                                    ImPlot::SetupAxisLimits(ImAxis_X1, xMin, xMax, ImPlotCond_Always);
                                }
                            } else {
                                ImPlot::SetupAxisLimits(ImAxis_X1, 0, appState.active->loadedData[0].referenceDetector.size(), ImPlotCond_Always);
                            }
                        }
                        // Reset the force flag after use
                        if (appState.active->forceXAutofit) {
                            appState.active->forceXAutofit = false;
                        }
                    }
                    // Apply X-range selection if finalized and flag is set
                    if (appState.active->applyXRangeSelection && appState.active->selectionStartX != appState.active->selectionEndX) {
                        ImPlot::SetupAxisLimits(ImAxis_X1, appState.active->selectionStartX, appState.active->selectionEndX, ImPlotCond_Always);
                        appState.active->applyXRangeSelection = false; // Reset flag after applying
                    }
                    {
                        double xMin = appState.active->last_x_min;
                        double xMax = appState.active->last_x_max;
                        if (xMin >= xMax && appState.active->dataLoaded) {
                            if (appState.active->xAxisBase == 1) {
                                auto hxit = appState.active->hilbertXCache.find(appState.active->selectedFilenames[0]);
                                if (hxit != appState.active->hilbertXCache.end() && !hxit->second.empty()) {
                                    const auto& hx = hxit->second;
                                    double off = opdZeroOffset(0, hx);
                                    xMin = hx.front() - off;
                                    xMax = hx.back() - off;
                                } else {
                                    xMin = 0.0;
                                    xMax = static_cast<double>(appState.active->loadedData[0].referenceDetector.size());
                                }
                            } else if (zeroShift) {
                                double N = static_cast<double>(appState.active->loadedData[0].referenceDetector.size());
                                double off = sampleZeroOffset(0);
                                xMin = -off;
                                xMax = N - 1.0 - off;
                            } else {
                                xMin = 0.0;
                                xMax = static_cast<double>(appState.active->loadedData[0].referenceDetector.size());
                            }
                        }
                        // Restored IFG X window (workspace.json §8
                        // "interferogramView.zoomRange"): the one-shot latch
                        // overrides the suppressed first-load autoscale here.
                        // Last SetupAxisLimits call wins; ticks below are safe.
                        if (appState.active->pendingIfgXRestore && xMin < xMax) {
                            ImPlot::SetupAxisLimits(ImAxis_X1, xMin, xMax, ImPlotCond_Always);
                        }
                        float yMin = appState.active->last_ref_y_min;
                        float yMax = appState.active->last_ref_y_max;
                        if (yMin >= yMax) {
                            yMin = appState.active->ref_y_min;
                            yMax = appState.active->ref_y_max;
                        }
                        SetupAxisTicksLimited(ImAxis_X1, xMin, xMax);
                        SetupAxisTicksLimited(ImAxis_Y1, yMin, yMax);
                    }
                    // Plot all selected datasets with pre-allocated specs
                    if (appState.active->dataLoaded) {  // Only plot if data is loaded
                        size_t data_count = ref_end - ref_start;
                        if (data_count > 0 && ref_start < appState.active->loadedData[0].referenceDetector.size()) {
                            for (size_t i = 0; i < appState.active->loadedData.size(); i++) {
                                const auto& refData = appState.active->loadedData[i].referenceDetector;
                                if (ref_start < refData.size()) {
                                    // Cached plotted X (OPD / shifted sample num /
                                    // plain index — mirrors the old per-frame
                                    // construction; empty = nothing plotted).
                                    auto& e = plotXFor(i, appState.active->selectedFilenames[i]);
                                    if (!e.refX.empty()) {
                                        // Draw-time max-min decimation: e.refX /
                                        // refData stay full resolution, so the
                                        // tracking cursor below reads exact
                                        // values while the line draws ~4 pts/px.
                                        const DecimatedCurve curve = decimatePlotCurve(
                                            e.refX, refData, displayFingerprint(refData),
                                            e.decRef);
                                        ImPlot::PlotLine("", curve.x, curve.y, curve.count, plotSpecs[i]);
                                        if (cursorOn) refCursorX[i] = &e.refX;
                                    }
                                }
                            }
                        } else {
                            // Invalid data range for plotting — skip
                        }
                    }

                    // Peak markers overlay (peak-finding mode, sample-mode axis only)
                    if (appState.active->showPeakIndicators && appState.active->xCorrectionMethod == 1 && appState.active->xAxisBase == 0 && appState.active->dataLoaded) {
                        for (size_t i = 0; i < appState.active->loadedData.size(); i++) {
                            const std::string& fileId = appState.active->selectedFilenames[i];
                            auto pit = appState.active->peakPositionsCache.find(fileId);
                            if (pit == appState.active->peakPositionsCache.end() || pit->second.empty()) continue;
                            const auto& ref = (i < appState.active->rawDataCache.size() && !appState.active->rawDataCache[i].referenceDetector.empty())
                                ? appState.active->rawDataCache[i].referenceDetector
                                : appState.active->loadedData[i].referenceDetector;
                            const double xOffset = sampleZeroOffset(i);
                            std::vector<double> mx(pit->second.size());
                            std::vector<double> my(pit->second.size());
                            for (size_t j = 0; j < pit->second.size(); j++) {
                                size_t idx = pit->second[j];
                                mx[j] = static_cast<double>(idx) - xOffset;
                                my[j] = ref[idx];
                            }
                            ImPlotSpec pkSpec;
                            pkSpec.Marker = ImPlotMarker_Circle;
                            pkSpec.MarkerSize = 4.0f;
                            pkSpec.MarkerFillColor = ImVec4(1,0,0,1);
                            ImPlot::PlotScatter("##PeakMarkers", mx.data(), my.data(), (int)mx.size(), pkSpec);
                        }
                    }
                    
                    // Handle X-range selection within plot context
                    if (appState.active->isSelectingXRange) {
                        // Get current mouse position in plot coordinates
                        ImPlotPoint mousePos = ImPlot::GetPlotMousePos();
                        
                        // Initialize start position if not set
                        if (appState.active->selectionStartX == 0.0 && appState.active->selectionEndX == 0.0) {
                            appState.active->selectionStartX = mousePos.x;
                        }
                        appState.active->selectionEndX = mousePos.x;
                        
                        // Get current plot limits to draw vertical lines
                        double y_min = ImPlot::GetPlotLimits().Y.Min;
                        double y_max = ImPlot::GetPlotLimits().Y.Max;
                        
                        // Ensure proper ordering (left to right)
                        double selection_left = std::min(appState.active->selectionStartX, appState.active->selectionEndX);
                        double selection_right = std::max(appState.active->selectionStartX, appState.active->selectionEndX);
                        
                        // Create arrays for shaded region - need X array and two Y arrays (bottom and top)
                        double shade_x[2] = {selection_left, selection_right};
                        double shade_y1[2] = {y_min, y_min};  // Bottom edge
                        double shade_y2[2] = {y_max, y_max};  // Top edge
                        
                        // Create spec for dark purple translucent fill
                        ImPlotSpec fillSpec;
                        fillSpec.FillColor = ImVec4(0.5f, 0.0f, 0.5f, 0.3f); // Dark purple with 30% opacity
                        
                        // Draw translucent dark purple fill between selection lines
                        ImPlot::PlotShaded("##SelectionFill", shade_x, shade_y1, shade_y2, 2, fillSpec);
                        
                        // Create arrays for vertical line points
                        double start_x[2] = {appState.active->selectionStartX, appState.active->selectionStartX};
                        double start_y[2] = {y_min, y_max};
                        double end_x[2] = {appState.active->selectionEndX, appState.active->selectionEndX};
                        double end_y[2] = {y_min, y_max};
                        
                        // Draw vertical line at start position
                        ImPlot::PlotLine("##SelectionStart", start_x, start_y, 2);
                        
                        // Draw vertical line at end position
                                                
                        ImPlot::PlotLine("##SelectionEnd", end_x, end_y, 2);
                    }
                    
                    // Trim mask: the samples the calculation drops, shaded red.
                    // One mask per DISPLAYED file (file i's own plot-X entry and
                    // its own Max centre), parallel to the per-file curve loop
                    // above. Annotation only — the curves stay full resolution
                    // and untrimmed, the plot-X cache and every Setup* call are
                    // untouched, and the fills are NoFit (no Y / X autoscale
                    // effect). Drawn from overlayTrim() so the mask tracks a
                    // slider drag live while the stored trim changes only on
                    // release (C8).
                    const InterferogramTrim trimView = overlayTrim(appState);
                    if (!trimIsIdentity(trimView)) {
                        for (size_t i = 0; i < appState.active->loadedData.size() &&
                                           i < appState.active->selectedFilenames.size(); ++i) {
                            const std::vector<double>& trimPrimFull =
                                appState.active->loadedData[i].primaryDetector;
                            if (trimPrimFull.empty()) continue;
                            auto& trimXEntry = plotXFor(
                                i, appState.active->selectedFilenames[i]);
                            drawTrimMaskOverlay(trimXEntry.refX, trimPrimFull.size(),
                                                trimView,
                                                trimPrimFull);
                        }
                    }

                    // Tracking cursor (shared overlay): tracks all displayed
                    // reference detectors. Uses the workspace cursor flag.
                    if (cursorOn && ImPlot::IsPlotHovered()) {
                        const double mx = clampedCursorX();
                        CursorHeaderSeg headerSegs[2];
                        int nSegs = 1;
                        if (appState.active->xAxisBase == 1) {
                            std::snprintf(headerSegs[0].text, sizeof(headerSegs[0].text), "OPD: %.4f ", mx);
                            headerSegs[1] = {"um"};
                            nSegs = 2;
                        } else {
                            std::snprintf(headerSegs[0].text, sizeof(headerSegs[0].text),
                                          "Index: %lld", static_cast<long long>(mx));
                        }
                        std::vector<CursorCurve> cursorCurves;
                        for (size_t i = 0; i < appState.active->loadedData.size(); ++i) {
                            const auto& refData = appState.active->loadedData[i].referenceDetector;
                            if (refData.empty() || !refCursorX[i] || refCursorX[i]->empty()) continue;
                            CursorCurve cc;
                            cc.x = refCursorX[i];
                            cc.y = &refData;
                            cc.color = plotSpecs[i].LineColor;
                            cursorCurves.push_back(std::move(cc));
                        }
                        renderCursorOverlay(headerSegs, nSegs, cursorCurves,
                                            GetAccentBase(StringToAccentColor(appState.currentAccentColor)));
                    }
                    
                    appState.active->last_ref_y_min = static_cast<float>(ImPlot::GetPlotLimits().Y.Min);
                    appState.active->last_ref_y_max = static_cast<float>(ImPlot::GetPlotLimits().Y.Max);
                    ImPlot::EndPlot();
                }
                ImPlot::PopStyleColor(); // Restore original grid color
                } // end of hasRef block

                
                // Primary detector plot (bottom)
                ImPlotFlags prim_flags = ImPlotFlags_NoTitle;

                // Never show crosshairs
                {
                    ImVec4 primGridCol = ImPlot::GetStyle().Colors[ImPlotCol_AxisGrid];
                    primGridCol.w *= appState.gridAlpha;
                    ImPlot::PushStyleColor(ImPlotCol_AxisGrid, primGridCol);
                }
                if (ImPlot::BeginPlot(workspacePlotId("Primary").c_str(), ImVec2(-1, -1), prim_flags)) {
                    // Set up axes: Y always auto-fitted — see the reference
                    // plot note (off = "all", on = "tight").
                    ImPlotAxisFlags y_flags = ImPlotAxisFlags_NoLabel | ImPlotAxisFlags_NoTickMarks |
                                              ImPlotAxisFlags_AutoFit;
                    if (appState.active->autoFitYAxis) {
                        y_flags |= ImPlotAxisFlags_RangeFit;
                    }

                    const char* primXLabel = (appState.active->xAxisBase == 1) ? "OPD [\xC2\xB5m]" : "Sample num";
                    ImPlot::SetupAxes(primXLabel, "Voltage [V]", ImPlotAxisFlags_NoTickMarks, y_flags);

                    // Only apply arrow key navigation when main window is focused
                    if (isMainWindowFocused) {
                        if(appState.active->leftArrowHandleFlag) {
                            float translationAmount = (appState.active->last_x_max - appState.active->last_x_min) / 10;
                            ImPlot::SetupAxisLimits(ImAxis_X1, appState.active->last_x_min - translationAmount, appState.active->last_x_max - translationAmount, ImPlotCond_Always);
                            appState.active->leftArrowHandleFlag = false;
                        } else if(appState.active->rightArrowHandleFlag) {
                            float translationAmount = (appState.active->last_x_max - appState.active->last_x_min) / 10;
                            ImPlot::SetupAxisLimits(ImAxis_X1, appState.active->last_x_min + translationAmount, appState.active->last_x_max + translationAmount, ImPlotCond_Always);
                            appState.active->rightArrowHandleFlag = false;
                        }
                    }

                    if ((appState.active->shouldAutoscale || appState.active->forceXAutofit)
                        && !appState.active->pendingIfgXRestore) {
                        // Set initial view to show all data when new data is loaded
                        if (appState.active->xAxisBase == 1 && appState.active->dataLoaded) {
                            double xMin = std::numeric_limits<double>::max();
                            double xMax = std::numeric_limits<double>::lowest();
                            for (size_t i = 0; i < appState.active->loadedData.size(); i++) {
                                auto hxit = appState.active->hilbertXCache.find(appState.active->selectedFilenames[i]);
                                if (hxit == appState.active->hilbertXCache.end()) continue;
                                const auto& hx = hxit->second;
                                if (!hx.empty()) {
                                    double off = opdZeroOffset(i, hx);
                                    xMin = std::min(xMin, hx.front() - off);
                                    xMax = std::max(xMax, hx.back() - off);
                                }
                            }
                            if (xMin < xMax) {
                                // X-only: Y is always auto-fitted — see the
                                // reference plot note.
                                ImPlot::SetupAxisLimits(ImAxis_X1, xMin, xMax, ImPlotCond_Always);
                            }
                        } else {
                            if (zeroShift) {
                                double xMin = std::numeric_limits<double>::max();
                                double xMax = std::numeric_limits<double>::lowest();
                                for (size_t i = 0; i < appState.active->loadedData.size(); i++) {
                                    double N = static_cast<double>(appState.active->loadedData[i].primaryDetector.size());
                                    double off = sampleZeroOffset(i);
                                    xMin = std::min(xMin, -off);
                                    xMax = std::max(xMax, N - 1.0 - off);
                                }
                                if (xMin < xMax) {
                                    ImPlot::SetupAxisLimits(ImAxis_X1, xMin, xMax, ImPlotCond_Always);
                                }
                            } else {
                                ImPlot::SetupAxisLimits(ImAxis_X1, 0, appState.active->loadedData[0].primaryDetector.size(), ImPlotCond_Always);
                            }
                        }
                    }
                    // Apply X-range selection if finalized and flag is set
                    if (appState.active->applyXRangeSelection && appState.active->selectionStartX != appState.active->selectionEndX) {
                        ImPlot::SetupAxisLimits(ImAxis_X1, appState.active->selectionStartX, appState.active->selectionEndX, ImPlotCond_Always);
                        appState.active->applyXRangeSelection = false; // Reset flag after applying
                    }
                    {
                        double xMin = appState.active->last_x_min;
                        double xMax = appState.active->last_x_max;
                        if (xMin >= xMax && appState.active->dataLoaded) {
                            if (appState.active->xAxisBase == 1) {
                                auto hxit = appState.active->hilbertXCache.find(appState.active->selectedFilenames[0]);
                                if (hxit != appState.active->hilbertXCache.end() && !hxit->second.empty()) {
                                    const auto& hx = hxit->second;
                                    double off = opdZeroOffset(0, hx);
                                    xMin = hx.front() - off;
                                    xMax = hx.back() - off;
                                } else {
                                    xMin = 0.0;
                                    xMax = static_cast<double>(appState.active->loadedData[0].primaryDetector.size());
                                }
                            } else if (zeroShift) {
                                double N = static_cast<double>(appState.active->loadedData[0].primaryDetector.size());
                                double off = sampleZeroOffset(0);
                                xMin = -off;
                                xMax = N - 1.0 - off;
                            } else {
                                xMin = 0.0;
                                xMax = static_cast<double>(appState.active->loadedData[0].primaryDetector.size());
                            }
                        }
                        // Restored IFG X window — see the reference plot note.
                        if (appState.active->pendingIfgXRestore && xMin < xMax) {
                            ImPlot::SetupAxisLimits(ImAxis_X1, xMin, xMax, ImPlotCond_Always);
                        }
                        float yMin = appState.active->last_prim_y_min;
                        float yMax = appState.active->last_prim_y_max;
                        if (yMin >= yMax) {
                            yMin = appState.active->prim_y_min;
                            yMax = appState.active->prim_y_max;
                        }
                        SetupAxisTicksLimited(ImAxis_X1, xMin, xMax);
                        SetupAxisTicksLimited(ImAxis_Y1, yMin, yMax);
                    }
                    // Reuse the same plot specs as reference plot (already pre-allocated)
                    // Plot all selected datasets with same colors as reference
                    if (appState.active->dataLoaded) {  // Only plot if data is loaded
                        size_t data_count = ref_end - ref_start;
                        if (data_count > 0 && ref_start < appState.active->loadedData[0].primaryDetector.size()) {
                            for (size_t i = 0; i < appState.active->loadedData.size(); i++) {
                                const auto& primData = appState.active->loadedData[i].primaryDetector;
                                if (ref_start < primData.size()) {
                                    // Cached plotted X — see the reference plot note.
                                    auto& e = plotXFor(i, appState.active->selectedFilenames[i]);
                                    if (!e.primX.empty()) {
                                        // Draw-time max-min decimation — see the
                                        // reference plot note (sources stay
                                        // full resolution for the cursor).
                                        const DecimatedCurve curve = decimatePlotCurve(
                                            e.primX, primData, displayFingerprint(primData),
                                            e.decPrim);
                                        ImPlot::PlotLine("", curve.x, curve.y, curve.count, plotSpecs[i]);
                                        if (cursorOn) primCursorX[i] = &e.primX;
                                    }
                                }
                            }
                        }

                        // Draw apodization window overlay (spectrum view is always available)
                        if (appState.active->dataLoaded) {
                            const auto& primDataOverlay = appState.active->loadedData[0].primaryDetector;
                            if (!primDataOverlay.empty()) {
                                // The window, its data-scaled amplitude and the
                                // overlay X ramp are cached in the session
                                // (IfgApodOverlayEntry): createWindow, the two
                                // data scans and the ramp rebuild only when the
                                // apodization setting (including the LIVE shift
                                // drag value), the "Zero at" anchor, the X-axis
                                // mode or the data changes. A live shift drag
                                // changes apodShiftLiveUm, which is part of the
                                // key, so dragging still redraws every frame.
                                const std::vector<double>* overlayHilbX =
                                    hilbertXOfPrimary(appState);
                                const bool overlayOpdX =
                                    appState.active->xAxisBase == 1 &&
                                    overlayHilbX != nullptr;
                                // No corrected OPD axis in OPD mode → nothing is
                                // plotted (unchanged: there is no index fallback).
                                const bool overlayDrawable =
                                    appState.active->xAxisBase != 1 || overlayHilbX != nullptr;
                                if (overlayDrawable) {
                                    // "Zero at" offset — the same one the plot X
                                    // arrays use (Start 0, Mid the axis centre,
                                    // Max the peak): sample index in sample-num
                                    // mode, OPD value in OPD mode.
                                    const double overlayZeroOff = overlayOpdX
                                        ? opdZeroOffset(0, *overlayHilbX)
                                        : sampleZeroOffset(0);
                                    ensureApodOverlay(appState, overlayZeroOff);
                                    const WorkspaceSession::IfgApodOverlayEntry& overlay =
                                        appState.active->ifgApodOverlay;
                                    if (!overlay.overlayX.empty() &&
                                        overlay.overlayX.size() == overlay.windowY.size()) {
                                        ImPlotSpec windowSpec;
                                        windowSpec.LineColor = ImVec4(0.0f, 1.0f, 1.0f, 0.5f);
                                        windowSpec.LineWeight = 2.0f;
                                        // Overlay only — never contribute to the Y
                                        // (or X) auto-fit extents (bugfix: with Y
                                        // auto-fit on, the window curve scaled to
                                        // the data maximum pulled the fit off the
                                        // data).
                                        windowSpec.Flags = ImPlotItemFlags_NoFit;
                                        const DecimatedCurve curve = decimatePlotCurve(
                                            overlay.overlayX, overlay.windowY,
                                            displayFingerprint(overlay.windowY),
                                            appState.active->ifgApodOverlay.decimate);
                                        ImPlot::PlotLine("##ApodWindow", curve.x, curve.y,
                                                         curve.count, windowSpec);
                                    }
                                }
                            }
                        }
                    }

                    // Handle X-range selection within plot context
                    if (appState.active->isSelectingXRange) {
                        // Get current mouse position in plot coordinates
                        ImPlotPoint mousePos = ImPlot::GetPlotMousePos();
                        
                        // Initialize start position if not set
                        if (appState.active->selectionStartX == 0.0 && appState.active->selectionEndX == 0.0) {
                            appState.active->selectionStartX = mousePos.x;
                        }
                        appState.active->selectionEndX = mousePos.x;
                        
                        // Get current plot limits to draw vertical lines
                        double y_min = ImPlot::GetPlotLimits().Y.Min;
                        double y_max = ImPlot::GetPlotLimits().Y.Max;
                        
                        // Ensure proper ordering (left to right)
                        double selection_left = std::min(appState.active->selectionStartX, appState.active->selectionEndX);
                        double selection_right = std::max(appState.active->selectionStartX, appState.active->selectionEndX);
                        
                        // Create arrays for shaded region - need X array and two Y arrays (bottom and top)
                        double shade_x[2] = {selection_left, selection_right};
                        double shade_y1[2] = {y_min, y_min};  // Bottom edge
                        double shade_y2[2] = {y_max, y_max};  // Top edge
                        
                        // Create spec for dark purple translucent fill
                        ImPlotSpec fillSpec;
                        fillSpec.FillColor = ImVec4(0.5f, 0.0f, 0.5f, 0.3f); // Dark purple with 30% opacity
                        
                        // Draw translucent dark purple fill between selection lines
                        ImPlot::PlotShaded("##SelectionFill", shade_x, shade_y1, shade_y2, 2, fillSpec);
                        
                        // Create arrays for vertical line points
                        double start_x[2] = {appState.active->selectionStartX, appState.active->selectionStartX};
                        double start_y[2] = {y_min, y_max};
                        double end_x[2] = {appState.active->selectionEndX, appState.active->selectionEndX};
                        double end_y[2] = {y_min, y_max};
                        
                        // Draw vertical line at start position
                        ImPlot::PlotLine("##SelectionStart", start_x, start_y, 2);
                        
                        // Draw vertical line at end position
                        ImPlot::PlotLine("##SelectionEnd", end_x, end_y, 2);
                    }
                    
                    // Trim mask: the samples the calculation drops, shaded red.
                    // One mask per DISPLAYED file — see the reference plot note
                    // (each file's own plot-X entry, its own Max centre, NoFit
                    // fills, curves left full resolution; overlayTrim() keeps
                    // the mask live during a slider drag, C8).
                    const InterferogramTrim trimView = overlayTrim(appState);
                    if (!trimIsIdentity(trimView)) {
                        for (size_t i = 0; i < appState.active->loadedData.size() &&
                                           i < appState.active->selectedFilenames.size(); ++i) {
                            const std::vector<double>& trimPrimFull =
                                appState.active->loadedData[i].primaryDetector;
                            if (trimPrimFull.empty()) continue;
                            auto& trimXEntry = plotXFor(
                                i, appState.active->selectedFilenames[i]);
                            drawTrimMaskOverlay(trimXEntry.primX, trimPrimFull.size(),
                                                trimView,
                                                trimPrimFull);
                        }
                    }

                    // Tracking cursor (shared overlay): tracks all displayed
                    // primary detectors. Uses the workspace cursor flag.
                    if (cursorOn && ImPlot::IsPlotHovered()) {
                        const double mx = clampedCursorX();
                        CursorHeaderSeg headerSegs[2];
                        int nSegs = 1;
                        if (appState.active->xAxisBase == 1) {
                            std::snprintf(headerSegs[0].text, sizeof(headerSegs[0].text), "OPD: %.4f ", mx);
                            headerSegs[1] = {"um"};
                            nSegs = 2;
                        } else {
                            std::snprintf(headerSegs[0].text, sizeof(headerSegs[0].text),
                                          "Index: %lld", static_cast<long long>(mx));
                        }
                        std::vector<CursorCurve> cursorCurves;
                        for (size_t i = 0; i < appState.active->loadedData.size(); ++i) {
                            const auto& primData = appState.active->loadedData[i].primaryDetector;
                            if (primData.empty() || !primCursorX[i] || primCursorX[i]->empty()) continue;
                            CursorCurve cc;
                            cc.x = primCursorX[i];
                            cc.y = &primData;
                            cc.color = plotSpecs[i].LineColor;
                            cursorCurves.push_back(std::move(cc));
                        }
                        renderCursorOverlay(headerSegs, nSegs, cursorCurves,
                                            GetAccentBase(StringToAccentColor(appState.currentAccentColor)));
                    }
                    
                    appState.active->last_x_max = ImPlot::GetPlotLimits().X.Max;
                    appState.active->last_x_min = ImPlot::GetPlotLimits().X.Min;
                    appState.active->last_prim_y_min = static_cast<float>(ImPlot::GetPlotLimits().Y.Min);
                    appState.active->last_prim_y_max = static_cast<float>(ImPlot::GetPlotLimits().Y.Max);

                    ImPlot::EndPlot();
                }
                ImPlot::PopStyleColor(); // Restore original grid color
                
                // Reset autoscale flag after use
                if (appState.active->shouldAutoscale) {
                    appState.active->shouldAutoscale = false;
                }
                // Consume the restored-X latch only once a data-bearing frame
                // has rendered (hidden dock tabs leave it armed for later).
                if (appState.active->pendingIfgXRestore) {
                    appState.active->pendingIfgXRestore = false;
                }
                
                ImPlot::EndSubplots();
            }
            
            
            } // end of hasInterferograms else block
        } else {
            ImGui::Text("No data loaded.");
        }
        ImGui::End();
}

/// Off / on toggle pair for the interferogram-trim window (IMGUI_GUIDE §12
/// toggle-button idiom: exactly as many Pops as Pushes, `##`-unique labels).
void renderTrimToggleRow(AppState& app, const ImVec4 (&cfgBtnColors)[2]) {
    ImGui::Text("Trimming");
    ImGui::SameLine();
    const auto trimToggle = [&](const char* label, bool on) {
        const bool sel = (app.active->ifgTrim.enabled == on);
        ImGui::PushStyleColor(ImGuiCol_Button,        cfgBtnColors[sel ? 1 : 0]);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,  sel ? cfgBtnColors[1] : ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,   cfgBtnColors[1]);
        const bool clicked = ImGui::Button(label);
        ImGui::PopStyleColor(3);
        if (clicked && !sel) {
            app.active->ifgTrim.enabled = on;
            trimEdited(app);
        }
    };
    trimToggle("off##TrimOff", false);
    ImGui::SameLine(0.0f, 0.0f);
    trimToggle("on##TrimOn", true);
}

/// Trim window widgets (centre + size + asymmetry), shown only while trimming
/// is enabled. The buttons are discrete actions: they write straight into
/// `active->ifgTrim` and keep trimEdited(app) (kick + redraw), so the Spectrum
/// panel's param fingerprint (currentSpectrumParams) picks the change up on its
/// own and the batch panels get the recompute kick. The sliders use
/// renderTrimPercentRow's drag/commit split: they edit a live display value
/// (tracked by the overlays via overlayTrim()) and commit into
/// `active->ifgTrim` only on release.
void renderTrimParamRows(AppState& app, const ImVec4 (&cfgBtnColors)[2]) {
    if (!app.active->ifgTrim.enabled) return;
    ImGui::Text("Center on");
    ImGui::SameLine();
    const auto centerButton = [&](const char* label, int value) {
        const bool sel = (app.active->ifgTrim.center == value);
        ImGui::PushStyleColor(ImGuiCol_Button,        cfgBtnColors[sel ? 1 : 0]);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,  sel ? cfgBtnColors[1] : ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,   cfgBtnColors[1]);
        const bool clicked = ImGui::Button(label);
        ImGui::PopStyleColor(3);
        if (clicked && !sel) {
            app.active->ifgTrim.center = value;
            trimEdited(app);
        }
    };
    centerButton("Mid##TrimCenterMid", kTrimCenterMid);
    ImGui::SameLine(0.0f, 0.0f);
    centerButton("Max##TrimCenterMax", kTrimCenterMax);

    // Window size as % of the full sample count (100 => nothing is trimmed).
    ImGui::Text("Window size");
    ImGui::SameLine();
    renderTrimPercentRow(app, "##TrimWin", "##TrimWinInput",
                         "Trimmed window as a percentage of the full sample count.\n"
                         "100 % = no trimming (the full interferogram).",
                         &InterferogramTrim::windowPercent,
                         &TrimSliderDragState::windowDisp,
                         &TrimSliderDragState::windowActive);
    // Asymmetry: share of the window left of the centre (50 = symmetric).
    ImGui::Text("Asymmetry");
    ImGui::SameLine();
    renderTrimPercentRow(app, "##TrimAsym", "##TrimAsymInput",
                         "Share of the window LEFT of the centre:\n"
                         "20 = 20 % left / 80 % right, 50 = symmetric.",
                         &InterferogramTrim::asymPercent,
                         &TrimSliderDragState::asymDisp,
                         &TrimSliderDragState::asymActive);

    // Concrete numbers for the current window on the PLOTTED X axis of the
    // first selected file (4 significant digits, unit matches the X base).
    // Read from overlayTrim() so the labels track slider drags and textbox
    // typing live, exactly like the red mask overlay. Display-only.
    const TrimInfoPositions pos = computeTrimInfoPositions(app, overlayTrim(app));
    if (pos.valid) {
        const char* unit = (app.active->xAxisBase == 1) ? "um" : "samples";
        ImGui::Text("Max position:    %.4g %s", pos.maxPos, unit);
        ImGui::Text("Center position: %.4g %s", pos.centerPos, unit);
        ImGui::Text("Window size:     %.4g %s", pos.windowSize, unit);
        ImGui::Text("Left boundary:   %.4g %s", pos.leftPos, unit);
        ImGui::Text("Right boundary:  %.4g %s", pos.rightPos, unit);
    }
}

void renderInterferogramConfigPanel() {

        ImGui::Begin("Interferogram");
        if (!appState.active->datasetInfo.hasInterferograms && appState.active->dataLoaded) {
            ImGui::Text("Interferograms not available for this data type.");
        } else if (appState.active->dataLoaded) {
            const ImVec4 cfgBtnColors[2] = {
                ImVec4(0.22f, 0.22f, 0.22f, 0.7f),
                ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive)
            };

            // Row 1: X axis base (sample / OPD)
            ImGui::Text("X axis base");
            ImGui::SameLine();
            const bool xSample = (appState.active->xAxisBase == 0);
            const bool xOPD = (appState.active->xAxisBase == 1);
            const bool axisCorrected = appState.active->datasetInfo.axisIsCorrected;

            if (axisCorrected) ImGui::BeginDisabled();
            ImGui::PushStyleColor(ImGuiCol_Button,        cfgBtnColors[(xSample && !axisCorrected) ? 1 : 0]);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,  (xSample && !axisCorrected) ? cfgBtnColors[1] : ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive,   cfgBtnColors[1]);
            if (ImGui::Button("sample##XBaseSample")) {
                if (!xSample && !axisCorrected) {
                    appState.active->xAxisBase = 0;
                    appState.active->touchIfgView();
                    appState.active->shouldAutoscale = true;
                    appState.requestViewChangeRedraw();
                }
            }
            ImGui::PopStyleColor(3);
            if (axisCorrected) ImGui::EndDisabled();
            ImGui::SameLine(0.0f, 0.0f);

            ImGui::PushStyleColor(ImGuiCol_Button,        cfgBtnColors[xOPD ? 1 : 0]);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,  xOPD ? cfgBtnColors[1] : ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive,   cfgBtnColors[1]);
            if (ImGui::Button("OPD##XBaseOPD")) {
                if (!xOPD) {
                    appState.active->xAxisBase = 1;
                    appState.active->touchIfgView();
                    appState.active->shouldAutoscale = true;
                    appState.requestViewChangeRedraw();
                }
            }
            ImGui::PopStyleColor(3);

            // Row 2: Zero at (Start / Mid / Max) — where the X axis puts 0.
            // Start = start of the axis (historical "off"), Mid = geometric
            // middle of the axis (the Manual apodization window centre),
            // Max = the signal maximum (historical "on").
            ImGui::Text("Zero at");
            ImGui::SameLine();
            {
                const int zeroAtNow = appState.active->zeroAt;
                const auto zeroAtButton = [&](const char* label, int value) {
                    const bool sel = (zeroAtNow == value);
                    ImGui::PushStyleColor(ImGuiCol_Button,        cfgBtnColors[sel ? 1 : 0]);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,  sel ? cfgBtnColors[1] : ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered));
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive,   cfgBtnColors[1]);
                    const bool clicked = ImGui::Button(label);
                    ImGui::PopStyleColor(3);
                    if (clicked && !sel) {
                        appState.active->zeroAt = value;
                        appState.active->touchIfgView();
                        appState.active->shouldAutoscale = true;
                        appState.requestViewChangeRedraw();
                    }
                };
                zeroAtButton("Start##ZeroAtStart", WorkspaceSession::kZeroAtStart);
                ImGui::SameLine(0.0f, 0.0f);
                zeroAtButton("Mid##ZeroAtMid", WorkspaceSession::kZeroAtMid);
                ImGui::SameLine(0.0f, 0.0f);
                zeroAtButton("Max##ZeroAtMax", WorkspaceSession::kZeroAtMax);
            }

            // Row 3: Auto-fit Y (off / on)
            ImGui::Text("Auto-fit Y");
            ImGui::SameLine();
            const bool afyOff = !appState.active->autoFitYAxis;
            const bool afyOn  =  appState.active->autoFitYAxis;

            ImGui::PushStyleColor(ImGuiCol_Button,        cfgBtnColors[afyOff ? 1 : 0]);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,  afyOff ? cfgBtnColors[1] : ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive,   cfgBtnColors[1]);
            if (ImGui::Button("off##AfyOff")) {
                if (appState.active->autoFitYAxis) {
                    appState.active->autoFitYAxis = false;
                    // Fit applies at EndPlot AFTER drawing — render the
                    // follow-up frames so the fitted Y shows immediately.
                    appState.requestViewChangeRedraw();
                }
            }
            ImGui::PopStyleColor(3);
            ImGui::SameLine(0.0f, 0.0f);

            ImGui::PushStyleColor(ImGuiCol_Button,        cfgBtnColors[afyOn ? 1 : 0]);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,  afyOn ? cfgBtnColors[1] : ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive,   cfgBtnColors[1]);
            if (ImGui::Button("on##AfyOn")) {
                if (!appState.active->autoFitYAxis) {
                    appState.active->autoFitYAxis = true;
                    // Fit applies at EndPlot AFTER drawing — render the
                    // follow-up frames so the fitted Y shows immediately.
                    appState.requestViewChangeRedraw();
                    if (appState.active->dataLoaded) {
                        if (!appState.active->loadedData[0].referenceDetector.empty()) {
                            auto ref_min_max = std::minmax_element(appState.active->loadedData[0].referenceDetector.begin(), appState.active->loadedData[0].referenceDetector.end());
                            appState.active->ref_y_min = *ref_min_max.first;
                            appState.active->ref_y_max = *ref_min_max.second;
                        }
                        auto prim_min_max = std::minmax_element(appState.active->loadedData[0].primaryDetector.begin(), appState.active->loadedData[0].primaryDetector.end());
                        appState.active->prim_y_min = *prim_min_max.first;
                        appState.active->prim_y_max = *prim_min_max.second;
                    }
                }
            }
            ImGui::PopStyleColor(3);

            // Row 4b: Tracking cursor (off / on) — shares the workspace cursor
            // flag (Ctrl+Q / Spectrum panel toggle).
            if (renderCursorTogglePair(appState.active->spectrum.showTrackingCursor,
                                   "on##IfgCursorOn", "off##IfgCursorOff"))
                appState.needsRedraw = true;

            // Row 5: X correction (Hilbert / Peaks) — only when feature is available
            const bool canPeakFind = !appState.active->datasetInfo.axisIsCorrected && appState.active->datasetInfo.hasReferenceChannel;
            if (canPeakFind) {
                ImGui::Text("X correction");
                ImGui::SameLine();
                const bool hilbSel = (appState.active->xCorrectionMethod == 0);
                const bool peakSel = (appState.active->xCorrectionMethod == 1);

                ImGui::PushStyleColor(ImGuiCol_Button,        cfgBtnColors[hilbSel ? 1 : 0]);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered,  hilbSel ? cfgBtnColors[1] : ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive,   cfgBtnColors[1]);
                if (ImGui::Button("Hilbert##XCorrHilb")) {
                    if (appState.active->xCorrectionMethod != 0) {
                        appState.active->xCorrectionMethod = 0;
                        appState.active->hilbertXCache.clear();
                        appState.active->peakPositionsCache.clear();
                        appState.active->spectrum.cachedFrequencies.clear();
                        appState.active->spectrum.cachedSpectra.clear();
                        appState.active->spectrum.lastPrimaryPrints.clear();
                        appState.active->spectrum.lastSpectrumParams.clear();
                        appState.active->spectrum.pendingSpectra_.clear();
                        appState.needsRedraw = true;
                    }
                }
                ImGui::PopStyleColor(3);
                ImGui::SameLine(0.0f, 0.0f);

                ImGui::PushStyleColor(ImGuiCol_Button,        cfgBtnColors[peakSel ? 1 : 0]);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered,  peakSel ? cfgBtnColors[1] : ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive,   cfgBtnColors[1]);
                if (ImGui::Button("Peaks##XCorrPeak")) {
                    if (appState.active->xCorrectionMethod != 1) {
                        appState.active->xCorrectionMethod = 1;
                        appState.active->hilbertXCache.clear();
                        appState.active->peakPositionsCache.clear();
                        appState.active->spectrum.cachedFrequencies.clear();
                        appState.active->spectrum.cachedSpectra.clear();
                        appState.active->spectrum.lastPrimaryPrints.clear();
                        appState.active->spectrum.lastSpectrumParams.clear();
                        appState.active->spectrum.pendingSpectra_.clear();
                        appState.needsRedraw = true;
                    }
                }
                ImGui::PopStyleColor(3);

                // Row 7: Peak prominence slider — only visible when PeakFinding active
                if (appState.active->xCorrectionMethod == 1) {
                    ImGui::Text("Peak promin.");
                    ImGui::SameLine();
                    float prom = appState.active->peakProminenceThreshold;
                    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
                    if (ImGui::SliderFloat("##PeakProm", &prom, 0.0f, 0.5f, "%.3f")) {
                        if (std::abs(prom - appState.active->peakProminenceThreshold) > 1e-6f) {
                            appState.active->peakProminenceThreshold = prom;
                            appState.active->hilbertXCache.clear();
                            appState.active->peakPositionsCache.clear();
                            appState.active->spectrum.cachedFrequencies.clear();
                            appState.active->spectrum.cachedSpectra.clear();
                            appState.active->spectrum.lastPrimaryPrints.clear();
                            appState.active->spectrum.lastSpectrumParams.clear();
                            appState.active->spectrum.pendingSpectra_.clear();
                            appState.needsRedraw = true;
                        }
                    }

                    // Row 8: Peak indicators (off / on) — only in sample mode
                    if (appState.active->xAxisBase != 0) ImGui::BeginDisabled();
                    ImGui::Text("Peak markers");
                    ImGui::SameLine();
                    const bool pmOff = !appState.active->showPeakIndicators;
                    const bool pmOn  =  appState.active->showPeakIndicators;

                    ImGui::PushStyleColor(ImGuiCol_Button,        cfgBtnColors[pmOff ? 1 : 0]);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,  pmOff ? cfgBtnColors[1] : ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered));
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive,   cfgBtnColors[1]);
                    if (ImGui::Button("off##PmOff")) {
                        if (appState.active->showPeakIndicators) {
                            appState.active->showPeakIndicators = false;
                            appState.needsRedraw = true;
                        }
                    }
                    ImGui::PopStyleColor(3);
                    ImGui::SameLine(0.0f, 0.0f);

                    ImGui::PushStyleColor(ImGuiCol_Button,        cfgBtnColors[pmOn ? 1 : 0]);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,  pmOn ? cfgBtnColors[1] : ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered));
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive,   cfgBtnColors[1]);
                    if (ImGui::Button("on##PmOn")) {
                        if (!appState.active->showPeakIndicators) {
                            appState.active->showPeakIndicators = true;
                            appState.needsRedraw = true;
                        }
                    }
                    ImGui::PopStyleColor(3);
                    if (appState.active->xAxisBase != 0) ImGui::EndDisabled();
                }
            }

            // Last section of the panel — Interferogram trimming (off/on +
            // window widgets), visually separated from the settings above.
            // Trimming feeds the CALC read path only (workspaceReadForCalc);
            // the plots keep drawing the full curves and shade what is cut.
            ImGui::Dummy(ImVec2(0.0f, 6.0f));
            ImGui::Separator();
            ImGui::Dummy(ImVec2(0.0f, 6.0f));
            renderTrimToggleRow(appState, cfgBtnColors);
            renderTrimParamRows(appState, cfgBtnColors);
        } else {
            ImGui::Text("No data loaded.");
        }
        ImGui::End();

}
