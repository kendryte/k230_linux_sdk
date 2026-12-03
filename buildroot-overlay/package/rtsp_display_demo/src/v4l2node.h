/*
 * Finding a V4L2 node by driver name, without opening anything.
 *
 * The usual way - open every /dev/video* and ask it QUERYCAP - is not safe on
 * this board. The camera driver tears its whole ISP pipeline down on the last
 * close of one of its nodes, so a probe that opens and closes a camera node
 * while something else is using it breaks that something else. The driver name
 * is in sysfs, so read it from there and open only the node that matched.
 *
 * libvcodec probes the same way internally, which is why every kd_*_cfg in
 * this demo gets an explicit .dev: the probe must happen exactly once, here.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef V4L2NODE_H
#define V4L2NODE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Find /dev/videoN whose driver is called @driver - "mvx" for the VPU,
 * "nonai-2d" for the 2D engine.
 *
 * @skip  how many matches to pass over before taking one, so that several
 *        nodes of the same driver can be walked. 0 for the first.
 *
 * Returns 0 and fills @path, or -ENODEV when there is no such node.
 */
int v4l2node_find(const char *driver, unsigned skip, char *path, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* V4L2NODE_H */
