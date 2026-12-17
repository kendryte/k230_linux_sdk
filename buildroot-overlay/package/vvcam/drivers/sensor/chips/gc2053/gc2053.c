// SPDX-License-Identifier: GPL-2.0
/*
 * GC2053 identity. Address 0x37, 8-bit ID registers 0xf0/0xf1 = 0x2053.
 * This address is shared with GC2093, which is probed first.
 * MCLK is PLL1/4 divided by 25 (23.76 MHz). PHY bin 1200M is 1200 Mbps,
 * so the link frequency is 600 MHz.
 * Register tables are in gc2053_regs.c. libvvcam has one table per mode,
 * so both clock pointers use it.
 */

#include <linux/module.h>
#include <media/v4l2-cci.h>

#include "k230_sensor.h"
#include "k230_sensor_ae.h"

#define GC2053_CHIP_ID		0x2053
#define GC2053_REG_ID_H		CCI_REG8(0x00f0)
#define GC2053_REG_ID_L		CCI_REG8(0x00f1)
#define GC2053_REG_PAGE		CCI_REG8(0x00fe)
#define GC2053_REG_CTRL		CCI_REG8(0x003e)
#define GC2053_MCLK_SEL		9
#define GC2053_MCLK_DIV		25
#define GC2053_LINK_FREQ	600000000ULL

extern const struct k230_reg gc2053_1920x1080_30fps[];
extern const struct k230_reg gc2053_1280x960_50fps[];
extern const struct k230_reg gc2053_1280x720_60fps[];

#define GC2053_MODE(_type, _vts, _line, _emin, _regs) {		\
	K230_FIELDS(_type),					\
	.link_freq = GC2053_LINK_FREQ,				\
	.mclk = { .sel = GC2053_MCLK_SEL, .div = GC2053_MCLK_DIV }, \
	.needs_soc_mclk = false,				\
	.bit_width = 10,					\
	.phy_freq_mhz = 1200,					\
	.vts = (_vts),						\
	.line_time_ns = (_line),				\
	.exp_min = (_emin),					\
	.exp_max_margin = 1,					\
	.again_min_x1000 = 1000,				\
	.again_max_x1000 = 50000,				\
	.dgain_min_x1000 = 1000,				\
	.dgain_max_x1000 = 1000,				\
	.gain_min_x1000 = 1000,					\
	.gain_max_x1000 = 18000,				\
	.int_time_delay_frame = 2,				\
	.gain_delay_frame = 2,					\
	.regs = (_regs),					\
	.regs_xtal = (_regs),					\
}

static const struct k230_sensor_mode gc2053_modes[] = {
	GC2053_MODE(GC2053_2LANE_1920X1080_30FPS_10BIT_LINEAR,
		    1181, 28219, 2, gc2053_1920x1080_30fps),
	GC2053_MODE(GC2053_2LANE_1280X960_50FPS_10BIT_LINEAR,
		    1054, 18982, 1, gc2053_1280x960_50fps),
	GC2053_MODE(GC2053_2LANE_1280X720_60FPS_10BIT_LINEAR,
		    812, 20525, 1, gc2053_1280x720_60fps),
};

static const u16 gc2053_addrs[] = { 0x37, 0 };

static int gc2053_read_chip_id(struct k230_sensor *sensor, u32 *id)
{
	u64 hi = 0, lo = 0;
	int ret;

	ret = k230_cci_read(sensor->regmap, GC2053_REG_ID_H, &hi);
	if (ret)
		return ret;
	ret = k230_cci_read(sensor->regmap, GC2053_REG_ID_L, &lo);
	if (ret)
		return ret;

	*id = ((u32)hi << 8) | (u32)lo;
	return 0;
}

static int gc2053_write_table(struct k230_sensor *sensor,
			      const struct k230_reg *regs)
{
	int err = 0;

	if (!regs)
		return -EINVAL;
	for (; regs->addr || regs->val; regs++)
		cci_write(sensor->regmap, CCI_REG8(regs->addr), regs->val, &err);
	return err;
}

static int gc2053_set_mode(struct k230_sensor *sensor,
			   const struct k230_sensor_mode *mode)
{
	const struct k230_reg *regs;

	regs = sensor->port->chip_clk ? mode->regs : mode->regs_xtal;
	return gc2053_write_table(sensor, regs);
}

static int gc2053_s_stream(struct k230_sensor *sensor, bool on)
{
	int err = 0;

	cci_write(sensor->regmap, GC2053_REG_PAGE, 0x00, &err);
	cci_write(sensor->regmap, GC2053_REG_CTRL, on ? 0x81 : 0x11, &err);
	if (on)
		cci_write(sensor->regmap, GC2053_REG_CTRL, 0x91, &err);
	return err;
}

/* Same rows as libvvcam regValTable / gainLevelTable. Sentinel stops the scan. */
static const u8 gc2053_again_reg[][4] = {
	{ 0x00, 0x00, 0x01, 0x00 }, { 0x00, 0x10, 0x01, 0x0c },
	{ 0x00, 0x20, 0x01, 0x1b }, { 0x00, 0x30, 0x01, 0x2c },
	{ 0x00, 0x40, 0x01, 0x3f }, { 0x00, 0x50, 0x02, 0x16 },
	{ 0x00, 0x60, 0x02, 0x35 }, { 0x00, 0x70, 0x03, 0x16 },
	{ 0x00, 0x80, 0x04, 0x02 }, { 0x00, 0x90, 0x04, 0x31 },
	{ 0x00, 0xa0, 0x05, 0x32 }, { 0x00, 0xb0, 0x06, 0x35 },
	{ 0x00, 0xc0, 0x08, 0x04 }, { 0x00, 0x5a, 0x09, 0x19 },
	{ 0x00, 0x83, 0x0b, 0x0f }, { 0x00, 0x93, 0x0d, 0x12 },
	{ 0x00, 0x84, 0x10, 0x00 }, { 0x00, 0x94, 0x12, 0x3a },
	{ 0x01, 0x2c, 0x1a, 0x02 }, { 0x01, 0x3c, 0x1b, 0x20 },
	{ 0x00, 0x8c, 0x20, 0x0f }, { 0x00, 0x9c, 0x26, 0x07 },
	{ 0x02, 0x64, 0x36, 0x21 }, { 0x02, 0x74, 0x37, 0x3a },
	{ 0x00, 0xc6, 0x3d, 0x02 }, { 0x00, 0xdc, 0x3f, 0x3f },
	{ 0x02, 0x85, 0x3f, 0x3f }, { 0x02, 0x95, 0x3f, 0x3f },
	{ 0x00, 0xce, 0x3f, 0x3f },
};

static const u32 gc2053_again_level[] = {
	64, 74, 89, 102, 127, 147, 177, 203, 260, 300, 361, 415, 504, 581,
	722, 832, 1027, 1182, 1408, 1621, 1990, 2291, 2850, 3282, 4048,
	5180, 5500, 6744, 7073, 0xffffffff,
};

static int gc2053_set_exposure(struct k230_sensor *sensor, u32 lines, u32 *applied)
{
	int err = 0;

	if (lines < 1)
		lines = 1;
	if (lines > 0x3fff)
		lines = 0x3fff;
	*applied = lines;
	if (sensor->exp_line == lines)
		return 0;
	cci_write(sensor->regmap, CCI_REG8(0x0003), (lines >> 8) & 0x3f, &err);
	cci_write(sensor->regmap, CCI_REG8(0x0004), lines & 0xff, &err);
	if (!err)
		sensor->exp_line = lines;
	return err;
}

static int gc2053_set_again(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	u32 again, dgain, i;
	int err = 0;

	gain_x1000 = k230_clamp_u32(gain_x1000, 1000, 50000);
	again = (gain_x1000 * 64 + 500) / 1000;
	*applied = DIV_ROUND_CLOSEST(again * 1000, 64);
	if (sensor->again_code == again)
		return 0;
	for (i = 0; i < ARRAY_SIZE(gc2053_again_level) - 1; i++) {
		if (gc2053_again_level[i] <= again && again < gc2053_again_level[i + 1])
			break;
	}
	if (i >= ARRAY_SIZE(gc2053_again_reg))
		return -EINVAL;
	dgain = (again << 6) / gc2053_again_level[i];
	cci_write(sensor->regmap, CCI_REG8(0x00b4), gc2053_again_reg[i][0], &err);
	cci_write(sensor->regmap, CCI_REG8(0x00b3), gc2053_again_reg[i][1], &err);
	cci_write(sensor->regmap, CCI_REG8(0x00b8), gc2053_again_reg[i][2], &err);
	cci_write(sensor->regmap, CCI_REG8(0x00b9), gc2053_again_reg[i][3], &err);
	cci_write(sensor->regmap, CCI_REG8(0x00b1), dgain >> 6, &err);
	cci_write(sensor->regmap, CCI_REG8(0x00b2), (dgain & 0x3f) << 2, &err);
	if (!err)
		sensor->again_code = again;
	return err;
}

static int gc2053_set_dgain(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	return k230_dgain_cache(sensor, gain_x1000, applied);
}

static int gc2053_set_vts(struct k230_sensor *sensor, u32 vts)
{
	int err = 0;

	if (vts < 1)
		vts = 1;
	if (vts > 0xffff)
		vts = 0xffff;
	sensor->frame_len = vts;
	cci_write(sensor->regmap, CCI_REG8(0x0041), (vts >> 8) & 0xff, &err);
	cci_write(sensor->regmap, CCI_REG8(0x0042), vts & 0xff, &err);
	return err;
}

static const struct k230_sensor_ops gc2053_ops = {
	.read_chip_id = gc2053_read_chip_id,
	.set_mode = gc2053_set_mode,
	.s_stream = gc2053_s_stream,
	.set_exposure = gc2053_set_exposure,
	.set_again = gc2053_set_again,
	.set_dgain = gc2053_set_dgain,
	.set_vts = gc2053_set_vts,
	.group_hold = k230_hold_noop,
};

const struct k230_sensor_desc gc2053_desc = {
	.name = "gc2053",
	.i2c_addrs = gc2053_addrs,
	.chip_id = GC2053_CHIP_ID,
	.chip_id_mask = 0xffff,
	.reg_addr_bits = 8,
	.modes = gc2053_modes,
	.num_modes = ARRAY_SIZE(gc2053_modes),
	.power_on_delay_us = 1000,
	.bayer = { K230_BAYER_RGGB, K230_BAYER_RGGB, K230_BAYER_RGGB, K230_BAYER_RGGB },
	.ops = &gc2053_ops,
};
