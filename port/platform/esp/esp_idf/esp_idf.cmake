set(ESP_COMMON_DIR "${CMAKE_SOURCE_DIR}/port/platform/esp/esp_idf")
set(PARTITION_TABLE_CSV "${ESP_COMMON_DIR}/partitions.csv" CACHE STRING "partition table path")

set(SDKCONFIG_DEFAULTS ${SDKCONFIG_DEFAULTS} "${ESP_COMMON_DIR}/sdkconfig.defaults.ble_mesh")

# Filter out sdkconfig.defaults.old
list(REMOVE_ITEM SDKCONFIG_DEFAULTS "${CMAKE_SOURCE_DIR}/sdkconfig.defaults.old")


include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# Library registration function for ESP-IDF
function(register_component SRC INC LIBS)
    set(LDFRAGS "${ESP_COMMON_DIR}/meshx.lf")
    
    idf_component_register(
        SRCS ${SRC}
        INCLUDE_DIRS ${INC}
        REQUIRES ${LIBS}
        LDFRAGMENTS ${LDFRAGS}
    )

    if(NOT CMAKE_BUILD_EARLY_EXPANSION)
        idf_build_set_property(LINK_OPTIONS "-Wl,--wrap=bt_mesh_pb_adv_recv" APPEND)
    endif()
endfunction()

# -------------------------------
# Recursively collect all source files (.c)
# -------------------------------
file(GLOB_RECURSE ESP_SRC
    CONFIGURE_DEPENDS
    "${ESP_COMMON_DIR}/**/*.c"
    )

# Recursively collect all directories within the base path.
file(GLOB_RECURSE ESP_INC_DIRS
    LIST_DIRECTORIES true
    "${ESP_COMMON_DIR}/**"
    )

# Use a regular expression to filter for directories ending with /inc or /include.
list(FILTER ESP_INC_DIRS INCLUDE REGEX "[/\\](inc|include)$")


# Remove duplicates from the filtered list.
list(REMOVE_DUPLICATES ESP_INC_DIRS)

# Now set FINAL_INC_DIRS from the filtered list.
set(BASE_PLAT_INC "${ESP_INC_DIRS}")
set(BASE_PLAT_SRC "${ESP_SRC}")

set(PLAT_LIBS
    ${PLAT_LIBS}
    bt
    nvs_flash
    console
    esp_driver_uart
    freertos
)

add_definitions(-DCONFIG_APP_MAIN=app_main)

set(INC_FILES
    ${INC_FILES}
    ${BASE_PLAT_INC}
)

set(PLATFORM_INC
    ${BASE_PLAT_INC}
    "${CMAKE_SOURCE_DIR}/port/platform/esp/${ESP_TARGET}"
    CACHE STRING "platform include"
)

set(INC_FILES
    ${INC_FILES}
    ${PLATFORM_INC}
    ${CMAKE_SOURCE_DIR}/main/component/meshx/inc
)

set(SRC_FILES
    ${SRC_FILES}
    ${BASE_PLAT_SRC}
)
