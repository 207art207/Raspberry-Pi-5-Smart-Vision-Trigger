#ifndef OLED_SH1106_H
#define OLED_SH1106_H

#include <stdint.h>

#include "hw_gpio.h"

enum { OLED_PAGES = 8, OLED_WIDTH = 128 };

struct oled {
	int fd;
	struct hw_gpio *gpio;
	uint8_t ram[OLED_PAGES][OLED_WIDTH];
};

struct oled_status {
	enum { OLED_SELFTEST, OLED_DAEMON } mode;
	const char *reason;
	enum vision_state state;
	bool active[INPUT_COUNT];
	unsigned int event_count;
	int tof_result; /* Uses the tof_read_mm return convention */
	double distance_mm;
};

int oled_open(struct oled *oled, struct hw_gpio *hw);
int oled_close(struct oled *oled);
int oled_show_status(struct oled *oled, const struct oled_status *status);

#endif
