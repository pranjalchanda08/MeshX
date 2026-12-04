# MeshX Unit Test Layer

Companion to MXCTF functional certification. Runs hermetic unit tests on-host
and against the device `ut` console, with no sniffer or topology hardware required.

## Directory layout

```
tests/unit/
  run_ut.py          # host runner: opens serial, sends `ut <module> <cmd>`, parses verdict, emits JUnit XML
  conftest.py        # pytest fixtures (serial port, baud)
  test_bitmap.py     # off-target pytest: sparse bitmap allocator logic
  test_nvs.py        # off-target pytest: NVS debounce / atomic pre-commit logic
  test_*.py          # add one file per module
```

## Relationship to MXCTF

- MXCTF (`D:\MXCTF\capi\run_cert.py`) = functional/certification over MXCP + UART + sniffer PCAP.
- This layer = unit tests. Fast, hardware-free, gating CI before MXCTF runs.

MXCTF stays unchanged except one optional CAPI command `ut_exec` (see `protocol.py`) so MXCTF can gate on device `ut` results without owning the unit suite.

## Run

Off-target (no device):
```
python -m pytest tests/unit/
```

On-device (requires a DUT on a serial port):
```
python tests/unit/run_ut.py --port COM3 --baud 115200 --module 3 --cmd 1
```

## CI order

1. `pytest tests/unit/` (unit gate)
2. `python D:\MXCTF\capi\run_cert.py --suite full` (MXCTF functional gate)
3. Merge JUnit XMLs into one coverage report
