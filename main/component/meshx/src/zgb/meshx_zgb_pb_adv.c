/**
 * @file meshx_zgb_pb_adv.c
 * @brief Provisioning-over-BLE-Adv (PB-ADV) initiator implementation for ZGB Case-1.
 *
 * Implements the full PB-ADV provisioning sequence (Link Open, Invite, Capabilities,
 * Start, Public Key, Confirmation, Random, Data, Complete, Link Close) as defined
 * in the BLE Mesh Profile 1.0.1. Provides functions for provisioning an unprovisioned
 * target device over PB-ADV and for receiving PB-ADV PDUs from provisioners.
 *
 * @author Pranjal Chanda
 * @date 2026-11-29
 */

#include "zgb/meshx_zgb_pb_adv.h"
#include "interface/crypto/meshx_crypto.h"
#include "interface/logging/meshx_log.h"
#include "meshx_api.h"
#include "meshx_common.h"
#include "meshx_os_timer.h"
#include "interface/rtos/meshx_sem.h"
#include "meshx_subnet_types.h"
#include <string.h>

#define MODULE_ID MODULE_ID_COMMON

/* PB-ADV PDU buffer sizes */
#define PB_ADV_RX_PDU_SIZE   80U
#define PB_ADV_PROV_PDU_SIZE 17U
#define PB_ADV_DATA_PDU_SIZE 34U
#define PB_ADV_CLOSE_PDU_SIZE 7U
#define PB_ADV_OPEN_PDU_SIZE 22U
#define PB_ADV_ACK_PDU_SIZE  6U
#define PB_ADV_SEND_PDU_SIZE 29U

/**
 * @brief Delay helper for PB-ADV timing.
 *
 * Wraps meshx_task_delay() to provide a consistent sleep interface for PB-ADV
 * inter-frame timing requirements.
 *
 * @param[in] ms  Delay in milliseconds.
 */
#define pb_adv_sleep_ms(ms) meshx_task_delay(ms)

/* PB-ADV Timing constants */
#define PB_ADV_LINK_OPEN_INTERVAL_MS 1000U
#define PB_ADV_LINK_OPEN_TIMEOUT_MS 60000U

/* Inter-segment and acknowledgment polling intervals */
#define PB_ADV_SEG_CONT_GAP_MS   80U   /* delay between continuation segments */
#define PB_ADV_TX_ACK_POLL_MS    25U   /* TransAck poll period after last segment */
#define PB_ADV_TX_ACK_POLL_COUNT 10U   /* TransAck polls per transmit attempt */
#define PB_ADV_RX_ACK_GAP_MS     60U   /* settle time after sending TransAck */
#define PB_ADV_RX_POLL_MS        20U   /* Provisioning PDU receive poll period */

/* Per-PDU transaction timeouts */
#define PB_ADV_INVITE_TIMEOUT_MS     3000U
#define PB_ADV_START_TIMEOUT_MS      3000U
#define PB_ADV_PUB_KEY_TX_TIMEOUT_MS 4000U
#define PB_ADV_PUB_KEY_RX_TIMEOUT_MS 4000U
#define PB_ADV_CONFIRM_TIMEOUT_MS    3000U
#define PB_ADV_RANDOM_TIMEOUT_MS     3000U
#define PB_ADV_DATA_TIMEOUT_MS       4000U
#define PB_ADV_COMPLETE_TIMEOUT_MS   5000U

/* PB-ADV Bearer Opcodes (GPC = 0x03) */
#define PB_ADV_GPC_TRANS_START 0x00U
#define PB_ADV_GPC_TRANS_ACK   0x01U
#define PB_ADV_GPC_TRANS_CONT  0x02U
#define PB_ADV_GPC_BEARER_CTL  0x03U

#define PB_ADV_BEARER_LINK_OPEN  0x00U
#define PB_ADV_BEARER_LINK_ACK   0x01U
#define PB_ADV_BEARER_LINK_CLOSE 0x02U

/* Provisioning PDU Types */
#define PROV_PDU_INVITE       0x00U
#define PROV_PDU_CAPABILITIES 0x01U
#define PROV_PDU_START        0x02U
#define PROV_PDU_PUB_KEY      0x03U
#define PROV_PDU_CONFIRM      0x05U
#define PROV_PDU_RANDOM       0x06U
#define PROV_PDU_DATA         0x07U
#define PROV_PDU_COMPLETE     0x08U
#define PROV_PDU_FAILED       0x09U

/* AES-CMAC constants */
#define MESHX_AES_CMAC_RCON 0x87U
#define MESHX_MSB_MASK      0x80U
#define PB_ADV_DEFAULT_LINK_ID 0x12345678U

/* PB-ADV FCS (CRC-8) constants */
#define PB_ADV_FCS_INIT 0xFFU
#define PB_ADV_FCS_XOR  0xFFU
#define PB_ADV_FCS_POLY 0xE0U

/* -------------------------------------------------------------------------- */
/* AES-CMAC / s1 / k1 helpers (Mesh Profile 1.0.1 Section 3.8.2)              */
/* -------------------------------------------------------------------------- */

/**
 * @brief Compute 128-bit bitwise XOR of two 16-byte blocks.
 *
 * @param[in]  a    First 16-byte input block.
 * @param[in]  b    Second 16-byte input block.
 * @param[out] out  16-byte output block (a ^ b).
 */
static void xor_128(const uint8_t *a, const uint8_t *b, uint8_t *out)
{
    for (int i = 0; i < 16; i++)
    {
        out[i] = (uint8_t)(a[i] ^ b[i]);
    }
}

/**
 * @brief Left-shift a 128-bit block by one bit (big-endian) for AES-CMAC subkey generation.
 *
 * @param[in]  in   16-byte input block.
 * @param[out] out  16-byte shifted output block.
 */
static void leftshift_onebit(const uint8_t *in, uint8_t *out)
{
    uint8_t overflow = 0;
    for (int i = 15; i >= 0; i--)
    {
        out[i] = (uint8_t)((in[i] << 1) | overflow);
        overflow = (in[i] & MESHX_MSB_MASK) ? 1U : 0U;
    }
}

/**
 * @brief Compute AES-CMAC over an arbitrary-length message using a 128-bit key.
 *
 * @param[in]  key  16-byte AES-128 key.
 * @param[in]  msg  Pointer to input message bytes.
 * @param[in]  len  Length of @p msg in bytes.
 * @param[out] mac  16-byte output CMAC tag.
 */
static void aes_cmac(const meshx_key_t key, const uint8_t *msg, size_t len, meshx_key_t mac)
{
    meshx_key_t L = {0};
    meshx_key_t K1 = {0};
    meshx_key_t K2 = {0};
    meshx_key_t zero = {0};
    meshx_crypto_aes_ecb_encrypt(key, zero, L);

    leftshift_onebit(L, K1);
    if (L[0] & MESHX_MSB_MASK)
    {
        K1[15] ^= MESHX_AES_CMAC_RCON;
    }
    leftshift_onebit(K1, K2);
    if (K1[0] & MESHX_MSB_MASK)
    {
        K2[15] ^= MESHX_AES_CMAC_RCON;
    }

    size_t n = (len + 15U) / 16U;
    bool flag = (len > 0 && (len % 16U) == 0);
    if (n == 0)
    {
        n = 1;
        flag = false;
    }

    meshx_key_t X = {0};
    meshx_key_t Y = {0};
    meshx_key_t M_last = {0};

    for (size_t i = 0; i < n - 1; i++)
    {
        xor_128(X, &msg[i * 16U], Y);
        meshx_crypto_aes_ecb_encrypt(key, Y, X);
    }

    size_t rem = len - (n - 1) * 16U;
    if (flag)
    {
        xor_128(&msg[(n - 1) * 16U], K1, M_last);
    }
    else
    {
        memset(M_last, 0, 16);
        if (rem > 0)
        {
            memcpy(M_last, &msg[(n - 1) * 16U], rem);
        }
        M_last[rem] = MESHX_MSB_MASK;
        xor_128(M_last, K2, M_last);
    }

    xor_128(X, M_last, Y);
    meshx_crypto_aes_ecb_encrypt(key, Y, mac);
}

/**
 * @brief BLE Mesh s1 salt derivation function: AES-CMAC(0^128, M).
 *
 * @param[in]  m    Input message bytes.
 * @param[in]  len  Length of @p m in bytes.
 * @param[out] out  16-byte derived salt output.
 */
static void mesh_s1(const meshx_key_t m, size_t len, meshx_key_t out)
{
    meshx_key_t zero_key = {0};
    aes_cmac(zero_key, m, len, out);
}

/**
 * @brief BLE Mesh k1 key derivation function: AES-CMAC(AES-CMAC(salt, N), P).
 *
 * @param[in]  n      Input key material N.
 * @param[in]  n_len  Length of @p n in bytes.
 * @param[in]  salt   16-byte salt value.
 * @param[in]  p      Context info bytes P.
 * @param[in]  p_len  Length of @p p in bytes.
 * @param[out] out    16-byte derived key output.
 */
static void mesh_k1(const meshx_key_t n, size_t n_len, const meshx_key_t salt,
                    const uint8_t *p, size_t p_len, meshx_key_t out)
{
    meshx_key_t T = {0};
    aes_cmac(salt, n, n_len, T);        /* T = AES-CMAC(salt, N) */
    aes_cmac(T, p, p_len, out);         /* out = AES-CMAC(T, P) */
}

/* -------------------------------------------------------------------------- */
/* PB-ADV FCS (CRC-8, poly 0xE0 reflected / 0x07 normal, init 0xFF, xor 0xFF) */
/* -------------------------------------------------------------------------- */

/**
 * @brief Compute BLE Mesh PB-ADV 8-bit FCS (CRC-8) over a Provisioning PDU.
 *
 * @param[in] data  Pointer to Provisioning PDU bytes.
 * @param[in] len   Length of @p data in bytes.
 * @return 8-bit FCS checksum.
 */
static uint8_t pb_adv_fcs(const uint8_t *data, size_t len)
{
    uint8_t fcs = PB_ADV_FCS_INIT;
    for (size_t i = 0; i < len; i++)
    {
        fcs ^= data[i];
        for (int b = 0; b < 8; b++)
        {
            if (fcs & 0x01U)
            {
                fcs = (uint8_t)((fcs >> 1) ^ PB_ADV_FCS_POLY);
            }
            else
            {
                fcs >>= 1;
            }
        }
    }
    return (uint8_t)(fcs ^ PB_ADV_FCS_XOR);
}

/* -------------------------------------------------------------------------- */
/* PB-ADV Session State & RX Reassembly                                       */
/* -------------------------------------------------------------------------- */

/**
 * @brief PB-ADV session state context.
 *
 * Holds the runtime state for a single PB-ADV provisioning session, including
 * link identification, transaction tracking, and PDU reassembly state.
 */
typedef struct {
    bool active;                /**< Whether a PB-ADV session is currently active. */
    uint32_t link_id;           /**< Link identifier for this PB-ADV session. */
    uint8_t tx_txn;             /**< Next transaction number to transmit. */
    uint8_t tx_pending_txn;     /**< Transaction number awaiting TRANS-ACK. */
    uint8_t rx_txn;             /**< Transaction number currently being received. */
    bool link_acked;            /**< Whether Link Ack has been received. */
    bool tx_acked;              /**< Whether the last transmitted PDU was TRANS-ACKed. */
    bool rx_ready;              /**< Whether a complete PDU has been received. */
    meshx_sem_t link_open_sem;  /**< Semaphore for Link Open completion signaling. */
    meshx_os_timer_t *link_open_timer;  /**< Periodic Link Open timer. */
    uint32_t link_open_elapsed;  /**< Elapsed ms since Link Open started. */
    meshx_err_t link_open_result;  /**< Link Open result code. */
    uint8_t rx_pdu[PB_ADV_RX_PDU_SIZE];         /**< Buffer for received Provisioning PDU data. */
    uint16_t rx_total_len;      /**< Total length of the received PDU. */
    uint8_t rx_fcs;             /**< FCS byte of the received PDU. */
    uint8_t rx_seg_n;           /**< Total number of segments in the received PDU. */
    uint8_t rx_seg_mask;        /**< Bitmask of received segments. */
    uint16_t rx_received_len;   /**< Total bytes received so far. */
    meshx_uuid_t target_uuid;   /**< Target UUID for Link Open PDU. */
} pb_adv_ctx_t;

static pb_adv_ctx_t s_pb_ctx = {0};               /**< Active PB-ADV session context. */
static bool s_cb_registered = false;              /**< Whether PB-ADV RX callback is registered. */

/**
 * @brief Platform RX callback for incoming PB-ADV (AD type 0x29) frames.
 *
 * Reassembles Transaction Start/Continuation segments, records Link Ack and
 * Transaction Ack, and signals PDU readiness to the initiator state machine.
 *
 * @param[in] data  Raw PB-ADV packet bytes (Link ID + Transaction + GPC + payload).
 * @param[in] len   Length of @p data in bytes.
 * @param[in] rssi  Received signal strength indicator in dBm.
 * @return None.
 */
static void pb_adv_rx_cb(const uint8_t *data, uint16_t len, int8_t rssi)
{
    (void)rssi;
    if (!s_pb_ctx.active || !data || len < 6U)
    {
        return;
    }

    uint32_t link_id = ((uint32_t)MESHX_BE_BYTE(data[0], 0) << 24) |
                       ((uint32_t)MESHX_BE_BYTE(data[1], 0) << 16) |
                       ((uint32_t)MESHX_BE_BYTE(data[2], 0) << 8) |
                       (uint32_t)MESHX_BE_BYTE(data[3], 0);
    if (link_id != s_pb_ctx.link_id)
    {
        return;
    }

    uint8_t txn = data[4];
    uint8_t gpc = data[5] & 0x03U;

    MESHX_LOGD(MODULE_ID, "PB-ADV RX: link=0x%08lx txn=%u gpc=%u len=%u rssi=%d",
               (unsigned long)link_id, txn, gpc, len, rssi);

    if (gpc == PB_ADV_GPC_BEARER_CTL)
    {
        uint8_t opcode = (data[5] >> 2) & 0x3FU;
        MESHX_LOGD(MODULE_ID, "PB-ADV RX: BearerCtl opcode=%u", opcode);
        if (opcode == PB_ADV_BEARER_LINK_ACK)
        {
            s_pb_ctx.link_acked = true;
            MESHX_LOGI(MODULE_ID, "PB-ADV RX: Link Ack received for link=0x%08lx",
                       (unsigned long)link_id);
        }
        return;
    }

    if (gpc == PB_ADV_GPC_TRANS_ACK)
    {
        MESHX_LOGD(MODULE_ID, "PB-ADV RX: TransAck txn=%u (pending=%u)", txn, s_pb_ctx.tx_pending_txn);
        if (txn == s_pb_ctx.tx_pending_txn)
        {
            s_pb_ctx.tx_acked = true;
        }
        return;
    }

    if (gpc == PB_ADV_GPC_TRANS_START && len >= 9U)
    {
        MESHX_LOGD(MODULE_ID, "PB-ADV RX: TransStart txn=%u seg_n=%u total_len=%u fcs=0x%02x",
                   txn, (data[5] >> 2) & 0x3FU,
                   (unsigned)(((uint16_t)data[6] << 8) | data[7]), data[8]);
        if (s_pb_ctx.rx_ready && txn == s_pb_ctx.rx_txn)
        {
            return;
        }
        s_pb_ctx.rx_txn = txn;
        s_pb_ctx.rx_seg_n = (data[5] >> 2) & 0x3FU;
        s_pb_ctx.rx_total_len = (uint16_t)(((uint16_t)data[6] << 8) | data[7]);
        s_pb_ctx.rx_fcs = data[8];
        s_pb_ctx.rx_seg_mask = 0x01U;
        s_pb_ctx.rx_ready = false;

        uint16_t chunk = (uint16_t)(len - 9U);
        if (s_pb_ctx.rx_total_len <= sizeof(s_pb_ctx.rx_pdu) && chunk <= s_pb_ctx.rx_total_len)
        {
            memcpy(s_pb_ctx.rx_pdu, &data[9], chunk);
            s_pb_ctx.rx_received_len = chunk;
            if (s_pb_ctx.rx_seg_n == 0)
            {
                if (pb_adv_fcs(s_pb_ctx.rx_pdu, s_pb_ctx.rx_total_len) == s_pb_ctx.rx_fcs)
                {
                    s_pb_ctx.rx_ready = true;
                    MESHX_LOGD(MODULE_ID, "PB-ADV RX: single-segment PDU ready type=0x%02x len=%u",
                               s_pb_ctx.rx_pdu[0], s_pb_ctx.rx_total_len);
                }
                else
                {
                    MESHX_LOGW(MODULE_ID, "PB-ADV: FCS mismatch on single-segment PDU");
                }
            }
        }
    }
    else if (gpc == PB_ADV_GPC_TRANS_CONT && len >= 7U)
    {
        if (txn != s_pb_ctx.rx_txn || s_pb_ctx.rx_ready)
        {
            return;
        }
        uint8_t seg_idx = (data[5] >> 2) & 0x3FU;
        if (seg_idx == 0 || seg_idx > s_pb_ctx.rx_seg_n || seg_idx >= 8U)
        {
            return;
        }
        uint16_t offset = (uint16_t)(20U + (uint16_t)(seg_idx - 1U) * 23U);
        uint16_t chunk = (uint16_t)(len - 6U);
        if (offset + chunk <= sizeof(s_pb_ctx.rx_pdu))
        {
            memcpy(&s_pb_ctx.rx_pdu[offset], &data[6], chunk);
            s_pb_ctx.rx_seg_mask |= (uint8_t)(1U << seg_idx);
            uint8_t expected_mask = (uint8_t)((1U << (s_pb_ctx.rx_seg_n + 1U)) - 1U);
            if ((s_pb_ctx.rx_seg_mask & expected_mask) == expected_mask)
            {
                if (pb_adv_fcs(s_pb_ctx.rx_pdu, s_pb_ctx.rx_total_len) == s_pb_ctx.rx_fcs)
                {
                    s_pb_ctx.rx_ready = true;
                }
                else
                {
                    MESHX_LOGW(MODULE_ID, "PB-ADV: FCS mismatch on multi-segment PDU");
                }
            }
        }
    }
}

/* Forward declaration for the raw PB-ADV transmit helper. */
static meshx_err_t pb_adv_send_raw(const uint8_t *pkt, uint16_t len);

/**
 * @brief Transmit a raw PB-ADV packet via the platform BLE advertising interface.
 *
 * @param[in] pkt  Raw PB-ADV packet bytes.
 * @param[in] len  Length of @p pkt in bytes.
 * @return None.
 */
static meshx_err_t pb_adv_send_raw(const uint8_t *pkt, uint16_t len)
{
    meshx_err_t err = meshx_plat_ble_adv_pb_adv(pkt, len);
    if (err != MESHX_SUCCESS)
    {
        MESHX_LOGE(MODULE_ID, "PB-ADV: adv TX failed len=%u err=%d", len, err);
    }
    return err;
}

/**
 * @brief Transmit a PB-ADV Transaction Acknowledgment for a received PDU.
 *
 * @param[in] txn  Transaction number being acknowledged.
 * @return None.
 */
static void pb_adv_send_ack(uint8_t txn)
{
    uint8_t pkt[6];
    pkt[0] = MESHX_BE_BYTE(s_pb_ctx.link_id, 24);
    pkt[1] = MESHX_BE_BYTE(s_pb_ctx.link_id, 16);
    pkt[2] = MESHX_BE_BYTE(s_pb_ctx.link_id, 8);
    pkt[3] = MESHX_BE_BYTE(s_pb_ctx.link_id, 0);
    pkt[4] = txn;
    pkt[5] = PB_ADV_GPC_TRANS_ACK;
    pb_adv_send_raw(pkt, sizeof(pkt));
}

/**
 * @brief Segment, transmit, and wait for acknowledgment of a Provisioning PDU over PB-ADV.
 *
 * @param[in] pdu         Provisioning PDU bytes.
 * @param[in] pdu_len     Length of @p pdu in bytes.
 * @param[in] timeout_ms  Maximum time in milliseconds to wait for Transaction Ack.
 * @return MESHX_SUCCESS on ack, or MESHX_TIMEOUT on timeout.
 */
static meshx_err_t pb_adv_send_pdu(const uint8_t *pdu, uint16_t pdu_len, uint32_t timeout_ms)
{
    uint8_t txn = s_pb_ctx.tx_txn++;
    s_pb_ctx.tx_pending_txn = txn;
    s_pb_ctx.tx_acked = false;

    MESHX_LOGD(MODULE_ID, "PB-ADV TX: pdu_type=0x%02x len=%u txn=%u timeout=%u ms",
               (pdu_len > 0U) ? pdu[0] : 0xFFU, pdu_len, txn, timeout_ms);

    uint8_t seg_n = 0;
    if (pdu_len > 20U)
    {
        seg_n = (uint8_t)((pdu_len - 20U + 22U) / 23U);
    }
    uint8_t fcs = pb_adv_fcs(pdu, pdu_len);

    uint32_t elapsed = 0;
    while (!s_pb_ctx.tx_acked && elapsed < timeout_ms)
    {
        /* Send Start segment */
        uint8_t pkt[29];
        pkt[0] = MESHX_BE_BYTE(s_pb_ctx.link_id, 24);
        pkt[1] = MESHX_BE_BYTE(s_pb_ctx.link_id, 16);
        pkt[2] = MESHX_BE_BYTE(s_pb_ctx.link_id, 8);
        pkt[3] = MESHX_BE_BYTE(s_pb_ctx.link_id, 0);
        pkt[4] = txn;
        pkt[5] = (uint8_t)((seg_n << 2) | PB_ADV_GPC_TRANS_START);
        pkt[6] = MESHX_BE_BYTE(pdu_len, 8);
        pkt[7] = MESHX_BE_BYTE(pdu_len, 0);
        pkt[8] = fcs;

        uint16_t first_chunk = (pdu_len > 20U) ? 20U : pdu_len;
        memcpy(&pkt[9], pdu, first_chunk);
        pb_adv_send_raw(pkt, (uint16_t)(9U + first_chunk));
        MESHX_LOGD(MODULE_ID, "PB-ADV TX seg: txn=%u seg=%u/%u len=%u off=0/%u",
                   txn, 0U, seg_n, (unsigned int)(9U + first_chunk), pdu_len);

        /* Send Continuation segments */
        uint16_t offset = first_chunk;
        for (uint8_t s = 1; s <= seg_n; s++)
        {
            pb_adv_sleep_ms(PB_ADV_SEG_CONT_GAP_MS);
            elapsed += PB_ADV_SEG_CONT_GAP_MS;
            uint16_t rem = (uint16_t)(pdu_len - offset);
            uint16_t chunk = (rem > 23U) ? 23U : rem;
            pkt[5] = (uint8_t)((s << 2) | PB_ADV_GPC_TRANS_CONT);
            memcpy(&pkt[6], &pdu[offset], chunk);
            pb_adv_send_raw(pkt, (uint16_t)(6U + chunk));
            MESHX_LOGD(MODULE_ID, "PB-ADV TX seg: txn=%u seg=%u/%u len=%u off=%u/%u",
                       txn, s, seg_n, (unsigned int)(6U + chunk), offset, pdu_len);
            offset = (uint16_t)(offset + chunk);
        }

        for (int w = 0; w < PB_ADV_TX_ACK_POLL_COUNT && !s_pb_ctx.tx_acked; w++)
        {
            pb_adv_sleep_ms(PB_ADV_TX_ACK_POLL_MS);
            elapsed += PB_ADV_TX_ACK_POLL_MS;
        }
    }

    if (!s_pb_ctx.tx_acked)
    {
        MESHX_LOGW(MODULE_ID, "PB-ADV: TX timeout pdu=0x%02x txn=%u",
                   (pdu_len > 0U) ? pdu[0] : PB_ADV_FCS_INIT, txn);
    }
    else
    {
        MESHX_LOGD(MODULE_ID, "PB-ADV TX: pdu_type=0x%02x txn=%u ACKed",
                   (pdu_len > 0U) ? pdu[0] : 0xFFU, txn);
    }
    return s_pb_ctx.tx_acked ? MESHX_SUCCESS : MESHX_TIMEOUT;
}

/**
 * @brief Wait for a specific Provisioning PDU type from the provisionee over PB-ADV.
 *
 * @param[in]  expected_type  Expected Provisioning PDU opcode.
 * @param[out] out_buf        Destination buffer for the received PDU.
 * @param[out] out_len        Length of the received PDU in bytes.
 * @param[in]  timeout_ms     Maximum time in milliseconds to wait.
 * @return MESHX_SUCCESS on receipt, MESHX_FAIL on PROV_PDU_FAILED, or MESHX_TIMEOUT.
 */
static meshx_err_t pb_adv_wait_pdu(uint8_t expected_type, uint8_t *out_buf,
                                   uint16_t *out_len, uint32_t timeout_ms)
{
    uint32_t elapsed = 0;
    while (elapsed < timeout_ms)
    {
        if (s_pb_ctx.rx_ready)
        {
            pb_adv_send_ack(s_pb_ctx.rx_txn);
            pb_adv_sleep_ms(PB_ADV_RX_ACK_GAP_MS);
            uint16_t len = s_pb_ctx.rx_total_len;
            uint8_t pdu_type = s_pb_ctx.rx_pdu[0];
            memcpy(out_buf, s_pb_ctx.rx_pdu, len);
            *out_len = len;
            s_pb_ctx.rx_ready = false;

            if (pdu_type == PROV_PDU_FAILED)
            {
                MESHX_LOGE(MODULE_ID, "PB-ADV Provisioning Failed err=0x%02x", out_buf[1]);
                return MESHX_FAIL;
            }
            if (pdu_type == expected_type)
            {
                MESHX_LOGD(MODULE_ID, "PB-ADV RX: got expected pdu_type=0x%02x len=%u",
                           pdu_type, len);
                return MESHX_SUCCESS;
            }
            MESHX_LOGD(MODULE_ID, "PB-ADV RX: unexpected pdu_type=0x%02x (expected=0x%02x), ignored",
                       pdu_type, expected_type);
        }
        pb_adv_sleep_ms(PB_ADV_RX_POLL_MS);
        elapsed += PB_ADV_RX_POLL_MS;
    }
    MESHX_LOGW(MODULE_ID, "PB-ADV: RX timeout expected=0x%02x", expected_type);
    return MESHX_TIMEOUT;
}

/* -------------------------------------------------------------------------- */
/* Public Provisioning Initiator                                              */
/* -------------------------------------------------------------------------- */

/**
 * @brief Provision an unprovisioned device over PB-ADV using No-OOB ECDH.
 *
 * @param[in]  target_uuid   16-byte UUID of the target unprovisioned device.
 * @param[in]  net_key       16-byte Network Key to provision.
 * @param[in]  net_idx       Network Key index.
 * @param[in]  iv_index      Current IV Index.
 * @param[in]  unicast_addr  Assigned primary unicast address for the target.
 * @param[out] out_dev_key   16-byte derived Device Key output buffer.
 * @return MESHX_SUCCESS on completion, MESHX_INVALID_ARG, MESHX_TIMEOUT, or MESHX_FAIL.
 */
meshx_err_t meshx_zgb_pb_adv_provision(const meshx_uuid_t target_uuid,
                                       const meshx_key_t net_key,
                                       uint16_t net_idx,
                                       uint32_t iv_index,
                                       uint16_t unicast_addr,
                                       meshx_key_t out_dev_key)
{
    if (!target_uuid || !net_key || !out_dev_key)
    {
        return MESHX_INVALID_ARG;
    }

    if (!s_cb_registered)
    {
        meshx_plat_ble_register_pb_adv_cb(pb_adv_rx_cb);
        s_cb_registered = true;
    }

    memset(&s_pb_ctx, 0, sizeof(s_pb_ctx));
    memcpy(&s_pb_ctx.target_uuid, target_uuid, sizeof(s_pb_ctx.target_uuid));
    uint8_t rand_id[4] = {0};
    meshx_crypto_random_fill(rand_id, sizeof(rand_id));
    s_pb_ctx.link_id = ((uint32_t)rand_id[0] << 24) | ((uint32_t)rand_id[1] << 16) |
                       ((uint32_t)rand_id[2] << 8) | (uint32_t)rand_id[3];
    if (s_pb_ctx.link_id == 0)
    {
        s_pb_ctx.link_id = PB_ADV_DEFAULT_LINK_ID;
    }
    s_pb_ctx.active = true;

    MESHX_LOGI(MODULE_ID, "PB-ADV: Opening link 0x%08lx to addr=0x%04x",
               (unsigned long)s_pb_ctx.link_id, unicast_addr);

    /* 1. Link Open */
    uint8_t open_pkt[PB_ADV_OPEN_PDU_SIZE];
    open_pkt[0] = MESHX_BE_BYTE(s_pb_ctx.link_id, 24);
    open_pkt[1] = MESHX_BE_BYTE(s_pb_ctx.link_id, 16);
    open_pkt[2] = MESHX_BE_BYTE(s_pb_ctx.link_id, 8);
    open_pkt[3] = MESHX_BE_BYTE(s_pb_ctx.link_id, 0);
    open_pkt[4] = 0x00U;
    open_pkt[5] = (uint8_t)((PB_ADV_BEARER_LINK_OPEN << 2) | PB_ADV_GPC_BEARER_CTL);
    memcpy(&open_pkt[6], target_uuid, 16);

    /* Retransmit Link Open until the target answers with Link Ack or the
     * overall timeout expires. Driven inline so the flow does not depend on
     * the OS timer / control-task path. */
    s_pb_ctx.link_open_elapsed = 0U;
    while (!s_pb_ctx.link_acked && s_pb_ctx.link_open_elapsed < PB_ADV_LINK_OPEN_TIMEOUT_MS)
    {
        MESHX_LOGI(MODULE_ID, "PB-ADV: Link Open TX #%u link=0x%08lx target=%02x%02x%02x%02x",
                   (unsigned)(s_pb_ctx.link_open_elapsed / PB_ADV_LINK_OPEN_INTERVAL_MS) + 1U,
                   (unsigned long)s_pb_ctx.link_id,
                   target_uuid[0], target_uuid[1], target_uuid[2], target_uuid[3]);
        (void)pb_adv_send_raw(open_pkt, sizeof(open_pkt));

        s_pb_ctx.link_open_elapsed += PB_ADV_LINK_OPEN_INTERVAL_MS;
        pb_adv_sleep_ms(PB_ADV_LINK_OPEN_INTERVAL_MS);
    }

    if (!s_pb_ctx.link_acked)
    {
        MESHX_LOGE(MODULE_ID, "PB-ADV: Link Open timeout after %u ms", s_pb_ctx.link_open_elapsed);
        s_pb_ctx.active = false;
        return MESHX_TIMEOUT;
    }
    MESHX_LOGI(MODULE_ID, "PB-ADV: Link Open succeeded after %u ms", s_pb_ctx.link_open_elapsed);

    MESHX_LOGI(MODULE_ID, "PB-ADV: Link established, starting provisioning sequence");

    /* 2. Provisioning Invite */
    uint8_t invite[2] = {PROV_PDU_INVITE, 0x00U};
    meshx_err_t err = pb_adv_send_pdu(invite, sizeof(invite), PB_ADV_INVITE_TIMEOUT_MS);
    if (err != MESHX_SUCCESS) goto fail;

    static uint8_t rx_buf[80];
    uint16_t rx_len = 0;
    err = pb_adv_wait_pdu(PROV_PDU_CAPABILITIES, rx_buf, &rx_len, PB_ADV_INVITE_TIMEOUT_MS);
    if (err != MESHX_SUCCESS || rx_len < 12U) goto fail;
    static uint8_t caps[11];
    memcpy(caps, &rx_buf[1], 11);
    MESHX_LOGI(MODULE_ID, "PB-ADV: Capabilities received (elements=%u, alg=0x%04x)",
               rx_buf[1], (unsigned)(((uint16_t)rx_buf[5] << 8) | rx_buf[6]));

    /* 3. Provisioning Start (P-256, No OOB Public Key, No OOB Auth) */
    uint8_t start[6] = {PROV_PDU_START, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U};
    err = pb_adv_send_pdu(start, sizeof(start), PB_ADV_START_TIMEOUT_MS);
    if (err != MESHX_SUCCESS) goto fail;

    /* 4. Provisioning Public Key (P-256 ECDH) */
    static meshx_p256_pubkey_t our_pub;
    static meshx_p256_privkey_t our_priv;
    memset(our_pub, 0, sizeof(our_pub));
    memset(our_priv, 0, sizeof(our_priv));
    err = meshx_crypto_p256_keypair_gen(our_pub, our_priv);
    if (err != MESHX_SUCCESS) goto fail;

    static uint8_t pub_pdu[65];
    pub_pdu[0] = PROV_PDU_PUB_KEY;
    memcpy(&pub_pdu[1], our_pub, 64);
    err = pb_adv_send_pdu(pub_pdu, sizeof(pub_pdu), PB_ADV_PUB_KEY_TX_TIMEOUT_MS);
    if (err != MESHX_SUCCESS) goto fail;

    err = pb_adv_wait_pdu(PROV_PDU_PUB_KEY, rx_buf, &rx_len, PB_ADV_PUB_KEY_RX_TIMEOUT_MS);
    if (err != MESHX_SUCCESS || rx_len < 65U) goto fail;
    static meshx_p256_pubkey_t dev_pub;
    memcpy(dev_pub, &rx_buf[1], 64);
    MESHX_LOGI(MODULE_ID, "PB-ADV: Device Public Key received, computing ECDH");

    static uint8_t ecdh_secret[32];
    memset(ecdh_secret, 0, sizeof(ecdh_secret));
    err = meshx_crypto_p256_ecdh_compute(dev_pub, our_priv, ecdh_secret);
    if (err != MESHX_SUCCESS) goto fail;

    /* 5. Confirmation */
    static uint8_t conf_inputs[145];
    conf_inputs[0] = invite[1];
    memcpy(&conf_inputs[1], caps, 11);
    memcpy(&conf_inputs[12], &start[1], 5);
    memcpy(&conf_inputs[17], our_pub, 64);
    memcpy(&conf_inputs[81], dev_pub, 64);

    meshx_key_t conf_salt = {0};
    mesh_s1(conf_inputs, sizeof(conf_inputs), conf_salt);

    meshx_key_t conf_key = {0};
    mesh_k1(ecdh_secret, 32, conf_salt, (const uint8_t *)"prck", 4, conf_key);

    meshx_key_t rand_prov = {0};
    meshx_crypto_random_fill(rand_prov, sizeof(rand_prov));

    uint8_t conf_msg[MESHX_KEY_LEN * 2] = {0};
    memcpy(conf_msg, rand_prov, sizeof(rand_prov));
    /* AuthValue = 16 zero bytes for No OOB */

    meshx_key_t conf_prov = {0};
    aes_cmac(conf_key, conf_msg, sizeof(conf_msg), conf_prov);

    uint8_t conf_pdu[17];
    conf_pdu[0] = PROV_PDU_CONFIRM;
    memcpy(&conf_pdu[1], conf_prov, sizeof(conf_prov));
    err = pb_adv_send_pdu(conf_pdu, sizeof(conf_pdu), PB_ADV_CONFIRM_TIMEOUT_MS);
    if (err != MESHX_SUCCESS) goto fail;

    err = pb_adv_wait_pdu(PROV_PDU_CONFIRM, rx_buf, &rx_len, PB_ADV_CONFIRM_TIMEOUT_MS);
    if (err != MESHX_SUCCESS || rx_len < 17U) goto fail;

    /* Save target's Confirmation; verify after we have target's Random */
    meshx_key_t conf_dev = {0};
    memcpy(conf_dev, &rx_buf[1], sizeof(conf_dev));
    MESHX_LOGI(MODULE_ID, "PB-ADV: Device Confirmation received, sending Random");

    /* 6. Random */
    uint8_t rand_pdu[17];
    rand_pdu[0] = PROV_PDU_RANDOM;
    memcpy(&rand_pdu[1], rand_prov, sizeof(rand_prov));
    err = pb_adv_send_pdu(rand_pdu, sizeof(rand_pdu), PB_ADV_RANDOM_TIMEOUT_MS);
    if (err != MESHX_SUCCESS) goto fail;

    err = pb_adv_wait_pdu(PROV_PDU_RANDOM, rx_buf, &rx_len, PB_ADV_RANDOM_TIMEOUT_MS);
    if (err != MESHX_SUCCESS || rx_len < 17U) goto fail;
    meshx_key_t rand_dev = {0};
    memcpy(rand_dev, &rx_buf[1], sizeof(rand_dev));

    /* Verify target's Confirmation = AES-CMAC(ConfKey, TargetRandom || AuthValue) */
    uint8_t conf_msg_dev[MESHX_KEY_LEN * 2] = {0};
    memcpy(conf_msg_dev, rand_dev, sizeof(rand_dev));
    /* AuthValue = 16 zero bytes for No OOB */
    meshx_key_t conf_dev_expected = {0};
    aes_cmac(conf_key, conf_msg_dev, sizeof(conf_msg_dev), conf_dev_expected);
    if (memcmp(conf_dev, conf_dev_expected, sizeof(conf_dev)) != 0)
    {
        MESHX_LOGE(MODULE_ID, "PB-ADV: Confirmation mismatch");
        err = MESHX_FAIL;
        goto fail;
    }
    MESHX_LOGI(MODULE_ID, "PB-ADV: Confirmation verified, sending Provisioning Data");

    /* 7. Provisioning Data */
    uint8_t salt_in[48];
    memcpy(&salt_in[0], conf_salt, 16);
    memcpy(&salt_in[16], rand_prov, 16);
    memcpy(&salt_in[32], rand_dev, 16);

    meshx_key_t prov_salt = {0};
    mesh_s1(salt_in, sizeof(salt_in), prov_salt);

    meshx_key_t session_key = {0};
    meshx_key_t session_nonce_full = {0};
    mesh_k1(ecdh_secret, 32, prov_salt, (const uint8_t *)"prsk", 4, session_key);
    mesh_k1(ecdh_secret, 32, prov_salt, (const uint8_t *)"prsn", 4, session_nonce_full);
    mesh_k1(ecdh_secret, 32, prov_salt, (const uint8_t *)"prdk", 4, out_dev_key);

    uint8_t plain_data[25];
    memcpy(&plain_data[0], net_key, 16);
    plain_data[16] = MESHX_BE_BYTE(net_idx, 8);
    plain_data[17] = MESHX_BE_BYTE(net_idx, 0);
    plain_data[18] = 0x00U; /* Flags */
    plain_data[19] = MESHX_BE_BYTE(iv_index, 24);
    plain_data[20] = MESHX_BE_BYTE(iv_index, 16);
    plain_data[21] = MESHX_BE_BYTE(iv_index, 8);
    plain_data[22] = MESHX_BE_BYTE(iv_index, 0);
    plain_data[23] = MESHX_BE_BYTE(unicast_addr, 8);
    plain_data[24] = MESHX_BE_BYTE(unicast_addr, 0);

    uint8_t data_pdu[34];
    data_pdu[0] = PROV_PDU_DATA;

    /* BLE Mesh Provisioning Data nonce = 13 bytes taken from the session nonce
     * (k1(ECDH, salt, "prsn")[3..15]). No PDU-type prefix is added. */
    uint8_t ccm_nonce[13];
    memcpy(ccm_nonce, &session_nonce_full[3], sizeof(ccm_nonce));

    err = meshx_crypto_aes_ccm_encrypt(session_key, ccm_nonce, 13U,
                                       plain_data, sizeof(plain_data),
                                       &data_pdu[1], &data_pdu[26], 8U);
    if (err != MESHX_SUCCESS) goto fail;

    err = pb_adv_send_pdu(data_pdu, sizeof(data_pdu), PB_ADV_DATA_TIMEOUT_MS);
    if (err != MESHX_SUCCESS) goto fail;

    err = pb_adv_wait_pdu(PROV_PDU_COMPLETE, rx_buf, &rx_len, PB_ADV_COMPLETE_TIMEOUT_MS);
    if (err != MESHX_SUCCESS) goto fail;

    MESHX_LOGI(MODULE_ID, "PB-ADV: Provisioning Complete for addr=0x%04x!", unicast_addr);

    /* 8. Link Close (Success = 0x00) */
    uint8_t close_pkt[7];
    close_pkt[0] = MESHX_BE_BYTE(s_pb_ctx.link_id, 24);
    close_pkt[1] = MESHX_BE_BYTE(s_pb_ctx.link_id, 16);
    close_pkt[2] = MESHX_BE_BYTE(s_pb_ctx.link_id, 8);
    close_pkt[3] = MESHX_BE_BYTE(s_pb_ctx.link_id, 0);
    close_pkt[4] = 0x00U;
    close_pkt[5] = (uint8_t)((PB_ADV_BEARER_LINK_CLOSE << 2) | PB_ADV_GPC_BEARER_CTL);
    close_pkt[6] = 0x00U;
    pb_adv_send_raw(close_pkt, sizeof(close_pkt));

    s_pb_ctx.active = false;
    return MESHX_SUCCESS;

fail:
    MESHX_LOGE(MODULE_ID, "PB-ADV: Provisioning failed err=%d", err);
    s_pb_ctx.active = false;
    return (err != MESHX_SUCCESS) ? err : MESHX_FAIL;
}
