# Override SDK_DIR if bk_avdk_smp is checked out elsewhere.
SDK_DIR ?= $(abspath ../../armino/bk_avdk_smp)

PROJECT_MAKE_FILE := $(SDK_DIR)/tools/build_tools/build_files/project_main.mk
ifeq ($(wildcard $(PROJECT_MAKE_FILE)),)
    $(error "$(PROJECT_MAKE_FILE) not exist, please check sdk directory.")
endif
ifneq ($(filter bk7258 update,$(MAKECMDGOALS)),)
# Let the SDK see only a SoC target. Both entry points publish the same build.
.PHONY: bk7258 update
update: bk7258
bk7258:
	$(MAKE) -f "$(PROJECT_MAKE_FILE)" SDK_DIR="$(SDK_DIR)" bk7258
	python3 package_firmware.py
else
include $(PROJECT_MAKE_FILE)
endif
