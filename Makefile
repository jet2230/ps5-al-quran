# ps5-native-app-boilerplate - Linux/WSL build entry points.
# Copyright (C) 2026 BlackBearReloaded
# SPDX-License-Identifier: GPL-3.0-or-later

SHELL := /bin/bash
.DEFAULT_GOAL := app

-include .env

APP_DEFINITIONS ?=
APP_INCLUDE_PATHS ?=
APP_STATIC_ARCHIVES ?=
APP_RUNTIME_MODULES ?=
PACBREW_PACKAGES ?=
PACBREW_INCLUDE_PATHS ?=
PACBREW_STATIC_ARCHIVES ?=
PS5_HOST ?=
FTP_PORT ?= 2121
DEPLOY_FORMAT ?= folder
PS5_FTP_USER ?= anonymous
PS5_FTP_PASSWORD ?= codex
DEPLOY_DRY_RUN ?= 0
TITLE_ID ?=
APP_NAME ?=
APP_CATEGORY ?= game
CONTENT_SUFFIX ?=
HOST_CXX ?= clang++
HOST_TEST_CXXFLAGS ?= -std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror \
	-ffunction-sections -fdata-sections
HOST_TEST_LDFLAGS ?= -Wl,--gc-sections
GTEST_ARGS ?=
export APP_DEFINITIONS APP_INCLUDE_PATHS APP_STATIC_ARCHIVES APP_IMPORT_STUBS APP_RUNTIME_MODULES
export PACBREW_PACKAGES PACBREW_INCLUDE_PATHS PACBREW_STATIC_ARCHIVES
export PS5_HOST FTP_PORT DEPLOY_FORMAT PS5_FTP_USER PS5_FTP_PASSWORD DEPLOY_DRY_RUN
export TITLE_ID APP_NAME APP_CATEGORY CONTENT_SUFFIX

# The interface kit and the OpenGL SDK are fetched, not kept in the repository.
UI_KIT := .deps/ui-kit/stage
OPENGL_SDK := .deps/ps5-opengl/current
APP_DEFINITIONS += GL_GLEXT_PROTOTYPES=1
# The vendored update-check module compiles network-free on the app side: the
# app checks GitHub releases itself (updater.cpp); only the kit's check_self
# pulls the module in, for its version and JSON parsers.
APP_DEFINITIONS += UPDATE_CHECK_NO_NETWORK=1
APP_INCLUDE_PATHS += src $(UI_KIT)/src $(OPENGL_SDK)/include
APP_INCLUDE_PATHS += .deps/harfbuzz-12.3.2/src vendor/stb
APP_STATIC_ARCHIVES += .deps/ps5-opengl/libps5opengl-group.a
APP_IMPORT_STUBS += $(OPENGL_SDK)/lib/libSceAgc.so $(OPENGL_SDK)/lib/libSceAgcDriver.so
PACBREW_STATIC_ARCHIVES += lib/libsqlite3.a
PACBREW_PACKAGES += libcurl
# ffmpeg decodes the recitation mp3s. Take the prebuilt ffmpeg ports from
# the isolated PacBrew prefix (the same sysroot CI provisions) instead of the
# workspace's ../depends tree, so a clean checkout links identically. zlib and
# bzip2 come in transitively via the ports' pkg-config metadata.
PACBREW_PACKAGES += libavformat libavcodec libswresample libavutil zlib

RUNTIME := runtime/libc.prx
RUNTIME_INPUTS := tools/rebuild-libc.sh \
	$(wildcard tooling/native/*.cpp tooling/native/*.hpp) \
	$(wildcard tooling/native/runtime/*.txt)
HOST_UNIT_TEST := build/tests/quran_tests
HOST_UPDATE_TEST := build/tests/update/update_tests
HOST_MP4_TEST := build/tests/mp4/mp4_tests
HOST_SHOWCASE_TEST := build/tests/showcase/showcase_tests
SQLITE_HOST_DIR := .deps/sqlite-host/sqlite-amalgamation-3510100
SQLITE_HOST_OBJ := $(SQLITE_HOST_DIR)/sqlite3.o

.PHONY: all app build init doctor test test-deps test-unit test-integration libc deps pacbrew pacbrew-list opengl self-update-helper assets-check format format-check tidy lint check deploy undeploy clean distclean help

all: app
build: app

init:
	@printf '%s\n' '==> [init] Configuring the application identity in sce_sys/param.json'
	@bash tools/init-project.sh sce_sys/param.json

doctor:
	@printf '%s\n' '==> [doctor] Checking the Linux/WSL host without changing it'
	@bash tools/doctor.sh

test: test-unit test-integration

test-deps:
	@printf '%s\n' '==> [test-deps] Fetching the pinned host-only GoogleTest source'
	@bash tools/setup-test-dependencies.sh >/dev/null

test-unit: $(HOST_UNIT_TEST) $(HOST_UPDATE_TEST) $(HOST_MP4_TEST) $(HOST_SHOWCASE_TEST)
	@printf '%s\n' '==> [test-unit] Running host-native GoogleTest application tests'
	@$(HOST_UNIT_TEST) $(GTEST_ARGS)
	@$(HOST_UPDATE_TEST) $(GTEST_ARGS)
	@$(HOST_MP4_TEST) $(GTEST_ARGS)
	@$(HOST_SHOWCASE_TEST) $(GTEST_ARGS)

$(HOST_UNIT_TEST): tests/test_quran.cpp src/quran/db.cpp src/quran/db.hpp \
		src/quran/user_store.cpp src/quran/user_store.hpp \
		src/quran/search.cpp src/quran/search.hpp \
		src/app/recitation.hpp \
		$(SQLITE_HOST_OBJ) tools/setup-test-dependencies.sh | test-deps
	@printf '%s\n' '==> [test-unit] Compiling the host-native GoogleTest binary'
	@mkdir -p -- $(@D)
	@bash tools/prepare-ui-kit.sh >/dev/null
	@gtest=$$(bash tools/setup-test-dependencies.sh); \
		$(HOST_CXX) -std=c++20 -O2 -pthread \
			-isystem "$$gtest/googletest/include" -I"$$gtest/googletest" \
			-c "$$gtest/googletest/src/gtest-all.cc" -o $(@D)/gtest-all.o; \
		$(HOST_CXX) $(HOST_TEST_CXXFLAGS) -pthread -Isrc -I"$(UI_KIT)/src" -I"$(SQLITE_HOST_DIR)" \
			-isystem "$$gtest/googletest/include" \
			tests/test_quran.cpp src/quran/db.cpp src/quran/user_store.cpp \
			src/quran/search.cpp \
			$(SQLITE_HOST_OBJ) \
			$(@D)/gtest-all.o \
			$(HOST_TEST_LDFLAGS) -o $@

# The update feature's pure modules (version compare, release scan, ZIP
# reader) and the language registry scanner get their own host binary: no
# SQLite, no UI kit, just the modules and the fixtures in tests/test_update.cpp.
$(HOST_UPDATE_TEST): tests/test_update.cpp src/app/update_info.cpp src/app/update_info.hpp \
		src/app/release_info.cpp src/app/release_info.hpp \
		src/app/languages.cpp src/app/languages.hpp \
		src/app/sync_pack.cpp src/app/sync_pack.hpp \
		src/app/zip_extract.cpp src/app/zip_extract.hpp \
		tools/setup-test-dependencies.sh | test-deps
	@printf '%s\n' '==> [test-unit] Compiling the update-module host tests'
	@mkdir -p -- $(@D)
	@gtest=$$(bash tools/setup-test-dependencies.sh); \
		$(HOST_CXX) -std=c++20 -O2 -pthread \
			-isystem "$$gtest/googletest/include" -I"$$gtest/googletest" \
			-c "$$gtest/googletest/src/gtest-all.cc" -o $(@D)/gtest-all.o; \
		$(HOST_CXX) $(HOST_TEST_CXXFLAGS) -pthread -Isrc \
			-isystem "$$gtest/googletest/include" \
			tests/test_update.cpp src/app/update_info.cpp src/app/release_info.cpp \
			src/app/languages.cpp src/app/sync_pack.cpp src/app/zip_extract.cpp \
			$(@D)/gtest-all.o \
			$(HOST_TEST_LDFLAGS) -lz -o $@

# The Showcase clip demuxer gets its own host binary: pure box-walking over
# a memory reader, no SQLite, no UI kit, no network.
$(HOST_MP4_TEST): tests/test_mp4_stream.cpp src/media/mp4_stream.cpp src/media/mp4_stream.hpp \
		tools/setup-test-dependencies.sh | test-deps
	@printf '%s\n' '==> [test-unit] Compiling the clip demuxer host tests'
	@mkdir -p -- $(@D)
	@gtest=$$(bash tools/setup-test-dependencies.sh); \
		$(HOST_CXX) -std=c++20 -O2 -pthread \
			-isystem "$$gtest/googletest/include" -I"$$gtest/googletest" \
			-c "$$gtest/googletest/src/gtest-all.cc" -o $(@D)/gtest-all.o; \
		$(HOST_CXX) $(HOST_TEST_CXXFLAGS) -pthread -Isrc \
			-isystem "$$gtest/googletest/include" \
			tests/test_mp4_stream.cpp src/media/mp4_stream.cpp \
			$(@D)/gtest-all.o \
			$(HOST_TEST_LDFLAGS) -o $@

# The showcase media tests are pure too: the Annex-B rewrite, the catalog
# reader, the NV12 converter and the extradata extraction all run on synthetic
# bitstreams with no console, no network and no UI kit.
$(HOST_SHOWCASE_TEST): tests/test_showcase_media.cpp \
		src/media/annexb.cpp src/media/annexb.hpp \
		src/media/clip_catalog.cpp src/media/clip_catalog.hpp \
		src/media/nv12_convert.cpp src/media/nv12_convert.hpp \
		src/media/mp4_stream.cpp src/media/mp4_stream.hpp \
		tools/setup-test-dependencies.sh | test-deps
	@printf '%s\n' '==> [test-unit] Compiling the showcase media host tests'
	@mkdir -p -- $(@D)
	@gtest=$$(bash tools/setup-test-dependencies.sh); \
		$(HOST_CXX) -std=c++20 -O2 -pthread \
			-isystem "$$gtest/googletest/include" -I"$$gtest/googletest" \
			-c "$$gtest/googletest/src/gtest-all.cc" -o $(@D)/gtest-all.o; \
		$(HOST_CXX) $(HOST_TEST_CXXFLAGS) -pthread -Isrc \
			-isystem "$$gtest/googletest/include" \
			tests/test_showcase_media.cpp src/media/annexb.cpp \
			src/media/clip_catalog.cpp src/media/nv12_convert.cpp \
			src/media/mp4_stream.cpp \
			$(@D)/gtest-all.o \
			$(HOST_TEST_LDFLAGS) -o $@

# The SQLite amalgamation is host-only: compiled as C, without the app's
# strict C++ warning policy. The source zip is fetched by the pinned
# bootstrapper below so a clean checkout (CI) provisions it on demand.
$(SQLITE_HOST_DIR)/sqlite3.c:
	@printf '%s\n' '==> [test-deps] Fetching the pinned host SQLite amalgamation'
	@bash tools/setup-sqlite-host.sh >/dev/null

$(SQLITE_HOST_OBJ): $(SQLITE_HOST_DIR)/sqlite3.c
	@mkdir -p -- $(@D)
	@$(HOST_CXX) -x c -O2 -c $< -o $@

test-integration:
	@printf '%s\n' '==> [test-integration] Running host tooling integration tests'
	@python3 -m unittest discover -s tests -p 'test_*.py' -v

deps: test-deps
	@printf '%s\n' '==> [deps] Fetching declared native dependencies'
	@bash tools/setup-native-dependencies.sh
	@bash tools/setup-pacbrew-dependencies.sh --environment

pacbrew:
	@printf '%s\n' '==> [pacbrew] Fetching the pinned prebuilt ports sysroot'
	@bash tools/setup-pacbrew-dependencies.sh --all

pacbrew-list:
	@printf '%s\n' '==> [pacbrew] Listing available pkg-config modules'
	@bash tools/setup-pacbrew-dependencies.sh --list

assets-check:
	@printf '%s\n' '==> [assets] Validating icon, backgrounds, and selection audio'
	@bash tools/validate-assets.sh

libc:
	@printf '%s\n' '==> [libc] Rebuilding and verifying the clean-room runtime'
	@bash tools/rebuild-libc.sh

$(RUNTIME): $(RUNTIME_INPUTS)
	@printf '%s\n' '==> [libc] Generating the missing or outdated runtime'
	@bash tools/rebuild-libc.sh

opengl:
	@printf '%s\n' '==> [opengl] Preparing the ps5-opengl SDK link group'
	@bash tools/prepare-opengl.sh

self-update-helper:
	@printf '%s\n' '==> [self-update] Building the update helper payload'
	@bash tools/build-self-update-helper.sh

app: $(RUNTIME) opengl
	@printf '%s\n' '==> [app] Compiling, linking, signing, and assembling the app folder'
	@bash tools/build.sh Folder

ffpfsc: app
	@printf '%s\n' '==> [ffpfsc] Packing the validated app folder into a compressed image'
	@runner=$$(bash tools/setup-packaging-dependencies.sh ffpfsc); \
	title=$$(python3 -c 'import json; print(json.load(open("sce_sys/param.json"))["titleId"])'); \
	rm -f "dist/$${title}.ffpfsc"; \
	"$$runner" pack folder --no-adjust-output-file-extension --version PS5 --verify \
		"dist/$${title}_noblequranps5" "dist/$${title}.ffpfsc"
	@title=$$(python3 -c 'import json; print(json.load(open("sce_sys/param.json"))["titleId"])'); \
	cd dist && sha256sum "$${title}.ffpfsc" > SHA256SUMS

deploy:
	@printf '%s\n' '==> [deploy] Building and publishing the selected app output over FTP'
	@bash tools/deploy.sh

undeploy:
	@printf '%s\n' '==> [undeploy] Removing staged development files for this title over FTP'
	@bash tools/deploy.sh undeploy

format:
	@printf '%s\n' '==> [format] Formatting C and C++ sources'
	@bash tools/run_clang_format.sh

format-check:
	@printf '%s\n' '==> [format] Checking C and C++ formatting'
	@bash tools/run_clang_format.sh --check

tidy:
	@printf '%s\n' '==> [tidy] Running Clang static analysis'
	@bash tools/run_clang_tidy.sh

lint:
	@printf '%s\n' '==> [lint] Running source, metadata, and shell checks'
	@bash tools/lint.sh

check: lint test app

clean:
	@printf '%s\n' '==> [clean] Removing generated build outputs'
	@rm -rf -- build dist
	@rm -f -- $(RUNTIME)

distclean: clean
	@printf '%s\n' '==> [distclean] Removing downloaded dependency caches'
	@rm -rf -- .deps

help:
	@printf '%s\n' \
	  'make                 Generate libc.prx and build the Hello World folder' \
	  'make init TITLE_ID=PPSA12345 APP_NAME="My App"  Configure app identity' \
	  'make doctor          Check required and optional Linux/WSL tools' \
	  'make test            Run all host unit and integration tests' \
	  'make test-deps       Fetch verified host-only GoogleTest source' \
	  'make test-unit       Run host-native GoogleTest application tests' \
	  'make test-integration  Run host tooling integration tests' \
	  'make deps            Fetch native dependencies into .deps/' \
	  'make pacbrew         Fetch the pinned PacBrew ports sysroot' \
	  'make pacbrew-list    List PacBrew pkg-config module names' \
	  'make assets-check    Validate the current presentation assets' \
	  'make libc            Force a deterministic runtime/libc.prx rebuild' \
	  'make format          Apply the shared Clang formatting policy' \
	  'make format-check    Check formatting without modifying files' \
	  'make tidy            Run the shared Clang static-analysis policy' \
	  'make lint            Run format, tidy, metadata, and shell checks' \
	  'make check           Run lint and build the skeleton app' \
	  'make ffpkg           Build the folder and UFS2 .ffpkg image' \
	  'make ffpfsc          Build the folder and compressed .ffpfsc image' \
	  'make packages        Build folder, .ffpkg, and .ffpfsc outputs' \
	  'make deploy PS5_HOST=<address>  Build and FTP-deploy the app folder' \
	  'make undeploy PS5_HOST=<address>  Remove this title from /data/homebrew' \
	  'Build variables:     APP_DEFINITIONS, APP_INCLUDE_PATHS, APP_STATIC_ARCHIVES, APP_RUNTIME_MODULES' \
	  'PacBrew variables:   PACBREW_PACKAGES, PACBREW_INCLUDE_PATHS, PACBREW_STATIC_ARCHIVES' \
	  'Deploy variables:    FTP_PORT=2121, DEPLOY_FORMAT=folder|ffpfsc|ffpkg, DEPLOY_DRY_RUN=0|1' \
	  'Local defaults:      Copy .env.example to the ignored .env file' \
	  'make clean           Remove build/, dist/, and generated libc.prx' \
	  'make distclean       Also remove the ignored .deps/ cache'
