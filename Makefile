CC ?= cc
PREFIX ?= $(HOME)/.local/bin
UNAME_S := $(shell uname -s)

COMMON_CFLAGS := -std=c11 -Wall -Wextra -Werror -Isrc -Isrc/probe

# -O2 measured as fast as -O3 for this workload (render-bound, no hot
# numeric loops) with a ~28% smaller binary; -O3 only unrolls formatting.
# No unwind tables: nothing throws/unwinds (atexit + signal flags restore
# the terminal); this trades crash-report backtraces for size.
OPT_COMMON := -O2 -ffunction-sections -fdata-sections -fno-common \
	-fno-unwind-tables -fno-asynchronous-unwind-tables

ifeq ($(UNAME_S),Darwin)
  HOST_MACOS_MAJOR := $(shell sw_vers -productVersion 2>/dev/null | cut -d. -f1)
  MACOSX_DEPLOYMENT_TARGET ?= $(if $(HOST_MACOS_MAJOR),$(HOST_MACOS_MAJOR),15).0
  PLATFORM_CFLAGS := -mmacosx-version-min=$(MACOSX_DEPLOYMENT_TARGET)
  PLATFORM_LDFLAGS := -mmacosx-version-min=$(MACOSX_DEPLOYMENT_TARGET) -framework IOKit -framework CoreFoundation -framework SystemConfiguration
  # Tune for the build machine's chip only when it is an M4 (the target
  # Mac mini); CI runners on older chips keep the generic arm64 baseline
  # so their smoke test can still execute the binary.
  HOST_CPU_BRAND := $(shell sysctl -n machdep.cpu.brand_string 2>/dev/null)
  ifneq (,$(findstring M4,$(HOST_CPU_BRAND)))
    PLATFORM_CFLAGS += -mcpu=apple-m4
  endif
  OPT_CFLAGS := $(OPT_COMMON) -flto
  OPT_LDFLAGS := -flto -Wl,-dead_strip -Wl,-S
else
  PLATFORM_CFLAGS := -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE
  PLATFORM_LDFLAGS := -lm
  OPT_CFLAGS := $(OPT_COMMON) -flto=auto
  OPT_LDFLAGS := -flto=auto -Wl,--gc-sections -Wl,-s
endif

HDRS := \
	src/cli.h \
	src/snapshot.h \
	src/strbuf.h \
	src/tui.h \
	src/probe/counter.h \
	src/probe/sampler.h \
	src/probe/sampler_internal.h \
	src/probe/term.h

LIB_SRCS := \
	src/probe/counter.c \
	src/probe/sampler_common.c \
	src/probe/sampler_cpu_mem.c \
	src/probe/sampler_net.c \
	src/probe/sampler_disk.c \
	src/probe/sampler_gpu.c \
	src/probe/sampler_thermal.c \
	src/probe/term.c \
	src/cli.c \
	src/snapshot.c \
	src/tui.c

APP_SRCS := $(LIB_SRCS) src/main.c

.PHONY: all test install uninstall clean

all: build/m4-monitor

build/m4-monitor: $(APP_SRCS) $(HDRS)
	@mkdir -p build
	$(CC) $(COMMON_CFLAGS) $(PLATFORM_CFLAGS) $(OPT_CFLAGS) $(APP_SRCS) $(PLATFORM_LDFLAGS) $(OPT_LDFLAGS) -o $@

test: $(LIB_SRCS) $(HDRS) test/counter_test.c test/monitor_test.c
	@mkdir -p build
	$(CC) $(COMMON_CFLAGS) $(PLATFORM_CFLAGS) -O1 -g -fsanitize=address,undefined \
		test/counter_test.c src/probe/counter.c -o build/counter_test
	./build/counter_test
	$(CC) $(COMMON_CFLAGS) $(PLATFORM_CFLAGS) -O1 -g -fsanitize=address,undefined \
		test/monitor_test.c $(LIB_SRCS) $(PLATFORM_LDFLAGS) -o build/monitor_test
	./build/monitor_test

install: build/m4-monitor
	@mkdir -p "$(PREFIX)"
	@cp build/m4-monitor "$(PREFIX)/.m4-monitor.tmp.$$$$" && \
		chmod 755 "$(PREFIX)/.m4-monitor.tmp.$$$$" && \
		mv -f "$(PREFIX)/.m4-monitor.tmp.$$$$" "$(PREFIX)/m4-monitor"
	@echo "Installed $(PREFIX)/m4-monitor"

uninstall:
	@rm -f "$(PREFIX)/m4-monitor" && echo "Removed $(PREFIX)/m4-monitor"

clean:
	rm -rf build
