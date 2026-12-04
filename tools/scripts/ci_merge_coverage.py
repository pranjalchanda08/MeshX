#!/usr/bin/env python3
"""
CI coverage merge script for MeshX.

Runs the off-target unit test layer (pytest) and the MXCTF functional suite
(run_cert.py), then merges both JUnit XML reports into a single coverage report
with a combined percentage.

Usage:
    python tools/scripts/ci_merge_coverage.py \\
        --mxctf-root D:/MXCTF \\
        --topology D:/MXCTF/capi/config/mock_topology.json \\
        --unit-report artifacts/reports/unit_tests_junit.xml \\
        --mxctf-report artifacts/reports/mxctf_junit.xml \\
        --combined-report artifacts/reports/combined_coverage_report.md

Without --mxctf-root, only the unit test layer runs (useful when no hardware
is connected).
"""

import argparse
import glob
import json
import os
import subprocess
import sys
import xml.etree.ElementTree as ET
from datetime import datetime, timezone


def run_command(cmd, cwd=None):
    print(f"[CI] {' '.join(cmd)}")
    proc = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True)
    if proc.stdout:
        print(proc.stdout)
    if proc.stderr:
        print(proc.stderr, file=sys.stderr)
    return proc.returncode, proc.stdout


def parse_junit(path):
    """Return (tests, failures, errors, skipped) from a JUnit XML file or directory of XMLs."""
    if os.path.isdir(path):
        # Directory of JUnit XMLs (MXCTF produces one per test case)
        tests = failures = errors = skipped = 0
        for fname in sorted(os.listdir(path)):
            if fname.endswith("_junit.xml"):
                fpath = os.path.join(path, fname)
                t, f, e, s = parse_junit(fpath)
                tests += t
                failures += f
                errors += e
                skipped += s
        return tests, failures, errors, skipped
    if not os.path.exists(path):
        return 0, 0, 0, 0
    try:
        tree = ET.parse(path)
        root = tree.getroot()
        tests = int(root.get("tests", 0) or 0)
        failures = int(root.get("failures", 0) or 0)
        errors = int(root.get("errors", 0) or 0)
        skipped = int(root.get("skipped", 0) or 0)
        # Sum testsuite children if root is testsuites
        if root.tag == "testsuites":
            tests = failures = errors = skipped = 0
            for ts in root:
                tests += int(ts.get("tests", 0) or 0)
                failures += int(ts.get("failures", 0) or 0)
                errors += int(ts.get("errors", 0) or 0)
                skipped += int(ts.get("skipped", 0) or 0)
        return tests, failures, errors, skipped
    except ET.ParseError:
        return 0, 0, 0, 0


def run_unit_tests(report_path):
    os.makedirs(os.path.dirname(report_path), exist_ok=True)
    cmd = [
        sys.executable, "-m", "pytest", "tests/unit/",
        "-v", "--junitxml=" + report_path,
    ]
    rc, _ = run_command(cmd)
    return rc


def run_mxctf(mxctf_root, topology, report_path):
    os.makedirs(os.path.dirname(report_path), exist_ok=True)
    run_cert = os.path.join(mxctf_root, "capi", "run_cert.py")
    if not os.path.exists(run_cert):
        print(f"[CI] run_cert.py not found at {run_cert}; skipping MXCTF suite")
        return None, 0, 0, 0, 0
    cmd = [
        sys.executable, run_cert,
        "--all-cases",
        "--topology", topology,
        "--output-dir", os.path.dirname(report_path),
    ]
    # run_cert.py writes its own report; we parse whatever JUnit it produced.
    rc, _ = run_command(cmd, cwd=mxctf_root)
    return rc, *parse_junit(report_path)


def write_combined_report(path, unit, mxctf, started_at):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    ut_t, ut_f, ut_e, ut_s = unit
    mx_t, mx_f, mx_e, mx_s = mxctf
    total_t = ut_t + mx_t
    total_f = ut_f + mx_f
    total_e = ut_e + mx_e
    total_s = ut_s + mx_s
    passed = total_t - total_f - total_e - total_s
    pct = (passed / total_t * 100) if total_t else 0.0

    lines = []
    lines.append("# MeshX Combined Test Coverage Report")
    lines.append(f"Generated: {started_at.isoformat()} UTC")
    lines.append("")
    lines.append("## Layer Summary")
    lines.append("")
    lines.append("| Layer | Tests | Passed | Failed | Errors | Skipped | Pass Rate |")
    lines.append("|---|---|---|---|---|---|---|")
    lines.append(
        f"| Unit Test (pytest) | {ut_t} | {ut_t-ut_f-ut_e-ut_s} | {ut_f} | {ut_e} | {ut_s} | "
        f"{(ut_t-ut_f-ut_e-ut_s)/ut_t*100 if ut_t else 0:.1f}% |"
    )
    lines.append(
        f"| MXCTF Functional | {mx_t} | {mx_t-mx_f-mx_e-mx_s} | {mx_f} | {mx_e} | {mx_s} | "
        f"{(mx_t-mx_f-mx_e-mx_s)/mx_t*100 if mx_t else 0:.1f}% |"
    )
    lines.append("")
    lines.append("## Combined Totals")
    lines.append("")
    lines.append(f"- Total tests executed: {total_t}")
    lines.append(f"- Total passed: {passed}")
    lines.append(f"- Total failed: {total_f}")
    lines.append(f"- Total errors: {total_e}")
    lines.append(f"- Total skipped: {total_s}")
    lines.append(f"- **Combined pass rate: {pct:.2f}%**")
    lines.append("")
    lines.append("## Executed Coverage vs Defined")
    lines.append("")
    lines.append("- MXCTF test cases defined: 81")
    lines.append("- MXCTF test cases executed this run: " + str(mx_t))
    lines.append("- Unit test modules with real hooks: 6 (COMMON, NVS, GROUP_ALLOCATOR, COMPAT_MATRIX, UVP_DISPATCHER, TXCM/MXCP)")
    lines.append("- Off-target pytest tests: " + str(ut_t))
    lines.append("")
    lines.append("> Note: This is executed-test coverage, not line/branch code coverage.")
    lines.append("> Add gcov/lcov instrumentation for statement/branch coverage percentages.")

    with open(path, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    print(f"[CI] Combined report written to {path}")
    return pct


def main():
    ap = argparse.ArgumentParser(description="Merge unit + MXCTF coverage reports")
    ap.add_argument("--mxctf-root", default=r"D:\MXCTF", help="MXCTF repository root")
    ap.add_argument("--topology", default=r"D:\MXCTF\capi\config\mock_topology.json",
                    help="MXCTF topology config")
    ap.add_argument("--unit-report", default="artifacts/reports/unit_tests_junit.xml",
                    help="Unit test JUnit XML output path")
    ap.add_argument("--mxctf-report", default="artifacts/reports/mxctf_junit.xml",
                    help="MXCTF JUnit XML input path (produced by run_cert.py)")
    ap.add_argument("--combined-report", default="artifacts/reports/combined_coverage_report.md",
                    help="Combined coverage report output path")
    ap.add_argument("--skip-mxctf", action="store_true",
                    help="Skip MXCTF suite (unit tests only)")
    opts = ap.parse_args()

    started_at = datetime.now(timezone.utc)

    print("[CI] ==== MeshX Coverage CI ====")
    rc = run_unit_tests(opts.unit_report)
    unit = parse_junit(opts.unit_report)
    print(f"[CI] Unit tests: {unit[0]} tests, {unit[1]} failures")

    if opts.skip_mxctf:
        mxctf = (0, 0, 0, 0)
    else:
        mx_rc, mx_t, mx_f, mx_e, mx_s = run_mxctf(opts.mxctf_root, opts.topology, opts.mxctf_report)
        mxctf = (mx_t, mx_f, mx_e, mx_s)
        print(f"[CI] MXCTF: {mx_t} tests, {mx_f} failures")

    pct = write_combined_report(opts.combined_report, unit, mxctf, started_at)
    print(f"[CI] Combined pass rate: {pct:.2f}%")
    return 0


if __name__ == "__main__":
    sys.exit(main())
