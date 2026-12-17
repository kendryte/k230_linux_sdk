/****************************************************************************
 *
 * The MIT License (MIT)
 *
 * Copyright (c) 2023 VeriSilicon Holdings Co., Ltd.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 *
 *****************************************************************************
 *
 * The GPL License (GPL)
 *
 * Copyright (c) 2023 VeriSilicon Holdings Co., Ltd.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program;
 *
 *****************************************************************************
 *
 * Note: This software is released under dual MIT and GPL licenses. A
 * recipient may use this file under the terms of either the MIT license or
 * GPL License. If you wish to use only one license not the other, you can
 * indicate your decision by deleting one of the above license notices in your
 * version of this file.
 *
 *****************************************************************************/
#include <linux/module.h>
#include <linux/version.h>
#include <linux/platform_device.h>
#include <linux/i2c.h>
#include <linux/of.h>
#include <linux/of_reserved_mem.h>
#include <linux/of_graph.h>
#include <linux/vmalloc.h>
#include <linux/spinlock.h>
#include <linux/slab.h>
#include <linux/pm_runtime.h>
#include <linux/uaccess.h>
#include <media/v4l2-device.h>
#include <media/v4l2-event.h>
#include <media/v4l2-fh.h>
#include <media/v4l2-ioctl.h>
#include <media/v4l2-mc.h>
#include <media/videobuf2-dma-contig.h>
#include <media/v4l2-fwnode.h>
#include <media/v4l2-mediabus.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-subdev.h>
// #include <sys/types.h>

#include "linux/dev_printk.h"
#include "media/v4l2-async.h"
#include "vvcam_v4l2_common.h"
#include "vvcam_sensor_dt.h"
#include "vvcam_isp_driver.h"
#include "vvcam_isp_event.h"
#include "vvcam_isp_ctrl.h"
#include "vvcam_isp_exposure.h"
#include "vvcam_isp_procfs.h"
#ifdef VVCAM_PLATFORM_REGISTER
#include "vvcam_isp_platform.h"
#endif

/* Defined by k230_sensor.ko. A hard dependency, so that module probes first. */
int k230_sensor_port_state(struct fwnode_handle *port);

#define MY_CID_BASE 0x00980900
#define MY_CID_SENSOR_ENABLE (MY_CID_BASE + 2)
#define MY_CID_SENSOR_WIDTH  (MY_CID_BASE + 3)
#define MY_CID_SENSOR_HEIGHT (MY_CID_BASE + 4)
#define MY_CID_SENSOR_FPS    (MY_CID_BASE + 5)
#define MY_CID_SENSOR_LANES  (MY_CID_BASE + 6)

static bool vvcam_isp_ctrls_is_sensor_target(struct v4l2_ext_controls *ctrls)
{
    unsigned int i;

    for (i = 0; i < ctrls->count; i++) {
        if (ctrls->controls[i].id >= MY_CID_SENSOR_ENABLE &&
            ctrls->controls[i].id <= MY_CID_SENSOR_LANES)
            return true;
    }
    return false;
}

static bool vvcam_isp_ctrls_is_scene_config(struct v4l2_ext_controls *ctrls)
{
    unsigned int i;

    for (i = 0; i < ctrls->count; i++) {
        if (ctrls->controls[i].id == MY_CID_BASE + 0 ||
            ctrls->controls[i].id == MY_CID_BASE + 1)
            return true;
    }
    return false;
}
#ifdef VVCAM_PLATFORM_REGISTER

#define VVCAM_ISP_DEV0_DEFAULT_SENSOR        "ov13850"
#define VVCAM_ISP_DEV0_DEFAULT_SENSOR_MODE   0
#define VVCAM_ISP_DEV0_DEFAULT_SENSOR_I2C_BUS    0

#define VVCAM_ISP_DEV1_DEFAULT_SENSOR        ""
#define VVCAM_ISP_DEV1_DEFAULT_SENSOR_MODE   0
#define VVCAM_ISP_DEV1_DEFAULT_SENSOR_I2C_BUS    0

#define VVCAM_ISP_DEV2_DEFAULT_SENSOR        ""
#define VVCAM_ISP_DEV2_DEFAULT_SENSOR_MODE   0
#define VVCAM_ISP_DEV2_DEFAULT_SENSOR_I2C_BUS    0

#define VVCAM_ISP_DEV3_DEFAULT_SENSOR        ""
#define VVCAM_ISP_DEV3_DEFAULT_SENSOR_MODE   0
#define VVCAM_ISP_DEV3_DEFAULT_SENSOR_I2C_BUS    0

#endif

struct vvcam_isp_mbus_fmt vvcam_isp_mp_fmts[] = {
    {
        .code = MEDIA_BUS_FMT_YUYV8_2X8,   /*NV16*/
    },
    {
        .code = MEDIA_BUS_FMT_YUYV8_1_5X8, /*NV12*/
    },
    {
        .code = MEDIA_BUS_FMT_YUYV8_1X16,  /*YUYV*/
    },
    {
        .code = MEDIA_BUS_FMT_BGR888_1X24, /*BGR888*/
    },
    {
        .code = MEDIA_BUS_FMT_RGB888_3X8, /*RGB888P*/
    },
    {
        .code = MEDIA_BUS_FMT_YUYV10_2X10, /*P010*/
    },
};

struct vvcam_isp_mbus_fmt vvcam_isp_sp_fmts[] = {
    {
        .code = MEDIA_BUS_FMT_YUYV8_2X8,   /*NV16*/
    },
    {
        .code = MEDIA_BUS_FMT_YUYV8_1_5X8, /*NV12*/
    },
    {
        .code = MEDIA_BUS_FMT_YUYV8_1X16,  /*YUYV*/
    },
    {
        .code = MEDIA_BUS_FMT_BGR888_1X24, /*RGB888*/
    },
    {
        .code = MEDIA_BUS_FMT_RGB888_3X8, /*RGB888P*/
    },
    {
        .code = MEDIA_BUS_FMT_YUYV10_2X10, /*P010*/
    },
};

static int vvcam_isp_querycap(struct v4l2_subdev *sd, void *arg)
{
	struct v4l2_capability *cap = (struct v4l2_capability *)arg;

    strlcpy(cap->driver, sd->name, sizeof(cap->driver));
	strlcpy(cap->card, sd->name, sizeof(cap->card));
	snprintf(cap->bus_info, sizeof(cap->bus_info),
            "platform:%s", sd->name);

	return 0;
}

static int vvcam_isp_pad_requbufs(struct v4l2_subdev *sd, void *arg)
{
    struct vvcam_pad_reqbufs *pad_requbufs = (struct vvcam_pad_reqbufs *)arg;
    struct vvcam_isp_dev *isp_dev = v4l2_get_subdevdata(sd);

    return vvcam_isp_requebus_event(isp_dev, pad_requbufs->pad, pad_requbufs->num_buffers);
}

/* Head only. A stale queue can point at a buffer freed after kill -9. */
static bool vvcam_isp_queue_sane(struct list_head *head)
{
    struct list_head *next = READ_ONCE(head->next);
    struct list_head *prev = READ_ONCE(head->prev);

    if (!next || !prev)
        return false;
    if (READ_ONCE(next->prev) != head)
        return false;
    if (READ_ONCE(prev->next) != head)
        return false;
    return true;
}

/* Caller holds qlock. Unlink live nodes; abandon a broken head. */
static void vvcam_isp_queue_drop_locked(struct vvcam_isp_pad_data *pad)
{
    struct list_head *head = &pad->queue;
    struct list_head *pos, *next;

    if (!vvcam_isp_queue_sane(head)) {
        INIT_LIST_HEAD(head);
        return;
    }

    pos = head->next;
    while (pos != head) {
        next = READ_ONCE(pos->next);
        if (!next || READ_ONCE(next->prev) != pos) {
            INIT_LIST_HEAD(head);
            return;
        }
        list_del_init(pos);
        pos = next;
    }
}

static int vvcam_isp_pad_buf_queue(struct v4l2_subdev *sd, void *arg)
{
    struct vvcam_pad_buf *pad_buf = (struct vvcam_pad_buf *)arg;
    struct vvcam_isp_dev *isp_dev = v4l2_get_subdevdata(sd);
    int ret;
    unsigned long flags;
    struct vvcam_isp_pad_data *cur_pad;

    cur_pad = &isp_dev->pad_data[pad_buf->pad];

    spin_lock_irqsave(&cur_pad->qlock, flags);
    if (!vvcam_isp_queue_sane(&cur_pad->queue))
        INIT_LIST_HEAD(&cur_pad->queue);
    list_add_tail(&pad_buf->buf->list, &cur_pad->queue);
    spin_unlock_irqrestore(&cur_pad->qlock, flags);

    ret = vvcam_isp_qbuf_event(isp_dev, pad_buf->pad, pad_buf->buf);

    return ret;
}

static int vvcam_isp_pad_s_stream(struct v4l2_subdev *sd, void *arg)
{
    struct vvcam_pad_stream_status *pad_stream = (struct vvcam_pad_stream_status *)arg;
    struct vvcam_isp_dev *isp_dev = v4l2_get_subdevdata(sd);
    struct vvcam_isp_pad_data *cur_pad;
    unsigned long flags;
    int ret;

    cur_pad = &isp_dev->pad_data[pad_stream->pad];
    spin_lock_irqsave(&cur_pad->qlock, flags);
    cur_pad->stream = pad_stream->status;
    if (pad_stream->status == 0)
        vvcam_isp_queue_drop_locked(cur_pad);
    spin_unlock_irqrestore(&cur_pad->qlock, flags);

    ret = vvcam_isp_s_stream_event(isp_dev, pad_stream->pad, pad_stream->status);

    return ret;
}

static int vvcam_isp_buf_done(struct v4l2_subdev *sd, void *arg)
{
    struct vvcam_isp_buf ubuf;
    struct vvcam_isp_pad_data *cur_pad;
    struct vvcam_isp_dev *isp_dev = v4l2_get_subdevdata(sd);
    unsigned long flags;
    struct list_head *node, *next;
    struct vvcam_vb2_buffer *pos;
    struct vvcam_vb2_buffer *buf = NULL;
    struct media_pad *pad;
    struct v4l2_subdev *subdev;
    struct video_device *video;
    struct vvcam_pad_buf pad_buf;
    int ret;

    memcpy(&ubuf, arg, sizeof(struct vvcam_isp_buf));

    cur_pad = &isp_dev->pad_data[ubuf.pad];

    spin_lock_irqsave(&cur_pad->qlock, flags);
    if (!cur_pad->stream || !vvcam_isp_queue_sane(&cur_pad->queue) ||
        list_empty(&cur_pad->queue)) {
        if (!vvcam_isp_queue_sane(&cur_pad->queue))
            INIT_LIST_HEAD(&cur_pad->queue);
        spin_unlock_irqrestore(&cur_pad->qlock, flags);
        return -EINVAL;
    }
    node = cur_pad->queue.next;
    while (node != &cur_pad->queue) {
        next = READ_ONCE(node->next);
        if (!next || READ_ONCE(next->prev) != node) {
            INIT_LIST_HEAD(&cur_pad->queue);
            break;
        }
        pos = list_entry(node, struct vvcam_vb2_buffer, list);
        if (pos->sequence == ubuf.index) {
           buf = pos;
           list_del(&pos->list);
           break;
        }
        node = next;
    }
    spin_unlock_irqrestore(&cur_pad->qlock, flags);

    if (buf) {
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 0, 0)
        pad = media_pad_remote_pad_first(&isp_dev->pads[ubuf.pad]);
#else
        pad = media_entity_remote_pad(&isp_dev->pads[ubuf.pad]);
#endif
        if (!pad)
            return -EINVAL;
        if (is_media_entity_v4l2_subdev(pad->entity)) {

            subdev = media_entity_to_v4l2_subdev(pad->entity);
            memset(&pad_buf, 0, sizeof(pad_buf));
            pad_buf.pad = pad->index;
            pad_buf.buf = buf;
            ret = v4l2_subdev_call(subdev, core, ioctl, VVCAM_PAD_BUF_DONE, &pad_buf);
            if (ret)
                return ret;

        } else if (is_media_entity_v4l2_video_device(pad->entity)){
            video = media_entity_to_video_device(pad->entity);
            if (buf->sequence < video->queue->num_buffers) {
                if (buf->vb.vb2_buf.state == VB2_BUF_STATE_ACTIVE) {
                    vb2_buffer_done(&buf->vb.vb2_buf, VB2_BUF_STATE_DONE);
                }
            }
        }
    }

    return 0;
}

static int vvcam_isp_queryctrl(struct v4l2_subdev *sd,void *arg)
{
    int ret;
    struct vvcam_isp_dev *isp_dev = v4l2_get_subdevdata(sd);
    struct vvcam_pad_queryctrl *pad_querctrl =
                                    (struct vvcam_pad_queryctrl *)arg;
    struct v4l2_queryctrl *qc = pad_querctrl->query_ctrl;
    s64 qmin, qmax, qdef;

    ret = v4l2_queryctrl(&isp_dev->ctrl_handler, qc);
    if (ret)
        return ret;

    qmin = qc->minimum;
    qmax = qc->maximum;
    qdef = qc->default_value;
    vvcam_isp_exposure_fixup_range(isp_dev, pad_querctrl->pad, qc->id,
                                   &qmin, &qmax, &qdef);
    qc->minimum = qmin;
    qc->maximum = qmax;
    qc->default_value = qdef;

    return 0;
}

static int vvcam_isp_query_ext_ctrl(struct v4l2_subdev *sd,void *arg)
{
    int ret;
    struct vvcam_isp_dev *isp_dev = v4l2_get_subdevdata(sd);
    struct vvcam_pad_query_ext_ctrl *pad_quer_ext_ctrl =
                                    (struct vvcam_pad_query_ext_ctrl *)arg;
    struct v4l2_query_ext_ctrl *qec = pad_quer_ext_ctrl->query_ext_ctrl;

    ret = v4l2_query_ext_ctrl(&isp_dev->ctrl_handler, qec);
    if (ret)
        return ret;

    vvcam_isp_exposure_fixup_range(isp_dev, pad_quer_ext_ctrl->pad, qec->id,
                                   &qec->minimum, &qec->maximum,
                                   &qec->default_value);

    return 0;
}

static int vvcam_isp_querymenu(struct v4l2_subdev *sd,void *arg)
{
    int ret;
    struct vvcam_isp_dev *isp_dev = v4l2_get_subdevdata(sd);
    struct vvcam_pad_querymenu *pad_quermenu =
                                    (struct vvcam_pad_querymenu *)arg;
    ret = v4l2_querymenu(&isp_dev->ctrl_handler,
                        pad_quermenu->querymenu);

    return ret;
}

static int vvcam_isp_g_ctrl(struct v4l2_subdev *sd,void *arg)
{
    int ret;
    struct vvcam_isp_dev *isp_dev = v4l2_get_subdevdata(sd);
    struct vvcam_pad_control *pad_ctrl = (struct vvcam_pad_control *)arg;

    mutex_lock(&isp_dev->ctrl_lock);
    isp_dev->ctrl_pad = pad_ctrl->pad;
    ret = v4l2_g_ctrl(&isp_dev->ctrl_handler, pad_ctrl->control);
    mutex_unlock(&isp_dev->ctrl_lock);

    return ret;
}

static int vvcam_isp_s_ctrl(struct v4l2_subdev *sd,void *arg)
{
    int ret;
    struct vvcam_isp_dev *isp_dev = v4l2_get_subdevdata(sd);
    struct vvcam_pad_control *pad_ctrl = (struct vvcam_pad_control *)arg;

    mutex_lock(&isp_dev->ctrl_lock);
    isp_dev->ctrl_pad = pad_ctrl->pad;
    ret = v4l2_s_ctrl(NULL, &isp_dev->ctrl_handler, pad_ctrl->control);
    mutex_unlock(&isp_dev->ctrl_lock);

    return ret;
}

static int vvcam_isp_g_ext_ctrls(struct v4l2_subdev *sd, void *arg)
{
    struct vvcam_isp_dev *isp_dev = v4l2_get_subdevdata(sd);
    struct vvcam_pad_ext_controls *pad_ext_ctrls = (struct vvcam_pad_ext_controls *)arg;
    struct v4l2_ext_controls *ctrls = pad_ext_ctrls->ext_controls;
    unsigned int i;
    bool is_scene_config = false;
    
    if (vvcam_isp_ctrls_is_scene_config(ctrls)) {
        is_scene_config = true;
    }
    
    // 如果是 scene config，读取当前配置
    if (is_scene_config) {
        for (i = 0; i < ctrls->count; i++) {
            char kbuf[256];
            const char *src;
            size_t slen;
            u32 room;

            switch (ctrls->controls[i].id) {
                case MY_CID_BASE + 0:  // calib_dir
                    src = isp_dev->scene_calib_dir;
                    break;
                case MY_CID_BASE + 1:  // mode
                    ctrls->controls[i].value = isp_dev->scene_mode;
                    continue;
                default:
                    continue;
            }

            if (!ctrls->controls[i].string)
                continue;
            room = ctrls->controls[i].size;
            if (room == 0) {
                ctrls->controls[i].size = strlen(src) + 1;
                ctrls->error_idx = i;
                return -ENOSPC;
            }
            slen = strlen(src);
            if (slen + 1 > room)
                slen = room - 1;
            if (copy_to_user(ctrls->controls[i].string, src, slen) ||
                put_user('\0', ctrls->controls[i].string + slen)) {
                ctrls->error_idx = i;
                return -EFAULT;
            }
            ctrls->controls[i].size = slen + 1;
        }

        dev_info(isp_dev->dev, "vvcam_isp: scene get - calib_dir:%s, mode:%u\n",
                 isp_dev->scene_calib_dir[0] ? isp_dev->scene_calib_dir : "(empty)",
                 isp_dev->scene_mode);

        return 0;
    }
    
    // 否则使用标准 control handler
    mutex_lock(&isp_dev->ctrl_lock);
    isp_dev->ctrl_pad = pad_ext_ctrls->pad;
    int ret = v4l2_g_ext_ctrls(&isp_dev->ctrl_handler, sd->devnode,
                               sd->v4l2_dev->mdev, ctrls);
    mutex_unlock(&isp_dev->ctrl_lock);
    
    return ret;
}

static int vvcam_isp_s_ext_ctrls(struct v4l2_subdev *sd, void *arg)
{
    struct vvcam_isp_dev *isp_dev = v4l2_get_subdevdata(sd);
    struct vvcam_pad_ext_controls *pad_ext_ctrls = (struct vvcam_pad_ext_controls *)arg;
    struct v4l2_ext_controls *ctrls = pad_ext_ctrls->ext_controls;
    unsigned int i;
    int ret;

    if (vvcam_isp_ctrls_is_sensor_target(ctrls)) {
        struct vvcam_isp_sensor_target target;

        memset(&target, 0, sizeof(target));
        for (i = 0; i < ctrls->count; i++) {
            switch (ctrls->controls[i].id) {
            case MY_CID_SENSOR_ENABLE:
                target.enable = ctrls->controls[i].value;
                break;
            case MY_CID_SENSOR_WIDTH:
                target.width = ctrls->controls[i].value;
                break;
            case MY_CID_SENSOR_HEIGHT:
                target.height = ctrls->controls[i].value;
                break;
            case MY_CID_SENSOR_FPS:
                target.fps = ctrls->controls[i].value;
                break;
            case MY_CID_SENSOR_LANES:
                target.lanes = ctrls->controls[i].value;
                break;
            default:
                break;
            }
        }

        ret = vvcam_isp_sensor_target_event(isp_dev, pad_ext_ctrls->pad,
                            &target);
        if (ret) {
            dev_err(isp_dev->dev,
                "vvcam_isp: sensor target event failed (%d)\n", ret);
            return ret;
        }
        return 0;
    }

    if (vvcam_isp_ctrls_is_scene_config(ctrls)) {
        struct vvcam_isp_scene_config scene_cfg;
        char calib_dir[VVCAM_ISP_SCENE_CALIB_DIR_MAX] = {0};
        int port;
        u32 mode = 0;
        long ret_copy;

        for (i = 0; i < ctrls->count; i++) {
            switch (ctrls->controls[i].id) {
                case MY_CID_BASE + 0:  // calib_dir
                    if (ctrls->controls[i].string) {
                        ret_copy = strncpy_from_user(calib_dir,
                                    ctrls->controls[i].string,
                                    sizeof(calib_dir) - 1);
                        if (ret_copy > 0) {
                            dev_info(isp_dev->dev, "  calib_dir=%s\n", calib_dir);
                        }
                    }
                    break;
                case MY_CID_BASE + 1:  // mode
                    mode = ctrls->controls[i].value;
                    dev_info(isp_dev->dev, "  mode=%u\n", mode);
                    break;
            }
        }

        strscpy(isp_dev->scene_calib_dir, calib_dir,
                sizeof(isp_dev->scene_calib_dir));
        isp_dev->scene_mode = mode;

        for (port = 0; port < VVCAM_ISP_PORT_NR; port++)
            isp_dev->sensor_info[port].mode = mode;

        memset(&scene_cfg, 0, sizeof(scene_cfg));
        strscpy(scene_cfg.calib_dir, calib_dir, sizeof(scene_cfg.calib_dir));
        scene_cfg.mode = mode;

        ret = vvcam_isp_scene_config_event(isp_dev, &scene_cfg);
        if (ret) {
            dev_err(isp_dev->dev,
                "vvcam_isp: scene event to daemon failed (%d)\n", ret);
            return ret;
        }

        dev_info(isp_dev->dev,
            "vvcam_isp: scene set OK - calib_dir=%s mode=%u\n",
            calib_dir[0] ? calib_dir : "(empty, use daemon default)", mode);
        return 0;
    }
    
    // 否则使用标准 control handler 处理
    mutex_lock(&isp_dev->ctrl_lock);
    isp_dev->ctrl_pad = pad_ext_ctrls->pad;
    ret = v4l2_s_ext_ctrls(NULL, &isp_dev->ctrl_handler, sd->devnode,
                               sd->v4l2_dev->mdev, ctrls);
    mutex_unlock(&isp_dev->ctrl_lock);
    
    return ret;
}
static int vvcam_isp_try_ext_ctrls(struct v4l2_subdev *sd,void *arg)
{
    int ret;
    struct vvcam_isp_dev *isp_dev = v4l2_get_subdevdata(sd);
    struct vvcam_pad_ext_controls *pad_ext_ctrls =
                            (struct vvcam_pad_ext_controls *)arg;
    ret = v4l2_try_ext_ctrls(&isp_dev->ctrl_handler, sd->devnode,
                            sd->v4l2_dev->mdev,
                            pad_ext_ctrls->ext_controls);

    return ret;
}

static long vvcam_isp_priv_ioctl(struct v4l2_subdev *sd,
                                unsigned int cmd, void *arg)
{
    int ret = -EINVAL;
    struct vvcam_isp_dev *isp_dev = v4l2_get_subdevdata(sd);
    
    switch (cmd) {
        case VIDIOC_QUERYCAP:
            ret = vvcam_isp_querycap(sd, arg);
            break;
        case VVCAM_PAD_REQUBUFS:
            ret = vvcam_isp_pad_requbufs(sd, arg);
            break;
        case VVCAM_PAD_BUF_QUEUE:
            ret = vvcam_isp_pad_buf_queue(sd, arg);
            break;
        case VVCAM_PAD_S_STREAM:
            ret = vvcam_isp_pad_s_stream(sd, arg);
            break;
        case VVCAM_ISP_IOC_BUFDONE:
            ret = vvcam_isp_buf_done(sd, arg);
            break;
        case VVCAM_ISP_IOC_S_EXP_RANGE:
            ret = vvcam_isp_exposure_s_range(isp_dev, arg);
            break;
        case VVCAM_PAD_QUERYCTRL:
            ret = vvcam_isp_queryctrl(sd, arg);
            break;
        case VVCAM_PAD_QUERY_EXT_CTRL:
            ret = vvcam_isp_query_ext_ctrl(sd, arg);
            break;
        case VVCAM_PAD_G_CTRL:
            ret = vvcam_isp_g_ctrl(sd, arg);
            break;
        case VVCAM_PAD_S_CTRL:
            ret = vvcam_isp_s_ctrl(sd, arg);
            break;
        case VVCAM_PAD_G_EXT_CTRLS:
            ret = vvcam_isp_g_ext_ctrls(sd, arg);
            break;
        case VVCAM_PAD_S_EXT_CTRLS:
            ret = vvcam_isp_s_ext_ctrls(sd, arg);
            break;
        case VVCAM_PAD_TRY_EXT_CTRLS:
            ret = vvcam_isp_try_ext_ctrls(sd, arg);
            break;
        case VVCAM_PAD_QUERYMENU:
            ret = vvcam_isp_querymenu(sd, arg);
            break;
        default:
            break;
    }

    return ret;
}

int vvcam_isp_subscribe_event(struct v4l2_subdev *sd,
			                struct v4l2_fh *fh,
			                struct v4l2_event_subscription *sub)
{
    switch (sub->type) {
        case V4L2_EVENT_CTRL:
            return v4l2_ctrl_subdev_subscribe_event(sd, fh, sub);
        case VVCAM_ISP_DEAMON_EVENT:
            return v4l2_event_subscribe(fh, sub,
                        vvcam_isp_event_queue_depth(sub->id), NULL);
        default:
            return -EINVAL;
    }

}

static struct v4l2_subdev_core_ops vvcam_isp_core_ops = {
	.ioctl             = vvcam_isp_priv_ioctl,
	.subscribe_event   = vvcam_isp_subscribe_event,
	.unsubscribe_event = v4l2_event_subdev_unsubscribe,
};

static struct v4l2_subdev_video_ops vvcam_isp_video_ops = {
	/*.s_stream = vvcam_isp_s_stream,*/
};

static int vvcam_isp_set_fmt(struct v4l2_subdev *sd,
			struct v4l2_subdev_state *sd_state,
			struct v4l2_subdev_format *format)
{
    struct vvcam_isp_dev *isp_dev = v4l2_get_subdevdata(sd);
    uint32_t w, h;
    uint32_t sink_pad_index;
    struct vvcam_isp_pad_data *cur_pad = &isp_dev->pad_data[format->pad];
    struct vvcam_isp_pad_data *sink_pad;
    struct vvcam_isp_pad_data *source_pad;
    int i;
    int ret;

    sink_pad_index = format->pad - (format->pad % VVCAM_ISP_PORT_PAD_NR);
    sink_pad = &isp_dev->pad_data[sink_pad_index];

    if (sink_pad == cur_pad) {
        cur_pad->sink_detected = 1;
        cur_pad->format = format->format;
        for (i = 1; i < VVCAM_ISP_PORT_PAD_NR; i++) {
            source_pad = &isp_dev->pad_data[sink_pad_index + i];
            source_pad->sink_detected = 1;

            switch (i) {
                case VVCAM_ISP_PORT_PAD_SOURCE_MP:
                case VVCAM_ISP_PORT_PAD_SOURCE_SP1:
                case VVCAM_ISP_PORT_PAD_SOURCE_SP2:
                    source_pad->format = format->format;
                    source_pad->format.code = source_pad->mbus_fmt[0].code;
                    source_pad->format.field = V4L2_FIELD_NONE;
                    source_pad->format.quantization = V4L2_QUANTIZATION_DEFAULT;
                    source_pad->format.colorspace = V4L2_COLORSPACE_DEFAULT;
                    break;
                case VVCAM_ISP_PORT_PAD_SOURCE_RAW:
                    source_pad->format = format->format;
                    source_pad->mbus_fmt[0].code = format->format.code;
                    break;
                default:
                    break;
            }
        }
        return 0;
    }

    w = ALIGN(format->format.width, VVCAM_ISP_WIDTH_ALIGN);
    h = ALIGN(format->format.height, VVCAM_ISP_HEIGHT_ALIGN);
    if (w < VVCAM_ISP_WIDTH_MIN)
        w = VVCAM_ISP_WIDTH_MIN;
    if (h < VVCAM_ISP_HEIGHT_MIN)
        h = VVCAM_ISP_HEIGHT_MIN;

    format->format.width = w;
    format->format.height = h;

    for (i = 0; i < cur_pad->num_formats; i++) {
        if (format->format.code == cur_pad->mbus_fmt[i].code)
            break;
    }

    if (i >= cur_pad->num_formats) {
        format->format.code = cur_pad->mbus_fmt[0].code;
    }

    ret = vvcam_isp_set_fmt_event(isp_dev, format->pad, &format->format);
    if (ret)
        return ret;

    cur_pad->format = format->format;

    return 0;
}

static int vvcam_isp_get_fmt(struct v4l2_subdev *sd,
			struct v4l2_subdev_state *sd_state,
			struct v4l2_subdev_format *format)
{
    struct vvcam_isp_dev *isp_dev = v4l2_get_subdevdata(sd);
    struct vvcam_isp_pad_data *pad_data = &isp_dev->pad_data[format->pad];

    if (pad_data->sink_detected) {
        format->format = pad_data->format;
    } else {
        return -EINVAL;
    }

    return 0;
}

static int vvcam_isp_enum_mbus_code(struct v4l2_subdev *sd,
			struct v4l2_subdev_state *sd_state,
            struct v4l2_subdev_mbus_code_enum *code)
{
    struct vvcam_isp_dev *isp_dev = v4l2_get_subdevdata(sd);
    struct vvcam_isp_pad_data *pad_data = &isp_dev->pad_data[code->pad];

    if (code->index >= pad_data->num_formats) {
        return -EINVAL;
    }

    code->code = pad_data->mbus_fmt[code->index].code;

    return 0;
}


static int vvcam_isp_set_selection(struct v4l2_subdev *sd,
				    struct v4l2_subdev_state *sd_state,
				    struct v4l2_subdev_selection *sel)
{
    struct vvcam_isp_dev *isp_dev = v4l2_get_subdevdata(sd);
    struct vvcam_isp_pad_data *pad_data = &isp_dev->pad_data[sel->pad];
    struct vvcam_isp_crop_size crop_size;
    struct vvcam_isp_pad_data *cur_pad = &isp_dev->pad_data[sel->pad];
    struct vvcam_isp_pad_data *sink_pad;
    struct vvcam_isp_pad_data *source_pad;

    uint32_t sink_pad_index;
	int ret = 0;

    sink_pad_index = sel->pad - (sel->pad % VVCAM_ISP_PORT_PAD_NR);
    sink_pad = &isp_dev->pad_data[sink_pad_index];


	if (sel->target != V4L2_SEL_TGT_COMPOSE)
		return -EINVAL;

    crop_size.height = sel->r.height;
    crop_size.width = sel->r.width;
    crop_size.x = sel->r.left;
    crop_size.y = sel->r.top;

    // printk("crop_size.height is %d crop_size.width is %d sel->pad is %d \n", crop_size.height, crop_size.width, sel->pad);
    // printk("crop_size.x is %d crop_size.y is %d \n", crop_size.x, crop_size.y);

    ret = vvcam_isp_s_selection_event(isp_dev, sel->pad, &crop_size);
    if(ret < 0)
        printk("vvcam_isp_s_selection_event  failed \n");

	return 0;
}

static const struct v4l2_subdev_pad_ops vvcam_isp_pad_ops = {
	.set_fmt        = vvcam_isp_set_fmt,
    .get_fmt        = vvcam_isp_get_fmt,
    .enum_mbus_code = vvcam_isp_enum_mbus_code,
	.set_selection = vvcam_isp_set_selection,
};

struct v4l2_subdev_ops vvcam_isp_subdev_ops = {
	.core  = &vvcam_isp_core_ops,
	.video = &vvcam_isp_video_ops,
	.pad   = &vvcam_isp_pad_ops,
};

static int vvcam_isp_open(struct v4l2_subdev *sd, struct v4l2_subdev_fh *fh)
{
	struct vvcam_isp_dev *isp_dev = v4l2_get_subdevdata(sd);

	mutex_lock(&isp_dev->mlock);

	isp_dev->refcnt++;
	pm_runtime_get_sync(sd->dev);

	mutex_unlock(&isp_dev->mlock);
	return 0;
}

static int vvcam_isp_close(struct v4l2_subdev *sd, struct v4l2_subdev_fh *fh)
{
	struct vvcam_isp_dev *isp_dev = v4l2_get_subdevdata(sd);

	mutex_lock(&isp_dev->mlock);

	isp_dev->refcnt--;
	pm_runtime_put_sync(sd->dev);

	mutex_unlock(&isp_dev->mlock);

	return 0;
}


static struct v4l2_subdev_internal_ops vvcam_isp_internal_ops = {
	.open  = vvcam_isp_open,
	.close = vvcam_isp_close,
};

static int vvcam_isp_link_setup(struct media_entity *entity,
		const struct media_pad *local,
		const struct media_pad *remote, u32 flags)
{
	return 0;
}

static const struct media_entity_operations vvcam_isp_entity_ops = {
	.link_setup     = vvcam_isp_link_setup,
	.link_validate  = v4l2_subdev_link_validate,
	.get_fwnode_pad = v4l2_subdev_get_fwnode_pad_1_to_1,

};

static void vvcam_isp_take_sensor_info(struct vvcam_isp_dev *isp_dev,
		struct v4l2_subdev *sd, unsigned int sink_pad)
{
	struct vvcam_isp_sensor_info *info;
	struct device_node *np;
	unsigned int port = sink_pad / VVCAM_ISP_PORT_PAD_NR;
	char *space;
	u32 val;
	int bus;

	if (port >= VVCAM_ISP_PORT_NR)
		return;

	info = &isp_dev->sensor_info[port];
	strscpy(info->sensor, sd->name, sizeof(info->sensor));
	space = strchr(info->sensor, ' ');
	if (space)
		*space = '\0';
	if (sscanf(sd->name, "%*s %d-%*x", &bus) == 1)
		info->i2c_bus = bus;

	np = to_of_node(sd->fwnode);
	if (!np)
		return;
	if (!of_property_read_u32(np, "canaan,csi-id", &val))
		info->csi_idx = val;
	if (!of_property_read_u32(np, "canaan,mclk-id", &val))
		info->mclk_id = val;
	if (!of_property_read_u32(np, "canaan,mclk-chip-clk", &val))
		info->use_chip_clk = val ? 1 : 0;
}

static int vvcam_isp_notifier_bound(struct v4l2_async_notifier *notifier,
		                            struct v4l2_subdev *sd,
		                            struct v4l2_async_connection *asc)
{
	struct vvcam_isp_dev *isp_dev = container_of(notifier,
			struct vvcam_isp_dev, notifier);
	struct device *dev = isp_dev->dev;
	struct fwnode_handle *ep = NULL;
	int ret = 0;

	while (1) {
		struct v4l2_fwnode_link link;
		struct fwnode_handle *next;

		next = fwnode_graph_get_next_endpoint(sd->fwnode, ep);
		fwnode_handle_put(ep);
		ep = next;
		if (!ep)
			break;

		ret = v4l2_fwnode_parse_link(ep, &link);
		if (ret < 0) {
			dev_err(dev, "failed to parse link for %pOF: %d\n",
				to_of_node(ep), ret);
			continue;
		}

		/*
		 * ep belongs to the sensor, so local_port is its source pad
		 * and remote_port is the ISP sink pad.
		 */
		if (link.local_port >= sd->entity.num_pads ||
		    link.remote_port >= isp_dev->sd.entity.num_pads ||
		    !(sd->entity.pads[link.local_port].flags & MEDIA_PAD_FL_SOURCE) ||
		    !(isp_dev->pads[link.remote_port].flags & MEDIA_PAD_FL_SINK)) {
			v4l2_fwnode_put_link(&link);
			continue;
		}

		ret = media_create_pad_link(&sd->entity, link.local_port,
				&isp_dev->sd.entity, link.remote_port,
				MEDIA_LNK_FL_ENABLED | MEDIA_LNK_FL_IMMUTABLE);
		if (!ret)
			vvcam_isp_take_sensor_info(isp_dev, sd, link.remote_port);
		else
			dev_err(dev, "failed to create %s:%u -> %s:%u link\n",
				sd->entity.name, link.local_port,
				isp_dev->sd.entity.name, link.remote_port);
		v4l2_fwnode_put_link(&link);
		if (ret)
			break;
	}

	fwnode_handle_put(ep);
	return ret;
}

static void vvcam_isp_notifier_unbound(struct v4l2_async_notifier *notifier,
		                            struct v4l2_subdev *sd,
		                            struct v4l2_async_connection *asc)
{
	return;
}

static const struct v4l2_async_notifier_operations vvcam_isp_notify_ops = {
	.bound    = vvcam_isp_notifier_bound,
	.unbind   = vvcam_isp_notifier_unbound,
};

static int vvcam_isp_async_notifier(struct vvcam_isp_dev *isp_dev)
{
    struct fwnode_handle *ep;
	struct fwnode_handle *remote_ep;
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 16, 0)
    struct v4l2_async_connection *asc;
#else
	struct v4l2_async_subdev asd;
#endif
    struct device *dev = isp_dev->dev;
    int ret = 0;
    int pad = 0;

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 6, 0)
    v4l2_async_subdev_nf_init(&isp_dev->notifier, &isp_dev->sd);
#elif LINUX_VERSION_CODE >= KERNEL_VERSION(5, 16, 0)
    v4l2_async_nf_init(&isp_dev->notifier);
#else
    v4l2_async_notifier_init(&isp_dev->notifier);
#endif

    isp_dev->notifier.ops = &vvcam_isp_notify_ops;

    if (dev_fwnode(isp_dev->dev) == NULL)
        return 0;

    for (pad = 0; pad < VVCAM_ISP_PAD_NR; pad++) {

        if (isp_dev->pads[pad].flags != MEDIA_PAD_FL_SINK)
            continue;

        ep = fwnode_graph_get_endpoint_by_id(dev_fwnode(dev),
                                        pad, 0, FWNODE_GRAPH_ENDPOINT_NEXT);
        if (!ep)
            continue;
        remote_ep = fwnode_graph_get_remote_port_parent(ep);
        if (!remote_ep) {
            fwnode_handle_put(ep);
            continue;
        }
        /*
         * An absent camera-port must not become an async connection.
         * A pending connection keeps vvcam_video from completing, and
         * then the ISP subdev node itself is never created.
         */
        ret = k230_sensor_port_state(remote_ep);
        fwnode_handle_put(remote_ep);
        if (ret) {
            dev_info(dev, "isp pad %d: no detected sensor, skip link\n", pad);
            fwnode_handle_put(ep);
            ret = 0;
            continue;
        }
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 6, 0)
        asc = v4l2_async_nf_add_fwnode_remote(&isp_dev->notifier,
                                            ep, struct v4l2_async_connection);
#elif LINUX_VERSION_CODE >= KERNEL_VERSION(5, 16, 0)
        asd = v4l2_async_nf_add_fwnode_remote(&isp_dev->notifier,
                                            ep, struct v4l2_async_subdev);
#else
        asd = v4l2_async_notifier_add_fwnode_remote_subdev(&isp_dev->notifier,
                                                ep, struct v4l2_async_subdev);
#endif

        fwnode_handle_put(ep);

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 6, 0)
        if (IS_ERR(asc)) {
            ret = PTR_ERR(asc);
#else
        if (IS_ERR(asd)) {
            ret = PTR_ERR(asd);
#endif
			if (ret != -EEXIST) {
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 16, 0)
                v4l2_async_nf_cleanup(&isp_dev->notifier);
#else
				v4l2_async_notifier_cleanup(&isp_dev->notifier);
#endif
				return ret;
			}
        }
    }

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 6, 0)
    ret = v4l2_async_nf_register(&isp_dev->notifier);
#elif LINUX_VERSION_CODE >= KERNEL_VERSION(5, 16, 0)
    ret = v4l2_async_subdev_nf_register(&isp_dev->sd,
						  &isp_dev->notifier);
#else
    ret = v4l2_async_subdev_notifier_register(&isp_dev->sd,
						  &isp_dev->notifier);
#endif
    if (ret) {
        dev_err(isp_dev->dev, "Async notifier register error\n");
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 16, 0)
        v4l2_async_nf_cleanup(&isp_dev->notifier);
#else
		v4l2_async_notifier_cleanup(&isp_dev->notifier);
#endif
    }

    return ret;
}

static int vvcam_isp_pads_init(struct vvcam_isp_dev *isp_dev)
{
    int pad = 0;

    for (pad = 0; pad < VVCAM_ISP_PAD_NR; pad++) {
        if ((pad % VVCAM_ISP_PORT_PAD_NR) == VVCAM_ISP_PORT_PAD_SINK) {
            isp_dev->pads[pad].flags = MEDIA_PAD_FL_SINK;
        } else {
            isp_dev->pads[pad].flags = MEDIA_PAD_FL_SOURCE;
        }

        switch (pad % VVCAM_ISP_PORT_PAD_NR) {
            case VVCAM_ISP_PORT_PAD_SINK:
                break;
            case VVCAM_ISP_PORT_PAD_SOURCE_MP:
                isp_dev->pad_data[pad].num_formats = ARRAY_SIZE(vvcam_isp_mp_fmts);
                isp_dev->pad_data[pad].mbus_fmt = vvcam_isp_mp_fmts;
                break;
            case VVCAM_ISP_PORT_PAD_SOURCE_SP1:
                isp_dev->pad_data[pad].num_formats = ARRAY_SIZE(vvcam_isp_sp_fmts);
                isp_dev->pad_data[pad].mbus_fmt = vvcam_isp_sp_fmts;
                break;
            case VVCAM_ISP_PORT_PAD_SOURCE_SP2:
                isp_dev->pad_data[pad].num_formats = ARRAY_SIZE(vvcam_isp_sp_fmts);
                isp_dev->pad_data[pad].mbus_fmt = vvcam_isp_sp_fmts;
                break;
            case VVCAM_ISP_PORT_PAD_SOURCE_RAW:
                isp_dev->pad_data[pad].num_formats = 1;
                isp_dev->pad_data[pad].mbus_fmt = devm_kzalloc(isp_dev->dev,
		                sizeof(struct vvcam_isp_mbus_fmt), GFP_KERNEL);;
                break;
            default:
                break;
        }

        INIT_LIST_HEAD(&isp_dev->pad_data[pad].queue);
        spin_lock_init(&isp_dev->pad_data[pad].qlock);
    }

    return 0;
}

static int vvcam_isp_parse_params(struct vvcam_isp_dev *isp_dev,
                        struct platform_device *pdev)
{
#ifdef VVCAM_PLATFORM_REGISTER
    int i;
    int sensor_count = 0;

    isp_dev->id  = pdev->id;

    for (i = 0; i < MAX_SENSORS; i++) {
        if (!isp_dev->sensors[i].present)
            break;
        isp_dev->sensor_info[i].mode = isp_dev->sensors[i].mode;
        isp_dev->sensor_info[i].i2c_bus = isp_dev->sensors[i].i2c_bus;
        isp_dev->sensor_info[i].csi_idx = isp_dev->sensors[i].csi_idx;
        isp_dev->sensor_info[i].mclk_id = isp_dev->sensors[i].mclk_id;
        isp_dev->sensor_info[i].use_chip_clk = isp_dev->sensors[i].use_chip_clk;
        strncpy(isp_dev->sensor_info[i].sensor, isp_dev->sensors[i].name,
            sizeof(isp_dev->sensor_info[i].sensor) - 1);
        isp_dev->sensor_info[i].sensor[sizeof(isp_dev->sensor_info[i].sensor) - 1] = '\0';
        sensor_count++;
    }

    isp_dev->scene_calib_dir[0] = '\0';
    isp_dev->scene_mode = 0;

    /* port3 is not an MCM camera slot; keep empty default for unused port */
    isp_dev->sensor_info[3].mode = VVCAM_ISP_DEV3_DEFAULT_SENSOR_MODE;
    isp_dev->sensor_info[3].i2c_bus = VVCAM_ISP_DEV3_DEFAULT_SENSOR_I2C_BUS;
    isp_dev->sensor_info[3].csi_idx = 3;
    isp_dev->sensor_info[3].mclk_id = 0;
    isp_dev->sensor_info[3].use_chip_clk = 1;
    strncpy(isp_dev->sensor_info[3].sensor, VVCAM_ISP_DEV3_DEFAULT_SENSOR,
        sizeof(isp_dev->sensor_info[3].sensor) - 1);
    isp_dev->sensor_info[3].sensor[sizeof(isp_dev->sensor_info[3].sensor) - 1] = '\0';

    dev_info(&pdev->dev, "parsed %d sensor(s) from DT\n", sensor_count);
#else
    int port = 0;
    static const char *default_sensor[VVCAM_ISP_PORT_NR] = {
        VVCAM_ISP_DEV0_DEFAULT_SENSOR,
        VVCAM_ISP_DEV1_DEFAULT_SENSOR,
        VVCAM_ISP_DEV2_DEFAULT_SENSOR,
        VVCAM_ISP_DEV3_DEFAULT_SENSOR,
    };
    static const uint32_t default_mode[VVCAM_ISP_PORT_NR] = {
        VVCAM_ISP_DEV0_DEFAULT_SENSOR_MODE,
        VVCAM_ISP_DEV1_DEFAULT_SENSOR_MODE,
        VVCAM_ISP_DEV2_DEFAULT_SENSOR_MODE,
        VVCAM_ISP_DEV3_DEFAULT_SENSOR_MODE,
    };
    static const uint32_t default_i2c_bus[VVCAM_ISP_PORT_NR] = {
        VVCAM_ISP_DEV0_DEFAULT_SENSOR_I2C_BUS,
        VVCAM_ISP_DEV1_DEFAULT_SENSOR_I2C_BUS,
        VVCAM_ISP_DEV2_DEFAULT_SENSOR_I2C_BUS,
        VVCAM_ISP_DEV3_DEFAULT_SENSOR_I2C_BUS,
    };

    fwnode_property_read_u32(of_fwnode_handle(pdev->dev.of_node),
			"id", &isp_dev->id);

    for (port = 0; port < VVCAM_ISP_PORT_NR; port++) {
        strncpy(isp_dev->sensor_info[port].sensor, default_sensor[port],
            sizeof(isp_dev->sensor_info[port].sensor) - 1);
        isp_dev->sensor_info[port].sensor[sizeof(isp_dev->sensor_info[port].sensor) - 1] = '\0';
        isp_dev->sensor_info[port].mode = default_mode[port];
        isp_dev->sensor_info[port].i2c_bus = default_i2c_bus[port];
        isp_dev->sensor_info[port].csi_idx = port;
        isp_dev->sensor_info[port].mclk_id = port;
        isp_dev->sensor_info[port].use_chip_clk = 1;
    }

    isp_dev->scene_calib_dir[0] = '\0';
    isp_dev->scene_mode = 0;
#endif
    return 0;
}

#ifdef VVCAM_PLATFORM_REGISTER
struct v4l2_subdev *g_vvcam_isp_subdev[VVCAM_ISP_DEV_MAX] = {NULL};
EXPORT_SYMBOL_GPL(g_vvcam_isp_subdev);
#endif

static int vvcam_camera_i2c_bus(struct device_node *port, u32 *bus)
{
    struct device_node *i2c_np;
    struct i2c_adapter *adap;
    int id;

    i2c_np = of_parse_phandle(port, "i2c-bus", 0);
    if (!i2c_np)
        return -EINVAL;

    id = of_alias_get_id(i2c_np, "i2c");
    if (id >= 0) {
        *bus = id;
        of_node_put(i2c_np);
        return 0;
    }

    adap = of_find_i2c_adapter_by_node(i2c_np);
    of_node_put(i2c_np);
    if (!adap)
        return -EPROBE_DEFER;

    *bus = adap->nr;
    i2c_put_adapter(adap);
    return 0;
}

static int parse_sensor_dt(struct device *dev, struct device_node *cameras,
			   struct sensor_config *cfg, int index)
{
    struct device_node *port;
    uint32_t u32_value;
    int ret;

    memset(cfg, 0, sizeof(*cfg));

    port = vvcam_camera_port_for_slot(cameras, index);
    if (!port) {
        dev_err(dev, "parse_sensor_dt: slot %d has no camera-port\n", index);
        return -EINVAL;
    }

    if (of_property_read_u32(port, "canaan,default-mode", &u32_value)) {
        dev_err(dev, "parse_sensor_dt: %pOF missing canaan,default-mode\n", port);
        of_node_put(port);
        return -EINVAL;
    }
    cfg->mode = u32_value;

    ret = vvcam_camera_i2c_bus(port, &cfg->i2c_bus);
    if (ret) {
        if (ret != -EPROBE_DEFER)
            dev_err(dev, "parse_sensor_dt: %pOF i2c-bus: %d\n", port, ret);
        of_node_put(port);
        return ret;
    }

    if (of_property_read_u32(port, "canaan,csi-id", &u32_value)) {
        dev_err(dev, "parse_sensor_dt: %pOF missing canaan,csi-id\n", port);
        of_node_put(port);
        return -EINVAL;
    }
    cfg->csi_idx = u32_value;

    if (of_property_read_u32(port, "canaan,mclk-id", &u32_value)) {
        dev_err(dev, "parse_sensor_dt: %pOF missing canaan,mclk-id\n", port);
        of_node_put(port);
        return -EINVAL;
    }
    cfg->mclk_id = u32_value;
    if (cfg->mclk_id > 2) {
        dev_warn(dev, "parse_sensor_dt: %pOF mclk_id %u out of range, clamp to 0\n",
             port, cfg->mclk_id);
        cfg->mclk_id = 0;
    }

    if (of_property_read_u32(port, "canaan,mclk-chip-clk", &u32_value)) {
        dev_err(dev, "parse_sensor_dt: %pOF missing canaan,mclk-chip-clk\n", port);
        of_node_put(port);
        return -EINVAL;
    }
    cfg->use_chip_clk = u32_value ? 1 : 0;
    cfg->present = true;

    dev_info(dev, "parse_sensor_dt: slot %d camera %pOF mode=%u i2c_bus=%u csi_idx=%u mclk_id=%u use_chip_clk=%u\n",
         index, port, cfg->mode, cfg->i2c_bus, cfg->csi_idx, cfg->mclk_id,
         cfg->use_chip_clk);
    of_node_put(port);
    return 0;
}

static int vvcam_isp_load_sensors_from_dt(struct device *dev,
					  struct vvcam_isp_dev *isp_dev)
{
    struct device_node *np;
    int sensor_count;
    int i;
    int ret;

    np = vvcam_find_cameras_node();
    if (!np) {
        dev_err(dev, "no /cameras node for sensor config\n");
        return -ENODEV;
    }

    sensor_count = vvcam_count_sensors_from_dt(np);
    if (sensor_count < 0) {
        dev_err(dev, "invalid sensor config: need a camera-port on ISP pad 0\n");
        of_node_put(np);
        return sensor_count;
    }

    memset(isp_dev->sensors, 0, sizeof(isp_dev->sensors));
    for (i = 0; i < sensor_count; i++) {
        ret = parse_sensor_dt(dev, np, &isp_dev->sensors[i], i);
        if (ret) {
            of_node_put(np);
            return ret;
        }
    }

    of_node_put(np);
    return sensor_count;
}

static int vvcam_isp_probe(struct platform_device *pdev)
{
    struct device *dev = &pdev->dev;
    struct vvcam_isp_dev *isp_dev;
    int ret;

    dev_info(dev, "%s\n", __func__);

    /*
     * Sensor settings and the ISP sink ports both come from /cameras.
     * Real ISP subdev + IRQs come from the platform-registered device.
     */
    if (pdev->dev.of_node)
        return 0;

    isp_dev = devm_kzalloc(&pdev->dev,
		        sizeof(struct vvcam_isp_dev), GFP_KERNEL);
    if (!isp_dev)
        return -ENOMEM;

    mutex_init(&isp_dev->mlock);
    mutex_init(&isp_dev->ctrl_lock);
    spin_lock_init(&isp_dev->exp_limits_lock);
    isp_dev->dev = &pdev->dev;
    platform_set_drvdata(pdev, isp_dev);

    ret = vvcam_isp_load_sensors_from_dt(dev, isp_dev);
    if (ret == -EPROBE_DEFER)
        return ret;
    if (ret < 0) {
        dev_err(dev, "failed to load sensors from DT (%d)\n", ret);
        return ret;
    }

    ret = vvcam_isp_parse_params(isp_dev, pdev);
    if (ret) {
        dev_err(&pdev->dev, "failed to parse params\n");
        return -EINVAL;
    }

    v4l2_subdev_init(&isp_dev->sd, &vvcam_isp_subdev_ops);
	snprintf(isp_dev->sd.name, V4L2_SUBDEV_NAME_SIZE,
		"%s.%d",VVCAM_ISP_NAME, isp_dev->id);

    isp_dev->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
    isp_dev->sd.flags |= V4L2_SUBDEV_FL_HAS_EVENTS;
    isp_dev->sd.dev =  &pdev->dev;
    isp_dev->sd.owner = THIS_MODULE;
    isp_dev->sd.internal_ops = &vvcam_isp_internal_ops;
    isp_dev->sd.entity.ops = &vvcam_isp_entity_ops;
    isp_dev->sd.entity.function = MEDIA_ENT_F_IO_V4L;
    isp_dev->sd.entity.obj_type = MEDIA_ENTITY_TYPE_V4L2_SUBDEV;
    isp_dev->sd.entity.name = isp_dev->sd.name;
    v4l2_set_subdevdata(&isp_dev->sd, isp_dev);

    vvcam_isp_pads_init(isp_dev);
    ret = media_entity_pads_init(&isp_dev->sd.entity,
                                VVCAM_ISP_PAD_NR, isp_dev->pads);
    if (ret)
       return ret;

    /*
     * The platform device itself has no DT node. Point its fwnode at
     * /cameras, which owns the ISP sink ports. Leave of_node clear: the
     * DT device is a separate dummy probe, and setting of_node here
     * would make a later reload take that dummy path.
     */
    {
        struct device_node *cameras = vvcam_find_cameras_node();

        if (cameras) {
            dev->fwnode = of_fwnode_handle(cameras);
            of_node_put(cameras);
        }
    }

    ret = vvcam_isp_async_notifier(isp_dev);
    if (ret)
        goto err_async_notifier;
#ifdef VVCAM_PLATFORM_REGISTER
	isp_dev->sd.fwnode = &isp_dev->fwnode;
    g_vvcam_isp_subdev[isp_dev->id] = &isp_dev->sd;
#endif
    ret = v4l2_async_register_subdev(&isp_dev->sd);
    if (ret) {
		dev_err(dev, "register subdev error\n");
		goto error_regiter_subdev;
	}

    ret = vvcam_isp_procfs_register(isp_dev, &isp_dev->pde);
    if (ret) {
        dev_err(dev, "register procfs failed.\n");
        goto err_register_procfs;
    }

    isp_dev->event_shm.virt_addr = (void *)__get_free_pages(GFP_KERNEL, 3);
    isp_dev->event_shm.size = PAGE_SIZE * 8;
    memset(isp_dev->event_shm.virt_addr, 0, isp_dev->event_shm.size);
    isp_dev->event_shm.phy_addr = virt_to_phys(isp_dev->event_shm.virt_addr);
    mutex_init(&isp_dev->event_shm.event_lock);

    pm_runtime_enable(&pdev->dev);
    vvcam_isp_ctrl_init(isp_dev);

    dev_info(&pdev->dev, "vvcam isp driver probe success\n");

    return 0;

err_register_procfs:
    v4l2_async_unregister_subdev(&isp_dev->sd);

error_regiter_subdev:
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 6, 0)
    v4l2_async_nf_cleanup(&isp_dev->notifier);
    v4l2_async_nf_unregister(&isp_dev->notifier);
#elif LINUX_VERSION_CODE >= KERNEL_VERSION(5, 16, 0)
    v4l2_async_nf_unregister(&isp_dev->notifier);
    v4l2_async_nf_cleanup(&isp_dev->notifier);
#else
    v4l2_async_notifier_unregister(&isp_dev->notifier);
    v4l2_async_notifier_cleanup(&isp_dev->notifier);
#endif
err_async_notifier:
    media_entity_cleanup(&isp_dev->sd.entity);

    return ret;
}

static int vvcam_isp_remove(struct platform_device *pdev)
{
    struct vvcam_isp_dev *isp_dev;

    isp_dev = platform_get_drvdata(pdev);
    if (!isp_dev)
        return 0;

    vvcam_isp_procfs_unregister(isp_dev->pde);
    v4l2_async_unregister_subdev(&isp_dev->sd);

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 6, 0)
    v4l2_async_nf_cleanup(&isp_dev->notifier);
    v4l2_async_nf_unregister(&isp_dev->notifier);
#elif LINUX_VERSION_CODE >= KERNEL_VERSION(5, 16, 0)
    v4l2_async_nf_unregister(&isp_dev->notifier);
    v4l2_async_nf_cleanup(&isp_dev->notifier);
#else
    v4l2_async_notifier_unregister(&isp_dev->notifier);
    v4l2_async_notifier_cleanup(&isp_dev->notifier);
#endif
    media_entity_cleanup(&isp_dev->sd.entity);
    pm_runtime_disable(&pdev->dev);
    free_pages((unsigned long)isp_dev->event_shm.virt_addr, 3);
    vvcam_isp_ctrl_destroy(isp_dev);
    dev_info(&pdev->dev, "vvcam isp driver remove\n");

    return 0;
}

static int vvcam_isp_system_suspend(struct device *dev)
{
    int ret = 0;
    ret = pm_runtime_force_suspend(dev);
    if (ret) {
        dev_err(dev, "force suspend %s failed\n", dev_name(dev));
        return ret;
    }
	return ret;
}

static int vvcam_isp_system_resume(struct device *dev)
{
    int ret = 0;
    ret = pm_runtime_force_resume(dev);
    if (ret) {
        dev_err(dev, "force resume %s failed\n", dev_name(dev));
        return ret;
    }
	return ret;
}

static int vvcam_isp_runtime_suspend(struct device *dev)
{
    return 0;
}

static int vvcam_isp_runtime_resume(struct device *dev)
{
    return 0;
}

static const struct dev_pm_ops vvcam_isp_pm_ops = {
	SET_SYSTEM_SLEEP_PM_OPS(vvcam_isp_system_suspend, vvcam_isp_system_resume)
	SET_RUNTIME_PM_OPS(vvcam_isp_runtime_suspend, vvcam_isp_runtime_resume, NULL)
};

static const struct of_device_id vvcam_isp_of_match[] = {
	{.compatible = "verisilicon,isp-v4l2",},
	{ /* sentinel */ },
};

static struct platform_driver vvcam_isp_driver = {
	.probe  = vvcam_isp_probe,
	.remove = vvcam_isp_remove,
	.driver = {
		.name           = VVCAM_ISP_NAME,
		.owner          = THIS_MODULE,
        .of_match_table = vvcam_isp_of_match,
        .pm             = &vvcam_isp_pm_ops,
	}
};

static int __init vvcam_isp_init_module(void)
{
    int ret;
    ret = platform_driver_register(&vvcam_isp_driver);
    if (ret) {
        printk(KERN_ERR "Failed to register isp driver\n");
        return ret;
    }

#ifdef VVCAM_PLATFORM_REGISTER
    ret = vvcam_isp_platform_device_register();
    if (ret) {
		platform_driver_unregister(&vvcam_isp_driver);
		printk(KERN_ERR "Failed to register vvcam isp platform devices\n");
		return ret;
	}
#endif

    return ret;
}

static void __exit vvcam_isp_exit_module(void)
{
    platform_driver_unregister(&vvcam_isp_driver);
#ifdef VVCAM_PLATFORM_REGISTER
    vvcam_isp_platform_device_unregister();
#endif
}

module_init(vvcam_isp_init_module);
module_exit(vvcam_isp_exit_module);

MODULE_DESCRIPTION("Verisilicon isp v4l2 driver");
MODULE_AUTHOR("Verisilicon ISP SW Team");
MODULE_SOFTDEP("pre: k230_sensor");
MODULE_LICENSE("GPL");

