// SPDX-License-Identifier: GPL-2.0
/*
 * SC132GS identity from the RTOS driver. Address 0x30, 16-bit ID
 * 0x3107/0x3108 = 0x0132. SC130GS and XS9950 share this address and
 * are probed later. MCLK is PLL1/4 divided by 25 or 24.
 * RTOS mode lists have no link frequency; 297 MHz is the 2-lane rate
 * already declared on CSI1 and CSI2.
 * Register tables are in sc132gs_regs.c. 0x3221 bits [2:1] are mirror
 * and bits [6:5] are flip; both fields use 11 for on.
 */

#include <linux/delay.h>
#include <linux/module.h>
#include <media/v4l2-cci.h>

#include "k230_sensor.h"
#include "k230_sensor_ae.h"

#define SC132GS_CHIP_ID		0x0132
#define SC132GS_REG_ID_H	CCI_REG8(0x3107)
#define SC132GS_REG_ID_L	CCI_REG8(0x3108)
#define SC132GS_LINK_FREQ	297000000ULL
#define SC132GS_REG_RESET	CCI_REG8(0x0103)
#define SC132GS_REG_STREAM	CCI_REG8(0x0100)
#define SC132GS_REG_ORIENT	CCI_REG8(0x3221)
#define SC132GS_MIRROR_MASK	(0x3u << 1)
#define SC132GS_FLIP_MASK	(0x3u << 5)

extern const struct k230_reg sc132gs_1080x1280_120fps[];
extern const struct k230_reg sc132gs_640x480[];

#define SC132GS_MODE(_type, _div, _vts, _margin, _delay, _phy, _regs) { \
	K230_FIELDS(_type),					\
	.link_freq = SC132GS_LINK_FREQ,				\
	.mclk = { .sel = 9, .div = (_div) },			\
	.needs_soc_mclk = false,				\
	.bit_width = 10,					\
	.phy_freq_mhz = (_phy),					\
	.vts = (_vts),						\
	.line_time_ns = 6173,					\
	.exp_min = 1,						\
	.exp_max_margin = (_margin),				\
	.again_min_x1000 = 1000,				\
	.again_max_x1000 = 8000,				\
	.dgain_min_x1000 = 1000,				\
	.dgain_max_x1000 = 1000,				\
	.gain_min_x1000 = 1000,					\
	.gain_max_x1000 = 8000,					\
	.int_time_delay_frame = (_delay),			\
	.gain_delay_frame = (_delay),				\
	.regs = (_regs),					\
	.regs_xtal = (_regs),					\
}

static const struct k230_sensor_mode sc132gs_modes[] = {
	SC132GS_MODE(SC132GS_1080X1280_120FPS_10BIT_LINEAR,
		     25, 1350, 8, 2, 1200, sc132gs_1080x1280_120fps),
	SC132GS_MODE(SC132GS_640X480_240FPS_10BIT_LINEAR,
		     24, 675, 8, 4, 800, sc132gs_640x480),
};

static const u16 sc132gs_addrs[] = { 0x30, 0 };

static int sc132gs_read_chip_id(struct k230_sensor *sensor, u32 *id)
{
	u64 hi = 0, lo = 0;
	int ret;

	ret = k230_cci_read(sensor->regmap, SC132GS_REG_ID_H, &hi);
	if (ret)
		return ret;
	ret = k230_cci_read(sensor->regmap, SC132GS_REG_ID_L, &lo);
	if (ret)
		return ret;

	*id = ((u32)hi << 8) | (u32)lo;
	return 0;
}

static int sc132gs_write_table(struct k230_sensor *sensor,
			       const struct k230_reg *regs)
{
	int err = 0;

	if (!regs)
		return -EINVAL;
	for (; regs->addr || regs->val; regs++)
		cci_write(sensor->regmap, CCI_REG8(regs->addr), regs->val, &err);
	return err;
}

static int sc132gs_apply_orient(struct k230_sensor *sensor, bool hflip, bool vflip)
{
	u64 raw = 0;
	u8 orient;
	int err = 0;

	if (k230_cci_read(sensor->regmap, SC132GS_REG_ORIENT, &raw))
		raw = 0;
	orient = (u8)raw & (u8)~(SC132GS_MIRROR_MASK | SC132GS_FLIP_MASK);
	if (hflip)
		orient |= SC132GS_MIRROR_MASK;
	if (vflip)
		orient |= SC132GS_FLIP_MASK;
	cci_write(sensor->regmap, SC132GS_REG_ORIENT, orient, &err);
	return err;
}

static int sc132gs_set_mode(struct k230_sensor *sensor,
			    const struct k230_sensor_mode *mode)
{
	const struct k230_reg *regs;
	int ignored = 0;
	int err = 0;

	regs = sensor->port->chip_clk ? mode->regs : mode->regs_xtal;
	cci_write(sensor->regmap, SC132GS_REG_RESET, 0x01, &ignored);
	usleep_range(20000, 21000);
	err = sc132gs_write_table(sensor, regs);
	if (err)
		return err;
	usleep_range(20000, 21000);
	cci_write(sensor->regmap, SC132GS_REG_STREAM, 0x00, &err);
	if (err)
		return err;
	return sc132gs_apply_orient(sensor, sensor->hflip, sensor->vflip);
}

static int sc132gs_s_stream(struct k230_sensor *sensor, bool on)
{
	int err = 0;

	cci_write(sensor->regmap, SC132GS_REG_STREAM, on ? 0x01 : 0x00, &err);
	return err;
}

static int sc132gs_set_exposure(struct k230_sensor *sensor, u32 lines, u32 *applied)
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

static int sc132gs_set_again(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	struct k230_sc_gain g = k230_sc_again(gain_x1000, 1000, 8000);
	u32 code = ((u32)g.coarse << 8) | g.fine;
	int err = 0;

	*applied = g.applied;
	if (sensor->again_code == code)
		return 0;
	cci_write(sensor->regmap, CCI_REG8(0x3e08), g.coarse, &err);
	cci_write(sensor->regmap, CCI_REG8(0x3e09), g.fine, &err);
	if (!err)
		sensor->again_code = code;
	return err;
}

static int sc132gs_set_dgain(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied)
{
	return k230_dgain_cache(sensor, gain_x1000, applied);
}

static int sc132gs_set_vts(struct k230_sensor *sensor, u32 vts)
{
	if (vts < 1)
		vts = 1;
	if (vts > 0xffff)
		vts = 0xffff;
	sensor->frame_len = vts;
	return k230_ae_write16_be(sensor, 0x320e, vts);
}

static const struct k230_sensor_ops sc132gs_ops = {
	.read_chip_id = sc132gs_read_chip_id,
	.set_mode = sc132gs_set_mode,
	.s_stream = sc132gs_s_stream,
	.set_exposure = sc132gs_set_exposure,
	.set_again = sc132gs_set_again,
	.set_dgain = sc132gs_set_dgain,
	.set_vts = sc132gs_set_vts,
	.group_hold = k230_hold_noop,
	.set_flip = sc132gs_apply_orient,
};

const struct k230_sensor_desc sc132gs_desc = {
	.name = "sc132gs",
	.i2c_addrs = sc132gs_addrs,
	.chip_id = SC132GS_CHIP_ID,
	.chip_id_mask = 0xffff,
	.reg_addr_bits = 16,
	.modes = sc132gs_modes,
	.num_modes = ARRAY_SIZE(sc132gs_modes),
	.power_on_delay_us = 1000,
	.bayer = { K230_BAYER_BGGR, K230_BAYER_BGGR, K230_BAYER_BGGR, K230_BAYER_BGGR },
	.ops = &sc132gs_ops,
};
