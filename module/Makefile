# AudioBridge WUMS module -> homebrew_audiobridge.wms
#
# Build:  make            (needs devkitPPC, wut, wums; see ../BUILDING.md)
# Output: homebrew_audiobridge.wms  ->  sd:/wiiu/environments/aroma/modules/
#
# NOTE (see docs/VERIFICATION.md): written from the documented conventions of Aroma's own modules, but never run
# through a real devkitPro install by the author. The flags marked VERIFY are the ones to compare with a module
# that is known to build (e.g. wiiu-env/NotificationModule's Makefile) if the link step fails.
.SUFFIXES:
ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=/opt/devkitpro")
endif
ifeq ($(strip $(DEVKITPPC)),)
export DEVKITPPC := $(DEVKITPRO)/devkitPPC
endif

# wums_rules (installed with WUMS) provides WUMSSPECS (the linker script + specs) and the "%.wms: %.elf" conversion
# rule, and itself includes wut_rules (RPXSPECS, STRIP, ...). Verified against an installed wums_rules.
include $(DEVKITPRO)/wums/share/wums_rules
WUT_ROOT  := $(DEVKITPRO)/wut
WUMS_ROOT := $(DEVKITPRO)/wums
CC  := $(DEVKITPPC)/bin/powerpc-eabi-gcc
CXX := $(DEVKITPPC)/bin/powerpc-eabi-g++

TARGET  := homebrew_audiobridge
BUILD   := build
SOURCES := src ../core/ab_core.cpp
CPPSRC  := src/main.cpp src/ax_output.cpp src/mic_backend.cpp ../core/ab_core.cpp
OBJS    := $(addprefix $(BUILD)/,$(notdir $(CPPSRC:.cpp=.o)))
VPATH   := src ../core

MACHDEP ?= -DESPRESSO -mcpu=750 -meabi -mhard-float
INCLUDE := -I$(WUT_ROOT)/include -I$(WUMS_ROOT)/include -I$(DEVKITPRO)/portlibs/wiiu/include -I../include -I../core
CXXFLAGS := -g -Wall -Wextra -O2 -ffunction-sections -fno-exceptions -fno-rtti -std=c++17 $(MACHDEP) $(INCLUDE) \
            -D__WIIU__ -D__WUT__ -D__WUMS__
LDFLAGS  := -g $(MACHDEP) $(RPXSPECS) -Wl,-Map,$(BUILD)/$(TARGET).map $(WUMSSPECS)
LIBDIRS  := -L$(WUT_ROOT)/lib -L$(WUMS_ROOT)/lib
LIBS     := -lwums -lwut

all: $(TARGET).wms

# link to an .elf; the %.wms rule from wums_rules turns it into the module
$(TARGET).elf: $(OBJS)
	$(CXX) $(OBJS) $(LDFLAGS) $(LIBDIRS) $(LIBS) -o $@

$(BUILD):
	@mkdir -p $@

$(BUILD)/%.o: %.cpp | $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@

clean:
	rm -rf $(BUILD) $(TARGET).wms $(TARGET).elf

.PHONY: all clean
