/**
 * @copyright Copyright (c) 2024 - 2026 MeshX
 *
 * @file meshx_subnet_crc.c
 * @brief CRC-16-CCITT and IEEE 802.3 CRC-32 utilities for Island Subnet Coexistence.
 */

#include "island/meshx_subnet_types.h"
#include <stdint.h>

#if CONFIG_ENABLE_UNIT_TEST
#include "unit_test.h"

#define SUBNET_CRC_UT_CMD_CRC16_VEC  1
#define SUBNET_CRC_UT_CMD_CRC32_VEC  2
#define SUBNET_CRC_UT_CMD_NULL_ARGS  3

#define SUBNET_CRC_UT_VEC_BYTES      "123456789"
#define SUBNET_CRC_UT_VEC_LEN        9U
#define SUBNET_CRC16_EXPECTED_CCITT  0x29B1U
#define SUBNET_CRC32_EXPECTED_IEEE   0xCBF43926U
#endif /* CONFIG_ENABLE_UNIT_TEST */

/**
 * @brief Calculate CRC-16-CCITT (poly 0x1021, init 0xFFFF) over a byte buffer.
 *
 * @param[in]  data    Pointer to input data buffer.
 * @param[in]  len     Number of bytes to process.
 * @param[out] out_crc Destination for computed 16-bit CRC value.
 * @return MESHX_SUCCESS on success, or MESHX_INVALID_ARG if @p data or @p out_crc is NULL.
 */
meshx_err_t meshx_subnet_crc16(const uint8_t *data, size_t len, uint16_t *out_crc)
{
    if (!data || !out_crc)
    {
        return MESHX_INVALID_ARG;
    }
    uint16_t crc = MESHX_CRC16_INIT;
    for (size_t i = 0; i < len; i++)
    {
        crc ^= (uint16_t)data[i] << MESHX_BITS_PER_BYTE;
        for (int b = 0; b < (int)MESHX_BITS_PER_BYTE; b++)
        {
            crc = (crc & MESHX_CRC16_HIGH_BIT) ? (uint16_t)((crc << 1) ^ MESHX_CRC16_POLY_CCITT) : (uint16_t)(crc << 1);
        }
    }
    *out_crc = crc;
    return MESHX_SUCCESS;
}

/**
 * @brief Calculate IEEE 802.3 CRC-32 (poly 0xEDB88320, init 0xFFFFFFFF) over a byte buffer.
 *
 * @param[in]  data    Pointer to input data buffer.
 * @param[in]  len     Number of bytes to process.
 * @param[out] out_crc Destination for computed 32-bit CRC value.
 * @return MESHX_SUCCESS on success, or MESHX_INVALID_ARG if @p data or @p out_crc is NULL.
 */
meshx_err_t meshx_subnet_crc32(const uint8_t *data, size_t len, uint32_t *out_crc)
{
    if (!data || !out_crc)
    {
        return MESHX_INVALID_ARG;
    }
    uint32_t crc = MESHX_CRC32_INIT;
    for (size_t i = 0; i < len; i++)
    {
        crc ^= (uint32_t)data[i];
        for (int b = 0; b < (int)MESHX_BITS_PER_BYTE; b++)
        {
            uint32_t mask = (crc & MESHX_CRC32_LSB_MASK) ? UINT32_MAX : 0UL;
            crc = (crc >> 1) ^ (MESHX_CRC32_POLY_IEEE8023 & mask);
        }
    }
    *out_crc = ~crc;
    return MESHX_SUCCESS;
}

#if CONFIG_ENABLE_UNIT_TEST
/**
 * @brief Unit test callback for the Subnet CRC module (MODULE_ID_SUBNET_CRC).
 *
 * Validates CRC-16-CCITT and IEEE 802.3 CRC-32 against standard test vectors
 * as well as NULL-pointer argument checks.
 *
 * @param[in] cmd_id Unit test command ID (SUBNET_CRC_UT_CMD_*).
 * @param[in] argc   Argument count (unused).
 * @param[in] argv   Argument vector (unused).
 *
 * @return MESHX_SUCCESS if the check passes, MESHX_FAIL on assertion failure,
 *         or MESHX_NOT_FOUND for an unknown command ID.
 */
static meshx_err_t meshx_subnet_crc_unit_test_cb_handler(int cmd_id, int argc, char **argv)
{
    static const uint8_t test_vec[] = SUBNET_CRC_UT_VEC_BYTES;
    (void)argc;
    (void)argv;

    switch (cmd_id)
    {
        case SUBNET_CRC_UT_CMD_CRC16_VEC:
        {
            uint16_t crc16 = 0U;
            meshx_err_t err = meshx_subnet_crc16(test_vec, SUBNET_CRC_UT_VEC_LEN, &crc16);
            if (err != MESHX_SUCCESS || crc16 != SUBNET_CRC16_EXPECTED_CCITT)
            {
                return MESHX_FAIL;
            }
            return MESHX_SUCCESS;
        }
        case SUBNET_CRC_UT_CMD_CRC32_VEC:
        {
            uint32_t crc32 = 0U;
            meshx_err_t err = meshx_subnet_crc32(test_vec, SUBNET_CRC_UT_VEC_LEN, &crc32);
            if (err != MESHX_SUCCESS || crc32 != SUBNET_CRC32_EXPECTED_IEEE)
            {
                return MESHX_FAIL;
            }
            return MESHX_SUCCESS;
        }
        case SUBNET_CRC_UT_CMD_NULL_ARGS:
        {
            uint16_t crc16 = 0U;
            uint32_t crc32 = 0U;
            if (meshx_subnet_crc16(NULL, SUBNET_CRC_UT_VEC_LEN, &crc16) != MESHX_INVALID_ARG)
            {
                return MESHX_FAIL;
            }
            if (meshx_subnet_crc16(test_vec, SUBNET_CRC_UT_VEC_LEN, NULL) != MESHX_INVALID_ARG)
            {
                return MESHX_FAIL;
            }
            if (meshx_subnet_crc32(NULL, SUBNET_CRC_UT_VEC_LEN, &crc32) != MESHX_INVALID_ARG)
            {
                return MESHX_FAIL;
            }
            if (meshx_subnet_crc32(test_vec, SUBNET_CRC_UT_VEC_LEN, NULL) != MESHX_INVALID_ARG)
            {
                return MESHX_FAIL;
            }
            return MESHX_SUCCESS;
        }
        default:
            return MESHX_NOT_FOUND;
    }
}

/**
 * @brief Register the Subnet CRC unit test callback with MODULE_ID_SUBNET_CRC.
 *
 * @return MESHX_SUCCESS on success, or an error code from register_unit_test().
 */
meshx_err_t meshx_subnet_crc_unit_test_init(void)
{
    return register_unit_test(MODULE_ID_SUBNET_CRC, &meshx_subnet_crc_unit_test_cb_handler);
}
#endif /* CONFIG_ENABLE_UNIT_TEST */
