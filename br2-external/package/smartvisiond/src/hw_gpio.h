#ifndef HW_GPIO_H
#define HW_GPIO_H

#include <stdbool.h>
#include <stdint.h>

struct gpiod_chip;
struct gpiod_line_request;
struct gpiod_edge_event_buffer;

enum vision_state { VISION_DISARMED, VISION_ARMED, VISION_RECORDING, VISION_OFF };
enum hw_input { INPUT_ARM, INPUT_MANUAL, INPUT_PIR, INPUT_COUNT };

struct hw_gpio {
	struct gpiod_chip *chip;
	struct gpiod_line_request *outputs;
	struct gpiod_line_request *inputs;
	struct gpiod_edge_event_buffer *buffer;
};

struct hw_event {
	enum hw_input input;
	bool active; /* Button pressed or PIR high */
	uint64_t timestamp_ns;
};

enum { HW_EVENT_BATCH = 16 };

int hw_gpio_open(struct hw_gpio *hw);
int hw_gpio_close(struct hw_gpio *hw);
int hw_gpio_leds(struct hw_gpio *hw, enum vision_state state);
int hw_gpio_dc(struct hw_gpio *hw, bool data);
int hw_gpio_reset(struct hw_gpio *hw, bool released);
const char *vision_state_name(enum vision_state state);
int hw_gpio_inputs(struct hw_gpio *hw, bool active[INPUT_COUNT]);
int hw_gpio_fd(struct hw_gpio *hw); /* Borrowed, owned by the input request */
/* Call after POLLIN. Returns the number of events or -1 with errno */
int hw_gpio_read_events(struct hw_gpio *hw, struct hw_event events[HW_EVENT_BATCH]);

#endif
