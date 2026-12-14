// Standalone assert check for the batch recipe model (session/batch_engine.h):
// JSON validation, round-trip identity, built-ins, capture-from-workspace, and
// derivative stripping. The pure logic is header-only — nothing to link.
// Apodization placement ("mode" Auto/Manual + "shiftUm") is covered at the
// recipe-JSON level here; the placement math itself (windowCenterIndex) is
// asserted by the companion test_apod_center.cpp.
// Build (from repo root):
//   g++ -std=c++17 -I. -Iworkspace -Ifftw-3.3.10/api \
//       -Ibuild/linux-release/_deps/nlohmann_json-src/include \
//       test_harness/tests/test14_batch_recipes/test_batch_recipes.cpp \
//       -o /tmp/test_batch_recipes && /tmp/test_batch_recipes
#include "session/batch_engine.h"

#include <cassert>
#include <cstdio>

static bool recipesEqual(const Recipe& a, const Recipe& b) {
    if (a.name != b.name || a.comment != b.comment ||
        a.artifacts != b.artifacts ||
        a.zeroPadK != b.zeroPadK || a.apodWindow != b.apodWindow ||
        a.xCorrectionMethod != b.xCorrectionMethod ||
        a.prominenceThreshold != b.prominenceThreshold ||
        a.hasRefLaserOverride != b.hasRefLaserOverride ||
        a.refLaserUm != b.refLaserUm ||
        a.hasSensitivityOverride != b.hasSensitivityOverride ||
        a.detectorSensitivityKVPerW != b.detectorSensitivityKVPerW ||
        a.allanDecimation != b.allanDecimation ||
        a.allanXMinUm != b.allanXMinUm || a.allanXMaxUm != b.allanXMaxUm ||
        a.allanCalcBase != b.allanCalcBase)
        return false;
    if (a.apodParams.gaussSigma != b.apodParams.gaussSigma ||
        a.apodParams.rectWidth != b.apodParams.rectWidth ||
        a.apodParams.rectAsymMode != b.apodParams.rectAsymMode ||
        a.apodParams.nortonBeerFwhm != b.apodParams.nortonBeerFwhm ||
        a.apodParams.dolphChebyshevAt != b.apodParams.dolphChebyshevAt ||
        a.apodParams.hammingAlpha != b.apodParams.hammingAlpha ||
        a.apodParams.kaiserBeta != b.apodParams.kaiserBeta ||
        a.apodParams.apodMode != b.apodParams.apodMode ||
        a.apodParams.apodShiftUm != b.apodParams.apodShiftUm)
        return false;
    if (a.trim.enabled != b.trim.enabled || a.trim.center != b.trim.center ||
        a.trim.windowPercent != b.trim.windowPercent ||
        a.trim.asymPercent != b.trim.asymPercent)
        return false;
    return a.energyRatios == b.energyRatios;
}

// ── 1. recipeFromJson accept/reject table ───────────────────────────────────
static void testRecipeFromJson() {
    std::string err;
    nlohmann::json valid = {
        {"name", "Test recipe"},
        {"artifacts", {"spectra", "average"}},
        {"spectrum", {{"zeroPadK", 4},
                      {"apodization", {{"window", "norton_beer"},
                                       {"nortonBeerFwhm", 1.3}}},
                      {"xCorrectionMethod", "hilbert"},
                      {"prominenceThreshold", 0.03},
                      {"trimming", {{"enabled", true}, {"center", "Max"},
                                     {"windowPercent", 60.0}, {"asymPercent", 30.0}}}}},
        {"overrides", {{"refLaserUm", 1.55}, {"detectorSensitivityKVPerW", 2.5}}},
    };
    Recipe r = recipeFromJson(valid, err);
    assert(err.empty());
    assert(r.name == "Test recipe");
    assert(r.zeroPadK == 4);
    assert(r.apodWindow == static_cast<int>(ApodizationWindow::NortonBeer));
    assert(r.apodParams.nortonBeerFwhm == 1.3f);
    assert(r.xCorrectionMethod == 0 && r.prominenceThreshold == 0.03f);
    assert(r.hasRefLaserOverride && r.refLaserUm == 1.55);
    assert(r.hasSensitivityOverride && r.detectorSensitivityKVPerW == 2.5);
    // spectrum.trimming parsed into the recipe's window
    assert(r.trim.enabled && r.trim.center == kTrimCenterMax);
    assert(r.trim.windowPercent == 60.0f && r.trim.asymPercent == 30.0f);

    // name required
    err.clear(); recipeFromJson(nlohmann::json{{"artifacts", {"spectra"}}}, err);
    assert(!err.empty() && err.find("name") != std::string::npos);
    err.clear(); recipeFromJson(nlohmann::json{{"name", ""}, {"artifacts", {"spectra"}}}, err);
    assert(!err.empty());
    // artifacts required, non-empty, known values
    err.clear(); recipeFromJson(nlohmann::json{{"name", "x"}}, err);
    assert(!err.empty());
    err.clear(); recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {}}}, err);
    assert(!err.empty());
    err.clear(); recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr "}}}, err);
    assert(!err.empty() && err.find("snr ") != std::string::npos);
    // K bounds 0..16
    err.clear(); recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                               {"spectrum", {{"zeroPadK", -1}}}}, err);
    assert(!err.empty() && err.find("zeroPadK") != std::string::npos);
    err.clear(); recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                               {"spectrum", {{"zeroPadK", 17}}}}, err);
    assert(!err.empty());
    // window names (all 10), unknown rejected
    const char* windows[10] = {"rectangular", "gauss", "triangular", "norton_beer",
                               "dolph_chebyshev", "hamming", "blackman_harris",
                               "hann", "happ_genzel", "kaiser"};
    for (const char* w : windows) {
        err.clear();
        Recipe rr = recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                                  {"spectrum", {{"apodization", {{"window", w}}}}}}, err);
        assert(err.empty());
        assert(batch_recipe_detail::windowName(rr.apodWindow) == w);
    }
    err.clear(); recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                               {"spectrum", {{"apodization", {{"window", "norton"}}}}}}, err);
    assert(!err.empty() && err.find("window") != std::string::npos);
    // FWHM range 1.0..2.0
    err.clear(); recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                               {"spectrum", {{"apodization", {{"window", "norton_beer"},
                                                                                {"nortonBeerFwhm", 0.5}}}}}}, err);
    assert(!err.empty() && err.find("apodization") != std::string::npos);
    err.clear(); recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                               {"spectrum", {{"apodization", {{"window", "norton_beer"},
                                                                                {"nortonBeerFwhm", 2.5}}}}}}, err);
    assert(!err.empty());
    // xCorrectionMethod is case-sensitive
    err.clear(); recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                               {"spectrum", {{"xCorrectionMethod", "Peaks"}}}}, err);
    assert(!err.empty());
    err.clear();
    Recipe peaks = recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                                 {"spectrum", {{"xCorrectionMethod", "peaks"}}}}, err);
    assert(err.empty() && peaks.xCorrectionMethod == 1);
    // overrides: absent and null both mean "use dataset's value"
    err.clear();
    Recipe noOv = recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}}}, err);
    assert(err.empty() && !noOv.hasRefLaserOverride && !noOv.hasSensitivityOverride);
    err.clear();
    Recipe nullOv = recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                                  {"overrides", {{"refLaserUm", nullptr},
                                                                 {"detectorSensitivityKVPerW", nullptr}}}}, err);
    assert(err.empty() && !nullOv.hasRefLaserOverride && !nullOv.hasSensitivityOverride);
    err.clear(); recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                               {"overrides", {{"refLaserUm", -1.0}}}}, err);
    assert(!err.empty());
    // allan validation
    err.clear(); recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"allan"}},
                                               {"allan", {{"wavelengthDecimation", 0}}}}, err);
    assert(!err.empty());
    err.clear(); recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"allan"}},
                                               {"allan", {{"xRangeMinUm", 30.0}, {"xRangeMaxUm", 1.0}}}}, err);
    assert(!err.empty());
    err.clear(); recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"allan"}},
                                               {"allan", {{"calcBase", "T%"}}}}, err);
    assert(!err.empty());
    err.clear();
    Recipe allan = recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"allan"}},
                                                 {"allan", {{"wavelengthDecimation", 3},
                                                            {"xRangeMinUm", 2.0}, {"xRangeMaxUm", 40.0},
                                                            {"calcBase", "Spectrum"}}}}, err);
    assert(err.empty());
    assert(allan.allanDecimation == 3 && allan.allanXMinUm == 2.0 &&
           allan.allanXMaxUm == 40.0 && allan.allanCalcBase == 1);
    // t100 energyRatios band validation ("max" / number)
    err.clear(); recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"t100"}},
                                               {"t100", {{"energyRatios",
                                                   {{{"num", "abc"}, {"den", "2000"}},
                                                    {{"num", "2000"}, {"den", "1000"}},
                                                    {{"num", "150"}, {"den", "max"}}}}}}}, err);
    assert(!err.empty());
    err.clear();
    Recipe t = recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"t100"}},
                                             {"t100", {{"energyRatios",
                                                 {{{"num", "4000"}, {"den", "2000"}},
                                                  {{"num", "2000"}, {"den", "1000"}},
                                                  {{"num", "150"}, {"den", "Max"}}}}}}}, err);
    assert(err.empty());
    assert(t.energyRatios[2].second == "Max");
    // Empty band strings are LEGAL: empty is the T100 panel's default and means
    // "band not configured" (computeEnergyRatiosDirect skips it), so a recipe
    // must be able to mirror a default dataset faithfully. Non-empty garbage
    // ("abc" above) stays rejected.
    err.clear();
    Recipe e = recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"t100"}},
                                             {"t100", {{"energyRatios",
                                                 {{{"num", ""}, {"den", ""}},
                                                  {{"num", "2000"}, {"den", "1000"}},
                                                  {{"num", ""}, {"den", "max"}}}}}}}, err);
    assert(err.empty());
    assert(e.energyRatios[0] == std::make_pair(std::string(""), std::string("")));
    assert(e.energyRatios[2] == std::make_pair(std::string(""), std::string("max")));
}

// ── 1b. apodization placement (mode / shiftUm) ──────────────────────────────
// The placement keys are window-independent: they decide WHERE the window
// sits (Auto = interferogram peak, Manual = X-axis midpoint + shift) and are
// validated with the same rules as the headless apodizationMode /
// apodizationShiftUm keys.
static void testApodPlacement() {
    std::string err;
    // apodization placement: "mode" (default Auto) + "shiftUm" (default 0)
    err.clear();
    Recipe autoMode = recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                                    {"spectrum", {{"apodization", {{"window", "hann"}}}}}}, err);
    assert(err.empty());
    assert(autoMode.apodParams.apodMode == 0);            // Auto is the default
    assert(autoMode.apodParams.apodShiftUm == 0.0f);
    err.clear();
    Recipe manual = recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                                  {"spectrum", {{"apodization",
                                                      {{"window", "norton_beer"},
                                                       {"nortonBeerFwhm", 1.4},
                                                       {"mode", "Manual"},
                                                       {"shiftUm", -12.5}}}}}}, err);
    assert(err.empty());
    assert(manual.apodParams.apodMode == 1);              // Manual
    assert(manual.apodParams.apodShiftUm == -12.5f);
    assert(manual.apodParams.nortonBeerFwhm == 1.4f);     // window param still parsed
    // Mode spelling is exact "Auto"/"Manual" (same vocabulary as the headless
    // apodizationMode key) — anything else is REJECTED, never a silent Auto.
    assert(std::string(batch_recipe_detail::apodModeName(0)) == "Auto");
    assert(std::string(batch_recipe_detail::apodModeName(1)) == "Manual");
    const char* badModes[3] = {"manual", "AUTO", "manuell"};
    for (const char* bm : badModes) {
        err.clear();
        recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                      {"spectrum", {{"apodization",
                                          {{"window", "hann"}, {"mode", bm}}}}}}, err);
        assert(!err.empty() && err.find("mode") != std::string::npos);
    }
    err.clear(); recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                               {"spectrum", {{"apodization",
                                                   {{"window", "hann"}, {"mode", 1}}}}}}, err);
    assert(!err.empty() && err.find("mode") != std::string::npos);
    // shiftUm: numeric, |shift| <= 1e6 um (same bound as the headless clamp)
    err.clear(); recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                               {"spectrum", {{"apodization",
                                                   {{"window", "hann"}, {"shiftUm", 2.0e6}}}}}}, err);
    assert(!err.empty() && err.find("shiftUm") != std::string::npos);
    err.clear(); recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                               {"spectrum", {{"apodization",
                                                   {{"window", "hann"}, {"shiftUm", "10"}}}}}}, err);
    assert(!err.empty() && err.find("shiftUm") != std::string::npos);
    err.clear();
    Recipe edge = recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                                {"spectrum", {{"apodization",
                                                    {{"window", "hann"}, {"mode", "Auto"},
                                                     {"shiftUm", -1.0e6}}}}}}, err);
    assert(err.empty() && edge.apodParams.apodMode == 0 &&
           edge.apodParams.apodShiftUm == -1.0e6f);
}

// ── 1c. interferogram trimming (spectrum.trimming) ──────────────────────────
// The window is validated like the apodization placement keys: a wrong TYPE or
// an unknown center name is an error (a typo would silently move the window),
// while the two percentages are clamped to 0..100 by trimFromJson and absent
// keys keep the defaults (disabled / Mid / 100 / 50 = the identity, so old
// recipes compute exactly as before).
static void testTrimWindow() {
    std::string err;
    // Absent object -> disabled identity.
    err.clear();
    Recipe none = recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}}}, err);
    assert(err.empty());
    assert(!none.trim.enabled && none.trim.center == kTrimCenterMid);
    assert(none.trim.windowPercent == 100.0f && none.trim.asymPercent == 50.0f);
    // Empty object -> the same defaults.
    err.clear();
    Recipe empty = recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                                 {"spectrum", {{"trimming", nlohmann::json::object()}}}}, err);
    assert(err.empty() && !empty.trim.enabled && empty.trim.windowPercent == 100.0f);
    // Both center names accepted, verbatim.
    err.clear();
    Recipe mid = recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                               {"spectrum", {{"trimming",
                                                   {{"enabled", true}, {"center", "Mid"},
                                                    {"windowPercent", 25.0}, {"asymPercent", 70.0}}}}}}, err);
    assert(err.empty());
    assert(mid.trim.enabled && mid.trim.center == kTrimCenterMid);
    assert(mid.trim.windowPercent == 25.0f && mid.trim.asymPercent == 70.0f);
    err.clear();
    Recipe mx = recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                              {"spectrum", {{"trimming",
                                                  {{"enabled", true}, {"center", "Max"}}}}}}, err);
    assert(err.empty() && mx.trim.enabled && mx.trim.center == kTrimCenterMax);
    // Unknown / wrong-typed center names are REJECTED (never a silent Mid).
    const char* badCenters[3] = {"mid", "MAX", "Middle"};
    for (const char* bc : badCenters) {
        err.clear();
        recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                      {"spectrum", {{"trimming", {{"center", bc}}}}}}, err);
        assert(!err.empty() && err.find("trimming") != std::string::npos);
    }
    err.clear();
    recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                  {"spectrum", {{"trimming", {{"center", 1}}}}}}, err);
    assert(!err.empty() && err.find("trimming") != std::string::npos);
    // enabled must be a JSON boolean.
    err.clear();
    recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                  {"spectrum", {{"trimming", {{"enabled", "yes"}}}}}}, err);
    assert(!err.empty() && err.find("enabled") != std::string::npos);
    // trimming itself must be an object.
    err.clear();
    recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                  {"spectrum", {{"trimming", 5}}}}, err);
    assert(!err.empty() && err.find("trimming") != std::string::npos);
    // Percentages clamp into 0..100 (an out-of-range recipe must not widen the
    // window beyond the member or invert the asymmetry).
    err.clear();
    Recipe cl = recipeFromJson(nlohmann::json{{"name", "x"}, {"artifacts", {"snr"}},
                                              {"spectrum", {{"trimming",
                                                  {{"enabled", true}, {"center", "Max"},
                                                   {"windowPercent", 500.0},
                                                   {"asymPercent", -20.0}}}}}}, err);
    assert(err.empty() && cl.trim.windowPercent == 100.0f && cl.trim.asymPercent == 0.0f);
}

// ── 2. round-trip identity ──────────────────────────────────────────────────
static void testRoundTrip() {
    for (const Recipe& r : builtinRecipes()) {
        std::string err;
        Recipe back = recipeFromJson(recipeToJson(r), err);
        assert(err.empty());
        assert(recipesEqual(r, back));
    }
    // override-carrying recipe with a gauss window + allan section
    Recipe o;
    o.name = "Overrides";
    o.artifacts = {"spectra", "allan"};
    o.zeroPadK = 6;
    o.apodWindow = static_cast<int>(ApodizationWindow::Gauss);
    o.apodParams.gaussSigma = 2.4f;
    o.apodParams.apodMode = 1;            // Manual placement
    o.apodParams.apodShiftUm = 250.5f;    // +250.5 um off the axis midpoint
    o.trim.enabled = true;                // trim 40 % of the member, 75 % left
    o.trim.center = kTrimCenterMax;
    o.trim.windowPercent = 40.0f;
    o.trim.asymPercent = 75.0f;
    o.xCorrectionMethod = 1;
    o.prominenceThreshold = 0.11f;
    o.hasRefLaserOverride = true;
    o.refLaserUm = 1.63;
    o.hasSensitivityOverride = true;
    o.detectorSensitivityKVPerW = 3.2;
    o.allanDecimation = 9;
    o.allanXMinUm = 0.5;
    o.allanXMaxUm = 12.0;
    o.allanCalcBase = 1;
    std::string err;
    Recipe back = recipeFromJson(recipeToJson(o), err);
    assert(err.empty());
    assert(recipesEqual(o, back));
    // ... the placement keys survive the round-trip in canonical form
    const nlohmann::json oJson = recipeToJson(o);
    assert(oJson["spectrum"]["apodization"]["mode"] == "Manual");
    assert(oJson["spectrum"]["apodization"]["shiftUm"] == 250.5f);
    // ... and so does the trimming window (always emitted, canonical vocabulary)
    assert(oJson["spectrum"]["trimming"]["enabled"] == true);
    assert(oJson["spectrum"]["trimming"]["center"] == "Max");
    assert(oJson["spectrum"]["trimming"]["windowPercent"] == 40.0f);
    assert(oJson["spectrum"]["trimming"]["asymPercent"] == 75.0f);
    // built-ins carry the Auto default explicitly
    const nlohmann::json bJson = recipeToJson(builtinRecipes()[0]);
    assert(bJson["spectrum"]["apodization"]["mode"] == "Auto");
    assert(bJson["spectrum"]["apodization"]["shiftUm"] == 0.0f);
    // ... and the DISABLED trimming identity is emitted explicitly (100 % = no
    // slicing, so a built-in computes byte-identically to before trimming).
    assert(bJson["spectrum"]["trimming"]["enabled"] == false);
    assert(bJson["spectrum"]["trimming"]["center"] == "Mid");
    assert(bJson["spectrum"]["trimming"]["windowPercent"] == 100.0f);
    assert(bJson["spectrum"]["trimming"]["asymPercent"] == 50.0f);
    // t100-only recipe keeps the t100 section; non-t100 recipes drop it
    const nlohmann::json avgJson = recipeToJson(builtinRecipes()[0]);
    const nlohmann::json allJson = recipeToJson(builtinRecipes()[3]);
    assert(avgJson.find("t100") == avgJson.end());
    assert(allJson.find("t100") != allJson.end());
    assert(allJson.find("allan") == allJson.end());
}

// ── 3. built-ins sanity ─────────────────────────────────────────────────────
static void testBuiltins() {
    const auto& bs = builtinRecipes();
    assert(bs.size() == 6);
    for (const Recipe& r : bs) {
        assert(r.zeroPadK == 2);
        assert(r.apodWindow == static_cast<int>(ApodizationWindow::NortonBeer));
        assert(r.apodParams.apodMode == 0);       // Auto (peak-centered)
        assert(r.apodParams.apodShiftUm == 0.0f);
        assert(r.xCorrectionMethod == 0);
        assert(!r.hasRefLaserOverride && !r.hasSensitivityOverride);
        assert(!recipeHas(r, "allan"));
        assert(!r.name.empty());
    }
    const float ladder[6] = {1.2f, 1.4f, 1.6f, 1.2f, 1.4f, 1.6f};
    for (size_t i = 0; i < bs.size(); ++i)
        assert(bs[i].apodParams.nortonBeerFwhm == ladder[i]);
    assert(bs[0].artifacts == std::vector<std::string>({"spectra", "average"}));
    assert(bs[3].artifacts == std::vector<std::string>({"spectra", "average", "snr", "t100"}));
    assert(bs[0].name == "Average spectrum - NB weak");
    assert(bs[2].name == "Average spectrum - NB strong");
    assert(bs[5].name == "All - NB strong");
}

// ── 4. capture-from-workspace mirroring ─────────────────────────────────────
static Workspace syntheticWorkspace() {
    Workspace ws;
    ws.format = "unified-spectral-data-container";

    InterferogramMember ifgDeriv, ifgOrig;
    ifgDeriv.kind = MemberKind::Derivative;
    ifgOrig.kind = MemberKind::Original;
    ws.uncorrectedIfg.members = {ifgDeriv, ifgOrig};

    TwoColumnMember specDeriv, specOrig;
    specDeriv.kind = MemberKind::Derivative;
    specOrig.kind = MemberKind::Original;
    ws.spectra.members = {specDeriv, specOrig};
    TwoColumnMember avg;
    avg.kind = MemberKind::Derivative;
    ws.averageSpectra.members = {avg};
    T100Member t100;
    t100.kind = MemberKind::Derivative;
    ws.t100.members = {t100};
    AllanMember allan;
    allan.kind = MemberKind::Derivative;
    ws.allanWerle.members = {allan};

    ws.workspaceJson = {
        {"applications", {{"FTS Data Explorer", {
            {"spectrumView", {
                {"xUnit", 0}, {"refLaserUm", 1.58}, {"zeroPadK", 3},
                {"detectorSensitivityKVPerW", 2.5},
                {"apodization", {{"window", "norton_beer"}, {"nortonBeerFwhm", 1.3},
                                 {"mode", "Manual"}, {"shiftUm", 4.5}}},
            }},
            // Interferogram trimming is DATASET state (interferogramView).
            {"interferogramView", {{"trimming", {{"enabled", true}, {"center", "Max"},
                                                 {"windowPercent", 60.0},
                                                 {"asymPercent", 30.0}}}}},
            {"plotDefaults", {{"xCorrectionMethod", 1}, {"peakProminence", 0.05}}},
            {"t100View", {{"energyRatios", {
                {{"num", "4000"}, {"den", "2000"}},
                {{"num", "500"}, {"den", "250"}},
                {{"num", "150"}, {"den", "max"}},
            }}}},
            {"allanView", {{"wavelengthDecimation", 7}, {"xRangeMin", 2.0},
                           {"xRangeMax", 40.0}, {"calcBase", 1}}},
        }}}},
    };
    return ws;
}

static void testRecipeFromWorkspace() {
    std::string err;
    Workspace ws = syntheticWorkspace();
    Recipe r = recipeFromWorkspace(ws, false, false, err);
    assert(err.empty());
    // derivative groups → artifacts, in canonical order; snr absent
    assert(r.artifacts == std::vector<std::string>({"spectra", "average", "t100", "allan"}));
    assert(r.zeroPadK == 3);
    assert(r.apodWindow == static_cast<int>(ApodizationWindow::NortonBeer));
    assert(r.apodParams.nortonBeerFwhm == 1.3f);
    assert(r.apodParams.apodMode == 1);        // captured Manual placement
    assert(r.apodParams.apodShiftUm == 4.5f);
    // captured trimming window (interferogramView.trimming)
    assert(r.trim.enabled && r.trim.center == kTrimCenterMax);
    assert(r.trim.windowPercent == 60.0f && r.trim.asymPercent == 30.0f);
    assert(r.xCorrectionMethod == 1 && r.prominenceThreshold == 0.05f);
    assert(!r.hasRefLaserOverride && r.refLaserUm == 1.58);
    assert(!r.hasSensitivityOverride && r.detectorSensitivityKVPerW == 2.5);
    assert(r.energyRatios[0] == std::make_pair(std::string("4000"), std::string("2000")));
    assert(r.energyRatios[1] == std::make_pair(std::string("500"), std::string("250")));
    assert(r.energyRatios[2] == std::make_pair(std::string("150"), std::string("max")));
    assert(r.allanDecimation == 7 && r.allanXMinUm == 2.0 &&
           r.allanXMaxUm == 40.0 && r.allanCalcBase == 1);

    // override checkboxes pin the captured values
    Recipe ov = recipeFromWorkspace(ws, true, true, err);
    assert(err.empty());
    assert(ov.hasRefLaserOverride && ov.refLaserUm == 1.58);
    assert(ov.hasSensitivityOverride && ov.detectorSensitivityKVPerW == 2.5);

    // A dataset whose view state has no interferogramView.trimming (every
    // workspace written before the feature) captures the DISABLED identity.
    Workspace legacy = syntheticWorkspace();
    legacy.workspaceJson["applications"]["FTS Data Explorer"].erase("interferogramView");
    Recipe lr = recipeFromWorkspace(legacy, false, false, err);
    assert(err.empty());
    assert(!lr.trim.enabled && lr.trim.center == kTrimCenterMid);
    assert(lr.trim.windowPercent == 100.0f && lr.trim.asymPercent == 50.0f);

    // dataset with no derivatives → error, no recipe
    Workspace bare;
    bare.format = "unified-spectral-data-container";
    Recipe none = recipeFromWorkspace(bare, false, false, err);
    assert(!err.empty() && none.artifacts.empty());

    // Empty energy-ratio bands (the UI default) are captured FAITHFULLY — the
    // recipe keeps "" instead of substituting defaults — and the emitted
    // recipe passes its own validation (the new-from-dataset self-check).
    Workspace emptyBands = syntheticWorkspace();
    emptyBands.workspaceJson["applications"]["FTS Data Explorer"]["t100View"]["energyRatios"] =
        nlohmann::json::array({{{"num", ""}, {"den", ""}},
                               {{"num", ""}, {"den", ""}},
                               {{"num", ""}, {"den", ""}}});
    Recipe er = recipeFromWorkspace(emptyBands, false, false, err);
    assert(err.empty());
    assert(er.energyRatios[0] == std::make_pair(std::string(""), std::string("")));
    assert(er.energyRatios[2] == std::make_pair(std::string(""), std::string("")));
    er.name = "empty-bands";   // the UI assigns the name after capture
    std::string verr;
    recipeFromJson(recipeToJson(er), verr);
    assert(verr.empty());
}

// ── 5. derivative stripping ─────────────────────────────────────────────────
static void testStripAllDerivatives() {
    Workspace ws = syntheticWorkspace();
    stripAllDerivatives(ws);
    for (const auto& m : ws.uncorrectedIfg.members) assert(m.kind == MemberKind::Original);
    for (const auto& m : ws.spectra.members) assert(m.kind == MemberKind::Original);
    assert(ws.uncorrectedIfg.members.size() == 1);   // original kept
    assert(ws.spectra.members.size() == 1);          // original kept
    assert(ws.averageSpectra.members.empty());
    assert(ws.snrSpectra.members.empty());
    assert(ws.correctedIfg.members.empty());
    assert(ws.t100.members.empty());
    assert(ws.allanWerle.members.empty());
}

// One "section <name>: pass" line per group so the Python wrapper can report
// them as individual comparisons.
#define RUN_SECTION(fn) do { fn(); std::printf("section %s: pass\n", #fn); } while (0)

int main() {
    RUN_SECTION(testRecipeFromJson);
    RUN_SECTION(testApodPlacement);
    RUN_SECTION(testTrimWindow);
    RUN_SECTION(testRoundTrip);
    RUN_SECTION(testBuiltins);
    RUN_SECTION(testRecipeFromWorkspace);
    RUN_SECTION(testStripAllDerivatives);
    std::printf("batch_recipes: all checks passed\n");
    return 0;
}
