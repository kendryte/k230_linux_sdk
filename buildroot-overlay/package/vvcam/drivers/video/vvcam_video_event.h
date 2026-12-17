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

#ifndef __VVCAM_VIDEO_EVENT_H__
#define __VVCAM_VIDEO_EVENT_H__

#define	 VVCAM_VIDEO_DEAMON_EVENT (V4L2_EVENT_PRIVATE_START + 1000)

enum vvcam_video_event_id {
    VVCAM_VEVENT_CREATE_PIPELINE = 0,
    VVCAM_VEVENT_DESTROY_PIPELINE,
    VVCAM_VEVENT_MAX,
};

/*
 * Optional CREATE_PIPELINE payload (same layout as vvcam_isp_sensor_target).
 * Userspace sets WxH@fps via VIDIOC_S_EXT_CTRLS on /dev/videoN before G_FMT;
 * the kernel embeds this into the CREATE event so isp_media_server can
 * enum_mode() before CamDevice create.
 */
struct vvcam_video_sensor_target {
    uint32_t enable;
    uint32_t width;
    uint32_t height;
    uint32_t fps;
    uint32_t lanes; /* 0: prefer 2-lane; 2 or 4: that lane count */
};

struct vvcam_video_event_pkg_head {
    uint32_t eid;
    uint64_t shm_addr;
    uint32_t shm_size;
    uint32_t data_size;
};

struct vvcam_video_event_pkg {
    struct vvcam_video_event_pkg_head head;
    uint8_t  ack;
    int32_t  result;
    uint8_t data[2048];
};

#ifdef __KERNEL__
#include "vvcam_video_driver.h"
int vvcam_video_create_pipeline_event(struct vvcam_video_dev *vvcam_vdev);
int vvcam_video_destroy_pipeline_event(struct vvcam_video_dev *vvcam_vdev);
#endif

#endif
