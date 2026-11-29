#ifndef __MESHX_ZGB_PB_ADV_H__
#define __MESHX_ZGB_PB_ADV_H__

#include <stdint.h>
#include <stddef.h>
#include "meshx_err.h"
#include "meshx_common.h"
#include "interface/ble_mesh/meshx_ble_mesh_cmn_def.h"
#include "interface/crypto/meshx_crypto.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Callback invoked when a PB-ADV (AD Type 0x29) packet is received.
 *
 * @param[in] data  Pointer to PB-ADV payload (LinkID + TxnNum + GenericProvPDU).
 * @param[in] len   Length of PB-ADV payload in bytes.
 * @param[in] rssi  RSSI in dBm.
 */
typedef void (*meshx_plat_ble_pb_adv_cb_t)(const uint8_t *data, uint16_t len, int8_t rssi);

/**
 * @brief Send a PB-ADV (AD Type 0x29) advertising packet.
 *
 * @param[in] pb_adv_data  Pointer to PB-ADV payload (max 29 bytes).
 * @param[in] len          Length of PB-ADV payload.
 * @return MESHX_SUCCESS on success, or error code.
 */
meshx_err_t meshx_plat_ble_adv_pb_adv(const uint8_t *pb_adv_data, uint16_t len);

/**
 * @brief Register a callback for incoming PB-ADV (AD Type 0x29) packets.
 *
 * @param[in] cb  Callback function.
 * @return MESHX_SUCCESS on success, or error code.
 */
meshx_err_t meshx_plat_ble_register_pb_adv_cb(meshx_plat_ble_pb_adv_cb_t cb);

/**
 * @brief Provision a remote unprovisioned device over PB-ADV (No-OOB).
 *
 * Executes the full BLE Mesh PB-ADV Link Open -> Invite -> Capabilities ->
 * Start -> Public Key (P-256 ECDH) -> Confirmation -> Random -> Data ->
 * Complete -> Link Close sequence synchronously.
 *
 * @param[in]  target_uuid   16-byte Device UUID of the target unprovisioned node.
 * @param[in]  net_key       16-byte Network Key to provision.
 * @param[in]  net_idx       Network Key Index (typically 0x0000).
 * @param[in]  iv_index      Current IV Index.
 * @param[in]  unicast_addr  Unicast address to assign to the target node.
 * @param[out] out_dev_key   16-byte buffer to receive the derived Device Key.
 * @return MESHX_SUCCESS on Provisioning Complete, or error code on failure/timeout.
 */
meshx_err_t meshx_zgb_pb_adv_provision(const meshx_uuid_t target_uuid,
                                       const meshx_key_t net_key,
                                       uint16_t net_idx,
                                       uint32_t iv_index,
                                       uint16_t unicast_addr,
                                       meshx_key_t out_dev_key);

#ifdef __cplusplus
}
#endif

#endif /* __MESHX_ZGB_PB_ADV_H__ */
