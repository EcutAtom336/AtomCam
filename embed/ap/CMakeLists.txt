set(app_dir "${CMAKE_CURRENT_LIST_DIR}/../../app")
include("${app_dir}/sources.cmake")

set(fatfs_dir "${CMAKE_CURRENT_LIST_DIR}/../third_party/fatfs/source")
if(NOT EXISTS "${fatfs_dir}/ff.c")
    message(FATAL_ERROR "FatFs is missing; run git submodule update --init --recursive")
endif()
set(fatfs_srcs "${fatfs_dir}/ff.c" "${fatfs_dir}/ffunicode.c")
# Armino first evaluates this file in script mode to collect dependencies.
if(NOT CMAKE_SCRIPT_MODE_FILE)
    # Load the board configuration before upstream ff.h falls back to its defaults.
    set_source_files_properties(${fatfs_srcs} PROPERTIES
        COMPILE_FLAGS "-include \"${CMAKE_CURRENT_LIST_DIR}/atomcam_ffconf.h\"")
endif()

set(gc2145_dir "${CMAKE_CURRENT_LIST_DIR}/../components/gc2145")
set(esp_camera_dir "${CMAKE_CURRENT_LIST_DIR}/../third_party/esp32-camera")
if(NOT EXISTS "${esp_camera_dir}/sensors/private_include/gc2145_settings.h")
    message(FATAL_ERROR "esp32-camera is missing; run git submodule update --init --recursive")
endif()
set(incs . "${app_dir}" "${fatfs_dir}" "${gc2145_dir}")
set(srcs
    ap_main.c lcd_display.c ui_port.c ui_dma2d.c keypad.c bsp_audio.c bsp_font.c "${app_dir}/player_ui.c"
    gc2145_port.c "${gc2145_dir}/gc2145.c" bsp_camera.c dvp_stream.c bsp_photo.c photo_jpeg.c photo_id.c photo_job.c
    bsp_video.c bsp_video_player.c video_file.c video_audio.c
    storage.c storage_bench.c usb_bench.c usb_control.c usb_log.c usb_storage.c update.c update_storage.c bsp_storage.c bsp_settings.c ${fatfs_srcs}
    ${ATOMCAM_APP_CORE} ${ATOMCAM_APP_FEATURES} "${app_dir}/gallery_media.c"
)
set(priv_req bk_audio_player easy_flash media_service multimedia media_utils lvgl
    bk_vfs audio_pipeline onboard_mic_stream onboard_speaker_stream)

armino_component_register(
    SRCS "${srcs}"
    INCLUDE_DIRS "${incs}"
    PRIV_REQUIRES "${priv_req}"
)

option(ATOMCAM_TF_EDGE_DIAG "Replace F4 benchmark with TF sampling-edge diagnostics" OFF)
if(ATOMCAM_TF_EDGE_DIAG)
    include("${CMAKE_CURRENT_LIST_DIR}/tf_bench_driver.cmake")
endif()
target_compile_definitions(${COMPONENT_LIB} PRIVATE ATOMCAM_TF_EDGE_DIAG=$<BOOL:${ATOMCAM_TF_EDGE_DIAG}>)

# Override just LVGL v9's opaque RGB565 line-copy hook, not the SDK display port.
get_target_property(lvgl_dir __armino_lvgl SOURCE_DIR)
set_property(SOURCE "${lvgl_dir}/lvgl_v9/src/draw/sw/blend/lv_draw_sw_blend_to_rgb565.c"
    TARGET_DIRECTORY __armino_lvgl APPEND PROPERTY COMPILE_OPTIONS
    -include "${CMAKE_CURRENT_LIST_DIR}/ui_dma2d.h")

# Wrap only the MUSB device port; leave the shared SDK and host driver intact.
get_target_property(usb_dir __armino_bk_usb SOURCE_DIR)
get_target_property(usb_sources __armino_bk_usb SOURCES)
set(usb_port ${usb_sources})
list(FILTER usb_port INCLUDE REGEX "(^|/)usb_dc_beken_musb_mhdrc[.]c$")
list(LENGTH usb_port port_count)
if(NOT port_count EQUAL 1)
    message(FATAL_ERROR "Review AtomCam HS wrapper: expected one MUSB device port")
endif()
list(REMOVE_ITEM usb_sources ${usb_port})
set_property(TARGET __armino_bk_usb PROPERTY SOURCES ${usb_sources} "${CMAKE_CURRENT_LIST_DIR}/usb_musb.c")
target_include_directories(__armino_bk_usb PRIVATE "${usb_dir}/CherryUSB/port/beken_musb")

set(build_id_header "${CMAKE_CURRENT_BINARY_DIR}/atomcam_build_id.h")
add_custom_target(atomcam_build_id
    COMMAND "${CMAKE_COMMAND}" "-DOUTPUT=${build_id_header}" -P "${CMAKE_CURRENT_LIST_DIR}/build_id.cmake"
    BYPRODUCTS "${build_id_header}" "${CMAKE_CURRENT_BINARY_DIR}/atomcam_scope.h" VERBATIM)
add_dependencies(${COMPONENT_LIB} atomcam_build_id)
target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

# Only include the settings header; do not compile ESP-IDF camera sources.
target_include_directories(${COMPONENT_LIB} PRIVATE "${esp_camera_dir}")
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    ATOMCAM_EMBEDDED
)
