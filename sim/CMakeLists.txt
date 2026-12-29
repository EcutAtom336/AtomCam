cmake_minimum_required(VERSION 3.18)
project(atomcam_sim LANGUAGES C CXX)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)

find_package(SDL2 REQUIRED CONFIG)
find_package(JPEG REQUIRED)
find_package(PNG REQUIRED)
find_package(Threads REQUIRED)
find_package(Freetype REQUIRED)

# Pinned to the LVGL revision used by lv_port_linux at import. For offline
# builds, point FETCHCONTENT_SOURCE_DIR_LVGL at a checkout of that revision.
set(FETCHCONTENT_BASE_DIR "${CMAKE_BINARY_DIR}/_deps" CACHE PATH "Fetched dependencies")
include(FetchContent)
set(LV_BUILD_CONF_PATH "${CMAKE_CURRENT_SOURCE_DIR}/lv_conf.h" CACHE FILEPATH "LVGL configuration")
set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "Build LVGL demos")
set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "Build LVGL examples")
set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "Build LVGL ThorVG")
FetchContent_Declare(lvgl
    GIT_REPOSITORY https://github.com/lvgl/lvgl.git
    GIT_TAG 90f374e8c264b444af7ccf0a236b43911ca69c12
)
FetchContent_MakeAvailable(lvgl)
target_link_libraries(lvgl PUBLIC JPEG::JPEG PNG::PNG m)

set(app_dir "${CMAKE_CURRENT_SOURCE_DIR}/../app")
include("${app_dir}/sources.cmake")

add_library(sim_common OBJECT
    ${ATOMCAM_APP_CORE}
    ${ATOMCAM_APP_FULL}
    bsp/bsp_audio.c
    bsp/bsp_camera.c
    bsp/bsp_input.c
    bsp/bsp_photo.c
    bsp/bsp_settings.c
    bsp/bsp_storage.c
    bsp/bsp_font.c
    bsp/bsp_system.c
    bsp/hw_keys.c
    bsp/linux_video_player.c
    bsp/photo_saver.c
)
target_include_directories(sim_common PUBLIC "${app_dir}" bsp)
target_link_libraries(sim_common PUBLIC lvgl::lvgl SDL2::SDL2 Threads::Threads Freetype::Freetype)

add_executable(lvglsim main.c bsp/bsp_video.c bsp/camera.c)
target_link_libraries(lvglsim PRIVATE sim_common)

include(CTest)
if(BUILD_TESTING)
    add_executable(test_focus ../embed/tests/focus_test.c "${app_dir}/camera_focus.c")
    target_include_directories(test_focus PRIVATE "${app_dir}" ../embed/ap)
    add_test(NAME focus_assist COMMAND test_focus)
    add_executable(test_lcd_damage ../embed/tests/lcd_damage_test.c)
    target_include_directories(test_lcd_damage PRIVATE ../embed/ap)
    add_test(NAME lcd_damage COMMAND test_lcd_damage)
    find_program(FFMPEG ffmpeg)
    find_program(FFPLAY ffplay)
    find_program(FFPROBE ffprobe)
    if(FFMPEG AND FFPLAY AND FFPROBE)
        add_executable(test_audio tests/audio.c bsp/bsp_audio.c)
        target_include_directories(test_audio PRIVATE "${app_dir}" bsp)
        add_test(NAME player_formats COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/audio.sh" $<TARGET_FILE:test_audio>)
        add_executable(test_video tests/video.c bsp/bsp_video.c bsp/linux_video_player.c bsp/bsp_storage.c)
        target_include_directories(test_video PRIVATE "${app_dir}" bsp)
        target_link_libraries(test_video PRIVATE lvgl::lvgl Threads::Threads)
        add_test(NAME video_roundtrip COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/video.sh" $<TARGET_FILE:test_video>)
        set_tests_properties(video_roundtrip PROPERTIES TIMEOUT 20)
    endif()
    set(test_data "${CMAKE_CURRENT_BINARY_DIR}/test-data")
    file(MAKE_DIRECTORY "${test_data}/lcd" "${test_data}/full" "${test_data}/font-test/.int_disk/system/fonts")
    file(MAKE_DIRECTORY "${test_data}/jpeg")
    add_executable(test_jpeg_quality tests/jpeg_quality.c "${app_dir}/app_config.c"
        bsp/bsp_settings.c bsp/bsp_storage.c bsp/photo_saver.c)
    target_include_directories(test_jpeg_quality PRIVATE "${app_dir}" bsp)
    target_link_libraries(test_jpeg_quality PRIVATE lvgl::lvgl Threads::Threads JPEG::JPEG)
    add_test(NAME jpeg_quality COMMAND test_jpeg_quality WORKING_DIRECTORY "${test_data}/jpeg")

    file(MAKE_DIRECTORY "${test_data}/camera")
    add_executable(test_camera_ui tests/camera_ui.c)
    target_link_libraries(test_camera_ui PRIVATE sim_common)
    add_test(NAME camera_ui COMMAND test_camera_ui WORKING_DIRECTORY "${test_data}/camera")
    set_tests_properties(camera_ui PROPERTIES TIMEOUT 10)

    add_executable(test_font tests/font.c bsp/bsp_font.c ${ATOMCAM_FONTS})
    target_include_directories(test_font PRIVATE "${app_dir}" bsp)
    target_link_libraries(test_font PRIVATE lvgl::lvgl Threads::Threads Freetype::Freetype)
    add_test(NAME external_font COMMAND test_font --fixture WORKING_DIRECTORY "${test_data}/font-test")
    find_file(ATOMCAM_TEST_TTF DejaVuSans.ttf PATHS /usr/share/fonts/truetype/dejavu /usr/share/fonts/dejavu)
    if(ATOMCAM_TEST_TTF)
        configure_file("${ATOMCAM_TEST_TTF}" "${test_data}/ft-test/.int_disk/system/fonts/ui.ttf" COPYONLY)
        add_test(NAME freetype_font COMMAND test_font --freetype WORKING_DIRECTORY "${test_data}/ft-test")
        configure_file("${ATOMCAM_TEST_TTF}" "${test_data}/tf-test/.ext_disk/system/fonts/ui.ttf" COPYONLY)
        configure_file("${ATOMCAM_TEST_TTF}" "${test_data}/tf-test/.int_disk/system/fonts/ui.ttf" COPYONLY)
        add_test(NAME tf_font COMMAND test_font --tf WORKING_DIRECTORY "${test_data}/tf-test")
    endif()
    # Startup must still work in LCD-only mode when simulator storage is unusable.
    file(WRITE "${test_data}/lcd/.int_disk" "Not a directory\n")
    add_test(NAME home_lcd_only COMMAND lvglsim --lcd-only --smoke WORKING_DIRECTORY "${test_data}/lcd")
    add_test(NAME home_simulator COMMAND lvglsim --smoke WORKING_DIRECTORY "${test_data}/full")
    set_tests_properties(home_lcd_only home_simulator PROPERTIES
        ENVIRONMENT "SDL_VIDEODRIVER=dummy;BSP_CAMERA_DEVICE=/dev/null"
        TIMEOUT 10
    )
endif()
