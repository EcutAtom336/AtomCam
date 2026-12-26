# Override SDK_DIR if bk_avdk_smp is checked out elsewhere.
SDK_DIR ?= $(abspath ../../armino/bk_avdk_smp)

PROJECT_MAKE_FILE := $(SDK_DIR)/tools/build_tools/build_files/project_main.mk
ifeq ($(wildcard $(PROJECT_MAKE_FILE)),)
    $(error "$(PROJECT_MAKE_FILE) not exist, please check sdk directory.")
endif
ifeq ($(MAKECMDGOALS),update)
# The SDK treats every command-line goal as a SoC name. Build first, then
# wrap the native RBL without changing the image consumed by the bootloader.
PACKAGE := build/bk7258/embed/package
.PHONY: update
update:
	$(MAKE) bk7258
	cd $(PACKAGE) && { printf 'AtomCam-BK7258-8M-v1\n' && cat app_pack.rbl; } > UPDATE.ACM.tmp && mv UPDATE.ACM.tmp UPDATE.ACM
else
include $(PROJECT_MAKE_FILE)
endif
