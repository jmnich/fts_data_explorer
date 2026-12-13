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
#include "spectral_toolbox.h"
#include "minmax_decimation.h"
#include "range_cache.h"

struct InterferogramData;
class AppState;

class AllanVariance {
public:
    AppState* appState;

    std::vector<double> cachedSurfaceWavelengths;
    std::vector<double> cachedSurfaceTaus;
    std::vector<double> cachedSurfaceAllanVar;
    // Draw-time max-min decimation cache for the 2D slice curve (display-only;
    // the caches above stay full resolution).
    MinMaxDecimateCache sliceDecimate_;
    // Cached 2D slice (the tau row of the MxN surface) plus its (min,max).
    // Rebuilt only when the surface, the row index or the tau count changes,
    // so per-frame hover work is O(1) instead of a full row copy + two
    // std::minmax_element scans — and, the vector being stable, the slice's
    // decimation cache (sliceDecimate_) hits instead of re-decimating.
    struct SliceCache {
        const double* src = nullptr;   // surface pointer (key)
        std::size_t size = 0;          // surface size (key)
        int sliceIdx = -1;             // row index (key)
        int numTaus = -1;              // row length (key)
        long stamp = 0;                // O(1) content stamp of the surface (key)
        std::vector<double> y;         // the cached row itself
        RangeCacheEntry range;         // its cached (min, max)
        /// Drop the cached row (panel reset / surface cleared).
        void invalidate() {
            src = nullptr;
            size = 0;
            sliceIdx = -1;
            numTaus = -1;
            stamp = 0;
            y.clear();
            range.invalidate();
        }
    } sliceCache_;
    int numSurfaceWavelengths;
    int numSurfaceTaus;
    int fileCount;
    bool allanAvailable;

    int selectedSliceIndex;

    bool calcInProgress;
    int progressTotal;
    int progressCurrent;

    bool isSelectingXRange;
    double selectionStartX;
    double selectionEndX;
    bool shouldAutoscale;
    bool firstLoadCompleted;
    double manualXMin;
    double manualXMax;
    double manualYMin;
    double manualYMax;
    double savedYMin;
    double savedYMax;

    bool leftArrowPressedLastFrame;
    bool rightArrowPressedLastFrame;
    bool leftArrowHandleFlag;
    bool rightArrowHandleFlag;

    double pendingNextXMin;
    double pendingNextXMax;

    int xUnitSelector;
int wavelengthDecimation;
    double xRangeMin;
    double xRangeMax;
    int calcBaseSelector;  // 0 = "100% T", 1 = "Spectrum"

    AllanVariance();
    void reset();

    void renderAllanContents(bool showTrackingCursor);

    /// Cached 2D slice row of the MxN Allan surface (see SliceCache): rebuilt
    /// only when the surface pointer/size/content stamp, the row index or the
    /// tau count changes. Empty when the row lies outside the surface.
    const std::vector<double>& sliceRow(int sliceIdx, int numTaus);

    void startCalculation();
    bool tickCalculation();

    // Park/resume mirror support (M2.1): heavy members (caches, futures) are
    // moved, scalars copied, atomic counters snapshotted. Every per-workspace
    // field must appear in BOTH directions (incl. the private calcState).

    static void computeAllanVariance(const std::vector<double>& signal,
                                      std::vector<double>& outTau,
                                      std::vector<double>& outAllanVar);

private:
    struct CalculationState {
        int phase = 0;  // 0=average, 1=transmittance, 2=allan
        int progressCurrent = 0;
        int progressTotal = 0;

        std::vector<double> avgSumY;
        std::vector<double> avgX;
        size_t avgNumBins = 0;
        int avgValidFiles = 0;

        std::vector<std::vector<double>> fileSpectraY;
        std::vector<std::vector<double>> transmittanceCurves;

        // Parallel execution state for phase 0
        std::vector<std::future<SpectralToolbox::ProcessedSpectrum>> pendingAvgFutures;
        std::vector<std::string> pendingAvgFileIds;   // parallel to pendingAvgFutures
        std::map<std::string, SpectralToolbox::ProcessedSpectrum> avgFileResults;  // buffer
        std::atomic<int> completedAvgCount{0};
        int totalAvgSubmitted{0};
        bool batchAvgActive{false};

        // Parallel execution state for phase 2
        using AllanResult = std::vector<double>;
        std::vector<std::future<AllanResult>> pendingAllanFutures;
        std::atomic<int> completedAllanCount{0};
        int totalAllanSubmitted{0};
        bool batchAllanActive{false};

        void reset() {
            phase = 0;
            progressCurrent = 0;
            progressTotal = 0;
            avgSumY.clear();
            avgX.clear();
            avgNumBins = 0;
            avgValidFiles = 0;
            fileSpectraY.clear();
            transmittanceCurves.clear();
            pendingAvgFutures.clear();
            pendingAvgFileIds.clear();
            avgFileResults.clear();
            completedAvgCount = 0;
            totalAvgSubmitted = 0;
            batchAvgActive = false;
            pendingAllanFutures.clear();
            completedAllanCount = 0;
            totalAllanSubmitted = 0;
            batchAllanActive = false;
        }
    };

    CalculationState calcState;

    bool tickPhase0_AverageSpectrum();
    bool tickPhase1_Transmittance();
    bool tickPhase2_AllanVariance();

};
