/* Userspace check for step 9.5. Prints G_INFO, every ENUM_MODE and G_MODE. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "../../include/k230_sensor_uapi.h"

static void print_mode(const char *tag, const struct k230_sensor_mode_info *m)
{
	printf("%s index=%u %ux%u bit=%u bayer=%u lanes=%u phy=%u link=%u\n",
	       tag, m->index, m->width, m->height, m->bit_width, m->bayer,
	       m->lanes, m->phy_freq_mhz, m->link_freq_hz);
	printf("  fps=%u vts=%u line_ns=%u exp=%u..%u step=%u\n",
	       m->fps_x1000, m->vts, m->line_time_ns,
	       m->exp_line_min, m->exp_line_max, m->exp_line_step);
	printf("  again=%u..%u dgain=%u..%u gain=%u..%u delay=%u/%u\n",
	       m->again_min_x1000, m->again_max_x1000,
	       m->dgain_min_x1000, m->dgain_max_x1000,
	       m->gain_min_x1000, m->gain_max_x1000,
	       m->int_time_delay_frame, m->gain_delay_frame);
	printf("  cur exp=%u again=%u dgain=%u hdr=%u exp_num=%u\n",
	       m->cur_exp_line, m->cur_again_x1000, m->cur_dgain_x1000,
	       m->hdr_mode, m->exp_num);
}

int main(int argc, char **argv)
{
	const char *dev = argc > 1 ? argv[1] : "/dev/v4l-subdev0";
	struct k230_sensor_info info;
	struct k230_sensor_mode_info mode;
	unsigned int i;
	int fd, ret;

	fd = open(dev, O_RDWR);
	if (fd < 0) {
		fprintf(stderr, "open %s: %s\n", dev, strerror(errno));
		return 1;
	}

	memset(&info, 0, sizeof(info));
	ret = ioctl(fd, K230_SENSOR_IOC_G_INFO, &info);
	if (ret) {
		fprintf(stderr, "G_INFO: %s\n", strerror(errno));
		close(fd);
		return 1;
	}
	printf("name=%s chip=0x%x csi=%u i2c=%u addr=0x%x mclk=%u chip_clk=%u modes=%u cur=%u\n",
	       info.name, info.chip_id, info.csi_id, info.i2c_bus, info.i2c_addr,
	       info.mclk_id, info.use_chip_clk, info.num_modes, info.cur_mode);
	printf("port_lanes=%u frame_desc entries=%u vc0_dt=0x%x\n",
	       info.reserved[0], info.reserved[2], info.reserved[1]);

	for (i = 0; i < info.num_modes; i++) {
		memset(&mode, 0, sizeof(mode));
		mode.index = i;
		ret = ioctl(fd, K230_SENSOR_IOC_ENUM_MODE, &mode);
		if (ret) {
			fprintf(stderr, "ENUM_MODE %u: %s\n", i, strerror(errno));
			close(fd);
			return 1;
		}
		print_mode("mode", &mode);
	}

	memset(&mode, 0, sizeof(mode));
	ret = ioctl(fd, K230_SENSOR_IOC_G_MODE, &mode);
	if (ret) {
		fprintf(stderr, "G_MODE: %s\n", strerror(errno));
		close(fd);
		return 1;
	}
	print_mode("current", &mode);
	close(fd);
	return 0;
}
