// SPDX-License-Identifier: GPL-2.0
/*
 * IMX290 identity from the RTOS driver. Address 0x1a, probed after
 * IMX675 and before IMX335. 0x3008 must be 0xa0 and 0x3004 must be
 * 0x10. One mode: 1920x1080 at 30 fps on 2 lanes. MCLK is PLL1/4
 * divided by 8 (74.25 MHz).
 * Register tables are in imx290_regs.c. The chip-clock table is 74.25 MHz.
 */

#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/module.h>
#include <media/v4l2-cci.h>

#include "k230_sensor.h"
#include "k230_sensor_ae.h"

#define IMX290_CHIP_ID		0x0290
#define IMX290_REG_ID		CCI_REG8(0x3008)
#define IMX290_REG_FIXED	CCI_REG8(0x3004)
#define IMX290_ID_VALUE		0xa0
#define IMX290_FIXED_VALUE	0x10
#define IMX290_REG_STANDBY	CCI_REG8(0x3000)
#define IMX290_REG_XMSTA	CCI_REG8(0x3002)
#define IMX290_REG_XVS		CCI_REG8(0x304b)

extern const struct k230_reg imx290_1920x1080_30fps[];
extern const struct k230_reg imx290_1920x1080_30fps_xtal[];

static const struct k230_sensor_mode imx290_modes[] = {
	{
		K230_FIELDS(IMX290_2LANE_1920X1080_30FPS_12BIT_LINEAR),
		.link_freq = 297000000ULL,
		.mclk = { .sel = 9, .div = 8 },
		.needs_soc_mclk = false,
		.bit_width = 12,
		.phy_freq_mhz = 1200,
		.vts = 1126,
		.line_time_ns = 29603,
		.exp_min = 1,
		.exp_max_margin = 3,
		.again_min_x1000 = 1000,
		.again_max_x1000 = 100000,
		.dgain_min_x1000 = 1000,
		.dgain_max_x1000 = 1000,
		.gain_min_x1000 = 1000,
		.gain_max_x1000 = 50000,
		.int_time_delay_frame = 1,
		.gain_delay_frame = 1,
		.regs = imx290_1920x1080_30fps,
		.regs_xtal = imx290_1920x1080_30fps_xtal,
	},
};

static const u16 imx290_addrs[] = { 0x1a, 0 };

static int imx290_read_chip_id(struct k230_sensor *sensor, u32 *id)
{
	u64 chip = 0, fixed = 0;
	int ret;

	ret = k230_cci_read(sensor->regmap, IMX290_REG_ID, &chip);
	if (ret)
		return ret;
	ret = k230_cci_read(sensor->regmap, IMX290_REG_FIXED, &fixed);
	if (ret)
		return ret;
	if (chip != IMX290_ID_VALUE || fixed != IMX290_FIXED_VALUE)
		return -ENODEV;

	*id = IMX290_CHIP_ID;
	return 0;
}

static int imx290_write_table(struct k230_sensor *sensor,
			      const struct k230_reg *regs)
{
	int err = 0;

	if (!regs)
		return -EINVAL;
	for (; regs->addr || regs->val; regs++)
		cci_write(sensor->regmap, CCI_REG8(regs->addr), regs->val, &err);
	return err;
}

static int imx290_set_mode(struct k230_sensor *sensor,
			   const struct k230_sensor_mode *mode)
{
	const struct k230_reg *regs;

	regs = sensor->port->chip_clk ? mode->regs : mode->regs_xtal;
	return imx290_write_table(sensor, regs);
}

static int imx290_s_stream(struct k230_sensor *sensor, bool on)
{
	int err = 0;

	if (on) {
		cci_write(sensor->regmap, IMX290_REG_STANDBY, 0x00, &err);
		if (err)
			return err;
		usleep_range(30000, 30100);
		cci_write(sensor->regmap, IMX290_REG_XMSTA, 0x00, &err);
		cci_write(sensor->regmap, IMX290_REG_XVS, 0x0a, &err);
		return err;
	}
	cci_write(sensor->regmap, IMX290_REG_XMSTA, 0x01, &err);
	cci_write(sensor->regmap, IMX290_REG_STANDBY, 0x01, &err);
	return err;
}

static int imx290_set_exposure(struct k230_sensor *sensor, u32 lines, u32 *applied)
{
	return k230_sony_exposure(sensor, 0x3020, lines, 3, applied);
}

static int imx290_set_again(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	return k230_sony_again(sensor, 0x3014, 1, gain_x1000, 1000, 100000,
			       240, applied);
}

static int imx290_set_dgain(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	return k230_dgain_cache(sensor, gain_x1000, applied);
}

static int imx290_set_vts(struct k230_sensor *sensor, u32 vts)
{
	return k230_sony_vts(sensor, 0x3018, vts, 0x3020, 3);
}

static const struct k230_sensor_ops imx290_ops = {
	.read_chip_id = imx290_read_chip_id,
	.set_mode = imx290_set_mode,
	.s_stream = imx290_s_stream,
	.set_exposure = imx290_set_exposure,
	.set_again = imx290_set_again,
	.set_dgain = imx290_set_dgain,
	.set_vts = imx290_set_vts,
	.group_hold = k230_sony_hold,
};

const struct k230_sensor_desc imx290_desc = {
	.name = "imx290",
	.i2c_addrs = imx290_addrs,
	.chip_id = IMX290_CHIP_ID,
	.chip_id_mask = 0xffff,
	.reg_addr_bits = 16,
	.modes = imx290_modes,
	.num_modes = ARRAY_SIZE(imx290_modes),
	.power_on_delay_us = 2000,
	.bayer = { K230_BAYER_RGGB, K230_BAYER_RGGB, K230_BAYER_RGGB, K230_BAYER_RGGB },
	.ops = &imx290_ops,
};
