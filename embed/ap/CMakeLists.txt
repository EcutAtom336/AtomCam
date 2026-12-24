set(app_dir "${CMAKE_CURRENT_LIST_DIR}/../../app")
include("${app_dir}/sources.cmake")

set(incs . "${app_dir}")
set(srcs ap_main.c lcd_display.c ui_port.c keypad.c gc2145_sensor.c gc2145_regs.c storage_probe.c ${ATOMCAM_APP_CORE})
set(priv_req media_service multimedia lvgl)

armino_component_register(
    SRCS "${srcs}"
    INCLUDE_DIRS "${incs}"
    PRIV_REQUIRES "${priv_req}"
)

target_compile_definitions(${COMPONENT_LIB} PRIVATE ATOMCAM_LCD_ONLY)
