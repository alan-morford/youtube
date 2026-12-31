# vitayt app: YouTube on TV for the HP TouchPad (webOS 3.x PDK).
#   source ~/webos-yt-work/env.sh && make -C app ipk  -> ~/webos-yt-work/out/com.youtube.touchpad_0.2.0.ipk
# Needs toolchain/setup.sh (sysroot, cross g++, PDK) and spike S3's downloads
# (Evergreen .crx + Starboard headers: spikes/s3-evergreen-load/fetch-evergreen.sh).
ifndef SYSROOT
$(error SYSROOT unset: run toolchain/setup.sh, then 'source ~/webos-yt-work/env.sh')
endif

APP_ID   := com.youtube.touchpad
TITLE    := YouTube
BIN      := vitayt
REQ_MEM  := 400
# The ipk is self-contained: webOS's own glibc (2.5/2.8) is too old for the
# app, so glibc 2.19 (the sysroot's, what we link against) ships inside it, in
# <app folder>/glibc. The binary names that loader as its interpreter and
# carries an old-style RPATH (DT_RPATH, not RUNPATH) to it: glibc also
# searches the main program's DT_RPATH when it dlopens its own modules (the
# DNS resolver, libnss_dns), so those never come from the system's /lib.
CROSS_PREFIX ?= arm-linux-gnueabi-
APP_GLIBC := /media/cryptofs/apps/usr/palm/applications/$(APP_ID)/glibc
GLIBC_LIBS := ld-linux.so.3 libc.so.6 libm.so.6 libpthread.so.0 libdl.so.2 librt.so.1 \
              libresolv.so.2 libnss_dns.so.2 libnss_files.so.2
VERSION  ?= 1.0.4

REPO     := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/..)
SPIKECOM := $(REPO)/spikes/common
BUILD    := $(WORK)/build/app
STAGE    := $(BUILD)/stage
OUT      := $(WORK)/out
SB_SRC   := $(WORK)/downloads/cobalt-sb
EG       := $(WORK)/downloads/evergreen/x
GEN      := $(BUILD)/gen
FONTS    := $(BUILD)/fonts
# static FFmpeg 6.1 (h264/aac/opus, NEON) from spikes/s4-decode-bench/build-ffmpeg.sh
FFMPEG   := $(WORK)/build/ffmpeg-install

SRCS := main.cc config.cc events.cc core.cc resolve.cc elf_loader.cc window_gl.cc input.cc socket.cc \
        media.cc misc.cc extensions.cc player.cc audio_out.cc overlay.cc osk.cc music.cc updater.cc lunacy.cc

CC       := arm-linux-gnueabi-gcc
CXX      := arm-linux-gnueabi-g++
CPPFLAGS += -Isrc -I$(GEN) -I$(SB_SRC) -I$(PDK)/include -I$(PDK)/include/SDL -I$(FFMPEG)/include \
  -D_GNU_SOURCE -D__webos__ -D__STDC_CONSTANT_MACROS \
  -DSTARBOARD -DSB_API_VERSION=15 \
  -DSTARBOARD_CONFIGURATION_INCLUDE='"starboard/evergreen/arm/softfp/configuration_public.h"' \
  -DSB_IS_ARCH_ARM=1 -DSB_IS_32_BIT=1 -DSB_IS_LITTLE_ENDIAN=1 -DSB_SIZE_OF_POINTER=4 \
  -DSB_SIZE_OF_LONG=4 -DSB_SIZE_OF_INT=4 -DSB_SIZE_OF_CHAR=1 -DSB_SIZE_OF_SHORT=2 \
  -DSB_SIZE_OF_LLONG=8 -DSB_SIZE_OF_FLOAT=4 -DSB_SIZE_OF_DOUBLE=8 -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE
# glibc 2.19's math.h still declares int isinf(double)/isnan(double); tell
# GCC 11's libstdc++ (configured for a modern glibc) to use those.
CXXFLAGS += $(ARCH_FLAGS) --sysroot=$(SYSROOT) -O2 -g -Wall -std=gnu++17 -D_GLIBCXX_HAVE_OBSOLETE_ISINF=1 -D_GLIBCXX_HAVE_OBSOLETE_ISNAN=1
CFLAGS   += $(ARCH_FLAGS) --sysroot=$(SYSROOT) -O2 -g -Wall -std=gnu11
LDFLAGS  += $(ARCH_FLAGS) --sysroot=$(SYSROOT) -static-libstdc++ -static-libgcc -pthread \
            -Wl,--dynamic-linker=$(APP_GLIBC)/ld-linux.so.3 -Wl,-rpath,$(APP_GLIBC) -Wl,--disable-new-dtags \
            -Wl,--hash-style=both \
            -L$(PDK)/linklib -Wl,--allow-shlib-undefined \
            -Wl,--export-dynamic-symbol=dlsym  # libSDL's EGL lookups come to us (window_gl.cc)
LDLIBS   := $(FFMPEG)/lib/libavcodec.a $(FFMPEG)/lib/libswresample.a $(FFMPEG)/lib/libavutil.a \
            -lpdl -lSDL -ldl -lrt -lm

OBJS := $(patsubst %,$(BUILD)/obj/%.o,$(SRCS)) $(BUILD)/obj/glibc219_compat.c.o

.PHONY: all ipk check clean
all: ipk

$(GEN)/gles_members.inc: tools/gen_gl_tables.py $(SB_SRC)/starboard/gles.h $(SB_SRC)/starboard/egl.h
	python3 -I tools/gen_gl_tables.py $(SB_SRC)/starboard $(GEN)

$(BUILD)/obj/%.cc.o: src/%.cc $(wildcard src/*.h) $(GEN)/gles_members.inc
	@mkdir -p $(dir $@)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(BUILD)/obj/glibc219_compat.c.o: $(REPO)/toolchain/compat/glibc219_compat.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/$(BIN): $(OBJS)
	$(CXX) $(LDFLAGS) $^ $(LDLIBS) -o $@

# LuneOS's way in (luneos/start.c): linked against its loader, not the bundled one.
$(BUILD)/start-luneos: luneos/start.c
	@mkdir -p $(dir $@)
	$(CC) $(ARCH_FLAGS) --sysroot=$(SYSROOT) -O2 -Wall -std=gnu11 -Wl,--dynamic-linker=/lib/ld-linux.so.3 -Wl,--hash-style=both $< -o $@

$(FONTS)/fonts.xml: tools/stage-fonts.sh
	tools/stage-fonts.sh $(SB_SRC) $(FONTS)

# Fails the build if anything needs a glibc newer than the bundled 2.19.
check: $(BUILD)/$(BIN)
	@v=$$(arm-linux-gnueabi-objdump -T $< | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1); \
	 echo "$(BIN): newest glibc symbol version = $$v (target glibc 2.19)"; \
	 newest=$$(printf '%s\n%s\n' "$${v#GLIBC_}" "2.19" | sort -V | tail -1); \
	 if [ "$$newest" != "2.19" ]; then echo "ERROR: needs $$v > glibc 2.19"; exit 1; fi

ipk: check $(BUILD)/start-luneos $(FONTS)/fonts.xml
	mkdir -p $(STAGE) && find $(STAGE) -mindepth 1 -delete
	cp $(BUILD)/$(BIN) $(STAGE)/$(BIN)
	cp $(BUILD)/start-luneos luneos/pdk.env $(STAGE)/
	cp res/icon.png res/icon-256x256.png $(STAGE)/
	mkdir -p $(STAGE)/licenses && cp $(REPO)/LICENSE $(REPO)/NOTICE $(REPO)/THIRD_PARTY_NOTICES.md $(STAGE)/licenses/ \
	  && cp /usr/share/common-licenses/LGPL-2.1 $(STAGE)/licenses/LGPL-2.1.txt
	mkdir -p $(STAGE)/glibc && for l in $(GLIBC_LIBS); do cp -L $(SYSROOT)/usr/lib/$$l $(STAGE)/glibc/$$l; done
	$(CROSS_PREFIX)strip --strip-debug $(STAGE)/$(BIN) $(STAGE)/start-luneos $(STAGE)/glibc/*
	cp -r $(EG)/lib $(EG)/content $(EG)/manifest.json $(FONTS) $(STAGE)/
	# updater.cc: curl --cacert. A newline after each file: some lack one, and
	# "-----END CERTIFICATE----------BEGIN..." made curl reject the bundle.
	for f in $(EG)/content/ssl/certs/*.0; do cat $$f; echo; done > $(STAGE)/ca-certs.pem
	# audiopolicy: Palm SDL opens the ALSA device named by appinfo's
	# "audiopolicy" (libSDL's SDL_WebOsHookGetAlsaDeviceName), default "flash"
	# -> PulseAudio's pflash sink, which webOS's "Mute Sound" silences.
	# "media" (/etc/asound.conf pcm.media -> pmedia) is the sink the music and
	# video players use: it follows the media volume and ignores Mute Sound.
	printf '%s\n' '{' \
	  '  "id": "$(APP_ID)",' \
	  '  "version": "$(VERSION)",' \
	  '  "vendor": "vitayt",' \
	  '  "type": "pdk",' \
	  '  "main": "$(BIN)",' \
	  '  "title": "$(TITLE)",' \
	  '  "icon": "icon.png",' \
	  '  "splashicon": "icon-256x256.png",' \
	  '  "audiopolicy": "media",' \
	  '  "requiredMemory": $(REQ_MEM)' \
	  '}' > $(STAGE)/appinfo.json
	python3 $(SPIKECOM)/mkipk.py $(STAGE) $(OUT) --exec glibc/ld-linux.so.3 --exec start-luneos
	mv -f $(OUT)/$(APP_ID)_$(VERSION)_all.ipk $(OUT)/$(APP_ID)_$(VERSION).ipk
	@echo $(OUT)/$(APP_ID)_$(VERSION).ipk

clean:
	find $(BUILD) -mindepth 1 -delete
