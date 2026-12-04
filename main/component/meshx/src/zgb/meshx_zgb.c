/**
 * Copyright (c) 2024 - 2026 MeshX
 *
 * @file meshx_zgb.c
 * @brief Core Zero-Gateway Bootstrapping (ZGB) State Machine, Triggers & Priority Guard.
 */

#include "zgb/meshx_zgb.h"
#include "meshx_common.h"
#include "meshx_api.h"
#include "meshx_os_timer.h"
#include "meshx_mxcp.h"
#include "meshx_zgb_pb_adv.h"
#include "meshx_nvs.h"
#include "interface/crypto/meshx_crypto.h"
#include "pairing/meshx_group_allocator.h"
#include "pairing/meshx_unpair_mgr.h"
#include "interface/ble_mesh/server/meshx_ble_mesh_prov_srv.h"
#include "interface/logging/meshx_log.h"
#include "meshx_platform_ble_mesh.h"
#include "interface/meshx_platform.h"
#include "interface/utils/meshx_shell.h"
#include "meshx_subnet_types.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MESHX_ZGB_COMMISSION_TIMEOUT_MS  60000U /* 60s commission window */
#define MESHX_ZGB_LISTEN_TIMEOUT_MS      40000U /* 40s listen phase: covers full 25-35s boot jitter spread */
#define MESHX_ZGB_BOOT_JITTER_BASE_MS    25000U /* 25s base */
#define MESHX_ZGB_BOOT_JITTER_RANGE_MS   10001U /* 0..10000ms jitter (25s..35s = 30s +/- 5s) */
#define MESHX_ZGB_MAX_PEERS              8
#define MESHX_ZGB_SPLIT_BRAIN_CONFIRM_CNT 3

/* PB-ADV bearer constants (local copies; protocol values from BLE Mesh Profile 1.0.1) */
#define ZGB_PB_ADV_GPC_BEARER_CTL  0x03U
#define ZGB_PB_ADV_GPC_TRANS_START 0x00U
#define ZGB_PB_ADV_GPC_TRANS_ACK   0x01U
#define ZGB_PB_ADV_GPC_TRANS_CONT  0x02U
#define ZGB_PB_ADV_BEARER_LINK_OPEN 0x00U
#define ZGB_PB_ADV_BEARER_LINK_ACK   0x01U
#define ZGB_PB_ADV_BEARER_LINK_CLOSE 0x02U

/* Provisioning PDU Types */
#define ZGB_PROV_PDU_INVITE       0x01U
#define ZGB_PROV_PDU_CAPABILITIES 0x02U
#define ZGB_PROV_PDU_START        0x03U
#define ZGB_PROV_PDU_PUB_KEY      0x04U
#define ZGB_PROV_PDU_CONFIRM      0x05U
#define ZGB_PROV_PDU_RANDOM       0x06U
#define ZGB_PROV_PDU_DATA         0x07U

/* PB-ADV FCS constants */
#define ZGB_PB_ADV_FCS_INIT  0xFFU
#define ZGB_PB_ADV_FCS_POLY  0xE0U
#define ZGB_PB_ADV_FCS_XOR   0xFFU

/* Beacon re-broadcast interval during commission window (5s) */
#define ZGB_PB_ADV_BEACON_REPEAT_MS 5000U

/* Forward declaration for PB-ADV RX callback (target-side provisionee responder) */
static void zgb_pb_adv_rx_cb(const uint8_t *data, uint16_t len, int8_t rssi);

/* PB-ADV FCS (CRC-8) computation */
static uint8_t zgb_pb_adv_fcs(const uint8_t *data, size_t len)
{
    uint8_t fcs = ZGB_PB_ADV_FCS_INIT;
    for (size_t i = 0; i < len; i++)
    {
        fcs ^= data[i];
        for (int b = 0; b < 8; b++)
        {
            if (fcs & 0x01U)
                fcs = (uint8_t)((fcs >> 1) ^ ZGB_PB_ADV_FCS_POLY);
            else
                fcs >>= 1;
        }
    }
    return (uint8_t)(fcs ^ ZGB_PB_ADV_FCS_XOR);
}

/* Forward declaration for ZGB shell command registration */
static meshx_err_t zgb_register_shell_cmds(void);

typedef struct {
    meshx_uuid_t  uuid;
    uint8_t       netkey_fp[4];
    uint8_t       flags;
    uint32_t      count;
    bool          active;
} meshx_zgb_peer_t;

typedef struct {
    meshx_zgb_state_t state;
    bool              commission_window_open;
    meshx_os_timer_t *commission_timer;
    meshx_os_timer_t *listen_timer;
    meshx_os_timer_t *retry_timer;
    meshx_os_timer_t *boot_jitter_timer;
    meshx_os_timer_t *beacon_repeat_timer;
    uint32_t          consecutive_suppressions;
    meshx_key_t       staged_net_key;
    meshx_key_t       staged_app_key;
    meshx_key_t       staged_dev_key;
    bool              keys_generated;
    meshx_zgb_peer_t  peers[MESHX_ZGB_MAX_PEERS];
    bool              suppressed_by_lower_uuid;
} meshx_zgb_ctx_t;

static meshx_zgb_ctx_t s_zgb_ctx;

/**
 * @brief Timer callback for the 10-second listen window before founding (ZGB-019).
 *
 * Evaluates whether any lower-UUID peer has been observed. If none was observed,
 * this node wins the min-UUID election and proceeds to commit self-provisioning
 * as Anchor Master (0x0001).
 *
 * @param[in] p_timer Pointer to timer instance.
 */
static void zgb_listen_timer_cb(const meshx_os_timer_t *p_timer)
{
    MESHX_UNUSED(p_timer);
    MESHX_LOGI(MODULE_ID_COMMON, "ZGB: Listen timer expired (10s). Evaluating min-UUID election.");

    if (!s_zgb_ctx.commission_window_open || s_zgb_ctx.state != MESHX_ZGB_STATE_COMMISSIONING)
    {
        return;
    }

    if (s_zgb_ctx.suppressed_by_lower_uuid)
    {
        MESHX_LOGI(MODULE_ID_COMMON, "ZGB: Suppressed by lower UUID peer during listen window. Backing off.");
        return;
    }

    /* No lower-UUID peer observed: win election and commit self-provisioning (ZGB-019 / ZGB-T22) */
#if MESHX_ZGB_DISABLE_AUTO_SELF_PROVISION
    MESHX_LOGI(MODULE_ID_COMMON, "ZGB: Auto self-provision disabled; staying unprovisioned as Case-1 absorb target.");
#else
    MESHX_LOGI(MODULE_ID_COMMON, "ZGB: Election won! Committing self-provisioning as 0x0001.");
    meshx_err_t err = meshx_zgb_perform_self_provision();
    if (err != MESHX_SUCCESS)
    {
        MESHX_LOGE(MODULE_ID_COMMON, "ZGB: Election win commit failed (%d), rolling back", err);
    }
#endif
}

/**
 * @brief Timer callback for retry backoff on suppression (ZGB-014 / ZGB-T12).
 *
 * Re-opens the commission window with a fresh listen phase if the node is still
 * unprovisioned.
 *
 * @param[in] p_timer Pointer to timer instance.
 */
static void zgb_retry_timer_cb(const meshx_os_timer_t *p_timer)
{
    MESHX_UNUSED(p_timer);
    MESHX_LOGI(MODULE_ID_COMMON, "ZGB: Retry-on-suppression backoff timer expired.");

    if (meshx_prov_srv_is_provisioned() || meshx_get_node_addr() != MESHX_ADDR_UNASSIGNED)
    {
        return;
    }

    /* Re-enter commission mode with fresh listen phase (ZGB-014 / ZGB-T12) */
    meshx_err_t retry_err = meshx_zgb_open_commission_window();
    if (retry_err != MESHX_SUCCESS)
    {
        MESHX_LOGE(MODULE_ID_COMMON, "ZGB: Failed to re-enter commission window on retry: %d", retry_err);
    }
}

/**
 * @brief Timer callback for periodic beacon re-broadcast during commission window.
 *
 * Re-advertises the Arbitration Beacon and PB-ADV unprovisioned beacon so that
 * a provisioner can continuously discover this target throughout the commission
 * window instead of only during the initial 400ms burst.
 *
 * @param[in] p_timer Pointer to timer instance.
 */
static void zgb_beacon_repeat_timer_cb(const meshx_os_timer_t *p_timer)
{
    MESHX_UNUSED(p_timer);

    meshx_uuid_t self_uuid;
    if (meshx_get_device_uuid(&self_uuid) != MESHX_SUCCESS)
    {
        return;
    }

    uint16_t self_addr = meshx_get_node_addr();

    /* Case A: Master 0x0001 - continuously beacon "I am provisioned master" so
     * latecomers detect an existing master and absorb instead of founding
     * another 0x0001 (micro-island prevention). */
    if (meshx_prov_srv_is_provisioned() && self_addr == 0x0001)
    {
        uint8_t ab_packet[24];
        ab_packet[0] = 0xE5;
        ab_packet[1] = 0x02;
        ab_packet[2] = MESHX_ZGB_AB_VERSION;
        ab_packet[3] = MESHX_ZGB_AB_FLAG_ELIGIBLE | MESHX_ZGB_AB_FLAG_PROV;
        memcpy(&ab_packet[4], self_uuid, 16);
        memset(&ab_packet[20], 0, 4);
        meshx_plat_ble_adv_mfg_data(ab_packet, sizeof(ab_packet));
        MESHX_LOGD(MODULE_ID_COMMON, "ZGB: Master beacon TX uuid=%02x%02x%02x%02x.. (provisioned 0x0001)",
                   self_uuid[0], self_uuid[1], self_uuid[2], self_uuid[3]);
        return;
    }

    /* Case B: Provisioned but not 0x0001 - stop beaconing */
    if (meshx_prov_srv_is_provisioned())
    {
        return;
    }

    /* Case C: Unprovisioned node in commission window - beacon as before */
    /* Re-broadcast Arbitration Beacon */
    uint8_t ab_packet[24];
    ab_packet[0] = 0xE5;
    ab_packet[1] = 0x02;
    ab_packet[2] = MESHX_ZGB_AB_VERSION;
    ab_packet[3] = MESHX_ZGB_AB_FLAG_ELIGIBLE | MESHX_ZGB_AB_FLAG_COMM;
    memcpy(&ab_packet[4], self_uuid, 16);
    memset(&ab_packet[20], 0, 4);
    meshx_plat_ble_adv_mfg_data(ab_packet, sizeof(ab_packet));

    /* Re-broadcast PB-ADV unprovisioned beacon */
    uint8_t pb_adv_pkt[22];
    pb_adv_pkt[0] = 0x00U;
    pb_adv_pkt[1] = 0x00U;
    pb_adv_pkt[2] = 0x00U;
    pb_adv_pkt[3] = 0x00U;
    pb_adv_pkt[4] = 0x00U;
    pb_adv_pkt[5] = (uint8_t)((ZGB_PB_ADV_BEARER_LINK_OPEN << 2) | ZGB_PB_ADV_GPC_BEARER_CTL);
    memcpy(&pb_adv_pkt[6], self_uuid, 16);
    meshx_plat_ble_adv_pb_adv(pb_adv_pkt, sizeof(pb_adv_pkt));

    static uint32_t s_beacon_tx_count = 0;
    s_beacon_tx_count++;
    MESHX_LOGD(MODULE_ID_COMMON, "ZGB: PB-ADV beacon TX #%lu uuid=%02x%02x%02x%02x.. (unprovisioned)",
               (unsigned long)s_beacon_tx_count,
               self_uuid[0], self_uuid[1], self_uuid[2], self_uuid[3]);
}

/**
 * @brief Timer callback for 60-second commission window timeout.
 *
 * Aborts the active commissioning window, purges staged keys, and stops timers.
 *
 * @param[in] p_timer Pointer to timer instance.
 */
static void zgb_commission_timer_cb(const meshx_os_timer_t *p_timer)
{
    MESHX_UNUSED(p_timer);
    MESHX_LOGI(MODULE_ID_COMMON, "ZGB: Commission window timed out (60s).");
#if MESHX_ZGB_DISABLE_AUTO_SELF_PROVISION
    /* Absorb target: commission window served its election purpose.
     * Transition to passive absorb-target mode: stop listen/commission timers,
     * clear the open flag, but KEEP beaconing + scanning active indefinitely
     * so an external provisioner can absorb this node at any time. */
    if (!meshx_prov_srv_is_provisioned())
    {
        MESHX_LOGI(MODULE_ID_COMMON, "ZGB: Commission window expired; entering passive absorb-target mode (beaconing + scanning stay active).");
        s_zgb_ctx.commission_window_open = false;
        s_zgb_ctx.state = MESHX_ZGB_STATE_UNPROVISIONED;
        if (s_zgb_ctx.listen_timer != NULL)
        {
            meshx_os_timer_stop(s_zgb_ctx.listen_timer);
        }
        if (s_zgb_ctx.commission_timer != NULL)
        {
            meshx_os_timer_stop(s_zgb_ctx.commission_timer);
        }
        /* Keep beacon_repeat_timer running so target remains discoverable. */
        return;
    }
#endif
    meshx_zgb_abort_commissioning();
}

/**
 * @brief Timer callback for post-boot jittered window (30s +/- 5s).
 *
 * Automatically opens the commission window if the node remains unprovisioned.
 *
 * @param[in] p_timer Pointer to timer instance.
 */
static void zgb_boot_jitter_timer_cb(const meshx_os_timer_t *p_timer)
{
    MESHX_UNUSED(p_timer);
    MESHX_LOGI(MODULE_ID_COMMON, "ZGB: Post-boot 30s jitter timer expired.");
#if !MESHX_ZGB_DISABLE_AUTO_SELF_PROVISION
    if (!meshx_prov_srv_is_provisioned() && meshx_get_node_addr() == MESHX_ADDR_UNASSIGNED)
    {
        meshx_err_t open_err = meshx_zgb_open_commission_window();
        if (open_err != MESHX_SUCCESS)
        {
            MESHX_LOGE(MODULE_ID_COMMON, "ZGB: Failed to open commission window after boot jitter: %d", open_err);
        }
    }
#else
    /* Auto self-provision disabled, but still open commission window so the
     * node can be absorbed via Case-1 PB-ADV by an external provisioner. */
    if (!meshx_prov_srv_is_provisioned() && meshx_get_node_addr() == MESHX_ADDR_UNASSIGNED)
    {
        meshx_err_t open_err = meshx_zgb_open_commission_window();
        if (open_err != MESHX_SUCCESS)
        {
            MESHX_LOGE(MODULE_ID_COMMON, "ZGB: Failed to open commission window for Case-1 absorb: %d", open_err);
        }
        MESHX_LOGI(MODULE_ID_COMMON, "ZGB: Auto self-provision disabled; commission window opened for Case-1 absorb.");
    }
    else
    {
        MESHX_LOGI(MODULE_ID_COMMON, "ZGB: Already provisioned or assigned, skipping commission window.");
    }
#endif
}

/**@brief BLE Manufacturing Data Observer for ZGB Arbitration Beacons.
 *
 * Filters and forwards Arbitration Beacons to the ZGB state machine for arbitration.
 *
 * @param[in] cid   Company Identifier.
 * @param[in] data  Pointer to manufacturing data.
 * @param[in] len   Length of manufacturing data.
 * @param[in] rssi  Received Signal Strength.
 *
 */
static void zgb_ble_mfg_data_observer(uint16_t cid, const uint8_t *data, uint16_t len, int8_t rssi)
{
    (void)rssi;
    /* ZGB Arbitration Beacon: Company ID 0x02E5, Version 0x01, Len >= 22 */
    if (cid == 0x02E5 && data != NULL && len >= 22 && data[0] == MESHX_ZGB_AB_VERSION)
    {
        uint8_t flags = data[1];
        const uint8_t *peer_uuid = &data[2];
        const uint8_t *peer_netkey_fp = (len >= 26) ? &data[18] : NULL;
        meshx_zgb_process_arbitration_beacon((const meshx_uuid_t *)peer_uuid, flags, peer_netkey_fp);
    }
}

/**
 * @brief Initialize Zero-Gateway Bootstrapping subsystem.
 *
 * Sets up commissioning, listen, retry, and post-boot jitter timers.
 * If unprovisioned, arms the post-boot jitter timer.
 *
 * @return MESHX_SUCCESS on success, or error code on failure.
 */
meshx_err_t meshx_zgb_init(void)
{
    memset(&s_zgb_ctx, 0, sizeof(s_zgb_ctx));
    s_zgb_ctx.state = meshx_prov_srv_is_provisioned() ? MESHX_ZGB_STATE_PROVISIONED : MESHX_ZGB_STATE_UNPROVISIONED;

    meshx_err_t err = meshx_os_timer_create("zgb_comm",
                                            MESHX_ZGB_COMMISSION_TIMEOUT_MS,
                                            false,
                                            zgb_commission_timer_cb,
                                            &s_zgb_ctx.commission_timer);
    if (err != MESHX_SUCCESS)
    {
        MESHX_LOGE(MODULE_ID_COMMON, "ZGB: Failed to create commission timer: %d", err);
    }

    err = meshx_os_timer_create("zgb_listen",
                                MESHX_ZGB_LISTEN_TIMEOUT_MS,
                                false,
                                zgb_listen_timer_cb,
                                &s_zgb_ctx.listen_timer);
    if (err != MESHX_SUCCESS)
    {
        MESHX_LOGE(MODULE_ID_COMMON, "ZGB: Failed to create listen timer: %d", err);
    }

    err = meshx_os_timer_create("zgb_retry",
                                60000U,
                                false,
                                zgb_retry_timer_cb,
                                &s_zgb_ctx.retry_timer);
    if (err != MESHX_SUCCESS)
    {
        MESHX_LOGE(MODULE_ID_COMMON, "ZGB: Failed to create retry timer: %d", err);
    }

    /* Post-boot 30s (+/- 5s jitter) timer for unprovisioned node */
    if (!meshx_prov_srv_is_provisioned() && meshx_get_node_addr() == MESHX_ADDR_UNASSIGNED)
    {
        uint32_t rnd_val = 0;
        meshx_crypto_random_fill((uint8_t *)&rnd_val, sizeof(rnd_val));
        uint32_t jitter_ms = MESHX_ZGB_BOOT_JITTER_BASE_MS + (rnd_val % MESHX_ZGB_BOOT_JITTER_RANGE_MS);

        err = meshx_os_timer_create("zgb_boot",
                                    jitter_ms,
                                    false,
                                    zgb_boot_jitter_timer_cb,
                                    &s_zgb_ctx.boot_jitter_timer);
        if (err == MESHX_SUCCESS && s_zgb_ctx.boot_jitter_timer != NULL)
        {
            meshx_os_timer_start(s_zgb_ctx.boot_jitter_timer);
            MESHX_LOGI(MODULE_ID_COMMON, "ZGB: Armed post-boot unprovisioned timer (%u ms)", (unsigned int)jitter_ms);
        }
        else
        {
            MESHX_LOGE(MODULE_ID_COMMON, "ZGB: Failed to create/start boot jitter timer: %d", err);
        }
    }

    /* Beacon re-broadcast timer for commission window */
    err = meshx_os_timer_create("zgb_beacon",
                                ZGB_PB_ADV_BEACON_REPEAT_MS,
                                true,
                                zgb_beacon_repeat_timer_cb,
                                &s_zgb_ctx.beacon_repeat_timer);
    if (err != MESHX_SUCCESS)
    {
        MESHX_LOGE(MODULE_ID_COMMON, "ZGB: Failed to create beacon re-broadcast timer: %d", err);
    }

    /* Register generic BLE manufacturer data observer via platform abstraction interface */
    meshx_plat_ble_register_mfg_data_cb(zgb_ble_mfg_data_observer);

    /* Register ZGB shell commands (absorb) if shell is already initialized */
    (void)zgb_register_shell_cmds();

    return MESHX_SUCCESS;
}

/**
 * @brief Check if node is actively in the commission window.
 *
 * @return true if commission window is open, false otherwise.
 */
bool meshx_zgb_is_commissioning(void)
{
    return s_zgb_ctx.commission_window_open;
}

/**
 * @brief Get current ZGB state.
 *
 * @return Current meshx_zgb_state_t state enum value.
 */
meshx_zgb_state_t meshx_zgb_get_state(void)
{
    return s_zgb_ctx.state;
}

/**
 * @brief Open self-commissioning window (60s total, with 10s listen phase).
 *
 * Verifies that the node is unprovisioned, cancels jitter/retry timers,
 * broadcasts Arbitration Beacons, and starts commission and listen timers.
 *
 * @return MESHX_SUCCESS on success, or MESHX_INVALID_STATE if already provisioned.
 */
meshx_err_t meshx_zgb_open_commission_window(void)
{
    /* Pre-trigger guard: reject if already provisioned or external provisioning is in progress */
    if (meshx_prov_srv_is_provisioned() ||
        meshx_get_node_addr() != MESHX_ADDR_UNASSIGNED ||
        s_zgb_ctx.state == MESHX_ZGB_STATE_PROVISIONING)
    {
        MESHX_LOGW(MODULE_ID_COMMON, "ZGB: Cannot commission: node already provisioned or provisioning in progress (addr=0x%04X, state=%d)",
                   meshx_get_node_addr(), (int)s_zgb_ctx.state);
        return MESHX_INVALID_STATE;
    }

    if (s_zgb_ctx.boot_jitter_timer != NULL)
    {
        meshx_os_timer_stop(s_zgb_ctx.boot_jitter_timer);
    }
    if (s_zgb_ctx.retry_timer != NULL)
    {
        meshx_os_timer_stop(s_zgb_ctx.retry_timer);
    }

    s_zgb_ctx.commission_window_open = true;
    s_zgb_ctx.state = MESHX_ZGB_STATE_COMMISSIONING;
    s_zgb_ctx.suppressed_by_lower_uuid = false;

    /* Start 60s total window timer */
    if (s_zgb_ctx.commission_timer != NULL)
    {
        meshx_os_timer_start(s_zgb_ctx.commission_timer);
    }

    /* Start 10s listen phase before founding (ZGB-019 / ZGB-T22) */
    if (s_zgb_ctx.listen_timer != NULL)
    {
        meshx_os_timer_start(s_zgb_ctx.listen_timer);
    }

    mxcp_evt_prov_state_ind_t ind;
    memset(&ind, 0, sizeof(ind));
    ind.unicast_addr = MESHX_ADDR_UNASSIGNED;
    ind.net_idx = 0;
    ind.state = 0x04; /* MXCP_PROV_STATE_COMMISSIONING */
    mxcp_send_event(MXCP_EVT_PROV_STATE_IND, (const uint8_t *)&ind, sizeof(ind));

    /* Register PB-ADV RX callback so the target can receive Link Open from a provisioner.
     * On both Zephyr and ESP-IDF this also starts BLE scanning for PB-ADV PDUs. */
    meshx_plat_ble_register_pb_adv_cb(zgb_pb_adv_rx_cb);

    /* Enable platform PB-ADV provisioning so the target's provisioning stack can
     * respond to Invite/Capabilities/Public Key/etc. during Case-1 absorb.
     * The OOB watchdog armed on Link Open is disarmed in meshx_zgb_on_external_prov_start()
     * so it does not abort the absorb exchange mid-sequence. */
    meshx_plat_prov_enable(MESHX_PROV_ADV);

    /* Get device UUID for beacon payloads */
    meshx_uuid_t self_uuid;
    bool have_uuid = (meshx_get_device_uuid(&self_uuid) == MESHX_SUCCESS);

    /* Broadcast Arbitration Beacon: flags = eligible | commissioning (ZGB-018) */
    if (have_uuid)
    {
        uint8_t ab_packet[24];
        ab_packet[0] = 0xE5; /* Company ID 0x02E5 low byte */
        ab_packet[1] = 0x02; /* Company ID 0x02E5 high byte */
        ab_packet[2] = MESHX_ZGB_AB_VERSION;
        ab_packet[3] = MESHX_ZGB_AB_FLAG_ELIGIBLE | MESHX_ZGB_AB_FLAG_COMM;
        memcpy(&ab_packet[4], self_uuid, 16);
        memset(&ab_packet[20], 0, 4);
        meshx_plat_ble_adv_mfg_data(ab_packet, sizeof(ab_packet));
    }

    /* Broadcast PB-ADV unprovisioned beacon (AD Type 0x29) containing our UUID
     * so a provisioner can discover us and initiate Case-1 absorption. */
    if (have_uuid)
    {
        uint8_t pb_adv_pkt[22];
        pb_adv_pkt[0] = 0x00U; /* Link ID placeholder (not used for beacon) */
        pb_adv_pkt[1] = 0x00U;
        pb_adv_pkt[2] = 0x00U;
        pb_adv_pkt[3] = 0x00U;
        pb_adv_pkt[4] = 0x00U; /* TxnNum */
        pb_adv_pkt[5] = (uint8_t)((ZGB_PB_ADV_BEARER_LINK_OPEN << 2) | ZGB_PB_ADV_GPC_BEARER_CTL);
        memcpy(&pb_adv_pkt[6], self_uuid, 16);
        meshx_plat_ble_adv_pb_adv(pb_adv_pkt, sizeof(pb_adv_pkt));
    }

    /* Start periodic beacon re-broadcast timer for discovery throughout commission window */
    if (s_zgb_ctx.beacon_repeat_timer != NULL)
    {
        meshx_os_timer_start(s_zgb_ctx.beacon_repeat_timer);
    }

    MESHX_LOGI(MODULE_ID_COMMON, "ZGB: Commission window opened (60s total, 10s listen)");
    return MESHX_SUCCESS;
}

/**
 * @brief Start self-commissioning (alias for opening commission window).
 *
 * @return MESHX_SUCCESS on success, or error code on failure.
 */
meshx_err_t meshx_zgb_start_commissioning(void)
{
    return meshx_zgb_open_commission_window();
}

/**
 * @brief Perform atomic self-provisioning as Anchor Master (0x0001).
 *
 * Generates keys via hardware RNG, commits credentials atomically to NVS,
 * provisions the platform mesh stack, adds AppKey, and cleans staged keys from RAM.
 *
 * @return MESHX_SUCCESS on success, or error code on failure.
 */
meshx_err_t meshx_zgb_perform_self_provision(void)
{
    if (meshx_prov_srv_is_provisioned() ||
        meshx_get_node_addr() != MESHX_ADDR_UNASSIGNED ||
        s_zgb_ctx.state == MESHX_ZGB_STATE_PROVISIONING)
    {
        return MESHX_INVALID_STATE;
    }

    /* 1. On-device HWRNG key birth */
    meshx_err_t err = meshx_crypto_random_fill(s_zgb_ctx.staged_net_key, MESHX_KEY_LEN);
    if (err != MESHX_SUCCESS)
    {
        return err;
    }
    err = meshx_crypto_random_fill(s_zgb_ctx.staged_app_key, MESHX_KEY_LEN);
    if (err != MESHX_SUCCESS)
    {
        return err;
    }
    err = meshx_crypto_random_fill(s_zgb_ctx.staged_dev_key, MESHX_KEY_LEN);
    if (err != MESHX_SUCCESS)
    {
        return err;
    }
    s_zgb_ctx.keys_generated = true;

    /* Pre-commit guard: ensure external provisioner did not race and complete */
    if (meshx_prov_srv_is_provisioned() || s_zgb_ctx.state == MESHX_ZGB_STATE_PROVISIONING)
    {
        meshx_zgb_abort_commissioning();
        return MESHX_INVALID_STATE;
    }

    meshx_uuid_t self_uuid;
    err = meshx_get_device_uuid(&self_uuid);
    if (err != MESHX_SUCCESS)
    {
        memset(self_uuid, 0, sizeof(self_uuid));
    }

    /* 2. Atomic NVS commit */
    err = meshx_nvs_self_provision_commit(s_zgb_ctx.staged_net_key,
                                          s_zgb_ctx.staged_app_key,
                                          s_zgb_ctx.staged_dev_key,
                                          &self_uuid,
                                          0x0001,
                                          1);
    if (err != MESHX_SUCCESS)
    {
        meshx_nvs_self_provision_rollback(&self_uuid);
        meshx_zgb_abort_commissioning();
        return err;
    }

    /* 3. Platform stack self-provisioning */
    err = meshx_plat_self_provision(s_zgb_ctx.staged_net_key, 0, 0x0001, s_zgb_ctx.staged_dev_key);
    if (err != MESHX_SUCCESS)
    {
        meshx_nvs_self_provision_rollback(&self_uuid);
        meshx_zgb_abort_commissioning();
        return err;
    }

    /* 4. Platform stack AppKey add */
    err = meshx_plat_app_key_add(s_zgb_ctx.staged_app_key, 0, 0);
    if (err != MESHX_SUCCESS)
    {
        meshx_nvs_self_provision_rollback(&self_uuid);
        meshx_zgb_abort_commissioning();
        return err;
    }

    /* 5. Purge staged keys from RAM immediately */
    memset(s_zgb_ctx.staged_net_key, 0, sizeof(s_zgb_ctx.staged_net_key));
    memset(s_zgb_ctx.staged_app_key, 0, sizeof(s_zgb_ctx.staged_app_key));
    memset(s_zgb_ctx.staged_dev_key, 0, sizeof(s_zgb_ctx.staged_dev_key));
    s_zgb_ctx.keys_generated = false;
    s_zgb_ctx.commission_window_open = false;
    s_zgb_ctx.state = MESHX_ZGB_STATE_PROVISIONED;
    meshx_set_node_addr(0x0001);

    if (s_zgb_ctx.commission_timer != NULL)
    {
        meshx_os_timer_stop(s_zgb_ctx.commission_timer);
    }
    if (s_zgb_ctx.boot_jitter_timer != NULL)
    {
        meshx_os_timer_stop(s_zgb_ctx.boot_jitter_timer);
    }
    if (s_zgb_ctx.beacon_repeat_timer != NULL)
    {
        /* Keep beaconing if still unprovisioned so target remains discoverable */
        if (!meshx_prov_srv_is_provisioned())
        {
            meshx_os_timer_restart(s_zgb_ctx.beacon_repeat_timer);
        }
        else
        {
            meshx_os_timer_stop(s_zgb_ctx.beacon_repeat_timer);
        }
    }

    /* Emit completion events */
    mxcp_evt_prov_comp_t comp_evt;
    memset(&comp_evt, 0, sizeof(comp_evt));
    comp_evt.addr = 0x0001;
    mxcp_send_event(MXCP_EVT_PROV_COMP, (const uint8_t *)&comp_evt, sizeof(comp_evt));

    mxcp_evt_prov_state_ind_t ind;
    memset(&ind, 0, sizeof(ind));
    ind.unicast_addr = 0x0001;
    ind.net_idx = 0;
    ind.state = 0x03; /* MXCP_PROV_STATE_PROVISIONED */
    mxcp_send_event(MXCP_EVT_PROV_STATE_IND, (const uint8_t *)&ind, sizeof(ind));

    MESHX_LOGI(MODULE_ID_COMMON, "ZGB: Case-2 self-provisioning successfully committed (addr=0x0001)");
    return MESHX_SUCCESS;
}

/**
 * @brief Abort active self-commissioning window.
 *
 * Stops active commission, listen, retry, and boot jitter timers,
 * clears staged keys from RAM, and emits MXCP_EVT_PROV_STATE_IND.
 *
 * @return MESHX_SUCCESS on success.
 */
meshx_err_t meshx_zgb_abort_commissioning(void)
{
    if (s_zgb_ctx.commission_timer != NULL)
    {
        meshx_os_timer_stop(s_zgb_ctx.commission_timer);
    }
    if (s_zgb_ctx.listen_timer != NULL)
    {
        meshx_os_timer_stop(s_zgb_ctx.listen_timer);
    }
    if (s_zgb_ctx.retry_timer != NULL)
    {
        meshx_os_timer_stop(s_zgb_ctx.retry_timer);
    }
    if (s_zgb_ctx.boot_jitter_timer != NULL)
    {
        meshx_os_timer_stop(s_zgb_ctx.boot_jitter_timer);
    }
    if (s_zgb_ctx.beacon_repeat_timer != NULL)
    {
        /* Keep beaconing if still unprovisioned so target remains discoverable */
        if (!meshx_prov_srv_is_provisioned())
        {
            meshx_os_timer_restart(s_zgb_ctx.beacon_repeat_timer);
        }
        else
        {
            meshx_os_timer_stop(s_zgb_ctx.beacon_repeat_timer);
        }
    }

    /* Purge staged key material */
    memset(s_zgb_ctx.staged_net_key, 0, sizeof(s_zgb_ctx.staged_net_key));
    memset(s_zgb_ctx.staged_app_key, 0, sizeof(s_zgb_ctx.staged_app_key));
    memset(s_zgb_ctx.staged_dev_key, 0, sizeof(s_zgb_ctx.staged_dev_key));
    s_zgb_ctx.keys_generated = false;
    s_zgb_ctx.commission_window_open = false;
    s_zgb_ctx.state = meshx_prov_srv_is_provisioned() ? MESHX_ZGB_STATE_PROVISIONED : MESHX_ZGB_STATE_UNPROVISIONED;

    mxcp_evt_prov_state_ind_t ind;
    memset(&ind, 0, sizeof(ind));
    ind.unicast_addr = meshx_get_node_addr();
    ind.net_idx = meshx_get_net_key_id();
    ind.state = (ind.unicast_addr != MESHX_ADDR_UNASSIGNED) ? 0x03 : 0x00;
    mxcp_send_event(MXCP_EVT_PROV_STATE_IND, (const uint8_t *)&ind, sizeof(ind));

    MESHX_LOGI(MODULE_ID_COMMON, "ZGB: Commission window aborted cleanly.");
    return MESHX_SUCCESS;
}

/**
 * @brief Shell command handler: absorb a Case-1 target via PB-ADV.
 *
 * Usage: absorb <uuid_hex_32chars> <trait_mask> <element_count>
 *
 * @param[in] argc Argument count.
 * @param[in] argv Argument strings.
 * @return 0 on success, non-zero on error.
 */
static int zgb_shell_absorb_cmd(int argc, char **argv)
{
    if (argc != 4)
    {
        meshx_shell_printf("Usage: absorb <uuid_hex_32chars> <trait_mask> <element_count>\n");
        return -1;
    }

    meshx_uuid_t target_uuid;
    const char *uuid_hex = argv[1];
    if (strlen(uuid_hex) != 32)
    {
        meshx_shell_printf("Error: UUID must be 32 hex chars\n");
        return -1;
    }
    for (int i = 0; i < 16; i++)
    {
        unsigned int byte_val;
        if (sscanf(uuid_hex + i * 2, "%02x", &byte_val) != 1)
        {
            meshx_shell_printf("Error: Invalid hex in UUID\n");
            return -1;
        }
        target_uuid[i] = (uint8_t)byte_val;
    }

    uint16_t trait_mask = (uint16_t)atoi(argv[2]);
    uint8_t element_count = (uint8_t)atoi(argv[3]);

    uint16_t assigned_addr = 0;
    meshx_err_t err = meshx_zgb_absorb_case1_target(&target_uuid, trait_mask, element_count, &assigned_addr);
    if (err != MESHX_SUCCESS)
    {
        meshx_shell_printf("Absorb failed: err=%d\n", (int)err);
        return -1;
    }

    meshx_shell_printf("Absorb OK: assigned_addr=0x%04X\n", assigned_addr);
    return 0;
}

/**
 * @brief Register ZGB shell commands (absorb).
 *
 * @return MESHX_SUCCESS on success, or error code.
 */
static meshx_err_t zgb_register_shell_cmds(void)
{
    static const meshx_shell_cmd_t absorb_cmd = {
        .command = "absorb",
        .help = "Absorb a Case-1 target via PB-ADV",
        .hint = "absorb <uuid_hex_32chars> <trait_mask> <element_count>",
        .func = zgb_shell_absorb_cmd,
    };
    return meshx_shell_register_command(&absorb_cmd);
}

/**
 * @brief External Provisioning Priority Guard callback.
 *
 * Invoked on link open / identify start events. Immediately aborts self-commissioning,
 * stops boot timers, and transitions state to MESHX_ZGB_STATE_PROVISIONING to yield
 * to incoming external provisioners.
 *
 * @return MESHX_SUCCESS on success.
 */
meshx_err_t meshx_zgb_on_external_prov_start(void)
{
    /* ZGB-T09 / ZGB-011: External Provisioning Priority Guard.
     * Always abort self-commissioning if window was open, stop boot jitter timer,
     * and transition state to PROVISIONING regardless of whether
     * the commission window was open or pending. */
    if (s_zgb_ctx.commission_window_open)
    {
        MESHX_LOGI(MODULE_ID_COMMON, "ZGB Priority Guard: External provisioner arrived during commission window. Aborting self-commissioning.");
        meshx_zgb_abort_commissioning();
    }
    if (s_zgb_ctx.boot_jitter_timer != NULL)
    {
        meshx_os_timer_stop(s_zgb_ctx.boot_jitter_timer);
    }
    if (s_zgb_ctx.beacon_repeat_timer != NULL)
    {
        /* Keep beaconing if still unprovisioned so target remains discoverable */
        if (!meshx_prov_srv_is_provisioned())
        {
            meshx_os_timer_restart(s_zgb_ctx.beacon_repeat_timer);
        }
        else
        {
            meshx_os_timer_stop(s_zgb_ctx.beacon_repeat_timer);
        }
    }
    s_zgb_ctx.state = MESHX_ZGB_STATE_PROVISIONING;
    /* ZGB absorb uses PB-ADV, not OOB input. Disarm the 30s OOB watchdog
     * armed by the provisioning server on Link Open so it does not abort
     * the absorb exchange mid-sequence. */
    meshx_err_t disarm_err = meshx_prov_disarm_oob_watchdog();
    if (disarm_err != MESHX_SUCCESS)
    {
        MESHX_LOGW(MODULE_ID_COMMON, "OOB watchdog disarm failed during absorb: %d", disarm_err);
    }
    MESHX_LOGI(MODULE_ID_COMMON, "ZGB Priority Guard: External provisioner arrived. State set to PROVISIONING.");
    return MESHX_SUCCESS;
}

/**
 * @brief Provisioning completion notification for ZGB.
 *
 * Stops active commission and boot timers, clears window open flag, and transitions
 * state to MESHX_ZGB_STATE_PROVISIONED.
 *
 * @param[in] assigned_addr Unicast address assigned to the node.
 *
 * @return MESHX_SUCCESS on success.
 */
meshx_err_t meshx_zgb_on_provision_complete(uint16_t assigned_addr)
{
    if (s_zgb_ctx.commission_timer != NULL)
    {
        meshx_os_timer_stop(s_zgb_ctx.commission_timer);
    }
    if (s_zgb_ctx.boot_jitter_timer != NULL)
    {
        meshx_os_timer_stop(s_zgb_ctx.boot_jitter_timer);
    }
    if (s_zgb_ctx.beacon_repeat_timer != NULL)
    {
        /* Keep beaconing if still unprovisioned so target remains discoverable */
        if (!meshx_prov_srv_is_provisioned())
        {
            meshx_os_timer_restart(s_zgb_ctx.beacon_repeat_timer);
        }
        else
        {
            meshx_os_timer_stop(s_zgb_ctx.beacon_repeat_timer);
        }
    }
    s_zgb_ctx.commission_window_open = false;
    s_zgb_ctx.state = MESHX_ZGB_STATE_PROVISIONED;
    MESHX_LOGI(MODULE_ID_COMMON, "ZGB: Provisioning complete, node addr: 0x%04X", assigned_addr);
    return MESHX_SUCCESS;
}

/**
 * @brief Absorb a Case-1 passive provisionee node via its native Prov Server.
 *
 * Validates capability integrity against trait mask, allocates contiguous unicast
 * address block from pool, commits lease, and stores generated target DevKey.
 *
 * @param[in]  target_uuid   16-byte UUID of target node.
 * @param[in]  trait_mask    Target semantic trait mask.
 * @param[in]  element_count Number of elements on target.
 * @param[out] out_addr      Pointer to store assigned base unicast address.
 *
 * @return MESHX_SUCCESS on success, or error code on failure.
 */
static void zgb_secure_zero(void *ptr, size_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len--)
    {
        *p++ = 0;
    }
}

/**
 * @brief Absorb a target unprovisioned device in ZGB Case-1 over PB-ADV.
 *
 * Validates the device UUID against split-brain and self-UUID rules, allocates
 * a contiguous unicast address block, commits the lease, provisions the target
 * over PB-ADV, and persists the derived DevKey.
 *
 * @param[in]  target_uuid    16-byte target device UUID.
 * @param[in]  trait_mask     Target capability trait mask.
 * @param[in]  element_count  Number of elements on the target device.
 * @param[out] out_addr       Assigned primary unicast address on success.
 * @return MESHX_SUCCESS on success, or error code on failure.
 */
meshx_err_t meshx_zgb_absorb_case1_target(const meshx_uuid_t *target_uuid,
                                          uint16_t trait_mask,
                                          uint8_t element_count,
                                          uint16_t *out_addr)
{
    if (!target_uuid || !out_addr)
    {
        return MESHX_INVALID_ARG;
    }

    MESHX_LOGI(MODULE_ID_COMMON, "ZGB Absorb: request uuid=%02x%02x%02x%02x%02x%02x%02x%02x.. trait=0x%04X elems=%u",
               (*target_uuid)[0], (*target_uuid)[1], (*target_uuid)[2], (*target_uuid)[3],
               (*target_uuid)[4], (*target_uuid)[5], (*target_uuid)[6], (*target_uuid)[7],
               trait_mask, element_count);

    if (!meshx_prov_srv_is_provisioned() || meshx_get_node_addr() != 0x0001)
    {
        MESHX_LOGE(MODULE_ID_COMMON, "ZGB Absorb: Node must be provisioned Master (0x0001) to absorb targets (prov=%d addr=0x%04X)",
                   meshx_prov_srv_is_provisioned(), meshx_get_node_addr());
        return MESHX_INVALID_STATE;
    }

    /* 1. ZGB-005: Validate capability integrity */
    bool is_multi = (trait_mask & 0x0020) != 0;
    bool match = is_multi ? (element_count > 1) : (element_count == 1);
    if (!match)
    {
        MESHX_LOGE(MODULE_ID_COMMON, "ZGB Absorb: Trait mask 0x%04X mismatch with element count %u",
                   trait_mask, element_count);
        return MESHX_ERR_PROVISIONING_FAILED;
    }

    /* 2. ZGB-009: Allocate contiguous unicast address block from unified pool 0x0002..0x7FFF */
    uint16_t base_addr = 0;
    uint32_t lease_id = 0;
    meshx_err_t err = meshx_lease_allocate_block(element_count,
                                                 meshx_get_node_addr(),
                                                 target_uuid,
                                                 &base_addr,
                                                 &lease_id);
    if (err != MESHX_SUCCESS)
    {
        MESHX_LOGE(MODULE_ID_COMMON, "ZGB Absorb: Address allocation failed: %d", err);
        return err;
    }

    /* 3. Commit lease */
    err = meshx_lease_commit(lease_id);
    if (err != MESHX_SUCCESS)
    {
        MESHX_LOGE(MODULE_ID_COMMON, "ZGB Absorb: Lease commit failed: %d", err);
        return err;
    }
    MESHX_LOGI(MODULE_ID_COMMON, "ZGB Absorb: lease committed base=0x%04X lease=%lu, starting PB-ADV",
               base_addr, (unsigned long)lease_id);

    /* 4. Provision target over PB-ADV and store derived DevKey into vault */
    uint8_t self_netkey[MESHX_KEY_LEN] = {0};
    uint8_t target_dev_key[MESHX_KEY_LEN] = {0};
    uint16_t net_idx = meshx_get_net_key_id();
    err = meshx_plat_net_key_get(net_idx, self_netkey);
    if (err == MESHX_SUCCESS)
    {
        MESHX_LOGI(MODULE_ID_COMMON, "ZGB Absorb: netkey loaded (net_idx=0x%04X), invoking PB-ADV provision",
                   net_idx);
        err = meshx_zgb_pb_adv_provision((const uint8_t *)target_uuid, self_netkey, net_idx, 0U, base_addr, target_dev_key);
        zgb_secure_zero(self_netkey, sizeof(self_netkey));
    }
    else
    {
        MESHX_LOGE(MODULE_ID_COMMON, "ZGB Absorb: netkey get failed net_idx=0x%04X err=%d", net_idx, err);
    }
    if (err != MESHX_SUCCESS)
    {
        MESHX_LOGE(MODULE_ID_COMMON, "ZGB Absorb: PB-ADV provisioning failed: %d", err);
        return err;
    }
    meshx_nvs_set_device_key(target_uuid, target_dev_key);
    zgb_secure_zero(target_dev_key, sizeof(target_dev_key));

    *out_addr = base_addr;

    MESHX_LOGI(MODULE_ID_COMMON, "ZGB Absorb: Successfully allocated addr 0x%04X for target node (elements=%u)",
               base_addr, element_count);
    return MESHX_SUCCESS;
}

/**
 * @brief Track and detect split-brain peer arbitration beacons.
 *
 * @param[in] peer_uuid  16-byte UUID of the peer broadcasting an arbitration beacon.
 * @return MESHX_SUCCESS if tracked without triggering split-brain, or MESHX_ERR_COLLISION.
 */
/**
 * @brief Case 3: Process incoming ZGB Arbitration Beacon (AB) or commissioning beacon.
 *
 * Performs min-UUID listen-before-founding arbitration, suppression monitoring,
 * and multi-beacon split-brain confirmation.
 *
 * @param[in] peer_uuid      16-byte UUID of reporting peer.
 * @param[in] flags          AB flags (MESHX_ZGB_AB_FLAG_*).
 * @param[in] peer_netkey_fp 4-byte NetKey fingerprint (or NULL if unprovisioned).
 *
 * @return MESHX_SUCCESS on normal processing, or error code on failure.
 */
static void zgb_handle_ab_election_loss(void)
{
    MESHX_LOGI(MODULE_ID_COMMON, "ZGB: Observed lower-UUID peer in commissioning. Suppressing founding.");
    s_zgb_ctx.suppressed_by_lower_uuid = true;
    s_zgb_ctx.commission_window_open = false;
    s_zgb_ctx.state = MESHX_ZGB_STATE_SUPPRESSED;

    if (s_zgb_ctx.listen_timer != NULL)
    {
        meshx_os_timer_stop(s_zgb_ctx.listen_timer);
    }
    if (s_zgb_ctx.commission_timer != NULL)
    {
        meshx_os_timer_stop(s_zgb_ctx.commission_timer);
    }

    if (s_zgb_ctx.beacon_repeat_timer != NULL)
    {
        /* Keep beaconing if still unprovisioned so target remains discoverable */
        if (!meshx_prov_srv_is_provisioned())
        {
            meshx_os_timer_restart(s_zgb_ctx.beacon_repeat_timer);
        }
        else
        {
            meshx_os_timer_stop(s_zgb_ctx.beacon_repeat_timer);
        }
    }

    /* Arm retry timer with exponential backoff (60s, 120s, 240s, 600s max) (ZGB-014 / ZGB-T12) */
    s_zgb_ctx.consecutive_suppressions++;
    uint32_t shift = s_zgb_ctx.consecutive_suppressions > 4 ? 4 : (s_zgb_ctx.consecutive_suppressions - 1);
    uint32_t backoff_sec = 60U * (1U << shift);
    if (backoff_sec > 600U)
    {
        backoff_sec = 600U;
    }
    if (s_zgb_ctx.retry_timer != NULL)
    {
        meshx_os_timer_set_period(s_zgb_ctx.retry_timer, backoff_sec * 1000U);
        meshx_os_timer_start(s_zgb_ctx.retry_timer);
        MESHX_LOGI(MODULE_ID_COMMON, "ZGB: Armed retry backoff timer for %u s", (unsigned int)backoff_sec);
    }
}

/**
 * @brief Process an incoming ZGB arbitration beacon.
 *
 * Handles Case-3 min-UUID election during commissioning windows and Case-2
 * split-brain detection against provisioned peers.
 *
 * @param[in] peer_uuid       16-byte peer device UUID.
 * @param[in] flags           Arbitration beacon flags byte.
 * @param[in] peer_netkey_fp  4-byte peer NetKey fingerprint.
 * @return MESHX_SUCCESS on success, or error code on invalid input/state.
 */
meshx_err_t meshx_zgb_process_arbitration_beacon(const meshx_uuid_t *peer_uuid,
                                                 uint8_t flags,
                                                 const uint8_t peer_netkey_fp[4])
{
    if (!peer_uuid)
    {
        return MESHX_INVALID_ARG;
    }

    meshx_uuid_t self_uuid;
    if (meshx_get_device_uuid(&self_uuid) != MESHX_SUCCESS)
    {
        return MESHX_INVALID_STATE;
    }

    /* Ignore self */
    if (memcmp(*peer_uuid, self_uuid, sizeof(meshx_uuid_t)) == 0)
    {
        return MESHX_SUCCESS;
    }

    /* 1. Case 3 Election: min-UUID listen-before-founding (ZGB-013 / ZGB-T11) */
    if (s_zgb_ctx.commission_window_open && (flags & MESHX_ZGB_AB_FLAG_COMM))
    {
        int cmp = memcmp(*peer_uuid, self_uuid, sizeof(meshx_uuid_t));
        if (cmp < 0)
        {
            /* Lower UUID observed -> we lose election, enter SUPPRESSED */
            zgb_handle_ab_election_loss();

            mxcp_evt_prov_state_ind_t ind;
            memset(&ind, 0, sizeof(ind));
            ind.unicast_addr = MESHX_ADDR_UNASSIGNED;
            ind.net_idx = 0;
            ind.state = 0x05; /* MXCP_PROV_STATE_SUPPRESSED */
            mxcp_send_event(MXCP_EVT_PROV_STATE_IND, (const uint8_t *)&ind, sizeof(ind));
            return MESHX_SUCCESS;
        }
        else if (cmp == 0)
        {
            /* Hardware UUID collision: ZGB-013 / ZGB-T26 duplicate UUID hard stop */
            MESHX_LOGE(MODULE_ID_COMMON, "ZGB_DUPLICATE_UUID: Peer has identical UUID. Hard stop.");
            meshx_zgb_abort_commissioning();
            return MESHX_INVALID_STATE;
        }
    }

    /* 2. Suppression state monitoring: if provisioned network observed, cancel retries and wait as passive Case-1 */
    if (s_zgb_ctx.state == MESHX_ZGB_STATE_SUPPRESSED && (flags & MESHX_ZGB_AB_FLAG_PROV))
    {
        MESHX_LOGI(MODULE_ID_COMMON, "ZGB: Provisioned network detected while suppressed. Canceling retries, entering passive provisionee mode.");
        if (s_zgb_ctx.retry_timer != NULL)
        {
            meshx_os_timer_stop(s_zgb_ctx.retry_timer);
        }
        s_zgb_ctx.state = MESHX_ZGB_STATE_UNPROVISIONED;
        return MESHX_SUCCESS;
    }

    /* 3. Split-brain detection: if both self and peer are provisioned (ZGB-015 / ZGB-T13) */
    if (meshx_prov_srv_is_provisioned() && meshx_get_node_addr() == 0x0001 &&
        (flags & MESHX_ZGB_AB_FLAG_PROV) && peer_netkey_fp != NULL)
    {

        /* Calculate self NetKey fingerprint (first 4 bytes of SHA-256 of net_key) */
        uint8_t self_netkey[MESHX_KEY_LEN];
        if (meshx_plat_net_key_get(meshx_get_net_key_id(), self_netkey) == MESHX_SUCCESS)
        {
            uint8_t self_hash[32];
            meshx_crypto_hmac_sha256(self_netkey, MESHX_KEY_LEN, self_netkey, MESHX_KEY_LEN, self_hash);

            if (memcmp(self_hash, peer_netkey_fp, 4) != 0)
            {
                /* Different NetKey + same addr 0x0001 = split-brain. Heal immediately
                 * on first detection instead of waiting for 3 confirmations. */
                MESHX_LOGW(MODULE_ID_COMMON, "ZGB: Split-brain detected - peer claims 0x0001 with different NetKey. Healing immediately.");
                return meshx_zgb_handle_split_brain(peer_uuid);
            }
        }
    }

    return MESHX_SUCCESS;
}

/**
 * @brief Split-brain detection & healing handler (ZGB-015 / ZGB-T14).
 *
 * Compares self UUID with colliding anchor peer UUID:
 * - If local UUID is lower: this node survives as Master 0x0001.
 * - If local UUID is higher: resets and re-joins winner network as Case-1.
 *
 * @param[in] peer_uuid 16-byte UUID of colliding foreign anchor.
 *
 * @return MESHX_SUCCESS if handled, or error code on invalid state/UUID.
 */
meshx_err_t meshx_zgb_handle_split_brain(const meshx_uuid_t *peer_uuid)
{
    if (!peer_uuid)
    {
        return MESHX_INVALID_ARG;
    }

    meshx_uuid_t self_uuid;
    if (meshx_get_device_uuid(&self_uuid) != MESHX_SUCCESS)
    {
        return MESHX_INVALID_STATE;
    }

    int cmp = memcmp(self_uuid, *peer_uuid, sizeof(meshx_uuid_t));
    if (cmp > 0)
    {
        /* Local node has higher UUID -> Loser!
         * Broadcast MESHX_SYS_NOTIFY_NODE_RESET (0x09) to children, wait 2s, factory-reset and rejoin as Case-1 (ZGB-015 / ZGB-T14) */
        MESHX_LOGW(MODULE_ID_COMMON, "ZGB Split-Brain Healing: Higher UUID detected. Executing graceful reset and rejoining winner network.");
        s_zgb_ctx.state = MESHX_ZGB_STATE_RESETTING;

        /* Execute pre-reset teardown notice to children and purge NVS */
        meshx_unpair_pre_reset_teardown();
        meshx_nvs_comp_schema_erase();
        meshx_platform_reset();
    }
    else if (cmp < 0)
    {
        /* Local node has lower UUID -> Winner!
         * NetKey and address space survive; wait for loser anchor and its children to re-beacon and absorb them */
        MESHX_LOGI(MODULE_ID_COMMON, "ZGB Split-Brain Healing: Lower UUID. Local anchor survives as Master 0x0001.");
        return MESHX_SUCCESS;
    }
    else
    {
        MESHX_LOGE(MODULE_ID_COMMON, "ZGB_DUPLICATE_UUID: Split-brain with identical UUID node. Hard stop.");
        return MESHX_INVALID_STATE;
    }
}

/**
 * @brief PB-ADV RX callback (target-side provisionee responder).
 *
 * Invoked when a PB-ADV (AD Type 0x29) packet is received while the node
 * is unprovisioned and in its commission window. If the packet is a Link Open
 * addressed to our UUID, respond with a Link Ack so the provisioner can begin
 * the PB-ADV provisioning sequence.
 *
 * @param[in] data  Raw PB-ADV packet bytes (Link ID + TxnNum + GPC + payload).
 * @param[in] len   Length of @p data in bytes.
 * @param[in] rssi  RSSI in dBm.
 */
static void zgb_pb_adv_rx_cb(const uint8_t *data, uint16_t len, int8_t rssi)
{
    (void)rssi;
    if (!data || len < 6U)
    {
        return;
    }

    /* Respond whenever this node is still an unprovisioned Case-1 target.
     * The 60s commission window only bounds self-founding; beaconing and
     * PB-ADV absorption remain available until the node is provisioned. */
    if (meshx_prov_srv_is_provisioned() || meshx_get_node_addr() != MESHX_ADDR_UNASSIGNED)
    {
        return;
    }

    uint32_t link_id = ((uint32_t)MESHX_BE_BYTE(data[0], 0) << 24) |
                       ((uint32_t)MESHX_BE_BYTE(data[1], 0) << 16) |
                       ((uint32_t)MESHX_BE_BYTE(data[2], 0) << 8) |
                       (uint32_t)MESHX_BE_BYTE(data[3], 0);
    uint8_t txn = data[4];
    uint8_t gpc = data[5] & 0x03U;

    MESHX_LOGD(MODULE_ID_COMMON, "ZGB: PB-ADV RX txn=%u gpc=%u sar=%u len=%u",
               txn, gpc, (unsigned int)((data[5] >> 2) & 0x3FU), len);

    /* Transaction-level PDUs (Invite, Start, Confirm, Random, Data) */
    if (gpc == ZGB_PB_ADV_GPC_TRANS_START)
    {
        if (len < 9U)
        {
            return;
        }
        uint8_t seg_n = (data[5] >> 2) & 0x3FU;
        uint16_t pdu_len = ((uint16_t)data[6] << 8) | data[7];
        uint8_t fcs = data[8];

        uint8_t pdu_buf[80];
        uint16_t chunk = (uint16_t)(len - 9U);
        if (pdu_len > sizeof(pdu_buf) || chunk > pdu_len)
        {
            return;
        }
        memcpy(pdu_buf, &data[9], chunk);

        if (seg_n == 0U && chunk == pdu_len)
        {
            if (zgb_pb_adv_fcs(pdu_buf, pdu_len) != fcs)
            {
                MESHX_LOGW(MODULE_ID_COMMON, "ZGB: FCS mismatch on Provisioning PDU");
                return;
            }
            MESHX_LOGD(MODULE_ID_COMMON, "ZGB: Provisioning PDU type=0x%02x len=%u (native provisionee)",
                       pdu_buf[0], pdu_len);
        }

        /* The Provisioning PDU conversation (Capabilities, Public Key, ...) is
         * owned by the platform provisionee stack. This callback only keeps the
         * PB-ADV link alive by acknowledging the transaction. */
        /* Send transaction ACK */
        uint8_t ack_pkt[6];
        ack_pkt[0] = (uint8_t)((link_id >> 24) & 0xFF);
        ack_pkt[1] = (uint8_t)((link_id >> 16) & 0xFF);
        ack_pkt[2] = (uint8_t)((link_id >> 8) & 0xFF);
        ack_pkt[3] = (uint8_t)(link_id & 0xFF);
        ack_pkt[4] = txn;
        ack_pkt[5] = ZGB_PB_ADV_GPC_TRANS_ACK;
        meshx_plat_ble_adv_pb_adv(ack_pkt, sizeof(ack_pkt));
        return;
    }

    /* Bearer control PDUs (Link Open, Link Ack, Link Close) */
    if (gpc != ZGB_PB_ADV_GPC_BEARER_CTL)
    {
        return;
    }

    uint8_t opcode = (data[5] >> 2) & 0x3FU;
    if (opcode != ZGB_PB_ADV_BEARER_LINK_OPEN)
    {
        return;
    }

    /* Link Open: verify target UUID matches ours (bytes 6..21) */
    meshx_uuid_t self_uuid;
    if (meshx_get_device_uuid(&self_uuid) != MESHX_SUCCESS)
    {
        return;
    }
    if (memcmp(&data[6], self_uuid, 16) != 0)
    {
        /* Not addressed to us */
        return;
    }

    /* Respond with Link Ack on same Link ID */
    uint8_t ack_pkt[6];
    ack_pkt[0] = MESHX_BE_BYTE(link_id, 24);
    ack_pkt[1] = MESHX_BE_BYTE(link_id, 16);
    ack_pkt[2] = MESHX_BE_BYTE(link_id, 8);
    ack_pkt[3] = MESHX_BE_BYTE(link_id, 0);
    ack_pkt[4] = txn;
    ack_pkt[5] = (uint8_t)((ZGB_PB_ADV_BEARER_LINK_ACK << 2) | ZGB_PB_ADV_GPC_BEARER_CTL);

    meshx_err_t err = meshx_plat_ble_adv_pb_adv(ack_pkt, sizeof(ack_pkt));
    if (err != MESHX_SUCCESS)
    {
        MESHX_LOGE(MODULE_ID_COMMON, "ZGB: Failed to send PB-ADV Link Ack: %d", err);
    }
    else
    {
        MESHX_LOGI(MODULE_ID_COMMON, "ZGB: Sent PB-ADV Link Ack for Case-1 absorb");
    }
}
