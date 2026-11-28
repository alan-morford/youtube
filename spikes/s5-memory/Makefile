# Two variants: make REQ_MEM=256 (default) or make REQ_MEM=512
REQ_MEM ?= 256
SPIKE   := s5m$(REQ_MEM)
APP_ID  := org.vitayt.spike.s5m$(REQ_MEM)
TITLE   := YT Spike 5 Mem $(REQ_MEM)
SRCS    := main.c
include ../common/spike.mk
