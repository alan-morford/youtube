SPIKE   := s3
APP_ID  := org.vitayt.spike.s3
TITLE   := YT Spike 3 Evergreen
SRCS    := main.cc elf_loader.cc starboard_core.cc stubs.cc
REQ_MEM := 400

# Cobalt 25.lts.60 Starboard headers + the SABI defines of Evergreen arm-softfp
SB_SRC  := $(WORK)/downloads/cobalt-sb
CPPFLAGS += -I$(SB_SRC) -DSTARBOARD -DSB_API_VERSION=15 \
  -DSTARBOARD_CONFIGURATION_INCLUDE='"starboard/evergreen/arm/softfp/configuration_public.h"' \
  -DSB_IS_ARCH_ARM=1 -DSB_IS_32_BIT=1 -DSB_IS_LITTLE_ENDIAN=1 -DSB_SIZE_OF_POINTER=4 \
  -DSB_SIZE_OF_LONG=4 -DSB_SIZE_OF_INT=4 -DSB_SIZE_OF_CHAR=1 -DSB_SIZE_OF_SHORT=2 \
  -DSB_SIZE_OF_LLONG=8 -DSB_SIZE_OF_FLOAT=4 -DSB_SIZE_OF_DOUBLE=8 -D_FILE_OFFSET_BITS=64 -D_LARGEFILE64_SOURCE

# Google's prebuilt runtime, fetched by ./fetch-evergreen.sh (not committed).
EG      := $(WORK)/downloads/evergreen/x
EXTRA_FILES := $(EG)/lib $(EG)/content $(EG)/manifest.json
include ../common/spike.mk

$(BUILD)/obj/main.cc.o $(BUILD)/obj/stubs.cc.o $(BUILD)/obj/starboard_core.cc.o: | $(SB_SRC)/starboard/event.h
$(SB_SRC)/starboard/event.h $(EG)/lib/libcobalt.so:
	./fetch-evergreen.sh
ipk: $(EG)/lib/libcobalt.so

# qemu: run the real Evergreen binary on the host against glibc 2.19
qemu-s3: $(BUILD)/$(BIN)
	mkdir -p $(BUILD)/qemu-log $(BUILD)/qemu-data
	cd $(BUILD) && YTSPIKE_LOGDIR=$(BUILD)/qemu-log S3_LIB=$(EG)/lib/libcobalt.so S3_CONTENT=$(EG)/content \
	  S3_DATADIR=$(BUILD)/qemu-data S3_SECONDS=$${S3_SECONDS:-30} $(QEMU) ./$(BIN); \
	  echo "exit=$$?"
