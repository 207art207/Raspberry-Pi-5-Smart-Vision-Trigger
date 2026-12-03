#ifndef VISION_DAEMON_H
#define VISION_DAEMON_H

#include <signal.h>
#include <stdbool.h>

struct hw_gpio;
struct oled;
struct tof_sensor;

int vision_daemon_run(struct hw_gpio *hw, struct oled *oled, const struct tof_sensor *tof,
		      const char *dir, bool rotate, const volatile sig_atomic_t *startup_stop);

#endif
