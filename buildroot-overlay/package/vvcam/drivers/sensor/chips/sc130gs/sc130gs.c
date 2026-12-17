// SPDX-License-Identifier: GPL-2.0
/*
 * SC130GS identity from the RTOS driver. Address 0x30, probed after
 * SC132GS. 16-bit ID 0x3107/0x3108 = 0x0130. One mode, 1280x1024 at
 * 90 fps on 2 lanes. MCLK is PLL1/4 divided by 25 (23.76 MHz).
 * The register table is in sc130gs_regs.c. 0x3221 bits [2:1] are mirror
 * and bits [6:5] are flip; both fields use 11 for on.
 */

#include <linux/delay.h>
#include <linux/module.h>
#include <media/v4l2-cci.h>

#include "k230_sensor.h"
#include "k230_sensor_ae.h"

#define SC130GS_CHIP_ID		0x0130
#define SC130GS_REG_ID_H	CCI_REG8(0x3107)
#define SC130GS_REG_ID_L	CCI_REG8(0x3108)
#define SC130GS_REG_RESET	CCI_REG8(0x0103)
#define SC130GS_REG_STREAM	CCI_REG8(0x0100)
#define SC130GS_REG_ORIENT	CCI_REG8(0x3221)
#define SC130GS_MIRROR_MASK	(0x3u << 1)
#define SC130GS_FLIP_MASK	(0x3u << 5)

extern const struct k230_reg sc130gs_1280x1024_90fps[];

static const struct k230_sensor_mode sc130gs_modes[] = {
	{
		K230_FIELDS(SC130GS_2LANE_1280X1024_90FPS_10BIT_LINEAR),
		.link_freq = 297000000ULL,
		.mclk = { .sel = 9, .div = 25 },
		.needs_soc_mclk = false,
		.bit_width = 10,
		.phy_freq_mhz = 1200,
		.vts = 550,
		.line_time_ns = 20202,
		.exp_min = 1,
		.exp_max_margin = 8,
		.again_min_x1000 = 1000,
		.again_max_x1000 = 110880,
		.dgain_min_x1000 = 1000,
		.dgain_max_x1000 = 1000,
		.gain_min_x1000 = 1000,
		.gain_max_x1000 = 110880,
		.int_time_delay_frame = 2,
		.gain_delay_frame = 2,
		.regs = sc130gs_1280x1024_90fps,
		.regs_xtal = sc130gs_1280x1024_90fps,
	},
};

static const u16 sc130gs_addrs[] = { 0x30, 0 };

static int sc130gs_read_chip_id(struct k230_sensor *sensor, u32 *id)
{
	u64 hi = 0, lo = 0;
	int ret;

	ret = k230_cci_read(sensor->regmap, SC130GS_REG_ID_H, &hi);
	if (ret)
		return ret;
	ret = k230_cci_read(sensor->regmap, SC130GS_REG_ID_L, &lo);
	if (ret)
		return ret;

	*id = ((u32)hi << 8) | (u32)lo;
	return 0;
}

static int sc130gs_write_table(struct k230_sensor *sensor,
			       const struct k230_reg *regs)
{
	int err = 0;

	if (!regs)
		return -EINVAL;
	for (; regs->addr || regs->val; regs++)
		cci_write(sensor->regmap, CCI_REG8(regs->addr), regs->val, &err);
	return err;
}

static int sc130gs_apply_orient(struct k230_sensor *sensor, bool hflip, bool vflip)
{
	u64 raw = 0;
	u8 orient;
	int err = 0;

	if (k230_cci_read(sensor->regmap, SC130GS_REG_ORIENT, &raw))
		raw = 0;
	orient = (u8)raw & (u8)~(SC130GS_MIRROR_MASK | SC130GS_FLIP_MASK);
	if (hflip)
		orient |= SC130GS_MIRROR_MASK;
	if (vflip)
		orient |= SC130GS_FLIP_MASK;
	cci_write(sensor->regmap, SC130GS_REG_ORIENT, orient, &err);
	return err;
}

static int sc130gs_set_mode(struct k230_sensor *sensor,
			    const struct k230_sensor_mode *mode)
{
	const struct k230_reg *regs;
	int ignored = 0;
	int err;

	regs = sensor->port->chip_clk ? mode->regs : mode->regs_xtal;
	cci_write(sensor->regmap, SC130GS_REG_RESET, 0x01, &ignored);
	usleep_range(10000, 11000);
	err = sc130gs_write_table(sensor, regs);
	if (err)
		return err;
	return sc130gs_apply_orient(sensor, sensor->hflip, sensor->vflip);
}

static int sc130gs_s_stream(struct k230_sensor *sensor, bool on)
{
	int err = 0;

	cci_write(sensor->regmap, SC130GS_REG_STREAM, on ? 0x01 : 0x00, &err);
	return err;
}

static int sc130gs_set_exposure(struct k230_sensor *sensor, u32 lines, u32 *applied)
{
	int err = 0;

	if (lines < 1)
		lines = 1;
	if (lines > 0xfff)
		lines = 0xfff;
	*applied = lines;
	if (sensor->exp_line == lines)
		return 0;
	cci_write(sensor->regmap, CCI_REG8(0x3e01), (lines >> 4) & 0xff, &err);
	cci_write(sensor->regmap, CCI_REG8(0x3e02), (lines & 0x0f) << 4, &err);
	if (!err)
		sensor->exp_line = lines;
	return err;
}

static int sc130gs_set_again(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	struct k230_sc_gain g = k230_sc_again(gain_x1000, 1000, 110880);
	u32 code = ((u32)g.coarse << 8) | g.fine;
	int err = 0;

	*applied = g.applied;
	if (sensor->again_code == code)
		return 0;
	cci_write(sensor->regmap, CCI_REG8(0x3e08), g.coarse, &err);
	cci_write(sensor->regmap, CCI_REG8(0x3e09), g.fine, &err);
	if (gain_x1000 < 4000) {
		cci_write(sensor->regmap, CCI_REG8(0x363a), 0x24, &err);
		cci_write(sensor->regmap, CCI_REG8(0x3630), 0x63, &err);
	} else if (gain_x1000 > 8000) {
		cci_write(sensor->regmap, CCI_REG8(0x363a), 0x64, &err);
		cci_write(sensor->regmap, CCI_REG8(0x3630), 0x73, &err);
	}
	if (!err)
		sensor->again_code = code;
	return err;
}

static int sc130gs_set_dgain(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	return k230_dgain_cache(sensor, gain_x1000, applied);
}

static int sc130gs_set_vts(struct k230_sensor *sensor, u32 vts)
{
	if (vts < 1)
		vts = 1;
	if (vts > 0xffff)
		vts = 0xffff;
	sensor->frame_len = vts;
	return k230_ae_write16_be(sensor, 0x320e, vts);
}

static const struct k230_sensor_ops sc130gs_ops = {
	.read_chip_id = sc130gs_read_chip_id,
	.set_mode = sc130gs_set_mode,
	.s_stream = sc130gs_s_stream,
	.set_exposure = sc130gs_set_exposure,
	.set_again = sc130gs_set_again,
	.set_dgain = sc130gs_set_dgain,
	.set_vts = sc130gs_set_vts,
	.group_hold = k230_hold_noop,
	.set_flip = sc130gs_apply_orient,
};

const struct k230_sensor_desc sc130gs_desc = {
	.name = "sc130gs",
	.i2c_addrs = sc130gs_addrs,
	.chip_id = SC130GS_CHIP_ID,
	.chip_id_mask = 0xffff,
	.reg_addr_bits = 16,
	.modes = sc130gs_modes,
	.num_modes = ARRAY_SIZE(sc130gs_modes),
	.power_on_delay_us = 1000,
	.bayer = { K230_BAYER_BGGR, K230_BAYER_BGGR, K230_BAYER_BGGR, K230_BAYER_BGGR },
	.ops = &sc130gs_ops,
};
