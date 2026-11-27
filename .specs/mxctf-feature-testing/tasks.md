# Tasks — MXCTF Feature-by-Feature Certification Plan

**Module:** `MXCTF-PLAN`  
**Branch:** `test/mxctf`  
**Specs:** [requirements.md](file:///d:/MeshX/.specs/mxctf-feature-testing/requirements.md), [design.md](file:///d:/MeshX/.specs/mxctf-feature-testing/design.md)

---

## Phase 0 — Environment, Hardware & Smoke Verification

- [ ] **MXT-001** Confirm target hardware & COM ports: identify connected ESP/Zephyr boards (`Get-CimInstance Win32_SerialPort`), nRF52840 sniffer (if any), and target BSP (`weact_c3`, `xiao_c3`, `esp32_devkitC`, etc.).
- [ ] **MXT-002** Build `all_in_one` firmware on `test/mxctf` with `CONFIG_ENABLE_UNIT_TEST=1` using `tools/scripts/meshx.py -b` after `.\tools\scripts\env D:\esp\v5.4.4\esp-idf\export.bat`.
- [ ] **MXT-003** Flash connected DUTs (`meshx.py -F -P <ports>`) and update `D:\MXCTF\capi\config\testbed_topology.json` (or create an active `testbed_active.json`) with exact `COMx` ports.
- [ ] **MXT-004** Run `MX-CERT-DEV-INFO-001.json` via `D:\MXCTF\capi\run_cert.py --start-local-bed` to verify MXCP framing, `ut 8 1 1 1` channel shift, and `dev_get_info` (`cid`, `pid`, `uuid`).

---

## Phase 1 — Feature 1: Provisioning (`Prov`)

- [ ] **MXT-101** Audit & align `D:\MXCTF\capi\cases\prov\` cases against `rel/v0.7` firmware (`CONFIG_CID_ID 0x7908`, `CONFIG_PID_ID 0x4`, dynamic UUIDs, and no-sniffer vs sniffer-enabled variants).
- [ ] **MXT-102** Run & verify **Local Beaconing & TTL Kill-Switch**: `MX-CERT-PROV-LOCAL-001` + `MX-CERT-ZGB-CASE1-001` (`PROV-001`, `PROV-002`, `PROV-003`).
- [ ] **MXT-103** Run & verify **Pre-State Guard** on provisioned node (`PROV-004`).
- [ ] **MXT-104** Run & verify **ZGB Single-Anchor Self-Provisioning (`0x0001`)**: `MX-CERT-ZGB-CASE2-001` (`PROV-005`), including reboot NVS persistence check.
- [ ] **MXT-105** Run & verify **ZGB Multi-Anchor min-UUID Election**: `MX-CERT-ZGB-CASE3-001` across `DUT_0` and `DUT_1` (`PROV-006`).
- [ ] **MXT-106** Run & verify **External Commissioning / Absorption** (`MX-CERT-PROV-COMM-001` and/or `MX-CERT-ZGB-CASE2-002`, `PROV-007`, `PROV-008`).
- [ ] **MXT-107** Run & verify **Node Reset & Clean Decommissioning**: `MX-CERT-NODE-RESET-001` (`PROV-009`).
- [ ] **MXT-108** Fix any firmware or MXCTF driver bugs uncovered in Phase 1 and re-verify all `Prov` cases pass.

---

## Phase 2 — Feature 2: Elements Communications (`ElemComm`)

- [ ] **MXT-201** Audit `MXCP_CMD_GET_COMPOSITION` (`0x03`), `MXCP_CMD_GET_ELEMENT_STATE` (`0x04`), `MXCP_CMD_EL_SEND` (`0x10`), `MXCP_CMD_BIND_ELEMENTS` (`0x71`), `MXCP_CMD_UNBIND_ELEMENTS` (`0x72`) against `dut_mxcp_driver.py` and `wire_schemas.py`.
- [ ] **MXT-202** Run & verify **Composition & Local Element Actuation**: `MX-CERT-ELEM-ACTUATE-001` (`ELEM-001`, `ELEM-002`).
- [ ] **MXT-203** Author & run **`MX-CERT-ELEM-UNICAST-001`**: 2-node unicast bind (`el_bind`), `el_set_state` on `DUT_0` -> `el_get_state` on `DUT_1`, `link_table_get`, and `el_unbind` (`ELEM-003`, `ELEM-004`, `ELEM-005`).
- [ ] **MXT-204** Run & verify **1:N Multicast Group Communication (`0xC001`)**: `MX-CERT-GROUP-MULTICAST-001` (`ELEM-006`).
- [ ] **MXT-205** Run & verify **Multi-Hop Relay Element Communication** (with 3rd DUT or SDVT link attenuation): `MX-CERT-RELAY-HOP-001` (`ELEM-007`).
- [ ] **MXT-206** Fix any firmware or MXCTF driver bugs uncovered in Phase 2 and re-verify all `ElemComm` cases pass.

---

## Phase 3+ — Upcoming Feature Queue (Backlog)

- **Feature 3:** Autonomous Element Pairing (`pairing/` — discovery, handshake, teardown, unpair, composition)
- **Feature 4:** Mesh Core & Security (`sec_kr/` — 3-phase key rotation, overlap, recovery)
- **Feature 5:** UVP Remote Provisioning, Redundancy & Node Replacement (`uvp/`, `topo/`)
- **Feature 6:** Island Subnet Coexistence (`subnet/`) & PKI (`pki/`)
