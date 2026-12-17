// SPDX-License-Identifier: GPL-2.0
/*
 * K230 camera-port platform driver.
 *
 * Probe parses the port and does not toggle the sensor. Writing the
 * `power` attribute runs the MCLK / regulator / reset sequence.
 */

#include <linux/device.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/of_graph.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <media/v4l2-fwnode.h>

#include "k230_sensor.h"

static ssize_t state_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	struct k230_cam_port *port = dev_get_drvdata(dev);

	if (!port)
		return sysfs_emit(buf, "\n");
	return sysfs_emit(buf, "%s\n", port->state);
}
static DEVICE_ATTR_RO(state);

static ssize_t sensor_name_show(struct device *dev, struct device_attribute *attr,
				 char *buf)
{
	struct k230_cam_port *port = dev_get_drvdata(dev);

	if (!port || !port->sensor_name)
		return sysfs_emit(buf, "none\n");
	return sysfs_emit(buf, "%s\n", port->sensor_name);
}
static DEVICE_ATTR_RO(sensor_name);

static ssize_t chip_id_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	struct k230_cam_port *port = dev_get_drvdata(dev);

	if (!port || !port->chip_id)
		return sysfs_emit(buf, "none\n");
	return sysfs_emit(buf, "0x%04x\n", port->chip_id);
}
static DEVICE_ATTR_RO(chip_id);

static ssize_t i2c_addr_show(struct device *dev, struct device_attribute *attr,
			      char *buf)
{
	struct k230_cam_port *port = dev_get_drvdata(dev);

	if (!port || !port->i2c_addr)
		return sysfs_emit(buf, "none\n");
	return sysfs_emit(buf, "0x%02x\n", port->i2c_addr);
}
static DEVICE_ATTR_RO(i2c_addr);

static ssize_t modes_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	struct k230_cam_port *port = dev_get_drvdata(dev);
	unsigned int i, kept = 0;
	ssize_t len = 0;

	if (!port)
		return sysfs_emit(buf, "\n");

	for (i = 0; i < port->n_results; i++) {
		const struct k230_mode_result *slot = &port->results[i];
		const struct k230_sensor_mode *mode = slot->mode;
		int n;

		if (slot->reason) {
			n = scnprintf(buf + len, PAGE_SIZE - len,
				      "excluded table=%u %ux%u fps=%u lanes=%u link-freq=%llu reason=%s type=%u%s\n",
				      slot->table_index, mode->width, mode->height,
				      mode->fps_x1000, mode->lanes, mode->link_freq,
				      slot->reason, mode->type,
				      mode->hdr_mode ? " hdr" : "");
		} else {
			n = scnprintf(buf + len, PAGE_SIZE - len,
				      "%u table=%u %ux%u fps=%u lanes=%u link-freq=%llu%s\n",
				      kept, slot->table_index, mode->width,
				      mode->height, mode->fps_x1000, mode->lanes,
				      mode->link_freq, mode->hdr_mode ? " hdr" : "");
			kept++;
		}
		if (n <= 0)
			break;
		len += n;
	}
	return len;
}
static DEVICE_ATTR_RO(modes);

static int k230_sensor_parse_i2c(struct k230_cam_port *port,
				 struct device_node *np)
{
	struct device_node *i2c_np;
	struct i2c_adapter *adap;

	i2c_np = of_parse_phandle(np, "i2c-bus", 0);
	if (!i2c_np) {
		dev_err(port->dev, "i2c-bus phandle missing\n");
		return -EINVAL;
	}

	if (!of_device_is_available(i2c_np)) {
		dev_err(port->dev, "i2c-bus %pOF is disabled\n", i2c_np);
		of_node_put(i2c_np);
		return -ENODEV;
	}

	adap = of_find_i2c_adapter_by_node(i2c_np);
	of_node_put(i2c_np);
	if (!adap) {
		dev_err(port->dev, "i2c-bus adapter is not ready\n");
		return -EPROBE_DEFER;
	}

	port->i2c_bus = adap->nr;
	i2c_put_adapter(adap);
	return 0;
}

static void k230_sensor_parse_ircut(struct k230_cam_port *port,
				    struct device_node *np)
{
	bool level = of_property_read_bool(np, "canaan,ircut-gpios");
	bool pulse = of_property_read_bool(np, "canaan,ircut-open-gpios") ||
		     of_property_read_bool(np, "canaan,ircut-close-gpios");

	if (level && pulse) {
		dev_err(port->dev, "ircut level and pulse properties both set\n");
		port->ircut = "invalid";
		return;
	}
	if (pulse)
		port->ircut = "pulse";
	else if (level)
		port->ircut = "level";
	else
		port->ircut = "none";
}

static void k230_sensor_parse_vcm(struct k230_cam_port *port,
				  struct device_node *np)
{
	struct device_node *vcm;
	const char *name;

	port->vcm = "none";
	vcm = of_get_child_by_name(np, "vcm");
	if (!vcm)
		return;

	if (!of_property_read_string(vcm, "canaan,candidates", &name))
		port->vcm = name;
	of_node_put(vcm);
}

static void k230_sensor_parse_regulators(struct k230_cam_port *port,
					 struct device_node *np)
{
	static const char * const names[] = { "dovdd", "avdd", "dvdd" };
	int i, ret;
	bool any = false;

	for (i = 0; i < 3; i++) {
		char prop[16];

		port->supplies[i].supply = names[i];
		scnprintf(prop, sizeof(prop), "%s-supply", names[i]);
		if (of_property_read_bool(np, prop))
			any = true;
	}

	/*
	 * No supply in DT means the module is always powered. Skip the
	 * lookup so the regulator core does not announce a dummy rail.
	 */
	if (!any) {
		port->regulators_ok = true;
		port->have_supplies = false;
		port->supply = "none";
		return;
	}

	/* The bulk array has to outlive probe: devm frees it on rmmod. */
	ret = devm_regulator_bulk_get(port->dev, 3, port->supplies);
	if (ret) {
		dev_warn(port->dev, "regulator lookup failed: %d\n", ret);
		port->supply = "fail";
		return;
	}
	port->regulators_ok = true;
	port->have_supplies = true;
	port->supply = "present";
}

/* CSI0 4-lane borrows PHY1, so a live CSI1 port is a board-description error. */
static bool k230_csi0_is_4lane(void)
{
	struct device_node *np, *ep;
	u32 id;
	int n;

	for_each_compatible_node(np, NULL, "canaan,k230-camera-port") {
		if (!of_device_is_available(np))
			continue;
		if (of_property_read_u32(np, "canaan,csi-id", &id) || id != 0)
			continue;
		ep = of_graph_get_next_endpoint(np, NULL);
		n = ep ? of_property_count_u32_elems(ep, "data-lanes") : 0;
		of_node_put(ep);
		of_node_put(np);
		return n == 4;
	}
	return false;
}

static int k230_sensor_parse_endpoint(struct k230_cam_port *port,
				      struct device_node *np)
{
	struct device_node *ep;
	struct v4l2_fwnode_endpoint vep = {
		.bus_type = V4L2_MBUS_CSI2_DPHY,
	};
	struct fwnode_handle *fwnode;
	unsigned int i;
	int ret;

	ep = of_graph_get_next_endpoint(np, NULL);
	if (!ep) {
		dev_err(port->dev, "endpoint missing\n");
		return -EINVAL;
	}

	fwnode = of_fwnode_handle(ep);
	ret = v4l2_fwnode_endpoint_alloc_parse(fwnode, &vep);
	of_node_put(ep);
	if (ret) {
		dev_err(port->dev, "endpoint parse failed: %d\n", ret);
		return ret;
	}

	port->lanes = vep.bus.mipi_csi2.num_data_lanes;
	if (!port->lanes) {
		dev_err(port->dev, "endpoint has no data-lanes\n");
		v4l2_fwnode_endpoint_free(&vep);
		port->state = "skipped";
		return 0;
	}
	if (port->lanes != 1 && port->lanes != 2 && port->lanes != 4) {
		dev_err(port->dev, "data-lanes count %u is not 1, 2 or 4\n",
			port->lanes);
		v4l2_fwnode_endpoint_free(&vep);
		return -EINVAL;
	}
	for (i = 0; i < port->lanes; i++) {
		if (vep.bus.mipi_csi2.data_lanes[i] != i + 1 ||
		    vep.bus.mipi_csi2.lane_polarities[0] ||
		    vep.bus.mipi_csi2.lane_polarities[i + 1]) {
			dev_err(port->dev,
				"data-lanes must be <1>, <1 2> or <1 2 3 4>\n");
			v4l2_fwnode_endpoint_free(&vep);
			return -EINVAL;
		}
	}
	if (port->lanes == 4 && port->csi_id != 0) {
		dev_err(port->dev, "4-lane is supported on CSI0 only\n");
		v4l2_fwnode_endpoint_free(&vep);
		return -EINVAL;
	}
	if (port->csi_id == 1 && k230_csi0_is_4lane()) {
		dev_err(port->dev, "csi1 conflicts with csi0 4-lane\n");
		v4l2_fwnode_endpoint_free(&vep);
		return -EINVAL;
	}

	/* link-frequencies is an optional board limit; without it every mode
	 * frequency is allowed. The receiver PHY band comes from the mode.
	 */
	port->n_link_freq = vep.nr_of_link_frequencies;
	if (!port->n_link_freq) {
		v4l2_fwnode_endpoint_free(&vep);
		return 0;
	}

	port->link_freq = devm_kmemdup(port->dev, vep.link_frequencies,
				       port->n_link_freq * sizeof(u64),
				       GFP_KERNEL);
	v4l2_fwnode_endpoint_free(&vep);
	if (!port->link_freq)
		return -ENOMEM;

	for (i = 0; i < port->n_link_freq; i++)
		dev_dbg(port->dev, "link-freq[%u]=%llu\n", i, port->link_freq[i]);
	return 0;
}

/* Linux gpio numbers on this SoC are dynamic. The pad number used in the
 * board docs is 32 * bank + offset: gpio@9140b000 is 0..31, gpio@9140c000
 * is 32..63. This only reads the specifier. It does not request the pin.
 */
static int k230_sensor_pad_gpio(struct device_node *np, const char *prop)
{
	struct of_phandle_args args;
	struct device_node *ctrl;
	u32 reg[4];
	u64 addr = 0;
	u32 bank = 0;
	int ret;

	ret = of_parse_phandle_with_args(np, prop, "#gpio-cells", 0, &args);
	if (ret)
		return -1;

	ctrl = of_get_parent(args.np);
	if (ctrl && !of_property_read_u32_array(ctrl, "reg", reg, 4))
		addr = ((u64)reg[0] << 32) | reg[1];
	if (addr == 0x9140c000)
		bank = 1;
	ret = bank * 32 + args.args[0];
	of_node_put(ctrl);
	of_node_put(args.np);
	return ret;
}

static int k230_sensor_probe(struct platform_device *pdev)
{
	struct k230_cam_port *port;
	struct device_node *np = pdev->dev.of_node;
	int ret;

	port = devm_kzalloc(&pdev->dev, sizeof(*port), GFP_KERNEL);
	if (!port)
		return -ENOMEM;

	port->dev = &pdev->dev;
	port->i2c_bus = -1;
	port->reset_gpio = -1;
	port->ircut = "none";
	port->vcm = "none";
	port->state = "parsed";
	port->sensor_name = "none";
	port->supply = "none";
	INIT_LIST_HEAD(&port->entry);
	port->mclk_sel = 9;
	port->mclk_div = 25;
	port->i2c_wait_us = 1000;
	mutex_init(&port->lock);
	dev_set_drvdata(&pdev->dev, port);

	if (of_property_read_u32(np, "canaan,csi-id", &port->csi_id) ||
	    of_property_read_u32(np, "canaan,mclk-id", &port->mclk_id) ||
	    of_property_read_u32(np, "canaan,mclk-chip-clk", &port->chip_clk)) {
		dev_err(&pdev->dev, "csi-id, mclk-id or mclk-chip-clk missing\n");
		return -EINVAL;
	}

	ret = k230_sensor_parse_i2c(port, np);
	if (ret)
		return ret;

	port->reset_gpio = k230_sensor_pad_gpio(np, "reset-gpios");

	k230_sensor_parse_ircut(port, np);
	k230_sensor_parse_vcm(port, np);
	k230_sensor_parse_regulators(port, np);

	ret = k230_sensor_parse_endpoint(port, np);
	if (ret)
		return ret;

	if (!strcmp(port->state, "skipped"))
		dev_info(&pdev->dev, "csi%u: scan skipped\n", port->csi_id);
	else
		k230_sensor_scan(port);
	k230_sensor_reset_idle(port);

	ret = device_create_file(&pdev->dev, &dev_attr_state);
	if (ret)
		return ret;
	ret = device_create_file(&pdev->dev, &dev_attr_sensor_power);
	if (ret)
		goto err_state;
	ret = device_create_file(&pdev->dev, &dev_attr_sensor_name);
	if (ret)
		goto err_power;
	ret = device_create_file(&pdev->dev, &dev_attr_chip_id);
	if (ret)
		goto err_name;
	ret = device_create_file(&pdev->dev, &dev_attr_i2c_addr);
	if (ret)
		goto err_id;
	ret = device_create_file(&pdev->dev, &dev_attr_modes);
	if (ret)
		goto err_addr;
	ret = k230_sensor_v4l2_register(port);
	if (ret)
		goto err_modes;
	k230_sensor_debug_add(port);
	return 0;

err_modes:
	device_remove_file(&pdev->dev, &dev_attr_modes);
err_addr:
	device_remove_file(&pdev->dev, &dev_attr_i2c_addr);
err_id:
	device_remove_file(&pdev->dev, &dev_attr_chip_id);
err_name:
	device_remove_file(&pdev->dev, &dev_attr_sensor_name);
err_power:
	device_remove_file(&pdev->dev, &dev_attr_sensor_power);
err_state:
	device_remove_file(&pdev->dev, &dev_attr_state);
	k230_sensor_power_shutdown(port);
	return ret;
}

static int k230_sensor_remove(struct platform_device *pdev)
{
	struct k230_cam_port *port = platform_get_drvdata(pdev);

	device_remove_file(&pdev->dev, &dev_attr_modes);
	device_remove_file(&pdev->dev, &dev_attr_i2c_addr);
	device_remove_file(&pdev->dev, &dev_attr_chip_id);
	device_remove_file(&pdev->dev, &dev_attr_sensor_name);
	device_remove_file(&pdev->dev, &dev_attr_sensor_power);
	device_remove_file(&pdev->dev, &dev_attr_state);
	if (port) {
		k230_sensor_debug_del(port);
		k230_sensor_v4l2_unregister(port);
		k230_sensor_power_shutdown(port);
	}
	return 0;
}

static const struct of_device_id k230_sensor_of_match[] = {
	{ .compatible = "canaan,k230-camera-port" },
	{ }
};
MODULE_DEVICE_TABLE(of, k230_sensor_of_match);

static struct platform_driver k230_sensor_driver = {
	.probe = k230_sensor_probe,
	.remove = k230_sensor_remove,
	.driver = {
		.name = "k230-sensor",
		.of_match_table = k230_sensor_of_match,
		.pm = &k230_sensor_pm_ops,
	},
};
static int __init k230_sensor_init(void)
{
	int ret;

	ret = k230_sensor_debug_init();
	if (ret)
		return ret;
	ret = platform_driver_register(&k230_sensor_driver);
	if (ret)
		k230_sensor_debug_exit();
	return ret;
}

static void __exit k230_sensor_exit(void)
{
	platform_driver_unregister(&k230_sensor_driver);
	k230_sensor_debug_exit();
}

module_init(k230_sensor_init);
module_exit(k230_sensor_exit);

MODULE_DESCRIPTION("K230 camera-port parser");
MODULE_LICENSE("GPL");
