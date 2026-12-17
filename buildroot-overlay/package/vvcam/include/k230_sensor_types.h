/* SPDX-License-Identifier: LGPL-2.1-or-later */
/*
 * One sensor-type list for the kernel driver and libcamera.
 *
 * A row is one mode. Its type number is its position in this list,
 * starting at 0, so the values stay contiguous when a row is inserted.
 * CSI is not part of the type. lanes == 4 is CSI0
 * only; the kernel rejects those rows on CSI1 and CSI2. fps is
 * fps_x1000, so 7.5 fps is 7500. libcamera includes this header; the
 * kernel reaches it through -I$(src)/include.
 *
 * K230_FIELDS(name) fills type, name, width, height, fps_x1000 and lanes
 * in a struct k230_sensor_mode initializer. name is the type identifier,
 * such as IMX335_2LANE_1920X1080_30FPS_12BIT_LINEAR. Register tables
 * stay in the chip file. Define K230_SENSOR_TYPE_TABLE before including
 * this header to emit the array.
 */
#ifndef K230_SENSOR_TYPES_H
#define K230_SENSOR_TYPES_H

#define K230_SENSOR_TYPE_LIST(X) \
	X(IMX335_2LANE_1920X1080_30FPS_12BIT_LINEAR, "imx335", 1920, 1080, 30000, 2, 0) \
	X(IMX335_2LANE_2592X1944_30FPS_12BIT_LINEAR, "imx335", 2592, 1944, 30000, 2, 0) \
	X(IMX335_4LANE_2592X1944_30FPS_12BIT_LINEAR, "imx335", 2592, 1944, 30000, 4, 0) \
	X(IMX335_4LANE_2592X1944_25FPS_10BIT_2DOL, "imx335", 2592, 1944, 25000, 4, 1) \
	X(IMX335_4LANE_2592X1944_7P5FPS_10BIT_3DOL, "imx335", 2592, 1944, 7500, 4, 1) \
	X(OV5647_2592X1944_15FPS_10BIT_LINEAR, "ov5647", 2592, 1944, 15000, 2, 0) \
	X(OV5647_1920X1080_30FPS_10BIT_LINEAR, "ov5647", 1920, 1080, 30000, 2, 0) \
	X(OV5647_1280X960_45FPS_10BIT_LINEAR, "ov5647", 1280, 960, 45000, 2, 0) \
	X(OV5647_1280X720_60FPS_10BIT_LINEAR, "ov5647", 1280, 720, 60000, 2, 0) \
	X(OV5647_640X480_90FPS_10BIT_LINEAR, "ov5647", 640, 480, 90000, 2, 0) \
	X(OV5647_640X480_60FPS_10BIT_LINEAR, "ov5647", 640, 480, 60000, 2, 0) \
	X(OV5647_2592X1944_10FPS_10BIT_LINEAR, "ov5647", 2592, 1944, 10000, 2, 0) \
	X(GC2093_1920X1080_30FPS_10BIT_LINEAR, "gc2093", 1920, 1080, 30000, 2, 0) \
	X(GC2093_1920X1080_60FPS_10BIT_LINEAR, "gc2093", 1920, 1080, 60000, 2, 0) \
	X(GC2093_1280X960_90FPS_10BIT_LINEAR, "gc2093", 1280, 960, 90000, 2, 0) \
	X(GC2093_1280X720_90FPS_10BIT_LINEAR, "gc2093", 1280, 720, 90000, 2, 0) \
	X(GC2093_1920X1080_15FPS_10BIT_LINEAR, "gc2093", 1920, 1080, 15000, 2, 0) \
	X(SC132GS_1080X1280_120FPS_10BIT_LINEAR, "sc132gs", 1080, 1280, 120000, 2, 0) \
	X(SC132GS_640X480_240FPS_10BIT_LINEAR, "sc132gs", 640, 480, 240000, 2, 0) \
	X(BF3238_1920X1080_30FPS_10BIT_LINEAR, "bf3238", 1920, 1080, 30000, 1, 0) \
	X(BF3238_1280X960_30FPS_10BIT_LINEAR, "bf3238", 1280, 960, 30000, 1, 0) \
	X(IMX415_2LANE_3840X2160_15FPS_10BIT_LINEAR, "imx415", 3840, 2160, 15000, 2, 0) \
	X(IMX415_2LANE_3840X2160_25FPS_10BIT_LINEAR, "imx415", 3840, 2160, 25000, 2, 0) \
	X(IMX415_2LANE_3840X2160_30FPS_10BIT_LINEAR, "imx415", 3840, 2160, 30000, 2, 0) \
	X(IMX415_2LANE_1920X1080_30FPS_10BIT_LINEAR, "imx415", 1920, 1080, 30000, 2, 0) \
	X(IMX415_2LANE_1280X720_30FPS_10BIT_LINEAR, "imx415", 1280, 720, 30000, 2, 0) \
	X(IMX415_4LANE_3840X2160_30FPS_10BIT_LINEAR, "imx415", 3840, 2160, 30000, 4, 0) \
	X(IMX415_2LANE_1920X1080_30FPS_12BIT_HDR2, "imx415", 1920, 1080, 30000, 2, 1) \
	X(GC2053_2LANE_1920X1080_30FPS_10BIT_LINEAR, "gc2053", 1920, 1080, 30000, 2, 0) \
	X(GC2053_2LANE_1280X960_50FPS_10BIT_LINEAR, "gc2053", 1280, 960, 50000, 2, 0) \
	X(GC2053_2LANE_1280X720_60FPS_10BIT_LINEAR, "gc2053", 1280, 720, 60000, 2, 0) \
	X(OV13850_2LANE_3840X2160_7FPS_10BIT_LINEAR, "ov13850", 3840, 2160, 7000, 2, 0) \
	X(OV13850_4LANE_3840X2160_27FPS_10BIT_LINEAR, "ov13850", 3840, 2160, 27000, 4, 0) \
	X(OV13850_4LANE_1920X1080_30FPS_10BIT_LINEAR, "ov13850", 1920, 1080, 30000, 4, 0) \
	X(OV13850_4LANE_1920X1080_60FPS_10BIT_LINEAR, "ov13850", 1920, 1080, 60000, 4, 0) \
	X(OV13850_4LANE_2112X1568_30FPS_10BIT_LINEAR, "ov13850", 2112, 1568, 30000, 4, 0) \
	X(OV13850_4LANE_2112X1568_60FPS_10BIT_LINEAR, "ov13850", 2112, 1568, 60000, 4, 0) \
	X(IMX675_2LANE_2592X1944_30FPS_10BIT_LINEAR, "imx675", 2592, 1944, 30000, 2, 0) \
	X(IMX290_2LANE_1920X1080_30FPS_12BIT_LINEAR, "imx290", 1920, 1080, 30000, 2, 0) \
	X(OV9286_2LANE_1280X720_30FPS_10BIT_LINEAR, "ov9286", 1280, 720, 30000, 2, 0) \
	X(OV9286_2LANE_1280X720_60FPS_10BIT_LINEAR, "ov9286", 1280, 720, 60000, 2, 0) \
	X(OV9732_1LANE_1280X720_30FPS_10BIT_LINEAR, "ov9732", 1280, 720, 30000, 1, 0) \
	X(SC130GS_2LANE_1280X1024_90FPS_10BIT_LINEAR, "sc130gs", 1280, 1024, 90000, 2, 0) \
	X(XS9950_2LANE_1280X720_25FPS_YUV422, "xs9950", 1280, 720, 25000, 2, 0)

enum k230_sensor_type {
#define K230_SENSOR_ENUM(name, sensor, w, h, fps, lanes, hdr) \
	K230_##name,
	K230_SENSOR_TYPE_LIST(K230_SENSOR_ENUM)
#undef K230_SENSOR_ENUM
	K230_SENSOR_TYPE_COUNT
};

enum {
#define K230_SENSOR_DIM(name, sensor, w, h, fps, lanes, hdr) \
	K230_##name##_W = (w), \
	K230_##name##_H = (h), \
	K230_##name##_FPS = (fps), \
	K230_##name##_LANES = (lanes), \
	K230_##name##_HDR = (hdr),
	K230_SENSOR_TYPE_LIST(K230_SENSOR_DIM)
#undef K230_SENSOR_DIM
};

#define K230_FIELDS(id) \
	.type = K230_##id, \
	.name = #id, \
	.width = K230_##id##_W, \
	.height = K230_##id##_H, \
	.fps_x1000 = K230_##id##_FPS, \
	.lanes = K230_##id##_LANES

struct k230_sensor_type_info {
	unsigned int type;
	const char *name;
	const char *sensor;
	unsigned int width;
	unsigned int height;
	unsigned int fps_x1000;
	unsigned int lanes;
	unsigned int hdr;
};

#ifdef K230_SENSOR_TYPE_TABLE
static const struct k230_sensor_type_info k230_sensor_types[] = {
#define K230_SENSOR_ROW(name, sensor, w, h, fps, lanes, hdr) \
	{ K230_##name, #name, sensor, w, h, fps, lanes, hdr },
	K230_SENSOR_TYPE_LIST(K230_SENSOR_ROW)
#undef K230_SENSOR_ROW
};

#define K230_SENSOR_TYPE_N \
	(sizeof(k230_sensor_types) / sizeof(k230_sensor_types[0]))
#endif

#endif
