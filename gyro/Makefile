PS5_PAYLOAD_SDK ?= /opt/ps5-payload-sdk
include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk

CFLAGS := -Wall -Wextra -O2

all:
	$(CC) $(CFLAGS) -o ps5-gta6-gyro.elf ps5_gta6_gyro.c -lpthread

clean:
	rm -f ps5-gta6-gyro.elf
