#include "tof_vl53l0x.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int read_attr(int dir_fd, const char *name, char *buf, size_t capacity)
{
	ssize_t n;
	int error, fd = openat(dir_fd, name, O_RDONLY | O_CLOEXEC);

	if (fd < 0)
		return -1;
	n = read(fd, buf, capacity - 1);
	error = errno;
	if (close(fd) < 0 && n >= 0)
		return -1;
	if (n < 0) {
		errno = error;
		return -1;
	}
	if ((size_t)n == capacity - 1) {
		errno = EOVERFLOW;
		return -1;
	}
	while (n > 0 && isspace((unsigned char)buf[n - 1]))
		n--;
	buf[n] = '\0';
	if (n == 0) {
		errno = ENODATA;
		return -1;
	}
	return 0;
}

static int sensor_dir(void)
{
	glob_t paths = { 0 };
	int match = -1, error = ENODEV;
	int ret = glob("/sys/bus/iio/devices/iio:device[0-9]*", 0, NULL, &paths);

	if (ret != 0 && ret != GLOB_NOMATCH)
		error = ret == GLOB_NOSPACE ? ENOMEM : EIO;
	for (size_t i = 0; ret == 0 && i < paths.gl_pathc; i++) {
		char name[64];
		int fd = open(paths.gl_pathv[i], O_RDONLY | O_DIRECTORY | O_CLOEXEC);

		if (fd < 0) {
			error = errno;
			continue;
		}
		if (read_attr(fd, "name", name, sizeof(name)) < 0) {
			error = errno;
		} else if (strcmp(name, "vl53l0x") == 0) {
			match = fd;
			break;
		}
		close(fd);
	}
	globfree(&paths);
	if (match < 0)
		errno = error;
	return match;
}

int tof_open(struct tof_sensor *tof)
{
	char buf[64], *end;
	int error;

	tof->dir_fd = sensor_dir();
	if (tof->dir_fd < 0)
		return -1;
	if (read_attr(tof->dir_fd, "in_distance_scale", buf, sizeof(buf)) < 0)
		goto fail;
	errno = 0;
	/* Convert the unit once: 0.001 m/count becomes exactly 1 mm/count */
	tof->mm_per_count = strtod(buf, &end) * 1000.0;
	if (errno || end == buf || *end || !isfinite(tof->mm_per_count) || tof->mm_per_count <= 0) {
		errno = EINVAL;
		goto fail;
	}
	return 0;
fail:
	error = errno;
	tof_close(tof);
	errno = error;
	return -1;
}

int tof_close(struct tof_sensor *tof)
{
	int fd = tof->dir_fd;

	tof->dir_fd = -1;
	return fd < 0 ? 0 : close(fd);
}

int tof_read_mm(const struct tof_sensor *tof, double *mm)
{
	char buf[64], *end;
	double distance;
	long raw;

	*mm = NAN;
	if (read_attr(tof->dir_fd, "in_distance_raw", buf, sizeof(buf)) < 0)
		return -1;
	errno = 0;
	raw = strtol(buf, &end, 10);
	if (errno || end == buf || *end) {
		errno = EINVAL;
		return -1;
	}
	if (raw <= 0 || raw >= 8190)
		return 0;
	distance = (double)raw * tof->mm_per_count;
	if (!isfinite(distance))
		return 0;
	*mm = distance;
	return 1;
}
