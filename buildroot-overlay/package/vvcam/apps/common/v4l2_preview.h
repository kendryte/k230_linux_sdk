#pragma once

#include "args.h"
#include "v4l2-drm.h"

#include <stdint.h>

#define DEMO_PREVIEW_MAX 4

struct demo_stream {
    unsigned csi;
    unsigned mp;            /* /dev/video number */
    int use_sp1;
    unsigned sp1;
    uint32_t sp1_fourcc;
    char sp1_suffix[8];     /* filename suffix, e.g. nv16 or RG12 */
    unsigned out_w;         /* 0: use the connector size */
    unsigned out_h;
    unsigned dump_w;        /* 0: same as the aligned output */
    unsigned dump_h;
    unsigned x;
    unsigned y;
    int x_set;
    unsigned layer;         /* 1..3 */
    unsigned sensor_w;
    unsigned sensor_h;
    unsigned sensor_fps;
    unsigned sensor_lanes; /* stype lane count; 0: ISP prefers 2-lane */
    int sensor_hdr;     /* 1: fps control bit 31 selects the HDR row */
    int hflip;
    int vflip;
    int ae;                 /* 0 manual, 1 auto, -1 leave it */
    int exp_us;
    int again_milli;
    unsigned buffers;
    int rotation;           /* drm_rotation value: 0..3 */
};

struct demo_preview {
    struct demo_stream stream[DEMO_PREVIEW_MAX];
    int nstream;
    int dump_frames;        /* 0: only the d key; >0: dump this many then quit */
    int no_display;         /* 1: -s, do not open DRM */
    /* Return 'q' to stop. Any other value continues. */
    int (*on_frame)(struct v4l2_drm_context *ctx, unsigned nctx, int displayed, void *user);
    /* Return 1 if the key was handled. q and d are handled by the preview. */
    int (*on_key)(struct v4l2_drm_context *ctx, unsigned nctx, char key, void *user);
    int (*after_setup)(struct v4l2_drm_context *ctx, unsigned nctx, void *user);
    void *user;
};

/* 0 on a clean stop. Non-zero when setup, a mode of the callback, or the display fails. */
int demo_v4l2_preview(struct demo_preview *preview);

/* NV12 video layer 1..3. The same planes the v4l2 preview uses. */
struct display;
struct display_plane;
struct display_plane *demo_video_plane(struct display *display, unsigned fourcc, unsigned layer);

struct demo_preview_hook {
    int (*on_key)(struct v4l2_drm_context *ctx, unsigned nctx, char key, void *user);
    int (*after_setup)(struct v4l2_drm_context *ctx, unsigned nctx, void *user);
    void *user;
};

/* Parse, pick ports, tile the screen, and preview. 0 when a frame was seen and the mode matches. */
int demo_run_preview(int argc, char **argv, const struct demo_args_spec *spec);

/* Same as demo_run_preview. hook may be NULL. q and d stay with the preview. */
int demo_run_preview_hook(int argc, char **argv, const struct demo_args_spec *spec,
                          const struct demo_preview_hook *hook);
