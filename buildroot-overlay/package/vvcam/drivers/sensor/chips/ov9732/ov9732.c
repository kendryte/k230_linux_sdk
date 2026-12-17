// SPDX-License-Identifier: GPL-2.0
/*
 * OV9732 identity from the RTOS driver. Address 0x36, the same address
 * as OV5647, which is probed first. ID 0x300a/0x300b = 0x9732.
 * The one mode is 1280x720 at 30 fps on 1 lane. Optional SoC MCLK is
 * PLL0/4 divided by 25 (16 MHz).
 * Register tables are in ov9732_regs.c. The chip-clock table is 16 MHz.
 */

#include <linux/delay.h>
#include <linux/module.h>
#include <media/v4l2-cci.h>

#include "k230_sensor.h"
#include "k230_sensor_ae.h"

#define OV9732_CHIP_ID		0x9732
#define OV9732_REG_ID_H		CCI_REG8(0x300a)
#define OV9732_REG_ID_L		CCI_REG8(0x300b)
#define OV9732_REG_RESET	CCI_REG8(0x0103)
#define OV9732_REG_STREAM	CCI_REG8(0x0100)

extern const struct k230_reg ov9732_1280x720_30fps[];
extern const struct k230_reg ov9732_1280x720_30fps_xtal[];

static const struct k230_sensor_mode ov9732_modes[] = {
	{
		K230_FIELDS(OV9732_1LANE_1280X720_30FPS_10BIT_LINEAR),
		.link_freq = 297000000ULL,
		.mclk = { .sel = 5, .div = 25 },
		.needs_soc_mclk = false,
		.bit_width = 10,
		.phy_freq_mhz = 800,
		.vts = 818,
		.line_time_ns = 40750,
		.exp_min = 1,
		.exp_max_margin = 1,
		.again_min_x1000 = 1000,
		.again_max_x1000 = 63938,
		.dgain_min_x1000 = 1000,
		.dgain_max_x1000 = 1000,
		.gain_min_x1000 = 1000,
		.gain_max_x1000 = 15938,
		.int_time_delay_frame = 2,
		.gain_delay_frame = 2,
		.regs = ov9732_1280x720_30fps,
		.regs_xtal = ov9732_1280x720_30fps_xtal,
	},
};

static const u16 ov9732_addrs[] = { 0x36, 0 };

static int ov9732_read_chip_id(struct k230_sensor *sensor, u32 *id)
{
	u64 hi = 0, lo = 0;
	int ret;

	ret = k230_cci_read(sensor->regmap, OV9732_REG_ID_H, &hi);
	if (ret)
		return ret;
	ret = k230_cci_read(sensor->regmap, OV9732_REG_ID_L, &lo);
	if (ret)
		return ret;

	*id = ((u32)hi << 8) | (u32)lo;
	return 0;
}

static int ov9732_write_table(struct k230_sensor *sensor,
			      const struct k230_reg *regs)
{
	int err = 0;

	if (!regs)
		return -EINVAL;
	for (; regs->addr || regs->val; regs++)
		cci_write(sensor->regmap, CCI_REG8(regs->addr), regs->val, &err);
	return err;
}

static int ov9732_set_mode(struct k230_sensor *sensor,
			   const struct k230_sensor_mode *mode)
{
	const struct k230_reg *regs;
	int ignored = 0;
	int err = 0;

	regs = sensor->port->chip_clk ? mode->regs : mode->regs_xtal;
	cci_write(sensor->regmap, OV9732_REG_RESET, 0x01, &ignored);
	usleep_range(20000, 21000);
	err = ov9732_write_table(sensor, regs);
	if (err)
		return err;
	usleep_range(20000, 21000);
	cci_write(sensor->regmap, OV9732_REG_STREAM, 0x00, &err);
	return err;
}

static int ov9732_s_stream(struct k230_sensor *sensor, bool on)
{
	int err = 0;

	cci_write(sensor->regmap, OV9732_REG_STREAM, on ? 0x01 : 0x00, &err);
	return err;
}

static int ov9732_set_exposure(struct k230_sensor *sensor, u32 lines, u32 *applied)
{
	return k230_ov_exposure(sensor, 0x3500, 3, lines, 1, applied);
}

static int ov9732_set_again(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	return k230_ov_again(sensor, 0x350a, gain_x1000, 1000, 63938, 0x3ff,
			     applied);
}

static int ov9732_set_dgain(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	return k230_dgain_cache(sensor, gain_x1000, applied);
}

static int ov9732_set_vts(struct k230_sensor *sensor, u32 vts)
{
	return k230_ov_vts(sensor, vts);
}

static const struct k230_sensor_ops ov9732_ops = {
	.read_chip_id = ov9732_read_chip_id,
	.set_mode = ov9732_set_mode,
	.s_stream = ov9732_s_stream,
	.set_exposure = ov9732_set_exposure,
	.set_again = ov9732_set_again,
	.set_dgain = ov9732_set_dgain,
	.set_vts = ov9732_set_vts,
	.group_hold = k230_hold_noop,
};

const struct k230_sensor_desc ov9732_desc = {
	.name = "ov9732",
	.i2c_addrs = ov9732_addrs,
	.chip_id = OV9732_CHIP_ID,
	.chip_id_mask = 0xffff,
	.reg_addr_bits = 16,
	.modes = ov9732_modes,
	.num_modes = ARRAY_SIZE(ov9732_modes),
	.power_on_delay_us = 1000,
	.bayer = { K230_BAYER_BGGR, K230_BAYER_BGGR, K230_BAYER_BGGR, K230_BAYER_BGGR },
	.ops = &ov9732_ops,
};
