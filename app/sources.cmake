# The firmware and simulator build the same Home and application entry point.
set(ATOMCAM_APP_CORE
    "${CMAKE_CURRENT_LIST_DIR}/app.c"
    "${CMAKE_CURRENT_LIST_DIR}/main_ui.c"
    "${CMAKE_CURRENT_LIST_DIR}/status_bar.c"
)

# Only include these modules when the corresponding BSP is available.
set(ATOMCAM_APP_FULL
    "${CMAKE_CURRENT_LIST_DIR}/app_config.c"
    "${CMAKE_CURRENT_LIST_DIR}/camera_ui.c"
    "${CMAKE_CURRENT_LIST_DIR}/file_browser_ui.c"
    "${CMAKE_CURRENT_LIST_DIR}/gallery_ui.c"
    "${CMAKE_CURRENT_LIST_DIR}/photo_viewer_ui.c"
    "${CMAKE_CURRENT_LIST_DIR}/player_ui.c"
    "${CMAKE_CURRENT_LIST_DIR}/setting_item.c"
    "${CMAKE_CURRENT_LIST_DIR}/settings_ui.c"
    "${CMAKE_CURRENT_LIST_DIR}/text_input_ui.c"
    "${CMAKE_CURRENT_LIST_DIR}/wifi_simulator.c"
)
