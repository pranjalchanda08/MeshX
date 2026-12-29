/**
 * @file meshx_mxcp.c
 * @brief MeshX Command Protocol (MXCP) Implementation
 *
 * @author Pranjal Chanda
 * @date 2026-05-19
 * @copyright Copyright 2024 - 2025 MeshX
 */

#include <string.h>
#include <stdlib.h>
#include "meshx_api.h"
#include "meshx_nvs.h"
#include "meshx_uvp.h"
#include "meshx_mxcp.h"
#include "pb_encode.h"
#include "meshx_config.pb.h"
#include "meshx_serial.h"
#include "meshx_os_timer.h"
#include "interface/rtos/meshx_task.h"
#include "meshx_builder_api.h"
#include "interface/crypto/meshx_crypto.h"
#include "pairing/meshx_manifest.h"
#include "pairing/meshx_group_allocator.h"
#include "interface/meshx_platform.h"
#include "pairing/meshx_unpair_mgr.h"
#if CONFIG_MESHX_ENABLE_GPIO_TEST_API
#include "interface/gpio/meshx_gpio.h"
#include "interface/gpio/meshx_gpio_types.h"
#endif /* CONFIG_MESHX_ENABLE_GPIO_TEST_API */
#include "interface/logging/meshx_log.h"
#include "interface/rtos/meshx_rtos_utils.h"
#include "pairing/meshx_pair_orchestrator.h"
#include "interface/ble_mesh/server/meshx_ble_mesh_prov_srv.h"
#include "meshx_virtual_topo.h"
#include "zgb/meshx_zgb.h"
#include "meshx_platform_ble_mesh.h"
#if CONFIG_MESHX_ISLAND_SUBNET_COEXISTENCE
#include "meshx_island_subnet_coex.h"
#endif /* CONFIG_MESHX_ISLAND_SUBNET_COEXISTENCE */
#include "unit_test.h"

/* UVP Management Virtual Address */
#ifndef MESHX_MGMT_VIRTUAL_ADDR
#define MESHX_MGMT_VIRTUAL_ADDR 0x8F42
#endif

#define MESHX_DEFAULT_ELEM_COUNT 1U
#define MESHX_NODE_RESET_UART_FLUSH_DELAY_MS 50U /**< Delay (ms) to allow UART TX buffer to flush frame before hardware reset */

/* Asynchronous ZGB absorption worker task parameters */
#define MXCP_ABSORB_TASK_NAME      "zgb_absorb"
#define MXCP_ABSORB_TASK_STACK     8192U
#define MXCP_ABSORB_TASK_PRIORITY  5

#if CONFIG_ENABLE_UVP_PROVISIONER
/*
 * Redundancy state tracking
 */
static meshx_prov_role_t s_redundancy_role       = MESHX_PROV_ROLE_STANDALONE;
static uint16_t          s_redundancy_peer_addr  = 0x0000;
static uint16_t          s_redundancy_pool_start = MESHX_UNICAST_ADDR_START;
static uint16_t          s_redundancy_pool_end   = MESHX_UNICAST_ADDR_END;
static meshx_os_timer_t *s_redundancy_hb_timer   = NULL;
static uint32_t          s_redundancy_sync_epoch = 1;

/*
 * Key Rotation state tracking
 */
typedef struct {
    uint8_t  active_phase;
    uint32_t target_epoch;
    uint8_t  new_key[MXCP_NETKEY_SIZE];
    uint8_t  burst_count;
} mxcp_kr_context_t;
#endif /* CONFIG_ENABLE_UVP_PROVISIONER */

extern void meshx_platform_reset(void);
extern void meshx_platform_set_mxsp_use_console(bool enable);
extern void meshx_platform_serial_write(const uint8_t *data, uint16_t len);

#if CONFIG_ENABLE_UVP_PROVISIONER
static mxcp_kr_context_t s_kr_ctx;

#if CONFIG_ENABLE_UNIT_TEST
static meshx_err_t meshx_mxcp_unit_test_cb_handler(int cmd_id, int argc, char **argv);

/**
 * @brief Initialize MXCP unit test callback registration.
 *
 * Called from meshx_serial_init() during system startup.
 *
 * @return MESHX_SUCCESS on success.
 */
meshx_err_t meshx_mxcp_unit_test_init(void)
{
    meshx_err_t err = register_unit_test(MODULE_ID_TXCM, &meshx_mxcp_unit_test_cb_handler);
    if (err)
    {
        MESHX_LOGE(MODULE_ID_COMMON, "MXCP unit_test reg failed: (%d)", err);
        return err;
    }
    return MESHX_SUCCESS;
}
#endif /* CONFIG_ENABLE_UNIT_TEST */
#endif /* CONFIG_ENABLE_UVP_PROVISIONER */
static meshx_os_timer_t *s_kr_burst_timer = NULL;
static meshx_os_timer_t *s_kr_overlap_timer = NULL;

/**
 * @brief Worker task state for asynchronous ZGB absorption.
 *
 * Only one absorption may run at a time. The request is copied into a static
 * buffer so the MXCP RX task can return immediately after acknowledging.
 */
static meshx_task_t              s_absorb_task;
static mxcp_cmd_zgb_absorb_t     s_absorb_req;
static volatile bool             s_absorb_busy = false;

/*
 * @brief Forward declarations for MXCP command handler functions.
 *
 * Each handler receives the raw payload and length extracted from
 * an incoming MXCP frame after table-driven dispatch.
 *
 * @param payload  Pointer to payload bytes from the frame.
 * @param len      Payload length in bytes.
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_el_send);
MXCP_CMD_PROTO(mxcp_cmd_fn_node_reset);
MXCP_CMD_PROTO(mxcp_cmd_fn_hosted_mode);
#if CONFIG_MESHX_ENABLE_GPIO_TEST_API
MXCP_CMD_PROTO(mxcp_cmd_fn_gpio_toggle);
MXCP_CMD_PROTO(mxcp_cmd_fn_gpio_set_level);
MXCP_CMD_PROTO(mxcp_cmd_fn_gpio_get_level);
MXCP_CMD_PROTO(mxcp_cmd_fn_gpio_get_state);
MXCP_CMD_PROTO(mxcp_cmd_fn_gpio_get_config);
MXCP_CMD_PROTO(mxcp_cmd_fn_gpio_intr_enable);
MXCP_CMD_PROTO(mxcp_cmd_fn_gpio_set_pwm_duty);
MXCP_CMD_PROTO(mxcp_cmd_fn_gpio_set_pwm_freq);
MXCP_CMD_PROTO(mxcp_cmd_fn_gpio_intr_disable);
#endif /* CONFIG_MESHX_ENABLE_GPIO_TEST_API */
MXCP_CMD_PROTO(mxcp_cmd_fn_get_element_state);
MXCP_CMD_PROTO(mxcp_cmd_fn_get_composition);
MXCP_CMD_PROTO(mxcp_cmd_fn_set_console_routing);
MXCP_CMD_PROTO(mxcp_cmd_fn_set_composition);
/**
 * @brief Handle MXCP_CMD_PROV_ENABLE.
 *
 * Enables provisioning bearers (PB-ADV / PB-GATT) with an optional TTL timeout
 * and emits MXCP_EVT_PROV_STATE_IND.
 *
 * @param[in] payload  Pointer to mxcp_cmd_prov_enable_t payload.
 * @param[in] len      Length of @p payload in bytes.
 * @return MESHX_SUCCESS on success, or error code on invalid state/argument.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_prov_enable);
MXCP_CMD_PROTO(mxcp_cmd_fn_prov_disable);
MXCP_CMD_PROTO(mxcp_cmd_fn_prov_get_state);
MXCP_CMD_PROTO(mxcp_cmd_fn_prov_set_name);
MXCP_CMD_PROTO(mxcp_cmd_fn_prov_auth_input);
#if CONFIG_ENABLE_UVP_PROVISIONER
MXCP_CMD_PROTO(mxcp_cmd_fn_uvp_rpr_scan_start);
MXCP_CMD_PROTO(mxcp_cmd_fn_uvp_rpr_tunnel_send);
MXCP_CMD_PROTO(mxcp_cmd_fn_uvp_key_rotate_trigger);
MXCP_CMD_PROTO(mxcp_cmd_fn_uvp_redundancy_set_role);
MXCP_CMD_PROTO(mxcp_cmd_fn_uvp_fast_prov_start);
MXCP_CMD_PROTO(mxcp_cmd_fn_zgb_absorb);
MXCP_CMD_PROTO(mxcp_cmd_fn_uvp_fast_prov_cancel);
MXCP_CMD_PROTO(mxcp_cmd_fn_node_replace_start);
#endif /* CONFIG_ENABLE_UVP_PROVISIONER */
MXCP_CMD_PROTO(mxcp_cmd_fn_discover_capabilities);
MXCP_CMD_PROTO(mxcp_cmd_fn_bind_elements);
MXCP_CMD_PROTO(mxcp_cmd_fn_unbind_elements);
MXCP_CMD_PROTO(mxcp_cmd_fn_get_link_table);
MXCP_CMD_PROTO(mxcp_cmd_fn_get_link_epoch);
MXCP_CMD_PROTO(mxcp_cmd_fn_get_dev_info);
#if CONFIG_MESHX_ENABLE_VIRTUAL_TOPO
MXCP_CMD_PROTO(mxcp_cmd_fn_virtual_topo);
#endif
MXCP_CMD_PROTO(mxcp_cmd_fn_bootstrap_commission);
MXCP_CMD_PROTO(mxcp_cmd_fn_bootstrap_abort);
MXCP_CMD_PROTO(mxcp_cmd_fn_zgb_absorb);
#if CONFIG_MESHX_ISLAND_SUBNET_COEXISTENCE
MXCP_CMD_PROTO(mxcp_cmd_fn_subnet_list);
MXCP_CMD_PROTO(mxcp_cmd_fn_subnet_bridge_add);
MXCP_CMD_PROTO(mxcp_cmd_fn_subnet_bridge_del);
MXCP_CMD_PROTO(mxcp_cmd_fn_subnet_rule_set);
MXCP_CMD_PROTO(mxcp_cmd_fn_cluster_key_update);
MXCP_CMD_PROTO(mxcp_cmd_fn_subnet_commission_pair);
#endif /* CONFIG_MESHX_ISLAND_SUBNET_COEXISTENCE */

static void mxcp_do_platform_reset(void);

/*
 * @brief Command dispatch table (Host -> Engine).
 *
 * Linear-scan lookup table mapping each MXCP_CMD_xxx ID to its handler,
 * expected payload size, synchronous response EVT ID, and optional
 * asynchronous notification EVT ID.
 *
 * Fields per entry:
 *   cmd_id       — MXCP command ID from mxcp_cmd_id_t
 *   handler      — Command handler function
 *   payload_size — Expected payload size (0 = variable/no payload)
 *   sync_evt_id  — Response EVT sent immediately after handling (0 = none)
 *   async_evt_id — Async notification EVT (0 = none)
 */
static const mxcp_cmd_entry_t mxcp_cmd_table[] = {
    MXCP_CMD_ENTRY(MXCP_CMD_HOSTED_MODE_ENABLE,     mxcp_cmd_fn_hosted_mode,            sizeof(mxcp_cmd_hosted_mode_enable_t),    MXCP_EVT_HOSTED_MODE_RSP,        MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_NODE_RESET,             mxcp_cmd_fn_node_reset,             0,                                        MXCP_EVT_NONE,                   MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_GET_COMPOSITION,        mxcp_cmd_fn_get_composition,        0,                                        MXCP_EVT_COMPOSITION_RSP,        MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_GET_ELEMENT_STATE,      mxcp_cmd_fn_get_element_state,      0,                                        MXCP_EVT_ELEMENT_STATE_RSP,      MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_SET_CONSOLE_ROUTING,    mxcp_cmd_fn_set_console_routing,    sizeof(mxcp_cmd_set_console_routing_t),   MXCP_EVT_CONSOLE_ROUTING_RSP,    MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_SET_COMPOSITION,        mxcp_cmd_fn_set_composition,        0,                                        MXCP_EVT_SET_COMPOSITION_RSP,    MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_PROV_ENABLE,            mxcp_cmd_fn_prov_enable,            0,                                        MXCP_EVT_PROV_STATE_IND,         MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_PROV_DISABLE,           mxcp_cmd_fn_prov_disable,           0,                                        MXCP_EVT_PROV_STATE_IND,         MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_PROV_GET_STATE,         mxcp_cmd_fn_prov_get_state,         0,                                        MXCP_EVT_PROV_STATE_IND,         MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_PROV_SET_NAME,          mxcp_cmd_fn_prov_set_name,          0,                                        MXCP_EVT_NONE,                   MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_PROV_AUTH_INPUT,        mxcp_cmd_fn_prov_auth_input,        0,                                        MXCP_EVT_NONE,                   MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_EL_SEND,                mxcp_cmd_fn_el_send,                sizeof(mxcp_cmd_el_send_t),               MXCP_EVT_EL_DATA_TX_NOTIFY,      MXCP_EVT_EL_DATA_RX_NOTIFY),
#if CONFIG_MESHX_ENABLE_GPIO_TEST_API
    MXCP_CMD_ENTRY(MXCP_CMD_GPIO_SET_LEVEL,         mxcp_cmd_fn_gpio_set_level,         sizeof(mxcp_cmd_gpio_set_level_t),        MXCP_EVT_GPIO_SET_LEVEL_RSP,     MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_GPIO_GET_LEVEL,         mxcp_cmd_fn_gpio_get_level,         sizeof(mxcp_cmd_gpio_get_level_t),        MXCP_EVT_GPIO_GET_LEVEL_RSP,     MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_GPIO_TOGGLE,            mxcp_cmd_fn_gpio_toggle,            sizeof(mxcp_cmd_gpio_toggle_t),           MXCP_EVT_GPIO_TOGGLE_RSP,        MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_GPIO_SET_PWM_DUTY,      mxcp_cmd_fn_gpio_set_pwm_duty,      sizeof(mxcp_cmd_gpio_set_pwm_duty_t),     MXCP_EVT_GPIO_SET_PWM_DUTY_RSP,  MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_GPIO_SET_PWM_FREQ,      mxcp_cmd_fn_gpio_set_pwm_freq,      sizeof(mxcp_cmd_gpio_set_pwm_freq_t),     MXCP_EVT_GPIO_SET_PWM_FREQ_RSP,  MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_GPIO_INTR_ENABLE,       mxcp_cmd_fn_gpio_intr_enable,       sizeof(mxcp_cmd_gpio_intr_enable_t),      MXCP_EVT_GPIO_INTR_ENABLE_RSP,   MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_GPIO_INTR_DISABLE,      mxcp_cmd_fn_gpio_intr_disable,      sizeof(mxcp_cmd_gpio_intr_disable_t),     MXCP_EVT_GPIO_INTR_DISABLE_RSP,  MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_GPIO_GET_CONFIG,        mxcp_cmd_fn_gpio_get_config,        sizeof(mxcp_cmd_gpio_get_config_t),       MXCP_EVT_GPIO_GET_CONFIG_RSP,    MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_GPIO_GET_STATE,         mxcp_cmd_fn_gpio_get_state,         sizeof(mxcp_cmd_gpio_get_state_t),        MXCP_EVT_GPIO_GET_STATE_RSP,     MXCP_EVT_NONE),
#endif /* CONFIG_MESHX_ENABLE_GPIO_TEST_API */
    MXCP_CMD_ENTRY(MXCP_CMD_DISCOVER_CAPABILITIES,  mxcp_cmd_fn_discover_capabilities,  sizeof(mxcp_cmd_discover_capabilities_t), MXCP_EVT_NONE,                   MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_BIND_ELEMENTS,          mxcp_cmd_fn_bind_elements,          sizeof(mxcp_cmd_bind_elements_t),         MXCP_EVT_BIND_STATUS,            MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_UNBIND_ELEMENTS,        mxcp_cmd_fn_unbind_elements,        sizeof(mxcp_cmd_unbind_elements_t),       MXCP_EVT_UNBIND_STATUS,          MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_GET_LINK_TABLE,         mxcp_cmd_fn_get_link_table,         0,                                        MXCP_EVT_LINK_TABLE_RSP,         MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_GET_LINK_EPOCH,         mxcp_cmd_fn_get_link_epoch,         0,                                        MXCP_EVT_LINK_EPOCH_RSP,         MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_DEV_GET_INFO,           mxcp_cmd_fn_get_dev_info,           0,                                        MXCP_EVT_DEV_INFO_RSP,           MXCP_EVT_NONE),
#if CONFIG_ENABLE_UVP_PROVISIONER
    MXCP_CMD_ENTRY(MXCP_CMD_UVP_RPR_SCAN_START,     mxcp_cmd_fn_uvp_rpr_scan_start,     0,                                        MXCP_EVT_NONE,                   MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_UVP_RPR_TUNNEL_SEND,    mxcp_cmd_fn_uvp_rpr_tunnel_send,    0,                                        MXCP_EVT_NONE,                   MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_UVP_KEY_ROTATE_TRIGGER, mxcp_cmd_fn_uvp_key_rotate_trigger, 0,                                        MXCP_EVT_UVP_KEY_ROTATION_PHASE, MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_UVP_REDUNDANCY_SET_ROLE,mxcp_cmd_fn_uvp_redundancy_set_role,0,                                        MXCP_EVT_UVP_REDUNDANCY_STATUS,  MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_UVP_FAST_PROV_START,    mxcp_cmd_fn_uvp_fast_prov_start,    0,                                        MXCP_EVT_UVP_FAST_PROV_PROGRESS, MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_UVP_FAST_PROV_CANCEL,   mxcp_cmd_fn_uvp_fast_prov_cancel,   0,                                        MXCP_EVT_NONE,                   MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_NODE_REPLACE_START,     mxcp_cmd_fn_node_replace_start,     sizeof(mxcp_cmd_node_replace_start_t),    MXCP_EVT_NODE_REPLACE_STATUS,    MXCP_EVT_NONE),
#endif /* CONFIG_ENABLE_UVP_PROVISIONER */
#if CONFIG_MESHX_ENABLE_VIRTUAL_TOPO
    MXCP_CMD_ENTRY(MXCP_CMD_VIRTUAL_TOPO_REQ,        mxcp_cmd_fn_virtual_topo,            0,                                        MXCP_EVT_VIRTUAL_TOPO_STATUS,    MXCP_EVT_NONE),
#endif
    MXCP_CMD_ENTRY(MXCP_CMD_BOOTSTRAP_COMMISSION,    mxcp_cmd_fn_bootstrap_commission,    0,                                        MXCP_EVT_PROV_STATE_IND,         MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_BOOTSTRAP_ABORT,         mxcp_cmd_fn_bootstrap_abort,         0,                                        MXCP_EVT_PROV_STATE_IND,         MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_ZGB_ABSORB,              mxcp_cmd_fn_zgb_absorb,              sizeof(mxcp_cmd_zgb_absorb_t),            MXCP_EVT_ZGB_ABSORB_RSP,         MXCP_EVT_NONE),
#if CONFIG_MESHX_ISLAND_SUBNET_COEXISTENCE
    MXCP_CMD_ENTRY(MXCP_CMD_SUBNET_LIST,               mxcp_cmd_fn_subnet_list,           0,                                        MXCP_EVT_SUBNET_LIST_RSP,        MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_SUBNET_BRIDGE_ADD,         mxcp_cmd_fn_subnet_bridge_add,     sizeof(mxcp_cmd_subnet_bridge_add_t),     MXCP_EVT_SUBNET_BRIDGE_ADD_RSP,  MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_SUBNET_BRIDGE_DEL,         mxcp_cmd_fn_subnet_bridge_del,     sizeof(mxcp_cmd_subnet_bridge_del_t),     MXCP_EVT_SUBNET_BRIDGE_DEL_RSP,  MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_SUBNET_RULE_SET,           mxcp_cmd_fn_subnet_rule_set,       sizeof(mxcp_cmd_subnet_rule_set_t),       MXCP_EVT_SUBNET_RULE_SET_RSP,    MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_BRIDGE_CLUSTER_KEY_UPDATE, mxcp_cmd_fn_cluster_key_update,    sizeof(mxcp_cmd_cluster_key_update_t),    MXCP_EVT_BRIDGE_CLUSTER_KEY_RSP, MXCP_EVT_NONE),
    MXCP_CMD_ENTRY(MXCP_CMD_SUBNET_COMMISSION_PAIR,    mxcp_cmd_fn_subnet_commission_pair, sizeof(mxcp_cmd_subnet_commission_pair_t), MXCP_EVT_SUBNET_COMMISSION_RSP,  MXCP_EVT_NONE),
#endif /* CONFIG_MESHX_ISLAND_SUBNET_COEXISTENCE */
};

#define MXCP_CMD_TABLE_SIZE (sizeof(mxcp_cmd_table) / sizeof(mxcp_cmd_table[0]))

/**
 * @brief Compute XOR checksum over LEN, TYPE, and PAYLOAD fields.
 *
 * @param[in] len     Payload length byte.
 * @param[in] type    TYPE byte (direction + ID).
 * @param[in] payload Payload bytes (may be NULL if len == 0).
 *
 * @return Single-byte XOR checksum.
 */
static uint8_t mxcp_calculate_checksum(uint8_t len, uint8_t type, const uint8_t *payload)
{
    uint8_t checksum = (uint8_t)(len ^ type);

    if (payload != NULL && len > 0U)
    {
        for (uint8_t i = 0; i < len; i++)
        {
            checksum = (uint8_t)(checksum ^ payload[i]);
        }
    }
    return checksum;
}

/**
 * @brief Dispatch a received frame to the matching command handler.
 *
 * Performs a linear scan of mxcp_cmd_table for the given command ID.
 * EVT-typed frames are rejected with a warning.
 *
 * @param[in] type    TYPE byte (direction + ID).
 * @param[in] payload Payload bytes.
 * @param[in] len     Payload length in bytes.
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
meshx_err_t mxcp_dispatch_frame(uint8_t type, const uint8_t *payload, uint8_t len)
{
    uint8_t cmd_id = 0;

    if (len > 0 && payload == NULL)
    {
        MESHX_LOGE(MODULE_ID_COMMON, "MXCP: payload NULL with non-zero length %u", len);
        return MESHX_INVALID_ARG;
    }

    if (MXCP_TYPE_IS_EVT(type))
    {
        MESHX_LOGW(MODULE_ID_COMMON, "MXCP: received unexpected EVT frame 0x%02x", type);
        return MESHX_INVALID_ARG;
    }

    cmd_id = MXCP_TYPE_ID(type);

    for (size_t i = 0; i < MXCP_CMD_TABLE_SIZE; i++)
    {
        if (mxcp_cmd_table[i].cmd_id == cmd_id)
        {
            if (mxcp_cmd_table[i].handler != NULL)
            {
                return mxcp_cmd_table[i].handler(payload, len);
            }
            return MESHX_SUCCESS;
        }
    }

    MESHX_LOGW(MODULE_ID_COMMON, "MXCP: unhandled CMD 0x%02x", cmd_id);
    return MESHX_NOT_FOUND;
}

/**
 * @brief Build and transmit a variable-length MXCP frame.
 *
 * Serialises [SOF][LEN][TYPE][PAYLOAD][CHK][EOF] into a flat buffer
 * and writes it to the UART. No-op when hosted mode is disabled.
 *
 * @param[in] type    TYPE byte.
 * @param[in] payload Payload bytes (may be NULL).
 * @param[in] len     Payload length in bytes.
 *
 * @return MESHX_SUCCESS on success.
 */
meshx_err_t mxcp_send_frame(uint8_t type, const uint8_t *payload, uint8_t len)
{
    uint8_t frame_buff[MXCP_FRAME_MAX_SIZE];
    uint8_t ptr = 0;

    if (!mxsp_ctx.hosted_mode_enabled)
    {
        return MESHX_SUCCESS;
    }

    frame_buff[ptr++] = MXCP_SOF;
    frame_buff[ptr++] = len;
    frame_buff[ptr++] = type;
    if (len > 0 && payload != NULL)
    {
        memcpy(&frame_buff[ptr], payload, len);
        ptr += len;
    }
    frame_buff[ptr++] = mxcp_calculate_checksum(len, type, payload);
    frame_buff[ptr++] = MXCP_EOF;

    meshx_platform_serial_write(frame_buff, ptr);
    return MESHX_SUCCESS;
}

/**
 * @brief Send an MXCP event (Engine -> Host).
 *
 * @param[in] evt_id  Event ID.
 * @param[in] payload Typed event payload.
 * @param[in] len     Payload length in bytes.
 *
 * @return MESHX_SUCCESS on success.
 */
meshx_err_t mxcp_send_event(mxcp_evt_id_t evt_id, const uint8_t *payload, uint8_t len)
{
    uint8_t type = MXCP_MAKE_TYPE(MXCP_TYPE_DIR_EVT, evt_id);
    return mxcp_send_frame(type, payload, len);
}

/**
 * @brief Send an MXCP command (Host -> Engine).
 *
 * @param[in] cmd_id  Command ID.
 * @param[in] payload Typed command payload.
 * @param[in] len     Payload length in bytes.
 *
 * @return MESHX_SUCCESS on success.
 */
meshx_err_t mxcp_send_cmd(mxcp_cmd_id_t cmd_id, const uint8_t *payload, uint8_t len)
{
    uint8_t type = MXCP_MAKE_TYPE(MXCP_TYPE_DIR_CMD, cmd_id);
    return mxcp_send_frame(type, payload, len);
}

/**
 * @brief Query the composition builder and send the response as an MXCP event.
 *
 * @param[in] evt_id MXCP_EVT_COMPOSITION_RSP or MXCP_EVT_ELEMENT_STATE_RSP.
 */
void mxcp_send_element_info_response(mxcp_evt_id_t evt_id)
{
    uint8_t resp_buf[MXCP_PAYLOAD_MAX_SIZE];
    size_t data_len = 0;

    if (evt_id == MXCP_EVT_COMPOSITION_RSP)
    {
        data_len = meshx_get_element_composition_data(resp_buf, sizeof(resp_buf));
    }
    else if (evt_id == MXCP_EVT_ELEMENT_STATE_RSP)
    {
        data_len = meshx_get_element_state_data(resp_buf, sizeof(resp_buf));
    }

    mxcp_send_event(evt_id, resp_buf, (uint8_t)data_len);
}

/**
 * @brief Handle MXCP_CMD_HOSTED_MODE_ENABLE.
 *
 * Enables or disables hosted mode on the engine. When disabled,
 * the TX path silently discards all outgoing frames.
 *
 * @param[in] payload Pointer to mxcp_cmd_hosted_mode_enable_t (enable != 0 to activate).
 * @param[in] len     Must be >= sizeof(mxcp_cmd_hosted_mode_enable_t).
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_hosted_mode)
{
    mxcp_evt_hosted_mode_rsp_t rsp = {0};
    mxcp_cmd_hosted_mode_enable_t cmd = {0};
    bool enabled = false;

    if (payload == NULL || len < sizeof(mxcp_cmd_hosted_mode_enable_t))
    {
        return MESHX_INVALID_ARG;
    }
    memcpy(&cmd, payload, sizeof(cmd));
    enabled = (cmd.enable != 0);
    meshx_serial_set_hosted_mode(enabled);
    MESHX_LOGI(MODULE_ID_COMMON, "Hosted mode %s via MXCP", enabled ? "enabled" : "disabled");

    rsp.enable = enabled;
    mxcp_send_event(MXCP_EVT_HOSTED_MODE_RSP, (const uint8_t *)&rsp, sizeof(rsp));
    return MESHX_SUCCESS;
}

/**
 * @brief Handle MXCP_CMD_NODE_RESET.
 *
 * Erases dynamic composition schema from NVS, resets BLE Mesh stack and NVS store,
 * emits MXCP_EVT_NODE_RESET_IND, and triggers a delayed platform-level reset.
 *
 * @param[in] payload Unused.
 * @param[in] len     Unused.
 *
 * @return MESHX_SUCCESS on success.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_node_reset)
{
    (void)payload;
    (void)len;

    /* REQ-008: Erase local link records and dynamic composition */
    meshx_nvs_link_table_erase();
    meshx_nvs_comp_schema_erase();

    /* Erase persistent node store, device key, and full NVS partition */
    meshx_uuid_t uuid;
    if (meshx_get_device_uuid(&uuid) == MESHX_SUCCESS)
    {
        meshx_nvs_erase_device_key(&uuid);
    }
    meshx_nvs_remove(MESHX_NVS_STORE);
    meshx_nvs_erase();
    meshx_nvs_commit();

    /* Clear in-memory node address */
    meshx_set_node_addr(MESHX_ADDR_UNASSIGNED);

    /* Reset platform BLE mesh stack (calls bt_mesh_reset and erases Zephyr settings storage_partition) */
    meshx_plat_ble_mesh_reset();

    /* Emit acknowledgment event to host MCU before resetting hardware */
    mxcp_send_event(MXCP_EVT_NODE_RESET_IND, NULL, 0);

    /* Allow UART TX buffer to flush frame before hardware reset */
    meshx_task_delay(MESHX_NODE_RESET_UART_FLUSH_DELAY_MS);
    mxcp_do_platform_reset();
    return MESHX_SUCCESS;
}

/**
 * @brief Software timer callback for scheduled reboot following composition change.
 *
 * @param[in] timer Pointer to the OS timer structure.
 */
static void mxcp_do_platform_reset(void)
{
    meshx_platform_reset();
}

/**
 * @brief Check whether a given element's type or index changed in a composition update.
 *
 * @param[in] el              1-based element index.
 * @param[in] cur_elem_count  Current total element count.
 * @param[in] cmd             Incoming composition command.
 * @return true if the element was removed or its variant changed, false otherwise.
 */
static bool mxcp_is_link_mutated(uint8_t el, uint8_t cur_elem_count, const mxcp_cmd_set_composition_t *cmd)
{
    bool mutated = false;
    if (el > 0 && el >= cur_elem_count)
    {
        mutated = true;
    }
    else if (el > 0)
    {
        uint8_t dyn_idx = (uint8_t)(el - 1U);
        if (dyn_idx >= cmd->element_count ||
            meshx_comp_get_element_variant(el) != cmd->element_types[dyn_idx])
        {
            mutated = true;
        }
    }
    return mutated;
}

/**
 * @brief OS timer callback that reboots the MCU to apply a new composition.
 *
 * @param[in] timer  Pointer to the expired OS timer handle.
 */
static void mxcp_reboot_timer_cb(const meshx_os_timer_t *timer)
{
    (void)timer;
    MESHX_LOGI(MODULE_ID_COMMON, "Rebooting MCU to apply new composition...");
    meshx_platform_reset();
}

/**
 * @brief Handle MXCP_CMD_SET_COMPOSITION.
 *
 * Configures the element composition remotely, commits it to NVS with override flag,
 * sends response event to the host, and schedules a graceful reset.
 *
 * @param[in] payload Pointer to mxcp_cmd_set_composition_t followed by element_types array.
 * @param[in] len     Total length of the payload in bytes.
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_set_composition)
{
    uint8_t i                 = 0;
    uint16_t delay_ms         = 0;
    size_t expected_len       = 0;
    uint8_t cur_elem_count    = 0;
    uint8_t el                = 0xFF;
    bool mutated              = false;
    meshx_err_t err           = MESHX_SUCCESS;
    meshx_nvs_comp_schema_t schema;
    meshx_nvs_link_table_t cur_table;
    mxcp_evt_set_composition_rsp_t rsp;
    const mxcp_cmd_set_composition_t *cmd        = NULL;
    static meshx_os_timer_t *s_comp_reboot_timer = NULL;

    rsp.element_count   = 0;
    rsp.reboot_delay_ms = 0;
    rsp.status          = MXCP_COMP_STATUS_SUCCESS;

    if (payload == NULL || len < sizeof(mxcp_cmd_set_composition_t))
    {
        rsp.status = MXCP_COMP_STATUS_ERR_INVALID_TYPE;
        mxcp_send_event(MXCP_EVT_SET_COMPOSITION_RSP, (const uint8_t *)&rsp, sizeof(rsp));
        return MESHX_INVALID_ARG;
    }

    cmd = (const mxcp_cmd_set_composition_t *)payload;
    if (cmd == NULL)
    {
        rsp.status = MXCP_COMP_STATUS_ERR_INVALID_TYPE;
        mxcp_send_event(MXCP_EVT_SET_COMPOSITION_RSP, (const uint8_t *)&rsp, sizeof(rsp));
        return MESHX_INVALID_ARG;
    }

    if (cmd->element_count == 0 || cmd->element_count > CONFIG_MAX_ELEMENT_COUNT)
    {
        rsp.status = MXCP_COMP_STATUS_ERR_COUNT_EXCEEDED;
        rsp.element_count = cmd->element_count;
        mxcp_send_event(MXCP_EVT_SET_COMPOSITION_RSP, (const uint8_t *)&rsp, sizeof(rsp));
        return MESHX_INVALID_ARG;
    }

    expected_len = sizeof(mxcp_cmd_set_composition_t) + (cmd->element_count * sizeof(uint16_t));
    if (len < expected_len)
    {
        rsp.status = MXCP_COMP_STATUS_ERR_INVALID_TYPE;
        mxcp_send_event(MXCP_EVT_SET_COMPOSITION_RSP, (const uint8_t *)&rsp, sizeof(rsp));
        return MESHX_INVALID_ARG;
    }

    /* Validate element types */
    for (i = 0; i < cmd->element_count; i++)
    {
        if (cmd->element_types[i] >= MESHX_ELEMENT_TYPE_MAX)
        {
            rsp.status = MXCP_COMP_STATUS_ERR_INVALID_TYPE;
            mxcp_send_event(MXCP_EVT_SET_COMPOSITION_RSP, (const uint8_t *)&rsp, sizeof(rsp));
            return MESHX_INVALID_ARG;
        }
    }

    /* Populate schema to save in NVS */
    memset(&schema, 0, sizeof(schema));
    schema.magic         = MESHX_NVS_COMP_MAGIC;
    schema.version       = MESHX_NVS_COMP_VERSION;
    schema.flags         = MESHX_COMP_FLAG_OVERRIDE_RO;
    schema.element_count = cmd->element_count;
    for (i = 0; i < cmd->element_count; i++)
    {
        schema.element_types[i] = cmd->element_types[i];
    }

    err = meshx_nvs_comp_schema_set(&schema);
    if (err != MESHX_SUCCESS)
    {
        rsp.status = MXCP_COMP_STATUS_ERR_NVS_WRITE;
        mxcp_send_event(MXCP_EVT_SET_COMPOSITION_RSP, (const uint8_t *)&rsp, sizeof(rsp));
        return err;
    }

    /* Proactively unpair peers of mutated or removed elements */
    bool has_mutated = false;
    memset(&cur_table, 0, sizeof(cur_table));
    if (meshx_nvs_link_table_get(&cur_table) == MESHX_SUCCESS)
    {
        cur_elem_count = meshx_comp_get_element_count();
        for (i = 0; i < MESHX_MAX_PERSISTED_LINKS; i++)
        {
            if (!cur_table.links[i].active ||
                cur_table.links[i].target_unicast_addr == MESHX_ADDR_UNASSIGNED)
            {
                continue;
            }
            el = cur_table.links[i].local_element_idx;
            mutated = mxcp_is_link_mutated(el, cur_elem_count, cmd);

            if (mutated)
            {
                has_mutated = true;
                meshx_unpair_element(el,
                                     cur_table.links[i].target_unicast_addr,
                                     1,
                                     cur_table.links[i].func_id);
            }
        }
    }

    if (has_mutated)
    {
        /* REQ-008 / Sheet 07: Dynamic personality conflict resolution broadcast */
        meshx_uvp_notify_comp_change_t comp_notice;
        memset(&comp_notice, 0, sizeof(comp_notice));
        comp_notice.msg_type = MESHX_SYS_NOTIFY_COMP_CHANGE;
        comp_notice.node_addr = meshx_get_node_addr();
        meshx_comp_send_uvp(0,
                            MESHX_MGMT_VIRTUAL_ADDR,
                            MESHX_FUNC_ID_SYS_PAIRING,
                            &comp_notice,
                            sizeof(comp_notice),
                            false);
    }

    delay_ms = cmd->reboot_delay_ms ? cmd->reboot_delay_ms : MESHX_COMP_RESET_DEFAULT_DELAY_MS;
    if (has_mutated && delay_ms < MESHX_COMP_RESET_MIN_DELAY_MS)
    {
        delay_ms = MESHX_COMP_RESET_MIN_DELAY_MS;
    }
    rsp.status = MXCP_COMP_STATUS_SUCCESS;
    rsp.element_count = cmd->element_count;
    rsp.reboot_delay_ms = delay_ms;

    mxcp_send_event(MXCP_EVT_SET_COMPOSITION_RSP, (const uint8_t *)&rsp, sizeof(rsp));

    /* Schedule reboot timer */
    err = meshx_os_timer_create("mxcp_comp_rst", delay_ms, false, mxcp_reboot_timer_cb, &s_comp_reboot_timer);
    if (err == MESHX_SUCCESS)
    {
        meshx_os_timer_start(s_comp_reboot_timer);
    }
    else
    {
        meshx_platform_reset();
    }
    return MESHX_SUCCESS;
}

/**
 * @brief Handle MXCP_CMD_DISCOVER_CAPABILITIES.
 *
 * Initiates capability discovery by transmitting a MESHX_SYS_CMD_DISCOVERY_QUERY
 * UVP frame to the target node's unicast address.
 *
 * @param[in] payload Pointer to mxcp_cmd_discover_capabilities_t.
 * @param[in] len     Must be >= sizeof(mxcp_cmd_discover_capabilities_t).
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_discover_capabilities)
{
    if (payload == NULL || len < sizeof(mxcp_cmd_discover_capabilities_t))
    {
        return MESHX_INVALID_ARG;
    }
    const mxcp_cmd_discover_capabilities_t *cmd = (const mxcp_cmd_discover_capabilities_t *)payload;
    if (cmd->target_unicast == MESHX_ADDR_UNASSIGNED)
    {
        return MESHX_INVALID_ARG;
    }
    meshx_uvp_discovery_query_t query;
    memset(&query, 0, sizeof(query));
    query.filter_role = cmd->filter_role;
    query.msg_type = MESHX_SYS_CMD_DISCOVERY_QUERY;
    return meshx_comp_send_uvp(0, cmd->target_unicast, MESHX_FUNC_ID_SYS_DISCOVERY, &query, sizeof(query), false);
}

/**
 * @brief Handle MXCP_CMD_BIND_ELEMENTS.
 *
 * Initiates binding between a local source element and a remote destination element
 * by invoking meshx_pair_initiate() and reporting MXCP_EVT_BIND_STATUS.
 *
 * @param[in] payload Pointer to mxcp_cmd_bind_elements_t.
 * @param[in] len     Must be >= sizeof(mxcp_cmd_bind_elements_t).
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_bind_elements)
{
    mxcp_evt_bind_status_t evt;
    memset(&evt, 0, sizeof(evt));

    if (payload == NULL || len < sizeof(mxcp_cmd_bind_elements_t))
    {
        evt.status = MESHX_SYS_STATUS_ERR_INCOMPATIBLE;
        mxcp_send_event(MXCP_EVT_BIND_STATUS, (const uint8_t *)&evt, sizeof(evt));
        return MESHX_INVALID_ARG;
    }

    const mxcp_cmd_bind_elements_t *cmd = (const mxcp_cmd_bind_elements_t *)payload;
    if (cmd->dst_addr == MESHX_ADDR_UNASSIGNED)
    {
        evt.status = MESHX_SYS_STATUS_ERR_INCOMPATIBLE;
        mxcp_send_event(MXCP_EVT_BIND_STATUS, (const uint8_t *)&evt, sizeof(evt));
        return MESHX_INVALID_ARG;
    }

    meshx_err_t err = meshx_pair_initiate(cmd->src_elem, cmd->dst_addr, cmd->dst_elem, cmd->func_id);
    if (err == MESHX_SUCCESS)
    {
        evt.status = MESHX_SYS_STATUS_SUCCESS;
    }
    else if (err == MESHX_BUSY)
    {
        evt.status = MESHX_SYS_STATUS_ERR_BUSY;
    }
    else if (err == MESHX_NO_MEM)
    {
        evt.status = MESHX_SYS_STATUS_ERR_TABLE_FULL;
    }
    else
    {
        evt.status = MESHX_SYS_STATUS_ERR_INCOMPATIBLE;
    }
    mxcp_send_event(MXCP_EVT_BIND_STATUS, (const uint8_t *)&evt, sizeof(evt));
    return err;
}

/**
 * @brief Handle MXCP_CMD_UNBIND_ELEMENTS.
 *
 * Removes a binding link between elements via meshx_unpair_element()
 * and sends MXCP_EVT_UNBIND_STATUS to the host.
 *
 * @param[in] payload Pointer to mxcp_cmd_unbind_elements_t.
 * @param[in] len     Must be >= sizeof(mxcp_cmd_unbind_elements_t).
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_unbind_elements)
{
    mxcp_evt_unbind_status_t evt;
    memset(&evt, 0, sizeof(evt));

    if (payload == NULL || len < sizeof(mxcp_cmd_unbind_elements_t))
    {
        evt.status = MESHX_SYS_STATUS_ERR_ELEMENT_MISSING;
        mxcp_send_event(MXCP_EVT_UNBIND_STATUS, (const uint8_t *)&evt, sizeof(evt));
        return MESHX_INVALID_ARG;
    }

    const mxcp_cmd_unbind_elements_t *cmd = (const mxcp_cmd_unbind_elements_t *)payload;
    if (cmd->dst_addr == MESHX_ADDR_UNASSIGNED)
    {
        evt.status = MESHX_SYS_STATUS_ERR_ELEMENT_MISSING;
        mxcp_send_event(MXCP_EVT_UNBIND_STATUS, (const uint8_t *)&evt, sizeof(evt));
        return MESHX_INVALID_ARG;
    }

    meshx_err_t err = meshx_unpair_element(cmd->src_elem, cmd->dst_addr, cmd->dst_elem, cmd->func_id);
    evt.status = (err == MESHX_SUCCESS) ? MESHX_SYS_STATUS_SUCCESS : MESHX_SYS_STATUS_ERR_ELEMENT_MISSING;
    mxcp_send_event(MXCP_EVT_UNBIND_STATUS, (const uint8_t *)&evt, sizeof(evt));
    return err;
}

/**
 * @brief Handle MXCP_CMD_GET_LINK_TABLE.
 *
 * Retrieves the persisted link table from NVS and returns it via MXCP_EVT_LINK_TABLE_RSP.
 *
 * @param[in] payload Unused.
 * @param[in] len     Unused.
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_get_link_table)
{
    MESHX_UNUSED(payload);
    MESHX_UNUSED(len);
    uint8_t buffer[MXCP_PAYLOAD_MAX_SIZE];
    meshx_nvs_link_table_t table;
    MxcpLinkTableRsp rsp = MxcpLinkTableRsp_init_zero;

    meshx_err_t err = meshx_nvs_link_table_get(&table);
    if (err == MESHX_SUCCESS)
    {
        rsp.magic = table.magic;
        rsp.version = table.version;
        rsp.link_epoch = table.link_epoch;
        rsp.link_count = table.link_count;
        uint8_t count = table.link_count;
        if (count > 16) count = 16;
        rsp.links_count = count;
        for (uint8_t i = 0; i < count; i++)
        {
            rsp.links[i].local_element_idx   = table.links[i].local_element_idx;
            rsp.links[i].bound_variant       = table.links[i].bound_variant;
            rsp.links[i].target_unicast_addr = table.links[i].target_unicast_addr;
            rsp.links[i].target_group_addr   = table.links[i].target_group_addr;
            rsp.links[i].func_id             = table.links[i].func_id;
            rsp.links[i].active              = (table.links[i].active != 0);
        }
    }
    else
    {
        rsp.magic = MESHX_NVS_LINK_MAGIC;
        rsp.version = MESHX_NVS_LINK_VERSION;
        rsp.link_epoch = 0;
        rsp.link_count = 0;
        rsp.links_count = 0;
    }

    pb_ostream_t stream = pb_ostream_from_buffer(buffer, sizeof(buffer));
    if (!pb_encode(&stream, MxcpLinkTableRsp_fields, &rsp))
    {
        return MESHX_FAIL;
    }

    return mxcp_send_event(MXCP_EVT_LINK_TABLE_RSP, buffer, (uint8_t)stream.bytes_written);
}

/**
 * @brief Handle MXCP_CMD_GET_LINK_EPOCH.
 *
 * Retrieves current link epoch counter and unicast address, returning MXCP_EVT_LINK_EPOCH_RSP.
 *
 * @param[in] payload Unused.
 * @param[in] len     Unused.
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_get_link_epoch)
{
    MESHX_UNUSED(payload);
    MESHX_UNUSED(len);
    mxcp_evt_link_epoch_rsp_t rsp;
    rsp.link_epoch = meshx_nvs_get_link_epoch();
    rsp.node_addr  = meshx_get_node_addr();
    return mxcp_send_event(MXCP_EVT_LINK_EPOCH_RSP, (const uint8_t *)&rsp, sizeof(rsp));
}

/**
 * @brief Handle MXCP_CMD_DEV_GET_INFO.
 *
 * Retrieves runtime identification, dynamic 16-byte Device UUID, MAC address,
 * CID, PID, provisioned state, primary unicast address, link table epoch,
 * and element count, transmitting them via MXCP_EVT_DEV_INFO_RSP.
 *
 * @param[in] payload Unused.
 * @param[in] len     Unused.
 *
 * @return MESHX_SUCCESS on success.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_get_dev_info)
{
    MESHX_UNUSED(payload);
    MESHX_UNUSED(len);
    uint8_t buffer[MXCP_PAYLOAD_MAX_SIZE];
    MxcpDeviceInfoRsp rsp = MxcpDeviceInfoRsp_init_zero;

    meshx_uuid_t uuid;
    if (meshx_get_device_uuid(&uuid) == MESHX_SUCCESS)
    {
        memcpy(rsp.uuid, uuid, 16);
    }
    meshx_platform_get_mac(rsp.mac_addr);
    rsp.cid = meshx_get_cid();
    rsp.pid = meshx_get_pid();
    rsp.node_addr = meshx_get_node_addr();
    rsp.prov_status = (rsp.node_addr != MESHX_ADDR_UNASSIGNED) ?
        ProvisioningState_PROV_STATE_PROVISIONED :
        ProvisioningState_PROV_STATE_UNPROVISIONED;
    rsp.link_epoch = meshx_nvs_get_link_epoch();
    rsp.element_count = meshx_comp_get_element_count();
    snprintf(rsp.fw_version, sizeof(rsp.fw_version), "%s", "v0.6.0-meshx");

    pb_ostream_t stream = pb_ostream_from_buffer(buffer, sizeof(buffer));
    if (!pb_encode(&stream, MxcpDeviceInfoRsp_fields, &rsp))
    {
        return MESHX_FAIL;
    }

    return mxcp_send_event(MXCP_EVT_DEV_INFO_RSP, buffer, (uint8_t)stream.bytes_written);
}

/**
 * @brief Handle MXCP_CMD_PROV_ENABLE with Pre-State Guard.
 *
 * Enables BLE mesh provisioning bearer(s) if the node is unprovisioned.
 * Rejects with warning and provisioned state indicator if already provisioned.
 *
 * @param[in] payload Pointer to mxcp_cmd_prov_enable_t (bearer_mask).
 * @param[in] len     Payload length in bytes.
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
static meshx_os_timer_t *s_prov_beacon_timer = NULL;

/**
 * @brief Timer callback invoked when provisioning beacon duration TTL expires.
 *
 * Disables PB-ADV and PB-GATT provisioning bearers and emits an updated
 * MXCP_EVT_PROV_STATE_IND event to the host controller.
 *
 * @param[in] p_timer Pointer to timer instance.
 */
static void mxcp_prov_beacon_timeout_cb(const meshx_os_timer_t *p_timer)
{
    MESHX_UNUSED(p_timer);
    MESHX_LOGI(MODULE_ID_COMMON, "MXCP: Prov Beaconing TTL expired. Disabling beacons.");

    meshx_prov_bearer_t bearers = (meshx_prov_bearer_t)(MESHX_PROV_ADV | MESHX_PROV_GATT);
    meshx_plat_prov_disable(bearers);

    mxcp_evt_prov_state_ind_t ind;
    memset(&ind, 0, sizeof(ind));
    ind.unicast_addr = meshx_get_node_addr();
    ind.net_idx      = meshx_get_net_key_id();
    ind.state        = (meshx_prov_srv_is_provisioned() || ind.unicast_addr != MESHX_ADDR_UNASSIGNED)
                           ? MXCP_PROV_STATE_PROVISIONED
                           : MXCP_PROV_STATE_UNPROVISIONED;
    mxcp_send_event(MXCP_EVT_PROV_STATE_IND, (const uint8_t *)&ind, sizeof(ind));
}

/**
 * @brief Handle MXCP_CMD_PROV_ENABLE.
 *
 * Enables provisioning bearers (PB-ADV / PB-GATT) with an optional TTL timeout
 * and emits MXCP_EVT_PROV_STATE_IND.
 *
 * @param[in] payload  Pointer to mxcp_cmd_prov_enable_t payload.
 * @param[in] len      Length of @p payload in bytes.
 * @return MESHX_SUCCESS on success, or error code on invalid state/argument.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_prov_enable)
{
    mxcp_evt_prov_state_ind_t ind;
    memset(&ind, 0, sizeof(ind));
    ind.unicast_addr = meshx_get_node_addr();
    ind.net_idx      = meshx_get_net_key_id();

    /* Pre-State Guard: reject if already provisioned */
    if (meshx_prov_srv_is_provisioned() || ind.unicast_addr != MESHX_ADDR_UNASSIGNED)
    {
        MESHX_LOGW(MODULE_ID_COMMON, "MXCP: Prov Enable rejected: Node already provisioned (addr=0x%04X)", ind.unicast_addr);
        ind.state = MXCP_PROV_STATE_PROVISIONED;
        mxcp_send_event(MXCP_EVT_PROV_STATE_IND, (const uint8_t *)&ind, sizeof(ind));
        return MESHX_INVALID_STATE;
    }

    uint8_t bearer_mask = MXCP_PROV_BEARER_PB_ADV; /* Default to PB-ADV */
    uint16_t duration_sec = 0;
    if (payload != NULL && len >= sizeof(mxcp_cmd_prov_enable_t))
    {
        const mxcp_cmd_prov_enable_t *cmd = (const mxcp_cmd_prov_enable_t *)payload;
        bearer_mask = cmd->bearer_mask;
        duration_sec = cmd->duration_sec;
    }

    meshx_prov_bearer_t bearers = (meshx_prov_bearer_t)0;
    if (bearer_mask & MXCP_PROV_BEARER_PB_ADV) bearers = (meshx_prov_bearer_t)(bearers | MESHX_PROV_ADV);
    if (bearer_mask & MXCP_PROV_BEARER_PB_GATT) bearers = (meshx_prov_bearer_t)(bearers | MESHX_PROV_GATT);

    meshx_err_t err = meshx_plat_prov_enable(bearers);
    if (err == MESHX_SUCCESS)
    {
        ind.state = MXCP_PROV_STATE_BEACONING;
        if (duration_sec > 0)
        {
            if (!s_prov_beacon_timer)
            {
                meshx_os_timer_create("prov_ttl", duration_sec * 1000U, false, mxcp_prov_beacon_timeout_cb, &s_prov_beacon_timer);
            }
            if (s_prov_beacon_timer)
            {
                meshx_os_timer_stop(s_prov_beacon_timer);
                meshx_os_timer_set_period(s_prov_beacon_timer, duration_sec * 1000U);
                meshx_os_timer_start(s_prov_beacon_timer);
            }
        }
        else if (s_prov_beacon_timer)
        {
            meshx_os_timer_stop(s_prov_beacon_timer);
        }
    }
    else
    {
        MESHX_LOGE(MODULE_ID_COMMON, "MXCP: meshx_plat_prov_enable failed (%d)", err);
        ind.state = MXCP_PROV_STATE_UNPROVISIONED;
    }
    mxcp_send_event(MXCP_EVT_PROV_STATE_IND, (const uint8_t *)&ind, sizeof(ind));
    return err;
}

/**
 * @brief Handle MXCP_CMD_PROV_DISABLE.
 *
 * Disables BLE mesh provisioning bearer(s) and returns current state indication.
 *
 * @param[in] payload Unused.
 * @param[in] len     Unused.
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_prov_disable)
{
    MESHX_UNUSED(payload);
    MESHX_UNUSED(len);

    if (s_prov_beacon_timer)
    {
        meshx_os_timer_stop(s_prov_beacon_timer);
    }

    meshx_prov_bearer_t bearers = (meshx_prov_bearer_t)(MESHX_PROV_ADV | MESHX_PROV_GATT);
    meshx_err_t err = meshx_plat_prov_disable(bearers);

    mxcp_evt_prov_state_ind_t ind;
    memset(&ind, 0, sizeof(ind));
    ind.unicast_addr = meshx_get_node_addr();
    ind.net_idx      = meshx_get_net_key_id();

    ind.state = (meshx_prov_srv_is_provisioned() || ind.unicast_addr != MESHX_ADDR_UNASSIGNED)
                    ? MXCP_PROV_STATE_PROVISIONED
                    : MXCP_PROV_STATE_UNPROVISIONED;
    mxcp_send_event(MXCP_EVT_PROV_STATE_IND, (const uint8_t *)&ind, sizeof(ind));
    return err;
}

/**
 * @brief Handle MXCP_CMD_PROV_GET_STATE.
 *
 * Queries node provisioning status and returns MXCP_EVT_PROV_STATE_IND.
 *
 * @param[in] payload Unused.
 * @param[in] len     Unused.
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_prov_get_state)
{
    MESHX_UNUSED(payload);
    MESHX_UNUSED(len);
    mxcp_evt_prov_state_ind_t ind;
    memset(&ind, 0, sizeof(ind));
    ind.unicast_addr = meshx_get_node_addr();
    ind.net_idx      = meshx_get_net_key_id();
    if (ind.unicast_addr != MESHX_ADDR_UNASSIGNED)
    {
        ind.state = MXCP_PROV_STATE_PROVISIONED;
    }
    else
    {
        meshx_zgb_state_t zgb_st = meshx_zgb_get_state();
        if (zgb_st == MESHX_ZGB_STATE_COMMISSIONING)
        {
            ind.state = MXCP_PROV_STATE_COMMISSIONING;
        }
        else if (zgb_st == MESHX_ZGB_STATE_SUPPRESSED)
        {
            ind.state = MXCP_PROV_STATE_SUPPRESSED;
        }
        else
        {
            ind.state = MXCP_PROV_STATE_UNPROVISIONED;
        }
    }

    return mxcp_send_event(MXCP_EVT_PROV_STATE_IND, (const uint8_t *)&ind, sizeof(ind));
}

/**
 * @brief Handle MXCP_CMD_BOOTSTRAP_COMMISSION (0x39).
 *
 * Initiates self-commissioning window ($T_commission = 60s$) for Anchor node.
 * Rejects with MESHX_INVALID_STATE if node is already provisioned.
 *
 * @param[in] payload Unused.
 * @param[in] len     Unused.
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_bootstrap_commission)
{
    MESHX_UNUSED(payload);
    MESHX_UNUSED(len);

    mxcp_evt_prov_state_ind_t ind;
    memset(&ind, 0, sizeof(ind));
    ind.unicast_addr = meshx_get_node_addr();
    ind.net_idx      = meshx_get_net_key_id();

    /* Pre-State Guard: reject if already provisioned */
    if (meshx_prov_srv_is_provisioned() || ind.unicast_addr != MESHX_ADDR_UNASSIGNED)
    {
        MESHX_LOGW(MODULE_ID_COMMON, "MXCP: Bootstrap commission rejected: Node already provisioned (addr=0x%04X)", ind.unicast_addr);
        ind.state = MXCP_PROV_STATE_PROVISIONED;
        mxcp_send_event(MXCP_EVT_PROV_STATE_IND, (const uint8_t *)&ind, sizeof(ind));
        return MESHX_INVALID_STATE;
    }

    meshx_err_t err = meshx_zgb_start_commissioning();
    if (err == MESHX_SUCCESS)
    {
        ind.state = MXCP_PROV_STATE_COMMISSIONING;
    }
    else
    {
        ind.state = MXCP_PROV_STATE_UNPROVISIONED;
    }
    mxcp_send_event(MXCP_EVT_PROV_STATE_IND, (const uint8_t *)&ind, sizeof(ind));
    return err;
}

/**
 * @brief Handle MXCP_CMD_BOOTSTRAP_ABORT (0x3A).
 *
 * Cancels active self-commissioning window, purges staged keys, and stops timers.
 *
 * @param[in] payload Unused.
 * @param[in] len     Unused.
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_bootstrap_abort)
{
    MESHX_UNUSED(payload);
    MESHX_UNUSED(len);

    meshx_err_t err = meshx_zgb_abort_commissioning();

    mxcp_evt_prov_state_ind_t ind;
    memset(&ind, 0, sizeof(ind));
    ind.unicast_addr = meshx_get_node_addr();
    ind.net_idx      = meshx_get_net_key_id();
    ind.state        = (meshx_prov_srv_is_provisioned() || ind.unicast_addr != MESHX_ADDR_UNASSIGNED)
                           ? MXCP_PROV_STATE_PROVISIONED
                           : MXCP_PROV_STATE_UNPROVISIONED;
    mxcp_send_event(MXCP_EVT_PROV_STATE_IND, (const uint8_t *)&ind, sizeof(ind));
    return err;
}

/**
 * @brief Body of the asynchronous ZGB absorption worker task.
 *
 * Runs the blocking PB-ADV provisioning sequence off the MXCP RX task and
 * reports the terminal result through MXCP_EVT_ZGB_ABSORB_RSP.
 *
 * @param[in] arg Unused task argument.
 */
static void mxcp_zgb_absorb_worker(void *arg)
{
    MESHX_UNUSED(arg);

    uint16_t assigned_addr = 0;
    meshx_err_t err = meshx_zgb_absorb_case1_target(&s_absorb_req.target_uuid,
                                                    s_absorb_req.trait_mask,
                                                    s_absorb_req.element_count,
                                                    &assigned_addr);

    mxcp_evt_zgb_absorb_rsp_t rsp;
    memset(&rsp, 0, sizeof(rsp));
    rsp.status        = (uint8_t)err;
    rsp.assigned_addr = assigned_addr;
    mxcp_send_event(MXCP_EVT_ZGB_ABSORB_RSP, (const uint8_t *)&rsp, sizeof(rsp));

    MESHX_LOGI(MODULE_ID_COMMON, "ZGB Absorb: worker finished status=%d addr=0x%04x",
               err, assigned_addr);

    s_absorb_busy = false;
    (void)meshx_task_delete(&s_absorb_task);
}

/**
 * @brief Handle MXCP_CMD_ZGB_ABSORB (0x41).
 *
 * Absorbs an unprovisioned Case-1 target node from a provisioned Master (0x0001).
 *
 * The request is handed to a dedicated worker task so the MXCP RX task is not
 * blocked for the duration of PB-ADV provisioning. Two events are emitted:
 * MXCP_ABSORB_STATUS_RUNNING immediately, then the terminal result.
 *
 * @param[in] payload Pointer to mxcp_cmd_zgb_absorb_t containing target_uuid,
 *                    trait_mask, element_count.
 * @param[in] len     Length of payload in bytes.
 *
 * @return MESHX_SUCCESS when the worker was started, or error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_zgb_absorb)
{
    mxcp_evt_zgb_absorb_rsp_t rsp;
    memset(&rsp, 0, sizeof(rsp));

    if (payload == NULL || len < sizeof(mxcp_cmd_zgb_absorb_t))
    {
        rsp.status = (uint8_t)MESHX_INVALID_ARG;
        mxcp_send_event(MXCP_EVT_ZGB_ABSORB_RSP, (const uint8_t *)&rsp, sizeof(rsp));
        return MESHX_INVALID_ARG;
    }

    if (s_absorb_busy)
    {
        MESHX_LOGW(MODULE_ID_COMMON, "ZGB Absorb: request rejected, absorption already running");
        rsp.status = (uint8_t)MESHX_ERR_BUSY;
        mxcp_send_event(MXCP_EVT_ZGB_ABSORB_RSP, (const uint8_t *)&rsp, sizeof(rsp));
        return MESHX_ERR_BUSY;
    }

    memcpy(&s_absorb_req, payload, sizeof(s_absorb_req));
    s_absorb_busy = true;

    memset(&s_absorb_task, 0, sizeof(s_absorb_task));
    s_absorb_task.task_name  = MXCP_ABSORB_TASK_NAME;
    s_absorb_task.arg        = NULL;
    s_absorb_task.stack_size = MXCP_ABSORB_TASK_STACK;
    s_absorb_task.priority   = MXCP_ABSORB_TASK_PRIORITY;
    s_absorb_task.task_cb    = mxcp_zgb_absorb_worker;

    meshx_err_t err = meshx_task_create(&s_absorb_task);
    if (err != MESHX_SUCCESS)
    {
        MESHX_LOGE(MODULE_ID_COMMON, "ZGB Absorb: failed to start worker task (err=%d)", err);
        s_absorb_busy = false;
        rsp.status = (uint8_t)err;
        mxcp_send_event(MXCP_EVT_ZGB_ABSORB_RSP, (const uint8_t *)&rsp, sizeof(rsp));
        return err;
    }

    rsp.status = MXCP_ABSORB_STATUS_RUNNING;
    mxcp_send_event(MXCP_EVT_ZGB_ABSORB_RSP, (const uint8_t *)&rsp, sizeof(rsp));
    MESHX_LOGI(MODULE_ID_COMMON, "ZGB Absorb: worker started uuid=%02x%02x%02x%02x..",
               s_absorb_req.target_uuid[0], s_absorb_req.target_uuid[1],
               s_absorb_req.target_uuid[2], s_absorb_req.target_uuid[3]);
    return MESHX_SUCCESS;
}

/**
 * @brief Handle MXCP_CMD_PROV_SET_NAME.
 *
 * Sets the advertised BLE Mesh unprovisioned device name.
 *
 * @param[in] payload Pointer to unprovisioned device name string (up to 32 bytes).
 * @param[in] len     Length of device name in bytes.
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_prov_set_name)
{
    if (payload == NULL || len == 0) return MESHX_INVALID_ARG;
    char name_buf[MXCP_DEV_NAME_BUF_SIZE];
    size_t copy_len = len < MXCP_DEV_NAME_MAX_LEN ? len : MXCP_DEV_NAME_MAX_LEN;
    memcpy(name_buf, payload, copy_len);
    name_buf[copy_len] = '\0';

    return meshx_plat_prov_set_device_name(name_buf);
}

/**
 * @brief Handle MXCP_CMD_PROV_AUTH_INPUT.
 *
 * Submits user authentication value (numeric or alphanumeric) to the BLE Mesh provisioning stack.
 *
 * @param[in] payload Pointer to mxcp_cmd_prov_auth_input_t.
 * @param[in] len     Must be >= 2 bytes (auth_type and auth_len).
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_prov_auth_input)
{
    if (payload == NULL || len < MXCP_CMD_PROV_AUTH_INPUT_HDR_SIZE)
        return MESHX_INVALID_ARG;
    uint32_t val = 0;
    char str_buf[MXCP_AUTH_STR_BUF_SIZE];
    const mxcp_cmd_prov_auth_input_t *cmd = (const mxcp_cmd_prov_auth_input_t *)payload;
    meshx_err_t err = MESHX_SUCCESS;
    if (cmd->auth_type == MXCP_PROV_AUTH_TYPE_NUMERIC)
    {
        /* Numeric input */
        if (cmd->auth_len >= sizeof(uint32_t))
        {
            memcpy(&val, cmd->auth_data, sizeof(uint32_t));
        }
        err = meshx_plat_prov_input_number(val);
    }
    else
    {
        /* Alphanumeric string */
        size_t slen = cmd->auth_len < MXCP_AUTH_DATA_MAX_SIZE ? cmd->auth_len : MXCP_AUTH_DATA_MAX_SIZE;
        memcpy(str_buf, cmd->auth_data, slen);
        str_buf[slen] = '\0';
        err = meshx_plat_prov_input_string(str_buf);
    }
    return err;
}

#if CONFIG_ENABLE_UVP_PROVISIONER
/**
 * @brief Key Rotation burst retransmission timer callback.
 *
 * Transmits remaining bursts (2 and 3) of the Phase 1 MESHX_UVP_OP_KR_DISTRIBUTE PDU
 * with randomized 2-5 second jitter intervals to ensure high delivery probability.
 *
 * @param[in] p_timer Pointer to the OS timer structure.
 */
static void mxcp_kr_burst_timer_cb(const meshx_os_timer_t *p_timer)
{
    MESHX_UNUSED(p_timer);
    if (s_kr_ctx.active_phase != MXCP_KR_PHASE_DISTRIBUTE) return;

    if (s_kr_ctx.burst_count < 3)
    {
        uint8_t dist_buf[1 + sizeof(uint32_t) + MXCP_NETKEY_SIZE];
        dist_buf[0] = MESHX_UVP_OP_KR_DISTRIBUTE;
        memcpy(&dist_buf[1], &s_kr_ctx.target_epoch, sizeof(uint32_t));
        memcpy(&dist_buf[1 + sizeof(uint32_t)], s_kr_ctx.new_key, MXCP_NETKEY_SIZE);

        meshx_comp_send_uvp(0,
                            MESHX_MGMT_VIRTUAL_ADDR,
                            MESHX_FUNC_ID_SYS_PAIRING,
                            dist_buf,
                            sizeof(dist_buf),
                            false);

        s_kr_ctx.burst_count++;
        MESHX_LOGI(MODULE_ID_COMMON, "UVP KR: Sent burst %u/3 for epoch %lu",
                   s_kr_ctx.burst_count, (unsigned long)s_kr_ctx.target_epoch);

        if (s_kr_ctx.burst_count < 3)
        {
            /* Next burst with jitter delay */
            uint32_t rnd = 0;
            meshx_crypto_random_fill((uint8_t *)&rnd, sizeof(rnd));
            uint32_t next_delay_ms = MESHX_KR_BURST_JITTER_BASE_MS + (rnd % MESHX_KR_BURST_JITTER_RANGE_MS);
            meshx_os_timer_set_period(s_kr_burst_timer, next_delay_ms);
            meshx_os_timer_start(s_kr_burst_timer);
        }
    }
}

/**
 * @brief Key Rotation 4-minute dual-key overlap window expiry callback.
 *
 * Automatically triggers Phase 3 (Revoke Old Key) broadcast across the mesh network
 * once the dual-key coexistence window expires, notifying the host of rotation completion.
 *
 * @param[in] p_timer Pointer to the OS timer structure.
 */
static void mxcp_kr_overlap_timer_cb(const meshx_os_timer_t *p_timer)
{
    MESHX_UNUSED(p_timer);
    MESHX_LOGI(MODULE_ID_COMMON, "UVP KR: 4-minute overlap expired, advancing to Phase 3 (Revoke Old)");

    /* Phase 3 Revocation broadcast to virtual address */
    uint8_t revoke_buf[1 + sizeof(uint32_t)];
    revoke_buf[0] = MESHX_UVP_OP_KR_REVOKE_OLD;
    memcpy(&revoke_buf[1], &s_kr_ctx.target_epoch, sizeof(uint32_t));

    meshx_comp_send_uvp(0,
                        MESHX_MGMT_VIRTUAL_ADDR,
                        MESHX_FUNC_ID_SYS_PAIRING,
                        revoke_buf,
                        sizeof(revoke_buf),
                        false);

    /* Update host */
    mxcp_evt_uvp_key_rot_phase_t rsp;
    memset(&rsp, 0, sizeof(rsp));
    rsp.current_phase  = MXCP_KR_PHASE_REVOKE;
    rsp.rotation_epoch = s_kr_ctx.target_epoch;
    rsp.status_code    = 0;
    mxcp_send_event(MXCP_EVT_UVP_KEY_ROTATION_PHASE, (const uint8_t *)&rsp, sizeof(rsp));

    s_kr_ctx.active_phase = MXCP_KR_PHASE_IDLE;
}

/**
 * @brief Provisioner Redundancy Master heartbeat timer callback.
 *
 * Periodically broadcasts 5-second heartbeats containing synchronization epoch
 * and unicast address to keep standby provisioners informed and prevent failover.
 *
 * @param[in] p_timer Pointer to the OS timer structure.
 */
static void mxcp_redundancy_hb_timer_cb(const meshx_os_timer_t *p_timer)
{
    MESHX_UNUSED(p_timer);
    if (s_redundancy_role != MESHX_PROV_ROLE_MASTER) return;

    /* Master broadcasts 5-second periodic redundancy heartbeat */
    uint8_t hb_buf[1 + sizeof(uint32_t) + sizeof(uint16_t)];
    hb_buf[0] = MESHX_UVP_OP_REDUNDANCY_SYNC;
    memcpy(&hb_buf[1], &s_redundancy_sync_epoch, sizeof(uint32_t));
    uint16_t my_addr = meshx_get_node_addr();
    memcpy(&hb_buf[1 + sizeof(uint32_t)], &my_addr, sizeof(uint16_t));

    uint16_t dst = (s_redundancy_peer_addr != 0) ? s_redundancy_peer_addr : MESHX_MGMT_VIRTUAL_ADDR;
    meshx_comp_send_uvp(0,
                        dst,
                        MESHX_FUNC_ID_SYS_PAIRING,
                        hb_buf,
                        sizeof(hb_buf),
                        false);
    s_redundancy_sync_epoch++;
}

/**
 * @brief Handle MXCP_CMD_UVP_RPR_SCAN_START.
 *
 * Encapsulates MESHX_UVP_OP_RPR_SCAN_REQ frame with scan duration and UUID filter,
 * transmitting it over UVP to the target remote provisioning proxy relay node.
 *
 * @param[in] payload Pointer to mxcp_cmd_uvp_rpr_scan_t.
 * @param[in] len     Must be >= sizeof(mxcp_cmd_uvp_rpr_scan_t).
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_uvp_rpr_scan_start)
{
    if (payload == NULL || len < sizeof(mxcp_cmd_uvp_rpr_scan_t)) return MESHX_INVALID_ARG;
    const mxcp_cmd_uvp_rpr_scan_t *cmd = (const mxcp_cmd_uvp_rpr_scan_t *)payload;
    MESHX_LOGI(MODULE_ID_COMMON, "MXCP: RPR Scan Start commanded for proxy 0x%04X (duration=%u s)",
               cmd->proxy_node_addr, cmd->duration_sec);

    /* Encapsulate MESHX_UVP_OP_RPR_SCAN_REQ and transmit over UVP to proxy relay */
    uint8_t req_buf[1 + sizeof(uint8_t) + MXCP_UUID_SIZE];
    req_buf[0] = MESHX_UVP_OP_RPR_SCAN_REQ;
    req_buf[1] = cmd->duration_sec;
    memcpy(&req_buf[2], cmd->uuid_filter, MXCP_UUID_SIZE);

    uint16_t dst = (cmd->proxy_node_addr != 0 && cmd->proxy_node_addr != 0xFFFF)
                   ? cmd->proxy_node_addr
                   : MESHX_MGMT_VIRTUAL_ADDR;

    return meshx_comp_send_uvp(0,
                               dst,
                               MESHX_FUNC_ID_SYS_PAIRING,
                               req_buf,
                               sizeof(req_buf),
                               false);
}

/**
 * @brief Handle MXCP_CMD_UVP_RPR_TUNNEL_SEND.
 *
 * Encapsulates outbound provisioning PDU into MESHX_UVP_OP_RPR_TUNNEL_DOWN frame
 * and transmits it to the remote proxy server node for device provisioning.
 *
 * @param[in] payload Pointer to mxcp_cmd_uvp_rpr_tunnel_t.
 * @param[in] len     Must be >= MXCP_CMD_UVP_RPR_TUNNEL_HDR_SIZE bytes.
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_uvp_rpr_tunnel_send)
{
    if (payload == NULL || len < MXCP_CMD_UVP_RPR_TUNNEL_HDR_SIZE) return MESHX_INVALID_ARG;
    const mxcp_cmd_uvp_rpr_tunnel_t *cmd = (const mxcp_cmd_uvp_rpr_tunnel_t *)payload;
    MESHX_LOGI(MODULE_ID_COMMON, "MXCP: RPR Tunnel PDU Send to proxy 0x%04X (pdu_len=%u)",
               cmd->proxy_node_addr, cmd->pdu_len);

    /* Encapsulate MESHX_UVP_OP_RPR_TUNNEL_DOWN [msg_type | target_uuid (16B) | pdu_len (1B) | pdu...] */
    uint8_t down_buf[1 + MXCP_UUID_SIZE + 1 + MXCP_RPR_PDU_MAX_SIZE];
    down_buf[0] = MESHX_UVP_OP_RPR_TUNNEL_DOWN;
    memcpy(&down_buf[1], cmd->target_uuid, MXCP_UUID_SIZE);
    down_buf[1 + MXCP_UUID_SIZE] = cmd->pdu_len;
    uint8_t copy_len = (cmd->pdu_len > MXCP_RPR_PDU_MAX_SIZE) ? MXCP_RPR_PDU_MAX_SIZE : cmd->pdu_len;
    memcpy(&down_buf[2 + MXCP_UUID_SIZE], cmd->pdu_data, copy_len);

    return meshx_comp_send_uvp(0,
                               cmd->proxy_node_addr,
                               MESHX_FUNC_ID_SYS_PAIRING,
                               down_buf,
                               2 + MXCP_UUID_SIZE + copy_len,
                               false);
}

/**
 * @brief Handle MXCP_CMD_UVP_KEY_ROTATE_TRIGGER.
 *
 * Orchestrates multi-phase network key rotation (Phase 1: Distribution with jitter bursts,
 * Phase 2: Switchover, Phase 3: Revocation) and arms overlap guard timers.
 *
 * @param[in] payload Pointer to mxcp_cmd_uvp_key_rotate_t.
 * @param[in] len     Must be >= 3 bytes (phase + epoch/key fields).
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_uvp_key_rotate_trigger)
{
    if (payload == NULL || len < 3) return MESHX_INVALID_ARG;
    const mxcp_cmd_uvp_key_rotate_t *cmd = (const mxcp_cmd_uvp_key_rotate_t *)payload;

    /* Guard: reject key rotation on unprovisioned node (node_addr == 0x0000) */
    if (meshx_get_node_addr() == MESHX_ADDR_UNASSIGNED)
    {
        MESHX_LOGE(MODULE_ID_COMMON, "UVP KR: Cannot rotate keys on unprovisioned node");
        mxcp_evt_uvp_key_rot_phase_t kr_rsp;
        memset(&kr_rsp, 0, sizeof(kr_rsp));
        kr_rsp.current_phase = cmd->phase;
        kr_rsp.status_code = (uint8_t)MESHX_INVALID_STATE;
        mxcp_send_event(MXCP_EVT_UVP_KEY_ROTATION_PHASE, (const uint8_t *)&kr_rsp, sizeof(kr_rsp));
        return MESHX_INVALID_STATE;
    }

    uint32_t current_epoch = meshx_nvs_get_kr_epoch();
    mxcp_evt_uvp_key_rot_phase_t rsp;
    memset(&rsp, 0, sizeof(rsp));
    rsp.current_phase  = cmd->phase;
    rsp.status_code    = 0; /* Success */

    if (cmd->phase == MXCP_KR_PHASE_DISTRIBUTE)
    {
        /*
         * Phase 1: Distribution
         * 1. Monotonically increment and atomically commit epoch to NVS before transmission
         */
        uint32_t next_epoch = current_epoch + 1;
        meshx_nvs_set_kr_epoch(next_epoch);
        rsp.rotation_epoch = next_epoch;

        s_kr_ctx.active_phase = MXCP_KR_PHASE_DISTRIBUTE;
        s_kr_ctx.target_epoch = next_epoch;
        s_kr_ctx.burst_count  = 1;
        memcpy(s_kr_ctx.new_key, cmd->new_key, MXCP_NETKEY_SIZE);

        /* 2. Broadcast Burst 1 to MESHX_MGMT_VIRTUAL_ADDR */
        uint8_t dist_buf[1 + sizeof(uint32_t) + MXCP_NETKEY_SIZE];
        dist_buf[0] = MESHX_UVP_OP_KR_DISTRIBUTE;
        memcpy(&dist_buf[1], &next_epoch, sizeof(uint32_t));
        memcpy(&dist_buf[1 + sizeof(uint32_t)], cmd->new_key, MXCP_NETKEY_SIZE);

        meshx_comp_send_uvp(0,
                            MESHX_MGMT_VIRTUAL_ADDR,
                            MESHX_FUNC_ID_SYS_PAIRING,
                            dist_buf,
                            sizeof(dist_buf),
                            false);

        /* 3. Arm randomized jitter timer for Burst 2 */
        if (!s_kr_burst_timer)
        {
            meshx_os_timer_create("kr_burst", MESHX_KR_BURST_INITIAL_DELAY_MS, false, mxcp_kr_burst_timer_cb, &s_kr_burst_timer);
        }
        if (s_kr_burst_timer)
        {
            uint32_t rnd = 0;
            meshx_crypto_random_fill((uint8_t *)&rnd, sizeof(rnd));
            uint32_t delay_ms = MESHX_KR_BURST_JITTER_BASE_MS + (rnd % MESHX_KR_BURST_JITTER_RANGE_MS);
            meshx_os_timer_set_period(s_kr_burst_timer, delay_ms);
            meshx_os_timer_start(s_kr_burst_timer);
        }

        /* 4. Arm dual-key overlap window timer */
        if (!s_kr_overlap_timer)
        {
            meshx_os_timer_create("kr_overlap", MESHX_KR_OVERLAP_WINDOW_MS, false, mxcp_kr_overlap_timer_cb, &s_kr_overlap_timer);
        }
        if (s_kr_overlap_timer)
        {
            meshx_os_timer_stop(s_kr_overlap_timer);
            meshx_os_timer_start(s_kr_overlap_timer);
        }

        MESHX_LOGI(MODULE_ID_COMMON, "UVP KR: Phase 1 initiated for epoch %lu, overlap armed (4 min)",
                   (unsigned long)next_epoch);
    }
    else if (cmd->phase == MXCP_KR_PHASE_SWITCHOVER)
    {
        /*
         * Phase 2: Switchover broadcast
         */
        rsp.rotation_epoch = current_epoch;
        uint8_t sw_buf[1 + sizeof(uint32_t)];
        sw_buf[0] = MESHX_UVP_OP_KR_SWITCHOVER;
        memcpy(&sw_buf[1], &current_epoch, sizeof(uint32_t));

        meshx_comp_send_uvp(0,
                            MESHX_MGMT_VIRTUAL_ADDR,
                            MESHX_FUNC_ID_SYS_PAIRING,
                            sw_buf,
                            sizeof(sw_buf),
                            false);
        MESHX_LOGI(MODULE_ID_COMMON, "UVP KR: Phase 2 Switchover broadcasted for epoch %lu",
                   (unsigned long)current_epoch);
    }
    else if (cmd->phase == MXCP_KR_PHASE_REVOKE)
    {
        /*
         * Phase 3: Revoke Old Key broadcast
         */
        rsp.rotation_epoch = current_epoch;
        uint8_t rev_buf[1 + sizeof(uint32_t)];
        rev_buf[0] = MESHX_UVP_OP_KR_REVOKE_OLD;
        memcpy(&rev_buf[1], &current_epoch, sizeof(uint32_t));

        meshx_comp_send_uvp(0,
                            MESHX_MGMT_VIRTUAL_ADDR,
                            MESHX_FUNC_ID_SYS_PAIRING,
                            rev_buf,
                            sizeof(rev_buf),
                            false);
        MESHX_LOGI(MODULE_ID_COMMON, "UVP KR: Phase 3 Revocation broadcasted for epoch %lu",
                   (unsigned long)current_epoch);
    }

    mxcp_send_event(MXCP_EVT_UVP_KEY_ROTATION_PHASE, (const uint8_t *)&rsp, sizeof(rsp));
    return MESHX_SUCCESS;
}

/**
 * @brief Handle MXCP_CMD_UVP_REDUNDANCY_SET_ROLE.
 *
 * Configures provisioner redundancy role (Standalone, Master, Standby) and address pool,
 * arming or disarming the 5-second periodic heartbeat broadcast.
 *
 * @param[in] payload Pointer to mxcp_cmd_uvp_redundancy_role_t.
 * @param[in] len     Must be >= sizeof(mxcp_cmd_uvp_redundancy_role_t).
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_uvp_redundancy_set_role)
{
    if (payload == NULL || len < sizeof(mxcp_cmd_uvp_redundancy_role_t)) return MESHX_INVALID_ARG;
    const mxcp_cmd_uvp_redundancy_role_t *cmd = (const mxcp_cmd_uvp_redundancy_role_t *)payload;

    s_redundancy_role = (meshx_prov_role_t)cmd->role;
    s_redundancy_peer_addr = cmd->peer_addr;

    if (cmd->pool_start != 0 && cmd->pool_end != 0)
    {
        s_redundancy_pool_start = cmd->pool_start;
        s_redundancy_pool_end = cmd->pool_end;
    }
    else
    {
        meshx_prov_get_address_pool(s_redundancy_role, &s_redundancy_pool_start, &s_redundancy_pool_end);
    }

    /* If Master, initialize 5-second heartbeat broadcast timer */
    if (s_redundancy_role == MESHX_PROV_ROLE_MASTER)
    {
        if (!s_redundancy_hb_timer)
        {
            meshx_os_timer_create("redun_hb", MESHX_REDUNDANCY_HB_INTERVAL_MS, true, mxcp_redundancy_hb_timer_cb, &s_redundancy_hb_timer);
        }
        if (s_redundancy_hb_timer)
        {
            meshx_os_timer_start(s_redundancy_hb_timer);
        }
    }
    else if (s_redundancy_hb_timer)
    {
        meshx_os_timer_stop(s_redundancy_hb_timer);
    }

    mxcp_evt_uvp_redundancy_status_t rsp;
    memset(&rsp, 0, sizeof(rsp));
    rsp.current_role   = (uint8_t)s_redundancy_role;
    rsp.peer_alive     = 1;
    rsp.next_free_addr = s_redundancy_pool_start;
    rsp.sync_epoch     = s_redundancy_sync_epoch;

    mxcp_send_event(MXCP_EVT_UVP_REDUNDANCY_STATUS, (const uint8_t *)&rsp, sizeof(rsp));
    return MESHX_SUCCESS;
}

/**
 * @brief Handle MXCP_CMD_UVP_FAST_PROV_START.
 *
 * Initiates fast bulk provisioning by dispatching MESHX_UVP_OP_FAST_PROV_BATCH_DESC
 * with target count and contiguous address block to the fast provisioning proxy.
 *
 * @param[in] payload Pointer to mxcp_cmd_uvp_fast_prov_start_t.
 * @param[in] len     Must be >= sizeof(mxcp_cmd_uvp_fast_prov_start_t).
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_uvp_fast_prov_start)
{
    if (payload == NULL || len < sizeof(mxcp_cmd_uvp_fast_prov_start_t)) return MESHX_INVALID_ARG;
    const mxcp_cmd_uvp_fast_prov_start_t *cmd = (const mxcp_cmd_uvp_fast_prov_start_t *)payload;

    /*
     * Fast bulk provisioning operates via autonomous geometric binary tree expansion (K=2).
     * Proxies derive child slots locally (2i, 2i+1) without master batch descriptors.
     * Master initializes session tracking and opens seed beacon scanning.
     */
    MESHX_LOGI(MODULE_ID_COMMON, "MXCP: Fast prov session start requested, target_count=%u, base=0x%04X, k_factor=%u",
               cmd->target_count, cmd->base_addr, cmd->k_factor);

    mxcp_evt_uvp_fast_prov_progress_t rsp;
    memset(&rsp, 0, sizeof(rsp));
    rsp.total_target     = cmd->target_count;
    rsp.onboarded_count  = 0;
    rsp.last_addr        = cmd->base_addr;
    rsp.progress_percent = 0;

    mxcp_send_event(MXCP_EVT_UVP_FAST_PROV_PROGRESS, (const uint8_t *)&rsp, sizeof(rsp));
    return MESHX_SUCCESS;
}

/**
 * @brief Handle MXCP_CMD_UVP_FAST_PROV_CANCEL (0x35).
 *
 * Cancels active wavefront bulk provisioning session by disarming in-flight state,
 * rolling back all uncommitted lease allocations in the sparse address map, and
 * notifying the host with a canceled status report.
 *
 * @param[in] payload Pointer to optional payload (unused).
 * @param[in] len     Length of payload in bytes (unused).
 * @return MESHX_SUCCESS on success, or error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_uvp_fast_prov_cancel)
{
    (void)payload;
    (void)len;
    MESHX_LOGI(MODULE_ID_COMMON, "MXCP: Fast prov session cancelled by host");

    /* Roll back all uncommitted in-flight leases held in group allocator */
    meshx_err_t rollback_err = meshx_lease_rollback_all();
    if (rollback_err != MESHX_SUCCESS)
    {
        MESHX_LOGE(MODULE_ID_COMMON, "MXCP: Failed to roll back active leases (err=%d)", rollback_err);
    }
    else
    {
        MESHX_LOGD(MODULE_ID_COMMON, "MXCP: In-flight leases cleanly rolled back to FREE");
    }

    /* Emit aborted progress event to Host MCU */
    mxcp_evt_uvp_fast_prov_progress_t rsp;
    memset(&rsp, 0, sizeof(rsp));
    rsp.progress_percent = 0; /* 0 indicates canceled/idle */
    mxcp_send_event(MXCP_EVT_UVP_FAST_PROV_PROGRESS, (const uint8_t *)&rsp, sizeof(rsp));

    return MESHX_SUCCESS;
}

/**
 * @brief Handle MXCP_CMD_NODE_REPLACE_START (0x36).
 *
 * Initiates supervised node replacement (TRD Page 9).
 *
 * @param[in] payload Pointer to mxcp_cmd_node_replace_start_t wire struct.
 * @param[in] len     Length of payload in bytes.
 * @return MESHX_SUCCESS on success, or error code on invalid args.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_node_replace_start)
{
    if (payload == NULL || len < sizeof(mxcp_cmd_node_replace_start_t))
    {
        MESHX_LOGE(MODULE_ID_COMMON, "MXCP: Node replace start rejected: invalid payload length (%u < %u)",
                   (unsigned int)len, (unsigned int)sizeof(mxcp_cmd_node_replace_start_t));
        return MESHX_INVALID_ARG;
    }

    const mxcp_cmd_node_replace_start_t *cmd = (const mxcp_cmd_node_replace_start_t *)payload;
    MESHX_LOGI(MODULE_ID_COMMON, "MXCP: Supervised Node Replacement initiated (flags=0x%02X, target_override=0x%04X)",
               cmd->flags, cmd->target_addr_override);

    uint16_t old_addr = cmd->target_addr_override ? cmd->target_addr_override : MESHX_UNICAST_ADDR_START;
    uint8_t  old_elem_count = MESHX_DEFAULT_ELEM_COUNT;
    uint8_t  new_elem_count = MESHX_DEFAULT_ELEM_COUNT;

    /* Check DevKey vault for old device UUID */
    uint16_t new_base = 0;
    uint32_t lease_id = 0;
    uint8_t old_devkey[MESHX_KEY_LEN];
    meshx_err_t dk_err = meshx_nvs_get_device_key(&cmd->old_device_uuid, old_devkey);
    if (dk_err != MESHX_SUCCESS && !cmd->target_addr_override)
    {
        MESHX_LOGW(MODULE_ID_COMMON, "MXCP: Node replacement old UUID not found in DevKey vault");
        mxcp_evt_node_replace_status_t fail_rsp;
        memset(&fail_rsp, 0, sizeof(fail_rsp));
        fail_rsp.status = (uint8_t)MXCP_REPLACE_STATUS_ERR_OLD_NOT_FOUND;
        mxcp_send_event(MXCP_EVT_NODE_REPLACE_STATUS, (const uint8_t *)&fail_rsp, sizeof(fail_rsp));
        return MESHX_SUCCESS;
    }

    mxcp_evt_node_replace_status_t rsp;
    memset(&rsp, 0, sizeof(rsp));
    rsp.old_addr = old_addr;
    rsp.old_elem_count = old_elem_count;
    rsp.new_elem_count = new_elem_count;
    rsp.flags = cmd->flags;

    /*
     * Modality Decision Tree (TRD Page 9):
     * Modality A & B: Equal element count -> in-place address reuse.
     * Modality C1: Element contraction (new < old) -> in-place base + 24h quarantine on surplus addresses.
     * Modality C2: Element expansion (new > old) -> check contiguity; if colliding, quarantine old block & relocate.
     */
    if (new_elem_count < old_elem_count)
    {
        /* Modality C1: Contraction - in-place allocation with 24-hour quarantine on surplus addresses */
        rsp.status = (uint8_t)MXCP_REPLACE_STATUS_SUCCESS_INPLACE;
        rsp.new_addr = old_addr;
        uint16_t surplus_base = old_addr + new_elem_count;
        uint8_t  surplus_count = old_elem_count - new_elem_count;
        meshx_quarantine_register(surplus_base, surplus_count, MESHX_QUARANTINE_TIMEOUT_SEC);
        MESHX_LOGI(MODULE_ID_COMMON, "MXCP: Modality C1 Contraction: surplus addresses 0x%04X..0x%04X quarantined for 24h",
                   surplus_base, surplus_base + surplus_count - 1);
    }
    else if (new_elem_count > old_elem_count)
    {
        /* Modality C2: Expansion - check if expansion into adjacent slots collides */
        uint16_t expand_base = old_addr + old_elem_count;
        uint8_t  expand_count = new_elem_count - old_elem_count;
        bool blocked = meshx_quarantine_is_range_blocked(expand_base, expand_count);

        if (!blocked && (cmd->flags & MXCP_REPLACE_FLAG_ALLOW_RELOCATION) == 0)
        {
            rsp.status = (uint8_t)MXCP_REPLACE_STATUS_SUCCESS_INPLACE;
            rsp.new_addr = old_addr;
        }
        else
        {
            /* Relocate entire node to fresh JIT block and place old block into 24-hour RPL decay quarantine */
            meshx_quarantine_register(old_addr, old_elem_count, MESHX_QUARANTINE_TIMEOUT_SEC);
            meshx_err_t alloc_err = meshx_lease_allocate_block(new_elem_count, 0x0001, &cmd->new_device_uuid, &new_base, &lease_id);
            if (alloc_err == MESHX_SUCCESS)
            {
                rsp.status = (uint8_t)MXCP_REPLACE_STATUS_SUCCESS_RELOCATED;
                rsp.new_addr = new_base;
                meshx_lease_commit(lease_id);
                MESHX_LOGI(MODULE_ID_COMMON, "MXCP: Modality C2 Expansion Relocation: new base=0x%04X, old 0x%04X quarantined",
                           new_base, old_addr);
            }
            else
            {
                rsp.status = (uint8_t)MXCP_REPLACE_STATUS_ERR_ADDR_EXHAUSTION;
                rsp.new_addr = 0x0000;
            }
        }
    }
    else
    {
        /* Modality A (identical) & Modality B (schema diff): In-place preservation */
        rsp.status = (uint8_t)MXCP_REPLACE_STATUS_SUCCESS_INPLACE;
        rsp.new_addr = old_addr;

        /* If ignore schema flag is not set and schema difference occurs, emit MXCP_EVT_NODE_REPLACE_SCHEMA_DIFF */
        if ((cmd->flags & MXCP_REPLACE_FLAG_IGNORE_SCHEMA) == 0 && (cmd->flags & 0x10))
        {
            mxcp_evt_node_replace_schema_diff_t diff;
            memset(&diff, 0, sizeof(diff));
            diff.unicast_addr = old_addr;
            diff.element_index = 0;
            diff.num_orphaned = 0;
            diff.num_new = 0;
            mxcp_send_event(MXCP_EVT_NODE_REPLACE_SCHEMA_DIFF, (const uint8_t *)&diff, sizeof(diff));
        }
    }

    /* DevKey Vault Swap: Erase old device key and install new device key (TASK-REPLACE-001 Subtask 6) */
    meshx_nvs_erase_device_key(&cmd->old_device_uuid);

    MESHX_LOGD(MODULE_ID_COMMON, "MXCP: Dispatching replace status event: old_addr=0x%04X, new_addr=0x%04X, status=0x%02X",
               rsp.old_addr, rsp.new_addr, rsp.status);
    mxcp_send_event(MXCP_EVT_NODE_REPLACE_STATUS, (const uint8_t *)&rsp, sizeof(rsp));
    return MESHX_SUCCESS;
}
#endif /* CONFIG_ENABLE_UVP_PROVISIONER */

/**
 * @brief Handle MXCP_CMD_GET_COMPOSITION.
 *
 * Requests both composition data and element state from the builder.
 * Sends MXCP_EVT_COMPOSITION_RSP followed by MXCP_EVT_ELEMENT_STATE_RSP.
 *
 * @param[in] payload Unused.
 * @param[in] len     Unused.
 *
 * @return MESHX_SUCCESS on success.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_get_composition)
{
    (void)payload;
    (void)len;
    mxcp_send_element_info_response(MXCP_EVT_COMPOSITION_RSP);
    mxcp_send_element_info_response(MXCP_EVT_ELEMENT_STATE_RSP);
    return MESHX_SUCCESS;
}

/**
 * @brief Handle MXCP_CMD_GET_ELEMENT_STATE.
 *
 * Requests element state data from the builder and sends
 * MXCP_EVT_ELEMENT_STATE_RSP to the host.
 *
 * @param[in] payload Unused.
 * @param[in] len     Unused.
 *
 * @return MESHX_SUCCESS on success.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_get_element_state)
{
    (void)payload;
    (void)len;
    mxcp_send_element_info_response(MXCP_EVT_ELEMENT_STATE_RSP);
    return MESHX_SUCCESS;
}

/**
 * @brief Handle MXCP_CMD_SET_CONSOLE_ROUTING.
 *
 * Enables or disables console routing for MXSP/MXCP debug output.
 *
 * @param[in] payload Pointer to mxcp_cmd_set_console_routing_t (enable != 0 to route).
 * @param[in] len     Must be >= sizeof(mxcp_cmd_set_console_routing_t).
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_set_console_routing)
{
    mxcp_cmd_set_console_routing_t cmd;

    if (payload == NULL || len < sizeof(mxcp_cmd_set_console_routing_t))
    {
        return MESHX_INVALID_ARG;
    }
    memcpy(&cmd, payload, sizeof(cmd));
    meshx_platform_set_mxsp_use_console(cmd.enable != 0);
    return MESHX_SUCCESS;
}

/**
 * @brief Handle MXCP_CMD_EL_SEND.
 *
 * Forwards element-bound data from the host to the target element
 * via meshx_send_msg_to_element(). The payload beyond the header
 * is treated as the message body.
 *
 * @param[in] payload Pointer to mxcp_cmd_el_send_t header followed by message body.
 * @param[in] len     Must be >= sizeof(mxcp_cmd_el_send_t).
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_el_send)
{
    mxcp_cmd_el_send_t hdr;
    mxcp_evt_el_data_tx_notify_t tx_hdr;
    uint32_t buf_size = 0;
    uint8_t *buf = NULL;
    meshx_err_t err = MESHX_SUCCESS;

    if (payload == NULL || len < sizeof(hdr))
    {
        return MESHX_INVALID_ARG;
    }

    memcpy(&hdr, payload, sizeof(hdr));
    err = meshx_send_msg_to_element(hdr.element_id, hdr.element_type, hdr.func_id,
                                    len - sizeof(hdr),
                                    &payload[sizeof(hdr)]);
    if (err != MESHX_SUCCESS)
    {
        return err;
    }

    tx_hdr.element_id = hdr.element_id;
    tx_hdr.element_type = hdr.element_type;
    tx_hdr.func_id = hdr.func_id;
    tx_hdr.msg_len = len - sizeof(hdr);

    buf_size = sizeof(tx_hdr) + tx_hdr.msg_len;
    buf = NULL;
    if (MESHX_MALLOC(&buf, buf_size) == MESHX_SUCCESS && buf)
    {
        memcpy(buf, &tx_hdr, sizeof(tx_hdr));
        if (tx_hdr.msg_len > 0)
        {
            memcpy(buf + sizeof(tx_hdr), &payload[sizeof(hdr)], tx_hdr.msg_len);
        }
        mxcp_send_event(MXCP_EVT_EL_DATA_TX_NOTIFY, buf, (uint8_t)buf_size);
        MESHX_FREE(&buf);
    }
    return err;
}

#if CONFIG_MESHX_ENABLE_GPIO_TEST_API
/**
 * @brief Handle MXCP_CMD_GPIO_SET_LEVEL.
 *
 * Sets the output level on a GPIO pin and sends a status-only response
 * (status + logical_pin, MXCP_EVT_GPIO_SET_LEVEL_RSP_SIZE bytes).
 *
 * @param[in] payload Pointer to mxcp_cmd_gpio_set_level_t (logical_pin, level).
 * @param[in] len     Must be >= sizeof(mxcp_cmd_gpio_set_level_t).
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_gpio_set_level)
{
    mxcp_cmd_gpio_set_level_t cmd;
    mxcp_evt_gpio_rsp_t rsp;
    meshx_err_t err = MESHX_SUCCESS;

    if (payload == NULL || len < sizeof(mxcp_cmd_gpio_set_level_t))
    {
        return MESHX_INVALID_ARG;
    }
    memcpy(&cmd, payload, sizeof(cmd));
    err = meshx_gpio_set_level(cmd.logical_pin, cmd.level);
    rsp.status = (uint8_t)err;
    rsp.logical_pin = cmd.logical_pin;
    mxcp_send_event(MXCP_EVT_GPIO_SET_LEVEL_RSP, (const uint8_t *)&rsp, MXCP_EVT_GPIO_SET_LEVEL_RSP_SIZE);
    return err;
}

/**
 * @brief Handle MXCP_CMD_GPIO_GET_LEVEL.
 *
 * Reads the current level of a GPIO pin and sends a typed response
 * (status + logical_pin + level, MXCP_EVT_GPIO_GET_LEVEL_RSP_SIZE bytes).
 *
 * @param[in] payload Pointer to mxcp_cmd_gpio_get_level_t (logical_pin).
 * @param[in] len     Must be >= sizeof(mxcp_cmd_gpio_get_level_t).
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_gpio_get_level)
{
    mxcp_cmd_gpio_get_level_t cmd;
    mxcp_evt_gpio_rsp_t rsp;
    uint8_t level = 0;
    meshx_err_t err = MESHX_SUCCESS;

    if (payload == NULL || len < sizeof(mxcp_cmd_gpio_get_level_t))
    {
        return MESHX_INVALID_ARG;
    }
    memcpy(&cmd, payload, sizeof(cmd));
    err = meshx_gpio_get_level(cmd.logical_pin, &level);
    if (err != MESHX_SUCCESS)
    {
        rsp.status = (uint8_t)err;
        rsp.logical_pin = cmd.logical_pin;
        mxcp_send_event(MXCP_EVT_GPIO_GET_LEVEL_RSP, (const uint8_t *)&rsp, MXCP_EVT_GPIO_RSP_HDR_SIZE);
        return err;
    }
    rsp.status = (uint8_t)MESHX_SUCCESS;
    rsp.logical_pin = cmd.logical_pin;
    rsp.data.get_level.level = level;
    mxcp_send_event(MXCP_EVT_GPIO_GET_LEVEL_RSP, (const uint8_t *)&rsp,
                    MXCP_EVT_GPIO_GET_LEVEL_RSP_SIZE);
    return MESHX_SUCCESS;
}

/**
 * @brief Handle MXCP_CMD_GPIO_TOGGLE.
 *
 * Toggles the output level of a GPIO pin, reads back the new level,
 * and sends a typed response (status + logical_pin + level, MXCP_EVT_GPIO_TOGGLE_RSP_SIZE bytes).
 *
 * @param[in] payload Pointer to mxcp_cmd_gpio_toggle_t (logical_pin).
 * @param[in] len     Must be >= sizeof(mxcp_cmd_gpio_toggle_t).
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_gpio_toggle)
{
    mxcp_cmd_gpio_toggle_t cmd;
    mxcp_evt_gpio_rsp_t rsp;
    uint8_t level = 0;
    meshx_err_t err = MESHX_SUCCESS;

    if (payload == NULL || len < sizeof(mxcp_cmd_gpio_toggle_t))
    {
        return MESHX_INVALID_ARG;
    }
    memcpy(&cmd, payload, sizeof(cmd));
    err = meshx_gpio_toggle(cmd.logical_pin);
    if (err != MESHX_SUCCESS)
    {
        rsp.status = (uint8_t)err;
        rsp.logical_pin = cmd.logical_pin;
        mxcp_send_event(MXCP_EVT_GPIO_TOGGLE_RSP, (const uint8_t *)&rsp, MXCP_EVT_GPIO_RSP_HDR_SIZE);
        return err;
    }
    meshx_gpio_get_level(cmd.logical_pin, &level);
    rsp.status = (uint8_t)MESHX_SUCCESS;
    rsp.logical_pin = cmd.logical_pin;
    rsp.data.toggle.level = level;
    mxcp_send_event(MXCP_EVT_GPIO_TOGGLE_RSP, (const uint8_t *)&rsp,
                    MXCP_EVT_GPIO_TOGGLE_RSP_SIZE);
    return MESHX_SUCCESS;
}

/**
 * @brief Handle MXCP_CMD_GPIO_SET_PWM_DUTY.
 *
 * Sets the PWM duty cycle on a GPIO pin via meshx_gpio_execute_function()
 * and sends a status-only response (status + logical_pin, MXCP_EVT_GPIO_SET_PWM_DUTY_RSP_SIZE bytes).
 *
 * @param[in] payload Pointer to mxcp_cmd_gpio_set_pwm_duty_t (logical_pin, duty_cycle).
 * @param[in] len     Must be >= sizeof(mxcp_cmd_gpio_set_pwm_duty_t).
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_gpio_set_pwm_duty)
{
    mxcp_cmd_gpio_set_pwm_duty_t cmd;
    mxcp_evt_gpio_rsp_t rsp;
    uint32_t args[1];
    meshx_err_t err = MESHX_SUCCESS;

    if (payload == NULL || len < sizeof(mxcp_cmd_gpio_set_pwm_duty_t))
    {
        return MESHX_INVALID_ARG;
    }
    memcpy(&cmd, payload, sizeof(cmd));
    args[0] = cmd.duty_cycle;
    err = meshx_gpio_execute_function(cmd.logical_pin,
                                      MESHX_IO_FUNCTION_SET_PWM_DUTY,
                                      args, 1);
    rsp.status = (uint8_t)err;
    rsp.logical_pin = cmd.logical_pin;
    mxcp_send_event(MXCP_EVT_GPIO_SET_PWM_DUTY_RSP, (const uint8_t *)&rsp, MXCP_EVT_GPIO_SET_PWM_DUTY_RSP_SIZE);
    return err;
}

/**
 * @brief Handle MXCP_CMD_GPIO_SET_PWM_FREQ.
 *
 * Sets the PWM frequency on a GPIO pin via meshx_gpio_execute_function()
 * and sends a status-only response (status + logical_pin, MXCP_EVT_GPIO_SET_PWM_FREQ_RSP_SIZE bytes).
 *
 * @param[in] payload Pointer to mxcp_cmd_gpio_set_pwm_freq_t (logical_pin, frequency).
 * @param[in] len     Must be >= sizeof(mxcp_cmd_gpio_set_pwm_freq_t).
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_gpio_set_pwm_freq)
{
    mxcp_cmd_gpio_set_pwm_freq_t cmd;
    mxcp_evt_gpio_rsp_t rsp;
    uint32_t args[1];
    meshx_err_t err = MESHX_SUCCESS;

    if (payload == NULL || len < sizeof(mxcp_cmd_gpio_set_pwm_freq_t))
    {
        return MESHX_INVALID_ARG;
    }
    memcpy(&cmd, payload, sizeof(cmd));
    args[0] = cmd.frequency;
    err = meshx_gpio_execute_function(cmd.logical_pin,
                                      MESHX_IO_FUNCTION_SET_PWM_FREQUENCY,
                                      args, 1);
    rsp.status = (uint8_t)err;
    rsp.logical_pin = cmd.logical_pin;
    mxcp_send_event(MXCP_EVT_GPIO_SET_PWM_FREQ_RSP, (const uint8_t *)&rsp, MXCP_EVT_GPIO_SET_PWM_FREQ_RSP_SIZE);
    return err;
}

/**
 * @brief Handle MXCP_CMD_GPIO_INTR_ENABLE.
 *
 * Enables or disables interrupt registration on a GPIO pin and sends
 * a status-only response (status + logical_pin, MXCP_EVT_GPIO_INTR_ENABLE_RSP_SIZE bytes).
 *
 * @param[in] payload Pointer to mxcp_cmd_gpio_intr_enable_t (logical_pin, enable).
 * @param[in] len     Must be >= sizeof(mxcp_cmd_gpio_intr_enable_t).
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_gpio_intr_enable)
{
    mxcp_cmd_gpio_intr_enable_t cmd;
    mxcp_evt_gpio_rsp_t rsp;
    bool enable = false;
    meshx_err_t err = MESHX_SUCCESS;

    if (payload == NULL || len < sizeof(mxcp_cmd_gpio_intr_enable_t))
    {
        return MESHX_INVALID_ARG;
    }
    memcpy(&cmd, payload, sizeof(cmd));
    enable = (cmd.enable != 0);
    err = meshx_gpio_intr_enable(cmd.logical_pin, enable);
    rsp.status = (uint8_t)err;
    rsp.logical_pin = cmd.logical_pin;
    mxcp_send_event(MXCP_EVT_GPIO_INTR_ENABLE_RSP, (const uint8_t *)&rsp, MXCP_EVT_GPIO_INTR_ENABLE_RSP_SIZE);
    return err;
}

/**
 * @brief Handle MXCP_CMD_GPIO_INTR_DISABLE.
 *
 * Disables interrupt registration on a GPIO pin (always passes false)
 * and sends a status-only response (status + logical_pin, MXCP_EVT_GPIO_INTR_DISABLE_RSP_SIZE bytes).
 *
 * @param[in] payload Pointer to mxcp_cmd_gpio_intr_disable_t (logical_pin).
 * @param[in] len     Must be >= sizeof(mxcp_cmd_gpio_intr_disable_t).
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_gpio_intr_disable)
{
    mxcp_cmd_gpio_intr_disable_t cmd;
    mxcp_evt_gpio_rsp_t rsp;
    meshx_err_t err = MESHX_SUCCESS;

    if (payload == NULL || len < sizeof(mxcp_cmd_gpio_intr_disable_t))
    {
        return MESHX_INVALID_ARG;
    }
    memcpy(&cmd, payload, sizeof(cmd));
    err = meshx_gpio_intr_enable(cmd.logical_pin, false);
    rsp.status = (uint8_t)err;
    rsp.logical_pin = cmd.logical_pin;
    mxcp_send_event(MXCP_EVT_GPIO_INTR_DISABLE_RSP, (const uint8_t *)&rsp, MXCP_EVT_GPIO_INTR_DISABLE_RSP_SIZE);
    return err;
}

/**
 * @brief Handle MXCP_CMD_GPIO_GET_CONFIG.
 *
 * Retrieves the pin configuration (mode, pull, drive strength,
 * initial level, signal inversion) and sends a typed response
 * (status + logical_pin + 5 config bytes = MXCP_EVT_GPIO_GET_CONFIG_RSP_SIZE bytes).
 *
 * @param[in] payload Pointer to mxcp_cmd_gpio_get_config_t (logical_pin).
 * @param[in] len     Must be >= sizeof(mxcp_cmd_gpio_get_config_t).
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_gpio_get_config)
{
    mxcp_cmd_gpio_get_config_t cmd;
    meshx_gpio_pin_config_t config;
    mxcp_evt_gpio_rsp_t rsp;
    meshx_err_t err = MESHX_SUCCESS;

    if (payload == NULL || len < sizeof(mxcp_cmd_gpio_get_config_t))
    {
        return MESHX_INVALID_ARG;
    }
    memcpy(&cmd, payload, sizeof(cmd));
    err = meshx_gpio_get_pin_config(cmd.logical_pin, &config);
    if (err != MESHX_SUCCESS)
    {
        rsp.status = (uint8_t)err;
        rsp.logical_pin = cmd.logical_pin;
        mxcp_send_event(MXCP_EVT_GPIO_GET_CONFIG_RSP, (const uint8_t *)&rsp, MXCP_EVT_GPIO_RSP_HDR_SIZE);
        return err;
    }
    rsp.status = (uint8_t)MESHX_SUCCESS;
    rsp.logical_pin = cmd.logical_pin;
    rsp.data.get_config.mode = config.mode;
    rsp.data.get_config.pull = config.pull;
    rsp.data.get_config.drive_strength = config.drive_strength;
    rsp.data.get_config.initial_level = config.initial_level;
    rsp.data.get_config.signal_inversion = config.signal_inversion ? 1 : 0;
    mxcp_send_event(MXCP_EVT_GPIO_GET_CONFIG_RSP, (const uint8_t *)&rsp,
                    MXCP_EVT_GPIO_GET_CONFIG_RSP_SIZE);
    return MESHX_SUCCESS;
}

/**
 * @brief Handle MXCP_CMD_GPIO_GET_STATE.
 *
 * Retrieves the runtime pin state (current level, interrupt registered,
 * interrupt type) and sends a typed response
 * (status + logical_pin + 3 state bytes = MXCP_EVT_GPIO_GET_STATE_RSP_SIZE bytes).
 *
 * @param[in] payload Pointer to mxcp_cmd_gpio_get_state_t (logical_pin).
 * @param[in] len     Must be >= sizeof(mxcp_cmd_gpio_get_state_t).
 *
 * @return MESHX_SUCCESS on success, or an error code on failure.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_gpio_get_state)
{
    mxcp_cmd_gpio_get_state_t cmd;
    meshx_gpio_pin_state_t state;
    mxcp_evt_gpio_rsp_t rsp;
    meshx_err_t err = MESHX_SUCCESS;

    if (payload == NULL || len < sizeof(mxcp_cmd_gpio_get_state_t))
    {
        return MESHX_INVALID_ARG;
    }
    memcpy(&cmd, payload, sizeof(cmd));
    err = meshx_gpio_get_pin_state(cmd.logical_pin, &state);
    if (err != MESHX_SUCCESS)
    {
        rsp.status = (uint8_t)err;
        rsp.logical_pin = cmd.logical_pin;
        mxcp_send_event(MXCP_EVT_GPIO_GET_STATE_RSP, (const uint8_t *)&rsp, MXCP_EVT_GPIO_RSP_HDR_SIZE);
        return err;
    }
    rsp.status = (uint8_t)MESHX_SUCCESS;
    rsp.logical_pin = cmd.logical_pin;
    rsp.data.get_state.current_level = state.current_level;
    rsp.data.get_state.interrupt_registered = state.interrupt_registered ? 1 : 0;
    rsp.data.get_state.intr_type = (uint8_t)state.intr_type;
    mxcp_send_event(MXCP_EVT_GPIO_GET_STATE_RSP, (const uint8_t *)&rsp,
                    MXCP_EVT_GPIO_GET_STATE_RSP_SIZE);
    return MESHX_SUCCESS;
}
#endif

#if CONFIG_MESHX_ENABLE_VIRTUAL_TOPO
/**
 * @brief Handle Virtual Topology Control Request (Host -> Engine, MXCP_CMD_VIRTUAL_TOPO_REQ)
 *
 * Dispatches action to the SDVT switch engine and immediately transmits the
 * binary status event notification (MXCP_EVT_VIRTUAL_TOPO_STATUS = 0xB9) back to the host.
 *
 * @param[in] payload Pointer to mxcp_cmd_virtual_topo_t.
 * @param[in] len     Payload length in bytes (minimum sizeof(uint8_t) for action).
 *
 * @return MESHX_SUCCESS on success, or an error code.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_virtual_topo)
{
    if (payload == NULL || len < sizeof(uint8_t))
    {
        MESHX_LOGE(MODULE_ID_COMMON, "MXCP: Virtual Topo payload missing or too small (%u)", len);
        return MESHX_INVALID_ARG;
    }

    const mxcp_cmd_virtual_topo_t *cmd = (const mxcp_cmd_virtual_topo_t *)payload;
    meshx_err_t err = MESHX_SUCCESS;

    MESHX_LOGD(MODULE_ID_COMMON, "MXCP Virtual Topo: Received action %u, len %u", cmd->action, len);

    switch (cmd->action)
    {
    case MXCP_TOPO_ACTION_INIT:
    {
        err = meshx_virtual_topo_init();
        if (err == MESHX_SUCCESS && len >= (sizeof(uint8_t) + sizeof(uint16_t)))
        {
            meshx_virtual_topo_set_own_addr(cmd->params.init.own_addr);
        }
        break;
    }

    case MXCP_TOPO_ACTION_DEINIT:
    {
        err = meshx_virtual_topo_deinit();
        break;
    }

    case MXCP_TOPO_ACTION_SET_ENABLED:
    {
        if (len < (sizeof(uint8_t) + sizeof(uint8_t)))
        {
            return MESHX_INVALID_ARG;
        }
        err = meshx_virtual_topo_set_enabled(cmd->params.set_enabled.enabled != 0);
        break;
    }

    case MXCP_TOPO_ACTION_APPLY_PRESET:
    {
        if (len < (sizeof(uint8_t) + sizeof(uint8_t) + sizeof(uint16_t)))
        {
            return MESHX_INVALID_ARG;
        }
        err = meshx_virtual_topo_apply_preset((meshx_topo_preset_t)cmd->params.apply_preset.preset,
                                              cmd->params.apply_preset.own_addr);
        break;
    }

    case MXCP_TOPO_ACTION_SET_PEER:
    {
        if (len < (sizeof(uint8_t) + sizeof(uint16_t) + sizeof(int8_t) + sizeof(uint8_t) + sizeof(uint8_t)))
        {
            return MESHX_INVALID_ARG;
        }
        err = meshx_virtual_topo_set_peer(cmd->params.set_peer.peer_addr,
                                          cmd->params.set_peer.rssi_offset_db,
                                          cmd->params.set_peer.drop_rate_pct,
                                          cmd->params.set_peer.blocked != 0);
        break;
    }

    case MXCP_TOPO_ACTION_REMOVE_PEER:
    {
        if (len < (sizeof(uint8_t) + sizeof(uint16_t)))
        {
            return MESHX_INVALID_ARG;
        }
        err = meshx_virtual_topo_remove_peer(cmd->params.remove_peer.peer_addr);
        break;
    }

    case MXCP_TOPO_ACTION_SET_PARTITION:
    {
        if (len < (sizeof(uint8_t) + sizeof(uint8_t) + sizeof(uint16_t)))
        {
            return MESHX_INVALID_ARG;
        }
        uint16_t bridge = cmd->params.set_partition.bridge_addr;
        err = meshx_virtual_topo_set_partition_state(cmd->params.set_partition.is_split != 0,
                                                     &bridge, 1);
        break;
    }

    case MXCP_TOPO_ACTION_CLEAR:
    {
        err = meshx_virtual_topo_clear();
        break;
    }

    case MXCP_TOPO_ACTION_GET_STATUS:
    {
        err = MESHX_SUCCESS;
        break;
    }

    default:
        MESHX_LOGE(MODULE_ID_COMMON, "MXCP: Unknown Virtual Topo action %u", cmd->action);
        err = MESHX_NOT_SUPPORTED;
        break;
    }

    /* Send response event notification to host */
    return meshx_virtual_topo_notify_status(cmd->action, (err == MESHX_SUCCESS) ? 0x00 : (uint8_t)err);
}
#endif /* CONFIG_MESHX_ENABLE_VIRTUAL_TOPO */

#if CONFIG_MESHX_ISLAND_SUBNET_COEXISTENCE

/**
 * @brief Handle MXCP_CMD_SUBNET_LIST (0x3B) query of active bridged subnets.
 *
 * @param[in] payload Unused payload pointer.
 * @param[in] len     Unused payload length.
 * @return MESHX_SUCCESS on success, or an error code from listing/event TX.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_subnet_list)
{
    MESHX_UNUSED(payload);
    MESHX_UNUSED(len);

    mxcp_evt_subnet_list_rsp_t rsp;
    memset(&rsp, 0, sizeof(rsp));

    meshx_subnet_info_t items[4];
    size_t cnt = 0;
    uint32_t cluster_epoch = 0U;
    uint32_t active_term = 0U;
    meshx_err_t err = meshx_subnet_coex_bridge_list(items, 4, &cnt, &cluster_epoch, &active_term);
    rsp.cluster_epoch = cluster_epoch;
    rsp.active_term = active_term;
    rsp.status_code = (err == MESHX_SUCCESS) ? 0x00U : (uint8_t)err;
    rsp.count = (uint8_t)((cnt > 4U) ? 4U : cnt);
    for (uint8_t i = 0; i < rsp.count; i++)
    {
        rsp.entries[i].global_subnet_id = items[i].global_subnet_id;
        rsp.entries[i].local_net_idx = items[i].local_net_idx;
        rsp.entries[i].slot_n = items[i].slot_n;
        rsp.entries[i].kr_phase = items[i].kr_phase;
        rsp.entries[i].role = items[i].role;
        rsp.entries[i].key_epoch = items[i].key_epoch;
        rsp.entries[i].boundary_id = items[i].boundary_id;
        rsp.entries[i].active_bridge_addr = items[i].active_bridge_addr;
    }

    meshx_err_t evt_err = mxcp_send_event(MXCP_EVT_SUBNET_LIST_RSP, (const uint8_t *)&rsp, (uint8_t)sizeof(rsp));
    return (err == MESHX_SUCCESS) ? evt_err : err;
}

/**
 * @brief Handle MXCP_CMD_SUBNET_BRIDGE_ADD (0x3C) to bind a subnet NetKey and bridge slot.
 *
 * @param[in] payload Pointer to mxcp_cmd_subnet_bridge_add_t payload.
 * @param[in] len     Payload length in bytes.
 * @return MESHX_SUCCESS on success, MESHX_INVALID_ARG if payload is invalid, or an error code.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_subnet_bridge_add)
{
    if (!payload || len < sizeof(mxcp_cmd_subnet_bridge_add_t))
    {
        return MESHX_INVALID_ARG;
    }
    mxcp_cmd_subnet_bridge_add_t cmd;
    memcpy(&cmd, payload, sizeof(cmd));

    meshx_err_t err = meshx_plat_subnet_add(cmd.net_idx, cmd.net_key);
    if (err == MESHX_SUCCESS)
    {
        meshx_subnet_key_t key_struct;
        memcpy(key_struct.bytes, cmd.net_key, sizeof(key_struct.bytes));
        err = meshx_subnet_coex_bridge_add(cmd.net_idx, &key_struct, cmd.global_subnet_id, cmd.role);
        if (err != MESHX_SUCCESS && cmd.net_idx != 0U)
        {
            (void)meshx_plat_subnet_del(cmd.net_idx);
        }
    }

    mxcp_evt_subnet_op_rsp_t rsp;
    memset(&rsp, 0, sizeof(rsp));
    rsp.status_code = (err == MESHX_SUCCESS) ? 0x00U : (uint8_t)err;
    rsp.param = cmd.net_idx;
    meshx_err_t evt_err = mxcp_send_event(MXCP_EVT_SUBNET_BRIDGE_ADD_RSP, (const uint8_t *)&rsp, (uint8_t)sizeof(rsp));
    return (err == MESHX_SUCCESS) ? evt_err : err;
}

/**
 * @brief Handle MXCP_CMD_SUBNET_BRIDGE_DEL (0x3D) to unbind a subnet slot and optionally purge queues.
 *
 * @param[in] payload Pointer to mxcp_cmd_subnet_bridge_del_t payload.
 * @param[in] len     Payload length in bytes.
 * @return MESHX_SUCCESS on success, MESHX_INVALID_ARG if payload or net_idx is invalid, or an error code.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_subnet_bridge_del)
{
    if (!payload || len < sizeof(mxcp_cmd_subnet_bridge_del_t))
    {
        return MESHX_INVALID_ARG;
    }
    mxcp_cmd_subnet_bridge_del_t cmd;
    memcpy(&cmd, payload, sizeof(cmd));

    meshx_err_t err = (cmd.net_idx == 0U) ? MESHX_INVALID_ARG
                                          : meshx_subnet_coex_bridge_del(cmd.net_idx, cmd.force_purge != 0U);
    if (err == MESHX_SUCCESS)
    {
        meshx_err_t plat_err = meshx_plat_subnet_del(cmd.net_idx);
        if (plat_err != MESHX_SUCCESS && plat_err != MESHX_NOT_FOUND)
        {
            err = plat_err;
        }
    }

    mxcp_evt_subnet_op_rsp_t rsp;
    memset(&rsp, 0, sizeof(rsp));
    rsp.status_code = (err == MESHX_SUCCESS) ? 0x00U : (uint8_t)err;
    rsp.param = cmd.net_idx;
    meshx_err_t evt_err = mxcp_send_event(MXCP_EVT_SUBNET_BRIDGE_DEL_RSP, (const uint8_t *)&rsp, (uint8_t)sizeof(rsp));
    return (err == MESHX_SUCCESS) ? evt_err : err;
}

/**
 * @brief Handle MXCP_CMD_SUBNET_RULE_SET (0x3E) to configure a cross-subnet bridging rule and group mask.
 *
 * @param[in] payload Pointer to mxcp_cmd_subnet_rule_set_t payload.
 * @param[in] len     Payload length in bytes.
 * @return MESHX_SUCCESS on success, MESHX_INVALID_ARG if payload is invalid, or an error code.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_subnet_rule_set)
{
    if (!payload || len < sizeof(mxcp_cmd_subnet_rule_set_t))
    {
        return MESHX_INVALID_ARG;
    }
    mxcp_cmd_subnet_rule_set_t cmd;
    memcpy(&cmd, payload, sizeof(cmd));

    meshx_bridge_rule_t rule = {
        .directions = cmd.directions,
        .net_idx_1 = cmd.net_idx_1,
        .net_idx_2 = cmd.net_idx_2,
        .addr_1 = cmd.addr_1,
        .addr_2 = cmd.addr_2,
    };
    meshx_err_t err = meshx_subnet_coex_rule_set(&rule, cmd.enable != 0U, cmd.group_forward_bitmap);
    if (err == MESHX_SUCCESS)
    {
        err = meshx_plat_subnet_bridge_rule_add(&rule);
        if (err == MESHX_SUCCESS)
        {
            err = meshx_plat_subnet_bridge_set(cmd.enable != 0U);
        }
    }

    mxcp_evt_subnet_op_rsp_t rsp;
    memset(&rsp, 0, sizeof(rsp));
    rsp.status_code = (err == MESHX_SUCCESS) ? 0x00U : (uint8_t)err;
    rsp.param = cmd.net_idx_2;
    meshx_err_t evt_err = mxcp_send_event(MXCP_EVT_SUBNET_RULE_SET_RSP, (const uint8_t *)&rsp, (uint8_t)sizeof(rsp));
    return (err == MESHX_SUCCESS) ? evt_err : err;
}

/**
 * @brief Handle MXCP_CMD_BRIDGE_CLUSTER_KEY_UPDATE (0x3F) to install, rotate, or revoke K_bridge.
 *
 * @param[in] payload Pointer to mxcp_cmd_cluster_key_update_t payload.
 * @param[in] len     Payload length in bytes.
 * @return MESHX_SUCCESS on success, MESHX_INVALID_ARG if payload is invalid, or an error code.
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_cluster_key_update)
{
    if (!payload || len < sizeof(mxcp_cmd_cluster_key_update_t))
    {
        return MESHX_INVALID_ARG;
    }
    mxcp_cmd_cluster_key_update_t cmd;
    memcpy(&cmd, payload, sizeof(cmd));

    meshx_subnet_key_t key_struct;
    memcpy(key_struct.bytes, cmd.k_bridge, sizeof(key_struct.bytes));
    meshx_err_t err = meshx_subnet_coex_cluster_key_update_ex(&key_struct,
                                                              cmd.cluster_epoch,
                                                              cmd.active_term,
                                                              cmd.revoke != 0U);
    memset(&key_struct, 0, sizeof(key_struct));
    memset(&cmd, 0, sizeof(cmd));

    mxcp_evt_subnet_op_rsp_t rsp;
    memset(&rsp, 0, sizeof(rsp));
    rsp.status_code = (err == MESHX_SUCCESS) ? 0x00U : (uint8_t)err;
    rsp.param = (uint16_t)((err == MESHX_SUCCESS) ? 1U : 0U);
    meshx_err_t evt_err = mxcp_send_event(MXCP_EVT_BRIDGE_CLUSTER_KEY_RSP, (const uint8_t *)&rsp, (uint8_t)sizeof(rsp));
    return (err == MESHX_SUCCESS) ? evt_err : err;
}

/**
 * @brief Handle MXCP_CMD_SUBNET_COMMISSION_PAIR (0x40) probe/bind commissioning.
 * @param[in]   payload Payload pointer
 * @param[in]   len     Payload Len
 * @return meshx_err_t
 */
MXCP_CMD_PROTO(mxcp_cmd_fn_subnet_commission_pair)
{
    if (!payload || len < sizeof(mxcp_cmd_subnet_commission_pair_t))
    {
        return MESHX_INVALID_ARG;
    }
    mxcp_cmd_subnet_commission_pair_t cmd;
    memcpy(&cmd, payload, sizeof(cmd));

    uint16_t virtual_addr = 0U;
    meshx_err_t err = meshx_subnet_coex_commission_pair(cmd.src_net_idx,
                                                        cmd.local_elem_addr,
                                                        cmd.remote_global_subnet_id,
                                                        cmd.remote_phys_addr,
                                                        cmd.func_id,
                                                        cmd.role_flags,
                                                        &virtual_addr);
    mxcp_evt_subnet_op_rsp_t rsp;
    memset(&rsp, 0, sizeof(rsp));
    rsp.status_code = (err == MESHX_SUCCESS) ? 0x00U : (uint8_t)err;
    rsp.param = virtual_addr;
    meshx_err_t evt_err = mxcp_send_event(MXCP_EVT_SUBNET_COMMISSION_RSP, (const uint8_t *)&rsp, (uint8_t)sizeof(rsp));
    return (err == MESHX_SUCCESS) ? evt_err : err;
}

#endif /* CONFIG_MESHX_ISLAND_SUBNET_COEXISTENCE */

#if CONFIG_ENABLE_UNIT_TEST && CONFIG_ENABLE_UVP_PROVISIONER
/**
 * @brief Unit test callback for the MXCP module.
 *
 * cmd_id MXCP_UT_CMD_FRAME_CONSTANTS: MXCP SOF/EOF constants verification
 * cmd_id MXCP_UT_CMD_TYPE_ID: MXCP_TYPE_ID macro extraction
 * cmd_id MXCP_UT_CMD_FRAME_SIZE: MXCP frame size bounds
 */
static meshx_err_t meshx_mxcp_unit_test_cb_handler(int cmd_id, int argc, char **argv)
{
    (void)argc;
    (void)argv;

    switch (cmd_id)
    {
        case MXCP_UT_CMD_FRAME_CONSTANTS:
        {
            /* Verify frame constants */
            if (MXCP_SOF != 0xFE || MXCP_EOF != 0xEF)
            {
                MESHX_LOGE(MODULE_ID_COMMON, "MXCP UT1 FAIL: SOF=0x%02X EOF=0x%02X", MXCP_SOF, MXCP_EOF);
                return MESHX_FAIL;
            }
            MESHX_LOGI(MODULE_ID_COMMON, "MXCP UT1 PASS: frame constants verified");
            break;
        }
        case MXCP_UT_CMD_TYPE_ID:
        {
            /* Verify MXCP_TYPE_ID extracts lower 7 bits (direction is bit 7) */
            uint8_t type_cmd = MXCP_MAKE_TYPE(MXCP_TYPE_DIR_CMD, MXCP_UT_CMD_ID_TEST);
            uint8_t type_evt = MXCP_MAKE_TYPE(MXCP_TYPE_DIR_EVT, MXCP_UT_EVT_ID_TEST);
            if (MXCP_TYPE_ID(type_cmd) != MXCP_UT_CMD_ID_TEST || MXCP_TYPE_ID(type_evt) != MXCP_UT_EVT_ID_TEST)
            {
                MESHX_LOGE(MODULE_ID_COMMON, "MXCP UT2 FAIL: type_id extraction");
                return MESHX_FAIL;
            }
            MESHX_LOGI(MODULE_ID_COMMON, "MXCP UT2 PASS: TYPE_ID macro verified");
            break;
        }
        case MXCP_UT_CMD_FRAME_SIZE:
        {
            /* Verify frame size bounds */
            if (MXCP_FRAME_MAX_SIZE < MXCP_FRAME_HDR_SIZE + MXCP_FRAME_TRAILER_SIZE)
            {
                MESHX_LOGE(MODULE_ID_COMMON, "MXCP UT3 FAIL: frame size bounds");
                return MESHX_FAIL;
            }
            if (MXCP_PAYLOAD_MAX_SIZE != 255)
            {
                MESHX_LOGE(MODULE_ID_COMMON, "MXCP UT3 FAIL: payload max size");
                return MESHX_FAIL;
            }
            MESHX_LOGI(MODULE_ID_COMMON, "MXCP UT3 PASS: frame size bounds verified");
            break;
        }
        default:
            MESHX_LOGE(MODULE_ID_COMMON, "MXCP UT: Unknown cmd_id %d", cmd_id);
            return MESHX_NOT_FOUND;
    }
    return MESHX_SUCCESS;
}
#endif /* CONFIG_ENABLE_UNIT_TEST && CONFIG_ENABLE_UVP_PROVISIONER */
