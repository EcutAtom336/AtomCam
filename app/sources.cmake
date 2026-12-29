# The firmware and simulator build the same Home and application entry point.
set(ATOMCAM_FONTS
    "${CMAKE_CURRENT_LIST_DIR}/font_freetype.c"
    "${CMAKE_CURRENT_LIST_DIR}/font_bench.c"
    "${CMAKE_CURRENT_LIST_DIR}/app_font.c"
    "${CMAKE_CURRENT_LIST_DIR}/fonts/atomcam_font_12.c"
    "${CMAKE_CURRENT_LIST_DIR}/fonts/atomcam_font_14.c"
    "${CMAKE_CURRENT_LIST_DIR}/fonts/atomcam_font_16.c"
    "${CMAKE_CURRENT_LIST_DIR}/fonts/atomcam_font_18.c"
    "${CMAKE_CURRENT_LIST_DIR}/fonts/atomcam_font_20.c"
)

set(ATOMCAM_APP_CORE
    ${ATOMCAM_FONTS}
    "${CMAKE_CURRENT_LIST_DIR}/app.c"
    "${CMAKE_CURRENT_LIST_DIR}/main_ui.c"
    "${CMAKE_CURRENT_LIST_DIR}/status_bar.c"
)

# Shared Camera, Gallery, Files and Settings (media capabilities vary by BSP).
set(ATOMCAM_APP_FEATURES
    "${CMAKE_CURRENT_LIST_DIR}/app_config.c"
    "${CMAKE_CURRENT_LIST_DIR}/camera_ui.c"
    "${CMAKE_CURRENT_LIST_DIR}/camera_focus.c"
    "${CMAKE_CURRENT_LIST_DIR}/file_browser_ui.c"
    "${CMAKE_CURRENT_LIST_DIR}/gallery_ui.c"
    "${CMAKE_CURRENT_LIST_DIR}/photo_viewer_ui.c"
    "${CMAKE_CURRENT_LIST_DIR}/setting_item.c"
    "${CMAKE_CURRENT_LIST_DIR}/settings_ui.c"
)

set(ATOMCAM_APP_FULL
    ${ATOMCAM_APP_FEATURES}
    "${CMAKE_CURRENT_LIST_DIR}/player_ui.c"
    "${CMAKE_CURRENT_LIST_DIR}/text_input_ui.c"
    "${CMAKE_CURRENT_LIST_DIR}/wifi_simulator.c"
)
