# SPDX-License-Identifier: MIT
# dotnet-hello NRO. Build inside the ounce-devkit Docker image via ../tools/build-host.sh.
#---------------------------------------------------------------------------------
.SUFFIXES:
ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=<path to>/devkitpro")
endif

TOPDIR ?= $(CURDIR)
include $(DEVKITPRO)/libounce/switch2_rules

# Checkout of ounce-the-spire-2 (tools/setup.sh puts it here) and its CoreCLR build.
STS2      ?= $(TOPDIR)/../work/sts2
CORECLR   ?= $(STS2)/build/coreclr-switch2

# APP=monogame builds dotnet-monogame, the MonoGame (stage 2) host: the same host plus
# source-mg, with SDL2, OpenAL Soft (devkitPro's Switch portlibs) and OunceVK's EGL/GL.
APP         ?= hello
# APP=stardew builds stardew, the Stardew Valley host (stage 3): the MonoGame host with the
# launcher assembly StardewLauncher.dll and the game in sdmc:/switch/stardew.
MG_LIBS     := -lopenal -lSDL2 -lEGL -lglapi -ldrm_nouveau -llz4
ifeq ($(APP),monogame)
TARGET      := dotnet-monogame
BUILD       := build-monogame
SOURCES     := source source-mg
DEFINES     := -DHOST_APP_MONOGAME
APP_LIBS    := $(MG_LIBS)
else ifeq ($(APP),stardew)
TARGET      := stardew
BUILD       := build-stardew
SOURCES     := source source-mg
DEFINES     := -DHOST_APP_MONOGAME -DHOST_APP_STARDEW
APP_LIBS    := $(MG_LIBS) -ljpeg
APP_TITLE   := stardew-switch2
# splash_sound.c, big_alloc.c's malloc for big blocks and getrlimit, and stat_cache.c
APP_LDFLAGS := -Wl,--wrap=SDL_OpenAudioDevice \
               -Wl,--wrap=malloc -Wl,--wrap=free -Wl,--wrap=realloc \
               -Wl,--wrap=malloc_usable_size -Wl,--wrap=heapGetFreeSize -Wl,--wrap=getrlimit \
               -Wl,--wrap=mmap -Wl,--wrap=munmap \
               -Wl,--wrap=stat -Wl,--wrap=lstat -Wl,--wrap=open -Wl,--wrap=unlink \
               -Wl,--wrap=rename -Wl,--wrap=mkdir -Wl,--wrap=rmdir \
               -Wl,--wrap=read -Wl,--wrap=lseek -Wl,--wrap=fstat -Wl,--wrap=close -Wl,--wrap=dup
else
TARGET      := dotnet-hello
BUILD       := build
SOURCES     := source
APP_LIBS    :=
endif
DATA        :=
INCLUDES    := include
APP_TITLE   ?= $(TARGET)
APP_AUTHOR  := DylanStrine
APP_VERSION := 0.1.0

ARCH     := -mcpu=cortex-a78c+crypto -mtp=soft -fPIE

CFLAGS   := -g -Wall -O2 -ffunction-sections -fdata-sections $(ARCH) $(DEFINES)
CFLAGS   += $(INCLUDE) -D__SWITCH__ -D__SWITCH2__ \
            -I$(STS2)/runtime/switch2 \
            -I$(STS2)/runtime/switch2/include \
            -I$(CORECLR)/libs-native/Common \
            -I$(STS2)/work/dotnet-runtime/src/native
CXXFLAGS := $(CFLAGS) -std=gnu++17

ASFLAGS  := -g $(ARCH)
LDFLAGS   = -specs=$(DEVKITPRO)/libounce/switch.specs -g $(ARCH) \
            -Wl,--gc-sections -Wl,--eh-frame-hdr -Wl,-Map,$(notdir $*.map) \
            -Wl,--wrap=__cxa_throw -Wl,--wrap=exit -Wl,--wrap=_exit -Wl,--wrap=threadCreate \
            -Wl,--wrap=switch2_coreclr_tls_slot $(APP_LDFLAGS)

# CoreCLR and the native parts of the BCL, linked statically (same set as the STS2 port's
# platform/switch2/detect.py), in a group because they reference each other.
CORECLR_LIBS := \
    $(CORECLR)/dlls/mscoree/coreclr/libcoreclr_static.a \
    $(CORECLR)/pal/src/libcoreclrpal.a \
    $(CORECLR)/nativeresources/libnativeresourcestring.a \
    $(CORECLR)/minipal/Unix/libcoreclrminipal.a \
    $(CORECLR)/gc/unix/libgc_pal.a \
    $(CORECLR)/libs-native/System.Globalization.Native/libSystem.Globalization.Native.a \
    $(CORECLR)/libs-native/System.IO.Compression.Native/libSystem.IO.Compression.Native.a \
    $(CORECLR)/pal/src/eventprovider/dummyprovider/libeventprovider.a \
    $(CORECLR)/palrt/libpalrt.a

LIBS    := -Wl,--start-group $(CORECLR_LIBS) -Wl,--end-group $(APP_LIBS) -lkaihen -lnx -lpng16 -lz -lm -lstdc++
LIBDIRS := $(PORTLIBS) $(LIBNX)

#---------------------------------------------------------------------------------
# Standard libnx/libounce template below.
#---------------------------------------------------------------------------------
ifneq ($(BUILD),$(notdir $(CURDIR)))

export OUTPUT  := $(CURDIR)/$(TARGET)
export TOPDIR  := $(CURDIR)
export VPATH   := $(foreach dir,$(SOURCES),$(CURDIR)/$(dir)) $(foreach dir,$(DATA),$(CURDIR)/$(dir))
export DEPSDIR := $(CURDIR)/$(BUILD)

CFILES   := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
CPPFILES := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp)))
SFILES   := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.s)))

export LD := $(CXX)
export OFILES_SRC := $(CPPFILES:.cpp=.o) $(CFILES:.c=.o) $(SFILES:.s=.o)
export OFILES     := $(OFILES_SRC)
export INCLUDE    := $(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) \
                     $(foreach dir,$(LIBDIRS),-I$(dir)/include) -I$(CURDIR)/$(BUILD)
export LIBPATHS   := $(foreach dir,$(LIBDIRS),-L$(dir)/lib)

export APP_JSON := $(TOPDIR)/$(TARGET).json
export BUILD_EXEFS_SRC := $(TOPDIR)/exefs
export NROFLAGS += --nacp=$(CURDIR)/$(TARGET).nacp
ifeq ($(strip $(NO_ICON)),)
  # The icon (256x256 JPEG): icons/<target>-game.jpg (tools/game_icon.sh makes it from your game
  # install), else your own icons/<target>.jpg, else libnx's default.
  icons := $(wildcard $(TOPDIR)/icons/$(TARGET)-game.jpg) $(wildcard $(TOPDIR)/icons/$(TARGET).jpg) $(wildcard $(LIBNX)/default_icon.jpg)
  ifneq (,$(icons))
    export APP_ICON := $(firstword $(icons))
    export NROFLAGS += --icon=$(APP_ICON)
  endif
endif

.PHONY: $(BUILD) clean all
all: $(BUILD)

$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

clean:
	@rm -fr $(BUILD) $(TARGET).nro $(TARGET).nacp $(TARGET).elf

else
.PHONY: all
DEPENDS := $(OFILES:.o=.d)

all: $(OUTPUT).nro
$(OUTPUT).nro: $(OUTPUT).elf $(OUTPUT).nacp
# Relink whenever CoreCLR is rebuilt (make coreclr), not only when our own sources change.
$(OUTPUT).elf: $(OFILES) $(CORECLR_LIBS)

-include $(DEPENDS)
endif
