#include "camera_v4l2.h"
#include "mjpeg_avi.h"

#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <limits.h>
#include <linux/media.h>
#include <linux/media-bus-format.h>
#include <linux/v4l2-subdev.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>

#include <jpeglib.h>

enum { WIDTH = 640, HEIGHT = 480, BUFFERS = 4, WARMUP = 4, CSI_OUT = 4 };
#define SECOND_NS INT64_C(1000000000)
#define CLIP_NS (3 * SECOND_NS)

struct nodes {
	struct media_entity_desc sensor, csi, video;
};

struct mapping {
	void *data;
	size_t length;
};

struct camera {
	int media, sensor, csi, video;
	struct media_link_desc *undo;
	size_t n_undo;
	struct mapping *maps;
	unsigned int count, stride;
	size_t required;
	bool buffers_requested, streaming;
};

static int xioctl(int fd, unsigned long op, void *arg)
{
	int ret;

	do {
		ret = ioctl(fd, op, arg);
	} while (ret < 0 && errno == EINTR);
	return ret;
}

static int fail(int error)
{
	errno = error;
	return -1;
}

static int explain(const char *stage)
{
	int error = errno;

	fprintf(stderr, "camera: %s: %s\n", stage, strerror(error));
	return fail(error);
}

static int64_t monotonic_ns(void)
{
	struct timespec t;

	if (clock_gettime(CLOCK_MONOTONIC, &t) < 0)
		return -1;
	return (int64_t)t.tv_sec * SECOND_NS + t.tv_nsec;
}

/* EINVAL marks end of enumeration. Entity IDs not be consecutive */
static int next_entity(int fd, struct media_entity_desc *e)
{
	uint32_t id = e->id | MEDIA_ENT_ID_FLAG_NEXT;

	*e = (struct media_entity_desc){ .id = id };
	if (xioctl(fd, MEDIA_IOC_ENUM_ENTITIES, e) < 0)
		return errno == EINVAL ? 0 : -1;
	return 1;
}

/* ENUM_LINKS returns outbound data links for this entity */
static struct media_link_desc *outgoing(int fd, const struct media_entity_desc *e)
{
	struct media_links_enum desc = { .entity = e->id };
	int error;

	desc.links = calloc(e->links ? e->links : 1, sizeof(*desc.links));
	if (!desc.links)
		return NULL;
	if (xioctl(fd, MEDIA_IOC_ENUM_LINKS, &desc) == 0)
		return desc.links;
	error = errno;
	free(desc.links);
	errno = error;
	return NULL;
}

static int topology(int fd, struct nodes *n)
{
	struct media_entity_desc e = { 0 };
	int ret;

	*n = (struct nodes){ 0 };
	while ((ret = next_entity(fd, &e)) > 0) {
		if (strcmp(e.name, "csi2") == 0)
			n->csi = e;
		if (strcmp(e.name, "rp1-cfe-csi2_ch0") == 0)
			n->video = e;
	}
	if (ret < 0)
		return -1;
	if (!n->csi.id || !n->video.id)
		return fail(ENODEV);

	e.id = 0;
	while ((ret = next_entity(fd, &e)) > 0) {
		struct media_link_desc *links;

		if (strncmp(e.name, "imx219", 6) != 0)
			continue;
		links = outgoing(fd, &e);
		if (!links)
			return -1;
		for (unsigned int i = 0; i < e.links; i++) {
			const struct media_link_desc *l = &links[i];
			const uint32_t fixed = MEDIA_LNK_FL_ENABLED | MEDIA_LNK_FL_IMMUTABLE;

			if (l->source.entity == e.id && l->source.index == 0 &&
			    l->sink.entity == n->csi.id && l->sink.index == 0 &&
			    (l->flags & fixed) == fixed) {
				n->sensor = e;
				break;
			}
		}
		free(links);
		if (n->sensor.id)
			return 0;
	}
	return ret < 0 ? -1 : fail(ENODEV);
}

static int find_media(struct nodes *n)
{
	glob_t paths = { 0 };
	int selected = -1, error = ENODEV;
	int ret = glob("/dev/media[0-9]*", 0, NULL, &paths);

	if (ret && ret != GLOB_NOMATCH)
		error = ret == GLOB_NOSPACE ? ENOMEM : EIO;
	for (size_t i = 0; !ret && i < paths.gl_pathc; i++) {
		struct media_device_info info = { 0 };
		int fd = open(paths.gl_pathv[i], O_RDWR | O_CLOEXEC);

		if (fd < 0) {
			error = errno;
			continue;
		}
		if (xioctl(fd, MEDIA_IOC_DEVICE_INFO, &info) < 0) {
			error = errno;
		} else if (strcmp(info.driver, "rp1-cfe") == 0) {
			if (topology(fd, n) == 0) {
				/* Serialize graph changes between smartvisiond processes */
				if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
					selected = fd;
					break;
				}
				error = errno;
			} else if (errno != ENODEV) {
				error = errno;
			}
		}
		close(fd);
	}
	globfree(&paths);
	return selected >= 0 ? selected : fail(error);
}

static int open_node(const struct media_entity_desc *e, int flags)
{
	char path[PATH_MAX], line[PATH_MAX];
	struct stat st;
	int fd = -1, error = ENODEV;
	FILE *info;

	snprintf(path, sizeof(path), "/sys/dev/char/%u:%u/uevent", e->dev.major, e->dev.minor);
	info = fopen(path, "r");
	if (!info)
		return -1;
	while (fgets(line, sizeof(line), info)) {
		if (strncmp(line, "DEVNAME=", 8) != 0)
			continue;
		line[strcspn(line, "\r\n")] = '\0';
		if (snprintf(path, sizeof(path), "/dev/%s", line + 8) >= (int)sizeof(path)) {
			error = ENAMETOOLONG;
			break;
		}
		fd = open(path, flags | O_CLOEXEC);
		if (fd < 0)
			error = errno;
		break;
	}
	if (ferror(info))
		error = errno;
	fclose(info);
	if (fd < 0)
		return fail(error);
	if (fstat(fd, &st) == 0) {
		if (S_ISCHR(st.st_mode) && major(st.st_rdev) == e->dev.major &&
		    minor(st.st_rdev) == e->dev.minor)
			return fd;
		errno = ENODEV;
	}
	error = errno;
	close(fd);
	return fail(error);
}

static int change_link(struct camera *c, const struct media_link_desc *old, bool enable)
{
	struct media_link_desc link = *old;

	if (!!(link.flags & MEDIA_LNK_FL_ENABLED) == enable)
		return 0;
	if (link.flags & MEDIA_LNK_FL_IMMUTABLE)
		return fail(EBUSY);
	link.flags ^= MEDIA_LNK_FL_ENABLED;
	if (xioctl(c->media, MEDIA_IOC_SETUP_LINK, &link) < 0)
		return -1;
	c->undo[c->n_undo++] = *old;
	return 0;
}

static int route_channel(struct camera *c, const struct nodes *n)
{
	struct media_link_desc *links = outgoing(c->media, &n->csi);
	const struct media_link_desc *target = NULL;
	size_t count = n->csi.links;
	int ret = -1, error;

	if (!links)
		return -1;
	c->undo = calloc(count ? count : 1, sizeof(*c->undo));
	if (!c->undo)
		goto out;
	for (size_t i = 0; i < count; i++) {
		const struct media_link_desc *l = &links[i];

		if (l->source.entity == n->csi.id && l->source.index == CSI_OUT &&
		    l->sink.entity == n->video.id && l->sink.index == 0)
			target = l;
	}
	if (!target) {
		errno = ENOLINK;
		goto out;
	}
	for (size_t i = 0; i < count; i++) {
		const struct media_link_desc *l = &links[i];

		if (l == target || l->source.entity != n->csi.id || l->source.index != CSI_OUT)
			continue;
		if (change_link(c, l, false) < 0)
			goto out;
	}
	ret = change_link(c, target, true);
out:
	error = errno;
	free(links);
	return ret < 0 ? fail(error) : 0;
}

static int set_pad(int fd, unsigned int pad)
{
	struct v4l2_subdev_format f = {
		.which = V4L2_SUBDEV_FORMAT_ACTIVE,
		.pad = pad,
		.format = { .width = WIDTH,
			    .height = HEIGHT,
			    .code = MEDIA_BUS_FMT_SRGGB8_1X8,
			    .field = V4L2_FIELD_NONE },
	};

	if (xioctl(fd, VIDIOC_SUBDEV_S_FMT, &f) < 0)
		return -1;
	if (f.format.width != WIDTH || f.format.height != HEIGHT ||
	    f.format.code != MEDIA_BUS_FMT_SRGGB8_1X8 || f.format.field != V4L2_FIELD_NONE) {
		fprintf(stderr, "subdev pad %u returned %ux%u code=%#x field=%u\n", pad,
			f.format.width, f.format.height, f.format.code, f.format.field);
		return fail(EPROTO);
	}
	return 0;
}

static int configure(struct camera *c)
{
	const struct {
		uint32_t id;
		int value;
		const char *name;
	} controls[] = {
		{ V4L2_CID_VBLANK, 3046, "IMX219 VBLANK" },
		{ V4L2_CID_EXPOSURE, 3000, "IMX219 EXPOSURE" },
		{ V4L2_CID_ANALOGUE_GAIN, 200, "IMX219 ANALOGUE_GAIN" },
		{ V4L2_CID_DIGITAL_GAIN, 512, "IMX219 DIGITAL_GAIN" },
	};
	struct nodes n;
	struct v4l2_capability cap = { 0 };
	struct v4l2_format f = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE };
	struct v4l2_pix_format *pix = &f.fmt.pix;
	uint32_t caps;
	uint64_t required;

	c->media = find_media(&n);
	if (c->media < 0)
		return explain("find rp1-cfe with IMX219 -> csi2");
	c->sensor = open_node(&n.sensor, O_RDWR);
	if (c->sensor < 0)
		return explain(n.sensor.name);
	c->csi = open_node(&n.csi, O_RDWR);
	if (c->csi < 0)
		return explain(n.csi.name);
	c->video = open_node(&n.video, O_RDWR | O_NONBLOCK);
	if (c->video < 0)
		return explain(n.video.name);
	if (xioctl(c->video, VIDIOC_QUERYCAP, &cap) < 0)
		return explain("VIDIOC_QUERYCAP");
	caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps : cap.capabilities;
	if (!(caps & V4L2_CAP_VIDEO_CAPTURE) || !(caps & V4L2_CAP_STREAMING))
		return fail(ENOTSUP);
	if (route_channel(c, &n) < 0)
		return explain("route csi2:4 -> rp1-cfe-csi2_ch0:0");
	if (set_pad(c->sensor, 0) < 0)
		return explain("format imx219:0");
	if (set_pad(c->csi, 0) < 0 || set_pad(c->csi, CSI_OUT) < 0)
		return explain("format csi2:0/4");
	/* The sensor updates the exposure limit when vertical blanking changes. */
	for (size_t i = 0; i < sizeof(controls) / sizeof(controls[0]); i++) {
		struct v4l2_control ctrl = { .id = controls[i].id, .value = controls[i].value };

		if (xioctl(c->sensor, VIDIOC_S_CTRL, &ctrl) < 0)
			return explain(controls[i].name);
	}
	*pix = (struct v4l2_pix_format){ .width = WIDTH,
					 .height = HEIGHT,
					 .pixelformat = V4L2_PIX_FMT_SRGGB8,
					 .field = V4L2_FIELD_NONE };
	if (xioctl(c->video, VIDIOC_S_FMT, &f) < 0)
		return explain("capture VIDIOC_S_FMT");
	required = (uint64_t)(HEIGHT - 1) * pix->bytesperline + WIDTH;
	if (pix->width != WIDTH || pix->height != HEIGHT || pix->field != V4L2_FIELD_NONE ||
	    pix->pixelformat != V4L2_PIX_FMT_SRGGB8 || pix->bytesperline < WIDTH ||
	    pix->sizeimage < required) {
		fprintf(stderr, "capture returned %ux%u fourcc=%#x stride=%u size=%u field=%u\n",
			pix->width, pix->height, pix->pixelformat, pix->bytesperline,
			pix->sizeimage, pix->field);
		return fail(EPROTO);
	}
	c->stride = pix->bytesperline;
	c->required = (size_t)required;
	return 0;
}

static int queue_buffer(struct camera *c, unsigned int index)
{
	struct v4l2_buffer b = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
				 .memory = V4L2_MEMORY_MMAP,
				 .index = index };

	return xioctl(c->video, VIDIOC_QBUF, &b);
}

static int start_capture(struct camera *c)
{
	struct v4l2_requestbuffers req = { .count = BUFFERS,
					   .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
					   .memory = V4L2_MEMORY_MMAP };
	enum v4l2_buf_type type = req.type;

	if (xioctl(c->video, VIDIOC_REQBUFS, &req) < 0)
		return explain("VIDIOC_REQBUFS");
	c->buffers_requested = true;
	if (!req.count)
		return fail(ENOMEM);
	c->maps = calloc(req.count, sizeof(*c->maps));
	if (!c->maps)
		return -1;
	c->count = req.count;
	for (unsigned int i = 0; i < req.count; i++) {
		struct v4l2_buffer b = { .index = i, .type = type, .memory = req.memory };
		void *p;

		if (xioctl(c->video, VIDIOC_QUERYBUF, &b) < 0)
			return explain("VIDIOC_QUERYBUF");
		if (b.length < c->required)
			return fail(EPROTO);
		p = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, c->video, b.m.offset);
		if (p == MAP_FAILED)
			return explain("mmap capture buffer");
		c->maps[i] = (struct mapping){ p, b.length };
		if (queue_buffer(c, i) < 0)
			return explain("VIDIOC_QBUF");
	}
	if (xioctl(c->video, VIDIOC_STREAMON, &type) < 0)
		return explain("VIDIOC_STREAMON");
	c->streaming = true;
	return 0;
}

static int camera_close(struct camera *c)
{
	enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
	struct v4l2_requestbuffers req = { .type = type, .memory = V4L2_MEMORY_MMAP };
	int error = 0;

	if (c->streaming && xioctl(c->video, VIDIOC_STREAMOFF, &type) < 0)
		error = errno;
	for (unsigned int i = 0; i < c->count; i++)
		if (c->maps[i].length && munmap(c->maps[i].data, c->maps[i].length) < 0 && !error)
			error = errno;
	free(c->maps);
	if (c->buffers_requested && xioctl(c->video, VIDIOC_REQBUFS, &req) < 0 && !error)
		error = errno;
	if (c->video >= 0 && close(c->video) < 0 && !error)
		error = errno;
	if (c->csi >= 0 && close(c->csi) < 0 && !error)
		error = errno;
	if (c->sensor >= 0 && close(c->sensor) < 0 && !error)
		error = errno;
	while (c->n_undo) {
		if (xioctl(c->media, MEDIA_IOC_SETUP_LINK, &c->undo[--c->n_undo]) < 0 && !error)
			error = errno;
	}
	free(c->undo);
	if (c->media >= 0 && close(c->media) < 0 && !error)
		error = errno;
	return error ? fail(error) : 0;
}

/* 1: caller owns one buffer until QBUF, 0: deadline, -1: error or cancellation */
static int next_frame(struct camera *c, int64_t deadline, const volatile sig_atomic_t *stop,
		      unsigned int *index)
{
	struct pollfd pfd = { .fd = c->video, .events = POLLIN };

	while (!*stop) {
		struct v4l2_buffer b = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
					 .memory = V4L2_MEMORY_MMAP };
		int64_t now = monotonic_ns(), ms;
		int ret;

		if (now < 0)
			return -1;
		if (now >= deadline)
			return 0;
		ms = (deadline - now + 999999) / 1000000;
		ret = poll(&pfd, 1, ms > 100 ? 100 : (int)ms);
		if (ret < 0 && errno != EINTR)
			return -1;
		if (ret <= 0)
			continue;
		if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))
			return fail(EIO);
		if (!(pfd.revents & POLLIN))
			continue;
		if (xioctl(c->video, VIDIOC_DQBUF, &b) < 0) {
			if (errno == EAGAIN)
				continue;
			return -1;
		}
		if (b.index >= c->count)
			return fail(EPROTO);
		if (!(b.flags & V4L2_BUF_FLAG_ERROR)) {
			if (b.bytesused < c->required || b.bytesused > c->maps[b.index].length)
				return fail(EPROTO);
			*index = b.index;
			return 1;
		}
		if (queue_buffer(c, b.index) < 0)
			return -1;
	}
	return fail(ECANCELED);
}

/* round(255 * pow(i / 255.0, 1.0 / 2.2)); fixed for all frames */
static const unsigned char gamma_lut[256] = {
	0,   21,  28,  34,  39,	 43,  46,  50,	53,  56,  59,  61,  64,	 66,  68,  70,	72,  74,
	76,  78,  80,  82,  84,	 85,  87,  89,	90,  92,  93,  95,  96,	 98,  99,  101, 102, 103,
	105, 106, 107, 109, 110, 111, 112, 114, 115, 116, 117, 118, 119, 120, 122, 123, 124, 125,
	126, 127, 128, 129, 130, 131, 132, 133, 134, 135, 136, 137, 138, 139, 140, 141, 142, 143,
	144, 144, 145, 146, 147, 148, 149, 150, 151, 151, 152, 153, 154, 155, 156, 156, 157, 158,
	159, 160, 160, 161, 162, 163, 164, 164, 165, 166, 167, 167, 168, 169, 170, 170, 171, 172,
	173, 173, 174, 175, 175, 176, 177, 178, 178, 179, 180, 180, 181, 182, 182, 183, 184, 184,
	185, 186, 186, 187, 188, 188, 189, 190, 190, 191, 192, 192, 193, 194, 194, 195, 195, 196,
	197, 197, 198, 199, 199, 200, 200, 201, 202, 202, 203, 203, 204, 205, 205, 206, 206, 207,
	207, 208, 209, 209, 210, 210, 211, 212, 212, 213, 213, 214, 214, 215, 215, 216, 217, 217,
	218, 218, 219, 219, 220, 220, 221, 221, 222, 223, 223, 224, 224, 225, 225, 226, 226, 227,
	227, 228, 228, 229, 229, 230, 230, 231, 231, 232, 232, 233, 233, 234, 234, 235, 235, 236,
	236, 237, 237, 238, 238, 239, 239, 240, 240, 241, 241, 242, 242, 243, 243, 244, 244, 245,
	245, 246, 246, 247, 247, 248, 248, 249, 249, 249, 250, 250, 251, 251, 252, 252, 253, 253,
	254, 254, 255, 255,
};

enum { BLACK_LEVEL_RAW8 = 16 };

static unsigned char white_balance(unsigned int sample, unsigned int gain_q8)
{
	unsigned int signal = sample > BLACK_LEVEL_RAW8 ? sample - BLACK_LEVEL_RAW8 : 0;
	unsigned int value = (signal * gain_q8 + 128) >> 8;

	return gamma_lut[value > 255 ? 255 : value];
}

static void debayer(const unsigned char *raw, size_t stride, unsigned char *rgb, bool rotate)
{
	for (int y = 0; y < HEIGHT; y++) {
		const unsigned char *row = raw + y * stride;
		/* Mirror missing neighbour at borders to preserve its Bayer colour */
		const unsigned char *up = raw + (y ? y - 1 : 1) * stride;
		const unsigned char *down = raw + (y + 1 < HEIGHT ? y + 1 : HEIGHT - 2) * stride;
		unsigned char *out = rgb + (rotate ? HEIGHT - 1 - y : y) * WIDTH * 3;

		for (int x = 0; x < WIDTH; x++) {
			int left = x ? x - 1 : 1, right = x + 1 < WIDTH ? x + 1 : WIDTH - 2;
			unsigned int r, g, b;
			unsigned char *p = out + (rotate ? WIDTH - 1 - x : x) * 3;

			if ((x ^ y) & 1) {
				unsigned int horizontal = (row[left] + row[right] + 1) / 2;
				unsigned int vertical = (up[x] + down[x] + 1) / 2;

				g = row[x];
				r = (y & 1) ? vertical : horizontal;
				b = (y & 1) ? horizontal : vertical;
			} else {
				unsigned int diag =
					(up[left] + up[right] + down[left] + down[right] + 2) / 4;

				g = (row[left] + row[right] + up[x] + down[x] + 2) / 4;
				r = (y & 1) ? diag : row[x];
				b = (y & 1) ? row[x] : diag;
			}
			/* Q8 gains include the 255/239 scale after black-level subtraction */
			p[0] = white_balance(r, 341);
			p[1] = white_balance(g, 273);
			p[2] = white_balance(b, 376);
		}
	}
}

/*
	Baseline 4:2:0: six blocks per MCU. Even with 16-bit Huffman codes,
	amplitude bits and FF stuffing, one 8x8 block fits in 512 bytes
 */
enum { JPEG_CAPACITY = ((WIDTH + 15) / 16) * ((HEIGHT + 15) / 16) * 6 * 512 + 4096 };

struct jpeg_trap {
	struct jpeg_error_mgr base;
	jmp_buf jump;
};

struct encoder {
	struct jpeg_compress_struct codec;
	struct jpeg_trap err;
	unsigned char *rgb, *jpeg;
};

static void jpeg_failure(j_common_ptr codec)
{
	struct jpeg_trap *err = (struct jpeg_trap *)codec->err;

	(*err->base.output_message)(codec);
	longjmp(err->jump, 1);
}

static int encoder_open(struct encoder *e)
{
	e->rgb = malloc(WIDTH * HEIGHT * 3);
	e->jpeg = malloc(JPEG_CAPACITY);
	if (!e->rgb || !e->jpeg)
		return -1;
	e->codec.err = jpeg_std_error(&e->err.base);
	e->err.base.error_exit = jpeg_failure;
	if (setjmp(e->err.jump))
		return fail(EIO);
	jpeg_create_compress(&e->codec);
	e->codec.image_width = WIDTH;
	e->codec.image_height = HEIGHT;
	e->codec.input_components = 3;
	e->codec.in_color_space = JCS_RGB;
	jpeg_set_defaults(&e->codec);
	jpeg_set_quality(&e->codec, 80, TRUE);
	return 0;
}

static int encode_jpeg(struct encoder *e, size_t *length)
{
	unsigned char *data = e->jpeg;
	unsigned long size = JPEG_CAPACITY;

	if (setjmp(e->err.jump))
		return fail(EIO);
	jpeg_mem_dest(&e->codec, &data, &size);
	/* Each AVI chunk must contain its own quantization and Huffman tables */
	jpeg_start_compress(&e->codec, TRUE);
	while (e->codec.next_scanline < HEIGHT) {
		JSAMPROW row = e->rgb + e->codec.next_scanline * WIDTH * 3;

		if (jpeg_write_scanlines(&e->codec, &row, 1) != 1)
			return fail(EIO);
	}
	jpeg_finish_compress(&e->codec);
	if (data != e->jpeg) {
		free(data);
		return fail(EOVERFLOW);
	}
	*length = size;
	return 0;
}

static void encoder_close(struct encoder *e)
{
	if (e->codec.mem)
		jpeg_destroy_compress(&e->codec);
	free(e->jpeg);
	free(e->rgb);
}

struct outputs {
	int dir, stage;
	char jpg_name[NAME_MAX + 1], avi_name[NAME_MAX + 1];
	char stage_path[PATH_MAX];
	bool stage_created, keep_backup;
	FILE *jpg, *avi;
};

static FILE *new_file(int dir, const char *name)
{
	int fd = openat(dir, name, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	FILE *file;
	int error;

	if (fd < 0)
		return NULL;
	file = fdopen(fd, "w+b");
	if (file)
		return file;
	error = errno;
	close(fd);
	errno = error;
	return NULL;
}

static int open_outputs(struct outputs *o, const char *dir, const char *stem)
{
	if (!dir || !stem || !*stem || strchr(stem, '/'))
		return fail(EINVAL);
	if (snprintf(o->jpg_name, sizeof(o->jpg_name), "%s.jpg", stem) >= (int)sizeof(o->jpg_name))
		return fail(ENAMETOOLONG);
	snprintf(o->avi_name, sizeof(o->avi_name), "%s.avi", stem);
	if (snprintf(o->stage_path, sizeof(o->stage_path), "%s/.smartvision-XXXXXX", dir) >=
	    (int)sizeof(o->stage_path))
		return fail(ENAMETOOLONG);
	o->dir = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (o->dir < 0 || !mkdtemp(o->stage_path))
		return -1;
	o->stage_created = true;
	o->stage = open(o->stage_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (o->stage < 0)
		return -1;
	o->jpg = new_file(o->stage, "photo");
	if (!o->jpg)
		return -1;
	o->avi = new_file(o->stage, "clip");
	return o->avi ? 0 : -1;
}

static int close_file(FILE **file, uint64_t *size)
{
	int error = 0;
	off_t end;

	if (fflush(*file) < 0)
		error = errno;
	end = ftello(*file);
	if (end < 0 && !error)
		error = errno;
	if (fclose(*file) < 0 && !error)
		error = errno;
	*file = NULL;
	if (error)
		return fail(error);
	*size = (uint64_t)end;
	return 0;
}

static int existing_file(int dir, const char *name)
{
	struct stat st;

	if (fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW) < 0)
		return errno == ENOENT ? 0 : -1;
	return S_ISREG(st.st_mode) ? 1 : fail(EINVAL);
}

/* If the second rename fails, roll back the first under the same writer lock */
static int publish(struct outputs *o)
{
	int previous, error;
	bool installed = false;

	if (flock(o->dir, LOCK_EX | LOCK_NB) < 0)
		return -1;
	previous = existing_file(o->dir, o->jpg_name);
	if (previous < 0 || existing_file(o->dir, o->avi_name) < 0)
		return -1;
	if (previous && renameat(o->dir, o->jpg_name, o->stage, "previous") < 0)
		return -1;
	if (renameat(o->stage, "photo", o->dir, o->jpg_name) == 0) {
		installed = true;
		if (renameat(o->stage, "clip", o->dir, o->avi_name) == 0)
			return 0;
	}
	error = errno;
	if (previous && renameat(o->stage, "previous", o->dir, o->jpg_name) < 0) {
		o->keep_backup = true;
		fprintf(stderr, "previous JPEG retained in %s/previous\n", o->stage_path);
	} else if (!previous && installed && unlinkat(o->dir, o->jpg_name, 0) < 0) {
		perror("remove incomplete event photo");
	}
	return fail(error);
}

static void close_outputs(struct outputs *o)
{
	if (o->jpg)
		fclose(o->jpg);
	if (o->avi)
		fclose(o->avi);
	if (o->stage >= 0) {
		unlinkat(o->stage, "photo", 0);
		unlinkat(o->stage, "clip", 0);
		if (!o->keep_backup)
			unlinkat(o->stage, "previous", 0);
		close(o->stage);
	}
	if (o->stage_created && !o->keep_backup && rmdir(o->stage_path) < 0)
		perror("remove event staging directory");
	if (o->dir >= 0)
		close(o->dir);
}

static int record_frames(struct camera *c, struct encoder *enc, struct mjpeg_avi *avi, FILE *jpg,
			 bool rotate, const volatile sig_atomic_t *stop, struct capture_result *r)
{
	int64_t now = monotonic_ns(), start = 0, deadline;
	unsigned int warmup = WARMUP;

	if (now < 0)
		return -1;
	deadline = now + CLIP_NS;
	for (;;) {
		unsigned int index;
		size_t length;
		int ret = next_frame(c, deadline, stop, &index);

		if (ret < 0 && errno != ECANCELED)
			return -1;
		if (ret <= 0)
			break;
		now = monotonic_ns();
		if (now < 0)
			return -1;
		if (*stop || now >= deadline) {
			if (queue_buffer(c, index) < 0)
				return -1;
			break;
		}
		if (warmup) {
			warmup--;
			if (queue_buffer(c, index) < 0)
				return -1;
			continue;
		}
		if (!r->frames) {
			start = now;
			deadline = start + CLIP_NS;
		}
		debayer(c->maps[index].data, c->stride, enc->rgb, rotate);
		if (queue_buffer(c, index) < 0 || encode_jpeg(enc, &length) < 0)
			return -1;
		if (!r->frames && fwrite(enc->jpeg, 1, length, jpg) != length)
			return -1;
		if (mjpeg_avi_add(avi, enc->jpeg, length) < 0)
			return -1;
		r->frames++;
	}
	r->interrupted = *stop != 0;
	if (!r->frames)
		return fail(r->interrupted ? ECANCELED : ETIMEDOUT);
	now = monotonic_ns();
	if (now < 0)
		return -1;
	r->elapsed_ns = (uint64_t)(now - start);
	return 0;
}

int camera_record_event(const char *dir, const char *stem, bool rotate_180,
			const volatile sig_atomic_t *stop_flag, struct capture_result *result)
{
	struct camera cam = { .media = -1, .sensor = -1, .csi = -1, .video = -1 };
	struct outputs out = { .dir = -1, .stage = -1 };
	struct encoder enc = { 0 };
	struct mjpeg_avi *avi = NULL;
	struct capture_result r = { 0 };
	int error = 0;

	if (!stop_flag || !result)
		return fail(EINVAL);
	*result = r;
	if (*stop_flag)
		return fail(ECANCELED);
	if (open_outputs(&out, dir, stem) < 0 || configure(&cam) < 0 || encoder_open(&enc) < 0) {
		error = errno;
		goto out;
	}
	avi = mjpeg_avi_open(out.avi, WIDTH, HEIGHT);
	if (!avi || start_capture(&cam) < 0 ||
	    record_frames(&cam, &enc, avi, out.jpg, rotate_180, stop_flag, &r) < 0)
		error = errno;
out:
	if (camera_close(&cam) < 0 && !error)
		error = errno;
	encoder_close(&enc);
	if (!error &&
	    (mjpeg_avi_finish(avi, r.elapsed_ns) < 0 || close_file(&out.jpg, &r.jpg_bytes) < 0 ||
	     close_file(&out.avi, &r.avi_bytes) < 0 || publish(&out) < 0))
		error = errno;
	mjpeg_avi_free(avi);
	close_outputs(&out);
	if (error)
		return fail(error);
	*result = r;
	return 0;
}
