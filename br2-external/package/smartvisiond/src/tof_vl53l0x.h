#ifndef TOF_VL53L0X_H
#define TOF_VL53L0X_H

struct tof_sensor {
	int dir_fd;
	double mm_per_count;
};

int tof_open(struct tof_sensor *tof);
int tof_close(struct tof_sensor *tof);
/* 1 = valid mm, 0 = out of range, -1 = read/parse error (errno) */
int tof_read_mm(const struct tof_sensor *tof, double *mm);

#endif
