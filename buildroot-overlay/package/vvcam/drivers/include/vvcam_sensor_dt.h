/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __VVCAM_SENSOR_DT_H__
#define __VVCAM_SENSOR_DT_H__

#include <linux/of.h>
#include <linux/of_graph.h>
#include <linux/errno.h>
#include <linux/kernel.h>

/* ISP sink pads are 0, 5 and 10: one port, then four source pads. */
#define VVCAM_DT_ISP_PAD_STRIDE 5

#ifndef VVCAM_DT_MAX_SENSORS
#define VVCAM_DT_MAX_SENSORS 3
#endif

/**
 * Return true if DT node mipi.N exists and is available (status okay).
 */
static inline bool vvcam_mipi_slot_enabled(unsigned int slot)
{
	char name[16];
	struct device_node *mipi_np;
	bool enabled;

	snprintf(name, sizeof(name), "mipi.%u", slot);
	mipi_np = of_find_node_by_name(NULL, name);
	if (!mipi_np)
		return false;

	enabled = of_device_is_available(mipi_np);
	of_node_put(mipi_np);
	return enabled;
}

/**
 * camera-port linked from /cameras/ports to ISP sink pad (slot * 5), or NULL.
 * The slot counts only when mipi.N is okay and that port is available.
 * Caller must of_node_put() the result.
 */
static inline struct device_node *
vvcam_camera_port_for_slot(struct device_node *cameras, unsigned int slot)
{
	struct device_node *ep;
	struct device_node *cam;

	if (!cameras || !vvcam_mipi_slot_enabled(slot))
		return NULL;

	ep = of_graph_get_endpoint_by_regs(cameras, slot * VVCAM_DT_ISP_PAD_STRIDE, 0);
	if (!ep)
		return NULL;

	cam = of_graph_get_remote_port_parent(ep);
	of_node_put(ep);
	if (!cam)
		return NULL;

	if (!of_device_is_available(cam) ||
	    !of_device_is_compatible(cam, "canaan,k230-camera-port")) {
		of_node_put(cam);
		return NULL;
	}

	return cam;
}

/**
 * Count continuous camera ports starting at slot 0.
 * @cameras is the /cameras node that owns the ISP sink ports.
 * Stops at the first slot whose mipi node is disabled or whose ISP pad
 * has no available camera-port. Returns 1..VVCAM_DT_MAX_SENSORS, or
 * -EINVAL when the node is missing or slot 0 is not connected.
 */
static inline int vvcam_count_sensors_from_dt(struct device_node *cameras)
{
	int n;

	if (!cameras)
		return -EINVAL;

	for (n = 0; n < VVCAM_DT_MAX_SENSORS; n++) {
		struct device_node *cam = vvcam_camera_port_for_slot(cameras, n);

		if (!cam)
			break;
		of_node_put(cam);
	}

	if (n == 0)
		return -EINVAL;

	return n;
}

/* Board camera graph. ISP sink ports live here, next to the camera-port nodes. */
static inline struct device_node *vvcam_find_cameras_node(void)
{
	struct device_node *np;

	np = of_find_node_by_path("/cameras");
	if (np)
		return np;

	return of_find_node_by_name(NULL, "cameras");
}

#endif /* __VVCAM_SENSOR_DT_H__ */
