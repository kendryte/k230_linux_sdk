// SPDX-License-Identifier: GPL-2.0
/*
 * Probe each candidate with its own mode-0 MCLK, then drop power so the
 * address answers nothing. The temporary i2c client is unregistered before
 * returning: a leftover client makes i2cdetect print "UU" and hides the NACK.
 * The client that stays for the subdev is created in the v4l2 step.
 */

#include <linux/i2c.h>
#include <linux/kernel.h>
#include <linux/of.h>
#include <linux/ktime.h>
#include <linux/regmap.h>
#include <linux/string.h>
#include <asm/unaligned.h>
#include <media/v4l2-cci.h>

#include "k230_sensor.h"

int k230_cci_read(struct regmap *map, u32 reg, u64 *val)
{
	bool little_endian = reg & CCI_REG_LE;
	unsigned int len = CCI_REG_WIDTH_BYTES(reg);
	u8 buf[8];
	int ret;

	ret = regmap_bulk_read(map, CCI_REG_ADDR(reg), buf, len);
	if (ret)
		return ret;

	switch (len) {
	case 1:
		*val = buf[0];
		return 0;
	case 2:
		*val = little_endian ? get_unaligned_le16(buf) : get_unaligned_be16(buf);
		return 0;
	default:
		return -EINVAL;
	}
}

static bool k230_link_freq_ok(struct k230_cam_port *port, u64 freq)
{
	unsigned int i;

	if (!port->n_link_freq)
		return true;
	for (i = 0; i < port->n_link_freq; i++) {
		if (port->link_freq[i] == freq)
			return true;
	}
	return false;
}

static const char *k230_mode_reject(struct k230_cam_port *port,
				    const struct k230_sensor_mode *mode)
{
	if (mode->lanes > port->lanes)
		return "lanes";
	if (mode->lanes == 4 && port->csi_id != 0)
		return "not-csi0";
	if (!k230_link_freq_ok(port, mode->link_freq))
		return "link-freq";
	if (mode->needs_soc_mclk && !port->chip_clk)
		return "mclk";
	return NULL;
}

static void k230_filter_modes(struct k230_cam_port *port,
			      const struct k230_sensor_desc *desc)
{
	unsigned int i, kept = 0;

	port->n_results = 0;
	port->n_modes = 0;
	for (i = 0; i < desc->num_modes && port->n_results < K230_MAX_MODES; i++) {
		struct k230_mode_result *slot = &port->results[port->n_results++];

		slot->mode = &desc->modes[i];
		slot->table_index = i;
		slot->reason = k230_mode_reject(port, slot->mode);
		if (!slot->reason)
			kept++;
	}
	port->n_modes = kept;
}

static int k230_try_addr(struct k230_cam_port *port,
			 const struct k230_sensor_desc *desc, u16 addr, u32 *id)
{
	struct i2c_adapter *adap;
	struct i2c_client *client;
	struct k230_sensor sensor;
	int ret;

	adap = i2c_get_adapter(port->i2c_bus);
	if (!adap)
		return -ENODEV;

	client = i2c_new_dummy_device(adap, addr);
	i2c_put_adapter(adap);
	if (IS_ERR(client))
		return PTR_ERR(client);

	sensor.regmap = devm_cci_regmap_init_i2c(client, desc->reg_addr_bits);
	sensor.addr = addr;
	if (IS_ERR(sensor.regmap)) {
		ret = PTR_ERR(sensor.regmap);
		i2c_unregister_device(client);
		return ret;
	}

	ret = desc->ops->read_chip_id(&sensor, id);
	i2c_unregister_device(client);
	return ret;
}

static int k230_probe_desc(struct k230_cam_port *port,
			   const struct k230_sensor_desc *desc)
{
	const u16 *addr;
	u32 id = 0;
	int ret;

	if (!desc->num_modes || !desc->ops || !desc->ops->read_chip_id)
		return -EINVAL;

	port->mclk_sel = desc->modes[0].mclk.sel;
	port->mclk_div = desc->modes[0].mclk.div;
	port->i2c_wait_us = desc->power_on_delay_us;

	ret = k230_sensor_power_on(port);
	if (ret)
		return ret;

	for (addr = desc->i2c_addrs; *addr; addr++) {
		ret = k230_try_addr(port, desc, *addr, &id);
		if (ret)
			continue;
		if ((id & desc->chip_id_mask) == desc->chip_id) {
			port->chip_id = id;
			port->i2c_addr = *addr;
			if (!k230_vcm_detect(port))
				port->vcm = "dw9714p";
			k230_sensor_power_off(port);
			return 0;
		}
		dev_info(port->dev, "csi%u: %s addr 0x%02x id 0x%04x mismatch\n",
			 port->csi_id, desc->name, *addr, id);
	}

	k230_sensor_power_off(port);
	return -ENODEV;
}

static void k230_scan_one(struct k230_cam_port *port,
			  const struct k230_sensor_desc *desc)
{
	int ret;

	ret = k230_probe_desc(port, desc);
	if (ret)
		return;

	k230_filter_modes(port, desc);
	if (!port->n_modes) {
		port->state = "absent";
		port->sensor_name = "none";
		dev_info(port->dev,
			 "csi%u: %s chip 0x%04x @ i2c-%d 0x%02x excluded, absent\n",
			 port->csi_id, desc->name, port->chip_id,
			 port->i2c_bus, port->i2c_addr);
		return;
	}

	port->sensor = desc;
	port->sensor_name = desc->name;
	port->state = "detected";
	dev_info(port->dev, "csi%u: detected %s chip 0x%04x @ i2c-%d 0x%02x\n",
		 port->csi_id, desc->name, port->chip_id,
		 port->i2c_bus, port->i2c_addr);
}

void k230_sensor_scan(struct k230_cam_port *port)
{
	struct device_node *np = port->dev->of_node;
	ktime_t t0 = ktime_get();
	int n, i;

	port->sensor = NULL;
	port->sensor_name = "none";
	port->chip_id = 0;
	port->i2c_addr = 0;
	port->n_results = 0;
	port->n_modes = 0;
	port->vcm_found = false;
	port->state = "absent";

	/*
	 * The property only narrows the list. With it absent, walk every
	 * compiled sensor in table order. That is the automatic scan.
	 */
	n = of_property_count_strings(np, "canaan,sensor-candidates");
	if (n <= 0) {
		for (i = 0; i < k230_sensor_desc_count() && !port->chip_id; i++)
			k230_scan_one(port, k230_sensor_desc_get(i));
	} else {
		for (i = 0; i < n && !port->chip_id; i++) {
			const char *name;
			const struct k230_sensor_desc *desc;

			if (of_property_read_string_index(np,
							  "canaan,sensor-candidates",
							  i, &name))
				break;
			desc = k230_sensor_find_desc(name);
			if (!desc) {
				dev_info(port->dev,
					 "csi%u: candidate %s is not built in\n",
					 port->csi_id, name);
				continue;
			}
			k230_scan_one(port, desc);
		}
	}

	if (!port->chip_id)
		dev_info(port->dev, "csi%u: no sensor detected\n", port->csi_id);

	port->scan_us = ktime_us_delta(ktime_get(), t0);
}
