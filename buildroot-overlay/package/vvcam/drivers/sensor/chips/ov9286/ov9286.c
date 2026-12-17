// SPDX-License-Identifier: GPL-2.0
/*
 * OV9286 identity from the RTOS driver. Address 0x60, ID
 * 0x300a/0x300b = 0x9286. Both modes are 1280x720 on 2 lanes.
 * MCLK is PLL0/4 divided by 16 (25 MHz).
 * Register tables are in ov9286_regs.c. The 30 fps chip-clock table is
 * 25 MHz. 60 fps has one table for both clocks.
 */

#include <linux/delay.h>
#include <linux/module.h>
#include <media/v4l2-cci.h>

#include "k230_sensor.h"
#include "k230_sensor_ae.h"

#define OV9286_CHIP_ID		0x9286
#define OV9286_REG_ID_H		CCI_REG8(0x300a)
#define OV9286_REG_ID_L		CCI_REG8(0x300b)
#define OV9286_REG_RESET	CCI_REG8(0x0103)
#define OV9286_REG_STREAM	CCI_REG8(0x0100)

extern const struct k230_reg ov9286_1280x720_30fps[];
extern const struct k230_reg ov9286_1280x720_30fps_xtal[];
extern const struct k230_reg ov9286_1280x720_60fps[];

#define OV9286_MODE(_type, _vts, _line, _margin, _regs, _xtal) { \
	K230_FIELDS(_type),					\
	.link_freq = 297000000ULL,				\
	.mclk = { .sel = 5, .div = 16 },			\
	.needs_soc_mclk = false,				\
	.bit_width = 10,					\
	.phy_freq_mhz = 800,					\
	.vts = (_vts),						\
	.line_time_ns = (_line),				\
	.exp_min = 1,						\
	.exp_max_margin = (_margin),				\
	.again_min_x1000 = 1000,				\
	.again_max_x1000 = 15938,				\
	.dgain_min_x1000 = 1000,				\
	.dgain_max_x1000 = 1000,				\
	.gain_min_x1000 = 1000,					\
	.gain_max_x1000 = 15938,				\
	.int_time_delay_frame = 0,				\
	.gain_delay_frame = 0,					\
	.regs = (_regs),					\
	.regs_xtal = (_xtal),					\
}

static const struct k230_sensor_mode ov9286_modes[] = {
	OV9286_MODE(OV9286_2LANE_1280X720_30FPS_10BIT_LINEAR,
		    2193, 15200, 2028,
		    ov9286_1280x720_30fps, ov9286_1280x720_30fps_xtal),
	OV9286_MODE(OV9286_2LANE_1280X720_60FPS_10BIT_LINEAR,
		    1915, 8700, 1628,
		    ov9286_1280x720_60fps, ov9286_1280x720_60fps),
};

static const u16 ov9286_addrs[] = { 0x60, 0 };

static int ov9286_read_chip_id(struct k230_sensor *sensor, u32 *id)
{
	u64 hi = 0, lo = 0;
	int ret;

	ret = k230_cci_read(sensor->regmap, OV9286_REG_ID_H, &hi);
	if (ret)
		return ret;
	ret = k230_cci_read(sensor->regmap, OV9286_REG_ID_L, &lo);
	if (ret)
		return ret;

	*id = ((u32)hi << 8) | (u32)lo;
	return 0;
}

static int ov9286_write_table(struct k230_sensor *sensor,
			      const struct k230_reg *regs)
{
	int err = 0;

	if (!regs)
		return -EINVAL;
	for (; regs->addr || regs->val; regs++)
		cci_write(sensor->regmap, CCI_REG8(regs->addr), regs->val, &err);
	return err;
}

static int ov9286_set_mode(struct k230_sensor *sensor,
			   const struct k230_sensor_mode *mode)
{
	const struct k230_reg *regs;
	int ignored = 0;
	int err = 0;

	regs = sensor->port->chip_clk ? mode->regs : mode->regs_xtal;
	cci_write(sensor->regmap, OV9286_REG_RESET, 0x01, &ignored);
	usleep_range(20000, 21000);
	err = ov9286_write_table(sensor, regs);
	if (err)
		return err;
	usleep_range(20000, 21000);
	cci_write(sensor->regmap, OV9286_REG_STREAM, 0x00, &err);
	return err;
}

static int ov9286_s_stream(struct k230_sensor *sensor, bool on)
{
	int err = 0;

	cci_write(sensor->regmap, OV9286_REG_STREAM, on ? 0x01 : 0x00, &err);
	return err;
}

static int ov9286_set_exposure(struct k230_sensor *sensor, u32 lines, u32 *applied)
{
	return k230_ov_exposure(sensor, 0x3500, 3, lines, 1, applied);
}

static int ov9286_set_again(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	return k230_ov_again(sensor, 0x3508, gain_x1000, 1000, 15938, 0xff,
			     applied);
}

static int ov9286_set_dgain(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	return k230_dgain_cache(sensor, gain_x1000, applied);
}

static int ov9286_set_vts(struct k230_sensor *sensor, u32 vts)
{
	return k230_ov_vts(sensor, vts);
}

static const struct k230_sensor_ops ov9286_ops = {
	.read_chip_id = ov9286_read_chip_id,
	.set_mode = ov9286_set_mode,
	.s_stream = ov9286_s_stream,
	.set_exposure = ov9286_set_exposure,
	.set_again = ov9286_set_again,
	.set_dgain = ov9286_set_dgain,
	.set_vts = ov9286_set_vts,
	.group_hold = k230_hold_noop,
};

const struct k230_sensor_desc ov9286_desc = {
	.name = "ov9286",
	.i2c_addrs = ov9286_addrs,
	.chip_id = OV9286_CHIP_ID,
	.chip_id_mask = 0xffff,
	.reg_addr_bits = 16,
	.modes = ov9286_modes,
	.num_modes = ARRAY_SIZE(ov9286_modes),
	.power_on_delay_us = 1000,
	.bayer = { K230_BAYER_BGGR, K230_BAYER_BGGR, K230_BAYER_BGGR, K230_BAYER_BGGR },
	.ops = &ov9286_ops,
};
