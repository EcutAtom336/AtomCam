# Only instrument this firmware's AP driver. Never edit the shared SDK checkout.
get_target_property(driver_dir __armino_driver SOURCE_DIR)
get_target_property(driver_sources __armino_driver SOURCES)
set(host "${driver_dir}/sdio_host/sdio_host_driver.c")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${host}")
file(READ "${host}" source)
set(anchor "if (sdio_host_hal_get_wr_status(&s_sdio_host.hal) != 2) {")
string(FIND "${source}" "${anchor}" pos)
if(pos LESS 0 OR NOT source MATCHES "write data error, wr_status")
    message(FATAL_ERROR "Review TF status hook for changed SDIO SDK")
endif()
# During the sweep poll just as the SDK does, but record once per block instead
# of logging inside the ISR. Outside a sweep the original code is unchanged.
string(REPLACE "${anchor}" [=[
        extern volatile unsigned atomcam_tf_wr_counts[8];
        extern volatile unsigned atomcam_tf_collect;
        if (__atomic_load_n(&atomcam_tf_collect, __ATOMIC_ACQUIRE)) {
            unsigned status = sdio_host_hal_get_wr_status(&s_sdio_host.hal);
            for (unsigned i = 0; status != 2 && i < SDIO_GET_WR_STS_MAX_COUNT; ++i)
                status = sdio_host_hal_get_wr_status(&s_sdio_host.hal);
            __atomic_fetch_add(&atomcam_tf_wr_counts[status & 7u], 1u, __ATOMIC_RELAXED);
        } else if (sdio_host_hal_get_wr_status(&s_sdio_host.hal) != 2) {
]=] source "${source}")
# Count the SDK's TX completion wait failures separately from WR_STATUS.
# Keep its warning and return path intact, including outside the benchmark.
set(tx_anchor "SDIO_HOST_LOGW(\"TODO:sdio tx data fail:index=")
string(FIND "${source}" "${tx_anchor}" tx_pos)
if(tx_pos LESS 0)
    message(FATAL_ERROR "Review TX timeout hook for changed SDIO SDK")
endif()
string(REPLACE "${tx_anchor}" "extern volatile unsigned atomcam_tf_tx_timeouts;
                    extern volatile unsigned atomcam_tf_collect;
                    if (__atomic_load_n(&atomcam_tf_collect, __ATOMIC_ACQUIRE)) {
                        __atomic_fetch_add(&atomcam_tf_tx_timeouts, 1u, __ATOMIC_RELAXED);
                    }
                    ${tx_anchor}" source "${source}")
set(copy "${CMAKE_CURRENT_BINARY_DIR}/atomcam_sdio_host_driver.c")
file(WRITE "${copy}.tmp" "${source}")
configure_file("${copy}.tmp" "${copy}" COPYONLY)
list(FILTER driver_sources INCLUDE REGEX "(^|/)sdio_host_driver[.]c$")
list(LENGTH driver_sources matches)
if(NOT matches EQUAL 1)
    message(FATAL_ERROR "Expected one SDIO host driver")
endif()
get_target_property(sources __armino_driver SOURCES)
list(REMOVE_ITEM sources ${driver_sources})
set_property(TARGET __armino_driver PROPERTY SOURCES ${sources} "${copy}")
target_include_directories(__armino_driver PRIVATE "${driver_dir}/sdio_host")
