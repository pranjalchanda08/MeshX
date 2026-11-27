/**
 * Copyright (c) 2024 - 2025 MeshX
 *
 * @file esp_platform_ble_mesh.c
 * @brief This file contains platform-specific implementations for BLE Mesh functionality
 *        on the ESP32 using the MeshX framework. It provides APIs for managing BLE Mesh
 *        models, compositions, provisioning, and initialization.
 *
 *        The functions in this file handle tasks such as checking group subscriptions,
 *        creating and deleting model publications, managing model IDs, initializing
 *        compositions, and setting up BLE Mesh provisioning and node configurations.
 *
 * @author Pranjal Chanda
 *
 */
#include "string.h"
#include <errno.h>
#include <stdint.h>
#include "esp_bt_device.h"
#include "esp_mac.h"
#include "ble_mesh_plat_init.h"
#include "interface/meshx_platform.h"
#include "interface/logging/meshx_log.h"
#include "interface/rtos/meshx_rtos_utils.h"
#include "interface/ble_mesh/meshx_ble_mesh_cmn.h"
#include "interface/ble_mesh/server/meshx_ble_mesh_prov_srv.h"
#include "meshx_platform_ble_mesh.h"
#include "meshx_api.h"
#include "island/meshx_island_subnet_coex.h"

meshx_err_t meshx_is_group_subscribed(const meshx_model_t *p_model, uint16_t addr)
{
    const uint16_t * res = esp_ble_mesh_is_model_subscribed_to_group(p_model->p_model, addr);
    if(res != NULL)
        return MESHX_SUCCESS;

    return MESHX_FAIL;
}
meshx_err_t meshx_plat_create_model_pub(void ** p_pub, uint16_t nmax)
{
    if(!p_pub)
        return MESHX_INVALID_ARG;

    return MESHX_CALLOC(p_pub, nmax, sizeof(MESHX_MODEL_PUB));
}

meshx_err_t meshx_plat_del_model_pub(void ** p_pub)
{
    if (!p_pub)
        return MESHX_INVALID_ARG;

    return MESHX_FREE(p_pub);
}

meshx_err_t meshx_plat_client_create(meshx_ptr_t p_model, meshx_ptr_t* p_pub, meshx_ptr_t* p_cli, uint16_t model_id)
{
    if (!p_model || !p_pub || !p_cli)
    {
        return MESHX_INVALID_ARG; // Invalid arguments
    }
    meshx_err_t err = MESHX_SUCCESS;

    /* SIG On OFF Init */
    memcpy((meshx_ptr_t)&(((MESHX_MODEL *)p_model)->model_id), &model_id, sizeof(model_id));

    // Create the publication context for the model
    err = meshx_plat_create_model_pub(p_pub, 1);
    if (err)
    {
        return meshx_plat_del_model_pub(p_pub); // Clean up on error
    }

    // Allocate memory for the generic client model
    err = MESHX_CALLOC(p_cli, 1, sizeof(MESHX_CLIENT));
    if (err != MESHX_SUCCESS)
    {
        return MESHX_NO_MEM; // Memory allocation failed
    }

    // Initialize the generic client model
    ((MESHX_MODEL *)p_model)->user_data = *p_cli;

    meshx_ptr_t*temp = (meshx_ptr_t*)&((MESHX_MODEL *)p_model)->pub;

    *temp = *p_pub;

    return MESHX_SUCCESS; // Successfully created the model and publication context
}

meshx_err_t meshx_plat_client_delete(meshx_ptr_t p_model, meshx_ptr_t* p_pub, meshx_ptr_t* p_cli)
{
    if (!p_model || !p_pub || !p_cli)
    {
        return MESHX_INVALID_ARG; // Invalid arguments
    }

    meshx_plat_del_model_pub(p_pub);

    MESHX_FREE(p_cli);

    return MESHX_SUCCESS;
}

meshx_err_t meshx_get_model_id(meshx_ptr_t p_model, uint16_t *model_id)
{
    if(!p_model)
        return MESHX_INVALID_ARG;

    MESHX_MODEL * model = (MESHX_MODEL *)p_model;
    *model_id = model->model_id;

    return MESHX_SUCCESS;
}

meshx_err_t meshx_create_plat_composition(meshx_ptr_t* p_comp)
{
    if(!p_comp)
        return MESHX_INVALID_ARG;

    return MESHX_MALLOC(p_comp, sizeof(MESHX_COMPOSITION));
}

meshx_err_t meshx_plat_add_element_to_composition(
    uint16_t index,
    meshx_ptr_t p_element_list,
    meshx_ptr_t p_sig_models,
    meshx_ptr_t p_ven_models,
    uint8_t sig_cnt,
    uint8_t ven_cnt
) {
    if (!p_element_list) {
        return MESHX_INVALID_ARG;
    }

    MESHX_LOGI(MODULE_ID_BLE_MESH_ELEMENT, "Plat Add Element [%d]: SIG=%d (ptr=0x%x), VEN=%d (ptr=0x%x)",
               index, sig_cnt, (uint32_t)(uintptr_t)p_sig_models, ven_cnt, (uint32_t)(uintptr_t)p_ven_models);

    MESHX_ELEMENT* element = (MESHX_ELEMENT*)(p_element_list) + index;
    element->sig_models = p_sig_models;
    element->vnd_models = p_ven_models;

    memcpy((meshx_ptr_t)&(element->sig_model_count), &sig_cnt, sizeof(uint8_t));
    memcpy((meshx_ptr_t)&(element->vnd_model_count), &ven_cnt, sizeof(uint8_t));

    return MESHX_SUCCESS;
}

meshx_err_t meshx_plat_composition_init(
    meshx_ptr_t p_composition,
    meshx_ptr_t p_elements,
    uint16_t cid,
    uint16_t pid,
    uint16_t element_idx
)
{
    if(!p_composition)
        return MESHX_INVALID_ARG;

    MESHX_COMPOSITION * composition = (MESHX_COMPOSITION *) p_composition;
    composition->cid = cid;
    composition->pid = pid;
    composition->element_count = element_idx;
    composition->elements = p_elements;

    return MESHX_SUCCESS;
}

uint16_t g_force_provisioned_addr = 0;

meshx_err_t meshx_get_base_element_id(uint16_t *base_el_id)
{
    if (!base_el_id)
    {
        return MESHX_INVALID_ARG;
    }

    if (g_force_provisioned_addr != 0)
    {
        *base_el_id = g_force_provisioned_addr;
    }
    else
    {
        *base_el_id = esp_ble_mesh_get_primary_element_address();
    }

    return MESHX_SUCCESS;
}

meshx_err_t meshx_platform_get_mac(uint8_t *mac)
{
    if (mac == NULL) {
        return MESHX_INVALID_ARG;
    }

    const uint8_t *mac_addr = esp_bt_dev_get_address();
    if (mac_addr != NULL) {
        memcpy(mac, mac_addr, MESHX_BD_ADDR_LEN);
        return MESHX_SUCCESS;
    }

    if (esp_read_mac(mac, ESP_MAC_BT) != ESP_OK) {
        MESHX_LOGE(MODULE_ID_COMMON, "Failed to get device MAC address");
        return MESHX_ERR_PLAT;
    }

    return MESHX_SUCCESS;
}

meshx_err_t meshx_platform_bt_init(void)
{
    esp_err_t err = bluetooth_init();
    if (err) {
        return MESHX_ERR_PLAT;
    }

    return MESHX_SUCCESS;
}

meshx_err_t meshx_plat_ble_mesh_init(const meshx_prov_params_t *prov_cfg, meshx_ptr_t comp)
{
    if(comp == NULL || prov_cfg == NULL)
        return MESHX_INVALID_ARG;

    meshx_err_t err = MESHX_SUCCESS;

    /* Initialize BLE Mesh Provisioner */
    MESHX_PROV *p_prov = NULL;

    p_prov = (MESHX_PROV *)meshx_plat_get_prov();
    if(p_prov == NULL)
    {
        MESHX_LOGE(MODULE_ID_MODEL_SERVER, "Failed to get provisioning instance");
        return MESHX_ERR_PLAT;
    }
    err = esp_ble_mesh_init(p_prov, comp);
    if(err)
    {
        MESHX_LOGE(MODULE_ID_MODEL_SERVER, "Failed to initialize mesh stack");
        return err;
    }

    /* Initialize Vendor Model UVP Pipeline */
    err = meshx_plat_ven_srv_init();
    if(err)
    {
        MESHX_LOGE(MODULE_ID_MODEL_SERVER, "Failed to initialize vendor model pipeline");
        return err;
    }

    MESHX_LOGD(MODULE_ID_MODEL_SERVER, "Setting device name: %s", prov_cfg->node_name);
    err = esp_ble_mesh_set_unprovisioned_device_name((char*)prov_cfg->node_name);
    if(err)
    {
        MESHX_LOGE(MODULE_ID_MODEL_SERVER, "Failed to set device name (err: %d)", err);
        return err;
    }

    /*
     * Boot-Time Beacon Gating (Milestone 1 / ZGB-001 / ZGB-010):
     * Only enable unprovisioned beaconing if the node is NOT provisioned.
     * When already provisioned, gating unprovisioned beaconing prevents illegal
     * unprovisioned advertising and stack conflicts on reboot.
     */
    if (!meshx_prov_srv_is_provisioned() && !esp_ble_mesh_node_is_provisioned())
    {
        esp_ble_mesh_prov_bearer_t bearers = ESP_BLE_MESH_PROV_ADV;
#if defined(CONFIG_BLE_MESH_PB_GATT)
        bearers = (esp_ble_mesh_prov_bearer_t)(bearers | ESP_BLE_MESH_PROV_GATT);
#endif

        MESHX_LOGD(MODULE_ID_MODEL_SERVER, "Enabling provisioning with bearers: 0x%02x", bearers);
        err = esp_ble_mesh_node_prov_enable(bearers);
        if(err)
        {
            MESHX_LOGE(MODULE_ID_MODEL_SERVER, "Failed to enable mesh node (err: %d)", err);
            return err;
        }
        MESHX_LOGI(MODULE_ID_MODEL_SERVER, "Unprovisioned beaconing enabled on boot");
    }
    else
    {
        uint16_t primary_addr = esp_ble_mesh_get_primary_element_address();
        MESHX_LOGI(MODULE_ID_MODEL_SERVER, "Node already provisioned (addr: 0x%04X); unprovisioned beaconing gated on boot", primary_addr);
        if (meshx_get_node_addr() == MESHX_ADDR_UNASSIGNED && primary_addr != MESHX_ADDR_UNASSIGNED)
        {
            meshx_prov_srv_param_t prov_srv_param;
            memset(&prov_srv_param, 0, sizeof(meshx_prov_srv_param_t));
            prov_srv_param.prov_evt = MESHX_NODE_PROV_COMPLETE_EVT;
            prov_srv_param.param.node_prov_complete.addr = primary_addr;
            meshx_prov_srv_notify_plat_event(&prov_srv_param);
        }
    }
    MESHX_LOGD(MODULE_ID_MODEL_SERVER, "BLE Mesh Node initialized");
    return MESHX_SUCCESS;
}

meshx_err_t meshx_plat_net_key_get(uint16_t net_key_id, uint8_t *key_out)
{
    if (!key_out)
    {
        return MESHX_INVALID_ARG;
    }

    const uint8_t *key = esp_ble_mesh_node_get_local_net_key(net_key_id);
    if (!key)
    {
        return MESHX_NOT_FOUND;
    }

    memcpy(key_out, key, MESHX_KEY_LEN);
    return MESHX_SUCCESS;
}

meshx_err_t meshx_plat_net_key_add(const uint8_t *key, uint16_t net_key_id)
{
    if (!key)
    {
        return MESHX_INVALID_ARG;
    }

    esp_err_t err = esp_ble_mesh_node_add_local_net_key(key, net_key_id);
    if (err != ESP_OK)
    {
        MESHX_LOGE(MODULE_ID_MODEL_SERVER, "esp_ble_mesh_node_add_local_net_key failed: %d", err);
        return MESHX_FAIL;
    }

    return MESHX_SUCCESS;
}

extern int bt_mesh_pre_provision(const meshx_key_t net_key, uint16_t net_idx,
                                 uint8_t flags, uint32_t iv_index,
                                 uint16_t addr, const meshx_key_t dev_key);
extern void bt_mesh_provision(void);

/**
 * @brief Platform self-provisioning wrapper for Case-2 Anchor nodes on ESP-IDF.
 *
 * Pre-provisions and provisions the local BLE Mesh node stack with generated Network Key,
 * primary unicast address, and Device Key without an external provisioner.
 *
 * @param[in] net_key  16-byte Network Key.
 * @param[in] net_idx  Network Key index.
 * @param[in] addr     Primary element unicast address (0x0001).
 * @param[in] dev_key  16-byte self Device Key.
 *
 * @return MESHX_SUCCESS on success, MESHX_INVALID_ARG on bad arguments, or MESHX_FAIL on error.
 */
meshx_err_t meshx_plat_self_provision(const meshx_key_t net_key, uint16_t net_idx, uint16_t addr, const meshx_key_t dev_key)
{
    if (!net_key || !dev_key || addr == MESHX_ADDR_UNASSIGNED)
    {
        return MESHX_INVALID_ARG;
    }

    uint8_t flags = 0;
    uint32_t iv_index = 0;

    int ret = bt_mesh_pre_provision(net_key, net_idx, flags, iv_index, addr, dev_key);
    if (ret != 0 && ret != -EALREADY)
    {
        MESHX_LOGE(MODULE_ID_MODEL_SERVER, "bt_mesh_pre_provision failed (err: %d)", ret);
        return MESHX_FAIL;
    }

    bt_mesh_provision();

    /* Disable unprovisioned advertising bearers permanently */
    esp_ble_mesh_node_prov_disable(ESP_BLE_MESH_PROV_ADV | ESP_BLE_MESH_PROV_GATT);

    /* Update internal forced primary address */
    g_force_provisioned_addr = addr;

    /* Notify Prov Server of completion */
    meshx_prov_srv_param_t prov_srv_param;
    memset(&prov_srv_param, 0, sizeof(meshx_prov_srv_param_t));
    prov_srv_param.prov_evt = MESHX_NODE_PROV_COMPLETE_EVT;
    prov_srv_param.param.node_prov_complete.addr    = addr;
    prov_srv_param.param.node_prov_complete.net_idx = net_idx;
    memcpy(prov_srv_param.param.node_prov_complete.net_key, net_key, MESHX_KEY_LEN);
    meshx_prov_srv_notify_plat_event(&prov_srv_param);

    MESHX_LOGI(MODULE_ID_MODEL_SERVER, "ESP-IDF self-provisioning initialized successfully: addr=0x%04X, net_idx=0x%04X", addr, net_idx);
    return MESHX_SUCCESS;
}

/**
 * @brief Add an Application Key to the local ESP-IDF BLE Mesh node stack.
 *
 * @param[in] key         16-byte Application Key buffer.
 * @param[in] net_key_id  Bound Network Key index.
 * @param[in] app_key_id  Application Key index to add.
 *
 * @return MESHX_SUCCESS on success, MESHX_INVALID_ARG on bad arguments, or MESHX_FAIL on error.
 */
meshx_err_t meshx_plat_app_key_add(const uint8_t *key, uint16_t net_key_id, uint16_t app_key_id)
{
    if (!key)
    {
        return MESHX_INVALID_ARG;
    }

    esp_err_t err = esp_ble_mesh_node_add_local_app_key(key, net_key_id, app_key_id);
    if (err != ESP_OK)
    {
        MESHX_LOGE(MODULE_ID_MODEL_SERVER, "esp_ble_mesh_node_add_local_app_key failed: %d", err);
        return MESHX_FAIL;
    }

    return MESHX_SUCCESS;
}

/**
 * @brief Resets the underlying ESP-IDF BLE Mesh stack.
 *
 * Invokes esp_ble_mesh_node_local_reset() to clear all Network Keys, App Keys, sequence numbers,
 * and local node provisioning state. Resets forced primary address cache.
 *
 * @return MESHX_SUCCESS on success.
 */
meshx_err_t meshx_plat_ble_mesh_reset(void)
{
    MESHX_LOGI(MODULE_ID_MODEL_SERVER, "Resetting ESP-IDF BLE Mesh stack via esp_ble_mesh_node_local_reset()");
    esp_err_t err = esp_ble_mesh_node_local_reset();
    g_force_provisioned_addr = 0;
    return (err == ESP_OK) ? MESHX_SUCCESS : MESHX_FAIL;
}

struct bt_mesh_subnet;
extern struct bt_mesh_subnet *bt_mesh_subnet_get(uint16_t net_idx);
extern void bt_mesh_subnet_del(struct bt_mesh_subnet *sub, bool store);

/**
 * @brief Add a BLE Mesh subnet NetKey to the ESP-IDF stack.
 *
 * @param[in] net_idx  NetKey index.
 * @param[in] net_key  16-byte network key material.
 * @return MESHX_SUCCESS on success (including if already present),
 *         MESHX_INVALID_ARG on invalid parameters, or MESHX_FAIL on stack error.
 */
meshx_err_t meshx_plat_subnet_add(uint16_t net_idx, const meshx_key_t net_key)
{
    if (!net_key || net_idx > UINT16_MAX)
    {
        return MESHX_INVALID_ARG;
    }

    if (esp_ble_mesh_node_get_local_net_key(net_idx) != NULL)
    {
        return MESHX_SUCCESS;
    }

    esp_err_t err = esp_ble_mesh_node_add_local_net_key(net_key, net_idx);
    if (err != ESP_OK)
    {
        MESHX_LOGE(MODULE_ID_MODEL_SERVER, "ESP subnet add (0x%03X) failed: %d", net_idx, err);
        return MESHX_FAIL;
    }

    MESHX_LOGI(MODULE_ID_MODEL_SERVER, "ESP subnet added: net_idx=0x%03X", net_idx);
    return MESHX_SUCCESS;
}

/**
 * @brief Remove a secondary BLE Mesh subnet NetKey from the ESP-IDF stack.
 *
 * @param[in] net_idx  Non-primary NetKey index (must be non-zero).
 * @return MESHX_SUCCESS on success, MESHX_INVALID_ARG if net_idx is 0 or out of range,
 *         or MESHX_NOT_FOUND if the subnet does not exist.
 */
meshx_err_t meshx_plat_subnet_del(uint16_t net_idx)
{
    if (net_idx == 0U || net_idx > UINT16_MAX)
    {
        return MESHX_INVALID_ARG;
    }

    struct bt_mesh_subnet *sub = bt_mesh_subnet_get(net_idx);
    if (!sub)
    {
        return MESHX_NOT_FOUND;
    }

    bt_mesh_subnet_del(sub, true);
    MESHX_LOGI(MODULE_ID_MODEL_SERVER, "ESP subnet deleted: net_idx=0x%03X", net_idx);
    return MESHX_SUCCESS;
}

/**
 * @brief Enable or disable ESP-IDF subnet bridging after validating primary subnet presence.
 *
 * @param[in] enable  True to enable subnet bridging, false to disable.
 * @return MESHX_SUCCESS on success, MESHX_INVALID_STATE if primary subnet 0 is missing,
 *         or an error code from the coexistence PAL.
 */
meshx_err_t meshx_plat_subnet_bridge_set(bool enable)
{
    if (enable && esp_ble_mesh_node_get_local_net_key(0U) == NULL)
    {
        return MESHX_INVALID_STATE;
    }
    return meshx_subnet_coex_pal_bridge_set(enable);
}

/**
 * @brief Register a subnet bridging rule in the coexistence PAL after verifying both subnets exist.
 *
 * @param[in] rule  Pointer to the subnet bridging rule descriptor.
 * @return MESHX_SUCCESS on success, MESHX_INVALID_ARG if rule is NULL,
 *         MESHX_NOT_FOUND if either subnet does not exist, or a PAL error code.
 */
meshx_err_t meshx_plat_subnet_bridge_rule_add(const meshx_bridge_rule_t *rule)
{
    if (!rule)
    {
        return MESHX_INVALID_ARG;
    }
    if (esp_ble_mesh_node_get_local_net_key(rule->net_idx_1) == NULL ||
        esp_ble_mesh_node_get_local_net_key(rule->net_idx_2) == NULL)
    {
        return MESHX_NOT_FOUND;
    }

    return meshx_subnet_coex_pal_bridge_rule_add(rule);
}
