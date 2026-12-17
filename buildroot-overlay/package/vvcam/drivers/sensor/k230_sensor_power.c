// SPDX-License-Identifier: GPL-2.0
/*
 * MCLK and the sensor power sequence.
 *
 * The register program is the same read-modify-write as vvcam/src/k230_mclk.c.
 * sel/div come from the detected sensor. The debug `sensor_power` attribute
 * only turns the port on or off.
 *
 * Order: regulators (dovdd, avdd, dvdd), MCLK, release powerdown, hold reset
 * for 1 ms, then wait 1 ms before the caller may touch I2C.
 */

#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/pm_runtime.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/spinlock.h>

#include "k230_sensor.h"

#define K230_SYSCTL_BASE	0x91100000UL
#define K230_MCLK_OFFSET	0x6c
#define K230_MCLK_STROBE	BIT(31)

/* Same numeric values as vvcam_mclk.h / the RTOS selector. */
#define K230_MCLK_PLL0_DIV4	5
#define K230_MCLK_PLL1_DIV3	8
#define K230_MCLK_PLL1_DIV4	9

#define GC2093_RESET_ASSERT_US	1000
#define GC2093_I2C_WAIT_US	1000

static DEFINE_SPINLOCK(k230_mclk_lock);

static int k230_mclk_hw_sel(u8 sel)
{
	switch (sel) {
	case K230_MCLK_PLL0_DIV4:
		return 2;
	case K230_MCLK_PLL1_DIV3:
		return 0;
	case K230_MCLK_PLL1_DIV4:
		return 1;
	case 0:
	case 1:
	case 2:
		return sel;
	default:
		return -EINVAL;
	}
}

static void k230_mclk_update(u32 *reg, u32 id, bool enable, int hw_sel, u8 div_field)
{
	u32 en_bit, sel_shift, div_shift;

	switch (id) {
	case 0:
		en_bit = 0;
		sel_shift = 3;
		div_shift = 5;
		break;
	case 1:
		en_bit = 1;
		sel_shift = 10;
		div_shift = 12;
		break;
	case 2:
		en_bit = 2;
		sel_shift = 17;
		div_shift = 19;
		break;
	default:
		return;
	}

	*reg &= ~BIT(en_bit);
	if (enable)
		*reg |= BIT(en_bit);
	if (!enable)
		return;

	*reg &= ~((3u << sel_shift) | (31u << div_shift));
	*reg |= ((hw_sel & 3) << sel_shift) | ((div_field & 31) << div_shift);
}

static void k230_mclk_write(void __iomem *base, u32 value)
{
	writel(value | K230_MCLK_STROBE, base + K230_MCLK_OFFSET);
	writel(value & ~K230_MCLK_STROBE, base + K230_MCLK_OFFSET);
}

static int k230_sensor_mclk_apply(struct k230_cam_port *port, u8 sel, u8 div)
{
	int hw_sel;
	u32 reg;
	unsigned long flags;

	if (port->mclk_id > 2)
		return -EINVAL;

	hw_sel = k230_mclk_hw_sel(sel);
	if (hw_sel < 0)
		return hw_sel;
	if (div < 1)
		div = 1;
	if (div > 32)
		div = 32;

	if (!port->sysctl) {
		port->sysctl = devm_ioremap(port->dev, K230_SYSCTL_BASE, 0x1000);
		if (!port->sysctl)
			return -ENOMEM;
	}

	spin_lock_irqsave(&k230_mclk_lock, flags);
	reg = readl(port->sysctl + K230_MCLK_OFFSET);
	k230_mclk_update(&reg, port->mclk_id, true, hw_sel, div - 1);
	k230_mclk_write(port->sysctl, reg);
	reg = readl(port->sysctl + K230_MCLK_OFFSET) & ~K230_MCLK_STROBE;
	spin_unlock_irqrestore(&k230_mclk_lock, flags);

	port->mclk_reg = reg;
	port->mclk_on = true;
	return 0;
}

static int k230_sensor_mclk_off(struct k230_cam_port *port)
{
	u32 reg;
	unsigned long flags;

	if (port->mclk_id > 2)
		return -EINVAL;
	if (!port->sysctl) {
		port->sysctl = devm_ioremap(port->dev, K230_SYSCTL_BASE, 0x1000);
		if (!port->sysctl)
			return -ENOMEM;
	}

	spin_lock_irqsave(&k230_mclk_lock, flags);
	reg = readl(port->sysctl + K230_MCLK_OFFSET);
	k230_mclk_update(&reg, port->mclk_id, false, 0, 0);
	k230_mclk_write(port->sysctl, reg);
	reg = readl(port->sysctl + K230_MCLK_OFFSET) & ~K230_MCLK_STROBE;
	spin_unlock_irqrestore(&k230_mclk_lock, flags);

	port->mclk_reg = reg;
	port->mclk_on = false;
	return 0;
}

/*
 * reset-gpios on this board is GPIO_ACTIVE_HIGH and is already requested by
 * vvcam_mipi. Logical 1 is the running level (the same value mipi leaves
 * after its probe pulse). A second gpiod_get fails with -EBUSY; the existing
 * descriptor is used in that case and is not released here.
 */
static int k230_sensor_gpio_get(struct k230_cam_port *port, const char *con_id,
				struct gpio_desc **out, bool *owned)
{
	struct gpio_desc *desc;
	int gpio;

	if (*out)
		return 0;

	desc = gpiod_get(port->dev, con_id, GPIOD_ASIS);
	if (!IS_ERR(desc)) {
		*out = desc;
		*owned = true;
		return 0;
	}
	if (PTR_ERR(desc) != -EBUSY)
		return PTR_ERR(desc);

	gpio = of_get_named_gpio(port->dev->of_node, con_id, 0);
	if (gpio == -EPROBE_DEFER)
		return gpio;
	if (gpio < 0) {
		char prop[32];

		scnprintf(prop, sizeof(prop), "%s-gpios", con_id);
		gpio = of_get_named_gpio(port->dev->of_node, prop, 0);
	}
	if (gpio < 0)
		return gpio;

	desc = gpio_to_desc(gpio);
	if (!desc)
		return -ENOENT;
	*out = desc;
	*owned = false;
	return 0;
}

static int k230_sensor_claim_pins(struct k230_cam_port *port)
{
	int ret;

	if (!of_property_read_bool(port->dev->of_node, "reset-gpios")) {
		port->reset = NULL;
	} else {
		ret = k230_sensor_gpio_get(port, "reset", &port->reset,
					   &port->reset_owned);
		if (ret) {
			dev_err(port->dev, "reset gpio: %d\n", ret);
			return ret;
		}
	}

	if (port->pwdn ||
	    !of_property_read_bool(port->dev->of_node, "powerdown-gpios"))
		return 0;

	ret = k230_sensor_gpio_get(port, "powerdown", &port->pwdn, &port->pwdn_owned);
	if (ret)
		dev_warn(port->dev, "powerdown gpio: %d\n", ret);
	return 0;
}

static void k230_sensor_drive_reset(struct k230_cam_port *port, int released)
{
	if (!port->reset)
		return;
	gpiod_direction_output(port->reset, released);
	gpiod_set_value_cansleep(port->reset, released);
}

static int k230_sensor_power_on_locked(struct k230_cam_port *port)
{
	int ret;

	if (port->powered)
		return 0;

	if (!port->regulators_ok)
		return -ENODEV;

	ret = k230_sensor_claim_pins(port);
	if (ret)
		return ret;

	if (port->have_supplies) {
		ret = regulator_bulk_enable(3, port->supplies);
		if (ret) {
			dev_err(port->dev, "regulator enable failed: %d\n", ret);
			return ret;
		}
	}

	/* Hold reset down before the clock starts toggling the pin. */
	k230_sensor_drive_reset(port, 0);
	if (port->pwdn)
		gpiod_direction_output(port->pwdn, 1);

	/*
	 * Each probe applies this candidate's own sel/div, then power_off
	 * clears the enable before the next candidate.
	 */
	if (port->chip_clk) {
		ret = k230_sensor_mclk_apply(port, port->mclk_sel, port->mclk_div);
		if (ret) {
			if (port->have_supplies)
				regulator_bulk_disable(3, port->supplies);
			return ret;
		}
	}

	if (port->pwdn)
		gpiod_set_value_cansleep(port->pwdn, 0);

	usleep_range(GC2093_RESET_ASSERT_US, GC2093_RESET_ASSERT_US + 200);
	k230_sensor_drive_reset(port, 1);
	if (!port->i2c_wait_us)
		port->i2c_wait_us = GC2093_I2C_WAIT_US;
	usleep_range(port->i2c_wait_us, port->i2c_wait_us + 200);

	port->powered = true;
	return 0;
}

static int k230_sensor_power_off_locked(struct k230_cam_port *port)
{
	if (!port->powered)
		return 0;

	usleep_range(GC2093_I2C_WAIT_US, GC2093_I2C_WAIT_US + 200);
	k230_sensor_drive_reset(port, 0);
	if (port->pwdn)
		gpiod_set_value_cansleep(port->pwdn, 1);
	if (port->mclk_on)
		k230_sensor_mclk_off(port);
	if (port->have_supplies)
		regulator_bulk_disable(3, port->supplies);
	port->powered = false;
	return 0;
}

int k230_sensor_power_on(struct k230_cam_port *port)
{
	int ret;

	mutex_lock(&port->lock);
	ret = k230_sensor_power_on_locked(port);
	mutex_unlock(&port->lock);
	return ret;
}

int k230_sensor_power_off(struct k230_cam_port *port)
{
	int ret;

	mutex_lock(&port->lock);
	ret = k230_sensor_power_off_locked(port);
	mutex_unlock(&port->lock);
	return ret;
}

/*
 * Scan leaves reset asserted and MCLK gated. The existing userspace driver
 * only turns MCLK back on; it never pulses this GPIO, and vvcam_mipi left
 * the pin at the running level. Put that level back while this module stays
 * loaded. The next power_on still pulses reset itself.
 */
void k230_sensor_reset_idle(struct k230_cam_port *port)
{
	mutex_lock(&port->lock);
	if (!port->powered && port->reset) {
		k230_sensor_drive_reset(port, 1);
	}
	mutex_unlock(&port->lock);
}

void k230_sensor_power_shutdown(struct k230_cam_port *port)
{
	mutex_lock(&port->lock);
	k230_sensor_power_off_locked(port);
	/*
	 * mipi probed the sensor out of reset and the old daemon does not
	 * pulse this GPIO. Put that level back before the module goes away.
	 */
	if (port->reset) {
		k230_sensor_drive_reset(port, 1);
		if (port->reset_owned)
			gpiod_put(port->reset);
		port->reset = NULL;
		port->reset_owned = false;
	}
	if (port->pwdn) {
		if (port->pwdn_owned)
			gpiod_put(port->pwdn);
		port->pwdn = NULL;
		port->pwdn_owned = false;
	}
	mutex_unlock(&port->lock);
}

static int k230_rpm_resume(struct device *dev)
{
	struct k230_cam_port *port = dev_get_drvdata(dev);

	if (!port)
		return -ENODEV;
	return k230_sensor_power_on(port);
}

static int k230_rpm_suspend(struct device *dev)
{
	struct k230_cam_port *port = dev_get_drvdata(dev);
	int ret;

	if (!port)
		return -ENODEV;
	ret = k230_sensor_power_off(port);
	if (!ret)
		k230_sensor_reset_idle(port);
	return ret;
}

const struct dev_pm_ops k230_sensor_pm_ops = {
	SET_RUNTIME_PM_OPS(k230_rpm_suspend, k230_rpm_resume, NULL)
};

static ssize_t sensor_power_show(struct device *dev, struct device_attribute *attr,
				  char *buf)
{
	struct k230_cam_port *port = dev_get_drvdata(dev);

	if (!port)
		return -ENODEV;
	if (!port->powered)
		return sysfs_emit(buf, "0\n");
	return sysfs_emit(buf, "1 reg=0x%08x\n", port->mclk_reg);
}

static ssize_t sensor_power_store(struct device *dev, struct device_attribute *attr,
				   const char *buf, size_t count)
{
	struct k230_cam_port *port = dev_get_drvdata(dev);
	int ret;

	if (!port)
		return -ENODEV;
	if (sysfs_streq(buf, "1"))
		ret = k230_sensor_power_on(port);
	else if (sysfs_streq(buf, "0"))
		ret = k230_sensor_power_off(port);
	else
		return -EINVAL;
	return ret ? ret : count;
}
/* `power` is already the runtime-PM directory on a platform device. */
DEVICE_ATTR_RW(sensor_power);
