# libaudiobridge (client SDK): static library for WUPS plugins.
#   make            -> libaudiobridge.a
#   make install    -> $(DEVKITPRO)/portlibs/wiiu/{lib,include}  (where devkitPro plugin Makefiles look)
.SUFFIXES:
ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=/opt/devkitpro")
endif
DEVKITPPC ?= $(DEVKITPRO)/devkitPPC
CXX := $(DEVKITPPC)/bin/powerpc-eabi-g++
AR  := $(DEVKITPPC)/bin/powerpc-eabi-ar
WUT_ROOT := $(DEVKITPRO)/wut
PORTLIBS_WIIU := $(DEVKITPRO)/portlibs/wiiu

MACHDEP  := -DESPRESSO -mcpu=750 -meabi -mhard-float
CXXFLAGS := -g -Wall -Wextra -O2 -ffunction-sections -fno-exceptions -fno-rtti -std=c++17 $(MACHDEP) \
            -I$(WUT_ROOT)/include -I../include -D__WIIU__ -D__WUT__
BUILD := build
OBJS  := $(BUILD)/audiobridge_client.o $(BUILD)/ab_util.o

all: libaudiobridge.a
$(BUILD):
	@mkdir -p $@
$(BUILD)/audiobridge_client.o: src/audiobridge_client.cpp | $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@
$(BUILD)/ab_util.o: ../core/ab_util.cpp | $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@
libaudiobridge.a: $(OBJS)
	$(AR) rcs $@ $(OBJS)
install: libaudiobridge.a
	mkdir -p $(PORTLIBS_WIIU)/lib $(PORTLIBS_WIIU)/include/audiobridge
	cp libaudiobridge.a $(PORTLIBS_WIIU)/lib/
	cp ../include/audiobridge/audiobridge.h $(PORTLIBS_WIIU)/include/audiobridge/
clean:
	rm -rf $(BUILD) libaudiobridge.a
.PHONY: all install clean
