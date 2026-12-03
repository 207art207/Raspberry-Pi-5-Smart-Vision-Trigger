#ifndef EVENT_RECORDER_H
#define EVENT_RECORDER_H

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>

#include "camera_v4l2.h"

struct event_recorder {
	const char *out_dir;
	bool rotate, running;
	int dir_fd, done_fd;
	pthread_t thread;
	struct sigaction previous_action;
	uint64_t sequence;
	char stem[64], reservation[80];
	struct capture_result result;
	int error;
};

int recorder_open(struct event_recorder *rec, const char *dir, bool rotate);
/* 1 = started, 0 = below the free-space limit, -1 = error. */
int recorder_start(struct event_recorder *rec);
/* Join a notified worker, or request a clean stop and then join it. */
int recorder_join(struct event_recorder *rec, bool stop);
void recorder_close(struct event_recorder *rec);

#endif
