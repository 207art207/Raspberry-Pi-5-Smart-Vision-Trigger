#ifndef CAMERA_V4L2_H
#define CAMERA_V4L2_H

#include <stdbool.h>
#include <signal.h>
#include <stdint.h>

struct capture_result {
	uint32_t frames;
	uint64_t elapsed_ns;
	uint64_t jpg_bytes, avi_bytes;
	bool interrupted;
};

/*
	Write <dir>/<stem>.jpg and .avi; stem is a single filename component
	Stop after the first frame finalizes playable shorter event
	Returns -1 with errno on error (ECANCELED if stopped before the first frame)
*/

int camera_record_event(const char *dir, const char *stem, bool rotate_180,
			const volatile sig_atomic_t *stop_flag, struct capture_result *result);

#endif
