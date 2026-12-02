#ifndef MJPEG_AVI_H
#define MJPEG_AVI_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

struct mjpeg_avi;

/* The caller owns the empty, seekable file and closes it after finish/free */
struct mjpeg_avi *mjpeg_avi_open(FILE *file, unsigned int width, unsigned int height);
int mjpeg_avi_add(struct mjpeg_avi *avi, const unsigned char *jpeg, size_t length);
int mjpeg_avi_finish(struct mjpeg_avi *avi, uint64_t elapsed_ns);
void mjpeg_avi_free(struct mjpeg_avi *avi);

#endif
