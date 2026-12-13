#pragma once

#include <vector>
#include <string>
#include <complex>
#include <map>
#include <array>
#include "pthread_compat.h"
#include <future>
#include <atomic>
#include <memory>
#include "imgui.h"
#include "implot.h"
#include "apodization.h"
#include "spectral_plot.h"
#include "spectral_toolbox.h"
#include "range_cache.h"

// Forward declaration to avoid circular dependency
class AppState;
struct InterferogramData;

// Staleness fingerprint of a primary-detector vector: its size plus the exact
// sampled iteration set isSpectrumDirty uses (see fingerprintOf). Replaces the
// old full-vector copies in Spectrum::lastPrimaryPrints — the map used to hold
// a complete duplicate of every file's raw detector.
// Construct only via fingerprintOf() so every stamp site and the dirty check
// sample the same point set.
struct PrimaryFingerprint {
    std::size_t size = 0;
    std::vector<double> samples;   // exact iteration set, see fingerprintOf()
    // C++17: defaulted comparisons need C++20 — written by hand.
    bool operator==(const PrimaryFingerprint& o) const {
        return size == o.size && samples == o.samples;
    }
    bool operator!=(const PrimaryFingerprint& o) const { return !(*this == o); }
};

// Reproduces isSpectrumDirty's exact iteration: stride = max(1, n/10),
// i = 0, stride, 2*stride, ... while i < n — ceil(n / stride) samples:
// n=19 -> 19 samples, n=29 -> 15, n=101 -> 11; 10..15 for n in [20, 99],
// 10..11 for n >= 100. Do not "simplify" to a fixed sample count.
PrimaryFingerprint fingerprintOf(const std::vector<double>& v);

class Spectrum {
public:
    // Reference to app state for accessing raw data cache
    class AppState* appState;

    // Spectrum data caching for multiple files
    std::map<std::string, std::vector<double>> cachedSpectra;
    std::map<std::string, std::vector<double>> cachedFrequencies;
    // Draw-time display state (per file): the dB/normalize display buffer and
    // its max-min decimation caches (DecimationCacheSet — one cache per file
    // key, see panels/minmax_decimation.{h,cpp}). The caches above stay full
    // resolution — decimation only ever touches these frame-local buffers.
    std::map<std::string, std::vector<double>> spectrumDisplay_;
    DecimationCacheSet spectrumDecimate_;
    // Rebuild key of one file's display buffer (see DisplayBufferKey in
    // panels/range_cache.h): the buffer is rebuilt ONLY when the spectrum
    // content or a display selector changes, so plain hover/pan frames reuse
    // it — and because the buffer is untouched, its displayFingerprint stamp
    // stays stable and the decimation cache hits instead of re-decimating.
    std::map<std::string, DisplayBufferKey> spectrumDisplayKeys_;
    // Per-file cached ranges (RangeCacheEntry, see panels/range_cache.h):
    // the raw full-resolution max (the normalize factor the tracking cursor
    // applies per hovered point) and the display-space (min,max) the Y-axis
    // supplier needs. Both used to be full max_element / per-point scans on
    // every hover frame.
    std::map<std::string, RangeCacheEntry> spectrumFullRange_;
    std::map<std::string, RangeCacheEntry> spectrumDisplayRange_;
    std::map<std::string, PrimaryFingerprint> lastPrimaryPrints;
    // Per-file rejection reason (non-monotonic axis, degenerate input). The
    // empty caches + stamps are still recorded so the dirty check does not
    // retry every frame; a params/data change clears the failure naturally.
    std::map<std::string, std::string> spectrumErrors;
    bool spectrumDirty;
    
    // Unified view/interaction state (zoom window, selectors, unit switch,
    // shift+drag, arrow pan) — see spectral_plot.h for the phase contract.
    SpectralPlotView plot;

    // Tracking cursor state
    bool showTrackingCursor;

    // UI controls for spectrum panel
    float refLaserTextbox; // Reference laser wavelength in um
    float detectorSensitivity; // Detector sensitivity in kV/W (0 = no conversion)
    char  detectorSensitivityText[32] = "NA"; // Display text for the UI textbox
    int Kpadding; // Zero-pad factor (N = n*(K+1)); 0 disables padding

    // Apodization
    int apodizationSelector; // index into Apodization::getWindowNames()
    ApodizationParams apodizationParams; // per-window parameters (sigma, rect width,
                                         // placement mode apodMode + apodShiftUm)
    // Manual-shift display value in the CURRENT X-axis unit — persists across
    // frames while the slider/textbox is active (a per-frame local would be
    // resynced from apodShiftUm and the slider would snap back on release).
    float apodShiftDisp = 0.0f;
    // While the shift slider/textbox is being dragged, the interferogram overlay
    // uses this live (converted) um value so the window redraws live; the stored
    // apodShiftUm (and the spectrum recompute) change only on release.
    bool apodShiftLive = false;
    float apodShiftLiveUm = 0.0f;

    // One spectrum-computation fingerprint:
    // {K, refLaser, apodSelector, activeParam, rectAsymMode, xMethod,
    //  prominence, reserved, apodMode, apodShiftUm,
    //  trimEnabled, trimCenter, trimWindowPercent, trimAsymPercent}.
    // Slots 10-13 carry the Interferogram trimming (see
    // workspace/interferogram_trim.h): a DISABLED trim stamps the historical
    // defaults (0 / kTrimCenterMid / 100 / 50) and the reserved slot 7 stays
    // 0.0, so the values are exactly what a pre-trim build stamped.
    static constexpr std::size_t kParamFingerprintSize = 14;

    // Per-file last-seen spectrum computation parameters (for cache invalidation)
    std::map<std::string, std::array<double, kParamFingerprintSize>> lastSpectrumParams;

    // Async spectrum pre-computation (Phase 5)
    struct PendingSpectrum {
        std::future<SpectralToolbox::ProcessedSpectrum> future;
        std::string fileId;
        PrimaryFingerprint primaryPrint;  // captured at submit; stamps lastPrimaryPrints on completion
        std::array<double, kParamFingerprintSize> params;   // fingerprint captured at submit time
    };
    std::vector<PendingSpectrum> pendingSpectra_;
    
    Spectrum();
    
    // Render spectrum contents for multiple files
    void renderSpectrumContents(const std::vector<std::pair<std::string, std::vector<double>>>& primaryDetectors,
                                const std::vector<InterferogramData>& rawDataCache = {});
    
    // Reset spectrum window state
    void resetSpectrumWindow();
    // Docked "Spectrum" config window (moved out of main.cpp, Phase-1 M1.2c).
    void renderPanel(AppState& s);
    
    // Evict display buffers / decimation caches whose spectrum cache is gone.
    void pruneDisplayCaches();

    // Raw (full-resolution) maximum of one cached spectrum — the normalize
    // factor. Cached per fileId: O(1) while the data is unchanged.
    double spectrumRawMax(const std::string& fileId,
                          const std::vector<double>& spec);

    // Display-space (min,max) of one cached spectrum for the Y-axis supplier
    // (dB / normalize / V→W are monotonic, so the extremes are the extremes of
    // the transform). Cached per fileId on (pointer, size, selector bits,
    // content stamp); returns false for an empty spectrum.
    bool spectrumDisplayRange(const std::string& fileId,
                              const std::vector<double>& spec,
                              double& lo, double& hi);

    // Check if spectrum needs recalculation for a specific file
    bool isSpectrumDirty(const std::string& fileId, const std::vector<double>& primaryDetector);
    
    // Poll pending async computations
    void pollPendingSpectra();

    // Build the current spectrum-param fingerprint — the same tuple
    // isSpectrumDirty compares against. Captured at submit time into
    // PendingSpectrum::params and written back at poll time so a param
    // change mid-compute cannot stamp the stale result as fresh.
    std::array<double, kParamFingerprintSize> currentSpectrumParams() const;

    // Compute spectrum for a file and store in cache. Uses current spectrum panel
    // settings (K, xUnit, refLaser, apodization, xCorrectionMethod, etc.).
    // Loads raw data from the active workspace. Returns false on failure.
    bool computeAndCacheSpectrum(const std::string& filePath, const std::string& fileId);

    // Synchronously recompute the spectrum cache for `fileIds` wherever it is
    // dirty (isSpectrumDirty): the stale-cache race guard for the T100
    // recompute chain — the Spectrum panel's async refresh would otherwise
    // leave old-params spectra visible (spectrum.cpp:493-495) and the T100
    // refresh would silently recompute against them. No-op on fresh entries.
    // Returns true when at least one requested file has a usable (non-empty)
    // spectrum, or when `fileIds` is empty; a rejected file is recorded in
    // spectrumErrors and skipped by the per-file transmittance loop.
    bool ensureSpectraFresh(const std::vector<std::string>& fileIds);

    // Park/resume mirror support (M2.1): heavy members (caches, futures) are
    // moved, scalars copied. Every per-workspace field must appear in BOTH
    // directions. Futures are moved, never copied.
};