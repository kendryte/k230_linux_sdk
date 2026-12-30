// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2022, Canaan Bright Sight Co., Ltd
 *
 * All enquiries to https://www.canaan-creative.com/
 *
 */

#include "drm/drm_bridge.h"
#include "drm/drm_of.h"
#include <linux/clk.h>
#include <linux/component.h>
#include <linux/crc-ccitt.h>
#include <linux/module.h>
#include <linux/of_address.h>
#include <linux/phy/phy-mipi-dphy.h>
#include <linux/phy/phy.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/reset.h>
#include <linux/slab.h>

#include <drm/drm_atomic_helper.h>
#include <drm/drm_mipi_dsi.h>
#include <drm/drm_panel.h>
#include <drm/drm_print.h>
#include <drm/drm_probe_helper.h>
#include <drm/drm_simple_kms_helper.h>
#include "canaan_dsi.h"
#include <video/mipi_display.h>

#define DSI_GEN_HDR 0x6c
#define DSI_GEN_PLD_DATA 0x70
#define DSI_CMD_PKT_STATUS 0x74
#define GEN_RD_CMD_BUSY BIT(6)
#define GEN_PLD_R_FULL BIT(5)
#define GEN_PLD_R_EMPTY BIT(4)
#define GEN_PLD_W_FULL BIT(3)
#define GEN_PLD_W_EMPTY BIT(2)
#define GEN_CMD_FULL BIT(1)
#define GEN_CMD_EMPTY BIT(0)
#define PHY_IF_CFG (0xa4)
#define CLKMGR_CFG (0x08)
#define GEN_VCID (0x30)
#define VID_PKT_SIZE (0x3c)
#define VID_NUM_CHUNKS (0x40)
#define VID_NULL_SIZE (0x44)
#define VID_HSA_TIME (0x48)
#define VID_HBP_TIME (0x4c)
#define VID_HLINE_TIME (0x50)
#define VID_VSA_LINES (0x54)
#define VID_VBP_LINES (0x58)
#define VID_VFP_LINES (0x5c)
#define VID_VACTIVE_LINES (0x60)
#define DSI_TO_CNT_CFG 0x78
#define HSTX_TO_CNT(p) (((p)&0xffff) << 16)
#define LPRX_TO_CNT(p) ((p)&0xffff)
#define DSI_BTA_TO_CNT 0x8c
#define MODE_CFG (0x34)
#define VID_MODE_CFG (0x38)
#define CMD_MODE_CFG (0x68)
#define DPI_COLOR_CODING (0x10)
#define LPCLK_CTRL (0x94)
#define PCKHDL_CFG (0x2c)

#define CMD_PKT_STATUS_TIMEOUT_US 20000

#define TXPHY_445_5_M (295)
#define TXPHY_445_5_N (15)
#define TXPHY_445_5_VOC (0x19)
#define TXPHY_445_5_HS_FREQ (0x96)

#define TXPHY_891_M (295)
#define TXPHY_891_N (15)
#define TXPHY_891_VOC (0x09)
#define TXPHY_891_HS_FREQ (0x96)

#define TXPHY_475_M (196)
#define TXPHY_475_N (9)
#define TXPHY_475_VOC (0x17)
#define TXPHY_475_HS_FREQ (0xa3)

#define DSI_PHY_TMR_LPCLK_CFG	0x98
#define DSI_PHY_TMR_CFG		0x9c
#define DSI_PHY_TMR_RD_CFG	0xf4

#define TO_CLK_DIVISION(div)		(((div) & 0xff) << 8)
#define TX_ESC_CLK_DIVISION(div)	((div) & 0xff)
#define PHY_HS2LP_TIME_V131(lbcc)	(((lbcc) & 0x3ff) << 16)
#define PHY_LP2HS_TIME_V131(lbcc)	((lbcc) & 0x3ff)
#define PHY_CLKHS2LP_TIME(lbcc)		(((lbcc) & 0x3ff) << 16)
#define PHY_CLKLP2HS_TIME(lbcc)		((lbcc) & 0x3ff)
#define MAX_RD_TIME_V131(lbcc)		((lbcc) & 0x7fff)
/*
 * DPI_COLOR_CODING[3:0] = colour depth; 0x5 selects 24-bit RGB888.  bit8
 * (loosely-18 packing) applies only to the 18-bit codings and is left clear
 * for 24-bit, so the coding value is 0x5 (not 0x105).
 */
#define DPI_COLOR_CODING_24BIT		0x5

struct canaan_dsi_hsfreq_range {
	u64 min_freq;
	u64 max_freq;
	u8 hsfreqrange;
};

/*
 * Sorted by descending min_freq.  canaan_dsi_calc_hsfreqrange() returns the
 * first row whose [min_freq, max_freq] contains the bit rate, so new rows must
 * keep this order (the high rows deliberately share max_freq = 2500 Mbps).
 */
static const struct canaan_dsi_hsfreq_range canaan_hsfreq_ranges[] = {
	{ 2363125000ULL, 2500000000ULL, 0x49 }, { 2315625000ULL, 2500000000ULL, 0x48 }, { 2268125000ULL, 2500000000ULL, 0x47 },
	{ 2220625000ULL, 2480625000ULL, 0x46 }, { 2173125000ULL, 2428125000ULL, 0x45 }, { 2125625000ULL, 2375625000ULL, 0x44 },
	{ 2078125000ULL, 2323125000ULL, 0x43 }, { 2030625000ULL, 2270625000ULL, 0x42 }, { 1983125000ULL, 2218125000ULL, 0x41 },
	{ 1935625000ULL, 2165625000ULL, 0x40 }, { 1888125000ULL, 2113125000ULL, 0x0F }, { 1840625000ULL, 2060625000ULL, 0x3F },
	{ 1793125000ULL, 2008125000ULL, 0x2F }, { 1745625000ULL, 1955625000ULL, 0x1E }, { 1698125000ULL, 1903125000ULL, 0x0E },
	{ 1650625000ULL, 1850625000ULL, 0x3E }, { 1603125000ULL, 1798125000ULL, 0x2E }, { 1555625000ULL, 1745625000ULL, 0x1D },
	{ 1508125000ULL, 1693125000ULL, 0x0D }, { 1460625000ULL, 1640625000ULL, 0x3D }, { 1413125000ULL, 1588125000ULL, 0x2C },
	{ 1365625000ULL, 1535625000ULL, 0x1C }, { 1318125000ULL, 1483125000ULL, 0x0C }, { 1270625000ULL, 1430625000ULL, 0x3C },
	{ 1223125000ULL, 1378125000ULL, 0x2B }, { 1175625000ULL, 1325625000ULL, 0x1B }, { 1128125000ULL, 1273125000ULL, 0x0B },
	{ 1080625000ULL, 1220625000ULL, 0x3B }, { 1033125000ULL, 1168125000ULL, 0x2A }, { 985625000ULL, 1115625000ULL, 0x1A },
	{ 938125000ULL, 1063125000ULL, 0x0A },  { 890625000ULL, 1010625000ULL, 0x3A },  { 843125000ULL, 958125000ULL, 0x29 },
	{ 795625000ULL, 905625000ULL, 0x19 },   { 748125000ULL, 853125000ULL, 0x09 },   { 700625000ULL, 800625000ULL, 0x39 },
	{ 653125000ULL, 748125000ULL, 0x28 },   { 605625000ULL, 695625000ULL, 0x18 },   { 558125000ULL, 643125000ULL, 0x07 },
	{ 510625000ULL, 590625000ULL, 0x37 },   { 463125000ULL, 538125000ULL, 0x26 },   { 415625000ULL, 485625000ULL, 0x16 },
	{ 368125000ULL, 433125000ULL, 0x05 },   { 320625000ULL, 380625000ULL, 0x35 },   { 296875000ULL, 354375000ULL, 0x25 },
	{ 273125000ULL, 328125000ULL, 0x14 },   { 249375000ULL, 301875000ULL, 0x04 },   { 225625000ULL, 275625000ULL, 0x33 },
	{ 211375000ULL, 259875000ULL, 0x23 },   { 197125000ULL, 244125000ULL, 0x13 },   { 182875000ULL, 228375000ULL, 0x03 },
	{ 168625000ULL, 212625000ULL, 0x32 },   { 159125000ULL, 202125000ULL, 0x22 },   { 149625000ULL, 191625000ULL, 0x12 },
	{ 140125000ULL, 181125000ULL, 0x02 },   { 130625000ULL, 170625000ULL, 0x31 },   { 121125000ULL, 160125000ULL, 0x21 },
	{ 111625000ULL, 149625000ULL, 0x11 },   { 102125000ULL, 139125000ULL, 0x01 },   { 92625000ULL, 128625000ULL, 0x30 },
	{ 83125000ULL, 118125000ULL, 0x20 },    { 80000000ULL, 107625000ULL, 0x10 },    { 80000000ULL, 97125000ULL, 0x00 },
};

static u8 canaan_dsi_calc_hsfreqrange(u64 bitrate_hz)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(canaan_hsfreq_ranges); i++) {
		if (bitrate_hz >= canaan_hsfreq_ranges[i].min_freq &&
		    bitrate_hz <= canaan_hsfreq_ranges[i].max_freq)
			return canaan_hsfreq_ranges[i].hsfreqrange;
	}

	pr_warn("canaan-dsi: lane bitrate %llu Hz out of hsfreqrange table (80-2500 Mbps); using code 0x00\n",
		bitrate_hz);
	return 0;
}

/*
 * D-PHY LP<->HS transition timings: lane rate (Mbps) -> cycle counts.
 * Verbatim from RT-Smart dphy_timings[]; nearest-rate entry is selected.
 */
struct canaan_dsi_dphy_timing {
	u32 rate_mbps;
	u16 clk_lp2hs;
	u16 clk_hs2lp;
	u16 data_lp2hs;
	u16 data_hs2lp;
};

static const struct canaan_dsi_dphy_timing canaan_dphy_timings[] = {
	{ 80, 21, 17, 15, 10 },     { 90, 23, 17, 16, 10 },     { 100, 22, 17, 16, 10 },
	{ 110, 25, 18, 17, 11 },    { 120, 26, 20, 18, 11 },    { 130, 27, 19, 19, 11 },
	{ 140, 27, 19, 19, 11 },    { 150, 28, 20, 20, 12 },    { 160, 30, 21, 22, 13 },
	{ 170, 30, 21, 23, 13 },    { 180, 31, 21, 23, 13 },    { 190, 32, 22, 24, 13 },
	{ 205, 35, 22, 25, 13 },    { 220, 37, 26, 27, 15 },    { 235, 38, 28, 27, 16 },
	{ 250, 41, 29, 30, 17 },    { 275, 43, 29, 32, 18 },    { 300, 45, 32, 35, 19 },
	{ 325, 48, 33, 36, 18 },    { 350, 51, 35, 40, 20 },    { 400, 59, 37, 44, 21 },
	{ 450, 65, 40, 49, 23 },    { 500, 71, 41, 54, 24 },    { 550, 77, 44, 57, 26 },
	{ 600, 82, 46, 64, 27 },    { 650, 87, 48, 67, 28 },    { 700, 94, 52, 71, 29 },
	{ 750, 99, 52, 75, 31 },    { 800, 105, 55, 82, 32 },   { 850, 110, 58, 85, 32 },
	{ 900, 115, 58, 88, 35 },   { 950, 120, 62, 93, 36 },   { 1000, 128, 63, 99, 38 },
	{ 1050, 132, 65, 102, 38 }, { 1100, 138, 67, 106, 39 }, { 1150, 146, 69, 112, 42 },
	{ 1200, 151, 71, 117, 43 }, { 1250, 153, 74, 120, 45 }, { 1300, 160, 73, 124, 46 },
	{ 1350, 165, 76, 130, 47 }, { 1400, 172, 78, 134, 49 }, { 1450, 177, 80, 138, 49 },
	{ 1500, 183, 81, 143, 52 }, { 1550, 191, 84, 147, 52 }, { 1600, 194, 85, 152, 52 },
	{ 1650, 201, 86, 155, 53 }, { 1700, 208, 88, 161, 53 }, { 1750, 212, 89, 165, 53 },
	{ 1800, 220, 90, 171, 54 }, { 1850, 223, 92, 175, 54 }, { 1900, 231, 91, 180, 55 },
	{ 1950, 236, 95, 185, 56 }, { 2000, 243, 97, 190, 56 }, { 2050, 248, 99, 194, 58 },
	{ 2100, 252, 100, 199, 59 },{ 2150, 259, 102, 204, 61 },{ 2200, 266, 105, 210, 62 },
	{ 2250, 269, 109, 213, 63 },{ 2300, 272, 109, 217, 65 },{ 2350, 281, 112, 225, 66 },
	{ 2400, 283, 115, 226, 66 },{ 2450, 282, 115, 226, 67 },{ 2500, 281, 118, 227, 67 },
};

static void canaan_dsi_get_dphy_timing(u32 lane_mbps,
				       struct canaan_dsi_dphy_timing *out)
{
	u32 min_diff = 0xffffffffU;
	int i, best = -1;

	for (i = 0; i < ARRAY_SIZE(canaan_dphy_timings); i++) {
		u32 rate = canaan_dphy_timings[i].rate_mbps;
		u32 diff = lane_mbps > rate ? lane_mbps - rate : rate - lane_mbps;

		if (diff < min_diff) {
			min_diff = diff;
			best = i;
		}
	}

	if (best < 0) {
		/*
		 * Only reachable if the table is emptied by a future edit; keep
		 * *out zeroed instead of dereferencing canaan_dphy_timings[-1].
		 */
		memset(out, 0, sizeof(*out));
		return;
	}
	*out = canaan_dphy_timings[best];
}

static inline void dsi_write(struct canaan_dsi *dsi, u32 reg, u32 val)
{
	writel(val, dsi->base + reg);
}

static inline u32 dsi_read(struct canaan_dsi *dsi, u32 reg)
{
	return readl(dsi->base + reg);
}

static void canaan_dsi_inst_abort(struct canaan_dsi *dsi)
{
	// TODO
}

static int canaan_dsi_inst_wait_for_completion(struct canaan_dsi *dsi)
{
	// TODO
	return 0;
}

static int dw_mipi_dsi_gen_pkt_hdr_write(struct canaan_dsi *dsi, u32 hdr_val)
{
	int ret;
	u32 val;

	ret = readl_poll_timeout(dsi->base + DSI_CMD_PKT_STATUS, val,
				 !(val & GEN_CMD_FULL), 1000,
				 CMD_PKT_STATUS_TIMEOUT_US);
	if (ret) {
		dev_err(dsi->dev, "failed to get available command FIFO\n");
		return ret;
	}

	dsi_write(dsi, DSI_GEN_HDR, hdr_val);
	return 0;
}

static int canaan_dsi_dcs_write_short(struct canaan_dsi *dsi,
				      const struct mipi_dsi_msg *msg)
{
	uint32_t hdr_val = 0;
	uint32_t vcid = msg->channel;
	__le32 word = 0;
	const u8 *tx_buf = msg->tx_buf;

	hdr_val = (tx_buf[0] << 8) + (vcid << 6) + 0x5;
	memcpy(&word, &hdr_val, sizeof(hdr_val));
	return dw_mipi_dsi_gen_pkt_hdr_write(dsi, le32_to_cpu(word));
}

static int canaan_dsi_dcs_write_long(struct canaan_dsi *dsi,
				     const struct mipi_dsi_msg *msg)
{
	int ret = 0;
	uint32_t val;
	uint32_t hdr_val = 0;
	uint32_t len = msg->tx_len;
	uint32_t pld_data_bytes = sizeof(u32);
	uint32_t vcid = msg->channel;
	__le32 word;
	const u8 *tx_buf = msg->tx_buf;

	while (len) {
		if (len < pld_data_bytes) {
			word = 0;
			memcpy(&word, tx_buf, len);
			dsi_write(dsi, DSI_GEN_PLD_DATA, le32_to_cpu(word));
			len = 0;
		} else {
			memcpy(&word, tx_buf, pld_data_bytes);
			dsi_write(dsi, DSI_GEN_PLD_DATA, le32_to_cpu(word));
			tx_buf += pld_data_bytes;
			len -= pld_data_bytes;
		}

		ret = readl_poll_timeout(dsi->base + DSI_CMD_PKT_STATUS, val,
					 !(val & GEN_PLD_W_FULL), 1000,
					 CMD_PKT_STATUS_TIMEOUT_US);
		if (ret) {
			dev_err(dsi->dev,
				"failed to get available write payload FIFO\n");
			return ret;
		}
	}
	word = 0;
	// set cmd tpye
	hdr_val = (msg->tx_len << 8) + (vcid << 6) + 0x39;
	memcpy(&word, &hdr_val, sizeof(hdr_val));
	return dw_mipi_dsi_gen_pkt_hdr_write(dsi, le32_to_cpu(word));
}

static int canaan_dsi_dcs_read(struct canaan_dsi *dsi,
			       const struct mipi_dsi_msg *msg)
{
	// TODO
	return 1;
}

static void canaan_dsi_set_lan_num(struct canaan_dsi *dsi, int lan_num)
{
	switch (lan_num) {
	case 1:
		dsi_write(dsi, PHY_IF_CFG, 0x2800);
		break;
	case 2:
		dsi_write(dsi, PHY_IF_CFG, 0x2801);
		break;
	case 4:
		dsi_write(dsi, PHY_IF_CFG, 0x2803);
		break;
	default:
		dev_err(dsi->dev, "dsi lane num only support 1 , 2, 4 lane\n");
		break;
	}
}

static u32 canaan_dsi_get_hcomponent_lbcc(struct canaan_dsi *dsi,
					  const struct drm_display_mode *mode,
					  u32 hcomponent)
{
	u32 frac, lbcc;

	lbcc = hcomponent * dsi->phy_freq / 8;

	frac = lbcc % dsi->clk_freq;
	lbcc = lbcc / dsi->clk_freq;
	if (frac)
		lbcc++;

	return lbcc;
}

static void canaan_dsi_set_dpi_timing(struct canaan_dsi *dsi,
				      struct drm_display_mode *mode)
{
	u32 htotal, hsa, hbp, hact, lbcc, vsa, vbp, vfp, vact;

	htotal = mode->htotal;
	hsa = mode->hsync_end - mode->hsync_start;
	hbp = mode->htotal - mode->hsync_end;
	hact = mode->hdisplay;

	vsa = mode->vsync_end - mode->vsync_start;
	vbp = mode->vtotal - mode->vsync_end;
	vact = mode->vdisplay;
	vfp = mode->vtotal - vsa - vbp - vact;

	dsi_write(dsi, VID_PKT_SIZE, hact);
	dsi_write(dsi, VID_NUM_CHUNKS, 0);
	dsi_write(dsi, VID_NULL_SIZE, 0);

	// set hsa
	lbcc = canaan_dsi_get_hcomponent_lbcc(dsi, mode, hsa);
	dsi_write(dsi, VID_HSA_TIME, lbcc);

	// set hbp
	lbcc = canaan_dsi_get_hcomponent_lbcc(dsi, mode, hbp);
	dsi_write(dsi, VID_HBP_TIME, lbcc);

	// set hline
	lbcc = canaan_dsi_get_hcomponent_lbcc(dsi, mode, htotal);
	dsi_write(dsi, VID_HLINE_TIME, lbcc);

	// set vsa
	dsi_write(dsi, VID_VSA_LINES, vsa);
	// set vbp
	dsi_write(dsi, VID_VBP_LINES, vbp);
	// set vfp
	dsi_write(dsi, VID_VFP_LINES, vfp);
	// set vline
	dsi_write(dsi, VID_VACTIVE_LINES, vact);
}

void canaan_dsi_lpdt_init(struct canaan_dsi *dsi, struct drm_display_mode *mode)
{
	/*
	 * ESC/timeout clock dividers, computed from the lane byte clock like
	 * RT-Smart (dwc_dsi_init) instead of the former hardcoded 0x108.
	 * esc_rate = 20 MHz (max ESC clock), to_rate = 1 MHz.
	 */
	u32 lane_mbps = dsi->phy_freq / 1000;
	u32 lane_byte_mbps = lane_mbps / 8;
	u32 esc_rate = 20;
	u32 esc_div = lane_byte_mbps ? (lane_byte_mbps + esc_rate - 1) / esc_rate : 1;
	u32 to_div = lane_byte_mbps ? lane_byte_mbps : 1;

	/*
	 * TO_CLK_DIVISION is 8-bit.  Above ~2048 Mbps the lane byte clock exceeds
	 * 255 MHz, and clamping the divider makes the timeout clock slightly
	 * faster than its nominal 1 MHz (a shorter timeout) -- an intentional,
	 * harmless trade-off for our panels.
	 */
	if (to_div > 255)
		to_div = 255;

	// set lpdt div
	dsi_write(dsi, CLKMGR_CFG,
		  TO_CLK_DIVISION(to_div) | TX_ESC_CLK_DIVISION(esc_div));
	// set vcid
	dsi_write(dsi, GEN_VCID, 0x303);
	// stt dpi tinging
	canaan_dsi_set_dpi_timing(dsi, mode);
	/*
	 * TODO dw drv improvements
	 * compute high speed transmission counter timeout according
	 * to the timeout clock division (TO_CLK_DIVISION) and byte lane...
	 */
	// dsi_write(dsi, DSI_TO_CNT_CFG, HSTX_TO_CNT(1000) | LPRX_TO_CNT(1000));
	/*
	 * TODO dw drv improvements
	 * the Bus-Turn-Around Timeout Counter should be computed
	 * according to byte lane...
	 */
	// dsi_write(dsi, DSI_BTA_TO_CNT, 0xd00);

	dsi_write(dsi, MODE_CFG, 0x1);
	dsi_write(dsi, VID_MODE_CFG, 0xbf02);
	dsi_write(dsi, CMD_MODE_CFG, 0x10f7f01);
	dsi_write(dsi, PCKHDL_CFG, 0x1c);
	dsi_write(dsi, 0x4, 0x1);
}

static void canaan_mipi_dsi_set_dsi_enable(struct canaan_dsi *dsi)
{
	struct canaan_dsi_dphy_timing t;
	u32 lane_mbps = dsi->phy_freq / 1000;
	u32 data_lp2hs;

	/* D-PHY LP<->HS timings from the lane rate, like RT-Smart. */
	canaan_dsi_get_dphy_timing(lane_mbps, &t);
	data_lp2hs = t.data_lp2hs + t.clk_lp2hs;

	dsi_write(dsi, DPI_COLOR_CODING, DPI_COLOR_CODING_24BIT);
	dsi_write(dsi, DSI_PHY_TMR_CFG,
		  PHY_HS2LP_TIME_V131(t.data_hs2lp) |
			  PHY_LP2HS_TIME_V131(data_lp2hs));
	dsi_write(dsi, DSI_PHY_TMR_RD_CFG, MAX_RD_TIME_V131(10000));
	dsi_write(dsi, DSI_PHY_TMR_LPCLK_CFG,
		  PHY_CLKHS2LP_TIME(t.clk_hs2lp) |
			  PHY_CLKLP2HS_TIME(t.clk_lp2hs));
	dsi_write(dsi, 0xc4, 0xffffffff);
	dsi_write(dsi, 0xc8, 0xffffffff);
	dsi_write(dsi, MODE_CFG, 0x0);
	dsi_write(dsi, CMD_MODE_CFG, 0x0);
	dsi_write(dsi, LPCLK_CTRL, 0x3);
	dsi_write(dsi, LPCLK_CTRL, 0x1);
}

static void canaan_mipi_dsi_set_test_mode(struct canaan_dsi *dsi)
{
	uint32_t reg = 0;
	//1. set MODE_CFG register to enable Video mode

	//2. Configure the DPI_COLOR_CODING register.

	//3. Configure the frame using the registers

	//4. Configure the pattern generation mode
	reg = dsi_read(dsi, VID_MODE_CFG);
	reg = (reg & ~(BIT_MASK(20))) | (1 << 20);
	reg = (reg & ~(BIT_MASK(24))) | (1 << 24);
	reg = (reg & ~(BIT_MASK(16))) | (1 << 16);
	dsi_write(dsi, VID_MODE_CFG, reg);
}

static int canaan_dsi_clk_cfg(struct canaan_dsi *dsi, u32 clk)
{
	struct mipi_dsi_device *device = dsi->device;
	u32 val, div, phy_clk_freq, voc_freq, i, m, n = 0, voc;
	u64 cmp, tmp, diff, closest = 100000000;
	void *dis_clk;

	div = DIV64_U64_ROUND_CLOSEST(594000, clk);
	dsi->clk_freq = 594000 / div;
	phy_clk_freq = dsi->clk_freq * 3 * 8 / device->lanes / 2;
	if (phy_clk_freq > 1250000 || phy_clk_freq < 40000)
		return -1;
	else if (phy_clk_freq < 55000)
		voc = 0x3f;
	else if (phy_clk_freq < 82500)
		voc = 0x37;
	else if (phy_clk_freq < 110000)
		voc = 0x2f;
	else if (phy_clk_freq < 165000)
		voc = 0x27;
	else if (phy_clk_freq < 220000)
		voc = 0x1f;
	else if (phy_clk_freq < 330000)
		voc = 0x17;
	else if (phy_clk_freq < 440000)
		voc = 0x0f;
	else if (phy_clk_freq < 660000)
		voc = 0x07;
	else if (phy_clk_freq < 1149000)
		voc = 0x03;
	else
		voc = 0x01;

	voc_freq = phy_clk_freq * (1 << (voc >> 4));
	cmp = voc_freq;
	cmp = cmp * 1000;
	cmp = div64_u64(cmp, 24);
	for (i = 1; i <= 16; i++) {
		tmp = cmp * i + 500000;
		val = div64_u64(tmp, 1000000);
		if (val > 625)
			continue;
		tmp = val * 1000000 / i;
		diff = abs(cmp - tmp);
		if (closest > diff) {
			closest = diff;
			n = i;
			m = val;
			if (diff == 0)
				break;
		}
	}
	if (!n)
		return -1;
	voc_freq = 24000;
	voc_freq = voc_freq * 2 * m;
	voc_freq = div64_u64(voc_freq, n);
	voc_freq = div64_u64(voc_freq, (1 << (voc >> 4)));
	dsi->phy_freq = voc_freq;

	dis_clk = ioremap(0x91100000, 0x1000);
	val = readl(dis_clk + 0x78);
	val = (val & ~(GENMASK(10, 3))) | ((div - 1) << 3);
	val = val | (1 << 31);
	writel(val, dis_clk + 0x78);
	iounmap(dis_clk);

	/*
	 * hsfreqrange from the DDR bit rate (dsi->phy_freq is in kHz) like
	 * RT-Smart (0x80 | hsfreqrange), replacing the hardcoded 0x96.
	 */
	k230_dsi_config_4lan_phy(dsi, m - 2, n - 1, voc,
				 0x80 | canaan_dsi_calc_hsfreqrange(
						(u64)dsi->phy_freq * 1000));

	return 0;
}

static void canaan_dsi_encoder_enable(struct drm_encoder *encoder)
{
	struct canaan_dsi *dsi = encoder_to_canaan_dsi(encoder);
	struct drm_display_mode *adjusted_mode =
		&encoder->crtc->state->adjusted_mode;
	struct mipi_dsi_device *device = dsi->device;
	int dsi_test_en = 0;

	DRM_DEBUG_DRIVER("Enabling DSI output\n");

	dev_vdbg(dsi->dev, "DSI encoder enable %u\n", adjusted_mode->clock);
	if (canaan_dsi_clk_cfg(dsi, adjusted_mode->clock))
		dev_err(dsi->dev, "MIPI clock not support\n");

	// set dsi lan num
	canaan_dsi_set_lan_num(dsi, device->lanes);
	// set lpdt
	canaan_dsi_lpdt_init(dsi, adjusted_mode);

	/*
	 * Enable the DSI block.
	 */

	if (dsi->panel)
		drm_panel_prepare(dsi->panel);

	/*
	 * FIXME: This should be moved after the switch to HS mode.
	 *
	 * Unfortunately, once in HS mode, it seems like we're not
	 * able to send DCS commands anymore, which would prevent any
	 * panel to send any DCS command as part as their enable
	 * method, which is quite common.
	 *
	 * I haven't seen any artifact due to that sub-optimal
	 * ordering on the panels I've tested it with, so I guess this
	 * will do for now, until that IP is better understood.
	 */
	if (dsi->panel)
		drm_panel_enable(dsi->panel);

	//dsi enable
	canaan_mipi_dsi_set_dsi_enable(dsi);

	if (dsi_test_en == 1)
		canaan_mipi_dsi_set_test_mode(dsi);
}

static void canaan_dsi_encoder_disable(struct drm_encoder *encoder)
{
	struct canaan_dsi *dsi = encoder_to_canaan_dsi(encoder);

	DRM_DEBUG_DRIVER("Disabling DSI output\n");

	if (dsi->panel) {
		drm_panel_disable(dsi->panel);
		drm_panel_unprepare(dsi->panel);
	}
}

bool canaan_dsi_encoder_mode_fixup(struct drm_encoder *encoder,
				   const struct drm_display_mode *mode,
				   struct drm_display_mode *adjusted_mode)
{
	u32 div;

	div = DIV64_U64_ROUND_CLOSEST(594000, mode->clock);
	adjusted_mode->clock = 594000 / div;

	return true;
}

static int canaan_dsi_get_modes(struct drm_connector *connector)
{
	struct canaan_dsi *dsi = connector_to_canaan_dsi(connector);
	if (dsi->panel)
		return drm_panel_get_modes(dsi->panel, connector);
	else
		return drm_bridge_get_modes(dsi->bridge, connector);
}

static const struct drm_connector_helper_funcs
	canaan_dsi_connector_helper_funcs = {
		.get_modes = canaan_dsi_get_modes,
	};

static enum drm_connector_status
canaan_dsi_connector_detect(struct drm_connector *connector, bool force)
{
	struct canaan_dsi *dsi = connector_to_canaan_dsi(connector);

	return (dsi->panel || dsi->bridge) ? connector_status_connected :
			    connector_status_disconnected;
}

static const struct drm_connector_funcs canaan_dsi_connector_funcs = {
	.detect = canaan_dsi_connector_detect,
	.fill_modes = drm_helper_probe_single_connector_modes,
	.destroy = drm_connector_cleanup,
	.reset = drm_atomic_helper_connector_reset,
	.atomic_duplicate_state = drm_atomic_helper_connector_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_connector_destroy_state,
};

static const struct drm_encoder_helper_funcs canaan_dsi_enc_helper_funcs = {
	.mode_fixup = canaan_dsi_encoder_mode_fixup,
	.disable = canaan_dsi_encoder_disable,
	.enable = canaan_dsi_encoder_enable,
};

static int canaan_dsi_attach(struct mipi_dsi_host *host,
			     struct mipi_dsi_device *device)
{
	struct canaan_dsi *dsi = host_to_canaan_dsi(host);

	dsi->connector.status = connector_status_connected;
	dsi->device = device;

	dev_info(host->dev, "Attached device %s\n", device->name);

	return 0;
}

static int canaan_dsi_detach(struct mipi_dsi_host *host,
			     struct mipi_dsi_device *device)
{
	struct canaan_dsi *dsi = host_to_canaan_dsi(host);

	dsi->panel = NULL;
	dsi->device = NULL;
	dsi->bridge = NULL;

	return 0;
}

static ssize_t canaan_dsi_transfer(struct mipi_dsi_host *host,
				   const struct mipi_dsi_msg *msg)
{
	struct canaan_dsi *dsi = host_to_canaan_dsi(host);
	int ret;

	ret = canaan_dsi_inst_wait_for_completion(dsi);
	if (ret < 0)
		canaan_dsi_inst_abort(dsi);

	switch (msg->type) {
	case MIPI_DSI_DCS_SHORT_WRITE:
		ret = canaan_dsi_dcs_write_short(dsi, msg);
		break;
	case MIPI_DSI_GENERIC_SHORT_WRITE_2_PARAM:
	case MIPI_DSI_DCS_LONG_WRITE:
	case MIPI_DSI_DCS_SHORT_WRITE_PARAM:
		ret = canaan_dsi_dcs_write_long(dsi, msg);
		break;

	case MIPI_DSI_DCS_READ:
		if (msg->rx_len == 1) {
			ret = canaan_dsi_dcs_read(dsi, msg);
			break;
		}
		fallthrough;
	default:
		ret = -EINVAL;
	}
	return ret;
}

static const struct mipi_dsi_host_ops canaan_dsi_host_ops = {
	.attach = canaan_dsi_attach,
	.detach = canaan_dsi_detach,
	.transfer = canaan_dsi_transfer,
};

static int canaan_dsi_bind(struct device *dev, struct device *master,
			   void *data)
{
	struct drm_device *drm = data;
	struct canaan_dsi *dsi = dev_get_drvdata(dev);
	int ret;

	drm_encoder_helper_add(&dsi->encoder, &canaan_dsi_enc_helper_funcs);
	ret = drm_simple_encoder_init(drm, &dsi->encoder, DRM_MODE_ENCODER_DSI);
	if (ret) {
		dev_err(dsi->dev, "Couldn't initialise the DSI encoder\n");
		return ret;
	}
	dsi->encoder.possible_crtcs = BIT(0);

	dsi->drm = drm;

	ret = drm_of_find_panel_or_bridge(dsi->dev->of_node, 1, -1, &dsi->panel, &dsi->bridge);
	if (!dsi->panel && !dsi->bridge) {
		/*
		 * Typically -EPROBE_DEFER (e.g. the lt9611/panel bridge driver
		 * hasn't registered yet): component_bind_all() won't call
		 * .unbind for a component whose .bind just failed, so clean up
		 * the encoder we already initialized above ourselves, or a
		 * later successful retry re-inits it on top of this one.
		 */
		drm_encoder_cleanup(&dsi->encoder);
		return ret;
	}

	if (dsi->panel) {
		drm_connector_helper_add(&dsi->connector,
					&canaan_dsi_connector_helper_funcs);
		ret = drm_connector_init(dsi->drm, &dsi->connector,
					&canaan_dsi_connector_funcs,
					DRM_MODE_CONNECTOR_DSI);
		if (ret) {
			dev_err(dsi->dev, "Couldn't initialise the DSI connector\n");
			goto err_cleanup_connector;
		}

		drm_connector_attach_encoder(&dsi->connector, &dsi->encoder);
	}

	if (dsi->bridge)
		drm_bridge_attach(&dsi->encoder, dsi->bridge, NULL, DRM_BRIDGE_ATTACH_NO_CONNECTOR);

	return 0;

err_cleanup_connector:
	drm_encoder_cleanup(&dsi->encoder);
	return ret;
}

static void canaan_dsi_unbind(struct device *dev, struct device *master,
			      void *data)
{
	struct canaan_dsi *dsi = dev_get_drvdata(dev);

	/*
	 * component_bind_all() retries every component's .bind from scratch
	 * (e.g. after -EPROBE_DEFER from a not-yet-ready bridge on another
	 * component). Unlike canaan_vo, dsi itself is allocated once in
	 * probe(), but canaan_dsi_bind() re-runs drm_simple_encoder_init()/
	 * drm_connector_init() on the same embedded dsi->encoder/connector
	 * each retry. Without tearing those down here first, the retry
	 * re-initializes DRM objects that are still linked into (or whose
	 * memory is still referenced by) the mode_config being destroyed,
	 * corrupting its plane/crtc/encoder lists.
	 *
	 * drm_encoder_cleanup() auto-detaches any bridge still in the
	 * encoder's bridge_chain (see its kernel-doc) and memsets the
	 * encoder, so it must run after drm_connector_cleanup() and is
	 * skipped when bind never got far enough to init the encoder.
	 */
	if (dsi->panel)
		drm_connector_cleanup(&dsi->connector);
	if (dsi->panel || dsi->bridge)
		drm_encoder_cleanup(&dsi->encoder);

	dsi->drm = NULL;
}

static const struct component_ops canaan_dsi_ops = {
	.bind = canaan_dsi_bind,
	.unbind = canaan_dsi_unbind,
};

static int canaan_dsi_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct canaan_dsi *dsi;
	struct resource *res;
	int ret;

	dsi = devm_kzalloc(dev, sizeof(*dsi), GFP_KERNEL);
	if (!dsi)
		return -ENOMEM;
	dev_set_drvdata(dev, dsi);
	dsi->dev = dev;
	dsi->host.ops = &canaan_dsi_host_ops;
	dsi->host.dev = dev;

	// DSI Device Tree Read..
	// get dsi base addr
	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	dsi->base = devm_ioremap_resource(dev, res);
	if (IS_ERR(dsi->base)) {
		dev_err(dev, "Couldn't map the DSI encoder registers\n");
		return PTR_ERR(dsi->base);
	}

	ret = mipi_dsi_host_register(&dsi->host);
	if (ret) {
		dev_err(dev, "Couldn't register MIPI-DSI host\n");
		goto err_unprotect_clk;
	}

	ret = component_add(&pdev->dev, &canaan_dsi_ops);
	if (ret) {
		dev_err(dev, "Couldn't register our component\n");
		goto err_remove_dsi_host;
	}

	return 0;

err_remove_dsi_host:
	mipi_dsi_host_unregister(&dsi->host);
err_unprotect_clk:
	clk_rate_exclusive_put(dsi->mod_clk);
	return ret;
}

static int canaan_dsi_remove(struct platform_device *pdev)
{
	return 0;
}

static const struct of_device_id canaan_dsi_of_table[] = {
	{ .compatible = "canaan,k230-mipi-dsi" },
	{}
};
MODULE_DEVICE_TABLE(of, canaan_dsi_of_table);

struct platform_driver canaan_dsi_driver = {
	.probe		= canaan_dsi_probe,
	.remove		= canaan_dsi_remove,
	.driver		= {
		.name		= "canaan-mipi-dsi",
		.of_match_table	= canaan_dsi_of_table,
	},
};

MODULE_AUTHOR("");
MODULE_DESCRIPTION("Canaan K230 DSI Driver");
MODULE_LICENSE("GPL");
