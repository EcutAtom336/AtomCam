set(incs .)
set(srcs cp_main.c)

armino_component_register(SRCS "${srcs}" INCLUDE_DIRS "${incs}")

# The UART shell driver table is private to the SDK's CLI component.
get_target_property(cli_dir __armino_bk_cli SOURCE_DIR)
target_include_directories(${COMPONENT_LIB} PRIVATE "${cli_dir}")
