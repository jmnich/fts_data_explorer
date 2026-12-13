// Standalone assert check for the apodization PLACEMENT math
// (workspace/apodization.cpp, Apodization::windowCenterIndex):
//   Auto   -> the centre is the DETECTED PEAK index (bit-exact historical
//             behaviour, independent of the OPD spacing),
//   Manual -> the centre is the literal X-axis midpoint (n-1)/2 plus
//             apodShiftUm of OPD converted with the uniform-grid spacing,
//             clamped to [0, n-1], with NO peak detection.
//
// Unlike test_batch_recipes.cpp this links workspace/apodization.cpp, so the
// Python wrapper supplies the repo's fftw3 library and skips this check when
// no fftw3 library exists. apodization.cpp's only non-fftw dependency is
// spectral_toolbox.cpp's `fftwPlanMutex`, defined below.
#include <pthread.h>

pthread_mutex_t fftwPlanMutex = PTHREAD_MUTEX_INITIALIZER;   // normally spectral_toolbox.cpp

#include "apodization.h"

#include <cassert>
#include <cmath>
#include <cstdio>

int main() {
    const std::size_t n = 101;      // odd → (n-1)/2 == 50 exactly
    const std::size_t peak = 73;    // a peak far from the axis midpoint
    ApodizationParams p;            // default = Auto, shift 0

    // Auto: the centre is the detected peak, whatever the axis midpoint is.
    assert(Apodization::windowCenterIndex(n, peak, 0.5, p) == 73.0);
    assert(Apodization::windowCenterIndex(n, peak, 0.0, p) == 73.0);  // spacing irrelevant
    p.apodShiftUm = 5.0f;                                             // also ignored in Auto
    assert(Apodization::windowCenterIndex(n, peak, 0.5, p) == 73.0);

    // Manual, no shift: the literal X-axis midpoint — the peak is NOT used.
    p.apodMode = APOD_MODE_MANUAL;
    p.apodShiftUm = 0.0f;
    assert(Apodization::windowCenterIndex(n, peak, 0.5, p) == 50.0);
    assert(Apodization::windowCenterIndex(100, peak, 0.5, p) == 49.5);  // even n stays literal

    // shiftUm is an OPD offset in um → samples via the uniform spacing.
    p.apodShiftUm = 5.0f;                                             // 5 um / 0.5 um = +10
    assert(Apodization::windowCenterIndex(n, peak, 0.5, p) == 60.0);
    p.apodShiftUm = -5.0f;
    assert(Apodization::windowCenterIndex(n, peak, 0.5, p) == 40.0);

    // Unknown spacing (deltaUm <= 0): unshifted midpoint, never NaN/inf.
    p.apodShiftUm = 5.0f;
    assert(Apodization::windowCenterIndex(n, peak, 0.0, p) == 50.0);
    assert(Apodization::windowCenterIndex(n, peak, -1.0, p) == 50.0);

    // Clamped to the axis no matter how far the shift pushes.
    p.apodShiftUm = 1.0e6f;
    assert(Apodization::windowCenterIndex(n, peak, 0.5, p) == 100.0);
    p.apodShiftUm = -1.0e6f;
    assert(Apodization::windowCenterIndex(n, peak, 0.5, p) == 0.0);

    // Sub-sample shift: fractional centre (createWindow clamps/rounds it).
    p.apodShiftUm = 0.1f;                                             // 0.2 samples
    const double c = Apodization::windowCenterIndex(n, peak, 0.5, p);
    assert(std::fabs(c - 50.2) < 1e-6);

    // Degenerate sizes must not crash.
    p.apodShiftUm = 0.0f;
    assert(Apodization::windowCenterIndex(0, peak, 0.5, p) == 0.0);
    assert(Apodization::windowCenterIndex(1, 0, 0.5, p) == 0.0);

    std::printf("apod_center: all checks passed\n");
    return 0;
}
