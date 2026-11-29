PS5_PAYLOAD_SDK ?= /opt/ps5-payload-sdk
include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk

CFLAGS := -Wall -Wextra -O2

all:
	$(CC) $(CFLAGS) -o rawaim-probe.elf probe.c

clean:
	rm -f rawaim-probe.elf
