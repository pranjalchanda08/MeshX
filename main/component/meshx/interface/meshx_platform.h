/**
 * @file meshx_platform.h
 * @brief Platform abstraction layer for MeshX.
 *
 * This header provides initialization functions for the MeshX platform
 * and its Bluetooth subsystem.
 */

#ifndef __MESHX_PLATFORM_H__
#define __MESHX_PLATFORM_H__

#include <stdbool.h>
#include <stdint.h>
#include "meshx_err.h"
#include "interface/ble_mesh/meshx_ble_mesh_cmn_def.h"
#ifndef DOXYGEN
#include "meshx_platform_ble_mesh.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define meshx_plat_ble_adv_reheal_beacon meshx_plat_ble_adv_mfg_data
/**
 * @brief Console channel interface types.
 */
typedef enum {
    MESHX_PLATFORM_TX_PRIO_LOW  = 0, /**< Low priority (e.g. background binary/text logging) */
    MESHX_PLATFORM_TX_PRIO_HIGH = 1  /**< High priority (e.g. MXCP / protocol control frames) */
} meshx_platform_tx_prio_t;

/**
 * @brief Release exclusive access to console/serial transmit channel.
 */
void meshx_platform_console_tx_unlock(void);

typedef enum {
    MESHX_PLATFORM_CONSOLE_CHANNEL_UART,     /**< Standard physical logging UART */
    MESHX_PLATFORM_CONSOLE_CHANNEL_USB_CDC   /**< Native USB-to-UART or JTAG/CDC Bridge */
} meshx_platform_console_channel_t;


/**
 * @brief Callback signature for BLE advertisement manufacturer data observer.
 *
 * @param[in] cid       Company Identifier (16-bit LE).
 * @param[in] data      Pointer to manufacturer specific data payload (excluding 2-byte CID).
 * @param[in] len       Length of data in bytes.
 * @param[in] rssi      Received signal strength indicator.
 */
typedef void (*meshx_plat_ble_mfg_data_cb_t)(uint16_t cid, const uint8_t *data, uint16_t len, int8_t rssi);

/**
 * @brief Initializes the MeshX platform.
 *
 * This function sets up the necessary hardware and software components
 * required for the MeshX platform to function correctly.
 *
 * @return meshx_err_t Returns MESHX_OK on success, or an appropriate error code.
 */
meshx_err_t meshx_platform_init(void);

/**
 * @brief Resets the MeshX platform.
 * This function performs a system reset, restarting the platform.
 */

__attribute__((noreturn)) void meshx_platform_reset(void);

/**
 * @brief Writes data to the serial interface.
 *
 * @param[in] data Pointer to the data buffer.
 * @param[in] len Length of the data to write.
 */
void meshx_platform_serial_write(const uint8_t *data, uint16_t len);

/**
 * @brief Initializes the serial interface for communication.
 *
 * @return meshx_err_t Returns MESHX_OK on success, or an appropriate error code.
 */
meshx_err_t meshx_platform_serial_init(void);

/**
 * @brief Reads data from the serial interface.
 *
 * @param[out] data Pointer to the data buffer.
 * @param[in] len Length of the data to read.
 * @param[in] timeout_ms Read timeout in milliseconds.
 * @return int32_t Number of bytes read, or negative error code.
 */
int32_t meshx_platform_serial_read(uint8_t *data, uint16_t len, uint32_t timeout_ms);

/**
 * @brief Writes data to the console interface.
 *
 * @param[in] data Pointer to the data buffer.
 * @param[in] len Length of the data to write.
 */
void meshx_platform_console_write(const char *data, uint16_t len);

/**
 * @brief Reads data from the console interface.
 *
 * @param[out] data Pointer to the data buffer.
 * @param[in] len Maximum number of bytes to read.
 * @param[in] timeout_ms Block timeout in milliseconds. 0 returns immediately
 *        with whatever is available (non-blocking poll).
 * @return int32_t Number of bytes read, 0 on timeout, negative error code.
 */
int32_t meshx_platform_console_read(uint8_t *data, uint16_t len, uint32_t timeout_ms);

/**
 * @brief Initializes the console interface.
 *
 * @return meshx_err_t Returns MESHX_OK on success, or an appropriate error code.
 */
meshx_err_t meshx_platform_console_init(void);

/**
 * @brief Expose console detection capabilities.
 * @return Active console channel type configuration.
 */
meshx_platform_console_channel_t meshx_platform_get_console_channel(void);

/**
 * @brief Get the current dynamic MXSP routing target.
 * @return True if MXSP is currently multiplexed over console channel, False if routed to UART1.
 */
bool meshx_platform_get_mxsp_use_console(void);

/**
 * @brief Set the dynamic MXSP routing target.
 * @param[in] enable Set to true to route MXSP over active console log channel.
 */
void meshx_platform_set_mxsp_use_console(bool enable);

/**
 * @brief Initializes the Bluetooth controller and subsystem on the platform.
 *
 * @return meshx_err_t MESHX_SUCCESS on success, error code otherwise.
 */
meshx_err_t meshx_platform_bt_init(void);

/**
 * @brief Retrieves the 6-byte Bluetooth MAC address from the platform.
 *
 * @param[out] mac Pointer to 6-byte buffer to store the retrieved MAC address.
 * @return meshx_err_t MESHX_SUCCESS on success, error code otherwise.
 */
meshx_err_t meshx_platform_get_mac(uint8_t *mac);

/**
 * @brief Transmit a raw BLE advertisement carrying Manufacturer Specific Data (AD Type 0xFF).
 *        Broadcasts via BLE Extended Advertising (e.g. CONFIG_BT_EXT_ADV / BLE_50_FEATURE_SUPPORT)
 *        to ensure full payloads (e.g. 41-byte beacons) are transmitted without truncation.
 *
 * @param[in] mfg_data     Pointer to the formatted manufacturer-specific advertising data (starts with 2-byte Company ID).
 * @param[in] mfg_len      Length of the manufacturer-specific advertising data in bytes.
 * @return MESHX_SUCCESS on success, or error code.
 */
meshx_err_t meshx_plat_ble_adv_mfg_data(const uint8_t *mfg_data, uint16_t mfg_len);

/**
 * @brief Acquire exclusive access to console/serial transmit channel.
 *
 * For non-multiplexed channels (separate console and serial), this returns true immediately.
 * For multiplexed channels (console shared between logs and serial protocol), this acquires
 * an OS mutex/semaphore with priority-dependent wait behavior.
 *
 * @param[in] prio Priority level (LOW for logs, HIGH for MXCP control).
 * @param[in] timeout_ms Maximum time to wait in milliseconds.
 * @return true if lock was acquired (or not required), false if timeout/failed.
 */
bool meshx_platform_console_tx_lock(meshx_platform_tx_prio_t prio, uint32_t timeout_ms);

/**
 * @brief Register a platform observer callback for BLE advertisement manufacturer data.
 *
 * @param[in] cb Callback to invoke when matching or raw manufacturer data is scanned.
 * @return MESHX_SUCCESS on success, or error code.
 */
meshx_err_t meshx_plat_ble_register_mfg_data_cb(meshx_plat_ble_mfg_data_cb_t cb);

#ifdef __cplusplus
}
#endif

#endif /* __MESHX_PLATFORM_H__ */
