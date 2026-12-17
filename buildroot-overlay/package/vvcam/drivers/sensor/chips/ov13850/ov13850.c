// SPDX-License-Identifier: GPL-2.0
/*
 * OV13850 identity. Address 0x10, ID 0x300a/0x300b = 0xd850.
 * MCLK is PLL1/4 divided by 8 (74.25 MHz). Linear modes are the RTOS
 * CSI0 list: one 2-lane 3840x2160 and five 4-lane modes. PHY bin 800M
 * is stored as a 400 MHz link frequency.
 * Tables are in ov13850_regs.c. The 2-lane table is the libvvcam one.
 * 4-lane tables are from RTOS. 1080p60 and 2112x1568 at 60 fps share
 * the 30 fps tables. Both clock pointers use the same table.
 */

#include <linux/module.h>
#include <media/v4l2-cci.h>

#include "k230_sensor.h"
#include "k230_sensor_ae.h"

#define OV13850_CHIP_ID		0xd850
#define OV13850_REG_ID_H	CCI_REG8(0x300a)
#define OV13850_REG_ID_L	CCI_REG8(0x300b)
#define OV13850_REG_STREAM	CCI_REG8(0x0100)
#define OV13850_REG_VFLIP	CCI_REG8(0x3820)
#define OV13850_REG_HMIRROR	CCI_REG8(0x3821)
#define OV13850_REG_ISP_CTRL	CCI_REG8(0x5100)
#define OV13850_FLIP_BIT	0x04
#define OV13850_MCLK_SEL	9
#define OV13850_MCLK_DIV	8
#define OV13850_LINK_FREQ	400000000ULL

extern const struct k230_reg ov13850_3840x2160_7fps[];
extern const struct k230_reg ov13850_3840x2160_27fps[];
extern const struct k230_reg ov13850_1920x1080_30fps[];
extern const struct k230_reg ov13850_2112x1568_30fps[];

#define OV13850_MODE(_type, _vts, _line, _regs) {		\
	K230_FIELDS(_type),					\
	.link_freq = OV13850_LINK_FREQ,				\
	.mclk = { .sel = OV13850_MCLK_SEL, .div = OV13850_MCLK_DIV }, \
	.needs_soc_mclk = false,				\
	.bit_width = 10,					\
	.phy_freq_mhz = 800,					\
	.vts = (_vts),						\
	.line_time_ns = (_line),				\
	.exp_min = 1,						\
	.exp_max_margin = 12,					\
	.again_min_x1000 = 1000,				\
	.again_max_x1000 = 63938,				\
	.dgain_min_x1000 = 1000,				\
	.dgain_max_x1000 = 1000,				\
	.gain_min_x1000 = 1000,					\
	.gain_max_x1000 = 63938,				\
	.int_time_delay_frame = 2,				\
	.gain_delay_frame = 2,					\
	.regs = (_regs),					\
	.regs_xtal = (_regs),					\
}

static const struct k230_sensor_mode ov13850_modes[] = {
	OV13850_MODE(OV13850_2LANE_3840X2160_7FPS_10BIT_LINEAR,
		     2336, 61155, ov13850_3840x2160_7fps),
	OV13850_MODE(OV13850_4LANE_3840X2160_27FPS_10BIT_LINEAR,
		     2336, 15500, ov13850_3840x2160_27fps),
	OV13850_MODE(OV13850_4LANE_1920X1080_30FPS_10BIT_LINEAR,
		     3333, 10000, ov13850_1920x1080_30fps),
	OV13850_MODE(OV13850_4LANE_1920X1080_60FPS_10BIT_LINEAR,
		     1667, 10000, ov13850_1920x1080_30fps),
	OV13850_MODE(OV13850_4LANE_2112X1568_30FPS_10BIT_LINEAR,
		     3333, 10000, ov13850_2112x1568_30fps),
	OV13850_MODE(OV13850_4LANE_2112X1568_60FPS_10BIT_LINEAR,
		     1667, 10000, ov13850_2112x1568_30fps),
};

static const u16 ov13850_addrs[] = { 0x10, 0 };

static int ov13850_read_chip_id(struct k230_sensor *sensor, u32 *id)
{
	u64 hi = 0, lo = 0;
	int ret;

	ret = k230_cci_read(sensor->regmap, OV13850_REG_ID_H, &hi);
	if (ret)
		return ret;
	ret = k230_cci_read(sensor->regmap, OV13850_REG_ID_L, &lo);
	if (ret)
		return ret;

	*id = ((u32)hi << 8) | (u32)lo;
	return 0;
}

static int ov13850_write_table(struct k230_sensor *sensor,
			       const struct k230_reg *regs)
{
	int err = 0;

	if (!regs)
		return -EINVAL;
	for (; regs->addr || regs->val; regs++) {
		if (regs->addr == 0x3820)
			sensor->flip_base = regs->val;
		else if (regs->addr == 0x3821)
			sensor->mirror_base = regs->val;
		cci_write(sensor->regmap, CCI_REG8(regs->addr), regs->val, &err);
	}
	return err;
}

/* Clear the table's mirror bits, then set them from the user flags. */
static int ov13850_apply_orient(struct k230_sensor *sensor, bool hflip, bool vflip)
{
	u8 v = sensor->flip_base & (u8)~OV13850_FLIP_BIT;
	u8 h = sensor->mirror_base & (u8)~OV13850_FLIP_BIT;
	int err = 0;

	if (vflip)
		v |= OV13850_FLIP_BIT;
	if (hflip)
		h |= OV13850_FLIP_BIT;
	cci_write(sensor->regmap, OV13850_REG_VFLIP, v, &err);
	cci_write(sensor->regmap, OV13850_REG_HMIRROR, h, &err);
	return err;
}

static int ov13850_set_mode(struct k230_sensor *sensor,
			    const struct k230_sensor_mode *mode)
{
	const struct k230_reg *regs;
	int err;

	regs = sensor->port->chip_clk ? mode->regs : mode->regs_xtal;
	sensor->flip_base = 0;
	sensor->mirror_base = 0;
	err = ov13850_write_table(sensor, regs);
	if (err)
		return err;
	return ov13850_apply_orient(sensor, sensor->hflip, sensor->vflip);
}

static int ov13850_s_stream(struct k230_sensor *sensor, bool on)
{
	int err = 0;

	if (on) {
		cci_write(sensor->regmap, OV13850_REG_STREAM, 0x01, &err);
		cci_write(sensor->regmap, OV13850_REG_ISP_CTRL, 0x80, &err);
		return err;
	}
	cci_write(sensor->regmap, OV13850_REG_STREAM, 0x00, &err);
	return err;
}

static int ov13850_set_exposure(struct k230_sensor *sensor, u32 lines, u32 *applied)
{
	return k230_ov_exposure(sensor, 0x3500, 3, lines, 1, applied);
}

static int ov13850_set_again(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	return k230_ov_again(sensor, 0x350a, gain_x1000, 1000, 63938, 0x3ff,
			     applied);
}

static int ov13850_set_dgain(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	return k230_dgain_cache(sensor, gain_x1000, applied);
}

static int ov13850_set_vts(struct k230_sensor *sensor, u32 vts)
{
	return k230_ov_vts(sensor, vts);
}

static const struct k230_sensor_ops ov13850_ops = {
	.read_chip_id = ov13850_read_chip_id,
	.set_mode = ov13850_set_mode,
	.s_stream = ov13850_s_stream,
	.set_exposure = ov13850_set_exposure,
	.set_again = ov13850_set_again,
	.set_dgain = ov13850_set_dgain,
	.set_vts = ov13850_set_vts,
	.group_hold = k230_hold_noop,
	.set_flip = ov13850_apply_orient,
};

const struct k230_sensor_desc ov13850_desc = {
	.name = "ov13850",
	.i2c_addrs = ov13850_addrs,
	.chip_id = OV13850_CHIP_ID,
	.chip_id_mask = 0xffff,
	.reg_addr_bits = 16,
	.modes = ov13850_modes,
	.num_modes = ARRAY_SIZE(ov13850_modes),
	.power_on_delay_us = 2000,
	.bayer = { K230_BAYER_BGGR, K230_BAYER_BGGR, K230_BAYER_BGGR, K230_BAYER_BGGR },
	.ops = &ov13850_ops,
};
