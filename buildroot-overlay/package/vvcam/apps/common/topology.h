#pragma once

#include "args.h"

#include <stddef.h>

#define DEMO_MAX_PORT 8

struct demo_port {
    unsigned csi;
    unsigned lanes;
    unsigned i2c_bus;
    unsigned i2c_addr;
    char sensor[32];
    char state[16];
    int isp_slot;       /* -1 when this port is not linked to the ISP */
    int mp;             /* /dev/video number, -1 if none */
    int sp1;
    char subdev[64];    /* /dev/v4l-subdevN of the sensor */
    char entity[32];
};

struct demo_board {
    struct demo_port port[DEMO_MAX_PORT];
    int nport;
    char isp_subdev[64];
};

/* Read /proc/k230-sensor and the media graph. Ports stay in proc order. */
int demo_board_scan(struct demo_board *board);

/*
 * Pick args->cameras ports. chosen[i] is an index into board->port.
 * The connector lane count is a maximum: a 4-lane port can run a 2-lane
 * mode, and a 2-lane port cannot run a 4-lane mode. An exact match is
 * preferred when several ports fit. Order is ISP slot, which follows mipi.N.
 * On failure the message lists the ports that were found.
 */
int demo_pick_ports(const struct demo_port *ports, int nport,
                    const struct demo_args *args, int chosen[DEMO_MAX_CAM],
                    char *err, size_t errlen);

void demo_board_print(const struct demo_board *board);

/* First enumerated mode whose lanes match. fps is fps_x1000/1000. */
int demo_sensor_first_mode(const char *subdev, unsigned lanes,
                           unsigned *width, unsigned *height, unsigned *fps);

/* Read the running mode. Lanes must match. A different size or fps is kept, with a note. */
int demo_sensor_check_mode(const char *subdev, unsigned width, unsigned height,
                           unsigned fps, unsigned lanes);

/*
 * Keep width/height/fps when that mode exists. Otherwise change them to a
 * mode this sensor has at this lane count, and say which one.
 */
int demo_sensor_resolve_mode(const char *subdev, unsigned lanes,
                             unsigned *width, unsigned *height, unsigned *fps);
