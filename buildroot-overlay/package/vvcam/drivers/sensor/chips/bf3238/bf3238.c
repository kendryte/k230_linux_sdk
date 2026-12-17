// SPDX-License-Identifier: GPL-2.0
/*
 * BF3238 identity. Address 0x6e, 8-bit ID registers 0xfc/0xfd = 0x3238.
 * MCLK is PLL1/4 divided by 24 (24.75 MHz). Both modes are 1-lane.
 * PHY bin 1200M is 1200 Mbps, so the link frequency is 600 MHz.
 * Register tables are in bf3238_regs.c. Both clock pointers use the
 * same table. Register 0x00 bit3 is mirror and bit2 is flip.
 */

#include <linux/module.h>
#include <media/v4l2-cci.h>

#include "k230_sensor.h"
#include "k230_sensor_ae.h"

#define BF3238_CHIP_ID		0x3238
#define BF3238_REG_ID_H		CCI_REG8(0x00fc)
#define BF3238_REG_ID_L		CCI_REG8(0x00fd)
#define BF3238_REG_MODE		CCI_REG8(0x0000)
#define BF3238_REG_STANDBY	CCI_REG8(0x00f3)
#define BF3238_MIRROR_BIT	BIT(3)
#define BF3238_FLIP_BIT		BIT(2)
#define BF3238_MCLK_SEL		9
#define BF3238_MCLK_DIV		24
#define BF3238_LINK_FREQ	600000000ULL

extern const struct k230_reg bf3238_1920x1080_30fps[];
extern const struct k230_reg bf3238_1280x960_30fps[];

#define BF3238_MODE(_type, _emin, _regs) {			\
	K230_FIELDS(_type),					\
	.link_freq = BF3238_LINK_FREQ,				\
	.mclk = { .sel = BF3238_MCLK_SEL, .div = BF3238_MCLK_DIV }, \
	.needs_soc_mclk = false,				\
	.bit_width = 10,					\
	.phy_freq_mhz = 1200,					\
	.vts = 1125,						\
	.line_time_ns = 28000,					\
	.exp_min = (_emin),					\
	.exp_max_margin = 8,					\
	.again_min_x1000 = 1000,				\
	.again_max_x1000 = 15000,				\
	.dgain_min_x1000 = 1000,				\
	.dgain_max_x1000 = 1000,				\
	.gain_min_x1000 = 1000,					\
	.gain_max_x1000 = 16000,				\
	.int_time_delay_frame = 2,				\
	.gain_delay_frame = 2,					\
	.regs = (_regs),					\
	.regs_xtal = (_regs),					\
}

static const struct k230_sensor_mode bf3238_modes[] = {
	BF3238_MODE(BF3238_1920X1080_30FPS_10BIT_LINEAR, 2, bf3238_1920x1080_30fps),
	BF3238_MODE(BF3238_1280X960_30FPS_10BIT_LINEAR, 1, bf3238_1280x960_30fps),
};

static const u16 bf3238_addrs[] = { 0x6e, 0 };

static int bf3238_read_chip_id(struct k230_sensor *sensor, u32 *id)
{
	u64 hi = 0, lo = 0;
	int ret;

	ret = k230_cci_read(sensor->regmap, BF3238_REG_ID_H, &hi);
	if (ret)
		return ret;
	ret = k230_cci_read(sensor->regmap, BF3238_REG_ID_L, &lo);
	if (ret)
		return ret;

	*id = ((u32)hi << 8) | (u32)lo;
	return 0;
}

static int bf3238_write_table(struct k230_sensor *sensor,
			      const struct k230_reg *regs)
{
	int err = 0;

	if (!regs)
		return -EINVAL;
	sensor->flip_base = 0x41;
	for (; regs->addr || regs->val; regs++) {
		if (regs->addr == 0x0000)
			sensor->flip_base = regs->val;
		cci_write(sensor->regmap, CCI_REG8(regs->addr), regs->val, &err);
	}
	return err;
}

static int bf3238_apply_orient(struct k230_sensor *sensor, bool hflip, bool vflip)
{
	u8 mode = sensor->flip_base & (u8)~(BF3238_MIRROR_BIT | BF3238_FLIP_BIT);
	int err = 0;

	if (hflip)
		mode |= BF3238_MIRROR_BIT;
	if (vflip)
		mode |= BF3238_FLIP_BIT;
	cci_write(sensor->regmap, BF3238_REG_MODE, mode, &err);
	return err;
}

static int bf3238_set_mode(struct k230_sensor *sensor,
			   const struct k230_sensor_mode *mode)
{
	const struct k230_reg *regs;
	int err;

	regs = sensor->port->chip_clk ? mode->regs : mode->regs_xtal;
	err = bf3238_write_table(sensor, regs);
	if (err)
		return err;
	return bf3238_apply_orient(sensor, sensor->hflip, sensor->vflip);
}

static int bf3238_s_stream(struct k230_sensor *sensor, bool on)
{
	int err;

	if (on)
		return 0;
	err = bf3238_apply_orient(sensor, false, false);
	if (err)
		return err;
	err = 0;
	cci_write(sensor->regmap, BF3238_REG_STANDBY, 0x01, &err);
	return err;
}

static int bf3238_set_exposure(struct k230_sensor *sensor, u32 lines, u32 *applied)
{
	int err = 0;

	if (lines < 1)
		lines = 1;
	if (lines > 0xffff)
		lines = 0xffff;
	*applied = lines;
	if (sensor->exp_line == lines)
		return 0;
	cci_write(sensor->regmap, CCI_REG8(0x006b), (lines >> 8) & 0xff, &err);
	cci_write(sensor->regmap, CCI_REG8(0x006c), lines & 0xff, &err);
	if (!err)
		sensor->exp_line = lines;
	return err;
}

static int bf3238_set_again(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	u32 again;
	int err = 0;

	gain_x1000 = k230_clamp_u32(gain_x1000, 1000, 15000);
	again = DIV_ROUND_CLOSEST(gain_x1000 * 15, 1000);
	if (again > 0xff)
		again = 0xff;
	*applied = DIV_ROUND_CLOSEST(again * 1000, 15);
	if (sensor->again_code == again)
		return 0;
	err = k230_ae_write(sensor, 0x006a, again);
	if (!err)
		sensor->again_code = again;
	return err;
}

static int bf3238_set_dgain(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	return k230_dgain_cache(sensor, gain_x1000, applied);
}

/* The old driver never writes a frame length. Keep the cached value only. */
static int bf3238_set_vts(struct k230_sensor *sensor, u32 vts)
{
	sensor->frame_len = vts;
	return 0;
}

static const struct k230_sensor_ops bf3238_ops = {
	.read_chip_id = bf3238_read_chip_id,
	.set_mode = bf3238_set_mode,
	.s_stream = bf3238_s_stream,
	.set_exposure = bf3238_set_exposure,
	.set_again = bf3238_set_again,
	.set_dgain = bf3238_set_dgain,
	.set_vts = bf3238_set_vts,
	.group_hold = k230_hold_noop,
	.set_flip = bf3238_apply_orient,
};

const struct k230_sensor_desc bf3238_desc = {
	.name = "bf3238",
	.i2c_addrs = bf3238_addrs,
	.chip_id = BF3238_CHIP_ID,
	.chip_id_mask = 0xffff,
	.reg_addr_bits = 8,
	.modes = bf3238_modes,
	.num_modes = ARRAY_SIZE(bf3238_modes),
	.power_on_delay_us = 1000,
	.bayer = { K230_BAYER_BGGR, K230_BAYER_GBRG, K230_BAYER_GRBG, K230_BAYER_RGGB },
	.ops = &bf3238_ops,
};
