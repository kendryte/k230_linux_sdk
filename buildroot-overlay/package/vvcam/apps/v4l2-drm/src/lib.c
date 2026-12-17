#include "common.h"
#include "display.h"
#include "v4l2-drm.h"
#include <display.h>
#include <linux/videodev2.h>
#include <stdlib.h>
#include <stdio.h>
#include <stddef.h>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <errno.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/poll.h>
#include <sys/select.h>
#include <unistd.h>
#include <v4l2-drm.h>
#include "vvcam_sensor_target.h"

void v4l2_drm_default_context(struct v4l2_drm_context* ctx) {
    memset(ctx, 0 , sizeof(*ctx));
    ctx->width = 640;
    ctx->height = 480;
    ctx->device = 0;
    ctx->video_fd = -1;
    ctx->video_format = V4L2_PIX_FMT_NV12;
    ctx->display_format = DRM_FORMAT_NV12;
    ctx->display = true;
    ctx->buffer_num = DRM_BUFFERING+2;
    ctx->plane = NULL;
    ctx->flag_dqbuf = true;
    ctx->offset_x = 0;
    ctx->offset_y = 0;
    ctx->frame_count = 0;
    ctx->flag_dqbuf = false;
    for (unsigned i = 0; i < DRM_BUFFERING; i++) {
        ctx->buffer_hold[i] = -1;
    }
    ctx->wp = 0;
    ctx->flag_dump = false;
    ctx->drm_rotation = rotation_0;
    ctx->hflip = -1;
    ctx->vflip = -1;
    ctx->sensor_width = 0;
    ctx->sensor_height = 0;
    ctx->sensor_fps = 0;
    ctx->sensor_target_valid = false;
    ctx->ae_mode = -1;
    ctx->ae_exposure_us = 0;
    ctx->ae_again_milli = 0;
}

static int v4l2_drm_set_control(int fd, uint32_t id, int value)
{
    struct v4l2_control ctrl;

    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.id = id;
    ctrl.value = value;
    return ioctl(fd, VIDIOC_S_CTRL, &ctrl);
}

int v4l2_drm_set_ae_ctrl(const struct v4l2_drm_context* context, uint32_t id, int value)
{
    if (v4l2_drm_set_control(context->video_fd, id, value) < 0)
        return -errno;
    return 0;
}

int v4l2_drm_get_ae_ctrl(const struct v4l2_drm_context* context, uint32_t id, int* value)
{
    struct v4l2_control ctrl;

    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.id = id;
    if (ioctl(context->video_fd, VIDIOC_G_CTRL, &ctrl) < 0)
        return -errno;
    *value = ctrl.value;
    return 0;
}

int v4l2_drm_get_ae_range(const struct v4l2_drm_context* context, uint32_t id, int* min, int* max)
{
    struct v4l2_queryctrl qc;

    memset(&qc, 0, sizeof(qc));
    qc.id = id;
    if (ioctl(context->video_fd, VIDIOC_QUERYCTRL, &qc) < 0)
        return -errno;
    *min = qc.minimum;
    *max = qc.maximum;
    return 0;
}

/*
 * The ISP pipeline only exists after G_FMT and is destroyed on close(), so
 * this must run on the fd that streams. The daemon applies the values when
 * the mode is MANUAL at stream on, hence values first and mode last.
 */
static int v4l2_drm_apply_ae(struct v4l2_drm_context* ctx)
{
    struct {
        uint32_t id;
        int value;
        bool set;
        const char* name;
    } ctrls[] = {
        { V4L2_CID_EXPOSURE, ctx->ae_exposure_us, ctx->ae_exposure_us > 0, "exposure(us)" },
        { V4L2_CID_ANALOGUE_GAIN, ctx->ae_again_milli, ctx->ae_again_milli > 0, "analogue_gain(1/1000x)" },
        { V4L2_CID_EXPOSURE_AUTO, ctx->ae_mode, ctx->ae_mode >= 0, "auto_exposure" },
    };
    bool any = false;
    unsigned k;
    int ret, val, min, max;

    for (k = 0; k < sizeof(ctrls) / sizeof(ctrls[0]); k++) {
        if (ctrls[k].set)
            any = true;
    }
    if (!any)
        return 0;

    for (k = 0; k < 2; k++) {
        if (v4l2_drm_get_ae_range(ctx, ctrls[k].id, &min, &max) == 0)
            printf("[v4l2-drm] video%u %s range: %d ~ %d\n",
                ctx->device, ctrls[k].name, min, max);
    }

    for (k = 0; k < sizeof(ctrls) / sizeof(ctrls[0]); k++) {
        if (!ctrls[k].set)
            continue;
        ret = v4l2_drm_set_ae_ctrl(ctx, ctrls[k].id, ctrls[k].value);
        if (ret < 0) {
            fprintf(stderr, "[v4l2-drm] video%u set %s=%d failed: %s\n",
                ctx->device, ctrls[k].name, ctrls[k].value, strerror(-ret));
            if (ret == -EINVAL)
                fprintf(stderr,
                    "[v4l2-drm] kernel does not support this manual AE control; check the kernel version\n");
            return ret;
        }
    }

    for (k = 0; k < sizeof(ctrls) / sizeof(ctrls[0]); k++) {
        if (v4l2_drm_get_ae_ctrl(ctx, ctrls[k].id, &val) != 0)
            continue;
        if (ctrls[k].id == V4L2_CID_EXPOSURE_AUTO)
            printf("[v4l2-drm] video%u auto exposure: %s\n", ctx->device,
                val == V4L2_EXPOSURE_MANUAL ? "off (manual)" : "on (auto)");
        else
            printf("[v4l2-drm] video%u %s: %d\n", ctx->device, ctrls[k].name, val);
    }
    return 0;
}

static uint32_t v4l2_to_drm(uint32_t fourcc) {
    switch (fourcc) {
        case V4L2_PIX_FMT_NV12: return DRM_FORMAT_NV12;
        case V4L2_PIX_FMT_NV21: return DRM_FORMAT_NV21;
        case V4L2_PIX_FMT_NV16: return DRM_FORMAT_NV16;
        case V4L2_PIX_FMT_NV61: return DRM_FORMAT_NV61;
        case V4L2_PIX_FMT_BGR24: return DRM_FORMAT_BGR888;
        case V4L2_PIX_FMT_RGB24: return DRM_FORMAT_RGB888;
        case V4L2_PIX_FMT_YUYV: return DRM_FORMAT_YUYV;
        default:
            pr(
                "no plane for video format %c%c%c%c",
                (fourcc >> 0) & 0xff,
                (fourcc >> 8) & 0xff,
                (fourcc >> 16) & 0xff,
                (fourcc >> 24) & 0xff
                );
            return 0;
    }
}

int v4l2_drm_setup(struct v4l2_drm_context context[], unsigned num, struct display** display) {
    struct display* d = NULL;
    if (display && *display) {
        d = *display;
    }
    for (unsigned i = 0; i < num; i++) {
        context[i].buffers = NULL;
        context[i].display_buffers = NULL;
        if (context[i].display && context[i].plane == NULL) {
            if (d == NULL) {
                d = display_init(0);
                CKE(d == NULL, close);
            }
            if (context[i].display_format == 0) {
                context[i].display_format = v4l2_to_drm(context[i].video_format);
                CKE(context[i].display_format == 0, close);
            }
            d->drm_rotation = context[i].drm_rotation;
            context[i].plane = display_get_plane(d, context[i].display_format);
            CKE(context[i].plane == NULL, close);
            context[i].plane->drm_rotation = context[i].drm_rotation;
            for (unsigned j = 0; j < context[i].buffer_num; j++) {
                if(context[i].display_format == DRM_FORMAT_NV12)
                {
                    if((context[i].drm_rotation == rotation_90) || (context[i].drm_rotation == rotation_270))
                    {
                        CKE(display_allocate_buffer(context[i].plane, context[i].height, context[i].width) == NULL, close);
                    }
                    else
                        CKE(display_allocate_buffer(context[i].plane, context[i].width, context[i].height) == NULL, close);
                }
                else {
                    CKE(display_allocate_buffer(context[i].plane, context[i].width, context[i].height) == NULL, close);
                }
            }
        }
        char cam_device_path[64];
        snprintf(cam_device_path, sizeof(cam_device_path) - 1, "/dev/video%u", context[i].device);
        context[i].video_fd = open(cam_device_path, O_RDWR | O_NONBLOCK);
        CKE(context[i].video_fd < 0, close);

        struct v4l2_capability capbility;
        CKE(ioctl(context[i].video_fd, VIDIOC_QUERYCAP, &capbility), close);

        /*
         * Order: open video → S_EXT_CTRLS sensor target → G_FMT (CREATE).
         * Kernel stores target on the video node and embeds it in CREATE;
         * isp_media_server resolves mode via libvvcam before CamDevice create.
         */
        if (context[i].sensor_target_valid) {
            if (vvcam_set_sensor_target(context[i].video_fd,
                    context[i].sensor_width, context[i].sensor_height,
                    context[i].sensor_fps |
                    (context[i].sensor_hdr ? 0x80000000u : 0),
                    context[i].sensor_lanes) < 0) {
                fprintf(stderr,
                    "[v4l2-drm] sensor target %ux%u@%u%s lanes %u ioctl failed (%s); "
                    "CREATE may use default mode\n",
                    context[i].sensor_width, context[i].sensor_height,
                    context[i].sensor_fps,
                    context[i].sensor_hdr ? " hdr" : "",
                    context[i].sensor_lanes, strerror(errno));
            }
        }

        {
            struct v4l2_format probe_fmt;
            memset(&probe_fmt, 0, sizeof(probe_fmt));
            probe_fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            if (ioctl(context[i].video_fd, VIDIOC_G_FMT, &probe_fmt) < 0) {
                fprintf(stderr,
                    "[v4l2-drm] VIDIOC_G_FMT warm-up failed (%s); "
                    "continue if CREATE_PIPELINE already ran\n",
                    strerror(errno));
            }
        }

        {
            int hflip = (context[i].hflip >= 0) ? context[i].hflip : 0;
            int vflip = (context[i].vflip >= 0) ? context[i].vflip : 0;

            CKE(v4l2_drm_set_control(context[i].video_fd, V4L2_CID_HFLIP, hflip), close);
            CKE(v4l2_drm_set_control(context[i].video_fd, V4L2_CID_VFLIP, vflip), close);
            context[i].hflip = hflip;
            context[i].vflip = vflip;
        }

        CKE(v4l2_drm_apply_ae(&context[i]) < 0, close);

        struct v4l2_format format;
        memset(&format, 0, sizeof(format));
        format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        format.fmt.pix.pixelformat = context[i].video_format;
        format.fmt.pix.width = context[i].width;
        format.fmt.pix.height = context[i].height;
        format.fmt.pix.field = V4L2_FIELD_NONE;
        CKE(ioctl(context[i].video_fd, VIDIOC_S_FMT, &format), close);
        fprintf(stderr,
            "[v4l2-drm] video%u output %ux%u %c%c%c%c\n",
            context[i].device,
            format.fmt.pix.width, format.fmt.pix.height,
            (format.fmt.pix.pixelformat >> 0) & 0xff,
            (format.fmt.pix.pixelformat >> 8) & 0xff,
            (format.fmt.pix.pixelformat >> 16) & 0xff,
            (format.fmt.pix.pixelformat >> 24) & 0xff);
        if (context[i].sensor_target_valid) {
            fprintf(stderr,
                "[v4l2-drm] video%u sensor target %ux%u@%u%s\n",
                context[i].device, context[i].sensor_width,
                context[i].sensor_height, context[i].sensor_fps,
                context[i].sensor_hdr ? " hdr" : "");
        }

        if((context[i].crop_size.height != 0) && (context[i].crop_size.width != 0) &&
                (context[i].crop_size.height > context[i].height ) && (context[i].crop_size.width > context[i].width))
        {
            printf("set crop \n");
#if 1
            // set crop
            struct v4l2_selection sel = {
                .type = V4L2_BUF_TYPE_VIDEO_OUTPUT,
                .target = V4L2_SEL_TGT_COMPOSE_BOUNDS,
            };
            struct v4l2_rect r;
            int ret = 0;

            ret = ioctl(context[i].video_fd, VIDIOC_G_SELECTION, &sel);
            if(ret < 0)
                printf("get VIDIOC_G_SELECTION err \n");

            /* setting smaller compose rectangle */
            r.width = context[i].crop_size.width;
            r.height = context[i].crop_size.height;
            r.left = context[i].crop_size.offset_x;
            r.top = context[i].crop_size.offset_y;

            sel.r = r;
            sel.target = V4L2_SEL_TGT_COMPOSE;
            sel.flags = V4L2_SEL_FLAG_LE;

            ret = ioctl(context[i].video_fd, VIDIOC_S_SELECTION, &sel);
            if(ret < 0)
                printf("get VIDIOC_S_SELECTION err \n");
#else
            struct v4l2_crop crop;
            struct v4l2_cropcap cropcap;

            memset (&cropcap, 0, sizeof (cropcap));
            cropcap.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;

            if (-1 == ioctl (context[i].video_fd, VIDIOC_CROPCAP, &cropcap)) {
                perror ("VIDIOC_CROPCAP");
            }

            memset (&crop, 0, sizeof (crop));
            crop.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
            crop.c = cropcap.defrect;

            crop.c.width = context[i].crop_size.width;
            crop.c.height = context[i].crop_size.height;
            crop.c.left = context[i].crop_size.offset_x;
            crop.c.top = context[i].crop_size.offset_y;

            /* Ignore if cropping is not supported (EINVAL). */

            if (-1 == ioctl (context[i].video_fd, VIDIOC_S_CROP, &crop)
                && errno != EINVAL) {
                perror ("VIDIOC_S_CROP");
            }
            printf("set crop crop.c.height is %d \n", crop.c.height);
#endif
        }

        struct v4l2_requestbuffers request_buffer;
        memset(&request_buffer, 0, sizeof(request_buffer));
        request_buffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (context[i].display) {
            request_buffer.memory = V4L2_MEMORY_DMABUF;
        } else {
            request_buffer.memory = V4L2_MEMORY_MMAP;
        }
        request_buffer.count = context[i].buffer_num;
        CKE(ioctl(context[i].video_fd, VIDIOC_REQBUFS, &request_buffer), close);
        context[i].buffers = malloc(sizeof(struct v4l2_drm_video_buffer) * context[i].buffer_num);
        CKE(context[i].buffers == NULL, close);
        memset(context[i].buffers, 0,
               sizeof(struct v4l2_drm_video_buffer) * context[i].buffer_num);
        for (unsigned bi = 0; bi < context[i].buffer_num; bi++) {
            context[i].buffers[bi].fd = -1;
        }
        if (context[i].display) {
            struct display_buffer* db = context[i].plane->buffers;
            context[i].display_buffers = malloc(sizeof(struct display_buffer) * context[i].buffer_num);
            for (unsigned j = 0; j < context[i].buffer_num; j++) {
                memset(&context[i].vbuffer, 0, sizeof(context[i].vbuffer));
                context[i].vbuffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
                context[i].vbuffer.memory = V4L2_MEMORY_DMABUF;
                context[i].vbuffer.index = j;
                context[i].vbuffer.m.fd = db->dmabuf_fd;
                #if DEBUG_SEQ
                pr("DEBUG: index %u dmabuf %d", j, db->dmabuf_fd);
                #endif
                context[i].vbuffer.length = db->size;
                CKE(ioctl(context[i].video_fd, VIDIOC_QBUF, &context[i].vbuffer), close);
                context[i].display_buffers[j] = db;
                context[i].buffers[j].mmap = db->map;
                context[i].buffers[j].fd = db->dmabuf_fd;
                context[i].buffers[j].index = j;
                db = db->next;
            }
        } else {
            for (unsigned j = 0; j < context[i].buffer_num; j++) {
                memset(&context[i].vbuffer, 0, sizeof(context[i].vbuffer));
                context[i].vbuffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
                context[i].vbuffer.memory = V4L2_MEMORY_MMAP;
                context[i].vbuffer.index = j;
                CKE(ioctl(context[i].video_fd, VIDIOC_QUERYBUF, &context[i].vbuffer), close);
                CKE(ioctl(context[i].video_fd, VIDIOC_QBUF, &context[i].vbuffer), close);
                context[i].buffers[j].mmap = mmap(
                    NULL,
                    context[i].vbuffer.length,
                    PROT_READ | PROT_WRITE,
                    MAP_SHARED,
                    context[i].video_fd,
                    context[i].vbuffer.m.offset
                );
                CKE(context[i].buffers[j].mmap == MAP_FAILED, close);
                // export DMA-buf
                struct v4l2_exportbuffer expbuf;
                memset(&expbuf, 0, sizeof(expbuf));
                expbuf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
                expbuf.index = j;
                CKE(ioctl(context[i].video_fd, VIDIOC_EXPBUF, &expbuf), close);
                context[i].buffers[j].fd = expbuf.fd;
                context[i].buffers[j].index = j;
            }
        }
        continue;

        close:
        for (unsigned j = 0; j <= i; j++) {
            close(context[i].video_fd);
            context[i].video_fd = -1;
            if (context[i].buffers) {
                free(context[i].buffers);
            }
            if (context[i].display_buffers) {
                free(context[i].display_buffers);
            }
        }
        if (display && (*display == NULL)) {
            display_exit(d);
        }
        return -1;
    }
    if (display) {
        *display = d;
    }
    return 0;
}

static unsigned dump_count = 0;

static void dump_file(const struct v4l2_drm_context* ctx, unsigned channel) {
    char filename[128];
    snprintf(
        filename,
        sizeof(filename),
        "Image_%u_%u_%ux%u.%c%c%c%c",
        channel, dump_count,
        ctx->width, ctx->height,
        (ctx->video_format >> 0) & 0xff,
        (ctx->video_format >> 8) & 0xff,
        (ctx->video_format >> 16) & 0xff,
        (ctx->video_format >> 24) & 0xff
    );
    FILE* f = fopen(filename, "w");
    if (f == NULL) {
        pr("open %s error %d(%s)", filename, errno, strerror(errno));
        return;
    }
    fwrite(ctx->buffers[ctx->vbuffer.index].mmap, 1, ctx->vbuffer.length, f);
    fclose(f);
    pr("dump file to %s", filename);
}

int v4l2_drm_run(struct v4l2_drm_context context[], unsigned num, v4l2_drm_handler handler) {
    int flag_enable_display = 0;
    int display_fd;
    struct display* d = NULL;
    /*
     * Do not commit display_buffers[0] here. That dumb buffer is only
     * memset(0) and is already queued for capture; NV12 chroma 0 scans out
     * green. The first commit is the buffer DQBUF returns.
     */
    int page_flip_armed = 0;
    for (unsigned i = 0; i < num; i++) {
        int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        CKE(ioctl(context[i].video_fd, VIDIOC_STREAMON, &type), streamerr);
        if (context[i].display) {
            flag_enable_display = 1;
            d = context[i].plane->display;
            display_fd = d->fd;
            d->frame_count = 0;
        }
        continue;
        streamerr:
        for (unsigned j = 0; j < i; j++) {
            ioctl(context[i].video_fd, VIDIOC_STREAMOFF, &type);
        }
        return -1;
    }

    struct pollfd fds[num + flag_enable_display];
    while (1) {
        for (unsigned i = 0; i < num; i++) {
            fds[i].fd = context[i].video_fd;
            fds[i].events = POLLIN | POLLPRI;
            fds[i].revents = 0;
        }
        if (flag_enable_display) {
            fds[num].fd = display_fd;
            fds[num].events = POLLIN | POLLPRI;
            fds[num].revents = 0;
        }
        int ret = poll(fds, num + flag_enable_display, 1000);
        if (ret < 0 && errno == EINTR)
            continue;
        if (ret == 0) {
            unsigned i;

            fprintf(stderr, "[v4l2-drm] poll timeout, no buffer:");
            for (i = 0; i < num; i++)
                fprintf(stderr, " video%u %u", context[i].device, context[i].frame_count);
            fprintf(stderr, "\n");
            continue;
        }
        if (ret < 0) {
            pr("poll error %d(%s)", errno, strerror(errno));
            break;
        }

        for (unsigned i = 0; i < num; i++) {
            context[i].vbuffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            if (context[i].display) {
                context[i].vbuffer.memory = V4L2_MEMORY_DMABUF;
            } else {
                context[i].vbuffer.memory = V4L2_MEMORY_MMAP;
            }
            if (fds[i].revents) {
                if (context[i].flag_dqbuf) {
                    // drop frame
                    if (ioctl(context[i].video_fd, VIDIOC_DQBUF, &context[i].vbuffer)) {
                        fprintf(stderr, "[v4l2-drm] video%u DQBUF failed: %s revents=0x%x\n",
                            context[i].device, strerror(errno), fds[i].revents);
                        continue;
                    }
                    #if DEBUG_SEQ
                    pr("DEBUG: DQBUF index %u dmabuf %d --", context[i].vbuffer.index, context[i].vbuffer.m.fd);
                    #endif
                    context[i].frame_count += 1;
                    if (context[i].flag_dump) {
                        dump_file(&context[i], i);
                        context[i].flag_dump = false;
                    }
                    #if DEBUG_SEQ
                    pr("DEBUG: QBUF  index %u dmabuf %d --", context[i].vbuffer.index, context[i].vbuffer.m.fd);
                    #endif
                    ioctl(context[i].video_fd, VIDIOC_QBUF, &context[i].vbuffer);
                    continue;
                }
                context[i].wp = (context[i].wp + 1) % DRM_BUFFERING;
                if (context[i].buffer_hold[context[i].wp] >= 0) {
                    // QBUF displayed frame
                    context[i].vbuffer.index = context[i].buffer_hold[context[i].wp];
                    if (context[i].vbuffer.memory == V4L2_MEMORY_DMABUF) {
                        context[i].vbuffer.m.fd = context[i].buffers[context[i].vbuffer.index].fd;
                    }
                    #if DEBUG_SEQ
                    pr("DEBUG: QBUF  index %u dmabuf %d", context[i].vbuffer.index, context[i].vbuffer.m.fd);
                    #endif
                    ioctl(context[i].video_fd, VIDIOC_QBUF, &context[i].vbuffer);
                }
                // DQBUF
                if (ioctl(context[i].video_fd, VIDIOC_DQBUF, &context[i].vbuffer) < 0) {
                    fprintf(stderr, "[v4l2-drm] video%u DQBUF failed: %s revents=0x%x\n",
                        context[i].device, strerror(errno), fds[i].revents);
                    continue;
                }
                #if DEBUG_SEQ
                pr("DEBUG: DQBUF index %u dmabuf %d", context[i].vbuffer.index, context[i].vbuffer.m.fd);
                #endif
                if (context[i].flag_dump) {
                    dump_file(&context[i], i);
                    context[i].flag_dump = false;
                }
                context[i].frame_count += 1;
                context[i].buffer_hold[context[i].wp] = context[i].vbuffer.index;
                context[i].flag_dqbuf = true;
            }
        }

        int ch = 0;
        if (handler) {
            ch = handler(context, flag_enable_display && fds[num].revents);
            switch (ch) {
                case -1:
                case 'q': goto streamoff;
                case 'd':
                    dump_count += 1;
                    for (unsigned i = 0; i < num; i++) {
                        context[i].flag_dump = true;
                    }
                    break;
                default:
                    break;
            }
        }

        if (flag_enable_display) {
            bool flag_check_source = false;
            for (unsigned i = 0; i < num; i++) {
                if ((context[i].buffer_hold[context[i].wp] >= 0) && (context[i].display)) {
                    flag_check_source = true;
                    break;
                }
            }
            if (!flag_check_source) {
                continue;
            }
            /* A page flip is in flight. Wait for it; do not submit another buffer. */
            if (page_flip_armed) {
                if (!fds[num].revents)
                    continue;
                display_handle_vsync(d);
            }
            for (unsigned i = 0; i < num; i++) {
                if ((!context[i].display) || (context[i].buffer_hold[context[i].wp] < 0)) {
                    continue;
                }
                CKE(display_update_buffer(
                    context[i].display_buffers[context[i].buffer_hold[context[i].wp]],
                    context[i].offset_x, context[i].offset_y
                ), streamoff);
                context[i].flag_dqbuf = false;
            }
            CKE(display_commit(d), streamoff);
            page_flip_armed = 1;
            d->frame_count += 1;
        }
    }
    streamoff:
    for (unsigned i = 0; i < num; i++) {
        v4l2_drm_stop(&context[i]);
    }
    return 0;
}

bool v4l2_drm_run_v4l2_2_drm_need_run = 1;

static int v4l2_drm_run_v4l2_2_drm_have_data_to_display(const struct display* d, const struct v4l2_drm_context context[], unsigned num)
{
    if(d->lvgl_disp_buffer || d->osd_disp_buffer)
        return 1;

    for (unsigned i = 0; i < num; i++) {
        if ((context[i].buffer_hold[context[i].wp] >= 0) && (context[i].display))
            return 1;
    }
    return 0;//no data
}
int v4l2_drm_run_v4l2_2_drm(struct v4l2_drm_context context[], unsigned num, v4l2_drm_handler handler) {
    int flag_enable_display = 0;
    int display_fd;
    struct display* d = NULL;
    int page_flip_armed = 0;
    for (unsigned i = 0; i < num; i++) {
        int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (context[i].display) {
            CKE(ioctl(context[i].video_fd, VIDIOC_STREAMON, &type), streamerr);
            if (flag_enable_display == 0) {
                flag_enable_display = 1;
                d = context[i].plane->display;
                display_fd = d->fd;
                d->frame_count = 0;
            }

        }
        continue;
        streamerr:
        for (unsigned j = 0; j < i; j++) {
            ioctl(context[i].video_fd, VIDIOC_STREAMOFF, &type);
        }
        return -1;
    }

    struct pollfd fds[num + flag_enable_display];
    while (v4l2_drm_run_v4l2_2_drm_need_run) {
        for (unsigned i = 0; i < num; i++) {
            fds[i].fd = context[i].video_fd;
            if(context[i].display)
                fds[i].events = POLLIN | POLLPRI;
            else
                fds[i].events = 0;
            fds[i].revents = 0;
        }
        if (flag_enable_display) {
            fds[num].fd = display_fd;
            fds[num].events = POLLIN | POLLPRI;
            fds[num].revents = 0;
        }
        int ret = poll(fds, num + flag_enable_display, 1000);
        if (ret < 0 && errno == EINTR)
            continue;
        if (ret == 0) {
            unsigned i;

            fprintf(stderr, "[v4l2-drm] poll timeout, no buffer:");
            for (i = 0; i < num; i++)
                fprintf(stderr, " video%u %u", context[i].device, context[i].frame_count);
            fprintf(stderr, "\n");
            continue;
        }
        if (ret < 0) {
            pr("poll error %d(%s)", errno, strerror(errno));
            break;
        }

        for (unsigned i = 0; i < num; i++) {
            context[i].vbuffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            if (context[i].display) {
                context[i].vbuffer.memory = V4L2_MEMORY_DMABUF;
            } else {
                context[i].vbuffer.memory = V4L2_MEMORY_MMAP;
            }
            if (fds[i].revents) {
                if (context[i].flag_dqbuf) {
                    // drop frame
                    if (ioctl(context[i].video_fd, VIDIOC_DQBUF, &context[i].vbuffer)) {
                        fprintf(stderr, "[v4l2-drm] video%u DQBUF failed: %s revents=0x%x\n",
                            context[i].device, strerror(errno), fds[i].revents);
                        continue;
                    }
                    #if DEBUG_SEQ
                    pr("DEBUG: DQBUF index %u dmabuf %d --", context[i].vbuffer.index, context[i].vbuffer.m.fd);
                    #endif
                    context[i].frame_count += 1;
                    if (context[i].flag_dump) {
                        dump_file(&context[i], i);
                        context[i].flag_dump = false;
                    }
                    #if DEBUG_SEQ
                    pr("DEBUG: QBUF  index %u dmabuf %d --", context[i].vbuffer.index, context[i].vbuffer.m.fd);
                    #endif
                    ioctl(context[i].video_fd, VIDIOC_QBUF, &context[i].vbuffer);
                    continue;
                }
                context[i].wp = (context[i].wp + 1) % DRM_BUFFERING;
                if (context[i].buffer_hold[context[i].wp] >= 0) {
                    // QBUF displayed frame
                    context[i].vbuffer.index = context[i].buffer_hold[context[i].wp];
                    if (context[i].vbuffer.memory == V4L2_MEMORY_DMABUF) {
                        context[i].vbuffer.m.fd = context[i].buffers[context[i].vbuffer.index].fd;
                    }
                    #if DEBUG_SEQ
                    pr("DEBUG: QBUF  index %u dmabuf %d", context[i].vbuffer.index, context[i].vbuffer.m.fd);
                    #endif
                    ioctl(context[i].video_fd, VIDIOC_QBUF, &context[i].vbuffer);
                }
                // DQBUF
                if (ioctl(context[i].video_fd, VIDIOC_DQBUF, &context[i].vbuffer) < 0) {
                    fprintf(stderr, "[v4l2-drm] video%u DQBUF failed: %s revents=0x%x\n",
                        context[i].device, strerror(errno), fds[i].revents);
                    continue;
                }
                #if DEBUG_SEQ
                pr("DEBUG: DQBUF index %u dmabuf %d", context[i].vbuffer.index, context[i].vbuffer.m.fd);
                #endif
                if (context[i].flag_dump) {
                    dump_file(&context[i], i);
                    context[i].flag_dump = false;
                }
                context[i].frame_count += 1;
                context[i].buffer_hold[context[i].wp] = context[i].vbuffer.index;
                context[i].flag_dqbuf = true;
            }
        }

        int ch = 0;
        if (handler) {
            ch = handler(context, flag_enable_display && fds[num].revents);
            switch (ch) {
                case -1:
                case 'q': goto streamoff;
                case 'd':
                    dump_count += 1;
                    for (unsigned i = 0; i < num; i++) {
                        context[i].flag_dump = true;
                    }
                    break;
                default:
                    break;
            }
        }

        if (flag_enable_display && (fds[num].revents || !page_flip_armed)) {
            if(!v4l2_drm_run_v4l2_2_drm_have_data_to_display(d,context,num)){
                usleep(10000);// delay 10ms
                continue; //no data to dispaly
            }
            if (page_flip_armed)
                display_handle_vsync(d);
            for (unsigned i = 0; i < num; i++) {
                if ((!context[i].display) || (context[i].buffer_hold[context[i].wp] < 0)) {
                    continue;
                }
                CKE(display_update_buffer(
                    context[i].display_buffers[context[i].buffer_hold[context[i].wp]],
                    context[i].offset_x, context[i].offset_y
                ), streamoff);
                context[i].flag_dqbuf = false;
            }
            if(d->osd_disp_buffer){
                display_update_buffer(d->osd_disp_buffer,0,0 );
                d->osd_disp_buffer = NULL;
            }
            if(d->lvgl_disp_buffer){
                display_update_buffer(d->lvgl_disp_buffer,0,0 );
                d->lvgl_disp_buffer = NULL;
            }

            CKE(display_commit(d), streamoff);
            page_flip_armed = 1;
            d->frame_count += 1;
        }
    }
    streamoff:
    for (unsigned i = 0; i < num; i++) {
        v4l2_drm_stop(&context[i]);
    }
    return 0;
}
int v4l2_drm_start(const struct v4l2_drm_context* context) {
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    return ioctl(context->video_fd, VIDIOC_STREAMON, &type);
}

/* Release MMAP+EXPBUF buffers (scene_switch / non-display path). */
static void v4l2_drm_release_mmap_buffers(struct v4l2_drm_context *ctx)
{
    unsigned j;

    if (!ctx->buffers || ctx->video_fd < 0) {
        return;
    }

    for (j = 0; j < ctx->buffer_num; j++) {
        struct v4l2_buffer vb;
        size_t len = 0;

        memset(&vb, 0, sizeof(vb));
        vb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        vb.memory = V4L2_MEMORY_MMAP;
        vb.index = j;
        if (ioctl(ctx->video_fd, VIDIOC_QUERYBUF, &vb) == 0) {
            len = vb.length;
        } else if (ctx->vbuffer.length) {
            len = ctx->vbuffer.length;
        }

        if (ctx->buffers[j].mmap && ctx->buffers[j].mmap != MAP_FAILED && len) {
            munmap(ctx->buffers[j].mmap, len);
        }
        ctx->buffers[j].mmap = NULL;

        if (ctx->buffers[j].fd >= 0) {
            close(ctx->buffers[j].fd);
            ctx->buffers[j].fd = -1;
        }
    }
}

int v4l2_drm_stop(const struct v4l2_drm_context *context)
{
    struct v4l2_drm_context *ctx = (struct v4l2_drm_context *)context;
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    int ret = 0;

    if (!ctx || ctx->video_fd < 0) {
        return -1;
    }

    /* Clear sticky V4L2 flip controls before teardown. */
    (void)v4l2_drm_set_control(ctx->video_fd, V4L2_CID_HFLIP, 0);
    (void)v4l2_drm_set_control(ctx->video_fd, V4L2_CID_VFLIP, 0);

    if (!ctx->display && ctx->buffers) {
        v4l2_drm_release_mmap_buffers(ctx);
    } else if (ctx->display && ctx->buffers) {
        /* Display path: mmap/fd owned by display_buffer; do not munmap/close here. */
        for (unsigned j = 0; j < ctx->buffer_num; j++) {
            ctx->buffers[j].mmap = NULL;
        }
    }

    ret = ioctl(ctx->video_fd, VIDIOC_STREAMOFF, &type);

    /*
     * Free vb2 buffers so close() can DESTROY_PIPELINE. Display still
     * holds the DRM dmabuf fds; REQBUFS(0) only drops the ISP import.
     */
    {
        struct v4l2_requestbuffers req;

        memset(&req, 0, sizeof(req));
        req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        req.memory = ctx->display ? V4L2_MEMORY_DMABUF : V4L2_MEMORY_MMAP;
        req.count = 0;
        if (ioctl(ctx->video_fd, VIDIOC_REQBUFS, &req) < 0)
            fprintf(stderr, "[v4l2-drm] REQBUFS(0) failed: %s\n",
                strerror(errno));
    }

    close(ctx->video_fd);
    ctx->video_fd = -1;

    return ret;
}

int v4l2_drm_dump(struct v4l2_drm_context* context, int timeout) {
    struct pollfd pf = {
        .events = POLLIN | POLLPRI,
        .fd = context->video_fd,
        .revents = 0
    };
    int ret;
    retry:
    ret = poll(&pf, 1, timeout);
    if ((ret < 0) && (errno == EINTR)) {
        // try again
        goto retry;
    }
    if (ret <= 0) {
        return ret;
    }
    return ioctl(context->video_fd, VIDIOC_DQBUF, &context->vbuffer);
}

int v4l2_drm_dump_release(struct v4l2_drm_context* context) {
    return ioctl(context->video_fd, VIDIOC_QBUF, &context->vbuffer);
}
