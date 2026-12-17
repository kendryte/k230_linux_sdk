// SPDX-License-Identifier: GPL-2.0
/*
 * GC2093 identity and the one mode table shared by every CSI port.
 * Register tables are generated from vvcam/src/gc2093.c into gc2093_regs.c.
 * chip_clk uses the 23.76 MHz tables. A board crystal uses the 24 MHz tables.
 *
 * link_freq follows the two rates already listed on this board:
 * 297 MHz for 1080p15/30, 396 MHz (792 Mbps, the table comment on the
 * faster modes) for 1080p60 / 960p90 / 720p90. libvvcam only stores the
 * PHY bin VVCAM_SENSOR_1200M and does not carry a Hz value.
 */

#include <linux/module.h>
#include <media/v4l2-cci.h>

#include "k230_sensor.h"

#define GC2093_CHIP_ID		0x2093
#define GC2093_REG_CHIP_ID_H	CCI_REG8(0x03f0)
#define GC2093_REG_CHIP_ID_L	CCI_REG8(0x03f1)
#define GC2093_REG_ORIENT	CCI_REG8(0x0017)
#define GC2093_REG_SW_RESET	CCI_REG8(0x03fe)
#define GC2093_REG_TEST		CCI_REG8(0x008c)
#define GC2093_REG_EXP_H	CCI_REG8(0x0003)
#define GC2093_REG_EXP_L	CCI_REG8(0x0004)
#define GC2093_REG_VTS_H	CCI_REG8(0x0041)
#define GC2093_REG_VTS_L	CCI_REG8(0x0042)
#define GC2093_AGAIN_MIN	1000
#define GC2093_AGAIN_MAX	63984

/* sel 9 = PLL1/4, div 25 = 23.76 MHz. Same as vvcam/src/gc2093.c mode 0. */
#define GC2093_MCLK_SEL		9
#define GC2093_MCLK_DIV		25

#define GC2093_LINK_297MHZ	297000000ULL
#define GC2093_LINK_396MHZ	396000000ULL

#define GC2093_MODE(_type, _link, _vts, _line_ns, _regs, _xtal) { \
	K230_FIELDS(_type),					\
	.link_freq = (_link),					\
	.mclk = { .sel = GC2093_MCLK_SEL, .div = GC2093_MCLK_DIV }, \
	.needs_soc_mclk = false,				\
	.bit_width = 10,					\
	.phy_freq_mhz = 1200,					\
	.vts = (_vts),						\
	.line_time_ns = (_line_ns),				\
	.exp_min = 1,						\
	.exp_max_margin = 1,					\
	.again_min_x1000 = 1000,				\
	.again_max_x1000 = 63984,				\
	.dgain_min_x1000 = 1000,				\
	.dgain_max_x1000 = 63984,				\
	.gain_min_x1000 = 1000,					\
	.gain_max_x1000 = 18000,				\
	.int_time_delay_frame = 2,				\
	.gain_delay_frame = 2,					\
	.regs = (_regs),					\
	.regs_xtal = (_xtal),					\
}

extern const struct k230_reg gc2093_1920x1080_30fps[];
extern const struct k230_reg gc2093_mipi2lane_1080p_60fps_linear[];
extern const struct k230_reg gc2093_mipi2lane_960p_90fps_linear[];
extern const struct k230_reg gc2093_mipi2lane_720p_90fps_linear[];
extern const struct k230_reg gc2093_1920x1080_15fps[];
extern const struct k230_reg gc2093_mipi2lane_1080p_30fps_mclk_24m_linear[];
extern const struct k230_reg gc2093_mipi2lane_1080p_60fps_mclk_24m_linear[];
extern const struct k230_reg gc2093_mipi2lane_960p_90fps_mclk_24m_linear[];
extern const struct k230_reg gc2093_mipi2lane_720p_90fps_mclk_24m_linear[];

static const struct k230_sensor_mode gc2093_modes[] = {
	GC2093_MODE(GC2093_1920X1080_30FPS_10BIT_LINEAR,
		    GC2093_LINK_297MHZ, 1206, 27652,
		    gc2093_1920x1080_30fps,
		    gc2093_mipi2lane_1080p_30fps_mclk_24m_linear),
	GC2093_MODE(GC2093_1920X1080_60FPS_10BIT_LINEAR,
		    GC2093_LINK_396MHZ, 1218, 13683,
		    gc2093_mipi2lane_1080p_60fps_linear,
		    gc2093_mipi2lane_1080p_60fps_mclk_24m_linear),
	GC2093_MODE(GC2093_1280X960_90FPS_10BIT_LINEAR,
		    GC2093_LINK_396MHZ, 1072, 10369,
		    gc2093_mipi2lane_960p_90fps_linear,
		    gc2093_mipi2lane_960p_90fps_mclk_24m_linear),
	GC2093_MODE(GC2093_1280X720_90FPS_10BIT_LINEAR,
		    GC2093_LINK_396MHZ, 837, 13273,
		    gc2093_mipi2lane_720p_90fps_linear,
		    gc2093_mipi2lane_720p_90fps_mclk_24m_linear),
	GC2093_MODE(GC2093_1920X1080_15FPS_10BIT_LINEAR,
		    GC2093_LINK_297MHZ, 2412, 27778,
		    gc2093_1920x1080_15fps, gc2093_1920x1080_15fps),
};

static const u16 gc2093_addrs[] = { 0x37, 0x7e, 0 };

static int gc2093_read_chip_id(struct k230_sensor *sensor, u32 *id)
{
	u64 hi = 0, lo = 0;
	int ret;

	ret = k230_cci_read(sensor->regmap, GC2093_REG_CHIP_ID_H, &hi);
	if (ret)
		return ret;
	ret = k230_cci_read(sensor->regmap, GC2093_REG_CHIP_ID_L, &lo);
	if (ret)
		return ret;

	*id = ((u32)hi << 8) | (u32)lo;
	return 0;
}

static int gc2093_write_table(struct k230_sensor *sensor,
			     const struct k230_reg *regs)
{
	int err = 0;

	if (!regs)
		return -EINVAL;
	for (; regs->addr || regs->val; regs++)
		cci_write(sensor->regmap, CCI_REG8(regs->addr), regs->val, &err);
	return err;
}

static int gc2093_set_flip(struct k230_sensor *sensor, bool hflip, bool vflip)
{
	u8 orient = 0;
	int err = 0;

	if (hflip)
		orient |= 0x01;
	if (vflip)
		orient |= 0x02;
	cci_write(sensor->regmap, GC2093_REG_ORIENT, orient, &err);
	return err;
}

static int gc2093_set_mode(struct k230_sensor *sensor,
			   const struct k230_sensor_mode *mode)
{
	const struct k230_reg *regs;
	int err;

	sensor->exp_line = 0;
	sensor->again_code = 0;
	regs = sensor->port->chip_clk ? mode->regs : mode->regs_xtal;
	err = gc2093_write_table(sensor, regs);
	if (err)
		return err;
	return gc2093_set_flip(sensor, sensor->hflip, sensor->vflip);
}

static int gc2093_s_stream(struct k230_sensor *sensor, bool on)
{
	int err = 0;

	if (on)
		return 0;
	cci_write(sensor->regmap, GC2093_REG_ORIENT, 0, &err);
	/* 0x03fe = 0xf0 has to be written three times. The mode tables do
	 * the same, and one write does not latch the soft reset.
	 */
	cci_write(sensor->regmap, GC2093_REG_SW_RESET, 0xf0, &err);
	cci_write(sensor->regmap, GC2093_REG_SW_RESET, 0xf0, &err);
	cci_write(sensor->regmap, GC2093_REG_SW_RESET, 0xf0, &err);
	return err;
}

static int gc2093_set_test_pattern(struct k230_sensor *sensor, u32 index)
{
	int err = 0;

	/* GC2093 0x008c bit0 enables the on-chip color bar. 0 keeps the image. */
	cci_write(sensor->regmap, GC2093_REG_TEST, index ? 0x01 : 0x00, &err);
	return err;
}

/* Same coarse steps as vvcam/src/gc2093.c. Index i covers
 * [gainLevelTable[i], gainLevelTable[i + 1]).
 */
static const u8 gc2093_again_reg[25][7] = {
	{ 0x00, 0x01, 0x00, 0x08, 0x10, 0x08, 0x0a },
	{ 0x10, 0x01, 0x0c, 0x08, 0x10, 0x08, 0x0a },
	{ 0x20, 0x01, 0x1b, 0x08, 0x10, 0x08, 0x0a },
	{ 0x30, 0x01, 0x2c, 0x08, 0x11, 0x08, 0x0c },
	{ 0x40, 0x01, 0x3f, 0x08, 0x12, 0x08, 0x0e },
	{ 0x50, 0x02, 0x16, 0x08, 0x14, 0x08, 0x12 },
	{ 0x60, 0x02, 0x35, 0x08, 0x15, 0x08, 0x14 },
	{ 0x70, 0x03, 0x16, 0x08, 0x17, 0x08, 0x18 },
	{ 0x80, 0x04, 0x02, 0x08, 0x18, 0x08, 0x1a },
	{ 0x90, 0x04, 0x31, 0x08, 0x19, 0x08, 0x1c },
	{ 0xa0, 0x05, 0x32, 0x08, 0x1b, 0x08, 0x20 },
	{ 0xb0, 0x06, 0x35, 0x08, 0x1c, 0x08, 0x22 },
	{ 0xc0, 0x08, 0x04, 0x08, 0x1e, 0x08, 0x26 },
	{ 0x5a, 0x09, 0x19, 0x08, 0x1c, 0x08, 0x26 },
	{ 0x83, 0x0b, 0x0f, 0x08, 0x1c, 0x08, 0x26 },
	{ 0x93, 0x0d, 0x12, 0x08, 0x1f, 0x08, 0x28 },
	{ 0x84, 0x10, 0x00, 0x0b, 0x20, 0x08, 0x2a },
	{ 0x94, 0x12, 0x3a, 0x0b, 0x22, 0x08, 0x2e },
	{ 0x5d, 0x1a, 0x02, 0x0b, 0x27, 0x08, 0x38 },
	{ 0x9b, 0x1b, 0x20, 0x0b, 0x28, 0x08, 0x3a },
	{ 0x8c, 0x20, 0x0f, 0x0b, 0x2a, 0x08, 0x3e },
	{ 0x9c, 0x26, 0x07, 0x12, 0x2d, 0x08, 0x44 },
	{ 0xb6, 0x36, 0x21, 0x12, 0x2d, 0x08, 0x44 },
	{ 0xad, 0x37, 0x3a, 0x12, 0x2d, 0x08, 0x44 },
	{ 0xbd, 0x3d, 0x02, 0x12, 0x2d, 0x08, 0x44 },
};

static const u32 gc2093_again_level[] = {
	64, 76, 91, 107, 125, 147, 177, 211, 248, 297, 356, 425, 504,
	599, 709, 836, 978, 1153, 1647, 1651, 1935, 2292, 3239, 3959,
	4686, 0xffffffff,
};

/* The old driver has no group-hold register. The call keeps the order. */
static int gc2093_group_hold(struct k230_sensor *sensor, bool on)
{
	(void)sensor;
	(void)on;
	return 0;
}

static int gc2093_set_exposure(struct k230_sensor *sensor, u32 lines,
			       u32 *applied)
{
	int err = 0;

	if (lines < 1)
		lines = 1;
	if (lines > 0x3fff)
		lines = 0x3fff;
	*applied = lines;
	if (sensor->exp_line == lines)
		return 0;
	cci_write(sensor->regmap, GC2093_REG_EXP_H, (lines >> 8) & 0x3f, &err);
	cci_write(sensor->regmap, GC2093_REG_EXP_L, lines & 0xff, &err);
	if (!err)
		sensor->exp_line = lines;
	return err;
}

static int gc2093_set_again(struct k230_sensor *sensor, u32 gain_x1000,
			    u32 *applied)
{
	u32 again, dgain, i;
	int err = 0;

	if (gain_x1000 < GC2093_AGAIN_MIN)
		gain_x1000 = GC2093_AGAIN_MIN;
	if (gain_x1000 > GC2093_AGAIN_MAX)
		gain_x1000 = GC2093_AGAIN_MAX;
	/* (uint32_t)(gain * 64 + 0.5) from the old driver. */
	again = (gain_x1000 * 64 + 500) / 1000;
	*applied = DIV_ROUND_CLOSEST(again * 1000, 64);
	if (sensor->again_code == again)
		return 0;
	for (i = 0; i < ARRAY_SIZE(gc2093_again_level) - 1; i++) {
		if (gc2093_again_level[i] <= again &&
		    again < gc2093_again_level[i + 1])
			break;
	}
	if (i >= ARRAY_SIZE(gc2093_again_reg))
		return -EINVAL;
	dgain = (again << 6) / gc2093_again_level[i];
	cci_write(sensor->regmap, CCI_REG8(0x00b3), gc2093_again_reg[i][0], &err);
	cci_write(sensor->regmap, CCI_REG8(0x00b8), gc2093_again_reg[i][1], &err);
	cci_write(sensor->regmap, CCI_REG8(0x00b9), gc2093_again_reg[i][2], &err);
	cci_write(sensor->regmap, CCI_REG8(0x0155), gc2093_again_reg[i][3], &err);
	cci_write(sensor->regmap, CCI_REG8(0x031d), 0x2d, &err);
	cci_write(sensor->regmap, CCI_REG8(0x00c2), gc2093_again_reg[i][4], &err);
	cci_write(sensor->regmap, CCI_REG8(0x00cf), gc2093_again_reg[i][5], &err);
	cci_write(sensor->regmap, CCI_REG8(0x00d9), gc2093_again_reg[i][6], &err);
	cci_write(sensor->regmap, CCI_REG8(0x031d), 0x28, &err);
	cci_write(sensor->regmap, CCI_REG8(0x00b1), dgain >> 6, &err);
	cci_write(sensor->regmap, CCI_REG8(0x00b2), (dgain & 0x3f) << 2, &err);
	if (!err)
		sensor->again_code = again;
	return err;
}

/* The old set_digital_gain() writes nothing. */
static int gc2093_set_dgain(struct k230_sensor *sensor, u32 gain_x1000,
			    u32 *applied)
{
	(void)sensor;
	if (gain_x1000 < GC2093_AGAIN_MIN)
		gain_x1000 = GC2093_AGAIN_MIN;
	if (gain_x1000 > GC2093_AGAIN_MAX)
		gain_x1000 = GC2093_AGAIN_MAX;
	*applied = gain_x1000;
	return 0;
}

static int gc2093_set_vts(struct k230_sensor *sensor, u32 vts)
{
	int err = 0;

	if (vts < 1)
		vts = 1;
	if (vts > 0xffff)
		vts = 0xffff;
	cci_write(sensor->regmap, GC2093_REG_VTS_H, (vts >> 8) & 0xff, &err);
	cci_write(sensor->regmap, GC2093_REG_VTS_L, vts & 0xff, &err);
	return err;
}

static const struct k230_sensor_ops gc2093_ops = {
	.read_chip_id = gc2093_read_chip_id,
	.set_mode = gc2093_set_mode,
	.s_stream = gc2093_s_stream,
	.set_test_pattern = gc2093_set_test_pattern,
	.set_exposure = gc2093_set_exposure,
	.set_again = gc2093_set_again,
	.set_dgain = gc2093_set_dgain,
	.set_vts = gc2093_set_vts,
	.group_hold = gc2093_group_hold,
	.set_flip = gc2093_set_flip,
};

const struct k230_sensor_desc gc2093_desc = {
	.name = "gc2093",
	.i2c_addrs = gc2093_addrs,
	.chip_id = GC2093_CHIP_ID,
	.chip_id_mask = 0xffff,
	.reg_addr_bits = 16,
	.modes = gc2093_modes,
	.num_modes = ARRAY_SIZE(gc2093_modes),
	.power_on_delay_us = 1000,
	.bayer = { K230_BAYER_RGGB, K230_BAYER_GRBG, K230_BAYER_GBRG, K230_BAYER_BGGR },
	.ops = &gc2093_ops,
};
