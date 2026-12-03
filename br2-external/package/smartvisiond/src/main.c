#include <errno.h>
#include <inttypes.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "camera_v4l2.h"
#include "hw_gpio.h"
#include "oled_sh1106.h"
#include "tof_vl53l0x.h"
#include "vision_daemon.h"

enum { PHASE_MS = 5000, SELFTEST_MS = 3 * PHASE_MS, REFRESH_MS = 250 };
static volatile sig_atomic_t stopping;

static void on_signal(int sig)
{
	(void)sig;
	stopping = 1;
}

static int install_handlers(void)
{
	struct sigaction action = { .sa_handler = on_signal };

	if (sigemptyset(&action.sa_mask) < 0 || sigaction(SIGINT, &action, NULL) < 0)
		return -1;
	return sigaction(SIGTERM, &action, NULL);
}

static int64_t now_ms(void)
{
	struct timespec t;

	if (clock_gettime(CLOCK_MONOTONIC, &t) < 0)
		return -1;
	return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int report_error(const char *what)
{
	if (errno == EINTR && stopping)
		return 0;
	perror(what);
	return -1;
}

static void show_console(const struct oled_status *s)
{
	printf("%-9s ToF=", vision_state_name(s->state));
	if (s->tof_result > 0)
		printf("%.0fmm", s->distance_mm);
	else
		fputs(s->tof_result < 0 ? "read-error" : "---", stdout);
	printf(" PIR=%d ARM=%d MAN=%d events=%u\n", s->active[INPUT_PIR], s->active[INPUT_ARM],
	       s->active[INPUT_MANUAL], s->event_count);
}

static int process_edges(struct hw_gpio *hw, struct oled_status *s)
{
	static const char *const names[INPUT_COUNT] = { "ARM", "MANUAL", "PIR" };
	struct hw_event batch[HW_EVENT_BATCH];
	int n = hw_gpio_read_events(hw, batch);

	if (n < 0)
		return -1;
	for (int i = 0; i < n; i++) {
		const struct hw_event *e = &batch[i];

		s->active[e->input] = e->active;
		if (e->active)
			s->event_count++;
		printf("edge %" PRIu64 " ns %s=%d\n", e->timestamp_ns, names[e->input], e->active);
	}
	return 0;
}

static int selftest(struct hw_gpio *hw, struct oled *oled, const struct tof_sensor *tof)
{
	static const enum vision_state phases[] = {
		VISION_DISARMED,
		VISION_ARMED,
		VISION_RECORDING,
	};
	struct pollfd pfd = { .fd = hw_gpio_fd(hw), .events = POLLIN };
	struct oled_status s = { .state = VISION_OFF };
	int64_t start, next_refresh, end;
	unsigned int valid = 0, rejected = 0, errors = 0;

	if (pfd.fd < 0)
		return report_error("GPIO event fd");
	if (hw_gpio_inputs(hw, s.active) < 0)
		return report_error("GPIO initial levels");
	start = now_ms();
	if (start < 0)
		return report_error("clock_gettime");
	end = start + SELFTEST_MS;
	next_refresh = start;
	while (!stopping) {
		int64_t now = now_ms(), wake;
		int ret;

		if (now < 0)
			return report_error("clock_gettime");
		if (now >= end)
			break;
		if (now >= next_refresh) {
			enum vision_state phase = phases[(now - start) / PHASE_MS];
			int previous = s.tof_result;

			if (phase != s.state && hw_gpio_leds(hw, phase) < 0)
				return report_error("GPIO set LEDs");
			s.state = phase;
			s.tof_result = tof_read_mm(tof, &s.distance_mm);
			if (s.tof_result < 0) {
				if (stopping)
					break;
				if (previous >= 0)
					perror("IIO in_distance_raw");
				errors++;
			} else if (s.tof_result == 0) {
				rejected++;
			} else {
				valid++;
			}
			if (oled_show_status(oled, &s) < 0)
				return report_error("SH1106 frame");
			show_console(&s);
			next_refresh = now + REFRESH_MS;
		}
		wake = next_refresh < end ? next_refresh : end;
		now = now_ms();
		if (now < 0)
			return report_error("clock_gettime");
		if (stopping)
			break;
		ret = poll(&pfd, 1, wake > now ? (int)(wake - now) : 0);
		if (ret < 0) {
			if (errno == EINTR)
				continue;
			return report_error("GPIO poll");
		}
		if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
			errno = EIO;
			return report_error("GPIO event stream");
		}
		if ((pfd.revents & POLLIN) && process_edges(hw, &s) < 0) {
			if (errno == EINTR)
				continue;
			return report_error("GPIO read events");
		}
	}
	printf("ToF valid=%u out_of_range=%u read_errors=%u; GPIO activations=%u\n", valid,
	       rejected, errors, s.event_count);
	if (!stopping && !valid) {
		fputs("No valid distance in 15 s. Check sensor and test target.\n", stderr);
		return -1;
	}
	return 0;
}

static int capture_test(const char *dir, bool rotate)
{
	struct capture_result r;
	double seconds;

	if (camera_record_event(dir, "test", rotate, &stopping, &r) < 0) {
		if (errno == ECANCELED && stopping) {
			fputs("Capture stopped before the first frame.\n", stderr);
			return EXIT_SUCCESS;
		}
		perror("capture test");
		return EXIT_FAILURE;
	}
	seconds = (double)r.elapsed_ns / 1e9;
	printf("%s%" PRIu32 " frames, %.3f s, %.2f FPS\n", r.interrupted ? "Stopped: " : "",
	       r.frames, seconds, r.frames / seconds);
	printf("%s/test.jpg: %" PRIu64 " bytes\n%s/test.avi: %" PRIu64 " bytes\n", dir, r.jpg_bytes,
	       dir, r.avi_bytes);
	return EXIT_SUCCESS;
}

enum run_mode { MODE_DAEMON, MODE_SELFTEST, MODE_CAPTURE };

struct options {
	enum run_mode mode;
	const char *dir;
	bool rotate;
};

static bool parse_options(int argc, char **argv, struct options *opts)
{
	*opts = (struct options){ .mode = MODE_DAEMON, .rotate = true };
	if (argc == 2 && strcmp(argv[1], "--selftest") == 0) {
		opts->mode = MODE_SELFTEST;
		return true;
	}
	if (argc >= 2 && strcmp(argv[1], "--capture-test") == 0) {
		if (argc < 3 || argc > 4 || (argc == 4 && strcmp(argv[3], "--no-rotate") != 0))
			return false;
		opts->mode = MODE_CAPTURE;
		opts->dir = argv[2];
		opts->rotate = argc == 3;
		return true;
	}
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--no-rotate") == 0 && opts->rotate) {
			opts->rotate = false;
		} else if (strcmp(argv[i], "--output-dir") == 0 && !opts->dir && i + 1 < argc &&
			   argv[i + 1][0] && argv[i + 1][0] != '-') {
			opts->dir = argv[++i];
		} else {
			return false;
		}
	}
	if (!opts->dir)
		opts->dir = "/var/lib/smartvision";
	return true;
}

int main(int argc, char **argv)
{
	struct hw_gpio hw = { 0 };
	struct oled oled = { .fd = -1 };
	struct tof_sensor tof = { .dir_fd = -1 };
	struct options opts;
	int ret;

	if (!parse_options(argc, argv, &opts)) {
		bool help = argc == 2 && strcmp(argv[1], "--help") == 0;

		fprintf(help ? stdout : stderr,
			"Usage: %s [--output-dir DIR] [--no-rotate]\n"
			"       %s --selftest\n       %s --capture-test DIR [--no-rotate]\n",
			argv[0], argv[0], argv[0]);
		return help ? EXIT_SUCCESS : 2;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	setvbuf(stderr, NULL, _IOLBF, 0);
	if (install_handlers() < 0) {
		perror("sigaction");
		return EXIT_FAILURE;
	}
	if (opts.mode == MODE_CAPTURE)
		return capture_test(opts.dir, opts.rotate);
	if (hw_gpio_open(&hw) < 0) {
		ret = report_error("pinctrl-rp1 GPIO setup");
		goto out;
	}
	if (tof_open(&tof) < 0) {
		ret = report_error("vl53l0x discovery/scale");
		goto out;
	}
	if (oled_open(&oled, &hw) < 0) {
		ret = report_error("SH1106 /dev/spidev0.0 setup");
		goto out;
	}
	if (opts.mode == MODE_SELFTEST)
		ret = selftest(&hw, &oled, &tof);
	else
		ret = vision_daemon_run(&hw, &oled, &tof, opts.dir, opts.rotate, &stopping);
out:
	if (oled_close(&oled) < 0) {
		perror("SH1106 display off");
		ret = -1;
	}
	if (hw_gpio_close(&hw) < 0) {
		perror("GPIO outputs off");
		ret = -1;
	}
	if (tof_close(&tof) < 0) {
		perror("IIO close");
		ret = -1;
	}
	return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
