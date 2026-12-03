ifeq ($(origin CC),default)
CC := $(CROSS_COMPILE)gcc
endif
PKG_CONFIG ?= pkg-config
BUILD_DIR ?= build
SOURCES := main.c hw_gpio.c oled_sh1106.c tof_vl53l0x.c camera_v4l2.c mjpeg_avi.c
SOURCES += vision_daemon.c event_recorder.c
OBJECTS := $(SOURCES:%.c=$(BUILD_DIR)/%.o)
DEPS := $(OBJECTS:.o=.d)
PROGRAM := $(BUILD_DIR)/smartvisiond

# Keep target flags supplied by Buildroot or the SDK
cflags := $(CFLAGS) -std=c11 -Wall -Wextra -Wpedantic -Werror -pthread -MMD -MP
cppflags := $(CPPFLAGS) -D_POSIX_C_SOURCE=200809L
packages := libgpiod libjpeg
pkg_cflags := $(shell $(PKG_CONFIG) --cflags $(packages))
pkg_libs := $(shell $(PKG_CONFIG) --libs $(packages))

.PHONY: all check-deps clean
all: $(PROGRAM)

check-deps:
	@$(PKG_CONFIG) --print-errors --exists 'libgpiod >= 2.0' 'libgpiod < 3' libjpeg

$(BUILD_DIR):
	mkdir -p "$@"

$(BUILD_DIR)/%.o: %.c | $(BUILD_DIR) check-deps
	$(CC) $(cppflags) $(pkg_cflags) $(cflags) -c "$<" -o "$@"

$(PROGRAM): $(OBJECTS) | check-deps
	$(CC) $(CFLAGS) $(LDFLAGS) $(OBJECTS) $(pkg_libs) $(LDLIBS) -pthread -o "$@"

clean:
	$(RM) $(OBJECTS) $(DEPS) "$(PROGRAM)"

-include $(DEPS)
