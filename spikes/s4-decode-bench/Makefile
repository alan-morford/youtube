SPIKE   := s4
APP_ID  := org.vitayt.spike.s4
TITLE   := YT Spike 4 Decode
SRCS    := main.c
REQ_MEM := 192
FF      := $(WORK)/build/ffmpeg-install
CPPFLAGS += -I$(FF)/include
LDLIBS  := -L$(FF)/lib -lavformat -lavcodec -lswresample -lavutil
CLIPS   := $(WORK)/downloads/clips
EXTRA_FILES := $(WORK)/build/s4/clips
include ../common/spike.mk

# FFmpeg must be built first (./build-ffmpeg.sh); clips are fetched on demand.
$(BUILD)/obj/main.c.o: | $(FF)/lib/libavcodec.a
$(FF)/lib/libavcodec.a:
	./build-ffmpeg.sh

CLIP_PATHS := 360/Big_Buck_Bunny_360_10s_2MB 720/Big_Buck_Bunny_720_10s_5MB 1080/Big_Buck_Bunny_1080_10s_5MB
ipk: $(BUILD)/clips/.done
$(BUILD)/clips/.done:
	mkdir -p $(BUILD)/clips $(CLIPS)
	for r in $(CLIP_PATHS); do \
	  f=$$(basename $$r).mp4; \
	  [ -s $(CLIPS)/$$f ] || curl -fsSL -o $(CLIPS)/$$f https://test-videos.co.uk/vids/bigbuckbunny/mp4/h264/$$r.mp4; \
	  cp $(CLIPS)/$$f $(BUILD)/clips/; \
	done
	touch $@
