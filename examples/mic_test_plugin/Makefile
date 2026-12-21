# AudioBridge mic_test example WUPS plugin. Uses the SDK built in ../../sdk;
# no global devkitPro portlibs installation is required.
.SUFFIXES:
ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=/opt/devkitpro")
endif
DEVKITPPC ?= $(DEVKITPRO)/devkitPPC
export DEVKITPPC
include $(DEVKITPRO)/wups/share/wups_rules
CXX := $(DEVKITPPC)/bin/powerpc-eabi-g++
WUT_ROOT := $(DEVKITPRO)/wut
WUMS_ROOT := $(DEVKITPRO)/wums
WUPS_ROOT := $(DEVKITPRO)/wups
AB_ROOT := ../..
SDK_DIR := $(AB_ROOT)/sdk
TARGET := mic_test
BUILD := build
MACHDEP ?= -DESPRESSO -mcpu=750 -meabi -mhard-float
CXXFLAGS := -g -Wall -O2 -ffunction-sections -std=c++20 $(MACHDEP) -I$(WUPS_ROOT)/include -I$(WUT_ROOT)/include \
            -I$(WUMS_ROOT)/include -I$(AB_ROOT)/include -D__WIIU__ -D__WUT__ -D__WUPS__
LDFLAGS := -g $(MACHDEP) $(RPXSPECS) $(WUPSSPECS) -Wl,-Map,$(BUILD)/$(TARGET).map
LIBDIRS := -L$(SDK_DIR) -L$(WUPS_ROOT)/lib -L$(WUT_ROOT)/lib -L$(WUMS_ROOT)/lib
LIBS := -laudiobridge -lwups -lwut

all: $(TARGET).wps

$(BUILD):
	@mkdir -p $@

$(BUILD)/main.o: src/main.cpp | $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(TARGET).elf: $(BUILD)/main.o $(SDK_DIR)/libaudiobridge.a
	$(CXX) $(BUILD)/main.o $(LDFLAGS) $(LIBDIRS) $(LIBS) -o $@

$(SDK_DIR)/libaudiobridge.a:
	$(MAKE) -C $(SDK_DIR)

clean:
	rm -rf $(BUILD) $(TARGET).wps $(TARGET).elf

.PHONY: all clean
