#include "allan_variance.h"
#include "spectral_toolbox.h"
#include "interferogram_data.h"
#include "cursor_overlay.h"
#include "spectral_plot.h"   // decimatePlotCurve / displayFingerprint
#include "workspace_reader.h"
#include "theme.h"
#include "app_state.h"
#include "implot3d.h"
#include "imgui_internal.h"   // GetCurrentWindowRead()->SkipItems (hidden dock tab)
#include <cmath>
#include <algorithm>
#include <cstdio>
#include <limits>

static void SetupAxisTicksLimited(ImAxis axis, double min, double max, int maxTicks = 12) {
    double range = max - min;
    if (range <= 0.0) return;
    double roughStep = range / (maxTicks - 1);
    double exponent = std::floor(std::log10(roughStep));
    double fraction = roughStep / std::pow(10.0, exponent);
    double niceFraction;
    if (fraction <= 1.0) niceFraction = 1.0;
    else if (fraction <= 2.0) niceFraction = 2.0;
    else if (fraction <= 5.0) niceFraction = 5.0;
    else niceFraction = 10.0;
    double step = niceFraction * std::pow(10.0, exponent);
    double firstTick = std::ceil(min / step) * step;
    std::vector<double> ticks;
    ticks.reserve(maxTicks);
    for (double tick = firstTick; tick <= max + step * 0.5; tick += step) {
        // Snap to an exact step multiple (see panels/spectral_plot.cpp):
        // accumulated FP error otherwise yields labels like "-2.78e-17"
        // near zero. `t + 0.0` normalizes a snapped -0 back to +0.
        double t = std::round(tick / step) * step;
        ticks.push_back(t + 0.0);
    }
    if (!ticks.empty())
        ImPlot::SetupAxisTicks(axis, ticks.data(), ticks.size(), nullptr);
}

static double convertFromUmToDisplay(double um, int unit) {
    if (unit == 0) return SpectralToolbox::convertUmToCm(um);
    if (unit == 2) return SpectralToolbox::convertUmToTHz(um);
    return um;
}

AllanVariance::AllanVariance()
    : appState(nullptr),
      numSurfaceWavelengths(0),
      numSurfaceTaus(0),
      fileCount(0),
      allanAvailable(false),
      selectedSliceIndex(0),
      calcInProgress(false),
      progressTotal(0),
      progressCurrent(0),
      isSelectingXRange(false),
      selectionStartX(0.0),
      selectionEndX(0.0),
      shouldAutoscale(true),
      firstLoadCompleted(false),
      manualXMin(0.0),
      manualXMax(0.0),
      manualYMin(0.0),
      manualYMax(0.0),
      savedYMin(0.0),
      savedYMax(0.0),
      leftArrowPressedLastFrame(false),
      rightArrowPressedLastFrame(false),
      leftArrowHandleFlag(false),
      rightArrowHandleFlag(false),
      pendingNextXMin(0.0),
      pendingNextXMax(-1.0),
      xUnitSelector(1),
      wavelengthDecimation(5),
      xRangeMin(1.0),
      xRangeMax(30.0),
      calcBaseSelector(0),
      calcState()
{}

void AllanVariance::reset() {
    cachedSurfaceWavelengths.clear();
    cachedSurfaceTaus.clear();
    cachedSurfaceAllanVar.clear();
    numSurfaceWavelengths = 0;
    numSurfaceTaus = 0;
    fileCount = 0;
    allanAvailable = false;
    selectedSliceIndex = 0;
    calcInProgress = false;
    progressTotal = 0;
    progressCurrent = 0;

    isSelectingXRange = false;
    selectionStartX = 0.0;
    selectionEndX = 0.0;
    shouldAutoscale = true;
    firstLoadCompleted = false;
    manualXMin = 0.0;
    manualXMax = 0.0;
    manualYMin = 0.0;
    manualYMax = 0.0;
    savedYMin = 0.0;
    savedYMax = 0.0;
    leftArrowPressedLastFrame = false;
    rightArrowPressedLastFrame = false;
    leftArrowHandleFlag = false;
    rightArrowHandleFlag = false;
    pendingNextXMin = 0.0;
    pendingNextXMax = -1.0;

    calcState.reset();
    calcBaseSelector = 0;
    // Cached slice row / range follow the (now empty) surface.
    sliceCache_.invalidate();
    sliceDecimate_ = MinMaxDecimateCache();
}

static std::vector<double> getSliceData(const std::vector<double>& surfaceZ,
                                         int sliceIdx, int numTaus) {
    std::vector<double> slice(numTaus);
    for (int j = 0; j < numTaus; ++j)
        slice[j] = surfaceZ[sliceIdx * numTaus + j];
    return slice;
}

// Cached slice row: the render path rebuilt it (allocation + full copy) on
// every frame, and the surface is now full resolution. Rebuilt only when the
// key changes — surface pointer/size, its O(1) content stamp (an in-place
// refill keeps pointer and size), the row index or the tau count.
const std::vector<double>& AllanVariance::sliceRow(int sliceIdx, int numTaus) {
    SliceCache& c = sliceCache_;
    const long stamp = displayFingerprint(cachedSurfaceAllanVar);
    const bool reusable = c.src == cachedSurfaceAllanVar.data() &&
                          c.size == cachedSurfaceAllanVar.size() &&
                          c.sliceIdx == sliceIdx && c.numTaus == numTaus &&
                          c.stamp == stamp &&
                          c.y.size() == static_cast<std::size_t>(numTaus);
    if (reusable) return c.y;
    c.src = cachedSurfaceAllanVar.data();
    c.size = cachedSurfaceAllanVar.size();
    c.sliceIdx = sliceIdx;
    c.numTaus = numTaus;
    c.stamp = stamp;
    c.range.invalidate();
    const std::size_t need = (numTaus > 0 && sliceIdx >= 0)
        ? static_cast<std::size_t>(sliceIdx) * static_cast<std::size_t>(numTaus) +
              static_cast<std::size_t>(numTaus)
        : 0;
    if (need == 0 || need > cachedSurfaceAllanVar.size())
        c.y.clear();
    else
        c.y = getSliceData(cachedSurfaceAllanVar, sliceIdx, numTaus);
    return c.y;
}

void AllanVariance::renderAllanContents(bool showTrackingCursor) {
    // Stale-data overlay shared with the experiment tabs (in-plot message +
    // Recompute button; button hidden while the recompute chain is busy).
    // Drawn over the 2D slice plot (the primary result view; the 3D surface's
    // top-left already hosts the calc-base label).
    auto renderStaleIfNeeded = [this](const ImVec2& rMin, const ImVec2& rMax) {
        if (!appState || !appState->hasWorkspace()) return;
        if (!allanOutdated(*appState) &&
            !chainTargetsPanel(*appState, PanelKind::Allan))
            return;
        renderStaleDataOverlay(ImGui::GetWindowDrawList(), rMin, rMax,
                               "Stale data: source changed.",
                               panelStaleDetails(*appState, PanelKind::Allan),
                               "##staleRecomputeAllan",
                               !artifactRecomputeBusy(*appState, PanelKind::Allan),
                               [this]() {
                                   requestRecomputeChain(*appState, PanelKind::Allan);
                               });
    };

    // ---- In-plot progress bar while a recalculation runs: the bar is the
    // ONLY thing in the plot area (no placeholder text, no stale overlay) —
    // mirrors the config-panel bar that replaces the Calculate button. Allan
    // has no SpectralPlotView phases before this point, so no view state
    // needs to survive the early return.
    if (calcInProgress) {
        ImVec2 avail = ImGui::GetContentRegionAvail();
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImVec4(0.2f, 0.6f, 0.5f, 1.0f));
        char pctBuf[48];
        float pct = progressTotal > 0
            ? (float)progressCurrent / (float)progressTotal : 0.0f;
        std::snprintf(pctBuf, sizeof(pctBuf), "Calculating Allan (%.0f%%)", pct * 100.0f);
        const float barW = std::min(avail.x * 0.6f, 400.0f);
        ImGui::SetCursorPos(ImVec2((avail.x - barW) * 0.5f,
                                   (avail.y - ImGui::GetFrameHeight()) * 0.5f));
        ImGui::ProgressBar(pct, ImVec2(barW, 0), pctBuf);
        ImGui::PopStyleColor();
        return;
    }

    if (!allanAvailable || cachedSurfaceWavelengths.empty() ||
        cachedSurfaceTaus.empty() || cachedSurfaceAllanVar.empty()) {
        ImVec2 avail = ImGui::GetContentRegionAvail();
        ImVec2 textSize = ImGui::CalcTextSize("No Allan variance available");
        const ImVec2 contentMin = ImGui::GetCursorScreenPos();
        ImGui::SetCursorPos(ImVec2(
            (avail.x - textSize.x) * 0.5f,
            (avail.y - textSize.y) * 0.5f));
        ImGui::Text("No Allan variance available");
        renderStaleIfNeeded(contentMin,
                            ImVec2(contentMin.x + avail.x, contentMin.y + avail.y));
        return;
    }

    // Defensive: every index below assumes a valid slice (the tick path
    // clamps on completion, but restore/seed paths must be covered too).
    if (selectedSliceIndex < 0 ||
        selectedSliceIndex >= static_cast<int>(cachedSurfaceWavelengths.size()))
        selectedSliceIndex = static_cast<int>(cachedSurfaceWavelengths.size()) - 1;
    if (numSurfaceWavelengths != static_cast<int>(cachedSurfaceWavelengths.size()))
        numSurfaceWavelengths = static_cast<int>(cachedSurfaceWavelengths.size());
    if (numSurfaceTaus != static_cast<int>(cachedSurfaceTaus.size()))
        numSurfaceTaus = static_cast<int>(cachedSurfaceTaus.size());

    {
        const char* unitStr = (xUnitSelector == 0) ? "cm-1"
                           : (xUnitSelector == 1) ? "\xC2\xB5""m"
                                                   : "THz";
        double wl = convertFromUmToDisplay(cachedSurfaceWavelengths[selectedSliceIndex], xUnitSelector);
        char buf[128];
        std::snprintf(buf, sizeof(buf), "Slice: %.3f %s | Allan, %d files",
                      wl, unitStr, fileCount);
        ImVec2 textSz = ImGui::CalcTextSize(buf);
        float availWidth = ImGui::GetContentRegionAvail().x;
        ImGui::SameLine(availWidth - textSz.x - ImGui::GetStyle().ItemSpacing.x);
        ImGui::Text("%s", buf);
    }

    float totalHeight = ImGui::GetContentRegionAvail().y;
    float sliderHeight  = 30.0f;
    float spacing       = ImGui::GetStyle().ItemSpacing.y * 2.0f;
    float plot2dHeight  = (totalHeight - sliderHeight - spacing) / 2.5f;
    float surfaceHeight = plot2dHeight * 1.5f;
    if (surfaceHeight < 60.0f) surfaceHeight = 60.0f;
    if (plot2dHeight  < 40.0f) plot2dHeight  = 40.0f;

    if (surfaceHeight > 60.0f) {
        ImPlot3DFlags plot3dFlags = ImPlot3DFlags_NoTitle | ImPlot3DFlags_NoLegend;
        {
            ImVec4 allan3dGridCol = ImPlot3D::GetStyle().Colors[ImPlot3DCol_AxisGrid];
            allan3dGridCol.w *= appState->gridAlpha;
            ImPlot3D::PushStyleColor(ImPlot3DCol_AxisGrid, allan3dGridCol);
        }
        if (ImPlot3D::BeginPlot(workspacePlotId("Allan3DSurface").c_str(), ImVec2(-1, surfaceHeight), plot3dFlags)) {
            const int M = numSurfaceWavelengths;
            const int N = numSurfaceTaus;
            const int total = M * N;

            std::vector<float> xs_f(total);
            std::vector<float> ys_f(total);
            std::vector<float> zs_f(total);

            std::vector<float> displayWl(M);
            for (int i = 0; i < M; ++i)
                displayWl[i] = (float)convertFromUmToDisplay(cachedSurfaceWavelengths[i], xUnitSelector);

            float xMin = displayWl[0], xMax = displayWl[0];
            float yMinF = (float)std::max(cachedSurfaceTaus[0], 1.0);
            float yMaxF = (float)std::max(cachedSurfaceTaus[0], 1.0);
            float zMinF = 0, zMaxF = 0;
            bool firstZ = true;

            for (int j = 0; j < M; ++j) {
                if (displayWl[j] < xMin) xMin = displayWl[j];
                if (displayWl[j] > xMax) xMax = displayWl[j];
            }
            for (int i = 0; i < N; ++i) {
                float yv = (float)std::max(cachedSurfaceTaus[i], 1.0);
                if (yv < yMinF) yMinF = yv;
                if (yv > yMaxF) yMaxF = yv;
            }

            for (int i = 0; i < N; ++i) {
                float yVal = (float)std::max(cachedSurfaceTaus[i], 1.0);
                for (int j = 0; j < M; ++j) {
                    int idx = i * M + j;
                    xs_f[idx] = displayWl[j];
                    ys_f[idx] = yVal;
                    double v = cachedSurfaceAllanVar[j * N + i];
                    float z = (float)std::log10(std::max(v, 1e-30));
                    zs_f[idx] = z;
                    if (firstZ) { zMinF = z; zMaxF = z; firstZ = false; }
                    else { if (z < zMinF) zMinF = z; if (z > zMaxF) zMaxF = z; }
                }
            }

            float xPad = (xMax - xMin) * 0.05f;

            const char* xLabel = (xUnitSelector == 0) ? "Wavenumber (cm-1)"
                           : (xUnitSelector == 1) ? "Wavelength (\xC2\xB5""m)"
                                                   : "Frequency (THz)";
            ImPlot3D::SetupAxis(ImAxis3D_X, xLabel);
            ImPlot3D::SetupAxis(ImAxis3D_Y, "Tau");
            ImPlot3D::SetupAxis(ImAxis3D_Z, "AV");

            ImPlot3D::SetupAxisScale(ImAxis3D_Y, ImPlot3DScale_Log10);

            ImPlot3D::SetupAxisLimits(ImAxis3D_X, xMin - xPad, xMax + xPad, ImPlot3DCond_Always);
            ImPlot3D::SetupAxisLimits(ImAxis3D_Y, yMinF * 0.9f, yMaxF * 1.1f, ImPlot3DCond_Always);
            ImPlot3D::SetupAxisLimits(ImAxis3D_Z, zMinF - 1.0f, zMaxF + 1.0f, ImPlot3DCond_Always);

            {
                float xRange = xMax - xMin;
                if (xRange <= 0) xRange = 1.0f;
                int xTicks = 5;
                std::vector<double> xt(xTicks);
                for (int i = 0; i < xTicks; ++i)
                    xt[i] = (double)(xMin + xRange * i / (xTicks - 1));
                ImPlot3D::SetupAxisTicks(ImAxis3D_X, xt.data(), xTicks);
            }

            ImPlot3D::PushColormap(ImPlot3DColormap_Viridis);
            ImPlot3DSpec surfSpec;
            surfSpec.FillAlpha = 0.85f;
            ImPlot3D::PlotSurface("AllanSurf", xs_f.data(), ys_f.data(), zs_f.data(),
                                  M, N, 0.0, 0.0, surfSpec);
            ImPlot3D::PopColormap();

            if (selectedSliceIndex >= 0 && selectedSliceIndex < M) {
                float px = displayWl[selectedSliceIndex];

                std::vector<float> curveXs(N);
                std::vector<float> curveYs(N);
                std::vector<float> curveZs(N);
                float curveYmin, curveYmax;
                for (int i = 0; i < N; ++i) {
                    curveXs[i] = px;
                    curveYs[i] = (float)std::max(cachedSurfaceTaus[i], 1.0);
                    double v = cachedSurfaceAllanVar[selectedSliceIndex * N + i];
                    curveZs[i] = (float)std::log10(std::max(v, 1e-30));
                    if (i == 0) { curveYmin = curveYmax = curveYs[i]; }
                    else {
                        if (curveYs[i] < curveYmin) curveYmin = curveYs[i];
                        if (curveYs[i] > curveYmax) curveYmax = curveYs[i];
                    }
                }
                ImPlot3DSpec lineWhite;
                lineWhite.LineColor = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
                lineWhite.LineWeight = 4.0f;

                std::vector<float> curveZsFront(N);
                for (int i = 0; i < N; ++i)
                    curveZsFront[i] = curveZs[i] + 0.2f;

                ImPlot3DSpec lineShadow;
                lineShadow.LineColor = ImVec4(0.0f, 0.0f, 0.0f, 0.8f);
                lineShadow.LineWeight = 6.0f;
                ImPlot3D::PlotLine("##AllanSliceCurveShadow", curveXs.data(), curveYs.data(), curveZsFront.data(), N, lineShadow);

                ImPlot3D::PlotLine("##AllanSliceCurve", curveXs.data(), curveYs.data(), curveZs.data(), N, lineWhite);

                float bottomX[2] = { px, px };
                float bottomY[2] = { curveYmin, curveYmax };
                float bottomZ[2] = { zMinF, zMinF };
                ImPlot3D::PlotLine("##AllanBottomLine", bottomX, bottomY, bottomZ, 2, lineWhite);

                float vLeftX[2]  = { px, px };
                float vLeftY[2]  = { curveYmin, curveYmin };
                float vLeftZ[2]  = { zMinF, curveZs[0] };
                float vLeftZFront[2] = { zMinF, curveZsFront[0] };
                ImPlot3D::PlotLine("##AllanVLeftShadow", vLeftX, vLeftY, vLeftZFront, 2, lineShadow);
                ImPlot3D::PlotLine("##AllanVLeft", vLeftX, vLeftY, vLeftZ, 2, lineWhite);

                int lastTau = N - 1;
                float vRightX[2] = { px, px };
                float vRightY[2] = { curveYmax, curveYmax };
                float vRightZ[2] = { zMinF, curveZs[lastTau] };
                float vRightZFront[2] = { zMinF, curveZsFront[lastTau] };
                ImPlot3D::PlotLine("##AllanVRightShadow", vRightX, vRightY, vRightZFront, 2, lineShadow);
                ImPlot3D::PlotLine("##AllanVRight", vRightX, vRightY, vRightZ, 2, lineWhite);
            }

            ImPlot3D::EndPlot();

            // Overlay label in top-left of 3D plot area showing calc base mode
            if (ImGui::GetItemRectSize().x > 0.0f && ImGui::GetItemRectSize().y > 0.0f) {
                ImDrawList* drawList = ImGui::GetWindowDrawList();
                ImVec2 plotMin = ImGui::GetItemRectMin();
                const char* label = (calcBaseSelector == 0) ? "100% T" : "Spectrum";
                ImVec2 textSize = ImGui::CalcTextSize(label);
                ImVec2 textPos = ImVec2(plotMin.x + 8.0f, plotMin.y + 8.0f);
                ImVec2 bgMin = ImVec2(textPos.x - 4.0f, textPos.y - 2.0f);
                ImVec2 bgMax = ImVec2(textPos.x + textSize.x + 4.0f, textPos.y + textSize.y + 2.0f);
                drawList->AddRectFilled(bgMin, bgMax, ImGui::GetColorU32(ImVec4(0.0f, 0.0f, 0.0f, 0.6f)));
                drawList->AddText(textPos, ImGui::GetColorU32(ImVec4(1.0f, 1.0f, 1.0f, 0.9f)), label);
            }
        }
        ImPlot3D::PopStyleColor();

    }

    // Cached slice row (sliceRow): the per-frame allocation + row copy is gone
    // and, the vector being stable, its decimation cache keeps hitting.
    const std::vector<double>& sliceY = sliceRow(selectedSliceIndex,
                                                 numSurfaceTaus);

    if (plot2dHeight > 40.0f) {
        // Plot rect for the stale-warning overlay (2D slice plot).
        ImVec2 slicePlotPos(0.0f, 0.0f), slicePlotSize(0.0f, 0.0f);
        bool isFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
        if (isFocused && ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            shouldAutoscale = true;
            pendingNextXMin = 0.0;
            pendingNextXMax = -1.0;
            manualXMin = 0.0;
            manualXMax = 0.0;
        }
        if (!isFocused) {
            leftArrowPressedLastFrame = false;
            rightArrowPressedLastFrame = false;
            leftArrowHandleFlag = false;
            rightArrowHandleFlag = false;
        }

        if (isFocused) {
            if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) && !leftArrowPressedLastFrame) {
                leftArrowPressedLastFrame = true;
                leftArrowHandleFlag = true;
            } else if (ImGui::IsKeyReleased(ImGuiKey_LeftArrow)) {
                leftArrowPressedLastFrame = false;
                leftArrowHandleFlag = false;
            }
            if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) && !rightArrowPressedLastFrame) {
                rightArrowPressedLastFrame = true;
                rightArrowHandleFlag = true;
            } else if (ImGui::IsKeyReleased(ImGuiKey_RightArrow)) {
                rightArrowPressedLastFrame = false;
                rightArrowHandleFlag = false;
            }
        }

        if (!shouldAutoscale && pendingNextXMin >= pendingNextXMax) {
            double range = manualXMax - manualXMin;
            if (range > 0.0 && manualXMin < manualXMax) {
                if (leftArrowHandleFlag) {
                    double panAmount = range * 0.1;
                    double newMin = manualXMin - panAmount;
                    double newMax = manualXMax - panAmount;
                    ImPlot::SetNextAxisLimits(ImAxis_X1, newMin, newMax, ImPlotCond_Always);
                }
                if (rightArrowHandleFlag) {
                    double panAmount = range * 0.1;
                    double newMin = manualXMin + panAmount;
                    double newMax = manualXMax + panAmount;
                    ImPlot::SetNextAxisLimits(ImAxis_X1, newMin, newMax, ImPlotCond_Always);
                }
            }
        }

        // Hidden dock tabs set SkipItems: arming SetNextAxisLimits here would
        // be discarded by ImPlot's hidden-window early return, losing the
        // restored X range. Keep it armed until the panel is actually visible.
        if (pendingNextXMin < pendingNextXMax && !ImGui::GetCurrentWindowRead()->SkipItems) {
            ImPlot::SetNextAxisLimits(ImAxis_X1, pendingNextXMin, pendingNextXMax, ImPlotCond_Always);
            manualXMin = pendingNextXMin;
            manualXMax = pendingNextXMax;
            shouldAutoscale = false;
            pendingNextXMin = 0.0;
            pendingNextXMax = -1.0;
        }

        ImPlotFlags plot_flags = ImPlotFlags_NoTitle | ImPlotFlags_NoLegend;
        {
            ImVec4 allan2dGridCol = ImPlot::GetStyle().Colors[ImPlotCol_AxisGrid];
            allan2dGridCol.w *= appState->gridAlpha;
            ImPlot::PushStyleColor(ImPlotCol_AxisGrid, allan2dGridCol);
        }
        if (ImPlot::BeginPlot(workspacePlotId("AllanViewPlot").c_str(), ImVec2(-1, plot2dHeight), plot_flags)) {

            ImPlot::SetupAxisScale(ImAxis_X1, ImPlotScale_Log10);
            ImPlot::SetupAxisScale(ImAxis_Y1, ImPlotScale_Log10);

            ImPlotAxisFlags x_flags = ImPlotAxisFlags_NoTickMarks;
            ImPlotAxisFlags y_flags = ImPlotAxisFlags_NoLabel | ImPlotAxisFlags_NoTickMarks;

            ImPlot::SetupAxes("Integration Time (measurements)", "Allan Variance", x_flags, y_flags);

            if (shouldAutoscale && !cachedSurfaceTaus.empty()) {
                double xMin = std::min(cachedSurfaceTaus.front(), cachedSurfaceTaus.back());
                double xMax = std::max(cachedSurfaceTaus.front(), cachedSurfaceTaus.back());

                // Cached slice range (sliceCache_.range) — was a full
                // minmax_element on every autoscale frame. No slice (surface
                // too small for the row) keeps the neutral 0..1 window.
                double yMin = 0.0, yMax = 1.0;
                if (sliceCache_.range.resolve(sliceY)) {
                    yMin = sliceCache_.range.lo;
                    yMax = sliceCache_.range.hi;
                }

                if (xMin < xMax)
                    ImPlot::SetupAxisLimits(ImAxis_X1, xMin, xMax, ImPlotCond_Always);
                if (yMin <= 0.0) yMin = (yMax > 0.0 ? yMax * 1e-12 : 1e-12);
                ImPlot::SetupAxisLimits(ImAxis_Y1, yMin, yMax, ImPlotCond_Always);
                shouldAutoscale = false;
            }

            if (!firstLoadCompleted && !cachedSurfaceTaus.empty()) {
                if (manualXMin == 0.0 && manualXMax == 0.0)
                    shouldAutoscale = true;
                firstLoadCompleted = true;
            }

            {
                double xMin = manualXMin;
                double xMax = manualXMax;
                double yMin = savedYMin;
                double yMax = savedYMax;
                if (yMin >= yMax) {
                    // Cached slice range — this block runs on EVERY frame
                    // (tick limiting), so the old minmax_element was a
                    // per-frame full scan of the slice.
                    if (sliceCache_.range.resolve(sliceY)) {
                        yMin = sliceCache_.range.lo;
                        yMax = sliceCache_.range.hi;
                    }
                }
                if (xMin >= xMax) {
                    xMin = std::min(cachedSurfaceTaus.front(), cachedSurfaceTaus.back());
                    xMax = std::max(cachedSurfaceTaus.front(), cachedSurfaceTaus.back());
                }
                if (xMin < xMax) SetupAxisTicksLimited(ImAxis_X1, xMin, xMax);
                if (yMin < yMax) SetupAxisTicksLimited(ImAxis_Y1, yMin, yMax);
            }

            {
                bool shift = ImGui::GetIO().KeyShift;
                bool overPlot = ImPlot::IsPlotHovered();
                if (isFocused && overPlot && shift && !isSelectingXRange) {
                    isSelectingXRange = true;
                    selectionStartX = 0.0;
                    selectionEndX = 0.0;
                } else if (!shift && isSelectingXRange) {
                    isSelectingXRange = false;
                    if (selectionStartX != selectionEndX) {
                        double sX = selectionStartX;
                        double eX = selectionEndX;
                        if (sX > eX) std::swap(sX, eX);
                        pendingNextXMin = sX;
                        pendingNextXMax = eX;
                        manualXMin = sX;
                        manualXMax = eX;
                        shouldAutoscale = false;
                        // The armed X window applies on the NEXT frame's
                        // SetNextAxisLimits — without this the zoom never
                        // renders until the next input event wakes the loop.
                        appState->requestViewChangeRedraw();
                    }
                }
            }

            {
                ImPlotSpec spec;
                spec.LineColor = ImVec4(0.2f, 0.6f, 0.5f, 1.0f);
                spec.LineWeight = 2.0f;
                // Draw-time max-min decimation (display-only: cachedSurfaceTaus
                // and the slice data stay full resolution). A slice has fewer
                // points than the pixel budget, so this is a passthrough copy in
                // practice — it keeps every plot on the same rule.
                const DecimatedCurve slice = decimatePlotCurve(
                    cachedSurfaceTaus, sliceY, displayFingerprint(sliceY),
                    sliceDecimate_);
                ImPlot::PlotLine("Allan", slice.x, slice.y, slice.count, spec);
            }

            if (isSelectingXRange) {
                ImPlotPoint mousePos = ImPlot::GetPlotMousePos();
                double x_min_plot = ImPlot::GetPlotLimits().X.Min;
                double x_max_plot = ImPlot::GetPlotLimits().X.Max;
                double y_min_plot = ImPlot::GetPlotLimits().Y.Min;
                double y_max_plot = ImPlot::GetPlotLimits().Y.Max;
                if (selectionStartX == 0.0 && selectionEndX == 0.0)
                    selectionStartX = mousePos.x;
                double constrainedMouseX = std::clamp(mousePos.x, x_min_plot, x_max_plot);
                selectionEndX = constrainedMouseX;
                double selection_left = std::min(selectionStartX, selectionEndX);
                double selection_right = std::max(selectionStartX, selectionEndX);
                selection_left = std::clamp(selection_left, x_min_plot, x_max_plot);
                selection_right = std::clamp(selection_right, x_min_plot, x_max_plot);
                double shade_x[2] = {selection_left, selection_right};
                double shade_y1[2] = {y_min_plot, y_min_plot};
                double shade_y2[2] = {y_max_plot, y_max_plot};
                ImPlotSpec fillSpec;
                fillSpec.FillColor = ImVec4(0.5f, 0.0f, 0.5f, 0.3f);
                ImPlot::PlotShaded("##AllanSelectionFill", shade_x, shade_y1, shade_y2, 2, fillSpec);
                double start_x[2] = {selectionStartX, selectionStartX};
                double start_y[2] = {y_min_plot, y_max_plot};
                double end_x[2] = {selectionEndX, selectionEndX};
                double end_y[2] = {y_min_plot, y_max_plot};
                ImPlot::PlotLine("##AllanSelectionStart", start_x, start_y, 2);
                ImPlot::PlotLine("##AllanSelectionEnd", end_x, end_y, 2);
            }

            // Tracking cursor (shared overlay)
            if (showTrackingCursor && ImPlot::IsPlotHovered()) {
                const double mx = clampedCursorX();
                CursorHeaderSeg headerSegs[1];
                std::snprintf(headerSegs[0].text, sizeof(headerSegs[0].text),
                              "tau: %.4e", mx);

                std::vector<CursorCurve> cursorCurves;
                if (!cachedSurfaceTaus.empty() && !sliceY.empty()) {
                    CursorCurve cc;
                    cc.x = &cachedSurfaceTaus;
                    cc.y = &sliceY;
                    cc.color = ImVec4(0.2f, 0.6f, 0.5f, 1.0f);
                    cursorCurves.push_back(std::move(cc));
                }
                renderCursorOverlay(headerSegs, 1, cursorCurves,
                                    GetAccentBase(StringToAccentColor(appState->currentAccentColor)));
            }

            {
                const ImPlotRect lim = ImPlot::GetPlotLimits();
                if (lim.X.Min < lim.X.Max && pendingNextXMin >= pendingNextXMax) {
                    manualXMin = lim.X.Min;
                    manualXMax = lim.X.Max;
                }
                savedYMin = lim.Y.Min;
                savedYMax = lim.Y.Max;
            }

            // Stale-warning rect: GetPlotPos/GetPlotSize lock the setup phase,
            // so they must run AFTER every Setup* call (all PlotX ran here).
            slicePlotPos = ImPlot::GetPlotPos();
            slicePlotSize = ImPlot::GetPlotSize();

            ImPlot::EndPlot();
        }
        ImPlot::PopStyleColor();

        if (slicePlotSize.x > 0.0f && slicePlotSize.y > 0.0f)
            renderStaleIfNeeded(slicePlotPos,
                                ImVec2(slicePlotPos.x + slicePlotSize.x,
                                       slicePlotPos.y + slicePlotSize.y));
    }

    if (sliderHeight > 20.0f && numSurfaceWavelengths > 0) {
        const int M = numSurfaceWavelengths;
        std::vector<float> sliderDisplayWl(M);
        float wlMin, wlMax;
        for (int i = 0; i < M; ++i) {
            sliderDisplayWl[i] = (float)convertFromUmToDisplay(cachedSurfaceWavelengths[i], xUnitSelector);
            if (i == 0) { wlMin = wlMax = sliderDisplayWl[i]; }
            else {
                if (sliderDisplayWl[i] < wlMin) wlMin = sliderDisplayWl[i];
                if (sliderDisplayWl[i] > wlMax) wlMax = sliderDisplayWl[i];
            }
        }

        const char* unitStr = (xUnitSelector == 0) ? "cm-1"
                           : (xUnitSelector == 1) ? "\xC2\xB5""m"
                                                   : "THz";
        char fmtBuf[32];
        std::snprintf(fmtBuf, sizeof(fmtBuf), "%%.3f %s", unitStr);

        float curWl = sliderDisplayWl[selectedSliceIndex];
        float availWidth = ImGui::GetContentRegionAvail().x;
        ImGui::SetNextItemWidth(availWidth * 0.65f);
        if (ImGui::SliderFloat("##AllanSliceSlider", &curWl, wlMin, wlMax, fmtBuf)) {
            float bestDist = std::abs(curWl - sliderDisplayWl[0]);
            int bestIdx = 0;
            for (int i = 1; i < M; ++i) {
                float dist = std::abs(curWl - sliderDisplayWl[i]);
                if (dist < bestDist) { bestDist = dist; bestIdx = i; }
            }
            if (bestIdx != selectedSliceIndex) {
                selectedSliceIndex = bestIdx;
                shouldAutoscale = true;
                pendingNextXMin = 0.0;
                pendingNextXMax = -1.0;
            }
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(availWidth * 0.25f);
        float inputWl = curWl;
        if (ImGui::InputFloat("##AllanSliceInput", &inputWl, 0.0f, 0.0f, fmtBuf,
                              ImGuiInputTextFlags_EnterReturnsTrue)) {
            float bestDist = std::abs(inputWl - sliderDisplayWl[0]);
            int bestIdx = 0;
            for (int i = 1; i < M; ++i) {
                float dist = std::abs(inputWl - sliderDisplayWl[i]);
                if (dist < bestDist) { bestDist = dist; bestIdx = i; }
            }
            if (bestIdx != selectedSliceIndex) {
                selectedSliceIndex = bestIdx;
                shouldAutoscale = true;
                pendingNextXMin = 0.0;
                pendingNextXMax = -1.0;
            }
        }
    }
}

void AllanVariance::computeAllanVariance(const std::vector<double>& signal,
                                          std::vector<double>& outTau,
                                          std::vector<double>& outAllanVar) {
    size_t n = signal.size();
    if (n < 2) {
        outTau.clear();
        outAllanVar.clear();
        return;
    }
    size_t maxCluster = n / 2;
    outTau.resize(maxCluster);
    outAllanVar.resize(maxCluster);

    // Prefix sums -> O(n^2) instead of O(n^3). prefix[i] = sum(signal[0..i-1]).
    std::vector<double> prefix(n + 1, 0.0);
    for (size_t i = 0; i < n; ++i) prefix[i + 1] = prefix[i] + signal[i];

    for (size_t k = 1; k <= maxCluster; ++k) {
        double sumSq = 0.0;
        size_t count = 0;
        for (size_t j = 0; j + 2 * k <= n; ++j) {
            double m1 = (prefix[j + k]     - prefix[j])     / static_cast<double>(k);
            double m2 = (prefix[j + 2 * k] - prefix[j + k]) / static_cast<double>(k);
            double diff = m2 - m1;
            sumSq += diff * diff;
            ++count;
        }
        outTau[k - 1] = static_cast<double>(k);
        outAllanVar[k - 1] = (count > 0) ? (sumSq / static_cast<double>(count) / 2.0) : 0.0;
    }
}

void AllanVariance::startCalculation() {
    calcState.reset();
    calcState.phase = 0;
    calcInProgress = true;

    cachedSurfaceWavelengths.clear();
    cachedSurfaceTaus.clear();
    cachedSurfaceAllanVar.clear();
    numSurfaceWavelengths = 0;
    numSurfaceTaus = 0;
    fileCount = 0;
    allanAvailable = false;
    selectedSliceIndex = 0;
}

bool AllanVariance::tickCalculation() {
    if (!calcInProgress) return false;

    // Sync public progress for UI
    progressCurrent = calcState.progressCurrent;
    progressTotal = calcState.progressTotal;

    switch (calcState.phase) {
        case 0: return tickPhase0_AverageSpectrum();
        case 1: return tickPhase1_Transmittance();
        case 2: return tickPhase2_AllanVariance();
    }
    return true;
}

bool AllanVariance::tickPhase0_AverageSpectrum() {
    // Phase 1: Batch submission (first call only)
    if (!calcState.batchAvgActive) {
        calcState.batchAvgActive = true;
        calcState.completedAvgCount = 0;
        calcState.totalAvgSubmitted = 0;
        calcState.pendingAvgFutures.clear();
        calcState.pendingAvgFileIds.clear();
        calcState.avgFileResults.clear();
        calcState.avgValidFiles = 0;
        calcState.avgSumY.clear();
        calcState.fileSpectraY.clear();

        double refLaser = appState->active->spectrum.refLaserTextbox;
        int K = appState->active->spectrum.Kpadding;
        auto xUnit = static_cast<SpectralToolbox::SpectrumXUnit>(xUnitSelector);
        int apodSelector = appState->active->spectrum.apodizationSelector;
        auto apodParams = appState->active->spectrum.apodizationParams;

        for (size_t i = 0; i < appState->active->sortedFiles.size(); ++i) {
            if (i >= appState->active->filesSelectedForAveraging.size() ||
                !appState->active->filesSelectedForAveraging[i]) continue;

            std::string filePath = appState->active->sortedFiles[i];
            bool axisCorr = appState->active->datasetInfo.axisIsCorrected;
            bool hasPrecomp = appState->active->datasetInfo.hasPrecomputedSpectra;
            // Read the raw data on the main thread and capture it by value:
            // the workspace is mutated/replaced by the main thread (open,
            // close, member delete, Ctrl+H), so workers must never read it.
            // workspaceReadForCalc slices the member to this session's
            // interferogram trimming window (identity trim = full data).
            InterferogramData raw;
            try {
                raw = workspaceReadForCalc(appState->active->workspace, filePath,
                                           appState->active->ifgTrim);
            } catch (const std::exception& e) {
                fprintf(stderr, "WARNING: Skipping unreadable file in Allan Phase-1: %s: %s\n",
                        filePath.c_str(), e.what());
                continue;   // do not enqueue a future for the failed file
            }
auto fut = appState->computationPool->enqueue([raw = std::move(raw), refLaser, K, xUnit,
                                                   apodSelector, apodParams, axisCorr, hasPrecomp,
                                                   xMethod = static_cast<SpectralToolbox::XCorrectionMethod>(appState->active->xCorrectionMethod),
                                                   promThresh = appState->active->peakProminenceThreshold]() mutable {
                    if (hasPrecomp) {
                    SpectralToolbox::ProcessedSpectrum ps;
                    ps.spectrumX = raw.referenceDetector;
                    for (double& f : ps.spectrumX)
                        f = SpectralToolbox::convertXValue(f, SpectralToolbox::SpectrumXUnit::CmInv, xUnit);
                    ps.spectrumY = std::move(raw.primaryDetector);
                    return ps;
                }
                if (axisCorr) {
                    for (auto& v : raw.opdAxis) v *= 1e6;
                    return SpectralToolbox::processSpectrumFromCorrectedAxis(
                        raw.primaryDetector, raw.opdAxis,
                        K, xUnit,
                        static_cast<ApodizationWindow>(apodSelector),
                        apodParams);
                }
                return SpectralToolbox::processSpectrum(
                    raw.primaryDetector, raw.referenceDetector,
                    refLaser, K, xUnit,
                    static_cast<ApodizationWindow>(apodSelector),
                    apodParams, xMethod, promThresh);
            });
            calcState.pendingAvgFutures.push_back(std::move(fut));
            calcState.pendingAvgFileIds.push_back(filePath);
            calcState.totalAvgSubmitted++;
        }
        calcState.progressTotal = calcState.totalAvgSubmitted;

        if (calcState.totalAvgSubmitted == 0) {
            allanAvailable = false;
            calcInProgress = false;
            return true;
        }
    }

    // Phase 2: Poll futures — BUFFER by fileId, do not accumulate yet
    for (size_t fi = 0; fi < calcState.pendingAvgFutures.size(); ++fi) {
        auto& fut = calcState.pendingAvgFutures[fi];
        if (!fut.valid()) continue;
        if (fut.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            try {
                auto ps = fut.get();
                if (!ps.spectrumX.empty() && !ps.spectrumY.empty())
                    calcState.avgFileResults[calcState.pendingAvgFileIds[fi]] = std::move(ps);
            } catch (const std::exception& e) {
                fprintf(stderr, "WARNING: Skipping failed file in Allan average: %s\n", e.what());
                calcState.totalAvgSubmitted--;
            }
            calcState.completedAvgCount++;
        }
    }
    calcState.progressCurrent = calcState.completedAvgCount.load();
    progressCurrent = calcState.progressCurrent;
    progressTotal = calcState.progressTotal;

    if (calcState.completedAvgCount.load() >= calcState.totalAvgSubmitted) {
        // All futures done — select the deterministic common grid and
        // accumulate in natural sort order.
        calcState.avgX = chooseCommonGrid(appState->active->sortedFiles, calcState.avgFileResults);
        calcState.avgNumBins = calcState.avgX.size();
        if (calcState.avgNumBins > 0) {
            calcState.avgSumY.assign(calcState.avgNumBins, 0.0);
            calcState.fileSpectraY.clear();
            calcState.fileSpectraY.reserve(calcState.avgFileResults.size());
            for (const auto& fid : appState->active->sortedFiles) {
                auto it = calcState.avgFileResults.find(fid);
                if (it == calcState.avgFileResults.end()) continue;
                const auto& ps = it->second;
                std::vector<double> interpolated;
                if (ps.spectrumX.size() == calcState.avgNumBins &&
                    std::equal(calcState.avgX.begin(), calcState.avgX.end(), ps.spectrumX.begin()))
                    interpolated = ps.spectrumY;
                else
                    interpolated = resampleToGrid(ps.spectrumX, ps.spectrumY, calcState.avgX);
                if (interpolated.size() == calcState.avgNumBins) {
                    for (size_t j = 0; j < calcState.avgNumBins; j++)
                        calcState.avgSumY[j] += interpolated[j];
                    calcState.avgValidFiles++;
                    calcState.fileSpectraY.push_back(std::move(interpolated));
                }
            }
        }
        calcState.avgFileResults.clear();
        calcState.pendingAvgFileIds.clear();
        if (calcState.avgValidFiles == 0) {
            allanAvailable = false;
            calcInProgress = false;
            return true;
        }

        for (double& v : calcState.avgSumY) v /= calcState.avgValidFiles;

        calcState.fileSpectraY.insert(calcState.fileSpectraY.begin(), calcState.avgSumY);
        calcState.avgSumY.clear();

        calcState.phase = 1;
        calcState.progressCurrent = 0;
        calcState.progressTotal = static_cast<int>(calcState.fileSpectraY.size());
        return false;
    }

    return false;
}

bool AllanVariance::tickPhase1_Transmittance() {
    const auto& avgY = calcState.fileSpectraY[0];
    const auto& avgX = calcState.avgX;

    calcState.transmittanceCurves.clear();
    calcState.transmittanceCurves.reserve(calcState.fileSpectraY.size() - 1);

    if (calcBaseSelector == 0) {
        // "100% T" mode: compute transmittance T% = (sample / average) * 100
        // relative noise floor — mask bins where the reference is below 0.1%
        // of its peak (band edges with weak reference amplify noise by 1/ref).
        double maxRef = 0.0;
        for (double r : avgY) maxRef = std::max(maxRef, r);
        const double refFloor = maxRef * 1e-3;
        for (size_t fi = 1; fi < calcState.fileSpectraY.size(); ++fi) {
            const auto& fileY = calcState.fileSpectraY[fi];
            std::vector<double> tCurve;
            tCurve.reserve(avgX.size());

            for (size_t i = 0; i < avgX.size(); i++) {
                double ref = avgY[i];
                double sample = fileY[i];
                tCurve.push_back((ref > refFloor) ? (sample / ref) * 100.0 : 0.0);
            }
            calcState.transmittanceCurves.push_back(std::move(tCurve));
            calcState.fileSpectraY[fi].clear();           // free per-file spectrum ASAP
            calcState.fileSpectraY[fi].shrink_to_fit();
        }
    } else {
        // "Spectrum" mode: use raw spectral intensities directly (skip index 0 = average)
        for (size_t fi = 1; fi < calcState.fileSpectraY.size(); ++fi) {
            calcState.transmittanceCurves.push_back(std::move(calcState.fileSpectraY[fi]));
        }
    }

    calcState.fileSpectraY.clear();

    calcState.phase = 2;
    progressCurrent = 0;
    progressTotal = 1;
    return false;
}

bool AllanVariance::tickPhase2_AllanVariance() {
    const int M_raw = static_cast<int>(calcState.transmittanceCurves.size());
    const int N_bins = static_cast<int>(calcState.avgX.size());
    if (M_raw < 2 || N_bins == 0) {
        allanAvailable = false;
        calcInProgress = false;
        return true;
    }

    // Phase 2a: Build wavelength grid (first call only)
    if (!calcState.batchAllanActive) {
        // Guard against a 0/negative decimation from any restore/config path:
        // the loop below (i += wavelengthDecimation) would never advance.
        if (wavelengthDecimation < 1) wavelengthDecimation = 1;
        std::vector<size_t> validBinIndices;
        cachedSurfaceWavelengths.clear();

        for (int i = 0; i < N_bins; i += wavelengthDecimation) {
            double um = calcState.avgX[i];
            if (xUnitSelector == 0) um = SpectralToolbox::convertCmToUm(um);
            else if (xUnitSelector == 2) um = SpectralToolbox::convertTHzToUm(um);

            if (um >= xRangeMin && um <= xRangeMax) {
                cachedSurfaceWavelengths.push_back(um);
                validBinIndices.push_back(i);
            }
        }

        int M = static_cast<int>(cachedSurfaceWavelengths.size());
        if (M == 0) {
            allanAvailable = false;
            calcInProgress = false;
            return true;
        }

        // Tau grid is deterministic: computeAllanVariance emits outTau[k-1] = k
        // for k = 1..n/2 (n = M_raw, guaranteed >= 2 here). Building it without
        // the O(n^3) compute keeps the reference grid off the main thread.
        int N_taus = M_raw / 2;
        cachedSurfaceTaus.resize(N_taus);
        for (int k = 1; k <= N_taus; ++k) cachedSurfaceTaus[k - 1] = static_cast<double>(k);
        numSurfaceTaus = N_taus;

        // Batch submit: one task per wavelength bin (all on the pool — the
        // O(n^3) computeAllanVariance must never run on the main thread).
        calcState.batchAllanActive = true;
        calcState.completedAllanCount = 0;
        calcState.totalAllanSubmitted = 0;
        calcState.pendingAllanFutures.clear();
        cachedSurfaceAllanVar.assign(M * N_taus, 0.0);

        for (int wi = 0; wi < M; ++wi) {
            int binIdx = validBinIndices[wi];
            std::vector<double> signal(M_raw);
            for (int f = 0; f < M_raw; ++f) {
                signal[f] = calcState.transmittanceCurves[f][binIdx];
            }

            auto fut = appState->computationPool->enqueue([signal = std::move(signal), N_taus]() {
                std::vector<double> tau, avar;
                AllanVariance::computeAllanVariance(signal, tau, avar);
                // Pad to N_taus if needed
                if ((int)avar.size() < N_taus) {
                    avar.resize(N_taus, 0.0);
                }
                return avar;
            });
            calcState.pendingAllanFutures.push_back(std::move(fut));
            calcState.totalAllanSubmitted++;
        }

        calcState.progressTotal = calcState.totalAllanSubmitted;
        if (calcState.totalAllanSubmitted == 0) {
            calcState.batchAllanActive = false;
            numSurfaceWavelengths = M;
            fileCount = M_raw;
            allanAvailable = (numSurfaceWavelengths > 0 && numSurfaceTaus > 0);
            if (selectedSliceIndex >= numSurfaceWavelengths)
                selectedSliceIndex = (numSurfaceWavelengths > 0) ? numSurfaceWavelengths - 1 : 0;
            calcInProgress = false;
            return true;
        }
        // Fall through to polling
    }

    // Phase 2b: Poll futures
    int N_taus = numSurfaceTaus;
    for (size_t wi = 0; wi < calcState.pendingAllanFutures.size(); ++wi) {
        auto& fut = calcState.pendingAllanFutures[wi];
        if (!fut.valid()) continue;
        if (fut.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            try {
                auto avar = fut.get();
                for (int ti = 0; ti < N_taus && ti < (int)avar.size(); ++ti) {
                    cachedSurfaceAllanVar[wi * N_taus + ti] = avar[ti];
                }
            } catch (const std::exception& e) {
                fprintf(stderr, "WARNING: Allan variance bin failed: %s\n", e.what());
            }
            calcState.completedAllanCount++;
        }
    }
    calcState.progressCurrent = calcState.completedAllanCount.load();
    progressCurrent = calcState.progressCurrent;

    if (calcState.completedAllanCount.load() >= calcState.totalAllanSubmitted) {
        calcState.batchAllanActive = false;
        numSurfaceWavelengths = static_cast<int>(cachedSurfaceWavelengths.size());
        fileCount = M_raw;
        allanAvailable = (numSurfaceWavelengths > 0 && numSurfaceTaus > 0);

        if (appState && appState->hasWorkspace() && allanAvailable) {
            auto inputs = checkedInputPaths(*appState);
            wsUpsertAllan(appState->active->workspace, inputs,
                          cachedSurfaceTaus, cachedSurfaceWavelengths, cachedSurfaceAllanVar,
                          makeAllanConfig(*appState, inputs));
        }

        if (selectedSliceIndex >= numSurfaceWavelengths)
            selectedSliceIndex = (numSurfaceWavelengths > 0) ? numSurfaceWavelengths - 1 : 0;

        calcInProgress = false;
        return true;
    }

    return false;
}

void renderAllanPanel() {
        ImGui::Begin("Allan");
        if (appState.active->dataLoaded) {
            if (!appState.active->allanVariance.calcInProgress) {
                int selCount = 0;
                for (size_t i = 0; i < appState.active->filesSelectedForAveraging.size(); i++)
                    if (appState.active->filesSelectedForAveraging[i]) selCount++;
                ImGui::Text("Selected: %d files", selCount);

                ImGui::Text("Decimation");
                ImGui::SameLine();
                ImGui::SetNextItemWidth(80.0f);
                if (ImGui::InputInt("##AllanDecimation", &appState.active->allanVariance.wavelengthDecimation, 1, 1)) {
                    if (appState.active->allanVariance.wavelengthDecimation < 1)
                        appState.active->allanVariance.wavelengthDecimation = 1;
                    appState.needsRedraw = true;
                }

                const ImVec4 btnColors[2] = {
                    ImVec4(0.22f, 0.22f, 0.22f, 0.7f),
                    ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive)
                };

                ImGui::Text("Calc base");
                ImGui::SameLine();
                const bool allanCalcBase100T = (appState.active->allanVariance.calcBaseSelector == 0);
                const bool allanCalcBaseSpectrum = (appState.active->allanVariance.calcBaseSelector == 1);
                ImGui::PushStyleColor(ImGuiCol_Button,        btnColors[allanCalcBase100T ? 1 : 0]);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered,  allanCalcBase100T ? btnColors[1] : ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive,   btnColors[1]);
                if (ImGui::Button("100% T##AllanCalcBase100T")) { appState.active->allanVariance.calcBaseSelector = 0; appState.needsRedraw = true; }
                ImGui::PopStyleColor(3);
                ImGui::SameLine();
                ImGui::PushStyleColor(ImGuiCol_Button,        btnColors[allanCalcBaseSpectrum ? 1 : 0]);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered,  allanCalcBaseSpectrum ? btnColors[1] : ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive,   btnColors[1]);
                if (ImGui::Button("Spectrum##AllanCalcBaseSpectrum")) { appState.active->allanVariance.calcBaseSelector = 1; appState.needsRedraw = true; }
                ImGui::PopStyleColor(3);

                const bool allanBusy = artifactRecomputeBusy(appState, PanelKind::Allan);
                if (allanBusy) ImGui::BeginDisabled();
                if (ImGui::Button("Calculate Allan")) {
                    // Same chain entry point as the in-plot Recompute button
                    // (chain = [Allan]: no panel-to-panel upstreams — the
                    // calc base's T% comes from its own internal average).
                    requestRecomputeChain(appState, PanelKind::Allan);
                }
                if (allanBusy) ImGui::EndDisabled();

            ImGui::Separator();

                // Navigation block (X unit, Cursor, X range) - moved to bottom
                {
                    const ImVec4 navBtnColors[2] = {
                        ImVec4(0.22f, 0.22f, 0.22f, 0.7f),
                        ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive)
                    };

                    // X unit
                    ImGui::Text("X unit");
                    ImGui::SameLine();
                    const bool allanCmSel  = (appState.active->allanVariance.xUnitSelector == 0);
                    const bool allanUmSel  = (appState.active->allanVariance.xUnitSelector == 1);
                    const bool allanThzSel = (appState.active->allanVariance.xUnitSelector == 2);

                    ImGui::PushStyleColor(ImGuiCol_Button,        navBtnColors[allanCmSel ? 1 : 0]);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,  allanCmSel ? navBtnColors[1] : ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered));
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive,   navBtnColors[1]);
                    if (ImGui::Button("cm-1##AllanXUnitCm")) { appState.active->allanVariance.xUnitSelector = 0; appState.needsRedraw = true; }
                    ImGui::PopStyleColor(3);
                    ImGui::SameLine(0.0f, 0.0f);

                    ImGui::PushStyleColor(ImGuiCol_Button,        navBtnColors[allanUmSel ? 1 : 0]);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,  allanUmSel ? navBtnColors[1] : ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered));
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive,   navBtnColors[1]);
                    if (ImGui::Button("\xC2\xB5""m##AllanXUnitUm")) { appState.active->allanVariance.xUnitSelector = 1; appState.needsRedraw = true; }
                    ImGui::PopStyleColor(3);
                    ImGui::SameLine(0.0f, 0.0f);

                    ImGui::PushStyleColor(ImGuiCol_Button,        navBtnColors[allanThzSel ? 1 : 0]);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,  allanThzSel ? navBtnColors[1] : ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered));
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive,   navBtnColors[1]);
                    if (ImGui::Button("THz##AllanXUnitTHz")) { appState.active->allanVariance.xUnitSelector = 2; appState.needsRedraw = true; }
                    ImGui::PopStyleColor(3);

                    // Cursor On/Off (SYNCHRONIZED with Spectrum)
                    if (renderCursorTogglePair(appState.active->spectrum.showTrackingCursor,
                                           "On##AllanCursorOn", "Off##AllanCursorOff"))
                        appState.needsRedraw = true;

                    // X range min/max (stored in um, displayed in selected unit)
                    double displayMin = appState.active->allanVariance.xRangeMin;
                    double displayMax = appState.active->allanVariance.xRangeMax;
                    if (appState.active->allanVariance.xUnitSelector == 0) {
                        displayMin = SpectralToolbox::convertUmToCm(appState.active->allanVariance.xRangeMin);
                        displayMax = SpectralToolbox::convertUmToCm(appState.active->allanVariance.xRangeMax);
                    } else if (appState.active->allanVariance.xUnitSelector == 2) {
                        displayMin = SpectralToolbox::convertUmToTHz(appState.active->allanVariance.xRangeMin);
                        displayMax = SpectralToolbox::convertUmToTHz(appState.active->allanVariance.xRangeMax);
                    }
                    const char* unitStr = (appState.active->allanVariance.xUnitSelector == 0) ? "cm-1"
                                        : (appState.active->allanVariance.xUnitSelector == 1) ? "\xC2\xB5""m"
                                                                                       : "THz";
                    ImGui::Text("X range (%s)", unitStr);
                    ImGui::SameLine();
                    ImGui::Text("min:");
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(90.0f);
                    if (ImGui::InputDouble("##AllanXRangeMin", &displayMin, 0.0, 0.0, "%.6g")) {
                        if (appState.active->allanVariance.xUnitSelector == 0)
                            appState.active->allanVariance.xRangeMin = SpectralToolbox::convertCmToUm(displayMin);
                        else if (appState.active->allanVariance.xUnitSelector == 2)
                            appState.active->allanVariance.xRangeMin = SpectralToolbox::convertTHzToUm(displayMin);
                        else
                            appState.active->allanVariance.xRangeMin = displayMin;
                        appState.needsRedraw = true;
                    }
                    ImGui::SameLine();
                    ImGui::Text("max:");
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(90.0f);
                    if (ImGui::InputDouble("##AllanXRangeMax", &displayMax, 0.0, 0.0, "%.6g")) {
                        if (appState.active->allanVariance.xUnitSelector == 0)
                            appState.active->allanVariance.xRangeMax = SpectralToolbox::convertCmToUm(displayMax);
                        else if (appState.active->allanVariance.xUnitSelector == 2)
                            appState.active->allanVariance.xRangeMax = SpectralToolbox::convertTHzToUm(displayMax);
                        else
                            appState.active->allanVariance.xRangeMax = displayMax;
                        appState.needsRedraw = true;
                    }
                    if (appState.active->allanVariance.xRangeMin >= appState.active->allanVariance.xRangeMax) {
                        ImGui::SameLine();
                        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "(min<max!)");
                    }
                }
            } else {
                ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImVec4(0.2f, 0.6f, 0.5f, 1.0f));
                char pctBuf[48];
                float pct = appState.active->allanVariance.progressTotal > 0
                    ? (float)appState.active->allanVariance.progressCurrent /
                      (float)appState.active->allanVariance.progressTotal
                    : 0.0f;
                std::snprintf(pctBuf, sizeof(pctBuf), "Calculating Allan (%.0f%%)", pct * 100.0f);
                ImGui::ProgressBar(pct,
                    ImVec2(ImGui::GetContentRegionAvail().x, 0), pctBuf);
                ImGui::PopStyleColor();
            }

        } else {
            ImGui::Text("No data loaded.");
        }
        ImGui::End();

}

// ── Park/resume mirror support (M2.1) ───────────────────────────────────────
// calcState (private) holds the futures + atomic counters of the multi-phase
// computation; the snapshot/restore here covers it wholesale.




