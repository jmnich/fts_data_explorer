#pragma once

#include <vector>
#include <string>
#include <map>
#include "pthread_compat.h"
#include <future>
#include <atomic>
#include <memory>
#include "imgui.h"
#include "implot.h"
#include "apodization.h"
#include "spectral_plot.h"
#include "spectral_toolbox.h"
#include "running_stats.h"
#include "range_cache.h"

struct InterferogramData;
class AppState;

class SnrSpectrum {
public:
    AppState* appState;

    std::vector<double> cachedSnrY;
    std::vector<double> cachedSnrX;
    // Draw-time max-min decimation cache (display-only; the caches above stay
    // full resolution).
    MinMaxDecimateCache decimateCache_;
    // Cached (min,max) of cachedSnrY for the Y-axis supplier
    // (RangeCacheEntry, see panels/range_cache.h): the old
    // std::minmax_element rescanned the whole full-resolution SNR curve on
    // every setupAxes call — an unchanged frame is O(1) now.
    RangeCacheEntry yRange_;
    int fileCount;
    bool snrAvailable;

    bool calcInProgress;
    int progressTotal;
    int progressCurrent;

    // Unified view/interaction state (zoom window, selectors, unit switch,
    // shift+drag, arrow pan) — see spectral_plot.h for the phase contract.
    SpectralPlotView plot;

    std::vector<double> calcCommonX;
    size_t calcNumBins;
    int calcValidFiles;
    std::vector<RunningStats> calcStats;   // per-bin Welford mean/variance

    // Parallel execution state
    std::vector<std::future<SpectralToolbox::ProcessedSpectrum>> pendingFutures_;
    std::vector<std::string> pendingFileIds_;   // parallel to pendingFutures_
    std::vector<int> pendingUnits_;             // submit-time xUnit per future (N3)
    std::map<std::string, SpectralToolbox::ProcessedSpectrum> fileResults_;  // buffer
    // Unit each fileResults_ entry's X is currently in (set at poll time after
    // the N3 conversion) — the tick-time unit switch normalizes per entry, so
    // an entry polled in the same frame as the switch is not converted twice.
    std::map<std::string, int> fileResultUnits_;
    std::atomic<int> completedCount_{0};
    int totalSubmitted_{0};
    bool batchActive_{false};

    SnrSpectrum();
    void reset();

    void renderSnrContents(bool showTrackingCursor);

    void startCalculation();
    bool tickCalculation();

    // Park/resume mirror support (M2.1): heavy members (caches, futures) are
    // moved, scalars copied, the atomic counter snapshotted. Every
    // per-workspace field must appear in BOTH directions.
};
