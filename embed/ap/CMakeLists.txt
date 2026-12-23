set(incs .)
set(srcs ap_main.c lcd_display.c)
set(priv_req media_service multimedia)

armino_component_register(
    SRCS "${srcs}"
    INCLUDE_DIRS "${incs}"
    PRIV_REQUIRES "${priv_req}"
)
