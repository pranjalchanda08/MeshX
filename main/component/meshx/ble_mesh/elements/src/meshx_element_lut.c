/**
 * Copyright © 2024 - 2025 MeshX
 *
 * @file meshx_element_lut.c
 * @brief Authoritative Look-Up Tables for Element capabilities and compatibility.
 *
 * @author Pranjal Chanda
 * @date 2024-2025
 */

#include "meshx_element_lut.h"
#include "unit_test.h"

#if CONFIG_ENABLE_UNIT_TEST
#define ELEMENT_LUT_UT_CMD_VARIANT_LUT     1
#define ELEMENT_LUT_UT_CMD_VARIANT_COMPAT  2
#define ELEMENT_LUT_UT_CMD_TRAIT_COMPAT    3
#endif /* CONFIG_ENABLE_UNIT_TEST */

static const meshx_variant_lut_entry_t s_variant_lut[] = {
    { MESHX_ELEMENT_TYPE_RELAY_SERVER,      MESHX_ROLE_CONSUMER, MESHX_TRAIT_RELAY_POWER },
    { MESHX_ELEMENT_TYPE_RELAY_CLIENT,      MESHX_ROLE_PRODUCER, MESHX_TRAIT_RELAY_POWER },
    { MESHX_ELEMENT_TYPE_LIGHT_CWWW_SERVER, MESHX_ROLE_CONSUMER, MESHX_TRAIT_LIGHT_CWWW  },
    { MESHX_ELEMENT_TYPE_LIGHT_CWWW_CLIENT, MESHX_ROLE_PRODUCER, MESHX_TRAIT_LIGHT_CWWW  },
    { MESHX_ELEMENT_TYPE_LIGHT_HSL_SERVER,  MESHX_ROLE_CONSUMER, MESHX_TRAIT_LIGHT_HSL   },
    { MESHX_ELEMENT_TYPE_LIGHT_HSL_CLIENT,  MESHX_ROLE_PRODUCER, MESHX_TRAIT_LIGHT_HSL   },
    { MESHX_ELEMENT_TYPE_SENSOR_SERVER,     MESHX_ROLE_CONSUMER, MESHX_TRAIT_SENSOR_DATA },
    { MESHX_ELEMENT_TYPE_SENSOR_CLIENT,     MESHX_ROLE_PRODUCER, MESHX_TRAIT_SENSOR_DATA },
};

static const meshx_variant_compat_entry_t s_variant_compat_lut[] = {
    { MESHX_ELEMENT_TYPE_RELAY_CLIENT,      MESHX_ELEMENT_TYPE_RELAY_SERVER },
    { MESHX_ELEMENT_TYPE_LIGHT_CWWW_CLIENT, MESHX_ELEMENT_TYPE_LIGHT_CWWW_SERVER },
    { MESHX_ELEMENT_TYPE_LIGHT_HSL_CLIENT,  MESHX_ELEMENT_TYPE_LIGHT_HSL_SERVER },
    { MESHX_ELEMENT_TYPE_SENSOR_CLIENT,     MESHX_ELEMENT_TYPE_SENSOR_SERVER },
};

static const meshx_trait_compat_entry_t s_trait_compat_lut[] = {
    { MESHX_TRAIT_RELAY_POWER, MESHX_TRAIT_RELAY_POWER, 0x0000, 0x0000 },
    { MESHX_TRAIT_LIGHT_CWWW,  MESHX_TRAIT_LIGHT_CWWW,  0x0000, 0x0001 },
    { MESHX_TRAIT_LIGHT_HSL,   MESHX_TRAIT_LIGHT_HSL,   0x0000, 0x0001 },
    { MESHX_TRAIT_SENSOR_DATA, MESHX_TRAIT_SENSOR_DATA, 0x0000, 0x0000 },
};

/**
 * @brief Get the address of the variant-to-role/trait Look-Up Table.
 *
 * @param[out] out_count Pointer to receive the number of entries in the table.
 * @return Const pointer to the static LUT array.
 */
const meshx_variant_lut_entry_t* meshx_element_get_variant_lut(size_t *out_count)
{
    if (out_count) {
        *out_count = sizeof(s_variant_lut) / sizeof(s_variant_lut[0]);
    }
    return s_variant_lut;
}

/**
 * @brief Get the address of the 1:1 variant compatibility Look-Up Table.
 *
 * @param[out] out_count Pointer to receive the number of entries in the table.
 * @return Const pointer to the static LUT array.
 */
const meshx_variant_compat_entry_t* meshx_element_get_variant_compat_lut(size_t *out_count)
{
    if (out_count) {
        *out_count = sizeof(s_variant_compat_lut) / sizeof(s_variant_compat_lut[0]);
    }
    return s_variant_compat_lut;
}

/**
 * @brief Get the address of the 1:1 trait compatibility Look-Up Table.
 *
 * @param[out] out_count Pointer to receive the number of entries in the table.
 * @return Const pointer to the static LUT array.
 */
const meshx_trait_compat_entry_t* meshx_element_get_trait_compat_lut(size_t *out_count)
{
    if (out_count) {
        *out_count = sizeof(s_trait_compat_lut) / sizeof(s_trait_compat_lut[0]);
    }
    return s_trait_compat_lut;
}

#if CONFIG_ENABLE_UNIT_TEST
/**
 * @brief Unit test callback for the Element LUT module (MODULE_ID_ELEMENT_ROOT).
 *
 * Verifies variant-to-role/trait mappings, 1:1 variant compatibility entries,
 * and trait compatibility function ID bounds.
 *
 * @param[in] cmd_id Unit test command ID (ELEMENT_LUT_UT_CMD_*).
 * @param[in] argc   Argument count (unused).
 * @param[in] argv   Argument vector (unused).
 *
 * @return MESHX_SUCCESS if the check passes, MESHX_FAIL on assertion failure,
 *         or MESHX_NOT_FOUND for an unknown command ID.
 */
static meshx_err_t meshx_element_lut_unit_test_cb_handler(int cmd_id, int argc, char **argv)
{
    MESHX_UNUSED(argc);
    MESHX_UNUSED(argv);

    switch (cmd_id)
    {
        case ELEMENT_LUT_UT_CMD_VARIANT_LUT:
        {
            size_t count = 0;
            const meshx_variant_lut_entry_t *lut = meshx_element_get_variant_lut(&count);
            if (!lut || count == 0)
            {
                return MESHX_FAIL;
            }
            for (size_t i = 0; i < count; ++i)
            {
                if (lut[i].variant == MESHX_ELEMENT_TYPE_RELAY_CLIENT &&
                    lut[i].role == MESHX_ROLE_PRODUCER &&
                    lut[i].trait == MESHX_TRAIT_RELAY_POWER)
                {
                    return MESHX_SUCCESS;
                }
            }
            return MESHX_FAIL;
        }
        case ELEMENT_LUT_UT_CMD_VARIANT_COMPAT:
        {
            size_t count = 0;
            const meshx_variant_compat_entry_t *lut = meshx_element_get_variant_compat_lut(&count);
            if (!lut || count == 0)
            {
                return MESHX_FAIL;
            }
            for (size_t i = 0; i < count; ++i)
            {
                if (lut[i].src_variant == MESHX_ELEMENT_TYPE_RELAY_CLIENT &&
                    lut[i].dst_variant == MESHX_ELEMENT_TYPE_RELAY_SERVER)
                {
                    return MESHX_SUCCESS;
                }
            }
            return MESHX_FAIL;
        }
        case ELEMENT_LUT_UT_CMD_TRAIT_COMPAT:
        {
            size_t count = 0;
            const meshx_trait_compat_entry_t *lut = meshx_element_get_trait_compat_lut(&count);
            if (!lut || count == 0)
            {
                return MESHX_FAIL;
            }
            for (size_t i = 0; i < count; ++i)
            {
                if (lut[i].min_func_id > lut[i].max_func_id)
                {
                    return MESHX_FAIL;
                }
            }
            return MESHX_SUCCESS;
        }
        default:
            return MESHX_NOT_FOUND;
    }
}

/**
 * @brief Register the Element LUT unit test callback with MODULE_ID_ELEMENT_ROOT.
 *
 * @return MESHX_SUCCESS on success, or an error code from register_unit_test().
 */
meshx_err_t meshx_element_lut_unit_test_init(void)
{
    return register_unit_test(MODULE_ID_ELEMENT_ROOT, &meshx_element_lut_unit_test_cb_handler);
}
#endif /* CONFIG_ENABLE_UNIT_TEST */
