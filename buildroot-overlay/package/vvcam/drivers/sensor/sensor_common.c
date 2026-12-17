// SPDX-License-Identifier: GPL-2.0
/*
 * Scan list for every compiled sensor. Each sensor file owns its own
 * descriptor; this file only decides the order. The order follows the
 * RTOS sensor_probes[] list. GC2053 is not in that list; it shares
 * 0x37 with GC2093 and stays immediately after it. IMX675 and IMX290
 * share 0x1a with IMX335 and stay in front of it. IMX415 shares 0x37
 * and stays behind GC2093.
 */

#include <linux/string.h>

#include "k230_sensor.h"

extern const struct k230_sensor_desc gc2093_desc;
extern const struct k230_sensor_desc gc2053_desc;
extern const struct k230_sensor_desc ov5647_desc;
extern const struct k230_sensor_desc sc132gs_desc;
extern const struct k230_sensor_desc ov9732_desc;
extern const struct k230_sensor_desc ov9286_desc;
extern const struct k230_sensor_desc sc130gs_desc;
extern const struct k230_sensor_desc xs9950_desc;
extern const struct k230_sensor_desc bf3238_desc;
extern const struct k230_sensor_desc ov13850_desc;
extern const struct k230_sensor_desc imx675_desc;
extern const struct k230_sensor_desc imx290_desc;
extern const struct k230_sensor_desc imx415_desc;
extern const struct k230_sensor_desc imx335_desc;

static const struct k230_sensor_desc *k230_sensor_descs[] = {
	&gc2093_desc,
	&gc2053_desc,
	&ov5647_desc,
	&sc132gs_desc,
	&ov9732_desc,
	&ov9286_desc,
	&sc130gs_desc,
	&xs9950_desc,
	&bf3238_desc,
	&ov13850_desc,
	&imx675_desc,
	&imx290_desc,
	&imx415_desc,
	&imx335_desc,
};

const struct k230_sensor_desc *k230_sensor_find_desc(const char *name)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(k230_sensor_descs); i++) {
		if (!strcmp(k230_sensor_descs[i]->name, name))
			return k230_sensor_descs[i];
	}
	return NULL;
}

unsigned int k230_sensor_desc_count(void)
{
	return ARRAY_SIZE(k230_sensor_descs);
}

const struct k230_sensor_desc *k230_sensor_desc_get(unsigned int index)
{
	if (index >= ARRAY_SIZE(k230_sensor_descs))
		return NULL;
	return k230_sensor_descs[index];
}
