CC      ?= gcc
CROSS   ?= aarch64-linux-gnu-gcc
STRIP   ?= aarch64-linux-gnu-strip

CFLAGS_COMMON := -O2 -Wall -Wextra -Wno-unused-parameter -std=c11 -pthread -Isrc -Ithird_party -D_GNU_SOURCE
SDL_CFLAGS    := $(shell pkg-config --cflags sdl2)
SDL_LIBS      := $(shell pkg-config --libs sdl2)

CORE_SRCS := \
	src/gfx.c \
	src/metro.c \
	src/fstab.c \
	src/ops.c \
	src/os_mgr.c \
	src/rescue.c \
	src/ui_pages.c

SIM_SRCS   := $(CORE_SRCS) src/backend_sdl.c src/main.c
ARM64_SRCS := $(CORE_SRCS) src/backend_fbdev.c src/main.c
TEST_SRCS  := tests/test_core.c src/fstab.c src/ops.c src/os_mgr.c src/metro.c src/gfx.c src/backend_sdl.c

BUILD_DIR := build
SIM_BIN   := $(BUILD_DIR)/ztrecovery-sim
ARM64_BIN := $(BUILD_DIR)/ztrecovery-arm64
ARM64_STR := $(BUILD_DIR)/ztrecovery-arm64.stripped
TEST_BIN  := $(BUILD_DIR)/test_core

STOCK_DREAM_REC ?= ../stock/dreamlte/RECOVERY.img
PACKED_DREAM    ?= ../out/ztrecovery-dreamlte.img

.PHONY: all sim arm64 test pack-dreamlte clean

all: sim arm64 test

$(BUILD_DIR):
	@mkdir -p $(BUILD_DIR)

sim: $(BUILD_DIR)
	cmake -S . -B $(BUILD_DIR)/cmake-sim -G Ninja -DCMAKE_BUILD_TYPE=Release
	cmake --build $(BUILD_DIR)/cmake-sim --target ztrecovery-sim
	cp --remove-destination $(BUILD_DIR)/cmake-sim/ztrecovery-sim $(SIM_BIN)

arm64: $(BUILD_DIR)
	bash tools/build-aarch64-deps.sh
	PKG_CONFIG_LIBDIR=$(CURDIR)/$(BUILD_DIR)/aarch64-sysroot/lib/pkgconfig:$(CURDIR)/$(BUILD_DIR)/aarch64-sysroot/share/pkgconfig PKG_CONFIG_PATH= \
		cmake -S . -B $(BUILD_DIR)/cmake-arm64 -G Ninja -DCMAKE_BUILD_TYPE=Release \
		-DCMAKE_TOOLCHAIN_FILE=$(CURDIR)/cmake/toolchain-aarch64.cmake \
		-DZT_BUILD_ARM64=ON \
		-DZT_AARCH64_SYSROOT=$(CURDIR)/$(BUILD_DIR)/aarch64-sysroot
	cmake --build $(BUILD_DIR)/cmake-arm64 --target ztrecovery-arm64
	cp --remove-destination $(BUILD_DIR)/cmake-arm64/ztrecovery-arm64 $(ARM64_BIN)
	cp --remove-destination $(ARM64_BIN) $(ARM64_STR)
	$(STRIP) --strip-all $(ARM64_STR)

test: $(BUILD_DIR)
	$(CC) $(CFLAGS_COMMON) -DZT_SIM -DZT_UNIT_TEST $(SDL_CFLAGS) $(TEST_SRCS) -o $(TEST_BIN) $(SDL_LIBS) -lm
	./$(TEST_BIN)

pack-dreamlte: arm64
	@mkdir -p ../out
	python3 tools/ztrecovery-pack.py \
		--twrp $(STOCK_DREAM_REC) \
		--binary $(ARM64_STR) \
		--output $(PACKED_DREAM) \
		--verify

clean:
	rm -rf $(BUILD_DIR)
