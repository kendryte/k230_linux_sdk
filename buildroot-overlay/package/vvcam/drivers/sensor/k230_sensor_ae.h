/* SPDX-License-Identifier: GPL-2.0 */
#ifndef K230_SENSOR_AE_H
#define K230_SENSOR_AE_H

#include <linux/int_log.h>
#include <linux/kernel.h>
#include <linux/math64.h>
#include <media/v4l2-cci.h>

#include "k230_sensor.h"

/*
 * Shared register arithmetic for the old libvvcam / RTOS formulas.
 * Sony analogue gain is 0.3 dB/step: code = (uint16_t)(log10(gain)*200/3+0.5).
 * k230_sony_applied[code] is round(1000 * 10^(code*0.015)), the old cur_again.
 */

static inline int k230_ae_write(struct k230_sensor *sensor, u16 addr, u8 val)
{
	int err = 0;

	cci_write(sensor->regmap, CCI_REG8(addr), val, &err);
	return err;
}

static inline int k230_ae_write16_be(struct k230_sensor *sensor, u16 addr, u32 val)
{
	int err = 0;

	cci_write(sensor->regmap, CCI_REG8(addr), (val >> 8) & 0xff, &err);
	cci_write(sensor->regmap, CCI_REG8(addr + 1), val & 0xff, &err);
	return err;
}

static inline int k230_ae_write24_le(struct k230_sensor *sensor, u16 addr, u32 val)
{
	int err = 0;

	cci_write(sensor->regmap, CCI_REG8(addr), val & 0xff, &err);
	cci_write(sensor->regmap, CCI_REG8(addr + 1), (val >> 8) & 0xff, &err);
	cci_write(sensor->regmap, CCI_REG8(addr + 2), (val >> 16) & 0xff, &err);
	return err;
}

static inline u32 k230_clamp_u32(u32 v, u32 lo, u32 hi)
{
	if (v < lo)
		return lo;
	if (v > hi)
		return hi;
	return v;
}

static const u32 k230_sony_applied[] = {

	1000, 1035, 1072, 1109, 1148, 1189, 1230, 1274,
	1318, 1365, 1413, 1462, 1514, 1567, 1622, 1679,
	1738, 1799, 1862, 1928, 1995, 2065, 2138, 2213,
	2291, 2371, 2455, 2541, 2630, 2723, 2818, 2917,
	3020, 3126, 3236, 3350, 3467, 3589, 3715, 3846,
	3981, 4121, 4266, 4416, 4571, 4732, 4898, 5070,
	5248, 5433, 5623, 5821, 6026, 6237, 6457, 6683,
	6918, 7161, 7413, 7674, 7943, 8222, 8511, 8810,
	9120, 9441, 9772, 10116, 10471, 10839, 11220, 11614,
	12023, 12445, 12882, 13335, 13804, 14289, 14791, 15311,
	15849, 16406, 16982, 17579, 18197, 18836, 19498, 20184,
	20893, 21627, 22387, 23174, 23988, 24831, 25704, 26607,
	27542, 28510, 29512, 30549, 31623, 32734, 33884, 35075,
	36308, 37584, 38905, 40272, 41687, 43152, 44668, 46238,
	47863, 49545, 51286, 53088, 54954, 56885, 58884, 60954,
	63096, 65313, 67608, 69984, 72444, 74989, 77625, 80353,
	83176, 86099, 89125, 92257, 95499, 98855, 102329, 105925,
	109648, 113501, 117490, 121619, 125893, 130317, 134896, 139637,
	144544, 149624, 154882, 160325, 165959, 171791, 177828, 184077,
	190546, 197242, 204174, 211349, 218776, 226464, 234423, 242661,
	251189, 260016, 269153, 278612, 288403, 298538, 309030, 319890,
	331131, 342768, 354813, 367282, 380189, 393550, 407380, 421697,
	436516, 451856, 467735, 484172, 501187, 518800, 537032, 555904,
	575440, 595662, 616595, 638263, 660693, 683912, 707946, 732825,
	758578, 785236, 812831, 841395, 870964, 901571, 933254, 966051,
	1000000, 1035142, 1071519, 1109175, 1148154, 1188502, 1230269, 1273503,
	1318257, 1364583, 1412538, 1462177, 1513561, 1566751, 1621810, 1678804,
	1737801, 1798871, 1862087, 1927525, 1995262, 2065380, 2137962, 2213095,
	2290868, 2371374, 2454709, 2540973, 2630268, 2722701, 2818383, 2917427,
	3019952, 3126079, 3235937, 3349654, 3467369, 3589219, 3715352, 3845918,
	3981072,
};

static inline u32 k230_sony_code(u32 gain_x1000, u32 lo, u32 hi, u32 code_max)
{
	u32 code;

	gain_x1000 = k230_clamp_u32(gain_x1000, lo, hi);
	if (gain_x1000 <= 1000)
		return 0;
	code = DIV_ROUND_CLOSEST_ULL((u64)(intlog10(gain_x1000) - intlog10(1000)) * 200,
				     3ULL << 24);
	if (code > code_max)
		code = code_max;
	if (code >= ARRAY_SIZE(k230_sony_applied))
		code = ARRAY_SIZE(k230_sony_applied) - 1;
	return code;
}

static inline u32 k230_sony_applied_of(u32 code)
{
	if (code >= ARRAY_SIZE(k230_sony_applied))
		code = ARRAY_SIZE(k230_sony_applied) - 1;
	return k230_sony_applied[code];
}

static inline int k230_sony_hold(struct k230_sensor *sensor, bool on)
{
	return k230_ae_write(sensor, 0x3001, on ? 1 : 0);
}

static inline int k230_hold_noop(struct k230_sensor *sensor, bool on)
{
	(void)sensor;
	(void)on;
	return 0;
}

static inline int k230_dgain_cache(struct k230_sensor *sensor, u32 gain_x1000,
				   u32 *applied)
{
	(void)sensor;
	if (gain_x1000 < 1000)
		gain_x1000 = 1000;
	*applied = gain_x1000;
	return 0;
}

/* SHR = VMAX - lines. shr_bytes is 2 (IMX335) or 3. */
static inline int k230_sony_exposure(struct k230_sensor *sensor, u16 shr_addr,
				    u32 lines, unsigned int shr_bytes, u32 *applied)
{
	u32 vmax = sensor->frame_len ? sensor->frame_len : 1;
	u32 shr;
	int err;

	if (lines < 1)
		lines = 1;
	if (lines >= vmax)
		lines = vmax - 1;
	*applied = lines;
	if (sensor->exp_line == lines)
		return 0;
	shr = vmax - lines;
	if (shr_bytes >= 3)
		err = k230_ae_write24_le(sensor, shr_addr, shr);
	else {
		err = k230_ae_write(sensor, shr_addr, shr & 0xff);
		if (!err)
			err = k230_ae_write(sensor, shr_addr + 1, (shr >> 8) & 0xff);
	}
	if (!err)
		sensor->exp_line = lines;
	return err;
}

static inline int k230_sony_again(struct k230_sensor *sensor, u16 reg,
				 unsigned int nbytes, u32 gain_x1000,
				 u32 lo, u32 hi, u32 code_max, u32 *applied)
{
	u32 code = k230_sony_code(gain_x1000, lo, hi, code_max);
	int err;

	*applied = k230_sony_applied_of(code);
	/* again_code stores code+1 so a real code of 0 is not "never written". */
	if (sensor->again_code == code + 1)
		return 0;
	err = k230_ae_write(sensor, reg, code & 0xff);
	if (!err && nbytes > 1)
		err = k230_ae_write(sensor, reg + 1, (code >> 8) & 0x07);
	if (!err)
		sensor->again_code = code + 1;
	return err;
}

static inline int k230_sony_vts(struct k230_sensor *sensor, u16 vmax_addr,
			       u32 vts, u16 shr_addr, unsigned int shr_bytes)
{
	u32 lines;
	int err;

	if (vts < 2)
		vts = 2;
	if (vts > 0xffffff)
		vts = 0xffffff;
	err = k230_sony_hold(sensor, true);
	if (err)
		return err;
	err = k230_ae_write24_le(sensor, vmax_addr, vts);
	if (!err) {
		sensor->frame_len = vts;
		lines = sensor->exp_line;
		if (lines) {
			sensor->exp_line = 0;
			err = k230_sony_exposure(sensor, shr_addr, lines, shr_bytes,
						 &lines);
		}
	}
	k230_sony_hold(sensor, false);
	return err;
}

/*
 * SmartSens coarse/fine. fine 0x20 is 1x inside the selected power of two.
 * Coarse bytes follow the SC130GS bands: 1,2,4,8,16,32,64.
 */
struct k230_sc_gain {
	u8 coarse;
	u8 fine;
	u32 applied;
};

static inline struct k230_sc_gain k230_sc_again(u32 gain_x1000, u32 lo, u32 hi)
{
	static const u8 coarse_reg[] = { 0x03, 0x07, 0x0f, 0x1f, 0x3f, 0x7f, 0xff };
	struct k230_sc_gain g;
	u32 g32, shift, fine, mul;

	gain_x1000 = k230_clamp_u32(gain_x1000, lo, hi);
	g32 = DIV_ROUND_CLOSEST(gain_x1000 * 32, 1000);
	if (g32 < 0x20)
		g32 = 0x20;
	shift = 0;
	while (shift < 6 && (g32 >> shift) > 0x3f)
		shift++;
	fine = g32 >> shift;
	if (fine < 0x20)
		fine = 0x20;
	if (fine > 0x3f)
		fine = 0x3f;
	mul = 1u << shift;
	g.coarse = coarse_reg[shift];
	g.fine = (u8)fine;
	g.applied = DIV_ROUND_CLOSEST(mul * fine * 1000, 32);
	return g;
}

/* OmniVision again register is gain*16, 0x10 = 1x. */
static inline u32 k230_ov_code(u32 gain_x1000, u32 lo, u32 hi, u32 code_max,
			      u32 *applied)
{
	u32 code;

	gain_x1000 = k230_clamp_u32(gain_x1000, lo, hi);
	code = DIV_ROUND_CLOSEST(gain_x1000 * 16, 1000);
	if (code < 0x10)
		code = 0x10;
	if (code > code_max)
		code = code_max;
	*applied = DIV_ROUND_CLOSEST(code * 1000, 16);
	return code;
}

/* lines stored as lines<<4. nbytes 2 starts at addr (OV5647 0x3501); 3 starts at 0x3500. */
static inline int k230_ov_exposure(struct k230_sensor *sensor, u16 addr,
				  unsigned int nbytes, u32 lines, u32 lo,
				  u32 *applied)
{
	u32 reg;
	int err = 0;

	if (lines < lo)
		lines = lo;
	if (lines > 0xfffff)
		lines = 0xfffff;
	*applied = lines;
	if (sensor->exp_line == lines)
		return 0;
	reg = lines << 4;
	if (nbytes >= 3)
		cci_write(sensor->regmap, CCI_REG8(addr), (reg >> 16) & 0x0f, &err);
	cci_write(sensor->regmap, CCI_REG8(nbytes >= 3 ? addr + 1 : addr),
		  (reg >> 8) & 0xff, &err);
	cci_write(sensor->regmap, CCI_REG8(nbytes >= 3 ? addr + 2 : addr + 1),
		  reg & 0xf0, &err);
	if (!err)
		sensor->exp_line = lines;
	return err;
}

static inline int k230_ov_again(struct k230_sensor *sensor, u16 addr,
			       u32 gain_x1000, u32 lo, u32 hi, u32 code_max,
			       u32 *applied)
{
	u32 code = k230_ov_code(gain_x1000, lo, hi, code_max, applied);
	int err = 0;

	if (sensor->again_code == code)
		return 0;
	cci_write(sensor->regmap, CCI_REG8(addr), (code >> 8) & 0x3f, &err);
	cci_write(sensor->regmap, CCI_REG8(addr + 1), code & 0xff, &err);
	if (!err)
		sensor->again_code = code;
	return err;
}

static inline int k230_ov_vts(struct k230_sensor *sensor, u32 vts)
{
	if (vts < 1)
		vts = 1;
	if (vts > 0xffff)
		vts = 0xffff;
	sensor->frame_len = vts;
	return k230_ae_write16_be(sensor, 0x380e, vts);
}

#endif

