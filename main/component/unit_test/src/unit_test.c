/**
 * Copyright © 2024 - 2025 MeshX
 *
 * @file unit_test.c
 * @brief Unit test module for the production console.
 *
 * This file contains the implementation of the unit test module for the production console.
 * It provides functions to register unit test commands and initialize the console for
 * production use.
 */

#include <stdlib.h>

#include "unit_test.h"
#include "interface/logging/meshx_log.h"
#include "interface/utils/meshx_shell.h"
#include "interface/meshx_platform.h"

extern void meshx_serial_set_hosted_mode(bool enabled);

#if CONFIG_ENABLE_UNIT_TEST

#define UT_CMD_MIN_ARGS       4
#define UT_MODULE_ID_UNKNOWN  0xFFU
#define UT_CMD_ID_UNKNOWN     (-1)

static unit_test_callback_t callback_list[MODULE_ID_MAX];

/**
 * @brief Emits a structured plaintext unit test verdict over the shell console.
 *
 * Writes a single `UT_RESULT:` line via meshx_shell_printf() so host runners
 * can parse pass/fail status even when binary logging is enabled.
 *
 * @param[in] module_id Target module ID (or UT_MODULE_ID_UNKNOWN when unparsed).
 * @param[in] cmd_id    Unit test command ID (or UT_CMD_ID_UNKNOWN when unparsed).
 * @param[in] err       Result code to report and forward to the caller.
 *
 * @return The same @p err code passed in.
 */
static meshx_err_t ut_emit_result(unsigned int module_id, int cmd_id, meshx_err_t err)
{
    meshx_shell_printf("UT_RESULT: module=0x%02X cmd=%d status=%s code=%d\r\n",
                       module_id,
                       cmd_id,
                       (err == MESHX_SUCCESS) ? "PASS" : "FAIL",
                       (int)err);
    return err;
}

/**
 * @brief Handles unit test commands by invoking the appropriate callback based on the module ID.
 *
 * This function processes unit test commands by parsing the provided arguments and invoking
 * the corresponding callback function registered for the specified module ID.
 *
 * @param argc The number of arguments passed to the command.
 * @param argv An array of strings representing the arguments.
 *
 * @return
 *      - MESHX_SUCCESS: If the unit test callback was successfully invoked.
 *      - MESHX_INVALID_ARG: If the number of arguments is insufficient.
 *      - MESHX_NOT_FOUND: If no unit test is registered for the specified module ID.
 */
static int ut_command_handler(int argc, char **argv)
{
    for (int i = 0; i < argc; i++)
    {
        MESHX_LOGD(MODULE_ID_COMMON, "Raw argv[%d]: %s", i, argv[i]);
    }

    if (argc < UT_CMD_MIN_ARGS)
    {
        MESHX_LOGE(MODULE_ID_COMMON, "Insufficient arguments");
        return ut_emit_result(UT_MODULE_ID_UNKNOWN, UT_CMD_ID_UNKNOWN, MESHX_INVALID_ARG);
    }

    int cmd_id = UT_GET_ARG(2, uint16_t, argv);
    int parsed_argc = UT_GET_ARG(3, uint16_t, argv);
    module_id_t module_id = UT_GET_ARG(1, uint16_t, argv);
    MESHX_LOGD(MODULE_ID_COMMON, "Unit Test: Params -> argc: %d, Module: %d, cmd_id: %d", parsed_argc, module_id, cmd_id);
    if (parsed_argc > (argc - UT_CMD_MIN_ARGS))
    {
        MESHX_LOGE(MODULE_ID_COMMON, "Insufficient module arguments");
        return ut_emit_result((unsigned int)module_id, cmd_id, MESHX_INVALID_ARG);
    }

    for (size_t i = 0; i < parsed_argc; i++)
    {
        MESHX_LOGD(MODULE_ID_COMMON, "argv[%d]: %s", i, argv[i + UT_CMD_MIN_ARGS]);
    }

    if (module_id >= MODULE_ID_MAX)
    {
        MESHX_LOGE(MODULE_ID_COMMON, "Module ID %d unknown", module_id);
        return ut_emit_result((unsigned int)module_id, cmd_id, MESHX_INVALID_ARG);
    }

    if (NULL != callback_list[module_id].callback)
    {
        meshx_err_t err = callback_list[module_id].callback(cmd_id, parsed_argc, (argv + UT_CMD_MIN_ARGS));
        return ut_emit_result((unsigned int)module_id, cmd_id, err);
    }

    MESHX_LOGE(MODULE_ID_COMMON, "No unit test registered for module ID %d", module_id);
    return ut_emit_result((unsigned int)module_id, cmd_id, MESHX_NOT_FOUND);
}

/**
 * @brief Registers the unit test (ut) command with the MeshX shell.
 *
 * This function creates a new console command "ut" which is used for running unit tests.
 *
 * @return
 *     - MESHX_SUCCESS: Success
 *     - Other error codes: Failure
 */
static meshx_err_t common_unit_test_cb_handler(int cmd_id, int argc, char **argv)
{
    if (cmd_id == UT_CMD_ID_SERIAL_ROUTING)
    { // Serial multiplex routing control
        if (argc < 1)
        {
            MESHX_LOGE(MODULE_ID_COMMON, "Missing argument for common serial routing");
            return MESHX_INVALID_ARG;
        }
        int enable = atoi(argv[0]);
        meshx_platform_set_mxsp_use_console(enable == 1);
        meshx_serial_set_hosted_mode(enable == 1);
        MESHX_LOGI(MODULE_ID_COMMON, "MXSP Serial routing target updated: %s",
                   (enable == 1) ? "Console (USB CDC)" : "UART1");
        return MESHX_SUCCESS;
    }
    return MESHX_NOT_FOUND;
}

meshx_err_t register_ut_command()
{
    const meshx_shell_cmd_t cmd = {
        .command = "ut",
        .help = "Run unit tests",
        .hint = NULL,
        .func = ut_command_handler,
    };
    return meshx_shell_register_command(&cmd);
}

/**
 * @brief Initializes the unit test console using the platform shell.
 *
 * @return
 *     - MESHX_SUCCESS: Success
 *     - Other error codes: Failure
 */
meshx_err_t init_unit_test_console()
{
    meshx_err_t err = meshx_shell_init();
    if (err != MESHX_SUCCESS)
    {
        return err;
    }

    err = register_ut_command();
    if (err != MESHX_SUCCESS)
    {
        return err;
    }

    err = register_unit_test(MODULE_ID_COMMON, common_unit_test_cb_handler);
    if (err != MESHX_SUCCESS)
    {
        return err;
    }

    /* Other modules register their own unit test callbacks in their init functions
     * (e.g. meshx_nvs_init, meshx_sparse_addr_map_init, meshx_uvp_dispatcher_init,
     * meshx_mxcp_unit_test_init). This avoids double-registration and keeps each
     * module's test logic co-located with its implementation. */
    return meshx_shell_start();
}

/**
 * @brief De-initializes the unit test console.
 *
 * @return
 *     - MESHX_SUCCESS: Success
 *     - Other error codes: Failure
 */
meshx_err_t deinit_unit_test_console()
{
    return meshx_shell_stop();
}

/**
 * @brief Register a unit test for a specific module.
 *
 * This function registers a unit test callback for the given module ID.
 *
 * @param[in] module_id     The ID of the module for which the unit test is being registered.
 * @param[in] callback      The callback function to be called for the unit test.
 *
 * @return
 *     - MESHX_SUCCESS: Success
 *     - MESHX_INVALID_ARG: Invalid arguments
 *     - MESHX_FAIL: Failed to register the unit test
 */
meshx_err_t register_unit_test(module_id_t module_id, module_callback_t callback)
{
    if (module_id >= MODULE_ID_MAX)
        return MESHX_INVALID_ARG;

    callback_list[module_id].callback = callback;
    return MESHX_SUCCESS;
}

#endif /* CONFIG_ENABLE_UNIT_TEST */
