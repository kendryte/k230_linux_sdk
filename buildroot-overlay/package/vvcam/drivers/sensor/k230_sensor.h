/* SPDX-License-Identifier: GPL-2.0 */
#ifndef K230_SENSOR_H
#define K230_SENSOR_H

#include <linux/device.h>
#include <linux/fwnode.h>
#include <linux/pm.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/regulator/consumer.h>
#include <linux/types.h>

#include "k230_sensor_types.h"

struct gpio_desc;
struct i2c_client;
struct k230_vcm;
struct regmap;
struct v4l2_subdev;

struct regmap *devm_cci_regmap_init_i2c(struct i2c_client *client,
					int reg_addr_bits);

struct k230_mclk_cfg {
	u8 sel;
	u8 div;
};

struct k230_reg {
	u16 addr;
	u8 val;
};

/* Zero is Bayer. bit_width alone still selects a Bayer mbus code. */
enum k230_bus_fmt {
	K230_BUS_BAYER = 0,
	K230_BUS_YUV422_8,
};

struct k230_sensor_mode {
	/* K230_* value and identifier from k230_sensor_types.h. */
	u16 type;
	const char *name;
	u32 width;
	u32 height;
	u32 fps_x1000;
	u8 lanes;
	u64 link_freq;
	struct k230_mclk_cfg mclk;
	bool needs_soc_mclk;
	/* Zero means the v4l2 layer fills a default. */
	u8 bit_width;
	u8 bus_fmt;
	u32 phy_freq_mhz;
	u32 vts;
	u32 line_time_ns;
	u32 exp_min;
	u32 exp_max_margin;
	u32 again_min_x1000;
	u32 again_max_x1000;
	u32 dgain_min_x1000;
	u32 dgain_max_x1000;
	u32 gain_min_x1000;
	u32 gain_max_x1000;
	u8 int_time_delay_frame;
	u8 gain_delay_frame;
	/* Bayer per orientation, same order as k230_sensor_desc.bayer.
	 * NULL means the desc table. Set it when this readout (binning
	 * against full pixel) starts on a different CFA row or column.
	 */
	const u8 *bayer;
	const struct k230_reg *regs;
	const struct k230_reg *regs_xtal;
	/* Zero hdr_mode and exp_num means a linear mode. */
	u8 hdr_mode;
	u8 stitching_mode;
	u8 exp_num;
	u8 hdr_ratio_locked;
	u32 exp_step;
	u32 exp_long_min;
	u32 exp_long_max;
	u32 exp_short_min;
	u32 exp_short_max;
	u32 exp_vs_min;
	u32 exp_vs_max;
	u32 hdr_ratio_ls_x1000;
	u32 hdr_ratio_svs_x1000;
};

struct k230_sensor {
	struct regmap *regmap;
	struct k230_cam_port *port;
	u16 addr;
	bool hflip;
	bool vflip;
	/* Last orientation bytes recorded from the mode table. */
	u8 flip_base;
	u8 mirror_base;
	/* Vertical window start for normal and inverted readout, for sensors
	 * whose crop origin moves with the readout direction.
	 */
	u16 vstart;
	u16 vstart_inv;
	/* Last exposure lines and analogue-gain code written. 0 means none. */
	u32 exp_line;
	u32 again_code;
	/* Last HDR lane values written. Index 0/1/2 is long/short/very-short. */
	u32 hdr_exp[3];
	u32 hdr_again[3];
	/* Frame length last given to set_vts, or the mode VTS before that. */
	u32 frame_len;
};

struct k230_sensor_ops {
	int (*read_chip_id)(struct k230_sensor *sensor, u32 *id);
	int (*set_mode)(struct k230_sensor *sensor, const struct k230_sensor_mode *mode);
	int (*s_stream)(struct k230_sensor *sensor, bool on);
	int (*set_test_pattern)(struct k230_sensor *sensor, u32 index);
	int (*set_exposure)(struct k230_sensor *sensor, u32 lines, u32 *applied);
	int (*set_again)(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied);
	/*
	 * HDR lane write. lines/gain_x1000 and applied are long, short,
	 * very-short. NULL on a linear sensor.
	 */
	int (*set_hdr_exposure)(struct k230_sensor *sensor,
				const struct k230_sensor_mode *mode,
				const u32 *lines, u32 *applied);
	int (*set_hdr_again)(struct k230_sensor *sensor,
			     const struct k230_sensor_mode *mode,
			     const u32 *gain_x1000, u32 *applied);
	int (*set_dgain)(struct k230_sensor *sensor, u32 gain_x1000, u32 *applied);
	int (*set_vts)(struct k230_sensor *sensor, u32 vts);
	int (*group_hold)(struct k230_sensor *sensor, bool on);
	/* Write the current orientation. NULL means the sensor applies it
	 * only from set_mode, so a change while streaming is rejected.
	 */
	int (*set_flip)(struct k230_sensor *sensor, bool hflip, bool vflip);
};

struct k230_sensor_desc {
	const char *name;
	const u16 *i2c_addrs;
	u32 chip_id;
	u32 chip_id_mask;
	u8 reg_addr_bits;
	const struct k230_sensor_mode *modes;
	unsigned int num_modes;
	u32 power_on_delay_us;
	/* Bayer for mirror none, horizontal, vertical, both.
	 * 0 RGGB, 1 GRBG, 2 GBRG, 3 BGGR. Copied from the RTOS
	 * sensor_init mirror switch, not from a single formula.
	 */
	u8 bayer[4];
	const struct k230_sensor_ops *ops;
};

#define K230_BAYER_RGGB	0
#define K230_BAYER_GRBG	1
#define K230_BAYER_GBRG	2
#define K230_BAYER_BGGR	3

struct k230_mode_result {
	const struct k230_sensor_mode *mode;
	unsigned int table_index;
	const char *reason;
};

#define K230_MAX_MODES 8

struct k230_cam_port {
	struct device *dev;
	struct mutex lock;
	void __iomem *sysctl;
	u32 csi_id;
	u32 mclk_id;
	u32 chip_clk;
	int i2c_bus;
	int reset_gpio;
	unsigned int lanes;
	u64 *link_freq;
	unsigned int n_link_freq;
	const char *ircut;
	const char *vcm;
	const char *state;
	struct regulator_bulk_data supplies[3];
	bool regulators_ok;
	bool have_supplies;
	const char *supply;
	struct list_head entry;
	struct gpio_desc *reset;
	struct gpio_desc *pwdn;
	bool reset_owned;
	bool pwdn_owned;
	bool powered;
	bool mclk_on;
	u32 mclk_reg;
	u8 mclk_sel;
	u8 mclk_div;
	u32 i2c_wait_us;
	const struct k230_sensor_desc *sensor;
	const char *sensor_name;
	u32 chip_id;
	u16 i2c_addr;
	struct k230_mode_result results[K230_MAX_MODES];
	unsigned int n_results;
	unsigned int n_modes;
	u64 scan_us;
	struct k230_sensor_video *video;
	bool vcm_found;
	struct k230_vcm *lens;
};

struct k230_sensor_video;

const struct k230_sensor_desc *k230_sensor_find_desc(const char *name);
/* Same layout as cci_read. A miss during scan stays silent. */
int k230_cci_read(struct regmap *map, u32 reg, u64 *val);
unsigned int k230_sensor_desc_count(void);
const struct k230_sensor_desc *k230_sensor_desc_get(unsigned int index);
void k230_sensor_scan(struct k230_cam_port *port);
int k230_sensor_v4l2_register(struct k230_cam_port *port);
void k230_sensor_v4l2_unregister(struct k230_cam_port *port);
/* 0 when this camera-port has a detected sensor, otherwise -ENODEV. */
int k230_sensor_port_state(struct fwnode_handle *port);
int k230_sensor_debug_init(void);
void k230_sensor_debug_exit(void);
void k230_sensor_debug_add(struct k230_cam_port *port);
void k230_sensor_debug_del(struct k230_cam_port *port);

int k230_vcm_detect(struct k230_cam_port *port);
int k230_vcm_attach(struct k230_cam_port *port, struct v4l2_subdev *sensor);
void k230_vcm_detach(struct k230_cam_port *port);
int k230_vcm_power(struct k230_cam_port *port, bool on);

int k230_sensor_power_on(struct k230_cam_port *port);
int k230_sensor_power_off(struct k230_cam_port *port);
void k230_sensor_reset_idle(struct k230_cam_port *port);
/* Drop the sysfs caller first. Turns power off, then releases reset. */
void k230_sensor_power_shutdown(struct k230_cam_port *port);

extern struct device_attribute dev_attr_sensor_power;
extern const struct dev_pm_ops k230_sensor_pm_ops;

#endif
