#!/usr/bin/env python3
"""Test 14: batch recipe model (session/batch_engine.h).

Compiles and runs the standalone C++ assert test for the batch recipe model:
JSON validation, round-trip identity, built-ins, capture-from-workspace,
and derivative stripping. The recipe logic is header-only; the interferogram
trimming (de)serializers (`spectrum.trimming`) live in
`workspace/interferogram_trim.cpp`, which is linked in the same g++ command.

Second stage: test_apod_center.cpp asserts the apodization PLACEMENT math
(`Apodization::windowCenterIndex` in workspace/apodization.cpp): Auto keeps the
detected peak as the window centre, Manual centres on the X-axis midpoint
(n-1)/2 plus apodShiftUm, clamped to the axis. That one links apodization.cpp,
so it needs the repo's fftw3 library; it is skipped (not failed) when the
library is absent.

The harness runner owns `run.log` (it redirects this script's stdout there),
so the C++ check output is kept in `checks.log` instead.
"""
import argparse, json, os, shutil, subprocess, sys, time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[2]

# One entry per RUN_SECTION in test_batch_recipes.cpp — the wrapper fails if the
# binary reports fewer (a silently skipped group must not look green).
EXPECTED_SECTIONS = [
    "testRecipeFromJson",
    "testApodPlacement",     # apodization "mode" (Auto/Manual) + "shiftUm"
    "testTrimWindow",        # interferogram trimming (spectrum.trimming)
    "testRoundTrip",
    "testBuiltins",
    "testRecipeFromWorkspace",
    "testStripAllDerivatives",
]

def find_nlohmann_json():
    """Find the nlohmann_json include dir from the build tree."""
    for d in (REPO_ROOT / "build" / "linux-release",
              REPO_ROOT / "build" / "linux-debug",
              REPO_ROOT / "build" / "windows-mingw",
              REPO_ROOT / "build"):
        p = d / "_deps" / "nlohmann_json-src" / "include"
        if p.is_dir():
            return p
    return None

def find_fftw3():
    """Find the static fftw3 library built by the project (None if absent)."""
    for d in (REPO_ROOT / "build" / "linux-release",
              REPO_ROOT / "build" / "linux-debug",
              REPO_ROOT / "build" / "fftw-3.3.10",
              REPO_ROOT / "build"):
        p = d / "libfftw3.a"
        if p.is_file():
            return p
    return None

def run_apod_center_check(workdir, timeout):
    """Compile + run the apodization placement-math asserts.

    Returns (comparison dict, log text). Status "skip" when no fftw3 library
    is available (the check needs to link workspace/apodization.cpp).
    """
    cpp = HERE / "test_apod_center.cpp"
    if not cpp.is_file():
        return {"name": "apod_center_math", "status": "skip"}, "missing source"
    fftw = find_fftw3()
    if fftw is None:
        return ({"name": "apod_center_math", "status": "skip"},
                "no libfftw3.a in the build tree — placement-math check skipped")

    binary_out = workdir / "test_apod_center"
    cmd = ["g++", "-std=c++17", "-I.", "-Iworkspace", "-Ifftw-3.3.10/api",
           str(cpp), "workspace/apodization.cpp", str(fftw), "-lpthread",
           "-o", str(binary_out)]
    logs = []
    try:
        proc = subprocess.run(cmd, capture_output=True, text=True,
                              timeout=timeout, cwd=str(REPO_ROOT))
        logs.append(proc.stderr)
        if proc.returncode != 0:
            return {"name": "apod_center_math", "status": "fail"}, "".join(logs)
        proc = subprocess.run([str(binary_out)], capture_output=True, text=True,
                              timeout=timeout, cwd=str(workdir))
        logs.append(proc.stdout + proc.stderr)
        ok = proc.returncode == 0 and "all checks passed" in proc.stdout
        return ({"name": "apod_center_math", "status": "pass" if ok else "fail"},
                "".join(logs))
    except subprocess.TimeoutExpired:
        return {"name": "apod_center_math", "status": "fail"}, "timeout"

def write_record(workdir, record):
    (workdir / "result.json").write_text(json.dumps(record, indent=2))
    print(json.dumps({"status": record["status"], "test": record["test"],
                      "summary": record["summary"]}))

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", required=True)
    ap.add_argument("--binary", required=True)
    ap.add_argument("--workdir", required=True)
    ap.add_argument("--input", required=True)
    ap.add_argument("--golden", required=True)
    args = ap.parse_args()
    workdir = Path(args.workdir)
    workdir.mkdir(parents=True, exist_ok=True)
    t0 = time.monotonic()

    def elapsed():
        return round(time.monotonic() - t0, 3)

    cpp = HERE / "test_batch_recipes.cpp"
    if not cpp.is_file():
        write_record(workdir, {"test": "test14_batch_recipes", "status": "error",
                               "summary": f"missing {cpp.name}", "duration_s": 0.0,
                               "output_type": "", "comparisons": [], "artifacts": []})
        return 2

    nlohmann = find_nlohmann_json()
    if nlohmann is None:
        write_record(workdir, {"test": "test14_batch_recipes", "status": "skip",
                               "summary": "nlohmann_json include dir not found — build first",
                               "duration_s": elapsed(), "output_type": "",
                               "comparisons": [], "artifacts": []})
        return 3

    binary_out = workdir / "test_batch_recipes"
    # The recipe model is header-only, but spectrum.trimming (de)serialization
    # lives in the trimming LIBRARY — link it like the app does.
    trim_lib = REPO_ROOT / "workspace" / "interferogram_trim.cpp"
    cmd = ["g++", "-std=c++17", "-I.", "-Iworkspace", "-Ifftw-3.3.10/api",
           f"-I{nlohmann}", str(cpp), str(trim_lib), "-o", str(binary_out)]

    try:
        proc = subprocess.run(cmd, capture_output=True, text=True, timeout=60,
                              cwd=str(REPO_ROOT))
        if proc.returncode != 0:
            write_record(workdir, {"test": "test14_batch_recipes", "status": "error",
                                   "summary": f"compile failed (rc={proc.returncode})",
                                   "duration_s": elapsed(), "output_type": "",
                                   "comparisons": [], "artifacts": []})
            (workdir / "run.log").write_text(proc.stderr)
            return 2

        proc = subprocess.run([str(binary_out)], capture_output=True, text=True,
                              timeout=30, cwd=str(workdir))
        log = proc.stdout + proc.stderr
        duration = elapsed()

        comparisons = []
        for line in proc.stdout.splitlines():
            if line.startswith("section "):
                name, _, status = line[len("section "):].partition(": ")
                comparisons.append({"name": name.strip(), "status": status.strip()})
            if "all checks passed" in line:
                comparisons.append({"name": "batch_recipes", "status": "pass"})

        # Every group must have reported; a silently skipped section (early
        # return, assert compiled out) must not pass as green.
        reported = {c["name"] for c in comparisons}
        missing = [s for s in EXPECTED_SECTIONS if s not in reported]

        if proc.returncode == 0 and not missing:
            # Stage 2: apodization placement math (needs fftw3 to link).
            center_cmp, center_log = run_apod_center_check(workdir, 120)
            comparisons.append(center_cmp)
            log += center_log
            (workdir / "checks.log").write_text(log)
            if center_cmp["status"] == "fail":
                write_record(workdir, {
                    "test": "test14_batch_recipes", "status": "fail",
                    "summary": "apodization placement math: checks failed",
                    "duration_s": duration, "output_type": "",
                    "comparisons": comparisons, "artifacts": []})
                return 1
            write_record(workdir, {
                "test": "test14_batch_recipes", "status": "pass",
                "summary": "all checks passed", "duration_s": duration,
                "output_type": "", "comparisons": comparisons, "artifacts": []})
            return 0

        (workdir / "checks.log").write_text(log)
        summary = (f"missing section(s): {', '.join(missing)}" if proc.returncode == 0
                   else f"exit code {proc.returncode}")
        write_record(workdir, {
            "test": "test14_batch_recipes", "status": "fail", "summary": summary,
            "duration_s": duration, "output_type": "", "comparisons": comparisons,
            "artifacts": []})
        return 1

    except subprocess.TimeoutExpired:
        write_record(workdir, {"test": "test14_batch_recipes", "status": "error",
                               "summary": "timeout", "duration_s": elapsed(),
                               "output_type": "", "comparisons": [], "artifacts": []})
        return 2
    except Exception as e:
        write_record(workdir, {"test": "test14_batch_recipes", "status": "error",
                               "summary": f"exception: {e}", "duration_s": elapsed(),
                               "output_type": "", "comparisons": [], "artifacts": []})
        return 2

if __name__ == "__main__":
    sys.exit(main())
