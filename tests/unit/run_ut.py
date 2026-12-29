#!/usr/bin/env python3
"""Host runner for MeshX on-device unit tests.

Opens a serial port, sends `ut <module_id> <cmd_id> <argc> <args...>` to the
DUT production console, parses the textual verdict, and emits a JUnit XML
report that can be merged with MXCTF results.

Usage:
    python run_ut.py --port COM3 --baud 115200 --module 3 --cmd 1 --args 0
    python run_ut.py --port COM3 --suite all   # runs a predefined module/cmd matrix
"""

import argparse
import json
import sys
import time
from xml.sax.saxutils import escape

try:
    import serial
except ImportError:
    serial = None

UT_CMD_MIN_ARGS = 4
DEFAULT_BAUD = 115200
READ_TIMEOUT_S = 3.0
WRITE_TIMEOUT_S = 1.0
SERIAL_POLL_TIMEOUT_S = 0.2
DUT_SETTLE_S = 0.5

# Module IDs (from module_id.h)
MODULE_ID_COMPONENT_MESHX_NVS = 0x03
MODULE_ID_COMMON = 0x08
MODULE_ID_TXCM = 0x09
MODULE_ID_ELEMENT_ROOT = 0x0A
MODULE_ID_GROUP_ALLOCATOR = 0x17
MODULE_ID_COMPAT_MATRIX = 0x18
MODULE_ID_UVP_DISPATCHER = 0x19
MODULE_ID_SUBNET_CRC = 0x1A

# Unit test command IDs (from unit_test.h / module headers)
UT_CMD_ID_SERIAL_ROUTING = 1
UT_CMD_ID_1 = 1
UT_CMD_ID_2 = 2
UT_CMD_ID_3 = 3

# Predefined on-device unit test matrix: (module_id, cmd_id, args, expected_substring)
SUITE = [
    (MODULE_ID_COMMON, UT_CMD_ID_SERIAL_ROUTING, ["0"], None),  # Stay in console mode
    (MODULE_ID_ELEMENT_ROOT, UT_CMD_ID_1, [], None),
    (MODULE_ID_ELEMENT_ROOT, UT_CMD_ID_2, [], None),
    (MODULE_ID_ELEMENT_ROOT, UT_CMD_ID_3, [], None),
    (MODULE_ID_GROUP_ALLOCATOR, UT_CMD_ID_1, [], None),
    (MODULE_ID_GROUP_ALLOCATOR, UT_CMD_ID_2, [], None),
    (MODULE_ID_GROUP_ALLOCATOR, UT_CMD_ID_3, [], None),
    (MODULE_ID_COMPAT_MATRIX, UT_CMD_ID_1, [], None),
    (MODULE_ID_COMPAT_MATRIX, UT_CMD_ID_2, [], None),
    (MODULE_ID_COMPAT_MATRIX, UT_CMD_ID_3, [], None),
    (MODULE_ID_TXCM, UT_CMD_ID_1, [], None),
    (MODULE_ID_TXCM, UT_CMD_ID_2, [], None),
    (MODULE_ID_TXCM, UT_CMD_ID_3, [], None),
    (MODULE_ID_UVP_DISPATCHER, UT_CMD_ID_1, [], None),
    (MODULE_ID_UVP_DISPATCHER, UT_CMD_ID_2, [], None),
    (MODULE_ID_UVP_DISPATCHER, UT_CMD_ID_3, [], None),
    (MODULE_ID_SUBNET_CRC, UT_CMD_ID_1, [], None),
    (MODULE_ID_SUBNET_CRC, UT_CMD_ID_2, [], None),
    (MODULE_ID_SUBNET_CRC, UT_CMD_ID_3, [], None),
]


def build_ut_frame(module_id, cmd_id, args):
    argc = len(args)
    argv = ["ut", str(module_id), str(cmd_id), str(argc)] + [str(a) for a in args]
    return " ".join(argv) + "\r\n"


def parse_verdict(line):
    line = line.strip()
    if not line:
        return None, None
    if "UT_RESULT:" in line:
        if "status=PASS" in line:
            return "pass", line[line.index("UT_RESULT:"):]
        return "fail", line[line.index("UT_RESULT:"):]
    if "Unit Test:" in line:
        return "info", line
    if "SUCCESS" in line or "success" in line.lower():
        return "pass", line
    if "FAIL" in line or "ERROR" in line or "NOT_FOUND" in line:
        return "fail", line
    return "info", line


def open_serial_no_reset(port, baud, timeout):
    """Open serial port without asserting DTR/RTS so ESP32-C3 USB-JTAG stays running."""
    ser = serial.Serial()
    ser.port = port
    ser.baudrate = baud
    ser.timeout = timeout
    ser.write_timeout = WRITE_TIMEOUT_S
    ser.dtr = False
    ser.rts = False
    ser.open()
    return ser


def run_case(ser, module_id, cmd_id, args, timeout=READ_TIMEOUT_S):
    frame = build_ut_frame(module_id, cmd_id, args)
    try:
        ser.write(frame.encode("utf-8"))
        ser.flush()
    except Exception as exc:
        return {
            "module_id": module_id,
            "cmd_id": cmd_id,
            "args": args,
            "verdict": "fail",
            "detail": f"write failed: {exc}",
            "lines": [],
        }

    deadline = time.time() + timeout
    lines = []
    verdict = "fail"
    detail = "no response"

    while time.time() < deadline:
        if ser.in_waiting:
            try:
                raw = ser.readline()
                line = raw.decode("utf-8", errors="replace").rstrip("\r\n")
            except Exception:
                continue
            lines.append(line)
            v, detail = parse_verdict(line)
            if v in ("pass", "fail"):
                verdict = v
                break
        time.sleep(0.01)

    return {
        "module_id": module_id,
        "cmd_id": cmd_id,
        "args": args,
        "verdict": verdict,
        "detail": detail,
        "lines": lines,
    }


def write_junit(results, path):
    total = len(results)
    passed = sum(1 for r in results if r["verdict"] == "pass")
    failed = total - passed

    with open(path, "w", encoding="utf-8") as f:
        f.write('<?xml version="1.0" encoding="utf-8"?>\n')
        f.write(
            f'<testsuite name="meshx_unit_tests" tests="{total}" '
            f'passed="{passed}" failed="{failed}" time="0">\n'
        )
        for r in results:
            status = "success" if r["verdict"] == "pass" else "failure"
            f.write(
                f'  <testcase name="ut_m{r["module_id"]:02X}_c{r["cmd_id"]}" '
                f'classname="meshx.unit" time="0">\n'
            )
            if status == "failure":
                f.write(
                    f'    <failure message="{escape(str(r["detail"]))}">'
                    f"{escape(chr(10).join(r['lines']))}</failure>\n"
                )
            f.write("  </testcase>\n")
        f.write("</testsuite>\n")

    return total, passed, failed


def main():
    if serial is None:
        print("pyserial not installed: `pip install pyserial`", file=sys.stderr)
        return 2

    ap = argparse.ArgumentParser(description="MeshX on-device unit test runner")
    ap.add_argument("--port", required=True, help="Serial port, e.g. COM3 or /dev/ttyACM0")
    ap.add_argument("--baud", type=int, default=DEFAULT_BAUD, help="Baudrate")
    ap.add_argument("--module", type=lambda x: int(x, 0), help="Module ID (hex or dec)")
    ap.add_argument("--cmd", type=int, help="Command ID")
    ap.add_argument("--args", nargs="*", default=[], help="Extra args")
    ap.add_argument("--suite", action="store_true", help="Run predefined suite")
    ap.add_argument("--junit", default="artifacts/reports/unit_tests_junit.xml",
                    help="JUnit XML output path")
    opts = ap.parse_args()

    with open_serial_no_reset(opts.port, opts.baud, timeout=SERIAL_POLL_TIMEOUT_S) as ser:
        time.sleep(DUT_SETTLE_S)  # let DUT settle
        ser.reset_input_buffer()

        if opts.suite:
            cases = SUITE
        else:
            if opts.module is None or opts.cmd is None:
                ap.error("--module and --cmd required when not using --suite")
            cases = [(opts.module, opts.cmd, opts.args, None)]

        results = []
        for m, c, a, _ in cases:
            res = run_case(ser, m, c, a)
            print(f"  [ut 0x{m:02X} cmd {c}] {res['verdict'].upper()} - {res['detail']}")
            results.append(res)

    total, passed, failed = write_junit(results, opts.junit)
    print(f"Unit tests: {passed}/{total} passed, {failed} failed -> {opts.junit}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
