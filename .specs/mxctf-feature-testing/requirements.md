# Requirements — MXCTF Feature-by-Feature Certification Plan

**Module:** `MXCTF-PLAN`  
**Branch:** `test/mxctf` (branched from `rel/v0.7`)  
**Target Firmware:** `d:\MeshX` (`all_in_one` / platform targets)  
**Target Test Framework:** `D:\MXCTF` (`capi/run_cert.py`)  
**Status:** Draft (Phase 1: Prov & Phase 2: Elements Communications)

---

## 1. Purpose & Strategy

Validate every MeshX feature systematically, one subsystem at a time, on real hardware (and/or host-driven MXCTF testbeds) using **MXCTF** (`D:\MXCTF`). Rather than running advanced multi-node features (UVP key rotation, island subnets, cascading redundancy) on unverified foundations, we lock down the **two foundational layers first**:

1. **Feature 1 — Provisioning (`Prov`)**: Unprovisioned beaconing, PB-ADV/PB-GATT gating, TTL kill-switch, external commissioning, ZGB anchor self-provisioning (`0x0001`), multi-anchor election, capability integrity, node reset, and NVS persistence across reboot.
2. **Feature 2 — Elements Communications (`ElemComm`)**: Composition query/setup, local element actuation & state telemetry, element capability discovery & pairing (`el_bind` / `el_unbind` / `link_table_get`), unicast element-to-element messaging, 1:N multicast group messaging, and multi-hop relay delivery.

Subsequent features (Autonomous Pairing edge cases, UVP RPR & Wavefront, Key Rotation, Cascading Redundancy, Node Replacement, Island Subnet Coexistence, PKI) will be added as Phase 3+ once Phases 1 and 2 are green.

---

## 2. Testbed & Build Prerequisites

| ID | Requirement | Acceptance Criteria |
|----|-------------|---------------------|
| **PRE-001** | Unified Firmware Build with MXCP/UT | Firmware built via `tools/scripts/meshx.py -b -DCONFIG_ENABLE_UNIT_TEST=1` (or target profile with MXCP enabled) flashes cleanly to DUTs. |
| **PRE-002** | Serial / Topology Discovery | `D:\MXCTF\capi\config\testbed_topology.json` (or active topology JSON) maps connected `COMx` ports for `DUT_0`, `DUT_1` (minimum 2-node grid), and optionally `SNIFFER_0` (nRF52840). |
| **PRE-003** | MXCP Handshake & Device Info | `dev_get_info` (`0x75` -> `0xF5`) returns valid `cid`, `pid`, 16-byte `uuid`, and `prov_status` on every DUT before any test case runs. |
| **PRE-004** | Clean NVS Baseline | Before Prov tests, target DUTs can be reset to unprovisioned state via `dev_reset` (`0x02`) or `meshx.py -E cfg` / `-E chip`. |

---

## 3. Feature 1 Requirements — Provisioning (`Prov`)

| ID | Title | Description | Acceptance Criteria | Priority |
|----|-------|-------------|---------------------|----------|
| **PROV-001** | Passive Boot Gating & State Query | Unprovisioned node boots in `UNPROVISIONED` (`0x00`) or gated state without unauthorized self-provisioning; `prov_get_state` (`0x0D`) returns `0x00` and `0xFFFF` unicast addr. | `prov_get_state` returns `state_desc == "unprovisioned"` and `unicast_addr == 0xFFFF`. | P0 |
| **PROV-002** | Device Name & PB-ADV Beaconing Control | `prov_set_name` (`0x0E`) updates advertising name; `prov_enable` (`0x0B`, `bearer_mask=1`, `duration_sec=0` or `>0`) starts PB-ADV beaconing and emits `MXCP_EVT_PROV_STATE_IND(BEACONING)`. | State transitions to `beaconing` (`0x01`); sniffer (when present) detects unprovisioned beacons with matching UUID/CID. | P0 |
| **PROV-003** | Beaconing TTL Kill-Switch & Manual Disable | `prov_enable` with `duration_sec=5` auto-disables beacons after 5s; `prov_disable` (`0x0C`) immediately stops beacons and reverts to `UNPROVISIONED`. | `prov_get_state` returns `unprovisioned` after TTL expiry or `prov_disable`; sniffer confirms RF silence. | P0 |
| **PROV-004** | Pre-State Guard on Already-Provisioned Node | Calling `prov_enable` on an already-provisioned node is rejected (`MESHX_INVALID_STATE`) and reports `MXCP_PROV_STATE_PROVISIONED`. | Firmware returns error and emits `state == provisioned` without opening unprovisioned beacons. | P1 |
| **PROV-005** | ZGB Anchor Self-Provisioning (`0x0001`) | `prov_bootstrap_commission` (`0x39`) enters `COMMISSIONING` (`0x04`), broadcasts ZGB Arbitration Beacon (`flags=0x03`), waits `T_listen` (10s), and atomically self-provisions as Master `0x0001`. | `prov_get_state` after ~11s returns `state_desc == "provisioned"`, `unicast_addr == 1`; persists across reboot. | P0 |
| **PROV-006** | Multi-Anchor min-UUID Election | Two unprovisioned anchors (`DUT_0`, `DUT_1`) triggered simultaneously via `0x39` exchange Arbitration Beacons; lower-UUID wins `0x0001`, higher-UUID transitions to `SUPPRESSED` (`0x05`). | Higher-UUID DUT reports `suppressed` within 3s; lower-UUID DUT reports `provisioned` (`0x0001`) after `T_listen`. | P0 |
| **PROV-007** | External PB-ADV Commissioning & Model Binding | An external provisioner (or Anchor absorbing Case-1 target) provisions `DUT_0` to unicast addr `>= 0x0002`, distributes AppKey, binds model(s), and configures group subscription (`0xC001`). | `DUT_0` transitions to `provisioned` with assigned unicast addr; `prov_appkey_add`, `prov_model_bind`, `prov_model_sub_add` return `status == 0`. | P0 |
| **PROV-008** | OOB Auth Input & Capability Integrity | `prov_auth_input` (`0x0F`) delivers OOB auth data during provisioning; trait/element count mismatch emits `MXCP_EVT_PROV_FAILED(0x02)` and aborts without NVS commit. | Valid OOB completes; mismatched capability aborts and leaves DUT `unprovisioned`. | P1 |
| **PROV-009** | Node Reset & Decommissioning | `dev_reset` (`0x02`) or SIG Config Node Reset clears mesh credentials, link table, and returns DUT to `UNPROVISIONED`. | Post-reset `prov_get_state` is `unprovisioned`; `link_table_get` shows clean table (`magic=0x4D584C54`, `version=1`, 0 entries). | P0 |

---

## 4. Feature 2 Requirements — Elements Communications (`ElemComm`)

| ID | Title | Description | Acceptance Criteria | Priority |
|----|-------|-------------|---------------------|----------|
| **ELEM-001** | Composition & Element State Introspection | `dev_get_composition` (`0x03` -> `0x86`) and `el_get_state` (`0x04` -> `0x87`) report active elements, types, and current state. | Response matches firmware `all_in_one` / board element table. | P0 |
| **ELEM-002** | Local Element Actuation & Telemetry (`MXCP_CMD_EL_SEND`) | `el_set_state` (`0x10`) sends payload to a local element via `meshx_send_msg_to_element()`, emitting `MXCP_EVT_EL_DATA_TX_NOTIFY` (`0x91`) and updating state (`MXCP_EVT_EL_DATA_RX_NOTIFY` `0x90`). | Setting ON (`1`) and OFF (`0`) on target element completes with `sent == true` and `el_get_state` matches within `2000ms`. | P0 |
| **ELEM-003** | Element Capability Discovery & Unicast Binding | Provisioned `DUT_0` (client/switch) discovers capabilities (`0x70`) and binds (`el_bind` `0x71`) `src_elem` to `DUT_1` (`dst_addr`, `dst_elem`, `func_id`). | `el_bind` returns `status == 0`; `link_table_get` (`0x73`) on `DUT_0` contains the active link entry. | P0 |
| **ELEM-004** | Unicast Element-to-Element Communication | After binding `DUT_0` client element to `DUT_1` server element, `el_set_state` on `DUT_0` actuates `DUT_1` over BLE Mesh and triggers `MXCP_EVT_EL_DATA_RX_NOTIFY` on `DUT_1`. | `DUT_1` reports matching state (`1` then `0`) within `2000ms` over OTA BLE Mesh. | P0 |
| **ELEM-005** | Element Unbind & Link Table Cleanup | `el_unbind` (`0x72`) removes the binding between `DUT_0` and `DUT_1`; subsequent `el_set_state` on `DUT_0` no longer actuates `DUT_1`. | `el_unbind` returns `status == 0`; `link_table_get` reflects removal; `DUT_1` state remains unchanged on `DUT_0` actuation. | P0 |
| **ELEM-006** | 1:N Group Multicast Communication (`0xC001`) | `DUT_0` binds to group address `0xC001` (`49153`), and `DUT_1` (and optional `DUT_2`) subscribes to `0xC001`. Actuating `DUT_0` updates all subscribed server elements simultaneously. | All subscribed server DUTs transition to `1` then `0` within `2000ms`. | P0 |
| **ELEM-007** | Multi-Hop Relay Element Communication | With `DUT_0` and `DUT_2` isolated via SDVT (`virtual_topo_set_peer` / attenuation) and `DUT_1` acting as relay, `DUT_0 -> DUT_2` element actuation succeeds over 2+ hops. | `DUT_2` receives actuation via `DUT_1` relay and matches expected state. | P1 |
| **ELEM-008** | Multi-Type Element Payload Coverage | Validate beyond binary OnOff: level/CWWW/HSL/sensor element payloads round-trip through `el_set_state` and `MXCP_EVT_EL_DATA_RX_NOTIFY`. | Non-binary element payloads decode without truncation or type mismatch. | P2 |
