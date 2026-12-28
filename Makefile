# Makefile - QNX SIL precision irrigation (Group Error_505)
#
# Build on the host after loading the QNX SDP environment:
#   Windows : run  C:\Users\<you>\qnx800\qnxsdp-env.bat   (then use the same window)
#   Linux   : source ~/qnx800/qnxsdp-env.sh
# then:  make            (x86_64 virtual target, the default)
#        make ARCH=aarch64le   (Raspberry Pi / ARM target)

ARCH ?= x86_64
ifeq ($(ARCH),aarch64le)
  VARIANT := gcc_ntoaarch64le
else
  VARIANT := gcc_ntox86_64
endif

CC      := qcc -V$(VARIANT)
CFLAGS  := -Wall -O2 -std=gnu11 -Isrc
LDLIBS  := -lm -lsocket

BIN  := sensor_node ipc_security_broker telemetry_genai_client
OBJ_COMMON := build/common.o

all: $(BIN)

build:
	mkdir -p build

build/%.o: src/%.c src/common.h | build
	$(CC) $(CFLAGS) -c $< -o $@

sensor_node: build/sensor_node.o $(OBJ_COMMON)
	$(CC) $^ -o $@ $(LDLIBS)

ipc_security_broker: build/ipc_security_broker.o $(OBJ_COMMON)
	$(CC) $^ -o $@ $(LDLIBS)

telemetry_genai_client: build/telemetry_genai_client.o $(OBJ_COMMON)
	$(CC) $^ -o $@ $(LDLIBS)

clean:
	rm -rf build $(BIN)

.PHONY: all clean
