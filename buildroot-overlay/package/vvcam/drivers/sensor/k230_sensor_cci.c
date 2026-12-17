// SPDX-License-Identifier: GPL-2.0
/*
 * This kernel was built without CONFIG_V4L2_CCI_I2C, so the in-tree helper
 * is compiled into the module. The register layout is the stock v4l2-cci
 * regmap: 16-bit big-endian address, 8-bit value.
 */
#define CONFIG_V4L2_CCI_I2C 1
#include "v4l2-cci.c"
