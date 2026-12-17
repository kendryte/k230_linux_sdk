#include "v4l2_preview.h"
#include "topology.h"

#include <display.h>
#include <drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <xf86drmMode.h>

struct preview_run {
    struct demo_preview *cfg;
    struct v4l2_drm_context *ctx;
    unsigned nctx;
    int dump_ctx;
    unsigned csi;
    unsigned dump_w;
    unsigned dump_h;
    char suffix[8];
    uint32_t dump_fourcc;
    unsigned bytesperline;
    unsigned sizeimage;
    int armed;
    int done;
    int failed;
    struct display *display;
    struct timeval tv;
};

static struct preview_run *g_run;

static int plane_in_use(const struct display *display, uint32_t plane_id)
{
    const struct display_plane *p = display->planes;

    while (p) {
        if (p->plane_id == plane_id)
            return 1;
        p = p->next;
    }
    return 0;
}

static int plane_supports_fourcc(struct display *display, drmModePlanePtr plane, unsigned fourcc)
{
    unsigned j;

    for (j = 0; j < plane->count_formats; j++) {
        if (plane->formats[j] != fourcc)
            continue;
        if (fourcc == DRM_FORMAT_NV12 &&
            (display->drm_rotation == rotation_90 || display->drm_rotation == rotation_270)) {
            drmModeObjectPropertiesPtr props =
                drmModeObjectGetProperties(display->fd, plane->plane_id, DRM_MODE_OBJECT_PLANE);
            unsigned k;
            int ok = 0;

            if (!props)
                return 0;
            for (k = 0; k < props->count_props; k++) {
                drmModePropertyPtr prop = drmModeGetProperty(display->fd, props->props[k]);

                if (prop && strcmp(prop->name, "rotation") == 0)
                    ok = 1;
                if (prop)
                    drmModeFreeProperty(prop);
            }
            drmModeFreeObjectProperties(props);
            if (ok)
                return 1;
            continue;
        }
        return 1;
    }
    return 0;
}

static struct display_plane *attach_plane(struct display *display, drmModePlanePtr plane, unsigned fourcc)
{
    drmModeObjectPropertiesPtr props =
        drmModeObjectGetProperties(display->fd, plane->plane_id, DRM_MODE_OBJECT_PLANE);
    struct display_plane *out;
    unsigned i;

    if (!props)
        return NULL;
    out = calloc(1, sizeof(*out));
    if (!out) {
        drmModeFreeObjectProperties(props);
        return NULL;
    }
    for (i = 0; i < props->count_props && i < MAX_PROPS; i++)
        out->props[i] = drmModeGetProperty(display->fd, props->props[i]);
    out->props_count = (uint8_t)i;
    drmModeFreeObjectProperties(props);
    out->display = display;
    out->fourcc = fourcc;
    out->plane_id = plane->plane_id;
    out->plane = plane;
    out->next = display->planes;
    display->planes = out;
    out->first = true;
    return out;
}

struct display_plane *demo_video_plane(struct display *display, unsigned fourcc, unsigned layer)
{
    drmModePlaneResPtr planes;
    uint32_t match[3];
    unsigned count = 0;
    unsigned i;
    unsigned pick;
    drmModePlanePtr plane;

    if (layer < 1 || layer > 3) {
        fprintf(stderr, "video layer 必须是 1..3\n");
        return NULL;
    }
    planes = drmModeGetPlaneResources(display->fd);
    if (!planes) {
        fprintf(stderr, "drmModeGetPlaneResources 失败\n");
        return NULL;
    }
    for (i = 0; i < planes->count_planes; i++) {
        plane = drmModeGetPlane(display->fd, planes->planes[i]);
        if (!plane)
            break;
        if ((plane->possible_crtcs & (1u << display->crtc_idx)) &&
            plane_supports_fourcc(display, plane, fourcc)) {
            if (count < 3)
                match[count++] = plane->plane_id;
        }
        drmModeFreePlane(plane);
    }
    drmModeFreePlaneResources(planes);

    pick = 3 - layer;
    if (count <= pick) {
        fprintf(stderr, "video layer %u 不存在（找到 %u 个 NV12 plane）\n", layer, count);
        return NULL;
    }
    if (plane_in_use(display, match[pick])) {
        fprintf(stderr, "video layer %u 的 plane %u 已经被占用\n", layer, match[pick]);
        return NULL;
    }
    plane = drmModeGetPlane(display->fd, match[pick]);
    if (!plane)
        return NULL;
    return attach_plane(display, plane, fourcc);
}

static unsigned align_down(unsigned value, unsigned align)
{
    return value & ~(align - 1);
}

static int read_format(struct v4l2_drm_context *ctx, unsigned *bpl, unsigned *sizeimage)
{
    struct v4l2_format fmt;

    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(ctx->video_fd, VIDIOC_G_FMT, &fmt) < 0) {
        fprintf(stderr, "/dev/video%u G_FMT 失败: %s\n", ctx->device, strerror(errno));
        return -1;
    }
    if (fmt.fmt.pix.width != ctx->width || fmt.fmt.pix.height != ctx->height) {
        fprintf(stderr, "/dev/video%u S_FMT 回读 %ux%u，请求 %ux%u\n",
                ctx->device, fmt.fmt.pix.width, fmt.fmt.pix.height, ctx->width, ctx->height);
        return -2;
    }
    if (bpl)
        *bpl = fmt.fmt.pix.bytesperline;
    if (sizeimage)
        *sizeimage = fmt.fmt.pix.sizeimage;
    return 0;
}

static int take_dump(struct preview_run *run)
{
    char from[128];
    char to[160];
    struct stat st;
    struct v4l2_drm_context *ctx = &run->ctx[run->dump_ctx];
    unsigned expect;

    snprintf(from, sizeof(from), "Image_%d_0_%ux%u.%c%c%c%c",
             run->dump_ctx, ctx->width, ctx->height,
             (char)(run->dump_fourcc & 0xff),
             (char)((run->dump_fourcc >> 8) & 0xff),
             (char)((run->dump_fourcc >> 16) & 0xff),
             (char)((run->dump_fourcc >> 24) & 0xff));
    if (access(from, F_OK) != 0)
        return 0;
    snprintf(to, sizeof(to), "demo_csi%u_%ux%u_%04d.%s",
             run->csi, run->dump_w, run->dump_h, run->done, run->suffix);
    if (rename(from, to) < 0) {
        fprintf(stderr, "重命名 %s 失败: %s\n", from, strerror(errno));
        return -1;
    }
    expect = run->bytesperline * run->dump_h;
    if (stat(to, &st) == 0) {
        fprintf(stderr, "dump %s %lld 字节，bytesperline %u * %u = %u，sizeimage %u\n",
                to, (long long)st.st_size, run->bytesperline, run->dump_h, expect, run->sizeimage);
    } else {
        fprintf(stderr, "dump %s\n", to);
    }
    run->done++;
    return 1;
}

static int preview_handler(struct v4l2_drm_context *ctx, bool displayed)
{
    struct preview_run *run = g_run;
    struct timeval now;
    char key;
    ssize_t n;
    int ch;

    if (run->armed) {
        int got = take_dump(run);

        if (got < 0) {
            run->failed = 1;
            return 'q';
        }
        if (got > 0)
            run->armed = 0;
    }

    if (run->cfg->dump_frames > 0 && run->done >= run->cfg->dump_frames)
        return 'q';

    if (run->cfg->on_frame) {
        ch = run->cfg->on_frame(ctx, run->nctx, displayed, run->cfg->user);
        if (ch < 0) {
            run->failed = 1;
            return 'q';
        }
        if (ch == 'q')
            return 'q';
    }

    gettimeofday(&now, NULL);
    if ((now.tv_sec - run->tv.tv_sec) * 1000000LL + (now.tv_usec - run->tv.tv_usec) >= 1000000) {
        unsigned i;

        fprintf(stderr, "display %u  ", run->display ? run->display->frame_count : 0);
        for (i = 0; i < run->nctx; i++)
            fprintf(stderr, "[%u] %u  ", i, ctx[i].frame_count);
        fprintf(stderr, "\n");
        if (run->display)
            run->display->frame_count = 0;
        for (i = 0; i < run->nctx; i++)
            ctx[i].frame_count = 0;
        run->tv = now;
    }

    if (run->cfg->dump_frames > 0 && !run->armed && run->done < run->cfg->dump_frames) {
        ctx[run->dump_ctx].flag_dump = true;
        run->armed = 1;
    }

    n = read(STDIN_FILENO, &key, 1);
    if (n < 0 && errno != EAGAIN) {
        run->failed = 1;
        return 'q';
    }
    if (n != 1 || key == '\n')
        return 0;
    if (key == 'q')
        return 'q';
    if (key == 'd' && !run->armed) {
        ctx[run->dump_ctx].flag_dump = true;
        run->armed = 1;
        return 0;
    }
    if (run->cfg->on_key && run->cfg->on_key(ctx, run->nctx, key, run->cfg->user))
        return 0;
    return 0;
}

int demo_v4l2_preview(struct demo_preview *preview)
{
    struct v4l2_drm_context ctx[DEMO_PREVIEW_MAX * 2];
    struct preview_run run;
    struct display *display;
    unsigned nctx = 0;
    int i;
    int ret;

    if (!preview || preview->nstream < 1 || preview->nstream > DEMO_PREVIEW_MAX)
        return -1;
    memset(ctx, 0, sizeof(ctx));
    memset(&run, 0, sizeof(run));
    display = NULL;
    if (!preview->no_display) {
        display = display_init(0);
        if (!display) {
            fprintf(stderr, "display_init 失败\n");
            return -1;
        }
        fprintf(stderr, "屏幕 %ux%u\n", display->width, display->height);
        display->drm_rotation = (enum drm_rotation)preview->stream[0].rotation;
    } else {
        fprintf(stderr, "不接屏幕\n");
    }
    {
        unsigned auto_w = 0;
        unsigned auto_h = 0;
        unsigned cursor = 0;

        if (display) {
            auto_w = align_down(display->width / (unsigned)preview->nstream, 16);
            auto_h = align_down(display->height, 8);
        }
        for (i = 0; i < preview->nstream; i++) {
            struct demo_stream *st = &preview->stream[i];

            if (!st->out_w || !st->out_h) {
                if (!auto_w || !auto_h) {
                    fprintf(stderr, preview->no_display ? "-s 时要写 -w 和 -h\n" : "输出尺寸对齐后是 0\n");
                    if (display)
                        display_exit(display);
                    return -1;
                }
                st->out_w = auto_w;
                st->out_h = auto_h;
            } else {
                st->out_w = align_down(st->out_w, 16);
                st->out_h = align_down(st->out_h, 8);
            }
            if (!st->out_w || !st->out_h) {
                fprintf(stderr, "输出尺寸对齐后是 0\n");
                if (display)
                    display_exit(display);
                return -1;
            }
            if (!st->x_set)
                st->x = cursor;
            cursor = st->x + st->out_w;
        }
    }

    for (i = 0; i < preview->nstream; i++) {
        struct demo_stream *st = &preview->stream[i];
        struct v4l2_drm_context *c = &ctx[nctx];
        unsigned w = st->out_w;
        unsigned h = st->out_h;

        w = align_down(w, 16);
        h = align_down(h, 8);
        if (!w || !h) {
            fprintf(stderr, "输出尺寸对齐后是 0\n");
            display_exit(display);
            return -1;
        }
        v4l2_drm_default_context(c);
        c->width = w;
        c->height = h;
        c->device = st->mp;
        c->video_format = V4L2_PIX_FMT_NV12;
        c->display_format = DRM_FORMAT_NV12;
        c->display = !preview->no_display;
        c->buffer_num = st->buffers ? st->buffers : 4;
        c->offset_x = st->x;
        c->offset_y = st->y;
        c->drm_rotation = (enum drm_rotation)st->rotation;
        c->hflip = (int8_t)st->hflip;
        c->vflip = (int8_t)st->vflip;
        if (c->display) {
            c->plane = demo_video_plane(display, DRM_FORMAT_NV12, st->layer);
            if (!c->plane) {
                display_exit(display);
                return -1;
            }
            c->plane->drm_rotation = c->drm_rotation;
            {
                unsigned j;

                for (j = 0; j < c->buffer_num; j++) {
                    struct display_buffer *buf;

                    if (c->drm_rotation == rotation_90 || c->drm_rotation == rotation_270)
                        buf = display_allocate_buffer(c->plane, c->height, c->width);
                    else
                        buf = display_allocate_buffer(c->plane, c->width, c->height);
                    if (!buf) {
                        fprintf(stderr, "分配显示 buffer 失败\n");
                        display_exit(display);
                        return -1;
                    }
                }
            }
        }
        if (st->sensor_w && st->sensor_h && st->sensor_fps) {
            c->sensor_width = st->sensor_w;
            c->sensor_height = st->sensor_h;
            c->sensor_fps = st->sensor_fps;
            c->sensor_lanes = st->sensor_lanes;
            c->sensor_hdr = st->sensor_hdr ? 1 : 0;
            c->sensor_target_valid = true;
        }
        if (st->ae >= 0)
            c->ae_mode = st->ae ? V4L2_EXPOSURE_AUTO : V4L2_EXPOSURE_MANUAL;
        c->ae_exposure_us = st->exp_us;
        c->ae_again_milli = st->again_milli;
        fprintf(stderr, "预览 csi%u /dev/video%u %ux%u +%u+%u layer %u\n",
                st->csi, st->mp, w, h, st->x, st->y, st->layer);
        nctx++;

        if (st->use_sp1) {
            struct v4l2_drm_context *d = &ctx[nctx];
            unsigned dw = st->dump_w ? st->dump_w : w;
            unsigned dh = st->dump_h ? st->dump_h : h;

            v4l2_drm_default_context(d);
            d->display = false;
            d->width = dw;
            d->height = dh;
            d->device = st->sp1;
            d->video_format = st->sp1_fourcc;
            d->buffer_num = c->buffer_num;
            d->hflip = c->hflip;
            d->vflip = c->vflip;
            d->sensor_width = c->sensor_width;
            d->sensor_height = c->sensor_height;
            d->sensor_fps = c->sensor_fps;
            d->sensor_lanes = c->sensor_lanes;
            d->sensor_hdr = c->sensor_hdr;
            d->sensor_target_valid = c->sensor_target_valid;
            d->ae_mode = -1;
            run.dump_ctx = (int)nctx;
            run.csi = st->csi;
            run.dump_w = dw;
            run.dump_h = dh;
            run.dump_fourcc = st->sp1_fourcc;
            snprintf(run.suffix, sizeof(run.suffix), "%s", st->sp1_suffix);
            fprintf(stderr, "dump csi%u /dev/video%u %ux%u %s\n", st->csi, st->sp1, dw, dh, st->sp1_suffix);
            nctx++;
        }
    }
    if (!preview->stream[0].use_sp1) {
        run.dump_ctx = 0;
        run.csi = preview->stream[0].csi;
        run.dump_w = ctx[0].width;
        run.dump_h = ctx[0].height;
        run.dump_fourcc = V4L2_PIX_FMT_NV12;
        snprintf(run.suffix, sizeof(run.suffix), "nv12");
    }

    ret = v4l2_drm_setup(ctx, nctx, display ? &display : NULL);
    if (ret < 0) {
        fprintf(stderr, "打开视频失败\n");
        if (display)
            display_exit(display);
        return -1;
    }
    ret = read_format(&ctx[run.dump_ctx], &run.bytesperline, &run.sizeimage);
    if (ret < 0) {
        for (i = 0; i < (int)nctx; i++)
            v4l2_drm_stop(&ctx[i]);
        if (display)
            display_exit(display);
        return ret;
    }
    if (preview->after_setup && preview->after_setup(ctx, nctx, preview->user) < 0) {
        for (i = 0; i < (int)nctx; i++)
            v4l2_drm_stop(&ctx[i]);
        if (display)
            display_exit(display);
        return -1;
    }

    {
        int flag = fcntl(STDIN_FILENO, F_GETFL);
        if (flag >= 0)
            fcntl(STDIN_FILENO, F_SETFL, flag | O_NONBLOCK);
    }
    run.cfg = preview;
    run.ctx = ctx;
    run.nctx = nctx;
    run.display = display;
    gettimeofday(&run.tv, NULL);
    g_run = &run;
    ret = v4l2_drm_run(ctx, nctx, preview_handler);
    g_run = NULL;
    if (display)
        display_exit(display);
    if (ret < 0 || run.failed)
        return -1;
    return 0;
}

struct preview_cam {
    char subdev[64];
    char sensor[32];
    unsigned csi;
    unsigned sw;
    unsigned sh;
    unsigned sf;
    unsigned lanes;
};

struct preview_user {
    struct preview_cam cam[DEMO_MAX_CAM];
    int n;
    int saw;
    int checked;
    int mode_bad;
    int (*on_key)(struct v4l2_drm_context *ctx, unsigned nctx, char key, void *user);
    int (*after_setup)(struct v4l2_drm_context *ctx, unsigned nctx, void *user);
    void *hook_user;
};

static int preview_on_frame(struct v4l2_drm_context *ctx, unsigned nctx, int displayed, void *user)
{
    struct preview_user *run = user;
    unsigned i;

    (void)displayed;
    for (i = 0; i < nctx && i < (unsigned)run->n; i++) {
        if (ctx[i].frame_count > 0)
            run->saw = 1;
    }
    if (!run->saw || run->checked)
        return 0;
    for (i = 0; i < (unsigned)run->n; i++) {
        if (demo_sensor_check_mode(run->cam[i].subdev, run->cam[i].sw, run->cam[i].sh,
                                   run->cam[i].sf, run->cam[i].lanes) < 0) {
            fprintf(stderr, "csi%u %s 停流\n", run->cam[i].csi, run->cam[i].sensor);
            run->mode_bad = 1;
            return -1;
        }
    }
    run->checked = 1;
    return 0;
}

static int preview_on_key(struct v4l2_drm_context *ctx, unsigned nctx, char key, void *user)
{
    struct preview_user *run = user;

    if (!run->on_key)
        return 0;
    return run->on_key(ctx, nctx, key, run->hook_user);
}

static int preview_after_setup(struct v4l2_drm_context *ctx, unsigned nctx, void *user)
{
    struct preview_user *run = user;

    if (!run->after_setup)
        return 0;
    return run->after_setup(ctx, nctx, run->hook_user);
}

int demo_run_preview(int argc, char **argv, const struct demo_args_spec *spec)
{
    return demo_run_preview_hook(argc, argv, spec, NULL);
}

int demo_run_preview_hook(int argc, char **argv, const struct demo_args_spec *spec,
                          const struct demo_preview_hook *hook)
{
    struct demo_args args;
    struct demo_board board;
    struct demo_preview preview;
    struct preview_user user;
    int chosen[DEMO_MAX_CAM];
    char err[512];
    int i;
    int ret;

    if (demo_args_parse(argc, argv, spec, &args) < 0)
        return 1;
    if (demo_board_scan(&board) < 0)
        return 1;
    demo_board_print(&board);
    if (demo_pick_ports(board.port, board.nport, &args, chosen, err, sizeof(err)) < 0)
        return 1;

    memset(&preview, 0, sizeof(preview));
    memset(&user, 0, sizeof(user));
    preview.nstream = args.cameras;
    user.n = args.cameras;
    for (i = 0; i < args.cameras; i++) {
        const struct demo_port *port = &board.port[chosen[i]];
        struct demo_cam *cam = &args.cam[i];
        struct demo_stream *st = &preview.stream[i];

        if (!cam->sensor_set) {
            if (demo_sensor_first_mode(port->subdev, (unsigned)args.lane,
                                       &cam->sw, &cam->sh, &cam->sf) < 0)
                return 1;
            cam->sensor_set = 1;
            fprintf(stderr, "lane %d 第 %d 路默认模式 %ux%u@%u\n",
                    args.lane, i + 1, cam->sw, cam->sh, cam->sf);
        }
        fprintf(stderr, "使用 csi%u %s /dev/video%d\n", port->csi, port->sensor, port->mp);
        st->csi = port->csi;
        st->mp = (unsigned)port->mp;
        st->out_w = cam->w;
        st->out_h = cam->h;
        st->x = cam->x;
        st->y = cam->y;
        st->x_set = cam->x_set;
        st->layer = (unsigned)cam->layer;
        st->sensor_w = cam->sw;
        st->sensor_h = cam->sh;
        st->sensor_fps = cam->sf;
        st->hflip = cam->hflip;
        st->vflip = cam->vflip;
        st->ae = cam->ae;
        st->exp_us = cam->exp_us;
        st->again_milli = cam->again_milli;
        st->buffers = (unsigned)args.buffers;
        user.cam[i].csi = port->csi;
        user.cam[i].sw = cam->sw;
        user.cam[i].sh = cam->sh;
        user.cam[i].sf = cam->sf;
        user.cam[i].lanes = (args.lane == 4 && i > 0) ? 2 : (unsigned)args.lane;
        snprintf(user.cam[i].subdev, sizeof(user.cam[i].subdev), "%s", port->subdev);
        snprintf(user.cam[i].sensor, sizeof(user.cam[i].sensor), "%s", port->sensor);
    }
    if (hook) {
        user.on_key = hook->on_key;
        user.after_setup = hook->after_setup;
        user.hook_user = hook->user;
    }
    preview.on_frame = preview_on_frame;
    preview.on_key = preview_on_key;
    preview.after_setup = preview_after_setup;
    preview.user = &user;
    sleep(1);
    ret = demo_v4l2_preview(&preview);
    if (ret == -2)
        return 1;
    if (ret < 0) {
        if (!user.mode_bad) {
            for (i = 0; i < user.n; i++)
                fprintf(stderr, "csi%u %s 开流失败\n", user.cam[i].csi, user.cam[i].sensor);
        }
        return 1;
    }
    if (!user.saw) {
        fprintf(stderr, "没有读到帧\n");
        return 1;
    }
    return 0;
}
