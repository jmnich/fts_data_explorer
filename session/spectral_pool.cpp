#include "spectral_pool.h"

#include <cmath>
#include <cstring>

#include "app_state.h"
#include "workspace_reader.h"

// M3.1 — spectral pool. The compute path
// mirrors t100.cpp:312-363 exactly; the precomputed path re-converts the
// display-unit panel cache back to cm-1 (unit caveat).
// D3 deviation: definitions live here (not header-only) because the bodies
// need a complete AppState.

bool ParamFingerprint::operator==(const ParamFingerprint& o) const {
    return K == o.K && refLaser == o.refLaser && apodSelector == o.apodSelector &&
           apodParams.gaussSigma == o.apodParams.gaussSigma &&
           apodParams.rectWidth == o.apodParams.rectWidth &&
           apodParams.nortonBeerFwhm == o.apodParams.nortonBeerFwhm &&
           apodParams.dolphChebyshevAt == o.apodParams.dolphChebyshevAt &&
           apodParams.hammingAlpha == o.apodParams.hammingAlpha &&
           apodParams.kaiserBeta == o.apodParams.kaiserBeta &&
           apodParams.rectAsymMode == o.apodParams.rectAsymMode &&
           apodParams.apodMode == o.apodParams.apodMode &&
           apodParams.apodShiftUm == o.apodParams.apodShiftUm &&
           xMethod == o.xMethod && prominence == o.prominence &&
           axisIsCorrected == o.axisIsCorrected && hasPrecomputed == o.hasPrecomputed &&
           // Trimming changes the computed data: same window settings must
           // match exactly (no tolerance). Identity trims compare equal.
           trim.enabled == o.trim.enabled && trim.center == o.trim.center &&
           trim.windowPercent == o.trim.windowPercent &&
           trim.asymPercent == o.trim.asymPercent;
}

size_t ParamFingerprint::hash() const {
    // deterministic FNV-1a over raw IEEE-754 bits (std::hash<float/double>
    // is not guaranteed stable across runs — potential per-process seed).
    auto combine = [](size_t h, uint64_t bits) {
        for (int b = 0; b < 8; ++b) {
            h ^= (bits >> (b * 8)) & 0xFF;
            h *= 1099511628211ULL;
        }
        return h;
    };
    auto toBits = [](auto v) -> uint64_t {
        uint64_t bits = 0;
        std::memcpy(&bits, &v, sizeof(v));   // sizeof(v), not sizeof(bits)
        return bits;
    };
    size_t h = 1469598103934665603ULL;
    h = combine(h, toBits(K));
    h = combine(h, toBits(refLaser));
    h = combine(h, toBits(apodSelector));
    h = combine(h, toBits(apodParams.gaussSigma));
    h = combine(h, toBits(apodParams.rectWidth));
    h = combine(h, toBits(apodParams.nortonBeerFwhm));
    h = combine(h, toBits(apodParams.dolphChebyshevAt));
    h = combine(h, toBits(apodParams.hammingAlpha));
    h = combine(h, toBits(apodParams.kaiserBeta));
    h = combine(h, toBits(apodParams.rectAsymMode));
    h = combine(h, toBits(apodParams.apodMode));
    h = combine(h, toBits(apodParams.apodShiftUm));
    h = combine(h, toBits(xMethod));
    h = combine(h, toBits(prominence));
    h = combine(h, toBits(axisIsCorrected));
    h = combine(h, toBits(hasPrecomputed));
    h = combine(h, toBits(trim.enabled));
    h = combine(h, toBits(trim.center));
    h = combine(h, toBits(trim.windowPercent));
    h = combine(h, toBits(trim.asymPercent));
    return h;
}

namespace {

using ST = SpectralToolbox::SpectrumXUnit;

// Sessions are canonical (M4.5): a ref's session is ALWAYS read from
// sessions[idx] — there are no flat fields to prefer for the active tab.
struct RefSession {
    const Workspace* ws = nullptr;
    const Spectrum* sp = nullptr;
    const DatasetInfo* info = nullptr;
    int xMethod = 0;
    float prominence = 0.02f;
    InterferogramTrim trim;        // session's interferogram trimming window
};

// Returns false when the workspace is not open (degraded reference).
bool resolveRefSession(const AppState& s, const std::string& workspaceKey, RefSession& out) {
    for (const auto& sess : s.sessions) {
        if (sess->key != workspaceKey) continue;
        out.ws = &sess->workspace;
        out.sp = &sess->spectrum;
        out.info = &sess->datasetInfo;
        out.xMethod = sess->xCorrectionMethod;
        out.prominence = sess->peakProminenceThreshold;
        out.trim = sess->ifgTrim;
        return true;
    }
    return false;
}

ParamFingerprint fingerprintOf(const RefSession& r) {
    ParamFingerprint fp;
    fp.K = r.sp->Kpadding;
    fp.refLaser = r.sp->refLaserTextbox;
    fp.apodSelector = r.sp->apodizationSelector;
    fp.apodParams = r.sp->apodizationParams;
    fp.xMethod = r.xMethod;
    fp.prominence = r.prominence;
    fp.axisIsCorrected = r.info->axisIsCorrected;
    fp.hasPrecomputed = r.info->hasPrecomputedSpectra;
    fp.trim = r.trim;
    return fp;
}

// The Spectrum panel's param fingerprint — the same 14-slot tuple as
// Spectrum::currentSpectrumParams(), but sourced from the REFERENCED session.
// (That method reads appState->active for slots 5/6/10-13 — the wrong session
// for a parked-session read, and no session at all when no tab is active.
// seedPanelsFromWorkspace stamps sessions with this same session-local form.)
std::array<double, Spectrum::kParamFingerprintSize> sessionParams(const RefSession& r) {
    const ApodizationParams& ap = r.sp->apodizationParams;
    const ApodizationWindow w = static_cast<ApodizationWindow>(r.sp->apodizationSelector);
    double activeParam = 0.0;
    if (w == ApodizationWindow::Gauss) activeParam = ap.gaussSigma;
    else if (w == ApodizationWindow::Rectangular) activeParam = ap.rectWidth;
    else if (w == ApodizationWindow::NortonBeer) activeParam = ap.nortonBeerFwhm;
    else if (w == ApodizationWindow::DolphChebyshev) activeParam = ap.dolphChebyshevAt;
    else if (w == ApodizationWindow::Hamming) activeParam = ap.hammingAlpha;
    else if (w == ApodizationWindow::Kaiser) activeParam = ap.kaiserBeta;
    return { static_cast<double>(r.sp->Kpadding),
             static_cast<double>(r.sp->refLaserTextbox),
             static_cast<double>(r.sp->apodizationSelector),
             activeParam,
             ap.rectAsymMode ? 1.0 : 0.0,
             static_cast<double>(r.xMethod),
             static_cast<double>(r.prominence),
             0.0,
             static_cast<double>(ap.apodMode),
             static_cast<double>(ap.apodShiftUm),
             // Slots 10-13: the trim the panel spectrum was computed with.
             r.trim.enabled ? 1.0 : 0.0,
             static_cast<double>(r.trim.center),
             static_cast<double>(r.trim.windowPercent),
             static_cast<double>(r.trim.asymPercent) };
}

// True only when the panel cache of `memberId` carries the session's CURRENT
// params. A missing stamp (cache written without one) counts as stale: the
// pool then recomputes from the member instead of trusting it.
bool panelCacheFresh(const RefSession& r, const std::string& memberId) {
    const auto it = r.sp->lastSpectrumParams.find(memberId);
    return it != r.sp->lastSpectrumParams.end() && it->second == sessionParams(r);
}

// cm-1 canonical → requested unit (identity when already cm-1).
SpectralToolbox::ProcessedSpectrum convertToUnit(const SpectralToolbox::ProcessedSpectrum& in,
                                                 int xUnit) {
    if (xUnit == static_cast<int>(ST::CmInv)) return in;
    SpectralToolbox::ProcessedSpectrum out;
    out.spectrumY = in.spectrumY;
    out.spectrumX.reserve(in.spectrumX.size());
    const auto dst = static_cast<ST>(xUnit);
    for (double f : in.spectrumX)
        out.spectrumX.push_back(SpectralToolbox::convertXValue(f, ST::CmInv, dst));
    return out;
}

}  // namespace

SpectralToolbox::ProcessedSpectrum poolComputeRaw(const PoolInputs& in) {
    if (in.fromPanelCache) return in.cached;   // cm-1 already (poolPrepare)
    SpectralToolbox::ProcessedSpectrum ps;
    if (in.hasPrecomputed) {
        ps.spectrumX = in.raw.referenceDetector;   // already cm-1
        ps.spectrumY = in.raw.primaryDetector;
    } else if (in.axisIsCorrected) {
        auto opd = in.raw.opdAxis;
        for (double& v : opd) v *= 1e6;
        ps = SpectralToolbox::processSpectrumFromCorrectedAxis(
            in.raw.primaryDetector, opd, in.K, ST::CmInv,
            static_cast<ApodizationWindow>(in.apodSelector), in.apodParams);
    } else {
        ps = SpectralToolbox::processSpectrum(
            in.raw.primaryDetector, in.raw.referenceDetector,
            in.refLaser, in.K, ST::CmInv,
            static_cast<ApodizationWindow>(in.apodSelector), in.apodParams,
            static_cast<SpectralToolbox::XCorrectionMethod>(in.xMethod), in.prominence);
    }
    return ps;
}

bool poolPrepare(AppState& s, const SpectralRef& ref, PoolInputs& out) {
    RefSession r;
    if (!resolveRefSession(s, ref.workspaceKey, r)) return false;
    out.K = r.sp->Kpadding;
    out.refLaser = r.sp->refLaserTextbox;
    out.apodSelector = r.sp->apodizationSelector;
    out.apodParams = r.sp->apodizationParams;
    out.xMethod = r.xMethod;
    out.prominence = r.prominence;
    out.axisIsCorrected = r.info->axisIsCorrected;
    out.hasPrecomputed = r.info->hasPrecomputedSpectra;
    out.fp = fingerprintOf(r);

    // Panel cache preferred when present AND still current (fresher than the
    // saved member — unsaved panel computations). X re-converted to cm-1 here;
    // the worker never sees a display-unit axis (unit caveat).
    // Presence alone is not enough: a trim edit REPLACES the panel cache's
    // stamp (Spectrum::kParamFingerprintSize slots 10-13 carry the trim) but
    // leaves the entries in place, so a stale-honoring check would serve
    // PRE-TRIM spectra. Missing or mismatched params fall through to the calc
    // read below (workspaceReadForCalc — already sliced by r.trim). An identity
    // trim leaves the stamp equal, so the cache is still preferred.
    auto freqIt = r.sp->cachedFrequencies.find(ref.memberId);
    auto specIt = r.sp->cachedSpectra.find(ref.memberId);
    if (panelCacheFresh(r, ref.memberId) &&
        freqIt != r.sp->cachedFrequencies.end() &&
        specIt != r.sp->cachedSpectra.end() &&
        !freqIt->second.empty() && !specIt->second.empty()) {
        out.fromPanelCache = true;
        out.cached.spectrumY = specIt->second;
        out.cached.spectrumX.reserve(freqIt->second.size());
        const auto srcU = static_cast<ST>(r.sp->plot.xUnitSelector);
        for (double f : freqIt->second)
            out.cached.spectrumX.push_back(SpectralToolbox::convertXValue(f, srcU, ST::CmInv));
        return true;
    }

    out.raw = workspaceReadForCalc(*r.ws, ref.memberId, r.trim);
    return true;
}

void poolStore(AppState& s, const SpectralRef& ref,
               const SpectralToolbox::ProcessedSpectrum& cm1Spec,
               const ParamFingerprint& fp) {
    s.poolCache[std::make_pair(ref.workspaceKey, ref.memberId)] = PoolEntry{cm1Spec, fp};
}

bool poolTryCache(AppState& s, const SpectralRef& ref,
                  SpectralToolbox::ProcessedSpectrum& cm1Out) {
    auto it = s.poolCache.find(std::make_pair(ref.workspaceKey, ref.memberId));
    if (it == s.poolCache.end()) return false;

    // Fingerprint re-verified against the session's CURRENT params — a
    // mismatch means the cached spectrum was computed with older params.
    RefSession r;
    if (!resolveRefSession(s, ref.workspaceKey, r)) return false;
    if (!(it->second.fp == fingerprintOf(r))) return false;

    cm1Out = it->second.spec;
    return !cm1Out.spectrumX.empty() && !cm1Out.spectrumY.empty();
}

uint64_t memberDataHash(const double* x, size_t nx, const double* y, size_t ny) {
    // FNV-1a over the IEEE-754 bit patterns — deterministic across app
    // versions (std::hash<double> is not guaranteed stable).
    // canonicalize NaN (quiet-NaN payload) and -0.0 → +0.0 so multiple
    // NaN payloads and signed zeros hash identically.
    uint64_t h = 1469598103934665603ULL;
    auto canonicalBits = [](double v) -> uint64_t {
        uint64_t bits = 0;
        static_assert(sizeof(bits) == sizeof(double), "double must be 64-bit");
        std::memcpy(&bits, &v, sizeof(bits));
        if (std::isnan(v)) return 0x7ff8000000000000ULL;   // canonical quiet NaN
        if (bits == 0x8000000000000000ULL) return 0;        // -0.0 → +0.0
        return bits;
    };
    auto mix = [&](const double* p, size_t n) {
        for (size_t i = 0; i < n; ++i) {
            uint64_t bits = canonicalBits(p[i]);
            for (int b = 0; b < 8; ++b) {
                h ^= (bits >> (b * 8)) & 0xFF;
                h *= 1099511628211ULL;
            }
        }
    };
    mix(x, nx);
    mix(y, ny);
    return h;
}

nlohmann::json effectiveConfigParams(const nlohmann::json& cfg) {
    nlohmann::json out;
    if (!cfg.is_object()) return out;
    auto pickNum = [&](const char* key) {
        auto it = cfg.find(key);
        if (it != cfg.end() && it->is_number()) out[key] = *it;
    };
    pickNum("zeroPadK");
    pickNum("refLaserUm");
    auto xcm = cfg.find("xCorrectionMethod");
    if (xcm != cfg.end() && xcm->is_string()) {
        out["xCorrectionMethod"] = *xcm;
        if (xcm->get<std::string>() == "peaks") pickNum("prominenceThreshold");
    }
    auto apod = cfg.find("apodization");
    if (apod != cfg.end() && apod->is_object())
        out["apodization"] = effectiveApodizationJson(*apod);
    // Interferogram trimming changes the samples every spectrum sees, so it
    // belongs in the effective-parameter fingerprint: a trim edit must make
    // MemberSnapshot.effectiveParams differ (spectrumParamsJson emits it too).
    auto tr = cfg.find(kTrimJsonKey);
    if (tr != cfg.end() && tr->is_object())
        out[kTrimJsonKey] = *tr;
    return out;
}

nlohmann::json memberSnapshotToJson(const MemberSnapshot& fp) {
    nlohmann::json j;
    j["memberId"] = fp.memberId;
    j["dataHash"] = fp.dataHash;
    j["effectiveParams"] = fp.effectiveParams;
    j["valid"] = fp.valid;
    return j;
}

MemberSnapshot memberSnapshotFromJson(const nlohmann::json& j) {
    MemberSnapshot fp;
    if (!j.is_object()) return fp;
    fp.memberId = j.value("memberId", fp.memberId);
    fp.dataHash = j.value("dataHash", fp.dataHash);
    if (auto it = j.find("effectiveParams"); it != j.end() && it->is_object())
        fp.effectiveParams = *it;
    fp.valid = j.value("valid", false);
    return fp;
}

SpectralToolbox::ProcessedSpectrum poolSpectrum(AppState& s, const SpectralRef& ref, int xUnit) {
    SpectralToolbox::ProcessedSpectrum cm1;
    if (poolTryCache(s, ref, cm1))
        return convertToUnit(cm1, xUnit);

    PoolInputs in;
    if (!poolPrepare(s, ref, in))
        return {};
    SpectralToolbox::ProcessedSpectrum ps;
    try {
        ps = poolComputeRaw(in);
    } catch (const std::exception&) {
        return {};
    }
    if (ps.spectrumX.empty() || ps.spectrumY.empty())
        return {};

    poolStore(s, ref, ps, in.fp);   // cm-1 canonical
    return convertToUnit(ps, xUnit);
}

bool buildPoolMatrix(AppState& s, const std::vector<SpectralRef>& refs, int xUnit,
                     std::vector<double>& gridX, std::vector<std::vector<double>>& matrix) {
    gridX.clear();
    matrix.clear();
    if (refs.empty()) return false;

    for (size_t i = 0; i < refs.size(); ++i) {
        SpectralToolbox::ProcessedSpectrum ps = poolSpectrum(s, refs[i], xUnit);
        if (ps.spectrumX.empty() || ps.spectrumY.empty()) return false;
        if (i == 0) {
            gridX = std::move(ps.spectrumX);
            matrix.push_back(std::move(ps.spectrumY));
        } else {
            matrix.push_back(resampleToGrid(ps.spectrumX, ps.spectrumY, gridX));
        }
    }
    return true;
}

void poolEvictKey(AppState& s, const std::string& workspaceKey) {
    for (auto it = s.poolCache.begin(); it != s.poolCache.end();) {
        if (it->first.first == workspaceKey) it = s.poolCache.erase(it);
        else ++it;
    }
}
