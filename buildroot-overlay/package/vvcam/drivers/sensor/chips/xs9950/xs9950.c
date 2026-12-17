// SPDX-License-Identifier: GPL-2.0
/*
 * XS9950 identity from the RTOS driver. Address 0x30, probed after
 * the two SmartSens sensors. ID 0x40f0/0x40f1 = 0x9950. The only mode
 * is 1280x720 at 25 fps on 2 lanes, marked HDR stitch in RTOS.
 * MCLK is PLL0/4 divided by 16 (25 MHz).
 * The register table is in xs9950_regs.c. RTOS leaves stream on and
 * off empty, so s_stream does not write a register.
 */

#include <linux/module.h>
#include <media/v4l2-cci.h>

#include "k230_sensor.h"

#define XS9950_CHIP_ID		0x9950
#define XS9950_REG_ID_H		CCI_REG8(0x40f0)
#define XS9950_REG_ID_L		CCI_REG8(0x40f1)

extern const struct k230_reg xs9950_1280x720_25fps[];

static const struct k230_sensor_mode xs9950_modes[] = {
	{
		K230_FIELDS(XS9950_2LANE_1280X720_25FPS_YUV422),
		.link_freq = 297000000ULL,
		.mclk = { .sel = 5, .div = 16 },
		.needs_soc_mclk = false,
		.bit_width = 8,
		.bus_fmt = K230_BUS_YUV422_8,
		.phy_freq_mhz = 1200,
		.vts = 2193,
		.line_time_ns = 15200,
		.exp_min = 1,
		.exp_max_margin = 2028,
		.again_min_x1000 = 1000,
		.again_max_x1000 = 15938,
		.dgain_min_x1000 = 1000,
		.dgain_max_x1000 = 1000,
		.gain_min_x1000 = 1000,
		.gain_max_x1000 = 15938,
		.regs = xs9950_1280x720_25fps,
		.regs_xtal = xs9950_1280x720_25fps,
	},
};

static const u16 xs9950_addrs[] = { 0x30, 0 };

static int xs9950_read_chip_id(struct k230_sensor *sensor, u32 *id)
{
	u64 hi = 0, lo = 0;
	int ret;

	ret = k230_cci_read(sensor->regmap, XS9950_REG_ID_H, &hi);
	if (ret)
		return ret;
	ret = k230_cci_read(sensor->regmap, XS9950_REG_ID_L, &lo);
	if (ret)
		return ret;

	*id = ((u32)hi << 8) | (u32)lo;
	return 0;
}

static int xs9950_write_table(struct k230_sensor *sensor,
			      const struct k230_reg *regs)
{
	int err = 0;

	if (!regs)
		return -EINVAL;
	for (; regs->addr || regs->val; regs++)
		cci_write(sensor->regmap, CCI_REG8(regs->addr), regs->val, &err);
	return err;
}

static int xs9950_set_mode(struct k230_sensor *sensor,
			   const struct k230_sensor_mode *mode)
{
	const struct k230_reg *regs;

	regs = sensor->port->chip_clk ? mode->regs : mode->regs_xtal;
	return xs9950_write_table(sensor, regs);
}

static int xs9950_s_stream(struct k230_sensor *sensor, bool on)
{
	(void)sensor;
	(void)on;
	return 0;
}

static const struct k230_sensor_ops xs9950_ops = {
	.read_chip_id = xs9950_read_chip_id,
	.set_mode = xs9950_set_mode,
	.s_stream = xs9950_s_stream,
};

const struct k230_sensor_desc xs9950_desc = {
	.name = "xs9950",
	.i2c_addrs = xs9950_addrs,
	.chip_id = XS9950_CHIP_ID,
	.chip_id_mask = 0xffff,
	.reg_addr_bits = 16,
	.modes = xs9950_modes,
	.num_modes = ARRAY_SIZE(xs9950_modes),
	.power_on_delay_us = 1000,
	.bayer = { K230_BAYER_RGGB, K230_BAYER_RGGB, K230_BAYER_RGGB, K230_BAYER_RGGB },
	.ops = &xs9950_ops,
};
