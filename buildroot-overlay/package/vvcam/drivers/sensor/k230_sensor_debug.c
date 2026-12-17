// SPDX-License-Identifier: GPL-2.0
/*
 * One formatted view of every camera port:
 *   cat /proc/k230-sensor
 */

#include <linux/kernel.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>

#include "k230_sensor.h"

static LIST_HEAD(k230_sensor_ports);
static DEFINE_MUTEX(k230_sensor_ports_lock);
static struct proc_dir_entry *k230_sensor_proc;

void k230_sensor_debug_add(struct k230_cam_port *port)
{
	mutex_lock(&k230_sensor_ports_lock);
	list_add_tail(&port->entry, &k230_sensor_ports);
	mutex_unlock(&k230_sensor_ports_lock);
}

void k230_sensor_debug_del(struct k230_cam_port *port)
{
	mutex_lock(&k230_sensor_ports_lock);
	list_del_init(&port->entry);
	mutex_unlock(&k230_sensor_ports_lock);
}

int k230_sensor_port_state(struct fwnode_handle *fwnode)
{
	struct k230_cam_port *port;
	struct device_node *np = to_of_node(fwnode);
	int ret = -ENODEV;

	if (!np)
		return -EINVAL;

	mutex_lock(&k230_sensor_ports_lock);
	list_for_each_entry(port, &k230_sensor_ports, entry) {
		if (port->dev->of_node != np)
			continue;
		ret = (port->sensor && port->n_modes) ? 0 : -ENODEV;
		break;
	}
	mutex_unlock(&k230_sensor_ports_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(k230_sensor_port_state);

static void k230_sensor_seq_freqs(struct seq_file *s, struct k230_cam_port *port)
{
	unsigned int i;

	if (!port->n_link_freq) {
		seq_puts(s, port->lanes ? "any" : "-");
		return;
	}
	for (i = 0; i < port->n_link_freq; i++)
		seq_printf(s, "%s%llu", i ? "," : "", port->link_freq[i]);
}

static void k230_sensor_seq_summary(struct seq_file *s, struct k230_cam_port *port)
{
	char reset[16];
	const char *name = port->sensor_name ? port->sensor_name : "none";
	const char *state = port->state ? port->state : "absent";
	const char *supply = port->supply ? port->supply : "none";

	if (port->reset_gpio >= 0)
		scnprintf(reset, sizeof(reset), "gpio%d", port->reset_gpio);
	else
		scnprintf(reset, sizeof(reset), "none");

	seq_printf(s, "%-3u %-8s %-8s ", port->csi_id, state, name);
	if (port->chip_id)
		seq_printf(s, "0x%04x  ", port->chip_id);
	else
		seq_puts(s, "-       ");
	if (port->i2c_addr)
		seq_printf(s, "0x%02x  ", port->i2c_addr);
	else
		seq_puts(s, "-     ");
	seq_printf(s, "%-3d %-4u %-3u %-7s %-5u %-7s %-6s %-8s ",
		   port->i2c_bus, port->mclk_id, port->chip_clk, reset,
		   port->lanes, supply, port->ircut ? port->ircut : "none",
		   port->vcm ? port->vcm : "none");
	k230_sensor_seq_freqs(s, port);
	seq_printf(s, "  %llu.%03llu ms\n",
		   port->scan_us / 1000, port->scan_us % 1000);
}

static void k230_sensor_seq_modes(struct seq_file *s, struct k230_cam_port *port)
{
	unsigned int i;

	if (!port->n_results)
		return;

	seq_printf(s, "\ncsi%u %s modes\n", port->csi_id,
		   port->sensor_name ? port->sensor_name : "none");
	for (i = 0; i < port->n_results; i++) {
		const struct k230_mode_result *slot = &port->results[i];
		const struct k230_sensor_mode *mode = slot->mode;
		const char *name = mode->name ? mode->name : "-";

		seq_printf(s, "%-8s %-2u %-42s %4ux%-4u fps=%-6u lanes=%u link-freq=%llu",
			   slot->reason ? "excluded" : "", mode->type, name,
			   mode->width, mode->height, mode->fps_x1000,
			   mode->lanes, mode->link_freq);
		if (slot->reason)
			seq_printf(s, " reason=%s", slot->reason);
		if (mode->hdr_mode)
			seq_puts(s, " hdr");
		seq_putc(s, '\n');
	}
}

static int k230_sensor_status_show(struct seq_file *s, void *unused)
{
	struct k230_cam_port *port;

	mutex_lock(&k230_sensor_ports_lock);
	if (list_empty(&k230_sensor_ports)) {
		seq_puts(s, "no camera port\n");
		mutex_unlock(&k230_sensor_ports_lock);
		return 0;
	}

	seq_puts(s, "csi state    sensor   chip    addr  i2c mclk clk reset   lanes supply  ircut  vcm      link-freq                 scan\n");
	list_for_each_entry(port, &k230_sensor_ports, entry) {
		mutex_lock(&port->lock);
		k230_sensor_seq_summary(s, port);
		mutex_unlock(&port->lock);
	}
	list_for_each_entry(port, &k230_sensor_ports, entry) {
		mutex_lock(&port->lock);
		k230_sensor_seq_modes(s, port);
		mutex_unlock(&port->lock);
	}
	mutex_unlock(&k230_sensor_ports_lock);
	return 0;
}

static int k230_sensor_proc_open(struct inode *inode, struct file *file)
{
	return single_open(file, k230_sensor_status_show, NULL);
}

static const struct proc_ops k230_sensor_proc_ops = {
	.proc_open = k230_sensor_proc_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

int k230_sensor_debug_init(void)
{
	k230_sensor_proc = proc_create("k230-sensor", 0444, NULL,
				       &k230_sensor_proc_ops);
	return 0;
}

void k230_sensor_debug_exit(void)
{
	proc_remove(k230_sensor_proc);
	k230_sensor_proc = NULL;
}
