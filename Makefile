CC ?= cc
UNAME_S := $(shell uname -s)

COMMON_CFLAGS := -std=c11 -Wall -Wextra -Werror -Isrc -Icsource
OPT_CFLAGS := -O3 -flto

ifeq ($(UNAME_S),Darwin)
  HOST_MACOS_MAJOR := $(shell sw_vers -productVersion 2>/dev/null | cut -d. -f1)
  MACOSX_DEPLOYMENT_TARGET ?= $(if $(HOST_MACOS_MAJOR),$(HOST_MACOS_MAJOR),15).0
  PLATFORM_CFLAGS := -mmacosx-version-min=$(MACOSX_DEPLOYMENT_TARGET)
  PLATFORM_LDFLAGS := -mmacosx-version-min=$(MACOSX_DEPLOYMENT_TARGET) -framework IOKit -framework CoreFoundation -framework SystemConfiguration
  OPT_LDFLAGS := -flto -Wl,-dead_strip
else
  PLATFORM_CFLAGS := -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE
  PLATFORM_LDFLAGS := -lm
  OPT_CFLAGS += -ffunction-sections -fdata-sections
  OPT_LDFLAGS := -flto -Wl,--gc-sections
endif

LIB_SRCS := \
	csource/counter.c \
	csource/sampler_common.c \
	csource/sampler_cpu_mem.c \
	csource/sampler_net.c \
	csource/sampler_disk.c \
	csource/sampler_gpu.c \
	csource/sampler_thermal.c \
	csource/term.c \
	src/cli.c \
	src/snapshot.c \
	src/tui.c

APP_SRCS := $(LIB_SRCS) src/main.c

.PHONY: all test clean

all: build/m4-monitor

build/m4-monitor: $(APP_SRCS)
	@mkdir -p build
	$(CC) $(COMMON_CFLAGS) $(PLATFORM_CFLAGS) $(OPT_CFLAGS) $(APP_SRCS) $(PLATFORM_LDFLAGS) $(OPT_LDFLAGS) -o $@

test:
	@mkdir -p build
	$(CC) $(COMMON_CFLAGS) $(PLATFORM_CFLAGS) -O1 -g -fsanitize=address,undefined \
		test/counter_test.c csource/counter.c -o build/counter_test
	./build/counter_test
	$(CC) $(COMMON_CFLAGS) $(PLATFORM_CFLAGS) -O1 -g -fsanitize=address,undefined \
		test/monitor_test.c $(LIB_SRCS) $(PLATFORM_LDFLAGS) -o build/monitor_test
	./build/monitor_test

clean:
	rm -rf build
