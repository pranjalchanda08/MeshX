/**
 * Copyright (c) 2024 - 2025 MeshX
 *
 * @file esp_platform_bt.c
 * @brief This file contains the initialization code for BLE Mesh functionality
 *        on the ESP32 platform. It supports both Bluedroid and NimBLE BLE stacks.
 *        The file includes functions to initialize the Bluetooth controller,
 *        configure the BLE stack, and retrieve the device UUID for provisioning.
 *
 * @author Pranjal Chanda
 *
 */

#include <string.h>
#include <sdkconfig.h>

#ifdef CONFIG_BT_BLUEDROID_ENABLED
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_bt_device.h"
#endif

#ifdef CONFIG_BT_NIMBLE_ENABLED
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "console/console.h"
#endif

#include "esp_ble_mesh_defs.h"
#include "esp_ble_mesh_ble_api.h"
#include "interface/meshx_platform.h"
#include "interface/logging/meshx_log.h"
#if defined(CONFIG_BT_BLE_50_FEATURES_SUPPORTED) && !defined(BLE_50_FEATURE_SUPPORT)
#define BLE_50_FEATURE_SUPPORT TRUE
#endif
#include "esp_gap_ble_api.h"

/* Extended Advertising parameters for BLE beacon broadcasting */
#define MESHX_EXT_ADV_INTERVAL_MIN          0x00A0   /**< Extended advertising interval min (~100ms) */
#define MESHX_EXT_ADV_INTERVAL_MAX          0x00A0   /**< Extended advertising interval max (~100ms) */
#define MESHX_EXT_ADV_CHANNEL_MAP           0x07     /**< Advertising channels 37, 38, 39 */
#define MESHX_EXT_ADV_TX_POWER              0x7F     /**< Extended advertising TX power */
#define MESHX_EXT_ADV_DURATION_10MS         0U       /**< Continuous extended advertising until stopped/updated */
#define MESHX_ESP_MAX_BLE_MFG_CBS           4

#define TAG "EXAMPLE_INIT"

#ifdef CONFIG_BT_BLUEDROID_ENABLED
/**
 * @brief Populate the device UUID using the local Bluetooth MAC address.
 *
 * @param[out] dev_uuid  16-byte device UUID buffer to populate at offset 2.
 */
void ble_mesh_get_dev_uuid(uint8_t *dev_uuid)
{
    if (dev_uuid == NULL) {
        ESP_LOGE(TAG, "%s, Invalid device uuid", __func__);
        return;
    }

    /* Copy device address to the device uuid with offset equals to 2 here. */
    memcpy(dev_uuid + 2, esp_bt_dev_get_address(), BD_ADDR_LEN);
}

/**
 * @brief Initializes the Bluetooth controller for the ESP32 platform.
 *
 * This function initializes the Bluetooth controller and enables BLE mode.
 * It is used to set up the Bluetooth stack for BLE Mesh functionality.
 *
 * @return
 *     - ESP_OK on success.
 *     - Error code on failure.
 */
esp_err_t bluetooth_init(void)
{
    esp_err_t ret;

    ESP_ERROR_CHECK(esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT));

    esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    ret = esp_bt_controller_init(&bt_cfg);
    if (ret) {
        ESP_LOGE(TAG, "%s initialize controller failed", __func__);
        return ret;
    }

    ret = esp_bt_controller_enable(ESP_BT_MODE_BLE);
    if (ret) {
        ESP_LOGE(TAG, "%s enable controller failed", __func__);
        return ret;
    }

    ret = esp_bluedroid_init();
    if (ret) {
        ESP_LOGE(TAG, "%s init bluetooth failed", __func__);
        return ret;
    }
    ret = esp_bluedroid_enable();
    if (ret) {
        ESP_LOGE(TAG, "%s enable bluetooth failed", __func__);
        return ret;
    }

    return ret;
}
#endif /* CONFIG_BT_BLUEDROID_ENABLED */

#ifdef CONFIG_BT_NIMBLE_ENABLED
static SemaphoreHandle_t mesh_sem;
static uint8_t own_addr_type;
void ble_store_config_init(void);
static uint8_t addr_val[6] = {0};

/**
 * @brief Retrieves the device UUID for BLE Mesh provisioning.
 *
 * This function copies the device address into the provided UUID buffer,
 * which is used for matching by the Provisioner during the provisioning process.
 *
 * @param dev_uuid Pointer to the buffer where the device UUID will be stored.
 */
/**
 * @brief Populate the device UUID using the local Bluetooth MAC address.
 *
 * @param[out] dev_uuid  16-byte device UUID buffer to populate at offset 2.
 */
void ble_mesh_get_dev_uuid(uint8_t *dev_uuid)
{
    if (dev_uuid == NULL) {
        ESP_LOGE(TAG, "%s, Invalid device uuid", __func__);
        return;
    }

    /* Copy device address to the device uuid with offset equals to 2 here. */
    memcpy(dev_uuid + 2, addr_val, BD_ADDR_LEN);
}

/**
 * @brief Callback function for BLE host reset event.
 *
 * This function is called when the BLE host is reset. It can be used to handle
 * any necessary cleanup or state reset operations.
 *
 * @param reason The reason for the reset.
 */
static void mesh_on_reset(int reason)
{
    ESP_LOGI(TAG, "Resetting state; reason=%d", reason);
}

/**
 * @brief Callback function for BLE host synchronization event.
 *
 * This function is called when the BLE host is synchronized. It ensures that
 * the BLE address is set and gives a semaphore to indicate that the host is ready.
 */
static void mesh_on_sync(void)
{
    int rc;

    rc = ble_hs_util_ensure_addr(0);
    assert(rc == 0);

    /* Figure out address to use while advertising (no privacy for now) */
    rc = ble_hs_id_infer_auto(0, &own_addr_type);
    if (rc != 0) {
        ESP_LOGI(TAG, "error determining address type; rc=%d", rc);
        return;
    }

    rc = ble_hs_id_copy_addr(own_addr_type, addr_val, NULL);

    xSemaphoreGive(mesh_sem);
}

/**
 * @brief Task to run the NimBLE host.
 *
 * This function runs the NimBLE host in a FreeRTOS task. It will block until
 * nimble_port_stop() is called, at which point it will exit.
 *
 * @param param Pointer to task parameters (not used).
 */
void mesh_host_task(void *param)
{
    ESP_LOGI(TAG, "BLE Host Task Started");
    /* This function will return only when nimble_port_stop() is executed */
    nimble_port_run();

    nimble_port_freertos_deinit();
}

/**
 * @brief Initializes the NimBLE Bluetooth stack.
 *
 * This function initializes the NimBLE Bluetooth stack and starts the host task.
 * It also creates a semaphore to synchronize the initialization process.
 *
 * @return
 *     - MESHX_SUCCESS on success.
 *     - Error code on failure.
 */
esp_err_t bluetooth_init(void)
{
    esp_err_t ret;

    mesh_sem = xSemaphoreCreateBinary();
    if (mesh_sem == NULL) {
        ESP_LOGE(TAG, "Failed to create mesh semaphore");
        return MESHX_FAIL;
    }

    ret = nimble_port_init();
    if (ret != MESHX_SUCCESS) {
        ESP_LOGE(TAG, "Failed to init nimble %d ", ret);
        return ret;
    }

    /* Initialize the NimBLE host configuration. */
    ble_hs_cfg.reset_cb = mesh_on_reset;
    ble_hs_cfg.sync_cb = mesh_on_sync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;

    /* XXX Need to have template for store */
    ble_store_config_init();

    nimble_port_freertos_init(mesh_host_task);

    xSemaphoreTake(mesh_sem, portMAX_DELAY);

    return MESHX_SUCCESS;
}

/**
 * @brief Broadcast a raw PB-ADV provisioning PDU via BLE advertising (AD type 0x29).
 *
 * @param[in] pb_adv_data  Pointer to PB-ADV PDU payload (1..29 bytes).
 * @param[in] len          Length of @p pb_adv_data in bytes.
 * @return MESHX_SUCCESS on success, MESHX_INVALID_ARG on bad parameters,
 *         MESHX_ERR_NOT_SUPPORTED if BLE Adv is disabled, or MESHX_FAIL on error.
 */
meshx_err_t meshx_plat_ble_adv_pb_adv(const uint8_t *pb_adv_data, uint16_t len)
{
    if (!pb_adv_data || len == 0 || len > 29U)
    {
        return MESHX_INVALID_ARG;
    }

#ifdef CONFIG_BLE_MESH_SUPPORT_BLE_ADV
    esp_ble_mesh_ble_adv_param_t adv_param = {
        .interval       = 0x0020,
        .adv_type       = 0x03, /* ADV_NONCONN_IND */
        .own_addr_type  = BLE_ADDR_TYPE_PUBLIC,
        .peer_addr_type = BLE_ADDR_TYPE_PUBLIC,
        .peer_addr      = {0},
        .duration       = 40,
        .period         = 0,
        .count          = 0,
        .priority       = ESP_BLE_MESH_BLE_ADV_PRIO_HIGH,
    };
    esp_ble_mesh_ble_adv_data_t adv_data = {0};
    adv_data.adv_data[0] = (uint8_t)(len + 1U);
    adv_data.adv_data[1] = 0x29U; /* AD Type: PB-ADV */
    memcpy(&adv_data.adv_data[2], pb_adv_data, len);
    adv_data.adv_data_len = (uint8_t)(len + 2U);

    esp_err_t err = esp_ble_mesh_start_ble_advertising(&adv_param, &adv_data);
    if (err != ESP_OK)
    {
        MESHX_LOGW(MODULE_ID_COMMON, "pb_adv: start_ble_adv err=%d len=%u", (int)err, (unsigned int)len);
    }
    /* Advertising pauses scanning on the shared radio. Restart scanning so
     * PB-ADV replies (Link Ack, TransAck, Capabilities, ...) can be received
     * between retransmissions. */
#ifdef CONFIG_BLE_MESH_SUPPORT_BLE_SCAN
    esp_ble_mesh_stop_ble_scanning();  /* clear stale state after advertising */
    esp_ble_mesh_ble_scan_param_t scan_param = {
        .duration = 0,
    };
    esp_err_t scan_err = esp_ble_mesh_start_ble_scanning(&scan_param);
    if (scan_err != ESP_OK)
    {
        /* ESP_ERR_INVALID_STATE (0x103): scanning already active after an
         * advertising burst, which is expected — treat as success. */
        if (scan_err != 0x103)
        {
            MESHX_LOGW(MODULE_ID_COMMON, "pb_adv: restart scan err=%d", (int)scan_err);
        }
    }
#endif
    return (err == ESP_OK) ? MESHX_SUCCESS : MESHX_FAIL;
#else
    (void)pb_adv_data;
    (void)len;
    return MESHX_ERR_NOT_SUPPORTED;
#endif
}

/**
 * @brief Register a callback for incoming PB-ADV packets (AD type 0x29).
 *
 * @param[in] cb  Callback invoked with PB-ADV payload, length, and RSSI.
 * @return MESHX_SUCCESS on success.
 */
meshx_err_t meshx_plat_ble_register_pb_adv_cb(esp_plat_pb_adv_cb_t cb)
{
    s_esp_pb_adv_cb = cb;
#ifdef CONFIG_BT_BLUEDROID_ENABLED
    esp_ble_gap_register_callback(esp_plat_gap_cb);
#endif
    if (!s_esp_gap_cb_registered)
    {
#ifdef CONFIG_BLE_MESH_SUPPORT_BLE_SCAN
        esp_err_t err = esp_ble_mesh_register_ble_callback(esp_plat_ble_mesh_ble_cb);
        if (err == ESP_OK)
        {
            s_esp_gap_cb_registered = true;
        }
        else
        {
            MESHX_LOGW(MODULE_ID_COMMON, "esp_ble_mesh_register_ble_callback failed: %d", err);
        }
#endif
    }
#ifdef CONFIG_BLE_MESH_SUPPORT_BLE_SCAN
    /* (Re)start BLE scanning so PB-ADV PDUs can be received on every
     * registration. Scanning may have silently stopped after a prior
     * advertising burst, so always kick it again here. */
    esp_ble_mesh_ble_scan_param_t scan_param = {
        .duration = 0,
    };
    esp_err_t scan_err = esp_ble_mesh_start_ble_scanning(&scan_param);
    if (scan_err != ESP_OK)
    {
        /* ESP_ERR_INVALID_STATE (0x103): scanning already active, which is fine */
        if (scan_err != 0x103)
        {
            MESHX_LOGW(MODULE_ID_COMMON, "esp_ble_mesh_start_ble_scanning failed: %d", scan_err);
        }
    }
    else
    {
        MESHX_LOGD(MODULE_ID_COMMON, "BLE scanning (re)started for PB-ADV RX");
    }
#endif
    return MESHX_SUCCESS;
}

typedef struct {
    uint8_t *data;
    uint16_t len;
    uint16_t size;
    uint8_t *__buf;
} esp_mesh_net_buf_simple_t;

extern void __real_bt_mesh_pb_adv_recv(void *buf);

/**
 * @brief Linker wrapper around @c bt_mesh_pb_adv_recv to forward AD 0x29 PDUs to MeshX.
 *
 * @param[in] buf  Pointer to ESP-BLE-Mesh @c net_buf_simple containing the PB-ADV PDU.
 */
void __wrap_bt_mesh_pb_adv_recv(void *buf)
{
    if (buf != NULL && s_esp_pb_adv_cb != NULL)
    {
        const esp_mesh_net_buf_simple_t *nb = (const esp_mesh_net_buf_simple_t *)buf;
        if (nb->data != NULL && nb->len > 0U)
        {
            s_esp_pb_adv_cb(nb->data, nb->len, 0);
        }
    }
    __real_bt_mesh_pb_adv_recv(buf);
}
#endif /* CONFIG_BT_NIMBLE_ENABLED */

#if !defined(CONFIG_BT_BLE_50_FEATURES_SUPPORTED) || !defined(CONFIG_BT_BLE_50_EXTEND_ADV_EN)
#error "BLE 5.0 Extended Advertising (CONFIG_BT_BLE_50_EXTEND_ADV_EN) must be enabled for meshx_plat_ble_adv_mfg_data to broadcast full-length BLE advertising packets without truncation"
#endif

static meshx_plat_ble_mfg_data_cb_t s_esp_mfg_cbs[MESHX_ESP_MAX_BLE_MFG_CBS] = {0};
static size_t s_esp_mfg_cb_count = 0;
typedef void (*esp_plat_pb_adv_cb_t)(const uint8_t *data, uint16_t len, int8_t rssi);
static esp_plat_pb_adv_cb_t s_esp_pb_adv_cb = NULL;
static bool s_esp_gap_cb_registered = false;

static esp_ble_adv_params_t s_zgb_legacy_adv_params = {
    .adv_int_min       = 0x00A0,
    .adv_int_max       = 0x00A0,
    .adv_type          = ADV_TYPE_NONCONN_IND,
    .own_addr_type     = BLE_ADDR_TYPE_PUBLIC,
    .channel_map       = ADV_CHNL_ALL,
    .adv_filter_policy = ADV_FILTER_ALLOW_SCAN_ANY_CON_ANY,
};
static bool s_zgb_legacy_adv_pending = false;

/**
 * @brief Broadcast manufacturer-specific advertising data via BLE Mesh or GAP.
 *
 * @param[in] mfg_data  Pointer to manufacturer data payload (1..29 bytes).
 * @param[in] mfg_len   Length of @p mfg_data in bytes.
 * @return MESHX_SUCCESS on success, MESHX_INVALID_ARG on bad input, or MESHX_FAIL on error.
 */
meshx_err_t meshx_plat_ble_adv_mfg_data(const uint8_t *mfg_data, uint16_t mfg_len)
{
    if (!mfg_data || mfg_len == 0 || mfg_len > 29U)
    {
        return MESHX_INVALID_ARG;
    }

#ifdef CONFIG_BLE_MESH_SUPPORT_BLE_ADV
    esp_ble_mesh_ble_adv_param_t adv_param = {
        .interval       = 0x00A0,
        .adv_type       = 0x03, /* ADV_NONCONN_IND */
        .own_addr_type  = BLE_ADDR_TYPE_PUBLIC,
        .peer_addr_type = BLE_ADDR_TYPE_PUBLIC,
        .peer_addr      = {0},
        .duration       = 200,
        .period         = 200,
        .count          = ESP_BLE_MESH_BLE_ADV_INFINITE,
        .priority       = ESP_BLE_MESH_BLE_ADV_PRIO_LOW,
    };
    esp_ble_mesh_ble_adv_data_t adv_data = {0};
    adv_data.adv_data[0] = (uint8_t)(mfg_len + 1U);
    adv_data.adv_data[1] = 0xFFU;
    memcpy(&adv_data.adv_data[2], mfg_data, mfg_len);
    adv_data.adv_data_len = (uint8_t)(mfg_len + 2U);

    esp_err_t err = esp_ble_mesh_start_ble_advertising(&adv_param, &adv_data);
    if (err != ESP_OK)
    {
        MESHX_LOGE(MODULE_ID_COMMON, "esp_ble_mesh_start_ble_advertising failed: %d", err);
        return MESHX_FAIL;
    }

    MESHX_LOGI(MODULE_ID_COMMON, "plat_ble_adv_mfg_data: Started Mesh BLE Adv (len=%u)",
               (unsigned int)mfg_len);
    return MESHX_SUCCESS;
#else
    uint8_t raw_adv[31];
    raw_adv[0] = (uint8_t)(mfg_len + 1U);
    raw_adv[1] = 0xFFU; /* AD Type: Manufacturer Specific Data */
    memcpy(&raw_adv[2], mfg_data, mfg_len);

    s_zgb_legacy_adv_pending = true;
    esp_err_t err = esp_ble_gap_config_adv_data_raw(raw_adv, (uint32_t)(mfg_len + 2U));
    if (err != ESP_OK)
    {
        s_zgb_legacy_adv_pending = false;
        MESHX_LOGE(MODULE_ID_COMMON, "esp_ble_gap_config_adv_data_raw failed: %d", err);
        return MESHX_FAIL;
    }

    MESHX_LOGI(MODULE_ID_COMMON, "plat_ble_adv_mfg_data: Queued Legacy Adv (len=%u)",
               (unsigned int)mfg_len);
    return MESHX_SUCCESS;
#endif
}

/**
 * @brief Dispatch parsed manufacturer-specific advertising data to registered callbacks.
 *
 * @param[in] cid          16-bit Bluetooth SIG Company Identifier.
 * @param[in] payload      Manufacturer payload bytes following the CID.
 * @param[in] payload_len  Length of @p payload in bytes.
 * @param[in] rssi         Received signal strength indicator in dBm.
 */
static void esp_plat_dispatch_mfg_cbs(uint16_t cid, const uint8_t *payload, uint16_t payload_len, int8_t rssi)
{
    for (size_t i = 0; i < s_esp_mfg_cb_count; i++)
    {
        if (s_esp_mfg_cbs[i] != NULL)
        {
            s_esp_mfg_cbs[i](cid, payload, payload_len, rssi);
        }
    }
}

/**
 * @brief Parse raw BLE advertising data and dispatch Manufacturer Data and PB-ADV AD fields.
 *
 * @param[in] adv_data  Pointer to raw advertising data bytes.
 * @param[in] adv_len   Length of @p adv_data in bytes.
 * @param[in] rssi      Received signal strength indicator in dBm.
 */
static void esp_plat_parse_mfg_adv(const uint8_t *adv_data, uint8_t adv_len, int8_t rssi)
{
    if (!adv_data || adv_len == 0)
    {
        return;
    }

    uint8_t offset = 0;
    while (offset < adv_len)
    {
        uint8_t field_len = adv_data[offset++];
        if (field_len == 0 || offset + field_len > adv_len)
        {
            break;
        }
        uint8_t ad_type = adv_data[offset];
        if (ad_type == ESP_BLE_AD_MANUFACTURER_SPECIFIC_TYPE && field_len >= 3)
        {
            uint16_t cid = (uint16_t)((uint16_t)adv_data[offset + 1] | ((uint16_t)adv_data[offset + 2] << 8));
            const uint8_t *payload = &adv_data[offset + 3];
            uint16_t payload_len = (uint16_t)(field_len - 3);
            if (cid == 0x02E5)
            {
                MESHX_LOGI(MODULE_ID_COMMON, "plat_ble_rx: 0x02E5 len=%u rssi=%d", (unsigned int)payload_len, (int)rssi);
            }
            esp_plat_dispatch_mfg_cbs(cid, payload, payload_len, rssi);
        }
        else if (ad_type == 0x29U && field_len >= 2 && s_esp_pb_adv_cb != NULL)
        {
            s_esp_pb_adv_cb(&adv_data[offset + 1], (uint16_t)(field_len - 1), rssi);
        }
        offset += field_len;
    }
}

/**
 * @brief ESP-IDF Bluedroid GAP callback for legacy advertising and scan events.
 *
 * @param[in] event  GAP BLE callback event type.
 * @param[in] param  Event-specific GAP callback parameters.
 */
static void esp_plat_gap_cb(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param)
{
#ifdef CONFIG_BT_BLUEDROID_ENABLED
    if (event == ESP_GAP_BLE_ADV_DATA_RAW_SET_COMPLETE_EVT && s_zgb_legacy_adv_pending)
    {
        s_zgb_legacy_adv_pending = false;
        esp_err_t adv_err = esp_ble_gap_start_advertising(&s_zgb_legacy_adv_params);
        if (adv_err != ESP_OK)
        {
            MESHX_LOGW(MODULE_ID_COMMON, "esp_ble_gap_start_advertising failed: %d", adv_err);
        }
    }
    else if (event == ESP_GAP_BLE_SCAN_PARAM_SET_COMPLETE_EVT && param != NULL)
    {
        if (param->scan_param_cmpl.status == ESP_BT_STATUS_SUCCESS)
        {
            esp_err_t scan_err = esp_ble_gap_start_scanning(0);
            if (scan_err != ESP_OK)
            {
                MESHX_LOGW(MODULE_ID_COMMON, "esp_ble_gap_start_scanning failed: %d", scan_err);
            }
        }
    }
    else if (event == ESP_GAP_BLE_SCAN_START_COMPLETE_EVT && param != NULL)
    {
        MESHX_LOGI(MODULE_ID_COMMON, "GAP scan start complete status=%d", param->scan_start_cmpl.status);
    }
    else if (event == ESP_GAP_BLE_SCAN_RESULT_EVT && param != NULL &&
        param->scan_rst.search_evt == ESP_GAP_SEARCH_INQ_RES_EVT)
    {
        uint8_t total_len = (uint8_t)(param->scan_rst.adv_data_len + param->scan_rst.scan_rsp_len);
        if (total_len > 0)
        {
            esp_plat_parse_mfg_adv(param->scan_rst.ble_adv,
                                   param->scan_rst.adv_data_len,
                                   (int8_t)param->scan_rst.rssi);
        }
    }
#ifdef CONFIG_BT_BLE_50_EXTEND_SCAN_EN
    else if (event == ESP_GAP_BLE_EXT_ADV_REPORT_EVT && param != NULL)
    {
        if (param->ext_adv_report.params.adv_data_len > 0)
        {
            esp_plat_parse_mfg_adv(param->ext_adv_report.params.adv_data,
                                   param->ext_adv_report.params.adv_data_len,
                                   param->ext_adv_report.params.rssi);
        }
    }
#endif
#else
    (void)event;
    (void)param;
#endif
}

#ifdef CONFIG_BLE_MESH_SUPPORT_BLE_SCAN
/**
 * @brief ESP-BLE-Mesh BLE scan callback forwarding received advertising packets.
 *
 * @param[in] event  ESP-BLE-Mesh BLE callback event type.
 * @param[in] param  Event-specific callback parameters.
 */
static void esp_plat_ble_mesh_ble_cb(esp_ble_mesh_ble_cb_event_t event,
                                     esp_ble_mesh_ble_cb_param_t *param)
{
    if (event == ESP_BLE_MESH_SCAN_BLE_ADVERTISING_PKT_EVT && param != NULL)
    {
        if (param->scan_ble_adv_pkt.length > 0 && param->scan_ble_adv_pkt.data != NULL)
        {
            esp_plat_parse_mfg_adv(param->scan_ble_adv_pkt.data,
                                   (uint8_t)param->scan_ble_adv_pkt.length,
                                   param->scan_ble_adv_pkt.rssi);
        }
    }
    else if (event == ESP_BLE_MESH_START_BLE_SCANNING_COMP_EVT && param != NULL)
    {
        MESHX_LOGI(MODULE_ID_COMMON, "BLE Mesh BLE scan start comp err=%d",
                   param->start_ble_scan_comp.err_code);
    }
}
#endif

/**
 * @brief Register a manufacturer-specific advertising data observer callback.
 *
 * @param[in] cb  Callback invoked when manufacturer advertising data is received.
 * @return MESHX_SUCCESS on success, MESHX_INVALID_ARG if @p cb is NULL, or MESHX_NO_MEM if full.
 */
meshx_err_t meshx_plat_ble_register_mfg_data_cb(meshx_plat_ble_mfg_data_cb_t cb)
{
    if (!cb)
    {
        return MESHX_INVALID_ARG;
    }

    for (size_t i = 0; i < s_esp_mfg_cb_count; i++)
    {
        if (s_esp_mfg_cbs[i] == cb)
        {
            return MESHX_SUCCESS;
        }
    }

    if (s_esp_mfg_cb_count >= MESHX_ESP_MAX_BLE_MFG_CBS)
    {
        return MESHX_NO_MEM;
    }

    s_esp_mfg_cbs[s_esp_mfg_cb_count++] = cb;

    if (!s_esp_gap_cb_registered)
    {
#ifdef CONFIG_BLE_MESH_SUPPORT_BLE_SCAN
        esp_err_t err = esp_ble_mesh_register_ble_callback(esp_plat_ble_mesh_ble_cb);
        if (err == ESP_OK)
        {
            esp_ble_mesh_ble_scan_param_t scan_param = {
                .duration = 0,
            };
            esp_err_t scan_err = esp_ble_mesh_start_ble_scanning(&scan_param);
            if (scan_err != ESP_OK)
            {
                /* ESP_ERR_INVALID_STATE (0x103): scanning already active, which is fine */
                if (scan_err != 0x103)
                {
                    MESHX_LOGW(MODULE_ID_COMMON, "esp_ble_mesh_start_ble_scanning failed: %d", scan_err);
                }
            }
            s_esp_gap_cb_registered = true;
        }
        else
        {
            MESHX_LOGW(MODULE_ID_COMMON, "esp_ble_mesh_register_ble_callback failed: %d", err);
        }
#elif defined(CONFIG_BT_BLUEDROID_ENABLED)
        esp_err_t err = esp_ble_gap_register_callback(esp_plat_gap_cb);
        if (err == ESP_OK)
        {
            s_esp_gap_cb_registered = true;
        }
        else
        {
            MESHX_LOGW(MODULE_ID_COMMON, "esp_ble_gap_register_callback failed: %d", err);
        }
#else
        s_esp_gap_cb_registered = true;
#endif
    }

    return MESHX_SUCCESS;
}

/**
 * @brief Broadcast a raw PB-ADV provisioning PDU via BLE advertising (AD type 0x29).
 *
 * @param[in] pb_adv_data  Pointer to PB-ADV PDU payload (1..29 bytes).
 * @param[in] len          Length of @p pb_adv_data in bytes.
 * @return MESHX_SUCCESS on success, MESHX_INVALID_ARG on bad parameters,
 *         MESHX_ERR_NOT_SUPPORTED if BLE Adv is disabled, or MESHX_FAIL on error.
 */
meshx_err_t meshx_plat_ble_adv_pb_adv(const uint8_t *pb_adv_data, uint16_t len)
{
    if (!pb_adv_data || len == 0 || len > 29U)
    {
        return MESHX_INVALID_ARG;
    }

#ifdef CONFIG_BLE_MESH_SUPPORT_BLE_ADV
    esp_ble_mesh_ble_adv_param_t adv_param = {
        .interval       = 0x0020,
        .adv_type       = 0x03, /* ADV_NONCONN_IND */
        .own_addr_type  = BLE_ADDR_TYPE_PUBLIC,
        .peer_addr_type = BLE_ADDR_TYPE_PUBLIC,
        .peer_addr      = {0},
        .duration       = 40,
        .period         = 0,
        .count          = 0,
        .priority       = ESP_BLE_MESH_BLE_ADV_PRIO_HIGH,
    };
    esp_ble_mesh_ble_adv_data_t adv_data = {0};
    adv_data.adv_data[0] = (uint8_t)(len + 1U);
    adv_data.adv_data[1] = 0x29U; /* AD Type: PB-ADV */
    memcpy(&adv_data.adv_data[2], pb_adv_data, len);
    adv_data.adv_data_len = (uint8_t)(len + 2U);

    esp_err_t err = esp_ble_mesh_start_ble_advertising(&adv_param, &adv_data);
    if (err != ESP_OK)
    {
        MESHX_LOGW(MODULE_ID_COMMON, "pb_adv: start_ble_adv err=%d len=%u", (int)err, (unsigned int)len);
    }
    /* Advertising pauses scanning on the shared radio. Restart scanning so
     * PB-ADV replies (Link Ack, TransAck, Capabilities, ...) can be received
     * between retransmissions. */
#ifdef CONFIG_BLE_MESH_SUPPORT_BLE_SCAN
    esp_ble_mesh_stop_ble_scanning();  /* clear stale state after advertising */
    esp_ble_mesh_ble_scan_param_t scan_param = {
        .duration = 0,
    };
    esp_err_t scan_err = esp_ble_mesh_start_ble_scanning(&scan_param);
    if (scan_err != ESP_OK)
    {
        /* ESP_ERR_INVALID_STATE (0x103): scanning already active after an
         * advertising burst, which is expected — treat as success. */
        if (scan_err != 0x103)
        {
            MESHX_LOGW(MODULE_ID_COMMON, "pb_adv: restart scan err=%d", (int)scan_err);
        }
    }
#endif
    return (err == ESP_OK) ? MESHX_SUCCESS : MESHX_FAIL;
#else
    (void)pb_adv_data;
    (void)len;
    return MESHX_ERR_NOT_SUPPORTED;
#endif
}

/**
 * @brief Register a callback for incoming PB-ADV packets (AD type 0x29).
 *
 * @param[in] cb  Callback invoked with PB-ADV payload, length, and RSSI.
 * @return MESHX_SUCCESS on success.
 */
meshx_err_t meshx_plat_ble_register_pb_adv_cb(esp_plat_pb_adv_cb_t cb)
{
    s_esp_pb_adv_cb = cb;
#ifdef CONFIG_BT_BLUEDROID_ENABLED
    esp_ble_gap_register_callback(esp_plat_gap_cb);
#endif
    if (!s_esp_gap_cb_registered)
    {
#ifdef CONFIG_BLE_MESH_SUPPORT_BLE_SCAN
        esp_err_t err = esp_ble_mesh_register_ble_callback(esp_plat_ble_mesh_ble_cb);
        if (err == ESP_OK)
        {
            s_esp_gap_cb_registered = true;
        }
        else
        {
            MESHX_LOGW(MODULE_ID_COMMON, "esp_ble_mesh_register_ble_callback failed: %d", err);
        }
#endif
    }
#ifdef CONFIG_BLE_MESH_SUPPORT_BLE_SCAN
    /* (Re)start BLE scanning so PB-ADV PDUs can be received on every
     * registration. Scanning may have silently stopped after a prior
     * advertising burst, so always kick it again here. */
    esp_ble_mesh_ble_scan_param_t scan_param = {
        .duration = 0,
    };
    esp_err_t scan_err = esp_ble_mesh_start_ble_scanning(&scan_param);
    if (scan_err != ESP_OK)
    {
        /* ESP_ERR_INVALID_STATE (0x103): scanning already active, which is fine */
        if (scan_err != 0x103)
        {
            MESHX_LOGW(MODULE_ID_COMMON, "esp_ble_mesh_start_ble_scanning failed: %d", scan_err);
        }
    }
    else
    {
        MESHX_LOGD(MODULE_ID_COMMON, "BLE scanning (re)started for PB-ADV RX");
    }
#endif
    return MESHX_SUCCESS;
}

typedef struct {
    uint8_t *data;
    uint16_t len;
    uint16_t size;
    uint8_t *__buf;
} esp_mesh_net_buf_simple_t;

extern void __real_bt_mesh_pb_adv_recv(void *buf);

/**
 * @brief Linker wrapper around @c bt_mesh_pb_adv_recv to forward AD 0x29 PDUs to MeshX.
 *
 * @param[in] buf  Pointer to ESP-BLE-Mesh @c net_buf_simple containing the PB-ADV PDU.
 */
void __wrap_bt_mesh_pb_adv_recv(void *buf)
{
    if (buf != NULL && s_esp_pb_adv_cb != NULL)
    {
        const esp_mesh_net_buf_simple_t *nb = (const esp_mesh_net_buf_simple_t *)buf;
        if (nb->data != NULL && nb->len > 0U)
        {
            s_esp_pb_adv_cb(nb->data, nb->len, 0);
        }
    }
    __real_bt_mesh_pb_adv_recv(buf);
}
