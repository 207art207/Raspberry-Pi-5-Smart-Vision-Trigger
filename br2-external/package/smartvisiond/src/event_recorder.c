#include "event_recorder.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#define MIN_FREE_BYTES (UINT64_C(32) * 1024 * 1024)

/* The camera API reads volatile sig_atomic_t. Only the worker and its own
 * signal handler access this instance; pthread_join publishes the result
 */
static _Thread_local volatile sig_atomic_t stopping;

static void stop_worker(int signo)
{
	(void)signo;
	stopping = 1;
}

static int pthread_error(int code)
{
	if (!code)
		return 0;
	errno = code;
	return -1;
}

static int output_directory(const char *dir)
{
	if (mkdir(dir, 0750) < 0 && errno != EEXIST)
		return -1;
	return open(dir, O_RDONLY | O_CLOEXEC | O_DIRECTORY);
}

int recorder_open(struct event_recorder *rec, const char *dir, bool rotate)
{
	struct sigaction action = { .sa_handler = stop_worker };
	int error;

	*rec = (struct event_recorder){
		.out_dir = dir, .rotate = rotate, .dir_fd = -1, .done_fd = -1
	};
	rec->dir_fd = output_directory(dir);
	/* An entirely full filesystem can even prevent creating the directory */
	if (rec->dir_fd < 0 && errno != ENOSPC)
		return -1;
	rec->done_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
	if (rec->done_fd < 0 || sigemptyset(&action.sa_mask) < 0 ||
	    sigaction(SIGUSR1, &action, &rec->previous_action) < 0) {
		error = errno;
		if (rec->done_fd >= 0)
			close(rec->done_fd);
		if (rec->dir_fd >= 0)
			close(rec->dir_fd);
		errno = error;
		return -1;
	}
	return 0;
}

static int check_space(const char *dir)
{
	struct statvfs fs;
	uint64_t unit;

	if (statvfs(dir, &fs) < 0)
		return -1;
	unit = fs.f_frsize ? fs.f_frsize : fs.f_bsize;
	if (!unit) {
		errno = EIO;
		return -1;
	}
	/* Count blocks available to a future unprivileged service user */
	return fs.f_bavail >= 1 + (MIN_FREE_BYTES - 1) / unit;
}

static int name_exists(const struct event_recorder *rec, const char *suffix)
{
	char name[80];
	struct stat st;

	snprintf(name, sizeof(name), "%s%s", rec->stem, suffix);
	if (fstatat(rec->dir_fd, name, &st, AT_SYMLINK_NOFOLLOW) == 0)
		return 1;
	return errno == ENOENT ? 0 : -1;
}

static void release_name(struct event_recorder *rec)
{
	int error = errno;

	if (unlinkat(rec->dir_fd, rec->reservation, 0) < 0)
		perror("unlink event reservation");
	errno = error;
}

/* Reserve before checking both outputs. Previous boot, clock rollback or
 * another writer may already own this sequence. Never replace that pair
 */
static int reserve_name(struct event_recorder *rec)
{
	struct timespec now;
	struct tm local;
	char stamp[24];

	if (clock_gettime(CLOCK_REALTIME, &now) < 0 || !localtime_r(&now.tv_sec, &local))
		return -1;
	if (!strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", &local)) {
		errno = EOVERFLOW;
		return -1;
	}
	for (;;) {
		int fd, exists;

		if (rec->sequence == UINT64_MAX) {
			errno = EOVERFLOW;
			return -1;
		}
		snprintf(rec->stem, sizeof(rec->stem), "event_%s_%" PRIu64, stamp, ++rec->sequence);
		snprintf(rec->reservation, sizeof(rec->reservation), ".%s.pending", rec->stem);
		fd = openat(rec->dir_fd, rec->reservation, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC,
			    0600);
		if (fd < 0) {
			if (errno == EEXIST)
				continue;
			return -1;
		}
		exists = close(fd) < 0 ? -1 : name_exists(rec, ".jpg");
		if (!exists)
			exists = name_exists(rec, ".avi");
		if (!exists)
			return 0;
		release_name(rec);
		if (exists < 0)
			return -1;
	}
}

static void *capture(void *arg)
{
	struct event_recorder *rec = arg;
	sigset_t cancel;
	int code;

	sigemptyset(&cancel);
	sigaddset(&cancel, SIGUSR1);
	code = pthread_sigmask(SIG_UNBLOCK, &cancel, NULL);
	if (!code &&
	    camera_record_event(rec->out_dir, rec->stem, rec->rotate, &stopping, &rec->result) < 0)
		code = errno;
	rec->error = code;
	do {
		code = eventfd_write(rec->done_fd, 1);
	} while (code < 0 && errno == EINTR);
	if (code < 0 && errno != EAGAIN)
		perror("capture notification");
	return NULL;
}

int recorder_start(struct event_recorder *rec)
{
	int ret;

	if (rec->running) {
		errno = EBUSY;
		return -1;
	}
	if (rec->dir_fd < 0) {
		rec->dir_fd = output_directory(rec->out_dir);
		if (rec->dir_fd < 0)
			return errno == ENOSPC ? 0 : -1;
	}
	ret = check_space(rec->out_dir);
	if (ret <= 0)
		return ret;
	if (reserve_name(rec) < 0)
		return errno == ENOSPC ? 0 : -1;
	rec->result = (struct capture_result){ 0 };
	rec->error = 0;
	ret = pthread_create(&rec->thread, NULL, capture, rec);
	if (ret) {
		release_name(rec);
		return pthread_error(ret);
	}
	rec->running = true;
	return 1;
}

int recorder_join(struct event_recorder *rec, bool stop)
{
	eventfd_t count;
	int ret;

	if (stop) {
		ret = pthread_kill(rec->thread, SIGUSR1);
		if (ret && ret != ESRCH)
			fprintf(stderr, "capture stop: %s\n", strerror(ret));
	}
	ret = pthread_join(rec->thread, NULL);
	if (ret)
		return pthread_error(ret);
	rec->running = false;
	release_name(rec);
	do {
		ret = eventfd_read(rec->done_fd, &count);
	} while (ret < 0 && errno == EINTR);
	return ret;
}

void recorder_close(struct event_recorder *rec)
{
	sigaction(SIGUSR1, &rec->previous_action, NULL);
	close(rec->done_fd);
	if (rec->dir_fd >= 0)
		close(rec->dir_fd);
}
