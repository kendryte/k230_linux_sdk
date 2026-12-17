/* Open /dev/vvcam-mipi.N and issue SET_DEV_ATTR. Used by step 9.17a. */
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "../../drivers/vicap/vvcam_mipi.h"

#define CSI_GLUE 0x90009000u

static volatile uint32_t *g_regs;

static int map_regs(void)
{
	int fd;
	void *p;

	fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) {
		perror("open /dev/mem");
		return -1;
	}
	p = mmap(NULL, 0x10000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, CSI_GLUE);
	close(fd);
	if (p == MAP_FAILED) {
		perror("mmap");
		return -1;
	}
	g_regs = p;
	return 0;
}

static uint32_t rd(uint32_t off)
{
	return g_regs[off / 4];
}

static void dump_regs(const char *tag)
{
	uint32_t g0, g1, clk, cfg, lanes, rst, stop, ipi, vcid, flush;
	uint32_t phy_fatal, pkt_fatal;

	if (!g_regs && map_regs())
		return;
	g0 = rd(0x0000);
	g1 = rd(0x0008);
	clk = rd(0x00b0);
	cfg = rd(0x0018);
	/* CSI0 controller is 0x90009800, 0x800 above the glue block. */
	lanes = rd(0x0800 + 0x04);
	rst = rd(0x0800 + 0x08);
	stop = rd(0x0800 + 0x4c);
	ipi = rd(0x0800 + 0x80);
	vcid = rd(0x0800 + 0x84);
	flush = rd(0x0800 + 0x8c);
	phy_fatal = rd(0x0800 + 0xe0);
	pkt_fatal = rd(0x0800 + 0xf0);
	printf("%s glue0=0x%08x hsfreq0=0x%02x glue1=0x%08x hsfreq1=0x%02x\n",
	       tag, g0, (g0 >> 25) & 0x7f, g1, (g1 >> 25) & 0x7f);
	printf("%s clk=0x%x cfg=0x%x lanes=%u rst=0x%x stop=0x%x\n",
	       tag, clk, cfg, lanes, rst, stop);
	printf("%s ipi=0x%x vcid=0x%x flush=0x%x phy_fatal=0x%x pkt_fatal=0x%x\n",
	       tag, ipi, vcid, flush, phy_fatal, pkt_fatal);
}

static void fill_attr(vvcam_input_dev_attr_t *cfg, int lanes, unsigned freq)
{
	int i;

	memset(cfg, 0, sizeof(*cfg));
	cfg->mode = VVCAM_INPUT_MODE_MIPI;
	cfg->mipi_attr.phy_freq = freq;
	cfg->mipi_attr.itf_cfg[0].enable = true;
	cfg->mipi_attr.itf_cfg[0].data_type = VVCAM_RAW_10BIT;
	for (i = 0; i < MIPI_LANE_NUM_MAX; i++)
		cfg->mipi_attr.lane_id[i] = (i < lanes) ? (short)i : (short)-1;
}

static int set_attr(int fd, int lanes, unsigned freq)
{
	vvcam_input_dev_attr_t cfg;
	int ret;

	fill_attr(&cfg, lanes, freq);
	ret = ioctl(fd, VVCAM_MIPI_SET_DEV_ATTR, &cfg);
	if (ret < 0)
		return -errno;
	return 0;
}

static int open_mipi(const char *path)
{
	int fd = open(path, O_RDWR);

	if (fd < 0)
		fprintf(stderr, "open %s: %s\n", path, strerror(errno));
	return fd;
}

static void expect(const char *what, int got, int want)
{
	if (got == want)
		printf("PASS %s -> %d\n", what, got);
	else
		printf("FAIL %s -> %d (want %d) %s\n", what, got, want,
		       got < 0 ? strerror(-got) : "");
}

static int run_checks(void)
{
	int csi0, csi2, ret;
	unsigned freqs[] = { 891, 1500, 1800 };
	unsigned i;

	csi0 = open_mipi("/dev/vvcam-mipi.1");
	csi2 = open_mipi("/dev/vvcam-mipi.0");
	if (csi0 < 0 || csi2 < 0)
		return 1;

	ret = set_attr(csi0, 4, 800);
	expect("CSI0 4-lane 800M", ret, 0);
	if (ret == 0)
		dump_regs("csi0-4lane-800");

	ret = set_attr(csi2, 4, 800);
	expect("CSI2 4-lane", ret, -EINVAL);

	ret = set_attr(csi2, 2, 800);
	expect("CSI2 2-lane while CSI0 holds 4-lane", ret, 0);

	ret = set_attr(csi0, 4, 1000);
	expect("CSI0 freq 1000", ret, -EINVAL);

	for (i = 0; i < 3; i++) {
		char name[64];

		ret = set_attr(csi0, 4, freqs[i]);
		snprintf(name, sizeof(name), "CSI0 4-lane %uM", freqs[i]);
		expect(name, ret, 0);
		if (ret == 0)
			dump_regs(name);
	}

	ret = set_attr(csi0, 2, 800);
	expect("CSI0 2-lane 800M", ret, 0);
	if (ret == 0)
		dump_regs("csi0-2lane-800");

	close(csi0);
	/* CSI2 stays 2-lane; CSI0 is released so a later 4-lane claim can proceed. */
	ret = set_attr(csi2, 2, 800);
	expect("CSI2 2-lane after CSI0 release", ret, 0);
	close(csi2);

	csi0 = open_mipi("/dev/vvcam-mipi.1");
	if (csi0 < 0)
		return 1;
	ret = set_attr(csi0, 4, 800);
	expect("CSI0 4-lane after release", ret, 0);
	if (ret == 0)
		dump_regs("csi0-4lane-restored");
	close(csi0);
	return 0;
}

int main(int argc, char **argv)
{
	if (argc >= 2 && strcmp(argv[1], "dump") == 0) {
		dump_regs("dump");
		return g_regs ? 0 : 1;
	}
	if (argc >= 2 && strcmp(argv[1], "check") == 0)
		return run_checks();
	fprintf(stderr, "usage: %s dump|check\n", argv[0]);
	return 2;
}
