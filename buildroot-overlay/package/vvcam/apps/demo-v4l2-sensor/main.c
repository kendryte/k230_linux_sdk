#include "args.h"
#include "params.h"
#include "topology.h"
#include "v4l2_preview.h"
#include "k230_sensor_uapi.h"
#include "vvcam_cid.h"

#define K230_SENSOR_TYPE_TABLE
#include "k230_sensor_types.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#define DEMO_CID_3DNR_SWITCH (V4L2_CID_USER_BASE + 0x2400)

#ifndef V4L2_PIX_FMT_BG3P
#define V4L2_PIX_FMT_BG3P v4l2_fourcc('B', 'G', '3', 'P')
#endif

struct sensor_run {
    struct demo_args *args;
    char subdev[64];
    char isp[64];
    int video_fd;
    int mode_checked;
    int ctrls_set;
};

static const struct k230_sensor_type_info *find_stype(unsigned type)
{
    unsigned i;

    for (i = 0; i < K230_SENSOR_TYPE_N; i++) {
        if (k230_sensor_types[i].type == type)
            return &k230_sensor_types[i];
    }
    return NULL;
}

/* Lane, size and fps come from the type row. Without -c, pick that sensor's port. */
static int apply_stype(struct demo_args *args, const struct demo_board *board,
                       const struct k230_sensor_type_info **out)
{
    const struct k230_sensor_type_info *row;
    unsigned fps;
    int i;

    *out = NULL;
    if (!args->stype_set)
        return 0;
    row = find_stype(args->stype);
    if (!row) {
        fprintf(stderr, "stype %u 不在类型表里\n", args->stype);
        return -1;
    }
    fps = row->fps_x1000 / 1000;
    if (!fps) {
        fprintf(stderr, "stype %u %s fps=%u 无法换算\n",
                row->type, row->name, row->fps_x1000);
        return -1;
    }
    args->lane = (int)row->lanes;
    args->cam[0].sw = row->width;
    args->cam[0].sh = row->height;
    args->cam[0].sf = fps;
    args->cam[0].sensor_set = 1;
    fprintf(stderr, "stype %u %s %ux%u fps=%u lanes=%u%s\n",
            row->type, row->name, row->width, row->height, row->fps_x1000,
            row->lanes, row->hdr ? " hdr" : "");
    if (!args->cam[0].csi_set) {
        int match = -1;

        for (i = 0; i < board->nport; i++) {
            if (strcmp(board->port[i].sensor, row->sensor) != 0)
                continue;
            if (board->port[i].lanes < row->lanes)
                continue;
            if (board->port[i].lanes == row->lanes) {
                match = i;
                break;
            }
            if (match < 0)
                match = i;
        }
        if (match < 0) {
            fprintf(stderr, "stype %u %s 需要 %s lanes=%u，板上没有这个口\n",
                    row->type, row->name, row->sensor, row->lanes);
            return -1;
        }
        args->cam[0].csi = (int)board->port[match].csi;
        args->cam[0].csi_set = 1;
    }
    *out = row;
    return 0;
}

static int set_sensor_target(int fd, unsigned width, unsigned height, unsigned fps,
                             int hdr, unsigned lanes)
{
    struct v4l2_ext_control ctrl[5];
    struct v4l2_ext_controls ctrls;

    memset(ctrl, 0, sizeof(ctrl));
    ctrl[0].id = VVCAM_CID_SENSOR_ENABLE;
    ctrl[0].value = 1;
    ctrl[1].id = VVCAM_CID_SENSOR_WIDTH;
    ctrl[1].value = (int)width;
    ctrl[2].id = VVCAM_CID_SENSOR_HEIGHT;
    ctrl[2].value = (int)height;
    ctrl[3].id = VVCAM_CID_SENSOR_FPS;
    ctrl[3].value = (int)(fps | (hdr ? 0x80000000u : 0));
    ctrl[4].id = VVCAM_CID_SENSOR_LANES;
    ctrl[4].value = (int)lanes;
    memset(&ctrls, 0, sizeof(ctrls));
    ctrls.ctrl_class = V4L2_CTRL_CLASS_USER;
    ctrls.count = 5;
    ctrls.controls = ctrl;
    return ioctl(fd, VIDIOC_S_EXT_CTRLS, &ctrls);
}

static int set_scene(int fd, const char *dir, unsigned mode)
{
    char path[128];
    struct v4l2_ext_control ctrl[2];
    struct v4l2_ext_controls ctrls;

    if (strlen(dir) >= sizeof(path)) {
        fprintf(stderr, "-cfg 路径超过 %zu 字节\n", sizeof(path) - 1);
        return -1;
    }
    memset(path, 0, sizeof(path));
    memcpy(path, dir, strlen(dir));
    memset(ctrl, 0, sizeof(ctrl));
    ctrl[0].id = VVCAM_CID_SCENE_CALIB_DIR;
    ctrl[0].size = (unsigned)strlen(path) + 1;
    ctrl[0].string = path;
    ctrl[1].id = VVCAM_CID_SCENE_MODE;
    ctrl[1].value = (int)mode;
    memset(&ctrls, 0, sizeof(ctrls));
    ctrls.ctrl_class = V4L2_CTRL_CLASS_USER;
    ctrls.count = 2;
    ctrls.controls = ctrl;
    if (ioctl(fd, VIDIOC_S_EXT_CTRLS, &ctrls) < 0) {
        fprintf(stderr, "设置标定目录 %s 失败: %s\n", dir, strerror(errno));
        return -1;
    }
    fprintf(stderr, "标定目录 %s mode %u\n", dir, mode);
    return 0;
}

static int ctrl_set(int fd, uint32_t id, int value, const char *name)
{
    struct v4l2_control ctrl;

    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.id = id;
    ctrl.value = value;
    if (ioctl(fd, VIDIOC_S_CTRL, &ctrl) < 0) {
        struct v4l2_queryctrl query;

        memset(&query, 0, sizeof(query));
        query.id = id;
        if (ioctl(fd, VIDIOC_QUERYCTRL, &query) == 0) {
            fprintf(stderr, "写 %s=%d 失败: %s (id=0x%x name=%s type=%u min=%d max=%d def=%d)\n",
                    name, value, strerror(errno), id, (char *)query.name, query.type,
                    query.minimum, query.maximum, query.default_value);
        } else {
            fprintf(stderr, "写 %s=%d 失败: %s\n", name, value, strerror(errno));
        }
        return -1;
    }
    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.id = id;
    if (ioctl(fd, VIDIOC_G_CTRL, &ctrl) < 0) {
        fprintf(stderr, "读 %s 失败: %s\n", name, strerror(errno));
        return -1;
    }
    fprintf(stderr, "%s=%d\n", name, ctrl.value);
    if (ctrl.value != value) {
        fprintf(stderr, "%s 读回 %d，请求 %d\n", name, ctrl.value, value);
        return -1;
    }
    return 0;
}

static uint32_t find_ctrl(int fd, const char *part, uint32_t fallback)
{
    struct v4l2_queryctrl query;

    memset(&query, 0, sizeof(query));
    query.id = V4L2_CTRL_FLAG_NEXT_CTRL;
    while (ioctl(fd, VIDIOC_QUERYCTRL, &query) == 0) {
        if (!(query.flags & V4L2_CTRL_FLAG_DISABLED) && strstr((const char *)query.name, part)) {
            fprintf(stderr, "控件 %s id=0x%x\n", (char *)query.name, query.id);
            return query.id;
        }
        query.id |= V4L2_CTRL_FLAG_NEXT_CTRL;
    }
    return fallback;
}

static int ctrl_ok(int fd, uint32_t id)
{
    struct v4l2_queryctrl query;

    memset(&query, 0, sizeof(query));
    query.id = id;
    return ioctl(fd, VIDIOC_QUERYCTRL, &query) == 0 &&
           !(query.flags & V4L2_CTRL_FLAG_DISABLED);
}

static int apply_sensor_ctrls(int fd, struct sensor_run *run)
{
    const struct demo_args *args = run->args;
    uint32_t dnr = DEMO_CID_3DNR_SWITCH;
    uint32_t awb = VVCAM_CID_AWB_ENABLE;
    int dnr_fd = fd;

    if (!ctrl_ok(fd, awb))
        awb = find_ctrl(fd, "awb_enable", awb);
    if (ctrl_set(fd, V4L2_CID_HFLIP, args->mirror, "horizontal_flip") < 0)
        return -1;
    if (ctrl_set(fd, V4L2_CID_VFLIP, args->flip, "vertical_flip") < 0)
        return -1;
    if (ctrl_set(fd, awb, args->awb, "awb_enable") < 0)
        return -1;
    if (!ctrl_ok(fd, dnr) && run->isp[0]) {
        int isp = open(run->isp, O_RDWR);

        if (isp >= 0 && ctrl_ok(isp, dnr))
            dnr_fd = isp;
        else if (isp >= 0)
            close(isp);
    }
    if (!ctrl_ok(dnr_fd, dnr)) {
        fprintf(stderr, "3DNR 控件 0x%x 没有注册\n", dnr);
        if (dnr_fd != fd)
            close(dnr_fd);
        return 0;
    }
    if (ctrl_set(dnr_fd, dnr, args->dnr3, "3dnr") < 0) {
        if (dnr_fd != fd)
            close(dnr_fd);
        return -1;
    }
    if (dnr_fd != fd)
        close(dnr_fd);
    return 0;
}

static int raw_fourcc(const char *subdev, uint32_t *fourcc, char suffix[8])
{
    struct k230_sensor_mode_info mode;
    int fd;
    unsigned bayer;
    unsigned bits;
    static const uint32_t fmt8[] = {
        V4L2_PIX_FMT_SRGGB8, V4L2_PIX_FMT_SGRBG8, V4L2_PIX_FMT_SGBRG8, V4L2_PIX_FMT_SBGGR8
    };
    static const uint32_t fmt10[] = {
        V4L2_PIX_FMT_SRGGB10, V4L2_PIX_FMT_SGRBG10, V4L2_PIX_FMT_SGBRG10, V4L2_PIX_FMT_SBGGR10
    };
    static const uint32_t fmt12[] = {
        V4L2_PIX_FMT_SRGGB12, V4L2_PIX_FMT_SGRBG12, V4L2_PIX_FMT_SGBRG12, V4L2_PIX_FMT_SBGGR12
    };
    const uint32_t *table;

    memset(&mode, 0, sizeof(mode));
    fd = open(subdev, O_RDWR);
    if (fd < 0) {
        fprintf(stderr, "打开 %s 失败: %s\n", subdev, strerror(errno));
        return -1;
    }
    if (ioctl(fd, K230_SENSOR_IOC_G_MODE, &mode) < 0) {
        fprintf(stderr, "读当前模式失败: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    close(fd);
    bayer = mode.bayer & 3;
    bits = mode.bit_width;
    if (bits == 8)
        table = fmt8;
    else if (bits == 10)
        table = fmt10;
    else if (bits == 12)
        table = fmt12;
    else {
        fprintf(stderr, "不支持的 raw 位宽 %u\n", bits);
        return -1;
    }
    *fourcc = table[bayer];
    suffix[0] = (char)(*fourcc & 0xff);
    suffix[1] = (char)((*fourcc >> 8) & 0xff);
    suffix[2] = (char)((*fourcc >> 16) & 0xff);
    suffix[3] = (char)((*fourcc >> 24) & 0xff);
    suffix[4] = '\0';
    fprintf(stderr, "raw bayer=%u bit=%u fourcc=%s\n", bayer, bits, suffix);
    return 0;
}

static int dump_format(const struct demo_args *args, const char *subdev,
                       uint32_t *fourcc, char suffix[8])
{
    if (strcmp(args->format, "nv12") == 0) {
        *fourcc = V4L2_PIX_FMT_NV12;
        snprintf(suffix, 8, "nv12");
        return 0;
    }
    if (strcmp(args->format, "nv16") == 0) {
        *fourcc = V4L2_PIX_FMT_NV16;
        snprintf(suffix, 8, "nv16");
        return 0;
    }
    if (strcmp(args->format, "bgr24") == 0) {
        *fourcc = V4L2_PIX_FMT_BGR24;
        snprintf(suffix, 8, "bgr24");
        return 0;
    }
    if (strcmp(args->format, "bg3p") == 0) {
        *fourcc = V4L2_PIX_FMT_BG3P;
        snprintf(suffix, 8, "bg3p");
        return 0;
    }
    return raw_fourcc(subdev, fourcc, suffix);
}

static int prime_and_try(unsigned mp, unsigned sp1, const struct demo_args *args,
                         uint32_t fourcc, unsigned dump_w, unsigned dump_h, int hdr)
{
    char dev[32];
    struct v4l2_format fmt;
    int fd;
    int dump;

    snprintf(dev, sizeof(dev), "/dev/video%u", mp);
    fd = open(dev, O_RDWR);
    if (fd < 0) {
        fprintf(stderr, "打开 %s 失败: %s\n", dev, strerror(errno));
        return -1;
    }
    if (set_scene(fd, args->cfg, args->mode) < 0) {
        close(fd);
        return -1;
    }
    if (set_sensor_target(fd, args->cam[0].sw, args->cam[0].sh, args->cam[0].sf, hdr,
                          (unsigned)args->lane) < 0) {
        fprintf(stderr, "设置 sensor 目标失败: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(fd, VIDIOC_G_FMT, &fmt) < 0)
        fprintf(stderr, "G_FMT 预热失败: %s\n", strerror(errno));

    snprintf(dev, sizeof(dev), "/dev/video%u", sp1);
    dump = open(dev, O_RDWR);
    if (dump < 0) {
        fprintf(stderr, "打开 %s 失败: %s\n", dev, strerror(errno));
        close(fd);
        return -1;
    }
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = dump_w;
    fmt.fmt.pix.height = dump_h;
    fmt.fmt.pix.pixelformat = fourcc;
    fmt.fmt.pix.field = V4L2_FIELD_NONE;
    if (ioctl(dump, VIDIOC_S_FMT, &fmt) < 0) {
        fprintf(stderr, "SP1 %s S_FMT 失败: %s\n", dev, strerror(errno));
        close(dump);
        close(fd);
        return -1;
    }
    fprintf(stderr, "SP1 %s S_FMT %ux%u bytesperline=%u sizeimage=%u\n",
            dev, fmt.fmt.pix.width, fmt.fmt.pix.height,
            fmt.fmt.pix.bytesperline, fmt.fmt.pix.sizeimage);
    close(dump);
    close(fd);
    return 0;
}

static void adjust_ae(struct v4l2_drm_context *ctx, char key)
{
    int exposure = (key == '+' || key == '-');
    uint32_t id = exposure ? V4L2_CID_EXPOSURE : V4L2_CID_ANALOGUE_GAIN;
    int cur = 0;
    int val;
    int ret;

    ret = v4l2_drm_get_ae_ctrl(&ctx[0], id, &cur);
    if (ret < 0 || cur <= 0) {
        fprintf(stderr, "\n读%s失败\n", exposure ? "曝光" : "增益");
        return;
    }
    val = (key == '+' || key == ']') ? cur * 2 : cur / 2;
    if (val < 1)
        val = 1;
    ret = v4l2_drm_set_ae_ctrl(&ctx[0], id, val);
    if (ret == 0)
        v4l2_drm_get_ae_ctrl(&ctx[0], id, &val);
    if (ret < 0)
        fprintf(stderr, "\n写%s失败: %s\n", exposure ? "曝光" : "增益", strerror(-ret));
    else
        fprintf(stderr, "\n%s %d -> %d %s\n", exposure ? "exposure" : "analogue_gain",
                cur, val, exposure ? "us" : "/1000x");
}

static int on_key(struct v4l2_drm_context *ctx, unsigned nctx, char key, void *user)
{
    struct sensor_run *run = user;

    (void)nctx;
    if (key != '+' && key != '-' && key != ']' && key != '[')
        return 0;
    if (run->args->cam[0].ae) {
        fprintf(stderr, "\n当前是自动曝光\n");
        return 1;
    }
    adjust_ae(ctx, key);
    return 1;
}

static int on_frame(struct v4l2_drm_context *ctx, unsigned nctx, int displayed, void *user)
{
    struct sensor_run *run = user;

    (void)nctx;
    (void)displayed;
    if (!run->mode_checked && ctx[0].frame_count > 0) {
        run->mode_checked = 1;
        if (demo_sensor_check_mode(run->subdev, run->args->cam[0].sw, run->args->cam[0].sh,
                                   run->args->cam[0].sf, (unsigned)run->args->lane) < 0)
            return -1;
    }
    if (run->mode_checked && !run->ctrls_set) {
        run->video_fd = ctx[0].video_fd;
        if (apply_sensor_ctrls(ctx[0].video_fd, run) < 0)
            return -1;
        run->ctrls_set = 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    struct demo_args_spec spec;
    struct demo_args args;
    struct demo_board board;
    struct demo_preview preview;
    struct sensor_run run;
    struct stat st;
    int chosen[DEMO_MAX_CAM];
    char err[512];
    const struct demo_port *port;
    const struct k230_sensor_type_info *stype = NULL;
    uint32_t fourcc = 0;
    char suffix[8];
    unsigned dump_w;
    unsigned dump_h;

    demo_v4l2_sensor_spec(&spec);
    if (demo_args_parse(argc, argv, &spec, &args) < 0)
        return 1;
    if (strcmp(args.format, "raw") == 0 && args.dnr3) {
        args.dnr3 = 0;
        fprintf(stderr, "-f raw，3DNR 强制关闭\n");
    }
    if (stat(args.cfg, &st) < 0 || !S_ISDIR(st.st_mode)) {
        fprintf(stderr, "标定目录 %s 不存在\n", args.cfg);
        return 1;
    }
    if (demo_board_scan(&board) < 0)
        return 1;
    demo_board_print(&board);
    if (apply_stype(&args, &board, &stype) < 0)
        return 1;
    if (demo_pick_ports(board.port, board.nport, &args, chosen, err, sizeof(err)) < 0)
        return 1;
    port = &board.port[chosen[0]];
    if (stype && strcmp(port->sensor, stype->sensor) != 0) {
        fprintf(stderr, "stype %u %s 是 %s，csi%u 是 %s\n",
                stype->type, stype->name, stype->sensor, port->csi, port->sensor);
        return 1;
    }
    if (!args.cam[0].sensor_set) {
        if (demo_sensor_first_mode(port->subdev, (unsigned)args.lane,
                                   &args.cam[0].sw, &args.cam[0].sh, &args.cam[0].sf) < 0)
            return 1;
        args.cam[0].sensor_set = 1;
        fprintf(stderr, "lane %d 默认模式 %ux%u@%u\n",
                args.lane, args.cam[0].sw, args.cam[0].sh, args.cam[0].sf);
    }
    fprintf(stderr, "使用 csi%u %s /dev/video%d\n", port->csi, port->sensor, port->mp);
    if (port->sp1 < 0) {
        fprintf(stderr, "csi%u 没有 SP1\n", port->csi);
        return 1;
    }
    if (dump_format(&args, port->subdev, &fourcc, suffix) < 0)
        return 1;

    memset(&preview, 0, sizeof(preview));
    preview.nstream = 1;
    preview.dump_frames = args.dump_count;
    preview.no_display = args.no_display;
    preview.stream[0].csi = port->csi;
    preview.stream[0].mp = (unsigned)port->mp;
    preview.stream[0].use_sp1 = 1;
    preview.stream[0].sp1 = (unsigned)port->sp1;
    preview.stream[0].sp1_fourcc = fourcc;
    snprintf(preview.stream[0].sp1_suffix, sizeof(preview.stream[0].sp1_suffix), "%s", suffix);
    preview.stream[0].out_w = args.cam[0].w;
    preview.stream[0].out_h = args.cam[0].h;
    dump_w = args.cam[0].w;
    dump_h = args.cam[0].h;
    if (strcmp(args.format, "raw") == 0) {
        dump_w = args.cam[0].sw;
        dump_h = args.cam[0].sh;
    }
    if (!dump_w || !dump_h) {
        dump_w = args.cam[0].sw;
        dump_h = args.cam[0].sh;
    }
    if (preview.no_display && (!preview.stream[0].out_w || !preview.stream[0].out_h)) {
        preview.stream[0].out_w = dump_w;
        preview.stream[0].out_h = dump_h;
    }
    preview.stream[0].dump_w = dump_w;
    preview.stream[0].dump_h = dump_h;
    preview.stream[0].x = args.cam[0].x;
    preview.stream[0].y = args.cam[0].y;
    preview.stream[0].layer = (unsigned)args.cam[0].layer;
    preview.stream[0].sensor_w = args.cam[0].sw;
    preview.stream[0].sensor_h = args.cam[0].sh;
    preview.stream[0].sensor_fps = args.cam[0].sf;
    preview.stream[0].sensor_lanes = (unsigned)args.lane;
    preview.stream[0].sensor_hdr = stype && stype->hdr;
    preview.stream[0].hflip = args.mirror;
    preview.stream[0].vflip = args.flip;
    preview.stream[0].ae = args.cam[0].ae;
    preview.stream[0].exp_us = args.cam[0].exp_us;
    preview.stream[0].again_milli = args.cam[0].again_milli;
    preview.stream[0].buffers = (unsigned)args.buffers;
    preview.stream[0].rotation = args.rotation / 90;
    if (prime_and_try(port->mp, (unsigned)port->sp1, &args, fourcc, dump_w, dump_h,
                      stype && stype->hdr) < 0)
        return 1;
    sleep(1);

    memset(&run, 0, sizeof(run));
    run.args = &args;
    snprintf(run.subdev, sizeof(run.subdev), "%s", port->subdev);
    snprintf(run.isp, sizeof(run.isp), "%s", board.isp_subdev);
    preview.on_frame = on_frame;
    preview.on_key = on_key;
    preview.user = &run;
    if (demo_v4l2_preview(&preview) < 0)
        return 1;
    if (!run.mode_checked) {
        fprintf(stderr, "没有读到帧\n");
        return 1;
    }
    return 0;
}
