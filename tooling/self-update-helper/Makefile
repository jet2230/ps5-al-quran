# Noble Quran - the self-update helper, built as a payload for the console's
# loader. Derived from the Prospero Store / ps5-native-app-boilerplate
# self-update kit - Copyright (C) 2026 BlackBearReloaded
# SPDX-License-Identifier: GPL-3.0-or-later
#
# The app sends this program to the payload loader (loopback port 9021); the
# loader starts it and hands it the same connection as its standard input and
# output, where it speaks self_update_protocol.h. It stays alive after the app
# has closed, which is when it puts the new files in place and posts the
# system notification. The kit's sha256 lives with the app (src/app), so both
# sides hash with the same code.

ifdef PS5_PAYLOAD_SDK
include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
include /opt/ps5-payload-sdk/toolchain/prospero.mk
endif

ROOT := ../..
OUTPUT ?= $(ROOT)/build/self-update/self-updater.elf
WORK := $(dir $(OUTPUT))
KIT := $(ROOT)/src/app

CXXFLAGS := -std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
	-I$(ROOT)/vendor -I$(KIT)
CFLAGS := -std=c11 -I$(KIT) -O2 -Wall -Wextra -Werror -DUPDATE_CHECK_NO_NETWORK
MINIZ_CFLAGS := -std=c11 -O2 -w
LDFLAGS := -Wl,--build-id=none

HEADERS := $(wildcard *.hpp) $(KIT)/self_update_protocol.h $(KIT)/self_update_sha256.h \
	$(KIT)/update_check.h
MINIZ_HEADERS := $(wildcard $(ROOT)/vendor/miniz/*.h)

.PHONY: all clean
all: $(OUTPUT)

$(WORK)main.o: main.cpp $(HEADERS)
	@mkdir -p -- $(@D)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(WORK)updater.o: updater.cpp $(HEADERS)
	@mkdir -p -- $(@D)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(WORK)archive.o: archive.cpp archive.hpp files.hpp $(MINIZ_HEADERS)
	@mkdir -p -- $(@D)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(WORK)files.o: files.cpp files.hpp
	@mkdir -p -- $(@D)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(WORK)self_update_sha256.o: $(KIT)/self_update_sha256.c $(KIT)/self_update_sha256.h
	@mkdir -p -- $(@D)
	$(CC) $(CFLAGS) -c -o $@ $<

# The kit's update-check module lives with the app-side kit copy (src/app):
# both sides parse versions and JSON with the same code.
$(WORK)update_check.o: $(KIT)/update_check.c $(KIT)/update_check.h
	@mkdir -p -- $(@D)
	$(CC) $(CFLAGS) -c -o $@ $<

# miniz.c itself has no infix, so the pattern rule below cannot match it
# (empty stem): an explicit rule keeps the four miniz objects uniform.
$(WORK)miniz.o: $(ROOT)/vendor/miniz/miniz.c $(MINIZ_HEADERS)
	@mkdir -p -- $(@D)
	$(CC) $(MINIZ_CFLAGS) -c -o $@ $<

$(WORK)miniz%.o: $(ROOT)/vendor/miniz/miniz%.c $(MINIZ_HEADERS)
	@mkdir -p -- $(@D)
	$(CC) $(MINIZ_CFLAGS) -c -o $@ $<

OBJECTS := $(WORK)main.o $(WORK)updater.o $(WORK)archive.o $(WORK)files.o \
	$(WORK)self_update_sha256.o $(WORK)update_check.o \
	$(WORK)miniz.o $(WORK)miniz_tinfl.o $(WORK)miniz_tdef.o $(WORK)miniz_zip.o

$(OUTPUT): $(OBJECTS)
	@mkdir -p -- $(@D)
	$(CXX) $(LDFLAGS) -o $@ $^

clean:
	rm -rf -- $(WORK)