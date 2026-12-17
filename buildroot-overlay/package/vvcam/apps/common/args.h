#pragma once

#include <stddef.h>

#define DEMO_MAX_CAM 3
#define DEMO_OPT_MAX 48

enum demo_opt_id {
    DEMO_OPT_LANE = 256,
    DEMO_OPT_SW,
    DEMO_OPT_SH,
    DEMO_OPT_SF,
    DEMO_OPT_S1W,
    DEMO_OPT_S1H,
    DEMO_OPT_S1F,
    DEMO_OPT_S2W,
    DEMO_OPT_S2H,
    DEMO_OPT_S2F,
    DEMO_OPT_S3W,
    DEMO_OPT_S3H,
    DEMO_OPT_S3F,
    DEMO_OPT_W1,
    DEMO_OPT_H1,
    DEMO_OPT_X1,
    DEMO_OPT_Y1,
    DEMO_OPT_L1,
    DEMO_OPT_W2,
    DEMO_OPT_H2,
    DEMO_OPT_X2,
    DEMO_OPT_Y2,
    DEMO_OPT_L2,
    DEMO_OPT_W3,
    DEMO_OPT_H3,
    DEMO_OPT_X3,
    DEMO_OPT_Y3,
    DEMO_OPT_L3,
    DEMO_OPT_AE,
    DEMO_OPT_EXP,
    DEMO_OPT_AGAIN,
    DEMO_OPT_HFLIP,
    DEMO_OPT_VFLIP,
    DEMO_OPT_AWB,
    DEMO_OPT_3DNR,
    DEMO_OPT_MIRROR,
    DEMO_OPT_FLIP,
    DEMO_OPT_CFG,
    DEMO_OPT_MODE,
    DEMO_OPT_STYPE,
    DEMO_OPT_DUMP,
    DEMO_OPT_SCENE,
    DEMO_OPT_HELP
};

/* One flag this program accepts. has_arg is getopt's required_argument or no_argument. */
struct demo_opt_def {
    const char *name;
    int has_arg;
    int id;
};

struct demo_args_spec {
    int cameras; /* 1..3 */
    const struct demo_opt_def *opts;
    int nopts;
    void (*usage)(const char *argv0);
};

struct demo_cam {
    int csi;          /* -1 if the user did not pass -c */
    int csi_set;
    int sensor_set;   /* width and height were given, or filled by a lane-2 default */
    unsigned sw;
    unsigned sh;
    unsigned sf;
    int wh_set;
    unsigned w;
    unsigned h;
    unsigned x;
    unsigned y;
    int x_set;        /* user passed -x; otherwise the preview tiles left to right */
    int layer;        /* 1..3 */
    int hflip;        /* preview programs; sensor uses mirror/flip */
    int vflip;
    int ae;           /* 0 or 1 */
    int exp_us;       /* 0 if unset */
    int again_milli;  /* 0 if unset */
};

struct demo_args {
    int lane;         /* 2 or 4 */
    int cameras;
    int buffers;      /* default 4 */
    struct demo_cam cam[DEMO_MAX_CAM];
    char format[8];   /* nv12, nv16, bgr24, bg3p, raw */
    int dump_count;   /* 0: interactive; >0: grab this many frames then exit */
    int no_display;   /* -s: do not open the screen */
    int awb;          /* 0 or 1 */
    int dnr3;         /* 0 or 1; raw forces 0 in the sensor program */
    int mirror;
    int flip;
    char cfg[256];
    char scene[256];
    unsigned mode;
    int stype_set;    /* -stype was given; stype 0 is a real mode */
    unsigned stype;
    int rotation;     /* 0, 90, 180, 270 */
};

/* 0 on success. Prints the reason on failure. Resets getopt. */
int demo_args_parse(int argc, char **argv, const struct demo_args_spec *spec, struct demo_args *out);
