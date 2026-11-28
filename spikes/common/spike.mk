# Shared build rules for TouchPad spikes. A spike Makefile sets:
#   SPIKE      short name (s1, s2, ...)        -> log /media/internal/ytspike-$(SPIKE).log
#   APP_ID     webOS app id
#   TITLE      launcher title
#   SRCS       C/C++ sources (.c, .cc, .cpp)
#   USE_PDK    1 to compile/link against SDL/PDL/GLES/EGL
#   EXTRA_FILES files/dirs copied into the app dir (optional)
#   REQ_MEM    appinfo requiredMemory in MB (default 128)
# and then: include ../common/spike.mk
#
# GLIBC_MODE=nizovn (default): run on nizovn's glibc 2.19 (com.nizovn.glibc,
#   mounted into the jail by com.nizovn.qt5sdk via the "qt5sdk" appinfo key).
# GLIBC_MODE=system: run on the stock webOS glibc 2.5 (no extra packages).
#   Only possible for code that needs no symbol newer than GLIBC_2.5; the app
#   id and log name get a "sys" suffix so both variants can be installed.
#
# Requires: source ~/webos-yt-work/env.sh (run toolchain/setup.sh once).

ifndef SYSROOT
$(error SYSROOT unset: run toolchain/setup.sh, then 'source ~/webos-yt-work/env.sh')
endif

GLIBC_MODE ?= nizovn
ifeq ($(GLIBC_MODE),system)
SPIKE      := $(SPIKE)sys
APP_ID     := $(APP_ID)sys
TITLE      := $(TITLE) sys
MAX_GLIBC  := 2.5
QT5SDK_KEY :=
LINK_GLIBC :=
else
MAX_GLIBC  := 2.19
QT5SDK_KEY := ,'  "qt5sdk": {}'
LINK_GLIBC := -Wl,--dynamic-linker=$(NIZOVN_GLIBC)/ld.so -Wl,-rpath,$(NIZOVN_GLIBC)
endif

COMMON   := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
REPO     := $(abspath $(COMMON)/../..)
BUILD    := $(WORK)/build/$(SPIKE)
STAGE    := $(BUILD)/stage
OUT      := $(WORK)/out
REQ_MEM  ?= 128
VERSION  ?= 0.1.$(shell date +%s | cut -c5-)
BIN      := ytspike-$(SPIKE)

CC       := arm-linux-gnueabi-gcc
CXX      := arm-linux-gnueabi-g++
CPPFLAGS += -I$(COMMON) -D_GNU_SOURCE -D__webos__ -DSPIKE_NAME='"$(SPIKE)"' -DSPIKE_REQ_MEM=$(REQ_MEM)
CFLAGS   += $(ARCH_FLAGS) --sysroot=$(SYSROOT) -O2 -g -Wall -std=gnu11
CXXFLAGS += $(ARCH_FLAGS) --sysroot=$(SYSROOT) -O2 -g -Wall -std=gnu++17
LDFLAGS  += $(ARCH_FLAGS) --sysroot=$(SYSROOT) -static-libstdc++ -static-libgcc -pthread \
            $(LINK_GLIBC) -Wl,--hash-style=both
LDLIBS   += -ldl -lrt -lm

ifeq ($(USE_PDK),1)
CPPFLAGS += -I$(PDK)/include -I$(PDK)/include/SDL -I$(PDK)/egl/include
LDFLAGS  += -L$(PDK)/linklib -Wl,--allow-shlib-undefined
LDLIBS   := -lpdl -lSDL -lGLESv2 $(LDLIBS)
endif

OBJS := $(patsubst %,$(BUILD)/obj/%.o,$(SRCS)) $(BUILD)/obj/glibc219_compat.c.o

.PHONY: all ipk clean check qemu
all: ipk

$(BUILD)/obj/%.c.o: %.c $(COMMON)/spike.h
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(BUILD)/obj/%.cpp.o: %.cpp $(COMMON)/spike.h
	@mkdir -p $(dir $@)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(BUILD)/obj/%.cc.o: %.cc $(COMMON)/spike.h $(wildcard *.h)
	@mkdir -p $(dir $@)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(BUILD)/obj/glibc219_compat.c.o: $(REPO)/toolchain/compat/glibc219_compat.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/$(BIN): $(OBJS)
	$(CXX) $(LDFLAGS) $^ $(LDLIBS) -o $@

# Fails the build if anything needs a glibc newer than the target's.
check: $(BUILD)/$(BIN)
	@v=$$(arm-linux-gnueabi-objdump -T $< | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1); \
	 echo "$(BIN): newest glibc symbol version = $$v (target glibc $(MAX_GLIBC))"; \
	 newest=$$(printf '%s\n%s\n' "$${v#GLIBC_}" "$(MAX_GLIBC)" | sort -V | tail -1); \
	 if [ "$$newest" != "$(MAX_GLIBC)" ]; then echo "ERROR: $(BIN) needs $$v > glibc $(MAX_GLIBC)"; exit 1; fi

ipk: check
	mkdir -p $(STAGE) && find $(STAGE) -mindepth 1 -delete
	cp $(BUILD)/$(BIN) $(STAGE)/$(BIN)
	python3 $(COMMON)/mkicon.py $(STAGE)/icon.png $(shell echo $(SPIKE) | sed -E "s/^s([0-9]+).*/\1/")
	$(foreach f,$(EXTRA_FILES),cp -r $(f) $(STAGE)/;)
	printf '%s\n' '{' \
	  '  "id": "$(APP_ID)",' \
	  '  "version": "$(VERSION)",' \
	  '  "vendor": "vitayt feasibility",' \
	  '  "type": "pdk",' \
	  '  "main": "$(BIN)",' \
	  '  "title": "$(TITLE)",' \
	  '  "icon": "icon.png",' \
	  '  "requiredMemory": $(REQ_MEM)' $(QT5SDK_KEY) \
	  '}' > $(STAGE)/appinfo.json
	python3 $(COMMON)/mkipk.py $(STAGE) $(OUT) $(foreach e,$(EXTRA_EXECS),--exec $(e))

# Run on the host under qemu-arm against the device's glibc 2.19 (no SDL/GL).
qemu: $(BUILD)/$(BIN)
	mkdir -p $(BUILD)/qemu-log
	cd $(BUILD) && YTSPIKE_LOGDIR=$(BUILD)/qemu-log $(QEMU) ./$(BIN) $(QEMU_ARGS); \
	  echo "exit=$$?"; cat $(BUILD)/qemu-log/ytspike-$(SPIKE).log

clean:
	find $(BUILD) -mindepth 1 -delete
