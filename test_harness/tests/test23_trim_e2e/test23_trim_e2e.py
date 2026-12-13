#!/usr/bin/env python3
"""Test 23: interferogram trimming end-to-end (headless -w + CSV byte checks).

No golden data: the assertions are self-relative. `-w` SAVES THE WORKSPACE IN
PLACE, so every run gets its own FRESH copy of reference_input/wust_mini.h5.

(a) untrimmed "Uncorrected interferograms from selected files" -> N data rows,
    first data row recorded (the reference run);
(b) a 50 % / Mid / 50 % trim -> max(1, llround(N*50/100)) rows and the FIRST
    kept sample == the untrimmed row at computeTrimRange's `first` (and the last
    kept sample == the row at first+count-1);
(c) enabled + windowPercent 100 (identity, even with a Max centre) -> the IFG
    CSV is BYTE-IDENTICAL to (a), i.e. disabling/neutralizing trimming keeps
    the pre-feature bytes;
(d) the trim really reaches the CALCULATIONS: "Spectra from selected files" with
    and without the 50 % trim differ;
(e) fix-1 guard: a precomputed-SPECTRA workspace is never trimmed, so its
    "Average spectrum" and "Spectra from selected files" CSVs are
    BYTE-IDENTICAL with and without trimming enabled;
(f) round-2 audit: the -cmp COMPARATOR path (a second consumer of the calc
    read) also follows the trim — the comparator CSVs differ with the 50 % trim
    and are byte-identical for the identity trim;
(g) round-2 audit: the -w "Average spectrum" CSV differs with the 50 % trim.

(f)/(g) always compare TWO config runs (TRIM_OFF vs TRIM_50) so both sides
carry the same config-driven defaults (K, apodization, units) and the TRIM is
the only difference — a no-config run would differ for unrelated reasons.
"""
import argparse
import json
import math
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
TESTS_DIR = HERE.parent
sys.path.insert(0, str(TESTS_DIR))

from _common.h5io import strip_derivatives          # noqa: E402
from _common.headless import build_config, find_exported_csv, run_binary  # noqa: E402

TEST_NAME = "test23_trim_e2e"
DATASET = "wust_mini"
SLUG = "work"                                   # stem of the per-run copy
OUT_IFG = "Uncorrected interferograms from selected files"
OUT_SPECTRA = "Spectra from selected files"
OUT_AVERAGE = "Average spectrum"
OUT_COMPARE = "Comparator spectra"

# 50 % window, geometric middle, symmetric -> the canonical non-identity trim.
TRIM_50 = {"spectrum": {"interferogramTrimming": {
    "enabled": True, "center": "Mid", "windowPercent": 50, "asymPercent": 50}}}
# 100 % window with a Max centre: trimIsIdentity() is true -> must not cut.
TRIM_IDENTITY = {"spectrum": {"interferogramTrimming": {
    "enabled": True, "center": "Max", "windowPercent": 100, "asymPercent": 50}}}
# Explicit "no trimming" config: the baseline of the pairwise trim checks, so
# both sides are CONFIG runs (same K/apodization/unit defaults) and the trim is
# the only difference. Without it the baseline would be a no-config run, whose
# restored workspace defaults differ for reasons that have nothing to do with
# trimming.
TRIM_OFF = {"spectrum": {"interferogramTrimming": {
    "enabled": False, "center": "Mid", "windowPercent": 100, "asymPercent": 50}}}

# Second workspace for the -cmp pair (both must be IFG workspaces; the first
# candidate that loads with -w is used).
COMPARE_REFERENCES = ("2025-04-15_11-52-54_ref1.h5",
                      "2025-04-16_12-19-18_ceramicLPF.h5")


class TestError(Exception):
    """Setup/runtime problem (missing data, headless failure) -> status error."""


def llround(x):
    """std::llround for non-negative values: round half AWAY from zero.

    Python's round() is banker's rounding (9766.5 -> 9766) and would disagree
    with the C++ reference on exactly the half-way cases a 50 % window hits.
    """
    return int(math.floor(x + 0.5))


def expected_trim_range(n, window_percent, asym_percent):
    """Mirror computeTrimRange() for the Mid centre (workspace/interferogram_trim.cpp)."""
    count = max(1, llround(n * window_percent / 100.0))
    center = (n - 1) // 2
    left = min(count, llround(count * asym_percent / 100.0))
    first = center - left if center >= left else 0
    if first + count > n:
        first = n - count
    return first, count


def scan_rows(path, want):
    """Stream a CSV: (header fields, data-row count, {row index: fields}).

    Only the requested row indices are kept in memory (the untrimmed IFG export
    of wust_mini is ~20k rows x 200 columns).
    """
    want = set(want)
    kept = {}
    with open(path, newline="") as f:
        header = f.readline().rstrip("\r\n").split(",")
        n = 0
        for line in f:
            src = line.rstrip("\r\n")
            if not src:
                continue
            if n in want:
                kept[n] = src.split(",")
            n += 1
    return header, n, kept


def file_hash(path):
    """Cheap content identity for byte-identity checks (no full-file load)."""
    import hashlib
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def single_csv(out_dir, suffix):
    """The one CSV a run must have produced (fails loudly when it did not)."""
    path = find_exported_csv(out_dir, SLUG, suffix)
    if path is None:
        raise TestError(f"no {SLUG}_{suffix}*.csv in {out_dir}")
    return path


def find_spectra_fixture(root):
    """(path, provenance) of a .h5 holding precomputed spectra and NO
    interferograms — the candidate dirs walked are reference_input/ and
    playground/test_data/; (None, "") when neither holds one."""
    import h5py
    candidates = []
    for d in (root / "reference_input", root.parent / "playground" / "test_data"):
        if d.is_dir():
            candidates.extend(sorted(d.rglob("*.h5")))
    for path in candidates:
        try:
            with h5py.File(str(path), "r") as f:
                has_ifg = "igm_uncorrected_x" in f or "igm_corrected_x" in f
                has_spec = "spectra" in f and len(f["spectra"].keys()) > 0
        except OSError:
            continue
        if has_spec and not has_ifg:
            return path, "existing fixture"
    return None, ""


def synthesize_spectra_workspace(src_h5, dst_h5, n_members=3, n_points=2001):
    """Build a spectra-ORIGINALS workspace from wust_mini's IFG columns.

    No tracked precomputed-spectra dataset exists, and building a real one needs
    an external converter checkout (test18's FTS_CONVERTERS_DIR dependency). This fixture is
    pure, deterministic post-processing of the tracked wust_mini.h5: the first
    IFG members' primary columns (abs + floor) become the spectrum Y, a linear
    2000..4000 cm-1 ramp the X — i.e. exactly what workspaceRead() hands the
    engine for a spectra original (referenceDetector = X, primaryDetector = Y).
    """
    import h5py
    import numpy as np
    with h5py.File(str(src_h5), "r") as f, h5py.File(str(dst_h5), "w") as g:
        for key, value in f.attrs.items():
            g.attrs[key] = value
        for name in ("measurement_comment.txt", "measurement_config.json",
                     "tags", "workspace.json"):
            if name in f:
                g.create_dataset(name, data=f[name][()])
        group = g.create_group("spectra")
        group.attrs["origin"] = json.dumps({"application": TEST_NAME})
        x = np.linspace(2000.0, 4000.0, n_points)
        ids = sorted(f["igm_uncorrected_x"].keys(),
                     key=lambda s: int(s.rsplit("_", 1)[-1]))[:n_members]
        for member_id in ids:
            column = f["igm_uncorrected_x"][member_id][:, 1].astype(np.float64)
            y = np.abs(column[:n_points]) + 1e-3
            member = group.create_group(member_id)
            member.attrs["kind"] = "original"
            member.attrs["origin"] = json.dumps({"application": TEST_NAME})
            member.attrs["config"] = json.dumps({"xUnit": "cm-1", "yUnits": "V"})
            data = member.create_dataset("data", data=np.column_stack([x, y]))
            data.attrs["columns"] = ["x", "y"]
            data.attrs["units"] = ["cm-1", "V"]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", required=True)
    ap.add_argument("--binary", required=True)
    ap.add_argument("--workdir", required=True)
    ap.add_argument("--input", required=True)     # temporary/stripped (unused)
    ap.add_argument("--golden", required=True)    # reference_output (unused)
    args = ap.parse_args()

    ctx = _Context(Path(args.root), args.binary, Path(args.workdir))
    try:
        return _run(ctx)
    except TestError as e:
        return ctx.write("error", str(e), 2)
    except Exception as e:                        # noqa: BLE001
        return ctx.write("error", f"exception: {e}", 2)


class _Context:
    """Per-test state: paths, comparison records, one summary line."""

    def __init__(self, root, binary, workdir):
        self.root = root
        self.binary = binary
        self.workdir = workdir
        self.workdir.mkdir(parents=True, exist_ok=True)
        self.reference_input = root / "reference_input" / f"{DATASET}.h5"
        self.comparisons = []
        self.artifacts = []
        self.t0 = time.monotonic()

    def check(self, name, ok, detail):
        self.comparisons.append({"name": name,
                                 "status": "pass" if ok else "fail",
                                 "detail": detail})
        return ok

    def write(self, status, summary, code):
        record = {"test": TEST_NAME, "status": status, "summary": summary,
                  "duration_s": round(time.monotonic() - self.t0, 3),
                  "output_type": OUT_IFG, "comparisons": self.comparisons,
                  "artifacts": self.artifacts}
        (self.workdir / "result.json").write_text(json.dumps(record, indent=2))
        print(json.dumps({"status": status, "test": TEST_NAME, "summary": summary}))
        return code


def run_compare(binary, sample_h5, reference_h5, out_dir, config_path=None,
                timeout=900):
    """Run -cmp. Returns (returncode, combined_log).

    Mirrors _common.headless.run_binary (which drives -w only) — comparator
    runs are private to this test, so the -cmp spelling lives here.
    """
    cmd = [str(binary), "-cmp", str(sample_h5), str(reference_h5), OUT_COMPARE,
           str(out_dir)]
    if config_path:
        cmd.append(str(config_path))
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
        log = (r.stdout or "") + (r.stderr or "")
        return r.returncode, log
    except subprocess.TimeoutExpired as e:
        return -1, f"timeout after {timeout}s\n" + (e.stdout or "") + (e.stderr or "")
    except Exception as e:                        # noqa: BLE001
        return -2, f"orchestrator error: {e}"


def _do_run(ctx, tag, h5, output_type, config=None):
    """One -w run on a FRESH copy of `h5` (the binary saves the workspace)."""
    run_dir = ctx.workdir / f"run_{tag}"
    run_dir.mkdir(parents=True, exist_ok=True)
    work_h5 = run_dir / f"{SLUG}.h5"
    strip_derivatives(h5, work_h5)              # fresh copy: -w mutates in place
    cfg = build_config(config, run_dir / "config.json") if config else None
    out_dir = ctx.workdir / f"out_{tag}"
    out_dir.mkdir(parents=True, exist_ok=True)
    rc, log = run_binary(ctx.binary, work_h5, output_type, out_dir, cfg, timeout=600)
    (run_dir / "run.log").write_text(log)
    if rc != 0:
        raise TestError(f"headless failed for '{tag}' (rc={rc}): {log.strip()[:500]}")
    return out_dir


def _do_compare(ctx, tag, sample_h5, reference_h5, config=None):
    """One -cmp run on FRESH copies of BOTH workspaces.

    -cmp does not save in place, but the inputs are copied into the test workdir
    anyway so a future in-place behaviour can never touch reference_input/.
    """
    run_dir = ctx.workdir / f"run_{tag}"
    run_dir.mkdir(parents=True, exist_ok=True)
    work_sample = run_dir / f"{SLUG}.h5"
    work_reference = run_dir / "ref.h5"
    strip_derivatives(sample_h5, work_sample)
    strip_derivatives(reference_h5, work_reference)
    cfg = build_config(config, run_dir / "config.json") if config else None
    out_dir = ctx.workdir / f"out_{tag}"
    out_dir.mkdir(parents=True, exist_ok=True)
    rc, log = run_compare(ctx.binary, work_sample, work_reference, out_dir, cfg)
    (run_dir / "run.log").write_text(log)
    if rc != 0:
        raise TestError(f"headless -cmp failed for '{tag}' (rc={rc}): {log.strip()[:500]}")
    return out_dir


def _loads(ctx, h5, tag):
    """True when the headless binary can compute from `h5` (probe -w run)."""
    try:
        _do_run(ctx, tag, h5, OUT_SPECTRA)
        return True
    except TestError:
        return False


def _comparator_pair(ctx):
    """(sample, reference) .h5 pair for the -cmp checks, both proven to load."""
    sample = ctx.reference_input
    if not _loads(ctx, sample, "cmp_probe_sample"):
        raise TestError(f"{sample.name} does not load with -w")
    for name in COMPARE_REFERENCES:
        candidate = ctx.root / "reference_input" / name
        if not candidate.is_file():
            continue
        if _loads(ctx, candidate, f"cmp_probe_{candidate.stem}"):
            return sample, candidate
    raise TestError("no reference workspace loads with -w: tried "
                    + ", ".join(COMPARE_REFERENCES))


def _run(ctx):
    if not ctx.reference_input.is_file():
        raise TestError(f"missing {ctx.reference_input}")
    ref = ctx.reference_input

    # ── (a) untrimmed reference run ─────────────────────────────────────────
    out_a = _do_run(ctx, "ifg_untrimmed", ref, OUT_IFG)
    csv_a = single_csv(out_a, "uncorrected_ifgs")
    header_a, n_rows, kept_a = scan_rows(csv_a, [0])
    if n_rows == 0:
        raise TestError(f"{csv_a.name} has no data rows")
    row0_a = kept_a.get(0) or []
    ctx.check("untrimmed_reference", len(row0_a) == len(header_a) and row0_a[0] == "0",
              f"{n_rows} data rows, {len(header_a)} columns, row counter starts at 0")
    ctx.artifacts.append(csv_a.name)

    # ── (b) 50 % / Mid / 50 % trim ──────────────────────────────────────────
    first, count = expected_trim_range(n_rows, 50.0, 50.0)
    out_b = _do_run(ctx, "ifg_trim50", ref, OUT_IFG, TRIM_50)
    csv_b = single_csv(out_b, "uncorrected_ifgs")
    header_b, n_rows_b, kept_b = scan_rows(csv_b, [0, count - 1])
    ctx.check("trim50_row_count", n_rows_b == count,
              f"{n_rows_b} rows, expected max(1, llround({n_rows}*50/100)) = {count}")
    row_first_b, row_last_b = kept_b.get(0), kept_b.get(count - 1)
    ctx.check("trim50_columns_match", header_a == header_b,
              f"{len(header_b)} columns vs {len(header_a)} untrimmed")
    if row_first_b is not None and n_rows_b == count:
        # The CSV's first column is a 0-based ROW counter, not the sample index,
        # so the kept window is verified by VALUES: the trimmed first row must
        # equal the untrimmed row at computeTrimRange's `first`.
        _, _, kept_a2 = scan_rows(csv_a, [first, first + count - 1])
        src_first, src_last = kept_a2.get(first), kept_a2.get(first + count - 1)
        ctx.check("trim50_first_kept_sample",
                  src_first is not None and row_first_b[1:] == src_first[1:],
                  f"first kept sample == untrimmed sample #{first} "
                  f"(center {(n_rows - 1) // 2}, left {llround(count / 2)})")
        ctx.check("trim50_last_kept_sample",
                  src_last is not None and row_last_b is not None
                  and row_last_b[1:] == src_last[1:],
                  f"last kept sample == untrimmed sample #{first + count - 1}")
    else:
        ctx.check("trim50_first_kept_sample", False, "row count mismatch")
        ctx.check("trim50_last_kept_sample", False, "row count mismatch")

    # ── (c) identity trim (windowPercent 100) is byte-identical to (a) ──────
    out_c = _do_run(ctx, "ifg_trim100", ref, OUT_IFG, TRIM_IDENTITY)
    csv_c = single_csv(out_c, "uncorrected_ifgs")
    ctx.check("identity_trim_byte_identical",
              file_hash(csv_a) == file_hash(csv_c),
              "enabled + windowPercent=100 (Max centre) reproduces the "
              "untrimmed IFG CSV byte for byte")

    # ── (d) the trim reaches the calculations ───────────────────────────────
    out_d = _do_run(ctx, "spectra_untrimmed", ref, OUT_SPECTRA)
    out_e = _do_run(ctx, "spectra_trim50", ref, OUT_SPECTRA, TRIM_50)
    csv_d, csv_e = single_csv(out_d, "spectra"), single_csv(out_e, "spectra")
    ctx.check("spectra_change_with_trim", file_hash(csv_d) != file_hash(csv_e),
              f"trimming changed the spectrum CSV ({csv_d.stat().st_size} vs "
              f"{csv_e.stat().st_size} bytes)")

    _check_spectra_originals_guard(ctx, ref)
    _check_comparator_and_average(ctx, ref)

    failed = [c["name"] for c in ctx.comparisons if c["status"] != "pass"]
    if failed:
        return ctx.write("fail", "failed: " + ", ".join(failed), 1)
    return ctx.write("pass",
                     f"identity trim byte-identical; 50 % window keeps "
                     f"{count}/{n_rows} samples from #{first}", 0)


def _check_comparator_and_average(ctx, ref):
    """(f)/(g) round-2 audit: the trim reaches -cmp and the -w average.

    Both checks compare TWO CONFIG runs (TRIM_OFF vs TRIM_50 / TRIM_IDENTITY),
    so the config-driven defaults (K, apodization, units) are identical on both
    sides and the trim is the only difference.
    """
    sample, reference = _comparator_pair(ctx)
    ctx.artifacts.append(
        f"comparator pair: {sample.name} vs {reference.name}")

    off = _do_compare(ctx, "cmp_trim_off", sample, reference, TRIM_OFF)
    ident = _do_compare(ctx, "cmp_trim_identity", sample, reference, TRIM_IDENTITY)
    on = _do_compare(ctx, "cmp_trim_50", sample, reference, TRIM_50)
    csv_off = single_csv(off, "comparator_spectra")
    csv_ident = single_csv(ident, "comparator_spectra")
    csv_on = single_csv(on, "comparator_spectra")
    ctx.artifacts.extend([f"cmp_trim_off/{csv_off.name}",
                          f"cmp_trim_50/{csv_on.name}"])

    checks = [ctx.check(
        "comparator_identity_trim_unchanged",
        file_hash(csv_off) == file_hash(csv_ident),
        "identity trim (enabled + windowPercent=100) reproduces the untrimmed "
        "comparator CSV byte for byte")]
    checks.append(ctx.check(
        "comparator_changes_with_trim",
        file_hash(csv_off) != file_hash(csv_on),
        f"the 50 % trim changed the comparator CSV ({csv_off.stat().st_size} vs "
        f"{csv_on.stat().st_size} bytes) — the comparator inherits the calc read"))

    avg_off = _do_run(ctx, "avg_trim_off", ref, OUT_AVERAGE, TRIM_OFF)
    avg_on = _do_run(ctx, "avg_trim_50", ref, OUT_AVERAGE, TRIM_50)
    csv_avg_off = single_csv(avg_off, "average_spectrum")
    csv_avg_on = single_csv(avg_on, "average_spectrum")
    checks.append(ctx.check(
        "average_changes_with_trim",
        file_hash(csv_avg_off) != file_hash(csv_avg_on),
        f"the 50 % trim changed the average-spectrum CSV "
        f"({csv_avg_off.stat().st_size} vs {csv_avg_on.stat().st_size} bytes)"))
    return all(checks)


def _check_spectra_originals_guard(ctx, ref):
    """(e) fix-1 guard: a spectra-only workspace must never be trimmed."""
    fixture, provenance = find_spectra_fixture(ctx.root)
    if fixture is None:
        fixture = ctx.workdir / "precomputed" / f"{SLUG}.h5"
        fixture.parent.mkdir(parents=True, exist_ok=True)
        synthesize_spectra_workspace(ref, fixture)
        provenance = f"synthesized from reference_input/{DATASET}.h5"
    ctx.artifacts.append(f"spectra-only source: {provenance}")

    checks = []
    for output_type, suffix in ((OUT_AVERAGE, "average_spectrum"),
                                (OUT_SPECTRA, "spectra")):
        off = _do_run(ctx, f"pre_off_{suffix}", fixture, output_type)
        off2 = _do_run(ctx, f"pre_off2_{suffix}", fixture, output_type)
        on = _do_run(ctx, f"pre_on_{suffix}", fixture, output_type, TRIM_50)
        csv_off = single_csv(off, suffix)
        # Determinism self-check: the byte-identity assertion below is only
        # meaningful if two identical untrimmed runs agree byte for byte.
        checks.append(ctx.check(
            f"spectra_originals_{suffix}_untrimmed_deterministic",
            file_hash(csv_off) == file_hash(single_csv(off2, suffix)),
            "two identical untrimmed runs agree byte for byte"))
        checks.append(ctx.check(
            f"spectra_originals_{suffix}_not_trimmed",
            file_hash(csv_off) == file_hash(single_csv(on, suffix)),
            f"'{output_type}' byte-identical with trimming enabled vs disabled "
            f"({provenance})"))
    return all(checks)


if __name__ == "__main__":
    sys.exit(main())
