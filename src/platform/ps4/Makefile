# PS4 build (OpenOrbis toolchain). Usage:
#   export OO_PS4_TOOLCHAIN=/path/to/PS4Toolchain
#   make -C src/platform/ps4            -> builds IV0000-PS2E00001_00-PS2EMULATOR00000.pkg
TITLE       := PS2EMU
VERSION     := 01.11
TITLE_ID    := PSEM00001
CONTENT_ID  := IV0000-PSEM00001_00-PS2EMULATOR00000

TOOLCHAIN   := $(OO_PS4_TOOLCHAIN)
export DOTNET_SYSTEM_GLOBALIZATION_INVARIANT := 1
ROOT        := ../../..
OUT         := $(ROOT)/build-ps4
INTDIR      := $(OUT)/obj

LIBS        := -lc -lkernel -lc++ -lSceUserService -lSceVideoOut -lSceAudioOut -lScePad -lSceSysmodule \
               -lSceNet -lSceSsl -lSceHttp -lSDL2

SRCS        := $(wildcard $(ROOT)/src/common/*.cpp) $(wildcard $(ROOT)/src/core/*.cpp) \
               $(wildcard $(ROOT)/src/core/*/*.cpp) $(wildcard $(ROOT)/src/library/*.cpp) \
               $(wildcard $(ROOT)/src/ui/*.cpp) main_ps4.cpp http_ps4.cpp
OBJS        := $(patsubst %.cpp,$(INTDIR)/%.o,$(notdir $(SRCS)))
vpath %.cpp $(sort $(dir $(SRCS)))

CXXFLAGS    := --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -O2 -std=gnu++17 -march=btver2 \
               -isysroot $(TOOLCHAIN) -isystem $(TOOLCHAIN)/include -isystem $(TOOLCHAIN)/include/c++/v1 \
               -I$(ROOT)/src -I$(ROOT)/third_party -D__PS4__ -DPS2EMU_FONT_DIR='"$(abspath $(ROOT)/third_party/fonts)"' -Wno-unused-command-line-argument -c
LDFLAGS     := -m elf_x86_64 -pie --script $(TOOLCHAIN)/link.x --eh-frame-hdr -L$(TOOLCHAIN)/lib $(LIBS) $(TOOLCHAIN)/lib/crt1.o

UNAME_S     := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
  CXX := /usr/local/opt/llvm/bin/clang++
  LD  := /usr/local/opt/llvm/bin/ld.lld
  CDIR := macos
else
  CXX := clang++
  LD  := ld.lld
  CDIR := linux
endif

all: $(OUT)/$(CONTENT_ID).pkg

$(INTDIR):
	mkdir -p $(INTDIR) $(OUT)/sce_sys/about

$(INTDIR)/%.o: %.cpp | $(INTDIR)
	$(CXX) $(CXXFLAGS) -o $@ $<

$(OUT)/eboot.bin: $(OBJS)
	$(LD) $(OBJS) -o $(OUT)/ps2emu.elf $(LDFLAGS)
	cd $(OUT) && $(TOOLCHAIN)/bin/$(CDIR)/create-fself -in=ps2emu.elf -out=ps2emu.oelf --eboot eboot.bin --paid 0x3800000000000011

$(OUT)/sce_sys/param.sfo: Makefile | $(INTDIR)
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_new $@
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ APP_TYPE --type Integer --maxsize 4 --value 1
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ APP_VER --type Utf8 --maxsize 8 --value '$(VERSION)'
	# ATTRIBUTE 0x800000 (8388608) = "supports NEO mode": the PS4 Pro runs the app with its full
	# CPU/GPU clocks (CPU 2.13 GHz instead of 1.6 GHz) without needing the system Boost Mode setting.
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ ATTRIBUTE --type Integer --maxsize 4 --value 8388608
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ CATEGORY --type Utf8 --maxsize 4 --value 'gd'
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ CONTENT_ID --type Utf8 --maxsize 48 --value '$(CONTENT_ID)'
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ DOWNLOAD_DATA_SIZE --type Integer --maxsize 4 --value 0
	# 0 = any firmware (same as the OpenOrbis samples, which install on every jailbroken firmware)
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ SYSTEM_VER --type Integer --maxsize 4 --value 0
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ TITLE --type Utf8 --maxsize 128 --value '$(TITLE)'
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ TITLE_ID --type Utf8 --maxsize 12 --value '$(TITLE_ID)'
	$(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core sfo_setentry $@ VERSION --type Utf8 --maxsize 8 --value '$(VERSION)'

$(OUT)/sce_sys/icon0.png: sce_sys/icon0.png | $(INTDIR)
	cp $< $@

$(OUT)/sce_sys/about/right.sprx: | $(INTDIR)
	cp $(TOOLCHAIN)/samples/SDL2/sce_sys/about/right.sprx $@

$(OUT)/sce_module/libc.prx: | $(INTDIR)
	mkdir -p $(OUT)/sce_module
	cp $(TOOLCHAIN)/samples/SDL2/sce_module/libc.prx $(TOOLCHAIN)/samples/SDL2/sce_module/libSceFios2.prx $(OUT)/sce_module/

$(OUT)/$(CONTENT_ID).pkg: $(OUT)/eboot.bin $(OUT)/sce_sys/param.sfo $(OUT)/sce_sys/icon0.png $(OUT)/sce_sys/about/right.sprx $(OUT)/sce_module/libc.prx
	cd $(OUT) && $(TOOLCHAIN)/bin/$(CDIR)/create-gp4 -out pkg.gp4 --content-id=$(CONTENT_ID) \
	  --files "eboot.bin sce_sys/about/right.sprx sce_sys/param.sfo sce_sys/icon0.png sce_module/libc.prx sce_module/libSceFios2.prx"
	cd $(OUT) && $(TOOLCHAIN)/bin/$(CDIR)/PkgTool.Core pkg_build pkg.gp4 .

clean:
	rm -rf $(OUT)
