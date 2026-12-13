#pragma once

#include <vector>
#include <cstddef>
#include <array>

enum class ApodizationWindow { Rectangular = 0, Gauss = 1, Triangular = 2, NortonBeer = 3, DolphChebyshev = 4, Hamming = 5, BlackmanHarris = 6, Hann = 7, HappGenzel = 8, Kaiser = 9 };
constexpr int APODIZATION_WINDOW_COUNT = 10;

// Window placement modes (ApodizationParams::apodMode).
constexpr int APOD_MODE_AUTO   = 0;  // halves stitched at the detected peak (historical)
constexpr int APOD_MODE_MANUAL = 1;  // centred on the literal X-axis centre + shift

struct ApodizationParams {
    float gaussSigma = 1.0f;
    float rectWidth  = 1.0f;
    float nortonBeerFwhm = 1.5f; // FWHM parameter for Norton-Beer window (1.0-2.0)
    float dolphChebyshevAt = 60.0f; // Dolph-Chebyshev attenuation in dB (50-160)
    float hammingAlpha = 0.54f; // Generalized Hamming mixing coefficient (0.36-1.0)
    float kaiserBeta = 6.0f; // Kaiser beta (0.5-12.0), higher = lower sidelobes
    bool  rectAsymMode = true; // Rectangular window: true=asymmetric (per-side), false=symmetric (use longer side)

    /// Window placement mode: APOD_MODE_AUTO (0, default) stitches the two
    /// window halves at the DETECTED PEAK of the interferogram — the
    /// historical, bit-exact behaviour. APOD_MODE_MANUAL (1) centres the
    /// window on the literal centre of the X-axis (index (n-1)/2 of the
    /// uniform grid) plus apodShiftUm.
    int   apodMode = APOD_MODE_AUTO;

    /// Manual-mode centre shift in micrometres of OPD: negative = left,
    /// positive = right, 0 = dead centre. Converted to samples with the
    /// uniform-grid spacing (see Apodization::windowCenterIndex). Ignored in
    /// Auto mode.
    float apodShiftUm = 0.0f;
};

// Precalculated Norton-Beer coefficients for FWHM values 1.0 to 2.0 (step 0.1)
// These coefficients are from "K. F. F. Ntokas, J. Ungermann, and M. Kaufmann, “Norton-Beer apodization and its Fourier transform,” Journal of the Optical Society of America A, vol. 40, p. 2026, Nov. 2023"
constexpr std::array<std::array<double, 9>, 11> NORTON_BEER_COEFFS = {{
    {{1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0}},              // 1.0
    {{0.701551, -0.639244, 0.937693, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0}}, // 1.1
    {{0.396430, -0.150902, 0.754472, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0}}, // 1.2
    {{0.237413, -0.065285, 0.827872, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0}}, // 1.3
    {{0.153945, -0.141765, 0.987820, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0}}, // 1.4
    {{0.077112, 0.0, 0.703371, 0.0, 0.219517, 0.0, 0.0, 0.0, 0.0}}, // 1.5
    {{0.039234, 0.0, 0.630268, 0.0, 0.234934, 0.0, 0.095563, 0.0, 0.0}}, // 1.6
    {{0.020078, 0.0, 0.480667, 0.0, 0.386409, 0.0, 0.112845, 0.0, 0.0}}, // 1.7
    {{0.010172, 0.0, 0.344429, 0.0, 0.451817, 0.0, 0.193580, 0.0, 0.0}}, // 1.8
    {{0.004773, 0.0, 0.232473, 0.0, 0.464562, 0.0, 0.298191, 0.0, 0.0}}, // 1.9
    {{0.002267, 0.0, 0.140412, 0.0, 0.487172, 0.0, 0.256200, 0.0, 0.113948}}  // 2.0
}};

struct Apodization {
    static std::vector<const char*> getWindowNames();

    /**
     * @brief Build one apodization window over @p n samples.
     *
     * Two-half windows (Norton-Beer, Dolph-Chebyshev, Hamming,
     * Blackman-Harris, Hann, Kaiser) are stitched at the sample nearest to
     * @p centerIdx; the continuous ones (Rectangular, Gauss, Triangular,
     * Happ-Genzel) use the exact fractional position.
     *
     * @param w         Window function.
     * @param n         Number of samples (window length).
     * @param centerIdx Window centre as a (fractional) sample index; clamped
     *                  to [0, n-1].
     * @param p         Window parameters.
     * @return Window coefficients (empty vector for n == 0).
     */
    static std::vector<double> createWindow(ApodizationWindow w,
                                            std::size_t n,
                                            double centerIdx,
                                            const ApodizationParams& p);

    /**
     * @brief Sample index the window is centred on.
     *
     * Auto mode returns @p peakIdx unchanged (bit-exact historical
     * placement). Manual mode returns
     * `clamp((n-1)/2 + apodShiftUm/deltaUm, 0, n-1)` — the literal centre of
     * the X axis shifted by an absolute OPD offset. When @p deltaUm is not
     * positive (OPD per sample unknown) the unshifted centre is returned.
     *
     * @param n        Number of samples in the signal.
     * @param peakIdx  Detected peak index (Auto-mode centre).
     * @param deltaUm  Uniform-grid spacing of the OPD axis in um.
     * @param p        Apodization parameters (apodMode / apodShiftUm).
     */
    static double windowCenterIndex(std::size_t n, std::size_t peakIdx,
                                    double deltaUm, const ApodizationParams& p);

    /**
     * @brief Multiply @p signal in place with the window.
     *
     * Peak-centred Auto semantics (compatibility overload); see the four
     * argument overload for Manual mode.
     */
    static void applyWindow(ApodizationWindow w,
                            std::vector<double>& signal,
                            const ApodizationParams& p);

    /**
     * @brief Multiply @p signal in place with the window placed by mode.
     *
     * The centre comes from windowCenterIndex(signal.size(), peakIdx,
     * @p deltaUm, @p p), so Auto mode stays peak-centred (bit-exact) and
     * Manual mode uses the X-axis centre plus apodShiftUm.
     *
     * @param w        Window function.
     * @param signal   Signal to apodize (modified in place).
     * @param p        Apodization parameters (mode, shift, window shape).
     * @param deltaUm  Uniform-grid spacing of the OPD axis in um.
     */
    static void applyWindow(ApodizationWindow w,
                            std::vector<double>& signal,
                            const ApodizationParams& p,
                            double deltaUm);
};
