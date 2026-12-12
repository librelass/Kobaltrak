SHELL := /usr/bin/env bash
BUILD_DIR ?= build
JOBS ?= $(shell nproc 2>/dev/null || echo 4)
APPIMAGE := Kobaltrak-x86_64.AppImage

.PHONY: all bootstrap configure build appimage test verify clean distclean

all: appimage

bootstrap:
	bash scripts/bootstrap.sh

configure:
	@if [ ! -x .tools/zig/zig ] || [ ! -d third_party/openmpt/soundlib ]; then \
		echo "Missing bootstrapped toolchain or third_party sources. Run 'make bootstrap' first."; \
		exit 1; \
	fi
	cmake -S . -B "$(BUILD_DIR)" -G Ninja \
		-DCMAKE_TOOLCHAIN_FILE="$(CURDIR)/cmake/zig-toolchain.cmake" \
		-DCMAKE_BUILD_TYPE=Release

$(BUILD_DIR)/build.ninja:
	@$(MAKE) configure

build: $(BUILD_DIR)/build.ninja
	cmake --build "$(BUILD_DIR)" --parallel "$(JOBS)"

appimage: build
	bash scripts/package_appimage.sh

test: build
	"$(BUILD_DIR)/kobaltrak" --run-tests /tmp/kobaltrak_selftests

verify: appimage
	bash scripts/verify_appimage.sh "$(APPIMAGE)"

clean:
	rm -rf "$(BUILD_DIR)" AppDir "$(APPIMAGE)" SHA256SUMS.txt

distclean: clean
	rm -rf .tools third_party/clap third_party/freetype third_party/imgui third_party/openmpt third_party/SDL2
