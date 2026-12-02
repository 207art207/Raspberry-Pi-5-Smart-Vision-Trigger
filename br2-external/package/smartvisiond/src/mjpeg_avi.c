#include "mjpeg_avi.h"

#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#include <sys/types.h>

enum { HEADER_BYTES = 224, MOVI_TYPE_OFFSET = HEADER_BYTES - 4 };

struct index_entry {
	uint32_t offset;
	uint32_t length;
};

struct mjpeg_avi {
	FILE *file;
	struct index_entry *index;
	size_t capacity;
	uint32_t width, height;
	uint32_t frames, largest;
	uint32_t movi_size; /* Includes the movi type and each padded chunk */
	bool finished;
};

static uint32_t fourcc(const char s[4])
{
	return (uint32_t)s[0] | (uint32_t)s[1] << 8 | (uint32_t)s[2] << 16 | (uint32_t)s[3] << 24;
}

static int words(FILE *file, const uint32_t *values, size_t count)
{
	for (size_t i = 0; i < count; i++) {
		uint32_t v = values[i];
		const unsigned char le[4] = { v, v >> 8, v >> 16, v >> 24 };

		if (fwrite(le, 1, sizeof(le), file) != sizeof(le))
			return -1;
	}
	return 0;
}

static int header(struct mjpeg_avi *a, uint32_t riff_size, uint32_t usec, uint32_t rate,
		  uint32_t scale, uint32_t bytes_per_sec)
{
	/* 16-bit pairs in strh/strf are packed into the corresponding LE DWORD */
	const uint32_t h[] = {
		fourcc("RIFF"),
		riff_size,
		fourcc("AVI "),
		fourcc("LIST"),
		192,
		fourcc("hdrl"),
		fourcc("avih"),
		56,
		usec,
		bytes_per_sec,
		0,
		0x10, /* AVIF_HASINDEX */
		a->frames,
		0,
		1,
		a->largest,
		a->width,
		a->height,
		0,
		0,
		0,
		0,
		fourcc("LIST"),
		116,
		fourcc("strl"),
		fourcc("strh"),
		56,
		fourcc("vids"),
		fourcc("MJPG"),
		0,
		0,
		0,
		scale,
		rate,
		0,
		a->frames,
		a->largest,
		UINT32_MAX,
		0,
		0,
		a->width | (a->height << 16),
		fourcc("strf"),
		40,
		40,
		a->width,
		a->height,
		1u | (24u << 16),
		fourcc("MJPG"),
		a->width * a->height * 3u,
		0,
		0,
		0,
		0,
		fourcc("LIST"),
		a->movi_size,
		fourcc("movi"),
	};

	_Static_assert(sizeof(h) == HEADER_BYTES, "unexpected AVI header size");
	return words(a->file, h, sizeof(h) / sizeof(h[0]));
}

struct mjpeg_avi *mjpeg_avi_open(FILE *file, unsigned int width, unsigned int height)
{
	struct mjpeg_avi *a;

	if (!file || !width || !height || width > INT16_MAX || height > INT16_MAX) {
		errno = EINVAL;
		return NULL;
	}
	a = calloc(1, sizeof(*a));
	if (!a)
		return NULL;
	a->file = file;
	a->width = width;
	a->height = height;
	a->movi_size = 4;
	if (header(a, 0, 0, 0, 1, 0) < 0) {
		free(a);
		return NULL;
	}
	return a;
}

int mjpeg_avi_add(struct mjpeg_avi *a, const unsigned char *jpeg, size_t length)
{
	uint64_t next_size, riff_size;
	uint32_t chunk[2];

	if (a->finished || !length || !jpeg) {
		errno = EINVAL;
		return -1;
	}
	if (length > UINT32_MAX) {
		errno = EFBIG;
		return -1;
	}
	next_size = (uint64_t)a->movi_size + 8 + length + (length & 1);
	riff_size = MOVI_TYPE_OFFSET + next_size + 16ull * (a->frames + 1u);
	if (riff_size > UINT32_MAX) {
		errno = EFBIG;
		return -1;
	}
	if (a->frames == a->capacity) {
		size_t capacity = a->capacity ? a->capacity * 2 : 128;
		struct index_entry *index = realloc(a->index, capacity * sizeof(*index));

		if (!index)
			return -1;
		a->index = index;
		a->capacity = capacity;
	}
	chunk[0] = fourcc("00dc");
	chunk[1] = (uint32_t)length;
	if (words(a->file, chunk, 2) < 0 || fwrite(jpeg, 1, length, a->file) != length)
		return -1;
	if ((length & 1) && fputc(0, a->file) == EOF)
		return -1;

	a->index[a->frames++] = (struct index_entry){ a->movi_size, (uint32_t)length };
	a->movi_size = (uint32_t)next_size;
	if (length > a->largest)
		a->largest = (uint32_t)length;
	return 0;
}

static uint64_t gcd(uint64_t a, uint64_t b)
{
	while (b) {
		uint64_t r = a % b;

		a = b;
		b = r;
	}
	return a;
}

int mjpeg_avi_finish(struct mjpeg_avi *a, uint64_t elapsed_ns)
{
	uint64_t us = elapsed_ns / 1000 + (elapsed_ns % 1000 >= 500);
	uint64_t rate = (uint64_t)a->frames * 1000000, scale = us;
	uint64_t divisor, usec, peak;
	const uint32_t idx[] = { fourcc("idx1"), 16u * a->frames };
	off_t end;

	if (a->finished || !a->frames || !us) {
		errno = EINVAL;
		return -1;
	}
	divisor = gcd(rate, scale);
	rate /= divisor;
	scale /= divisor;
	usec = (us + a->frames / 2) / a->frames;
	if (!usec || usec > UINT32_MAX || rate > UINT32_MAX || scale > UINT32_MAX) {
		errno = ERANGE;
		return -1;
	}
	peak = (((uint64_t)a->largest + 8 + (a->largest & 1)) * rate + scale - 1) / scale;
	if (words(a->file, idx, 2) < 0)
		return -1;
	for (uint32_t i = 0; i < a->frames; i++) {
		const struct index_entry *e = &a->index[i];
		const uint32_t keyframe[] = { fourcc("00dc"), 0x10, e->offset, e->length };

		if (words(a->file, keyframe, 4) < 0)
			return -1;
	}
	end = ftello(a->file);
	if (end < 0 || fseeko(a->file, 0, SEEK_SET) < 0)
		return -1;
	if (header(a, (uint32_t)(end - 8), usec, rate, scale,
		   peak > UINT32_MAX ? UINT32_MAX : (uint32_t)peak) < 0 ||
	    fflush(a->file) == EOF || fseeko(a->file, end, SEEK_SET) < 0)
		return -1;
	a->finished = true;
	return 0;
}

void mjpeg_avi_free(struct mjpeg_avi *a)
{
	if (a)
		free(a->index);
	free(a);
}
