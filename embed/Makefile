SDK_DIR ?= /home/zhujiatao/my_proj/armino/bk_idk
SDK_DIR := $(abspath $(SDK_DIR))
PROJECT_DIR := $(shell realpath --relative-to='$(SDK_DIR)' '$(CURDIR)')

.PHONY: all bk7258
all: bk7258

# PROJECT=app selects the SDK's app partition-table rules. PROJECT_DIR points
# those rules and the build system at this project instead of projects/app.
bk7258:
	$(MAKE) -C "$(SDK_DIR)" bk7258 PROJECT=app PROJECT_DIR="$(PROJECT_DIR)"
