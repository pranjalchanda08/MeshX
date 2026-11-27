# Design — MXCTF Feature-by-Feature Certification Plan

**Module:** `MXCTF-PLAN`  
**Parent Requirements:** [requirements.md](file:///d:/MeshX/.specs/mxctf-feature-testing/requirements.md)  
**Firmware MXCP Contract:** [meshx_mxcp.h](file:///d:/MeshX/main/component/meshx/ble_mesh/common/inc/meshx_mxcp.h), [meshx_mxcp.c](file:///d:/MeshX/main/component/meshx/ble_mesh/common/src/meshx_mxcp.c)  
**MXCTF Driver & Runner:** [dut_mxcp_driver.py](file:///D:/MXCTF/capi/port/target/dut_mxcp_driver.py), [mxcp_codec.py](file:///D:/MXCTF/capi/port/target/mxcp_codec.py), [run_cert.py](file:///D:/MXCTF/capi/run_cert.py)

---

## 1. Testbed Architecture

MXCTF runs on a single Windows host driving DUTs over USB-UART/USB-Serial-JTAG using MXCP binary frames (`SOF 0xAA 0x55 | Len | MsgType | Seq | Payload | CRC16`), with optional OTA verification via an nRF52840 dongle (`SNIFFER_0`).

```mermaid
flowchart LR
    Runner["MXCTF Runner (D:\MXCTF\capi\run_cert.py)"] --> Agents["Local UCC TCP Agents (:8801..880N, :8890)"]
    Agents -- "MXCP Binary Frames" --> DUT0["DUT_0 (COMx)"]
    Agents -- "MXCP Binary Frames" --> DUT1["DUT_1 (COMy)"]
    Agents -. "Optional Sniffer" .-> Sniffer["SNIFFER_0 (nRF52840)"]
    DUT0 <-- "2.4 GHz BLE Mesh OTA" --> DUT1
```

### Firmware Build Profile for MXCTF
Per project build rules (`cleanbuild.md`):
- Windows environment setup: `.\tools\scripts\env D:\esp\v5.4.4\esp-idf\export.bat` (never WSL).
- Incremental build: `python tools\scripts\meshx.py -b -B <bsp> -N all_in_one -DCONFIG_ENABLE_UNIT_TEST=1`
- `CONFIG_ENABLE_UNIT_TEST=1` enables the `ut` shell command (`ut 8 1 1 1`) used by `dut_mxcp_driver.py` (`shift_mxcp_to_logging_channel: true`) to route MXCP over USB-Serial-JTAG.

---

## 2. Gap Analysis: Existing MXCTF Cases vs. Current Firmware (`rel/v0.7`)

An audit of `D:\MXCTF\capi\cases\` against `d:\MeshX` on `rel/v0.7` identified concrete alignment items to verify/fix during execution:

| Area | Existing MXCTF Case / Driver | Current Firmware Reality | Resolution in Plan |
|------|------------------------------|--------------------------|--------------------|
| **CID / UUID** | `MX-CERT-PROV-COMM-001.json` expects `cid: "0x02E5"` and hardcoded `uuid: "02E5AABB..."`; `MX-CERT-PROV-LOCAL-001.json` has `uuid: "79081041F6DAB734"`. | `meshx_config_internal.h` defines `CONFIG_CID_ID 0x7908`, `CONFIG_PID_ID 0x4`. Dynamic UUID is device-specific. | Update/parameterize test cases or add dynamic UUID capture/matching (`dev_get_info` -> `prov_provision_node`) and align expected `cid`/`pid`. |
| **Provisioner Agent** | `MX-CERT-PROV-COMM-001.json` and `MX-CERT-NODE-RESET-001.json` target `PROVISIONER_0`, whereas `testbed_topology.json` currently defines `DUT_0`, `DUT_1`, `SNIFFER_0`. | Firmware keeps `CONFIG_BLE_MESH_PROVISIONER=n` and uses ZGB anchor self-provisioning (`0x39`) + Case-1 absorption (`meshx_zgb_absorb_case1_target`) or external BlueZ/embedded provisioner. | Support two test tracks: (a) **Sniffer-less / 2-DUT ZGB Track** (`DUT_0` + `DUT_1` with `0x39` + absorption), and (b) **External Provisioner + Sniffer Track** when `PROVISIONER_0` / `SNIFFER_0` are attached. |
| **Local vs. OTA Element Actuation** | `MX-CERT-ELEM-ACTUATE-001.json` calls `el_set_state` (`0x10`) and `el_get_state` (waits for async `el_state_changed` event), not `MXCP_CMD_GET_ELEMENT_STATE` (`0x04`). | `MXCP_CMD_EL_SEND` (`0x10`) emits `MXCP_EVT_EL_DATA_TX_NOTIFY` (`0x91`); `MXCP_EVT_EL_DATA_RX_NOTIFY` (`0x90`) fires on element RX. | Verify whether `el_set_state` on `DUT_0` triggers `el_state_changed` locally or only on the receiving element; add explicit `dev_get_composition` + `el_get_state` + unicast `DUT_0 -> DUT_1` case. |
| **Multicast Group Case** | `MX-CERT-GROUP-MULTICAST-001.json` assumes `DUT_0` and `DUT_1` are already provisioned and `DUT_1` is subscribed to `0xC001`. | Freshly booted/reset nodes are unprovisioned. | Add a setup/precondition phase (or composite suite) that provisions `DUT_0` + `DUT_1` before running `ElemComm` cases. |

---

## 3. Feature 1 (`Prov`) — Test Matrix

| Case ID | File (`D:\MXCTF\capi\cases\prov\`) | Topology | Sniffer Req? | Covers |
|---------|------------------------------------|----------|--------------|--------|
| `MX-CERT-PROV-LOCAL-001` | Existing (audit CID/UUID) | 1 DUT (+ Sniffer opt) | Optional (split no-sniffer variant if needed) | `PROV-001`, `PROV-002`, `PROV-003` |
| `MX-CERT-ZGB-CASE1-001` | Existing | 1 DUT (+ Sniffer opt) | Optional | `PROV-001`, `PROV-003`, `PROV-008` |
| `MX-CERT-ZGB-CASE2-001` | Existing | 1 DUT (+ Sniffer opt) | Optional | `PROV-005` |
| `MX-CERT-ZGB-CASE2-002` | **New** (from `zgb_protocol_handoff.md`) | 1 DUT + Provisioner | Yes / Provisioner | `PROV-005`, `PROV-007` (External priority guard) |
| `MX-CERT-ZGB-CASE3-001` | Existing | 2 DUTs (`DUT_0`, `DUT_1`) | Optional | `PROV-006` |
| `MX-CERT-PROV-COMM-001` | Existing (fix dynamic UUID/CID) | 1 DUT + Provisioner + Sniffer | Yes | `PROV-007` |
| `MX-CERT-NODE-RESET-001` | Existing | 1 DUT (+ Provisioner) | No | `PROV-009` |

---

## 4. Feature 2 (`ElemComm`) — Test Matrix

| Case ID | File (`D:\MXCTF\capi\cases\elem\` or `mesh\`) | Topology | Covers |
|---------|-----------------------------------------------|----------|--------|
| `MX-CERT-DEV-INFO-001` | Existing (`dev/`) | 1 DUT | `PRE-003` |
| `MX-CERT-ELEM-ACTUATE-001` | Existing (`elem/`) | 1 DUT | `ELEM-001`, `ELEM-002` |
| `MX-CERT-ELEM-UNICAST-001` | **New** (`elem/`) | 2 Provisioned DUTs (`DUT_0` Switch -> `DUT_1` Relay) | `ELEM-003`, `ELEM-004`, `ELEM-005` |
| `MX-CERT-GROUP-MULTICAST-001` | Existing (`mesh/`) | 2+ Provisioned DUTs (`0xC001`) | `ELEM-006` |
| `MX-CERT-RELAY-HOP-001` | Existing (`mesh/`) | 3 Provisioned DUTs (or SDVT isolated) | `ELEM-007` |

---

## 5. Execution Workflow Per Feature

For each feature phase:
1. **Verify Firmware & MXCP Contract**: Confirm opcodes/payloads in `meshx_mxcp.c` match `mxcp_codec.py` and `wire_schemas.py`.
2. **Build & Flash**: Build `all_in_one` with `CONFIG_ENABLE_UNIT_TEST=1` and flash connected DUTs.
3. **Run Baseline Smoke**: Execute `dev_get_info` + `prov_get_state` on all connected DUTs.
4. **Execute Feature Cases**: Run `python D:\MXCTF\capi\run_cert.py --start-local-bed --topology <cfg> --case <case.json>`.
5. **Triage & Fix**: Any firmware bug discovered is fixed on `test/mxctf` with minimal scope; any test-case schema/driver mismatch is fixed in `D:\MXCTF`.
6. **Record Verdict**: Update `tasks.md` with pass/fail evidence and commit.
