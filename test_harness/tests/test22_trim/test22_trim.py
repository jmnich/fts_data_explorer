#!/usr/bin/env python3
"""Test 22: interferogram trimming library (workspace/interferogram_trim.{h,cpp}).

Compiles and runs the standalone C++ assert test for the pure trimming library:
the identity predicate (disabled / windowPercent >= 100), the computeTrimRange
window math for both centers (Mid matrix incl. asymmetric shares, Max with a
known peak plus both edge clamps, w = 0 => count >= 1, n = 0), trimPeakIndex,
applyTrim / applyTrimRange (same range on every channel, opdAxis only when
non-empty, metadata untouched, identity returns the input unchanged),
trimToJson/trimFromJson round-trip + garbage-in defaults + percentage clamping,
and the center-name vocabulary.
"""
import argparse, json, subprocess, sys, time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[2]
TEST_NAME = "test22_trim"

def find_nlohmann_json():
    """Find the nlohmann_json include dir from the build tree (same as test14)."""
    for d in (REPO_ROOT / "build" / "linux-release",
              REPO_ROOT / "build" / "linux-debug",
              REPO_ROOT / "build" / "windows-mingw",
              REPO_ROOT / "build"):
        p = d / "_deps" / "nlohmann_json-src" / "include"
        if p.is_dir():
            return p
    return None

def write_record(workdir, record, exit_code):
    (workdir / "result.json").write_text(json.dumps(record, indent=2))
    print(json.dumps({"status": record["status"], "test": record["test"],
                      "summary": record["summary"]}))
    return exit_code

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

    def error(summary, code=2, log=None):
        if log is not None:
            (workdir / "run.log").write_text(log)
        return write_record(workdir, {
            "test": TEST_NAME, "status": "error", "summary": summary,
            "duration_s": elapsed(), "output_type": "", "comparisons": [],
            "artifacts": []}, code)

    cpp = HERE / "test_trim.cpp"
    lib = REPO_ROOT / "workspace" / "interferogram_trim.cpp"
    if not cpp.is_file():
        return error(f"missing {cpp.name}")
    if not lib.is_file():
        # The library is the unit under test — a missing source is an error,
        # not a skip (the whole feature would be untested).
        return error("missing workspace/interferogram_trim.cpp")

    nlohmann = find_nlohmann_json()
    if nlohmann is None:
        return write_record(workdir, {
            "test": TEST_NAME, "status": "skip",
            "summary": "nlohmann_json include dir not found — build first",
            "duration_s": elapsed(), "output_type": "", "comparisons": [],
            "artifacts": []}, 3)

    binary_out = workdir / "test_trim"
    # Multi-file build (same pattern as test14/test21): the trimming LIBRARY is
    # workspace/interferogram_trim.h + workspace/interferogram_trim.cpp, which
    # includes <nlohmann/json.hpp> for the view-state helpers.
    cmd = ["g++", "-std=c++17", "-I.", "-Iworkspace", f"-I{nlohmann}",
           str(cpp), str(lib), "-o", str(binary_out)]

    try:
        proc = subprocess.run(cmd, capture_output=True, text=True, timeout=60,
                              cwd=str(REPO_ROOT))
        if proc.returncode != 0:
            return error(f"compile failed (rc={proc.returncode})", log=proc.stderr)

        proc = subprocess.run([str(binary_out)], capture_output=True, text=True,
                              timeout=60, cwd=str(workdir))
        log = proc.stdout + proc.stderr
        (workdir / "run.log").write_text(log)
        duration = elapsed()

        comparisons = []
        for line in proc.stdout.splitlines():
            if "all" in line and "checks passed" in line:
                comparisons.append({"name": "trim", "status": "pass"})

        if proc.returncode == 0:
            return write_record(workdir, {
                "test": TEST_NAME, "status": "pass",
                "summary": "all checks passed", "duration_s": duration,
                "output_type": "", "comparisons": comparisons,
                "artifacts": []}, 0)

        return write_record(workdir, {
            "test": TEST_NAME, "status": "fail",
            "summary": f"exit code {proc.returncode}", "duration_s": duration,
            "output_type": "", "comparisons": comparisons,
            "artifacts": []}, 1)
    except subprocess.TimeoutExpired:
        return error("timeout")
    except Exception as e:                                    # noqa: BLE001
        return error(f"exception: {e}")

if __name__ == "__main__":
    sys.exit(main())
