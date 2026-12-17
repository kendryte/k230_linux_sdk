// SPDX-License-Identifier: GPL-2.0
/*
 * IMX675 identity from the RTOS driver. Address 0x1a is shared with
 * IMX290 and IMX335; this one is probed first. There is no chip-id
 * register, so RTOS reads 0x3046/0x3047 and expects 0xac07.
 * One mode: 2592x1944 at 30 fps on 2 lanes. MCLK is PLL1/4 divided
 * by 16 (37.125 MHz).
 * The register table is in imx675_regs.c. Both clock pointers use it.
 * No user flip keeps the module default, HREVERSE=1 and VREVERSE=1.
 */

#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/module.h>
#include <media/v4l2-cci.h>

#include "k230_sensor.h"
#include "k230_sensor_ae.h"

#define IMX675_CHIP_ID		0xac07
#define IMX675_REG_ID_H		CCI_REG8(0x3046)
#define IMX675_REG_ID_L		CCI_REG8(0x3047)
#define IMX675_REG_STANDBY	CCI_REG8(0x3000)
#define IMX675_REG_HOLD		CCI_REG8(0x3001)
#define IMX675_REG_MASTER	CCI_REG8(0x3002)
#define IMX675_REG_HREVERSE	CCI_REG8(0x3020)
#define IMX675_REG_VREVERSE	CCI_REG8(0x3021)

extern const struct k230_reg imx675_2592x1944_30fps[];

static const struct k230_sensor_mode imx675_modes[] = {
	{
		K230_FIELDS(IMX675_2LANE_2592X1944_30FPS_10BIT_LINEAR),
		.link_freq = 297000000ULL,
		.mclk = { .sel = 9, .div = 16 },
		.needs_soc_mclk = false,
		.bit_width = 10,
		.phy_freq_mhz = 1200,
		.vts = 2250,
		.line_time_ns = 14810,
		.exp_min = 1,
		.exp_max_margin = 4,
		.again_min_x1000 = 1000,
		.again_max_x1000 = 100000,
		.dgain_min_x1000 = 1000,
		.dgain_max_x1000 = 1000,
		.gain_min_x1000 = 1000,
		.gain_max_x1000 = 50000,
		.int_time_delay_frame = 1,
		.gain_delay_frame = 1,
		.regs = imx675_2592x1944_30fps,
		.regs_xtal = imx675_2592x1944_30fps,
	},
};

static const u16 imx675_addrs[] = { 0x1a, 0 };

static int imx675_read_chip_id(struct k230_sensor *sensor, u32 *id)
{
	u64 hi = 0, lo = 0;
	int ret;

	ret = k230_cci_read(sensor->regmap, IMX675_REG_ID_H, &hi);
	if (ret)
		return ret;
	ret = k230_cci_read(sensor->regmap, IMX675_REG_ID_L, &lo);
	if (ret)
		return ret;

	*id = ((u32)hi << 8) | (u32)lo;
	if (*id != IMX675_CHIP_ID)
		return -ENODEV;
	return 0;
}

static int imx675_write_table(struct k230_sensor *sensor,
			      const struct k230_reg *regs)
{
	int err = 0;

	if (!regs)
		return -EINVAL;
	for (; regs->addr || regs->val; regs++)
		cci_write(sensor->regmap, CCI_REG8(regs->addr), regs->val, &err);
	return err;
}

static int imx675_apply_orient(struct k230_sensor *sensor, bool hflip, bool vflip)
{
	int err = 0;

	cci_write(sensor->regmap, IMX675_REG_HOLD, 0x01, &err);
	cci_write(sensor->regmap, IMX675_REG_HREVERSE, hflip ? 0x00 : 0x01, &err);
	cci_write(sensor->regmap, IMX675_REG_VREVERSE, vflip ? 0x00 : 0x01, &err);
	cci_write(sensor->regmap, IMX675_REG_HOLD, 0x00, &err);
	return err;
}

static int imx675_set_mode(struct k230_sensor *sensor,
			   const struct k230_sensor_mode *mode)
{
	const struct k230_reg *regs;
	int err;

	regs = sensor->port->chip_clk ? mode->regs : mode->regs_xtal;
	err = imx675_write_table(sensor, regs);
	if (err)
		return err;
	return imx675_apply_orient(sensor, sensor->hflip, sensor->vflip);
}

static int imx675_s_stream(struct k230_sensor *sensor, bool on)
{
	int err = 0;

	if (on) {
		cci_write(sensor->regmap, IMX675_REG_STANDBY, 0x00, &err);
		if (err)
			return err;
		usleep_range(100000, 101000);
		cci_write(sensor->regmap, IMX675_REG_MASTER, 0x00, &err);
		if (err)
			return err;
		usleep_range(100000, 101000);
		return 0;
	}
	cci_write(sensor->regmap, IMX675_REG_STANDBY, 0x01, &err);
	cci_write(sensor->regmap, IMX675_REG_MASTER, 0x01, &err);
	return err;
}

static int imx675_set_exposure(struct k230_sensor *sensor, u32 lines, u32 *applied)
{
	return k230_sony_exposure(sensor, 0x3050, lines, 3, applied);
}

static int imx675_set_again(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	return k230_sony_again(sensor, 0x3070, 2, gain_x1000, 1000, 100000,
			       0x7ff, applied);
}

static int imx675_set_dgain(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	return k230_dgain_cache(sensor, gain_x1000, applied);
}

static int imx675_set_vts(struct k230_sensor *sensor, u32 vts)
{
	return k230_sony_vts(sensor, 0x3028, vts, 0x3050, 3);
}

static const struct k230_sensor_ops imx675_ops = {
	.read_chip_id = imx675_read_chip_id,
	.set_mode = imx675_set_mode,
	.s_stream = imx675_s_stream,
	.set_exposure = imx675_set_exposure,
	.set_again = imx675_set_again,
	.set_dgain = imx675_set_dgain,
	.set_vts = imx675_set_vts,
	.group_hold = k230_sony_hold,
	.set_flip = imx675_apply_orient,
};

const struct k230_sensor_desc imx675_desc = {
	.name = "imx675",
	.i2c_addrs = imx675_addrs,
	.chip_id = IMX675_CHIP_ID,
	.chip_id_mask = 0xffff,
	.reg_addr_bits = 16,
	.modes = imx675_modes,
	.num_modes = ARRAY_SIZE(imx675_modes),
	.power_on_delay_us = 2000,
	.bayer = { K230_BAYER_RGGB, K230_BAYER_GRBG, K230_BAYER_GBRG, K230_BAYER_RGGB },
	.ops = &imx675_ops,
};
