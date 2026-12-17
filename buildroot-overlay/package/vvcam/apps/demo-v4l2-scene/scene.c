#include "scene.h"

#include "v4l2-drm.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>

#define SCENE_MAX 9

/* V4L2_CID_PRIVATE_BASE. The ISP server takes calib_dir and mode from these two. */
#define SCENE_CID_CALIB 0x00980900
#define SCENE_CID_MODE  0x00980901

struct scene_item {
    char name[32];
    char calib_dir[128];
    unsigned mode;
};

static struct scene_item scenes[SCENE_MAX];
static int nscene;

static int xioctl(int fd, unsigned long request, void *arg)
{
    int ret;

    do {
        ret = ioctl(fd, request, arg);
    } while (ret < 0 && errno == EINTR);
    return ret;
}

static void take_string(char *dest, size_t size, char *value)
{
    char *end;

    while (*value == ' ' || *value == '\t')
        value++;
    if (*value == '"')
        value++;
    end = value + strlen(value);
    while (end > value && (end[-1] == '"' || end[-1] == '\n' || end[-1] == '\r' ||
                           end[-1] == ',' || end[-1] == ' ')) {
        end--;
        *end = '\0';
    }
    snprintf(dest, size, "%s", value);
}

int demo_scene_load(const char *path)
{
    FILE *file;
    char line[256];
    int current = -1;

    file = fopen(path, "r");
    if (!file) {
        fprintf(stderr, "打不开 scene %s: %s\n", path, strerror(errno));
        return -1;
    }
    nscene = 0;
    while (fgets(line, sizeof(line), file)) {
        char *colon;
        char *value;

        if (strstr(line, "\"name\"")) {
            colon = strchr(line, ':');
            if (!colon)
                continue;
            value = colon + 1;
            if (nscene >= SCENE_MAX)
                continue;
            current = nscene;
            memset(&scenes[current], 0, sizeof(scenes[current]));
            take_string(scenes[current].name, sizeof(scenes[current].name), value);
            nscene++;
            continue;
        }
        if (current < 0)
            continue;
        colon = strchr(line, ':');
        if (!colon)
            continue;
        *colon = '\0';
        value = colon + 1;
        if (strstr(line, "calib_dir"))
            take_string(scenes[current].calib_dir, sizeof(scenes[current].calib_dir), value);
        else if (strstr(line, "mode"))
            scenes[current].mode = (unsigned)atoi(value);
    }
    fclose(file);
    if (nscene < 1) {
        fprintf(stderr, "%s 里没有 scene\n", path);
        return -1;
    }
    fprintf(stderr, "scene %d 个:\n", nscene);
    for (current = 0; current < nscene; current++)
        fprintf(stderr, "  [%d] %s calib_dir=%s mode=%u\n", current + 1,
                scenes[current].name[0] ? scenes[current].name : "unnamed",
                scenes[current].calib_dir, scenes[current].mode);
    return 0;
}

static int apply_scene(int fd, int index)
{
    struct v4l2_ext_controls ctrls;
    struct v4l2_ext_control ctrl[2];
    struct scene_item *item;

    if (index < 0 || index >= nscene)
        return -1;
    item = &scenes[index];
    memset(&ctrls, 0, sizeof(ctrls));
    memset(ctrl, 0, sizeof(ctrl));
    ctrl[0].id = SCENE_CID_CALIB;
    ctrl[0].size = (__u32)strlen(item->calib_dir) + 1;
    ctrl[0].string = item->calib_dir;
    ctrl[1].id = SCENE_CID_MODE;
    ctrl[1].value = (__s32)item->mode;
    ctrls.which = V4L2_CTRL_CLASS_USER;
    ctrls.count = 2;
    ctrls.controls = ctrl;
    if (xioctl(fd, VIDIOC_S_EXT_CTRLS, &ctrls) < 0) {
        fprintf(stderr, "scene %d 下发失败: %s\n", index + 1, strerror(errno));
        return -1;
    }
    fprintf(stderr, "scene %d %s calib_dir=%s mode=%u\n", index + 1,
            item->name[0] ? item->name : "unnamed", item->calib_dir, item->mode);
    return 0;
}

static int read_scene(int fd)
{
    struct v4l2_ext_controls ctrls;
    struct v4l2_ext_control ctrl[2];
    char calib[128];

    memset(&ctrls, 0, sizeof(ctrls));
    memset(ctrl, 0, sizeof(ctrl));
    memset(calib, 0, sizeof(calib));
    ctrl[0].id = SCENE_CID_CALIB;
    ctrl[0].size = sizeof(calib);
    ctrl[0].string = calib;
    ctrl[1].id = SCENE_CID_MODE;
    ctrls.which = V4L2_CTRL_CLASS_USER;
    ctrls.count = 2;
    ctrls.controls = ctrl;
    if (xioctl(fd, VIDIOC_G_EXT_CTRLS, &ctrls) < 0) {
        fprintf(stderr, "读 scene 失败: %s\n", strerror(errno));
        return -1;
    }
    fprintf(stderr, "当前 scene calib_dir=%s mode=%d\n", calib, ctrl[1].value);
    return 0;
}

int demo_scene_after_setup(struct v4l2_drm_context *ctx, unsigned nctx, void *user)
{
    (void)user;
    if (!nctx || ctx[0].video_fd < 0)
        return -1;
    return apply_scene(ctx[0].video_fd, 0);
}

int demo_scene_on_key(struct v4l2_drm_context *ctx, unsigned nctx, char key, void *user)
{
    (void)user;
    if (!nctx || ctx[0].video_fd < 0)
        return 0;
    if (key >= '1' && key <= '9') {
        apply_scene(ctx[0].video_fd, key - '1');
        return 1;
    }
    if (key == 'g') {
        read_scene(ctx[0].video_fd);
        return 1;
    }
    return 0;
}
