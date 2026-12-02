ifeq ($(origin CC),default)
CC := $(CROSS_COMPILE)gcc
endif
PKG_CONFIG ?= pkg-config
BUILD_DIR ?= build
SOURCES := main.c hw_gpio.c oled_sh1106.c tof_vl53l0x.c
OBJECTS := $(SOURCES:%.c=$(BUILD_DIR)/%.o)
DEPS := $(OBJECTS:.o=.d)
PROGRAM := $(BUILD_DIR)/smartvisiond

# Keep the toolchain flags supplied on the Buildroot make command line
cflags := $(CFLAGS) -std=c11 -Wall -Wextra -Wpedantic -MMD -MP
cppflags := $(CPPFLAGS) -D_POSIX_C_SOURCE=200809L
gpiod_cflags := $(shell $(PKG_CONFIG) --cflags libgpiod)
gpiod_libs := $(shell $(PKG_CONFIG) --libs libgpiod)

.PHONY: all check-gpiod clean
all: $(PROGRAM)

check-gpiod:
	@$(PKG_CONFIG) --print-errors --exists 'libgpiod >= 2.0' 'libgpiod < 3'

$(BUILD_DIR):
	mkdir -p "$@"

$(BUILD_DIR)/%.o: %.c | $(BUILD_DIR) check-gpiod
	$(CC) $(cppflags) $(gpiod_cflags) $(cflags) -c "$<" -o "$@"

$(PROGRAM): $(OBJECTS) | check-gpiod
	$(CC) $(CFLAGS) $(LDFLAGS) $(OBJECTS) $(gpiod_libs) $(LDLIBS) -o "$@"

clean:
	$(RM) $(OBJECTS) $(DEPS) "$(PROGRAM)"

-include $(DEPS)
