# =============================================================================
#  QNX Zonal Gateway - top-level Makefile
#
#  Cross-compiles every component in src/ for QNX 8.0 using qcc.
#
#  Usage:
#    make                      # debug build for x86_64 (QEMU target)
#    make BUILD=release        # optimised build
#    make ARCH=aarch64le       # Raspberry Pi 5 / other ARM64 targets
#    make clean
#
#  Output layout:  build/<arch>-<build>/bin/<app>
# =============================================================================

ARCH  ?= x86_64
BUILD ?= debug

ifndef QNX_HOST
  $(error QNX_HOST is not set - run:  source ~/qnx800/qnxsdp-env.sh)
endif

# --- Toolchain selection (qcc "variant" = compiler + target architecture) ----
ifeq ($(ARCH),x86_64)
  QCC_VARIANT := gcc_ntox86_64
else ifeq ($(ARCH),aarch64le)
  QCC_VARIANT := gcc_ntoaarch64le
else
  $(error Unsupported ARCH=$(ARCH). Use x86_64 or aarch64le)
endif

CC  := qcc -V$(QCC_VARIANT)
OUT := build/$(ARCH)-$(BUILD)

# --- Flags -------------------------------------------------------------------
CFLAGS := -std=gnu11 -Wall -Wextra -Wshadow -Wpointer-arith -Wstrict-prototypes \
          -Isrc/common/include

ifeq ($(BUILD),debug)
  CFLAGS += -O0 -g3
else ifeq ($(BUILD),release)
  CFLAGS += -O2 -g -DNDEBUG
else
  $(error Unsupported BUILD=$(BUILD). Use debug or release)
endif

LDFLAGS :=
LDLIBS  :=

# --- Components --------------------------------------------------------------
# Every directory listed here is src/<name>/*.c -> $(OUT)/bin/<name>.
# Per-app extra libraries can be given as <name>_LDLIBS := -lfoo
APPS := zgw-info devc-vcan zgw-candump zgw-cansend zgw-gateway zgw-ids zgw-comfort \
        zgw-telemetry zgw-watchdog zgw-load zgw-ctl zgw-hmi-bridge zgw-cluster

# Network sockets live in libsocket on QNX.
devc-vcan_LDLIBS     := -lsocket
zgw-telemetry_LDLIBS := -lsocket
zgw-hmi-bridge_LDLIBS := -lsocket -lm
zgw-cluster_LDLIBS   := -lsocket

# Code in src/common/*.c is linked into every app.
COMMON_SRCS := $(wildcard src/common/*.c)
COMMON_OBJS := $(patsubst src/%.c,$(OUT)/obj/%.o,$(COMMON_SRCS))

# --- Rules -------------------------------------------------------------------
# `make` with no target builds the first rule it sees; the template below defines
# rules, so pin the default explicitly.
.DEFAULT_GOAL := all

define APP_template
$(1)_SRCS := $$(wildcard src/$(1)/*.c)
$(1)_OBJS := $$(patsubst src/%.c,$(OUT)/obj/%.o,$$($(1)_SRCS))
$(OUT)/bin/$(1): $$($(1)_OBJS) $$(COMMON_OBJS)
	@mkdir -p $$(@D)
	@echo "  LD    $$@"
	@$$(CC) $$(LDFLAGS) -o $$@ $$^ $$(LDLIBS) $$($(1)_LDLIBS)
ALL_BINS += $(OUT)/bin/$(1)
ALL_OBJS += $$($(1)_OBJS)
endef
ALL_OBJS += $(COMMON_OBJS)
$(foreach app,$(APPS),$(eval $(call APP_template,$(app))))

.PHONY: all clean print-%
all: $(ALL_BINS)

# qcc forwards -Wc,<opts> to the compiler; this produces .d dependency files
# so that editing a header rebuilds every object that includes it.
$(OUT)/obj/%.o: src/%.c
	@mkdir -p $(@D)
	@echo "  CC    $<"
	@$(CC) $(CFLAGS) -Wc,-MMD,-MP,-MF,$(@:.o=.d),-MT,$@ -c $< -o $@

clean:
	rm -rf build

# Debug helper:  make print-CFLAGS
print-%:
	@echo '$*=$($*)'

-include $(ALL_OBJS:.o=.d)
