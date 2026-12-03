#include "vision_daemon.h"

#include "event_recorder.h"
#include "hw_gpio.h"
#include "oled_sh1106.h"
#include "tof_vl53l0x.h"

#include <errno.h>
#include <inttypes.h>
#include <poll.h>
#include <stdio.h>
#include <sys/signalfd.h>
#include <time.h>
#include <unistd.h>

#define MS INT64_C(1000000)
#define CONFIRM_NS (1000 * MS)
#define CONFIRM_SAMPLE_NS (100 * MS)
#define STATUS_SAMPLE_NS (250 * MS)

struct monitor {
	struct hw_gpio *gpio;
	struct oled *oled;
	const struct tof_sensor *tof;
	struct event_recorder rec;
	struct oled_status display;
	int signal_fd;
	int64_t next_sample, window_end, accept_since;
	unsigned int near_count;
	bool pir_latched, dirty;
};

static int64_t now_ns(void)
{
	struct timespec t;

	if (clock_gettime(CLOCK_MONOTONIC, &t) < 0)
		return -1;
	return (int64_t)t.tv_sec * INT64_C(1000000000) + t.tv_nsec;
}

static int change_state(struct monitor *m, enum vision_state state)
{
	if (hw_gpio_leds(m->gpio, state) < 0)
		return -1;
	m->display.state = state;
	m->dirty = true;
	printf("state=%s\n", vision_state_name(state));
	return 0;
}

/* Discard edges queued before startup or while the camera was recording */
static int snapshot_inputs(struct monitor *m)
{
	m->accept_since = now_ns();
	if (m->accept_since < 0 || hw_gpio_inputs(m->gpio, m->display.active) < 0)
		return -1;
	m->pir_latched = m->display.active[INPUT_PIR];
	return 0;
}

static int trigger(struct monitor *m, const char *reason)
{
	int ret;

	m->window_end = 0;
	ret = recorder_start(&m->rec);
	if (ret < 0) {
		perror("start event");
		return 0;
	}
	m->dirty = true;
	if (!ret) {
		m->display.reason = "DISK LOW";
		fprintf(stderr, "DISK LOW: skipped %s (32 MiB free required)\n", reason);
		return 0;
	}
	m->display.reason = reason;
	printf("capture start: %s reason=%s\n", m->rec.stem, reason);
	return change_state(m, VISION_RECORDING);
}

static int on_edge(struct monitor *m, const struct hw_event *e)
{
	enum vision_state state = m->display.state;

	if (e->timestamp_ns < (uint64_t)m->accept_since)
		return 0;
	m->display.active[e->input] = e->active;
	if (e->input == INPUT_PIR) {
		m->dirty = true;
		if (e->active && !m->pir_latched && state == VISION_ARMED) {
			m->window_end = (int64_t)e->timestamp_ns + CONFIRM_NS;
			m->near_count = 0;
			m->next_sample = 0;
			puts("PIR rising: ToF window open");
		}
		m->pir_latched = e->active;
		return 0;
	}
	if (!e->active || state == VISION_RECORDING)
		return 0;
	if (e->input == INPUT_ARM) {
		m->window_end = 0;
		m->pir_latched = m->display.active[INPUT_PIR];
		return change_state(m, state == VISION_ARMED ? VISION_DISARMED : VISION_ARMED);
	}
	if (e->input == INPUT_MANUAL && state == VISION_ARMED)
		return trigger(m, "MANUAL");
	return 0;
}

static int read_edges(struct monitor *m)
{
	struct hw_event events[HW_EVENT_BATCH];
	int n = hw_gpio_read_events(m->gpio, events);

	if (n < 0)
		return errno == EINTR ? 0 : -1;
	for (int i = 0; i < n; i++)
		if (on_edge(m, &events[i]) < 0)
			return -1;
	return 0;
}

static int finish_recording(struct monitor *m, bool shutdown)
{
	struct event_recorder *rec = &m->rec;
	const struct capture_result *r = &rec->result;

	if (recorder_join(rec, shutdown) < 0)
		return -1;
	if (!rec->error) {
		double seconds = (double)r->elapsed_ns / 1e9;

		m->display.event_count++;
		printf("capture saved: %s reason=%s frames=%" PRIu32 " elapsed=%.3fs "
		       "events=%u%s\n",
		       rec->stem, m->display.reason, r->frames, seconds, m->display.event_count,
		       r->interrupted ? " (interrupted)" : "");
	} else if (rec->error == ECANCELED && shutdown) {
		puts("capture stopped before the first frame");
	} else {
		errno = rec->error;
		perror("capture failed");
		if (rec->error == ENOSPC)
			m->display.reason = "DISK LOW";
	}
	if (shutdown)
		return 0;
	if (snapshot_inputs(m) < 0)
		return -1;
	m->next_sample = 0;
	return change_state(m, VISION_ARMED);
}

/* 1 requests shutdown, 0 continues, -1 reports a hardware or poll error */
static int dispatch(struct monitor *m, int timeout)
{
	struct pollfd fds[] = {
		{ .fd = m->signal_fd, .events = POLLIN },
		{ .fd = hw_gpio_fd(m->gpio), .events = POLLIN },
		{ .fd = m->rec.done_fd, .events = POLLIN },
	};
	int ret = poll(fds, sizeof(fds) / sizeof(fds[0]), timeout);

	if (ret < 0)
		return errno == EINTR ? 0 : -1;
	if (fds[0].revents & POLLIN) {
		struct signalfd_siginfo info;
		ssize_t n = read(m->signal_fd, &info, sizeof(info));

		if (n < 0 && errno == EINTR)
			return 0;
		if (n != (ssize_t)sizeof(info))
			return -1;
		printf("shutdown: signal=%u\n", info.ssi_signo);
		return 1;
	}
	for (size_t i = 0; i < sizeof(fds) / sizeof(fds[0]); i++) {
		if (fds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
			errno = EIO;
			return -1;
		}
	}
	/* Consume queued edges in the old state before re-arming */
	if ((fds[1].revents & POLLIN) && read_edges(m) < 0)
		return -1;
	if (fds[2].revents & POLLIN)
		return finish_recording(m, false);
	return 0;
}

static void expire_window(struct monitor *m, int64_t now)
{
	if (m->window_end && now >= m->window_end) {
		printf("ToF window expired: %u/2 near samples\n", m->near_count);
		m->window_end = 0;
	}
}

static int sample_tof(struct monitor *m, int64_t start)
{
	int64_t window = m->window_end, measured_at, now;
	int previous = m->display.tof_result, ret;

	m->display.tof_result = tof_read_mm(m->tof, &m->display.distance_mm);
	if (m->display.tof_result < 0 && previous >= 0)
		perror("ToF read");
	m->dirty = true;
	measured_at = now_ns();
	if (measured_at < 0)
		return -1;
	/* Schedule start-to-start. Slow conversion never queues catch-up samples */
	m->next_sample = start + (window ? CONFIRM_SAMPLE_NS : STATUS_SAMPLE_NS);
	if (m->next_sample < measured_at)
		m->next_sample = measured_at;
	/* A measurement can block in IIO. Give queued disarm, manual trigger or
	 * shutdown priority and never reuse reading started in another window
	 */
	ret = dispatch(m, 0);
	if (ret)
		return ret;
	if (window && window == m->window_end && measured_at < window &&
	    m->display.tof_result > 0 && m->display.distance_mm < 400.0 && ++m->near_count == 2)
		return trigger(m, "PIR+TOF");
	now = now_ns();
	if (now < 0)
		return -1;
	expire_window(m, now);
	return 0;
}

static int monitor_loop(struct monitor *m)
{
	if (hw_gpio_fd(m->gpio) < 0 || snapshot_inputs(m) < 0 ||
	    change_state(m, VISION_DISARMED) < 0)
		return -1;
	for (;;) {
		int64_t now = now_ns(), wake = m->next_sample;
		int timeout, ret;

		if (now < 0)
			return -1;
		if (m->window_end && m->window_end < wake)
			wake = m->window_end;
		timeout = now >= wake ? 0 : (int)((wake - now + MS - 1) / MS);
		ret = dispatch(m, timeout);
		if (ret)
			return ret;
		now = now_ns();
		if (now < 0)
			return -1;
		expire_window(m, now);
		if (now >= m->next_sample) {
			ret = sample_tof(m, now);
			if (ret)
				return ret;
		}
		if (m->dirty && oled_show_status(m->oled, &m->display) < 0)
			return -1;
		m->dirty = false;
	}
}

int vision_daemon_run(struct hw_gpio *hw, struct oled *oled, const struct tof_sensor *tof,
		      const char *dir, bool rotate, const volatile sig_atomic_t *startup_stop)
{
	struct monitor m = {
		.gpio = hw,
		.oled = oled,
		.tof = tof,
		.display = { .mode = OLED_DAEMON, .reason = "IDLE" },
	};
	sigset_t signals, saved;
	int ret = -1, code;

	sigemptyset(&signals);
	sigaddset(&signals, SIGINT);
	sigaddset(&signals, SIGTERM);
	/* The worker inherits this mask. The main thread receives both via poll */
	code = pthread_sigmask(SIG_BLOCK, &signals, &saved);
	if (code) {
		errno = code;
		perror("block termination signals");
		return -1;
	}
	if (*startup_stop) {
		ret = 0;
		goto restore_mask;
	}
	m.signal_fd = signalfd(-1, &signals, SFD_NONBLOCK | SFD_CLOEXEC);
	if (m.signal_fd < 0) {
		perror("signalfd");
		goto restore_mask;
	}
	if (recorder_open(&m.rec, dir, rotate) < 0) {
		perror("open event recorder");
		goto close_signal;
	}
	printf("smartvisiond: output=%s rotate=%s\n", dir, rotate ? "180" : "0");
	ret = monitor_loop(&m);
	if (ret < 0)
		perror("smartvisiond event loop");
	if (m.rec.running && finish_recording(&m, true) < 0) {
		perror("join capture");
		ret = -1;
	}
	recorder_close(&m.rec);
close_signal:
	close(m.signal_fd);
restore_mask:
	code = pthread_sigmask(SIG_SETMASK, &saved, NULL);
	if (code) {
		errno = code;
		perror("restore signal mask");
		return -1;
	}
	return ret < 0 ? -1 : 0;
}
