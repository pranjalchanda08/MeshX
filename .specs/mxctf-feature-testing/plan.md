# MXCTF Feature-by-Feature Testing Specification & Plan

**Branch:** `test/mxctf` (branched from `rel/v0.7`)
**Target Framework:** MeshX Certification Test Framework (`D:\MXCTF`)
**Firmware Repo:** `D:\MeshX`
**Initial Scope:**
1. **Feature 1 — Provisioning (`prov`)**
2. **Feature 2 — Elements Communications (`elem` / `mesh` / `pairing`)**

*(Subsequent features — Relay/Multi-hop, Key Rotation, Redundancy/Failover, Island Subnet Bridging, PKI — will be added as Phase 3+ once Features 1 and 2 pass hardware-in-the-loop verification.)*

---

## 1. Testbed & Execution Architecture

### 1.1 Build & Flash Baseline (Firmware)
- **Environment (Windows):** `.\tools\scripts\env D:\esp\v5.4.4\esp-idf\export.bat`
- **Build Command:** `python tools/scripts/meshx.py -b -B <bsp> -N all_in_one -D CONFIG_ENABLE_UNIT_TEST=1` (e.g., `weact_c3` or `esp32_devkitC`)
- **Single-Binary Constraint:** `CONFIG_BLE_MESH_PROVISIONER=n`, `CONFIG_BLE_MESH_PROV=y`
- **MXCP Transport:** Binary MXCP frames over USB-UART / USB-Serial-JTAG (`shift_mxcp_to_logging_channel: true`, 921600 baud in `D:\MXCTF\capi\config\testbed_topology.json`).

### 1.2 MXCTF Execution Entrypoint
```bat
cd D:\MXCTF
python capi\run_cert.py --start-local-bed --topology capi\config\testbed_topology.json --case <case.json>
```
- **Hardware Minimum for Features 1 & 2:**
  - `DUT_0` (Anchor / Client / Provisionee)
  - `DUT_1` (Peer Anchor / Server / Relay)
  - `SNIFFER_0` (nRF52840 Dongle on Channels 37, 38, 39) — optional for wire-only smoke tests, required for OTA conformance.
  - Optional `PROVISIONER_0` (`bluez_driver` or `embedded_uart_driver`) for external SIG Provisioner tests.

### 1.3 Basic Hooks Audit & Pre-Flight Fixes

Before executing any live test cases, the basic firmware (`d:\MeshX`) and MXCTF (`D:\MXCTF`) hooks were audited:

#### Verified Working Hooks (Firmware ↔ MXCTF)
| Hook / Opcode | Firmware (`d:\MeshX`) | MXCTF (`D:\MXCTF`) | Status |
|---|---|---|---|
| `MXCP_CMD_PROV_ENABLE` (`0x0B`) | `mxcp_cmd_fn_prov_enable()` + `s_prov_beacon_timer` TTL + `meshx_plat_prov_enable()` (ESP & Zephyr) | `dut_mxcp_driver.prov_enable()` → `prov_state_ind` | **OK** |
| `MXCP_CMD_PROV_DISABLE` (`0x0C`) | `mxcp_cmd_fn_prov_disable()` + `meshx_plat_prov_disable()` (ESP & Zephyr) | `dut_mxcp_driver.prov_disable()` → `prov_state_ind` | **OK** |
| `MXCP_CMD_PROV_GET_STATE` (`0x0D`) | `mxcp_cmd_fn_prov_get_state()` (incl. ZGB `COMMISSIONING`/`SUPPRESSED`) | `dut_mxcp_driver.prov_get_state()` → `prov_state_ind` | **OK** |
| `MXCP_CMD_PROV_SET_NAME` (`0x0E`) | `mxcp_cmd_fn_prov_set_name()` → `meshx_plat_prov_set_device_name()` (ESP & Zephyr) | `dut_mxcp_driver.prov_set_name()` | **OK** |
| `MXCP_CMD_PROV_AUTH_INPUT` (`0x0F`) | `mxcp_cmd_fn_prov_auth_input()` → `meshx_plat_prov_input_number/string()` (ESP & Zephyr) | `dut_mxcp_driver.prov_auth_input()` | **OK** |
| `MXCP_EVT_PROV_STATE_IND` (`0x8C`) | `mxcp_evt_prov_state_ind_t` (`<BHH`: `state`, `unicast_addr`, `net_idx`) | `dut_mxcp_driver._handle_frame()` unpacks `<BHH` | **OK** |
| `MXCP_CMD_BOOTSTRAP_COMMISSION` (`0x39`) / `ABORT` (`0x3A`) | `mxcp_cmd_fn_bootstrap_commission()` / `abort()` | `dut_mxcp_driver.prov_bootstrap_commission()` | **OK** |
| `MXCP_CMD_BIND_ELEMENTS` (`0x71`) / `UNBIND` (`0x72`) | `mxcp_cmd_fn_bind_elements()` / `unbind()` → `MXCP_EVT_BIND/UNBIND_STATUS` | `dut_mxcp_driver.el_bind()` / `el_unbind()` | **OK** |

#### Hook Mismatches & Gaps Requiring Pre-Flight Fixes
1. **CRITICAL — `el_set_state` (`MXCP_CMD_EL_SEND` `0x10`) Wire Struct Mismatch:**
   - **Firmware** ([meshx_mxcp.h:267](file:///d:/MeshX/main/component/meshx/ble_mesh/common/inc/meshx_mxcp.h#L267), [meshx_mxcp.c:1822-1838](file:///d:/MeshX/main/component/meshx/ble_mesh/common/src/meshx_mxcp.c#L1822-L1838)): Expects `mxcp_cmd_el_send_t` (`meshx_data_msg_hdr_t` = **8 bytes** `<HHHH`: `element_id`, `element_type`, `func_id`, `msg_len`) followed by `msg_len` payload bytes; rejects payloads `< 8` bytes with `MESHX_INVALID_ARG`.
   - **MXCTF** ([wire_schemas.py:431-437](file:///D:/MXCTF/capi/port/target/wire_schemas.py#L431-L437)): Currently packs `<BBHH` (6 bytes total).
   - **Fix:** Update `el_set_state` in `D:\MXCTF\capi\port\target\wire_schemas.py` to pack the 8-byte `<HHHH` header + payload bytes.
2. **CRITICAL — `MXCP_EVT_EL_DATA_RX_NOTIFY` (`0x90`) Unpack Mismatch:**
   - **Firmware** ([meshx_api.c:133-152](file:///d:/MeshX/main/component/meshx/ble_mesh/common/src/meshx_api.c#L133-L152)): Emits `meshx_data_msg_hdr_t` (**8 bytes** `<HHHH`) + `msg_len` payload bytes.
   - **MXCTF** ([dut_mxcp_driver.py:490-500](file:///D:/MXCTF/capi/port/target/dut_mxcp_driver.py#L490-L500)): Currently unpacks `<BHH` (5 bytes).
   - **Fix:** Update `dut_mxcp_driver.py:_handle_frame()` to unpack `<HHHH` (8-byte header) + `msg_len` payload bytes.
3. **Missing Async Event Handlers in `dut_mxcp_driver.py`:**
   - `MXCP_EVT_PROV_COMP` (`0x81`) and `MXCP_EVT_PROV_FAILED` (`0x82`) are emitted by firmware (`meshx_prov_srv.cpp`, `meshx_zgb.c`), but not yet handled in `dut_mxcp_driver.py:_handle_frame()`.
   - **Fix:** Add `MXCP_EVT_PROV_COMP` (`<H` unicast_addr) and `MXCP_EVT_PROV_FAILED` (`<B` reason) handlers to `dut_mxcp_driver.py`.
4. **Build Flag for MXCP over USB-Serial-JTAG:**
   - `CONFIG_ENABLE_UNIT_TEST` defaults to `0` in [meshx_config_internal.h:71-73](file:///d:/MeshX/main/component/meshx/inc/meshx_config_internal.h#L71-L73). Build with `-DCONFIG_ENABLE_UNIT_TEST=1` so `ut 8 1 1 1` / `shift_mxcp_to_logging_channel` works.
5. **Provisioner & CID/UUID Alignment (`MX-CERT-PROV-COMM-001`):**
   - `MX-CERT-PROV-COMM-001.json` hardcodes `cid: "0x02E5"` and a static UUID, whereas firmware defaults to `CONFIG_CID_ID=0x7908`, `CONFIG_PID_ID=0x4`, and requires `PROVISIONER_0` (`bluez_driver` or `embedded_uart_driver`) in `testbed_topology.json` (or ZGB Case 2 absorption).

---

## 2. Feature 1: Provisioning (`prov`) Test Specification

### 2.1 Firmware & MXCP Contract Under Test
| Opcode | Name | Firmware Handler (`meshx_mxcp.c`) | Expected Event |
|---|---|---|---|
| `0x0B` | `MXCP_CMD_PROV_ENABLE` | `mxcp_cmd_fn_prov_enable` | `MXCP_EVT_PROV_STATE_IND` (`0x8C`) |
| `0x0C` | `MXCP_CMD_PROV_DISABLE` | `mxcp_cmd_fn_prov_disable` | `MXCP_EVT_PROV_STATE_IND` (`0x8C`) |
| `0x0D` | `MXCP_CMD_PROV_GET_STATE` | `mxcp_cmd_fn_prov_get_state` | `MXCP_EVT_PROV_STATE_IND` (`0x8C`) |
| `0x0E` | `MXCP_CMD_PROV_SET_NAME` | `mxcp_cmd_fn_prov_set_name` | `MXCP_EVT_NONE` |
| `0x0F` | `MXCP_CMD_PROV_AUTH_INPUT` | `mxcp_cmd_fn_prov_auth_input` | `MXCP_EVT_NONE` |
| `0x39` | `MXCP_CMD_BOOTSTRAP_COMMISSION` | `mxcp_cmd_fn_bootstrap_commission` | `MXCP_EVT_PROV_STATE_IND` (`0x8C`, state `0x04`) |
| `0x3A` | `MXCP_CMD_BOOTSTRAP_ABORT` | `mxcp_cmd_fn_bootstrap_abort` | `MXCP_EVT_PROV_STATE_IND` (`0x8C`, state `0x00`) |
| `0x02` | `MXCP_CMD_NODE_RESET` | `mxcp_cmd_fn_node_reset` | `MXCP_EVT_NODE_RESET_IND` (`0x88`) |

### 2.2 Test Matrix — Feature 1 (`prov`)

| Order | Test ID | Scope & Objective | Topology | Existing Asset / Gap Status |
|---|---|---|---|---|
| **P1** | `MX-CERT-PROV-LOCAL-001` | Local `prov_set_name`, `prov_enable` (PB-ADV), OTA unprovisioned beacon capture, `prov_get_state`, `prov_disable`, and RF silence verification. | `DUT_0` + `SNIFFER_0` | **Exists** in `D:\MXCTF\capi\cases\prov\MX-CERT-PROV-LOCAL-001.json`. Verify UUID filter matches DUT `dev_get_info` (`CONFIG_CID_ID=0x7908` vs hardcoded `79081041F6DAB734`). |
| **P2** | `MX-CERT-ZGB-CASE1-001` | Passive boot gating (no beacon before `prov_enable`), 5s TTL auto-kill-switch (`BEACONING -> UNPROVISIONED`), sniffer UUID verification. | `DUT_0` + `SNIFFER_0` | **Exists** in `D:\MXCTF\capi\cases\prov\MX-CERT-ZGB-CASE1-001.json`. Note: UUID prefix in step 4 (`4D4553482D58`) vs ZGB handoff (`02E5` / `7908`) must be reconciled against live `dev_get_info`. |
| **P3** | `MX-CERT-PROV-GUARD-001` | Pre-state guard & bearer mask coverage: `prov_enable` with PB-GATT (`bearer_mask=2`) and dual (`bearer_mask=3`), plus rejecting `prov_enable` when already `PROVISIONED` (`MESHX_INVALID_STATE`). | `DUT_0` | **New** case to add to `D:\MXCTF\capi\cases\prov\`. |
| **P4** | `MX-CERT-ZGB-CASE2-001` | Single-anchor ZGB self-provisioning: `prov_bootstrap_commission` (`0x39`), Arbitration Beacon (`flags=0x03`), 10s `T_listen`, atomic commit as Master `0x0001`, post-commit beacon gating, and NVS reboot persistence. | `DUT_0` + `SNIFFER_0` | **Exists** in `D:\MXCTF\capi\cases\prov\MX-CERT-ZGB-CASE2-001.json`. Add post-reboot `dev_reset` + `prov_get_state` persistence check. |
| **P5** | `MX-CERT-ZGB-CASE3-001` | Dual-anchor `min(UUID)` election: simultaneous `0x39` on `DUT_0` & `DUT_1`; higher-UUID node transitions to `SUPPRESSED` (`0x05`), lower-UUID node commits `0x0001`. | `DUT_0`, `DUT_1`, `SNIFFER_0` | **Exists** in `D:\MXCTF\capi\cases\prov\MX-CERT-ZGB-CASE3-001.json`. |
| **P6** | `MX-CERT-PROV-COMM-001` | External provisioner PB-ADV commissioning, `prov_appkey_add`, `prov_model_bind`, `prov_model_sub_add`. | `DUT_0`, `PROVISIONER_0`, `SNIFFER_0` | **Exists** in `D:\MXCTF\capi\cases\prov\MX-CERT-PROV-COMM-001.json`. **Fix needed:** replace hardcoded `cid: "0x02E5"` / `uuid: "02E5AABB..."` with dynamic DUT UUID from `dev_get_info`. |
| **P7** | `MX-CERT-NODE-RESET-001` | Config Node Reset / `dev_reset`, return to `UNPROVISIONED`, and clean link table verification. | `DUT_0`, `PROVISIONER_0` | **Exists** in `D:\MXCTF\capi\cases\prov\MX-CERT-NODE-RESET-001.json`. |

### 2.3 Feature 1 Exit Criteria
1. All P1–P5 cases pass on physical `DUT_0` / `DUT_1` + `SNIFFER_0` without manual intervention.
2. `prov_get_state` accurately reflects `UNPROVISIONED`, `BEACONING`, `COMMISSIONING`, `SUPPRESSED`, and `PROVISIONED` across reboots.
3. Any CID/UUID/schema mismatches between `meshx_config_internal.h` (`0x7908`) and MXCTF case JSONs are resolved.

---

## 3. Feature 2: Elements Communications (`elem` / `mesh` / `pairing`) Test Specification

### 3.1 Firmware & MXCP Contract Under Test
| Opcode | Name | Firmware Handler (`meshx_mxcp.c`) | Expected Event |
|---|---|---|---|
| `0x03` | `MXCP_CMD_GET_COMPOSITION` | `mxcp_cmd_fn_get_composition` | `MXCP_EVT_COMPOSITION_RSP` (`0x86`) |
| `0x04` | `MXCP_CMD_GET_ELEMENT_STATE` | `mxcp_cmd_fn_get_element_state` | `MXCP_EVT_ELEMENT_STATE_RSP` (`0x87`) |
| `0x06` | `MXCP_CMD_SET_COMPOSITION` | `mxcp_cmd_fn_set_composition` | `MXCP_EVT_SET_COMPOSITION_RSP` (`0x8B`) |
| `0x10` | `MXCP_CMD_EL_SEND` | `mxcp_cmd_fn_el_send` | `MXCP_EVT_EL_DATA_TX_NOTIFY` (`0x91`) / `RX_NOTIFY` (`0x90`) |
| `0x70` | `MXCP_CMD_DISCOVER_CAPABILITIES` | `mxcp_cmd_fn_discover_capabilities` | `MXCP_EVT_CAPABILITY_REPORT` (`0xF0`) |
| `0x71` | `MXCP_CMD_BIND_ELEMENTS` | `mxcp_cmd_fn_bind_elements` | `MXCP_EVT_BIND_STATUS` (`0xF1`) |
| `0x72` | `MXCP_CMD_UNBIND_ELEMENTS` | `mxcp_cmd_fn_unbind_elements` | `MXCP_EVT_UNBIND_STATUS` (`0xF2`) |
| `0x73` | `MXCP_CMD_GET_LINK_TABLE` | `mxcp_cmd_fn_get_link_table` | `MXCP_EVT_LINK_TABLE_RSP` (`0xF3`) |

### 3.2 Test Matrix — Feature 2 (`elem`)

| Order | Test ID | Scope & Objective | Topology | Existing Asset / Gap Status |
|---|---|---|---|---|
| **E1** | `MX-CERT-DEV-INFO-001` / `MX-CERT-COMP-FLASH-001` | Query node info (`dev_get_info`) and active element composition (`dev_get_composition`) to establish baseline element IDs, types, and model IDs. | `DUT_0` | **Exists** in `D:\MXCTF\capi\cases\dev\`. |
| **E2** | `MX-CERT-ELEM-ACTUATE-001` | Local element binary actuation (`el_set_state` ON/OFF on `elem_id=1, func_id=0`) and state telemetry verification (`el_get_state`). | `DUT_0` | **Exists** in `D:\MXCTF\capi\cases\elem\MX-CERT-ELEM-ACTUATE-001.json`. |
| **E3** | `MX-CERT-ELEM-UNICAST-001` | **1:1 Unicast Element-to-Element OTA:** Provision `DUT_0` (`0x0001`) & `DUT_1` (`0x0002`), bind `DUT_0` client element (`src_elem`) to `DUT_1` server element (`dst_addr=2, dst_elem`), actuate ON/OFF on `DUT_0`, verify `MXCP_EVT_EL_DATA_RX_NOTIFY` / `el_get_state` on `DUT_1` and OTA packet on `SNIFFER_0`. | `DUT_0`, `DUT_1`, `SNIFFER_0` | **New** case to add to `D:\MXCTF\capi\cases\elem\`. |
| **E4** | `MX-CERT-ELEM-MULTITYPE-001` | **Multi-Function / Multi-Element Routing:** Exercise distinct `func_id` / `elem_type` payloads (e.g., OnOff, Level/CWWW/HSL) and verify invalid `elem_id` / unprovisioned send returns deterministic error without crash. | `DUT_0`, `DUT_1` | **New** case to add to `D:\MXCTF\capi\cases\elem\`. |
| **E5** | `MX-CERT-GROUP-MULTICAST-001` | **1:N Group Multicast:** Bind `DUT_0` switch to `0xC001`, actuate ON/OFF, verify OTA frame destination `0xC001` on `SNIFFER_0` and state transition on `DUT_1`. | `DUT_0`, `DUT_1`, `SNIFFER_0` | **Exists** in `D:\MXCTF\capi\cases\mesh\MX-CERT-GROUP-MULTICAST-001.json`. Ensure prerequisite group subscription on `DUT_1` is part of setup or chained test. |
| **E6** | `MX-CERT-ELEM-UNBIND-001` | **Unbind & Link Table Persistence:** Verify `el_unbind` removes link from `link_table_get`, increments link epoch, blocks subsequent OTA actuation to `DUT_1`, and remaining links survive `dev_reset` reboot. | `DUT_0`, `DUT_1` | **New** case to add (or align with `pairing\MX-CERT-PAIR-UNPAIR-004.json` & `link\MX-CERT-LINK-NVS-001.json`). |

### 3.3 Feature 2 Exit Criteria
1. Local and remote (1:1 unicast and 1:N group multicast) element actuation round-trips cleanly via `MXCP_CMD_EL_SEND` -> OTA BLE Mesh -> `MXCP_EVT_EL_DATA_RX_NOTIFY`.
2. `link_table_get` and NVS persistence remain consistent across bind, unbind, and reboot cycles.

---

## 4. Execution Workflow (Iterative Loop)
For each test case in Section 2 and Section 3:
1. **Preflight:** Build & flash `test/mxctf` firmware onto connected target(s); verify `dev_get_info` over MXCP.
2. **Run:** Execute `run_cert.py` for the single test ID with `--log-level INFO` and PCAP capture.
3. **Triage:** If a test fails, inspect DUT UART logs + PCAP + `dut_mxcp_driver.py` / `meshx_mxcp.c` to distinguish:
   - *Test-case / schema mismatch* (fix in `D:\MXCTF`), vs.
   - *Firmware bug* (fix in `D:\MeshX` on branch `test/mxctf`, rebuild, reflash, re-run).
4. **Gate:** Commit passing firmware fixes on `test/mxctf` before advancing to the next feature.
