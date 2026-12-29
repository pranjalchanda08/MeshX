/**
 * Copyright © 2024 - 2025 MeshX
 *
 * @file meshx_compat_matrix.c
 * @brief Semantic Compatibility Engine Implementation using element-layer LUTs (1:1 mapping).
 *
 * @author Pranjal Chanda
 * @date 2024-2025
 */

#include "meshx_compat_matrix.h"
#include "meshx_element_lut.h"
#include "meshx_common.h"
#include "unit_test.h"

#if CONFIG_ENABLE_UNIT_TEST
static meshx_err_t meshx_compat_matrix_unit_test_cb_handler(int cmd_id, int argc, char **argv);

/**
 * @brief Initialize the Compat Matrix module and register its unit test callback.
 *
 * @return MESHX_SUCCESS on success.
 */
meshx_err_t meshx_compat_matrix_init(void)
{
#if CONFIG_ENABLE_UNIT_TEST
    meshx_err_t err = register_unit_test(MODULE_ID_COMPAT_MATRIX, &meshx_compat_matrix_unit_test_cb_handler);
    if (err)
    {
        MESHX_LOGE(MODULE_ID_COMMON, "Compat Matrix unit_test reg failed: (%d)", err);
        return err;
    }
#endif /* CONFIG_ENABLE_UNIT_TEST */
    return MESHX_SUCCESS;
}
#endif /* CONFIG_ENABLE_UNIT_TEST */

/*
 * @brief Validate semantic compatibility between source and destination element descriptors.
 *
 * @param[in] src_desc Pointer to source element descriptor.
 * @param[in] dst_desc Pointer to destination element descriptor.
 * @param[in] func_id  Requested function ID to link.
 * @return MESHX_SUCCESS on compatibility, or error code.
 */
meshx_err_t meshx_compat_validate(const meshx_element_descriptor_t *src_desc,
                                  const meshx_element_descriptor_t *dst_desc,
                                  uint16_t func_id)
{
    if (!src_desc || !dst_desc) {
        return MESHX_INVALID_ARG;
    }

    /* 1. Check Roles: Must have a producer and a consumer */
    bool src_can_produce = (src_desc->role == MESHX_ROLE_PRODUCER ||
                            src_desc->role == MESHX_ROLE_BIDIRECTIONAL);
    bool dst_can_consume = (dst_desc->role == MESHX_ROLE_CONSUMER ||
                            dst_desc->role == MESHX_ROLE_BIDIRECTIONAL);

    if (!src_can_produce || !dst_can_consume) {
        MESHX_LOGE(MODULE_ID_COMMON, "Role collision: src_role=%u, dst_role=%u",
                   (unsigned int)src_desc->role, (unsigned int)dst_desc->role);
        return MESHX_ERR_ROLE_COLLISION;
    }

    /* 2. Check func_id availability on both endpoints */
    bool src_has_func = false;
    for (uint8_t i = 0; i < src_desc->func_count; ++i) {
        if (src_desc->func_ids[i] == func_id) {
            src_has_func = true;
            break;
        }
    }
    bool dst_has_func = false;
    for (uint8_t i = 0; i < dst_desc->func_count; ++i) {
        if (dst_desc->func_ids[i] == func_id) {
            dst_has_func = true;
            break;
        }
    }

    if (!src_has_func || !dst_has_func) {
        MESHX_LOGE(MODULE_ID_COMMON, "func_id 0x%04X not mutually supported (src:%d, dst:%d)",
                   func_id, (int)src_has_func, (int)dst_has_func);
        return MESHX_ERR_UNSUPPORTED_FUNC_ID;
    }

    /* 3. Check Variant Compatibility LUT (1:1 strict mapping queried from element layer) */
    size_t var_count = 0;
    const meshx_variant_compat_entry_t *var_lut = meshx_element_get_variant_compat_lut(&var_count);
    if (var_lut) {
        for (size_t i = 0; i < var_count; ++i) {
            if (var_lut[i].src_variant == src_desc->variant &&
                var_lut[i].dst_variant == dst_desc->variant) {
                return MESHX_SUCCESS;
            }
        }
    }

    MESHX_LOGE(MODULE_ID_COMMON, "Variant mismatch: src_variant=0x%04X, dst_variant=0x%04X",
               src_desc->variant, dst_desc->variant);
    return MESHX_ERR_INCOMPATIBLE_TRAIT;
}

/*
 * @brief High-level trait compatibility verification against element layer LUT.
 *
 * @param[in] source_trait Semantic trait of source element.
 * @param[in] sink_trait   Semantic trait of destination element.
 * @param[in] func_id      Requested function ID.
 * @return MESHX_SUCCESS if compatible, or MESHX_ERR_INCOMPATIBLE_TRAIT.
 */
meshx_err_t meshx_verify_trait_compatibility(meshx_trait_type_t source_trait,
                                             meshx_trait_type_t sink_trait,
                                             uint16_t func_id)
{
    /* Check Trait Compatibility LUT (1:1 strict mapping queried from element layer) */
    size_t trait_count = 0;
    const meshx_trait_compat_entry_t *trait_lut = meshx_element_get_trait_compat_lut(&trait_count);
    if (trait_lut)
    {
        for (size_t i = 0; i < trait_count; ++i)
        {
            if (trait_lut[i].source_trait == source_trait &&
                trait_lut[i].sink_trait == sink_trait)
            {
                if (func_id >= trait_lut[i].min_func_id &&
                    func_id <= trait_lut[i].max_func_id)
                {
                    return MESHX_SUCCESS;
                }
            }
        }
    }

    return MESHX_ERR_INCOMPATIBLE_TRAIT;
}

#if CONFIG_ENABLE_UNIT_TEST
/**
 * @brief Unit test callback for the Compat Matrix module.
 *
 * cmd_id 1: meshx_compat_validate role collision (producer->producer should fail)
 * cmd_id 2: meshx_compat_validate valid pair (producer->consumer with matching func_id)
 * cmd_id 3: meshx_compat_validate missing func_id (should fail)
 */
static meshx_err_t meshx_compat_matrix_unit_test_cb_handler(int cmd_id, int argc, char **argv)
{
    meshx_err_t err;
    (void)argc;
    (void)argv;

    /* Build minimal element descriptors for testing */
    meshx_element_descriptor_t src_desc = {0};
    meshx_element_descriptor_t dst_desc = {0};
    uint16_t test_func_id = COMPAT_UT_FUNC_ID_PRIMARY;

    switch (cmd_id)
    {
        case COMPAT_UT_CMD_ROLE_COLLISION:
        {
            /* Producer -> Producer: role collision, expect MESHX_ERR_ROLE_COLLISION */
            src_desc.role = MESHX_ROLE_PRODUCER;
            dst_desc.role = MESHX_ROLE_PRODUCER;
            src_desc.func_count = 1;
            src_desc.func_ids[0] = test_func_id;
            dst_desc.func_count = 1;
            dst_desc.func_ids[0] = test_func_id;
            err = meshx_compat_validate(&src_desc, &dst_desc, test_func_id);
            if (err != MESHX_ERR_ROLE_COLLISION)
            {
                MESHX_LOGE(MODULE_ID_COMMON, "Compat UT1 FAIL: expected ROLE_COLLISION, got %d", err);
                return MESHX_FAIL;
            }
            MESHX_LOGI(MODULE_ID_COMMON, "Compat UT1 PASS: role collision rejected");
            break;
        }
        case COMPAT_UT_CMD_VALID_PAIR:
        {
            /* Producer -> Consumer with matching func_id across every entry in variant compat LUT */
            size_t var_count = 0;
            const meshx_variant_compat_entry_t *var_lut = meshx_element_get_variant_compat_lut(&var_count);
            if (!var_lut || var_count == 0)
            {
                MESHX_LOGE(MODULE_ID_COMMON, "Compat UT2 FAIL: variant compat LUT unavailable");
                return MESHX_FAIL;
            }
            src_desc.role = MESHX_ROLE_PRODUCER;
            dst_desc.role = MESHX_ROLE_CONSUMER;
            src_desc.func_count = 1;
            src_desc.func_ids[0] = test_func_id;
            dst_desc.func_count = 1;
            dst_desc.func_ids[0] = test_func_id;
            for (size_t i = 0; i < var_count; ++i)
            {
                src_desc.variant = var_lut[i].src_variant;
                dst_desc.variant = var_lut[i].dst_variant;
                err = meshx_compat_validate(&src_desc, &dst_desc, test_func_id);
                if (err != MESHX_SUCCESS)
                {
                    MESHX_LOGE(MODULE_ID_COMMON,
                               "Compat UT2 FAIL: pair src=0x%04X dst=0x%04X expected SUCCESS, got %d",
                               var_lut[i].src_variant, var_lut[i].dst_variant, err);
                    return MESHX_FAIL;
                }
            }
            MESHX_LOGI(MODULE_ID_COMMON, "Compat UT2 PASS: all %u valid producer->consumer pairs accepted",
                       (unsigned int)var_count);
            break;
        }
        case COMPAT_UT_CMD_MISSING_FUNC_ID:
        {
            /* Producer -> Consumer but func_id missing on dst, expect MESHX_ERR_UNSUPPORTED_FUNC_ID */
            src_desc.role = MESHX_ROLE_PRODUCER;
            dst_desc.role = MESHX_ROLE_CONSUMER;
            src_desc.func_count = 1;
            src_desc.func_ids[0] = test_func_id;
            dst_desc.func_count = 1;
            dst_desc.func_ids[0] = COMPAT_UT_FUNC_ID_SECONDARY; /* different func_id */
            err = meshx_compat_validate(&src_desc, &dst_desc, test_func_id);
            if (err != MESHX_ERR_UNSUPPORTED_FUNC_ID)
            {
                MESHX_LOGE(MODULE_ID_COMMON, "Compat UT3 FAIL: expected UNSUPPORTED_FUNC_ID, got %d", err);
                return MESHX_FAIL;
            }
            MESHX_LOGI(MODULE_ID_COMMON, "Compat UT3 PASS: missing func_id rejected");
            break;
        }
        default:
            MESHX_LOGE(MODULE_ID_COMMON, "Compat UT: Unknown cmd_id %d", cmd_id);
            return MESHX_NOT_FOUND;
    }
    return MESHX_SUCCESS;
}
#endif /* CONFIG_ENABLE_UNIT_TEST */
