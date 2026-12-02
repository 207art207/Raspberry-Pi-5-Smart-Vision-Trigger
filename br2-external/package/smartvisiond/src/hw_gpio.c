#include "hw_gpio.h"

#include <errno.h>
#include <glob.h>
#include <gpiod.h>
#include <stddef.h>
#include <string.h>

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

enum { GPIO_DC = 25, GPIO_RES = 24, LED_COUNT = 3 };
/* The first LED_COUNT offsets are ordered blue, green, red */
static const unsigned int outputs[] = { 27, 22, 23, GPIO_DC, GPIO_RES };
static const unsigned int inputs[INPUT_COUNT] = {
	[INPUT_ARM] = 5,
	[INPUT_MANUAL] = 6,
	[INPUT_PIR] = 17,
};

static struct gpiod_chip *open_rp1(void)
{
	glob_t paths = { 0 };
	struct gpiod_chip *chip = NULL;
	int error = ENODEV;
	int ret = glob("/dev/gpiochip*", 0, NULL, &paths);

	if (ret != 0 && ret != GLOB_NOMATCH)
		error = ret == GLOB_NOSPACE ? ENOMEM : EIO;
	for (size_t i = 0; ret == 0 && i < paths.gl_pathc; i++) {
		struct gpiod_chip_info *info;
		const char *label;
		bool match = false;

		chip = gpiod_chip_open(paths.gl_pathv[i]);
		if (!chip) {
			error = errno;
			continue;
		}
		info = gpiod_chip_get_info(chip);
		if (info) {
			label = gpiod_chip_info_get_label(info);
			match = label && strcmp(label, "pinctrl-rp1") == 0;
			gpiod_chip_info_free(info);
		} else {
			error = errno;
		}
		if (match)
			break;
		gpiod_chip_close(chip);
		chip = NULL;
	}
	globfree(&paths);
	if (!chip)
		errno = error;
	return chip;
}

static int request_lines(struct hw_gpio *hw)
{
	struct gpiod_line_settings *settings = NULL;
	struct gpiod_request_config *request = NULL;
	struct gpiod_line_config *config = NULL;
	int error, ret = -1;

	settings = gpiod_line_settings_new();
	if (!settings)
		goto out;
	config = gpiod_line_config_new();
	if (!config)
		goto out;
	request = gpiod_request_config_new();
	if (!request)
		goto out;
	gpiod_request_config_set_consumer(request, "smartvisiond");

	if (gpiod_line_settings_set_direction(settings, GPIOD_LINE_DIRECTION_OUTPUT) < 0 ||
	    gpiod_line_settings_set_output_value(settings, GPIOD_LINE_VALUE_INACTIVE) < 0 ||
	    gpiod_line_config_add_line_settings(config, outputs, ARRAY_SIZE(outputs), settings) < 0)
		goto out;
	hw->outputs = gpiod_chip_request_lines(hw->chip, request, config);
	if (!hw->outputs)
		goto out;

	gpiod_line_config_reset(config);
	gpiod_line_settings_reset(settings);
	if (gpiod_line_settings_set_direction(settings, GPIOD_LINE_DIRECTION_INPUT) < 0 ||
	    gpiod_line_settings_set_edge_detection(settings, GPIOD_LINE_EDGE_BOTH) < 0 ||
	    gpiod_line_settings_set_event_clock(settings, GPIOD_LINE_CLOCK_MONOTONIC) < 0)
		goto out;
	/* The KY-004 boards provide the pull-ups. Rising is logical press */
	gpiod_line_settings_set_active_low(settings, true);
	gpiod_line_settings_set_debounce_period_us(settings, 50000);
	if (gpiod_line_config_add_line_settings(config, inputs, 2, settings) < 0)
		goto out;

	/* add_line_settings copied button settings. PIR has independent flags */
	gpiod_line_settings_set_active_low(settings, false);
	gpiod_line_settings_set_debounce_period_us(settings, 0);
	if (gpiod_line_config_add_line_settings(config, &inputs[INPUT_PIR], 1, settings) < 0)
		goto out;
	hw->inputs = gpiod_chip_request_lines(hw->chip, request, config);
	if (hw->inputs)
		ret = 0;
out:
	error = errno;
	if (request)
		gpiod_request_config_free(request);
	if (config)
		gpiod_line_config_free(config);
	if (settings)
		gpiod_line_settings_free(settings);
	if (ret < 0)
		errno = error;
	return ret;
}

int hw_gpio_open(struct hw_gpio *hw)
{
	int error;

	*hw = (struct hw_gpio){ 0 };
	hw->chip = open_rp1();
	if (!hw->chip)
		return -1;
	if (request_lines(hw) < 0)
		goto fail;
	hw->buffer = gpiod_edge_event_buffer_new(HW_EVENT_BATCH);
	if (hw->buffer)
		return 0;
fail:
	error = errno;
	hw_gpio_close(hw);
	errno = error;
	return -1;
}

int hw_gpio_close(struct hw_gpio *hw)
{
	const enum gpiod_line_value off[ARRAY_SIZE(outputs)] = { GPIOD_LINE_VALUE_INACTIVE };
	int error = 0;

	if (hw->outputs) {
		/* Blank all LEDs and assert display reset before releasing the lines */
		if (gpiod_line_request_set_values(hw->outputs, off) < 0)
			error = errno;
		gpiod_line_request_release(hw->outputs);
	}
	if (hw->inputs)
		gpiod_line_request_release(hw->inputs);
	if (hw->buffer)
		gpiod_edge_event_buffer_free(hw->buffer);
	if (hw->chip)
		gpiod_chip_close(hw->chip);
	*hw = (struct hw_gpio){ 0 };
	if (error) {
		errno = error;
		return -1;
	}
	return 0;
}

static enum gpiod_line_value line_value(bool active)
{
	return active ? GPIOD_LINE_VALUE_ACTIVE : GPIOD_LINE_VALUE_INACTIVE;
}

const char *vision_state_name(enum vision_state state)
{
	switch (state) {
	case VISION_DISARMED:
		return "DISARMED";
	case VISION_ARMED:
		return "ARMED";
	case VISION_RECORDING:
		return "RECORDING";
	case VISION_OFF:
		return "OFF";
	}
	return "?";
}

int hw_gpio_leds(struct hw_gpio *hw, enum vision_state state)
{
	const enum gpiod_line_value values[LED_COUNT] = {
		line_value(state == VISION_DISARMED),
		line_value(state == VISION_ARMED),
		line_value(state == VISION_RECORDING),
	};

	return gpiod_line_request_set_values_subset(hw->outputs, LED_COUNT, outputs, values);
}

int hw_gpio_dc(struct hw_gpio *hw, bool data)
{
	return gpiod_line_request_set_value(hw->outputs, GPIO_DC, line_value(data));
}

int hw_gpio_reset(struct hw_gpio *hw, bool released)
{
	return gpiod_line_request_set_value(hw->outputs, GPIO_RES, line_value(released));
}

int hw_gpio_fd(struct hw_gpio *hw)
{
	return gpiod_line_request_get_fd(hw->inputs);
}

int hw_gpio_inputs(struct hw_gpio *hw, bool active[INPUT_COUNT])
{
	enum gpiod_line_value values[INPUT_COUNT];

	if (gpiod_line_request_get_values_subset(hw->inputs, INPUT_COUNT, inputs, values) < 0)
		return -1;
	for (size_t i = 0; i < INPUT_COUNT; i++)
		active[i] = values[i] == GPIOD_LINE_VALUE_ACTIVE;
	return 0;
}

int hw_gpio_read_events(struct hw_gpio *hw, struct hw_event events[HW_EVENT_BATCH])
{
	int count = gpiod_line_request_read_edge_events(hw->inputs, hw->buffer, HW_EVENT_BATCH);

	if (count < 0)
		return -1;
	if (count == 0) {
		errno = EIO;
		return -1;
	}
	for (int i = 0; i < count; i++) {
		struct gpiod_edge_event *edge = gpiod_edge_event_buffer_get_event(hw->buffer, i);
		unsigned int offset;
		size_t index;

		if (!edge)
			return -1;
		offset = gpiod_edge_event_get_line_offset(edge);
		for (index = 0; index < INPUT_COUNT; index++)
			if (inputs[index] == offset)
				break;
		if (index == INPUT_COUNT) {
			errno = EPROTO;
			return -1;
		}
		events[i].input = (enum hw_input)index;
		events[i].active = gpiod_edge_event_get_event_type(edge) ==
				   GPIOD_EDGE_EVENT_RISING_EDGE;
		events[i].timestamp_ns = gpiod_edge_event_get_timestamp_ns(edge);
	}
	return count;
}
