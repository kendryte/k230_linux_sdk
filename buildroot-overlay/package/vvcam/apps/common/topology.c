#include "topology.h"

#include "k230_sensor_uapi.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/media.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define ISP_PORT_PADS 5

struct v4l_node {
    char name[64];
    char dev[32];
};

struct media_ent {
    unsigned id;
    char name[32];
    unsigned pads;
    unsigned links;
};

static void copy_name(char *dst, size_t dstlen, const char *src, size_t srclen)
{
    size_t n = srclen;

    if (n >= dstlen)
        n = dstlen - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static int read_text(const char *path, char *buf, size_t len)
{
    FILE *f = fopen(path, "r");
    size_t n;

    if (!f)
        return -1;
    n = fread(buf, 1, len - 1, f);
    fclose(f);
    buf[n] = '\0';
    return 0;
}

static int load_sysfs(struct v4l_node *nodes, int max)
{
    DIR *dir = opendir("/sys/class/video4linux");
    struct dirent *de;
    int n = 0;

    if (!dir)
        return -1;
    while ((de = readdir(dir)) != NULL && n < max) {
        char path[160];
        char name[64];

        if (de->d_name[0] == '.')
            continue;
        snprintf(path, sizeof(path), "/sys/class/video4linux/%s/name", de->d_name);
        if (read_text(path, name, sizeof(name)) < 0)
            continue;
        name[strcspn(name, "\n")] = '\0';
        snprintf(nodes[n].name, sizeof(nodes[n].name), "%s", name);
        snprintf(nodes[n].dev, sizeof(nodes[n].dev), "%s", de->d_name);
        n++;
    }
    closedir(dir);
    return n;
}

static const struct v4l_node *find_node(const struct v4l_node *nodes, int n, const char *name)
{
    int i;

    for (i = 0; i < n; i++) {
        if (strcmp(nodes[i].name, name) == 0)
            return &nodes[i];
    }
    return NULL;
}

static int dev_number(const char *dev, const char *prefix)
{
    size_t n = strlen(prefix);

    if (strncmp(dev, prefix, n) != 0)
        return -1;
    return atoi(dev + n);
}

static int parse_proc(struct demo_board *board)
{
    FILE *f = fopen("/proc/k230-sensor", "r");
    char line[512];

    if (!f) {
        fprintf(stderr, "打不开 /proc/k230-sensor: %s\n", strerror(errno));
        return -1;
    }
    while (fgets(line, sizeof(line), f)) {
        unsigned csi, i2c, mclk, clk, lanes;
        char state[16], sensor[32], chip[16], addr[16], reset[16];
        int got;

        if (!isdigit((unsigned char)line[0])) {
            if (board->nport > 0 && line[0] == '\n')
                break;
            continue;
        }
        got = sscanf(line, "%u %15s %31s %15s %15s %u %u %u %15s %u",
                     &csi, state, sensor, chip, addr, &i2c, &mclk, &clk, reset, &lanes);
        if (got != 10) {
            fprintf(stderr, "无法解析 /proc/k230-sensor: %s", line);
            fclose(f);
            return -1;
        }
        if (board->nport >= DEMO_MAX_PORT) {
            fclose(f);
            fprintf(stderr, "/proc/k230-sensor 的口太多\n");
            return -1;
        }
        {
            struct demo_port *p = &board->port[board->nport++];

            memset(p, 0, sizeof(*p));
            p->csi = csi;
            p->lanes = lanes;
            p->i2c_bus = i2c;
            p->i2c_addr = (unsigned)strtoul(addr, NULL, 0);
            p->isp_slot = -1;
            p->mp = -1;
            p->sp1 = -1;
            snprintf(p->sensor, sizeof(p->sensor), "%s", sensor);
            snprintf(p->state, sizeof(p->state), "%s", state);
            snprintf(p->entity, sizeof(p->entity), "%s %u-%04x", sensor, i2c, p->i2c_addr);
        }
    }
    fclose(f);
    if (board->nport == 0) {
        fprintf(stderr, "/proc/k230-sensor 里没有摄像头\n");
        return -1;
    }
    return 0;
}

static int enum_entities(int fd, struct media_ent *ents, int max)
{
    struct media_entity_desc desc;
    int n = 0;

    memset(&desc, 0, sizeof(desc));
    desc.id = MEDIA_ENT_ID_FLAG_NEXT;
    while (ioctl(fd, MEDIA_IOC_ENUM_ENTITIES, &desc) == 0) {
        if (n >= max)
            break;
        ents[n].id = desc.id & ~MEDIA_ENT_ID_FLAG_NEXT;
        copy_name(ents[n].name, sizeof(ents[n].name), desc.name, sizeof(desc.name));
        ents[n].pads = desc.pads;
        ents[n].links = desc.links;
        n++;
        desc.id |= MEDIA_ENT_ID_FLAG_NEXT;
    }
    return n;
}

static const struct media_ent *find_ent(const struct media_ent *ents, int n, unsigned id)
{
    int i;

    for (i = 0; i < n; i++) {
        if (ents[i].id == id)
            return &ents[i];
    }
    return NULL;
}

static struct demo_port *find_port_entity(struct demo_board *board, const char *name)
{
    int i;

    for (i = 0; i < board->nport; i++) {
        if (strcmp(board->port[i].entity, name) == 0)
            return &board->port[i];
    }
    return NULL;
}

static int bind_media(struct demo_board *board, const struct v4l_node *nodes, int nnodes)
{
    struct media_ent ents[128];
    int media;
    int fd = -1;
    int nent = 0;
    int isp = -1;
    struct media_pad_desc *pads = NULL;
    struct media_link_desc *links = NULL;
    unsigned i;

    for (media = 0; media < 4; media++) {
        char path[32];

        snprintf(path, sizeof(path), "/dev/media%d", media);
        fd = open(path, O_RDWR);
        if (fd < 0)
            continue;
        nent = enum_entities(fd, ents, 128);
        for (i = 0; i < (unsigned)nent; i++) {
            if (strncmp(ents[i].name, "vvcam-isp-subdev", 16) == 0) {
                isp = (int)i;
                break;
            }
        }
        if (isp >= 0)
            break;
        close(fd);
        fd = -1;
    }
    if (fd < 0 || isp < 0) {
        fprintf(stderr, "media 拓扑里没有 vvcam-isp-subdev\n");
        if (fd >= 0)
            close(fd);
        return -1;
    }

    pads = calloc(ents[isp].pads ? ents[isp].pads : 1, sizeof(*pads));
    links = calloc(ents[isp].links ? ents[isp].links : 1, sizeof(*links));
    if (!pads || !links) {
        free(pads);
        free(links);
        close(fd);
        return -1;
    }
    {
        struct media_links_enum en = {0};

        en.entity = ents[isp].id;
        en.pads = pads;
        en.links = links;
        if (ioctl(fd, MEDIA_IOC_ENUM_LINKS, &en) < 0) {
            fprintf(stderr, "ENUM_LINKS 失败: %s\n", strerror(errno));
            free(pads);
            free(links);
            close(fd);
            return -1;
        }
    }

    for (i = 0; i < (unsigned)nent; i++) {
        struct media_pad_desc *epads;
        struct media_link_desc *elinks;
        struct media_links_enum en;
        unsigned k;

        if ((int)i == isp || ents[i].links == 0)
            continue;
        epads = calloc(ents[i].pads ? ents[i].pads : 1, sizeof(*epads));
        elinks = calloc(ents[i].links, sizeof(*elinks));
        if (!epads || !elinks) {
            free(epads);
            free(elinks);
            continue;
        }
        memset(&en, 0, sizeof(en));
        en.entity = ents[i].id;
        en.pads = epads;
        en.links = elinks;
        if (ioctl(fd, MEDIA_IOC_ENUM_LINKS, &en) == 0) {
            for (k = 0; k < ents[i].links; k++) {
                struct demo_port *port;
                int slot;

                if (elinks[k].sink.entity != ents[isp].id)
                    continue;
                if ((elinks[k].sink.index % ISP_PORT_PADS) != 0)
                    continue;
                port = find_port_entity(board, ents[i].name);
                slot = elinks[k].sink.index / ISP_PORT_PADS;
                if (port)
                    port->isp_slot = slot;
            }
        }
        free(epads);
        free(elinks);
    }
    for (i = 0; i < ents[isp].links; i++) {
        const struct media_ent *sink = find_ent(ents, nent, links[i].sink.entity);
        const struct v4l_node *node;
        int which;
        int slot;
        int video = -1;
        int p;

        if (!sink || links[i].source.entity != ents[isp].id)
            continue;
        which = links[i].source.index % ISP_PORT_PADS;
        if (which != 1 && which != 2)
            continue;
        slot = links[i].source.index / ISP_PORT_PADS;
        node = find_node(nodes, nnodes, sink->name);
        if (node)
            video = dev_number(node->dev, "video");
        for (p = 0; p < board->nport; p++) {
            if (board->port[p].isp_slot != slot)
                continue;
            if (which == 1)
                board->port[p].mp = video;
            else
                board->port[p].sp1 = video;
        }
    }

    {
        int linked = 0;
        int p;

        for (p = 0; p < board->nport; p++) {
            if (board->port[p].isp_slot >= 0)
                linked++;
        }
        if (!linked) {
            fprintf(stderr, "ISP %s pads=%u links=%u，没有口连上。链路:\n",
                    ents[isp].name, ents[isp].pads, ents[isp].links);
            for (i = 0; i < ents[isp].links && i < 64; i++) {
                const struct media_ent *src = find_ent(ents, nent, links[i].source.entity);
                const struct media_ent *sink = find_ent(ents, nent, links[i].sink.entity);

                fprintf(stderr, "  %s pad %u -> %s pad %u\n",
                        src ? src->name : "?", links[i].source.index,
                        sink ? sink->name : "?", links[i].sink.index);
            }
            fprintf(stderr, "实体:\n");
            for (i = 0; i < (unsigned)nent && i < 40; i++)
                fprintf(stderr, "  %s\n", ents[i].name);
        }
    }

    for (i = 0; i < (unsigned)board->nport; i++) {
        const struct v4l_node *node = find_node(nodes, nnodes, board->port[i].entity);

        if (!node)
            continue;
        if (strncmp(node->dev, "v4l-subdev", 10) == 0)
            snprintf(board->port[i].subdev, sizeof(board->port[i].subdev), "/dev/%s", node->dev);
    }
    {
        const struct v4l_node *node = find_node(nodes, nnodes, ents[isp].name);

        if (node && strncmp(node->dev, "v4l-subdev", 10) == 0)
            snprintf(board->isp_subdev, sizeof(board->isp_subdev), "/dev/%s", node->dev);
    }

    free(pads);
    free(links);
    close(fd);
    return 0;
}

int demo_board_scan(struct demo_board *board)
{
    struct v4l_node nodes[64];
    int nnodes;

    memset(board, 0, sizeof(*board));
    if (parse_proc(board) < 0)
        return -1;
    nnodes = load_sysfs(nodes, 64);
    if (nnodes < 0) {
        fprintf(stderr, "读不到 /sys/class/video4linux: %s\n", strerror(errno));
        return -1;
    }
    if (bind_media(board, nodes, nnodes) < 0)
        return -1;
    return 0;
}

void demo_board_print(const struct demo_board *board)
{
    int i;

    for (i = 0; i < board->nport; i++) {
        const struct demo_port *p = &board->port[i];

        if (p->isp_slot >= 0 && p->mp >= 0) {
            fprintf(stderr,
                    "csi%u %s -> /dev/video%d (isp slot %d) sp1 /dev/video%d\n",
                    p->csi, p->sensor, p->mp, p->isp_slot, p->sp1);
        } else {
            fprintf(stderr, "csi%u %s lanes=%u 没有连到 ISP\n", p->csi, p->sensor, p->lanes);
        }
    }
}

static void list_ports(const struct demo_port *ports, int nport, char *err, size_t errlen)
{
    int i;

    if (!err || errlen == 0)
        return;
    err[0] = '\0';
    for (i = 0; i < nport; i++) {
        char line[128];
        size_t used = strlen(err);

        if (ports[i].isp_slot >= 0) {
            snprintf(line, sizeof(line),
                     "csi%u %s lanes=%u isp slot %d /dev/video%d\n",
                     ports[i].csi, ports[i].sensor, ports[i].lanes,
                     ports[i].isp_slot, ports[i].mp);
        } else {
            snprintf(line, sizeof(line), "csi%u %s lanes=%u\n",
                     ports[i].csi, ports[i].sensor, ports[i].lanes);
        }
        if (used < errlen)
            snprintf(err + used, errlen - used, "%s", line);
    }
}

static int port_usable(const struct demo_port *p)
{
    return strcmp(p->state, "detected") == 0 && p->isp_slot >= 0 && p->mp >= 0;
}

int demo_pick_ports(const struct demo_port *ports, int nport,
                    const struct demo_args *args, int chosen[DEMO_MAX_CAM],
                    char *err, size_t errlen)
{
    int order[DEMO_MAX_PORT];
    int used[DEMO_MAX_PORT] = {0};
    int norder = 0;
    int cam;
    int i;

    for (i = 0; i < nport && norder < DEMO_MAX_PORT; i++) {
        if (!port_usable(&ports[i]))
            continue;
        order[norder++] = i;
    }
    for (i = 1; i < norder; i++) {
        int j = i;
        int id = order[i];

        while (j > 0 && ports[order[j - 1]].isp_slot > ports[id].isp_slot) {
            order[j] = order[j - 1];
            j--;
        }
        order[j] = id;
    }

    for (cam = 0; cam < args->cameras; cam++) {
        unsigned need = (args->lane == 4 && cam > 0) ? 2 : (unsigned)args->lane;
        int found = -1;

        if (args->cam[cam].csi_set) {
            for (i = 0; i < nport; i++) {
                if (ports[i].csi == (unsigned)args->cam[cam].csi) {
                    found = i;
                    break;
                }
            }
            if (found < 0) {
                list_ports(ports, nport, err, errlen);
                fprintf(stderr, "csi%d 不在 /proc/k230-sensor\n%s", args->cam[cam].csi, err ? err : "");
                return -1;
            }
            if (!port_usable(&ports[found])) {
                list_ports(ports, nport, err, errlen);
                fprintf(stderr, "csi%u 没有可用的 ISP 连接\n%s", ports[found].csi, err ? err : "");
                return -1;
            }
            if (ports[found].lanes < need) {
                list_ports(ports, nport, err, errlen);
                fprintf(stderr, "csi%u lanes=%u，这一路需要 lanes=%u\n%s",
                        ports[found].csi, ports[found].lanes, need, err ? err : "");
                return -1;
            }
        } else {
            for (i = 0; i < norder; i++) {
                int id = order[i];

                if (used[id] || ports[id].lanes != need)
                    continue;
                found = id;
                break;
            }
            if (found < 0) {
                for (i = 0; i < norder; i++) {
                    int id = order[i];

                    if (used[id] || ports[id].lanes < need)
                        continue;
                    found = id;
                    break;
                }
            }
            if (found < 0) {
                list_ports(ports, nport, err, errlen);
                fprintf(stderr, "没有足够的 lanes=%u 口，现在有:\n%s", need, err ? err : "");
                return -1;
            }
        }
        if (used[found]) {
            fprintf(stderr, "csi%u 被选了两次\n", ports[found].csi);
            return -1;
        }
        used[found] = 1;
        chosen[cam] = found;
    }
    return 0;
}

static int sensor_ioctl_mode(const char *subdev, struct k230_sensor_mode_info *mode, unsigned long req)
{
    int fd;
    int ret;

    if (!subdev || !subdev[0]) {
        fprintf(stderr, "没有 sensor subdev\n");
        return -1;
    }
    fd = open(subdev, O_RDWR);
    if (fd < 0) {
        fprintf(stderr, "打开 %s 失败: %s\n", subdev, strerror(errno));
        return -1;
    }
    ret = ioctl(fd, req, mode);
    if (ret < 0)
        ret = -errno;
    close(fd);
    return ret;
}

int demo_sensor_first_mode(const char *subdev, unsigned lanes,
                           unsigned *width, unsigned *height, unsigned *fps)
{
    unsigned index;

    for (index = 0; index < 32; index++) {
        struct k230_sensor_mode_info mode;
        int ret;

        memset(&mode, 0, sizeof(mode));
        mode.index = index;
        ret = sensor_ioctl_mode(subdev, &mode, K230_SENSOR_IOC_ENUM_MODE);
        if (ret < 0)
            break;
        if (mode.lanes == lanes && mode.width && mode.height && mode.fps_x1000) {
            *width = mode.width;
            *height = mode.height;
            *fps = mode.fps_x1000 / 1000;
            if (*fps == 0 || mode.fps_x1000 != *fps * 1000) {
                fprintf(stderr, "csi 模式 fps_x1000=%u 不是整数帧率\n", mode.fps_x1000);
                return -1;
            }
            return 0;
        }
    }
    fprintf(stderr, "%s 没有 lanes=%u 的模式\n", subdev, lanes);
    return -1;
}

static unsigned mode_fps(const struct k230_sensor_mode_info *mode)
{
    if (!mode->fps_x1000 || mode->fps_x1000 % 1000)
        return 0;
    return mode->fps_x1000 / 1000;
}

static void note_mode(unsigned want_w, unsigned want_h, unsigned want_fps, unsigned lanes,
                      const struct k230_sensor_mode_info *mode)
{
    unsigned fps = mode_fps(mode);

    if (!fps)
        fprintf(stderr, "没有找到 %ux%u@%u lanes=%u，改用 %ux%u fps_x1000=%u lanes=%u\n",
                want_w, want_h, want_fps, lanes,
                mode->width, mode->height, mode->fps_x1000, mode->lanes);
    else
        fprintf(stderr, "没有找到 %ux%u@%u lanes=%u，改用 %ux%u@%u lanes=%u\n",
                want_w, want_h, want_fps, lanes,
                mode->width, mode->height, fps, mode->lanes);
}

int demo_sensor_resolve_mode(const char *subdev, unsigned lanes,
                             unsigned *width, unsigned *height, unsigned *fps)
{
    struct k230_sensor_mode_info found[32];
    unsigned n = 0;
    unsigned index;
    unsigned i;
    int same = -1;
    unsigned best = ~0u;

    if (!width || !height || !fps)
        return -1;
    for (index = 0; index < 32; index++) {
        struct k230_sensor_mode_info mode;
        int ret;

        memset(&mode, 0, sizeof(mode));
        mode.index = index;
        ret = sensor_ioctl_mode(subdev, &mode, K230_SENSOR_IOC_ENUM_MODE);
        if (ret < 0)
            break;
        if (mode.lanes != lanes || !mode.width || !mode.height || !mode_fps(&mode))
            continue;
        if (n < 32)
            found[n++] = mode;
    }
    if (!n) {
        fprintf(stderr, "%s 没有 lanes=%u 的模式\n", subdev, lanes);
        return -1;
    }
    for (i = 0; i < n; i++) {
        if (found[i].width == *width && found[i].height == *height &&
            mode_fps(&found[i]) == *fps)
            return 0;
    }
    for (i = 0; i < n; i++) {
        unsigned delta;

        if (found[i].width != *width || found[i].height != *height)
            continue;
        delta = mode_fps(&found[i]) > *fps ? mode_fps(&found[i]) - *fps : *fps - mode_fps(&found[i]);
        if (same < 0 || delta < best) {
            same = (int)i;
            best = delta;
        }
    }
    if (same >= 0) {
        note_mode(*width, *height, *fps, lanes, &found[same]);
        *fps = mode_fps(&found[same]);
        return 0;
    }
    note_mode(*width, *height, *fps, lanes, &found[0]);
    *width = found[0].width;
    *height = found[0].height;
    *fps = mode_fps(&found[0]);
    return 0;
}

int demo_sensor_check_mode(const char *subdev, unsigned width, unsigned height,
                           unsigned fps, unsigned lanes)
{
    struct k230_sensor_mode_info mode;
    int ret;

    memset(&mode, 0, sizeof(mode));
    ret = sensor_ioctl_mode(subdev, &mode, K230_SENSOR_IOC_G_MODE);
    if (ret < 0) {
        fprintf(stderr, "K230_SENSOR_IOC_G_MODE 失败: %s\n", strerror(-ret));
        return -1;
    }
    fprintf(stderr, "模式读回 %ux%u fps_x1000=%u lanes=%u\n",
            mode.width, mode.height, mode.fps_x1000, mode.lanes);
    if (mode.lanes != lanes) {
        fprintf(stderr, "和请求 %ux%u@%u lanes=%u 不一致，停止\n",
                width, height, fps, lanes);
        return -1;
    }
    if (mode.width != width || mode.height != height ||
        mode.fps_x1000 != fps * 1000) {
        unsigned got_fps = mode.fps_x1000 / 1000;

        if (got_fps == 0 || mode.fps_x1000 != got_fps * 1000)
            fprintf(stderr, "没有找到 %ux%u@%u lanes=%u，改用 %ux%u fps_x1000=%u lanes=%u\n",
                    width, height, fps, lanes,
                    mode.width, mode.height, mode.fps_x1000, mode.lanes);
        else
            fprintf(stderr, "没有找到 %ux%u@%u lanes=%u，改用 %ux%u@%u lanes=%u\n",
                    width, height, fps, lanes,
                    mode.width, mode.height, got_fps, mode.lanes);
    }
    return 0;
}
