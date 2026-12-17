#include "args.h"

#include <errno.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void die(const char *msg)
{
    fprintf(stderr, "%s\n", msg);
}

static int parse_u(const char *text, unsigned *out, unsigned min, unsigned max)
{
    char *end = NULL;
    unsigned long value;

    if (!text || !*text)
        return -1;
    errno = 0;
    value = strtoul(text, &end, 10);
    if (errno || end == text || *end || value < min || value > max)
        return -1;
    *out = (unsigned)value;
    return 0;
}

static void show_usage(const struct demo_args_spec *spec, const char *argv0)
{
    if (spec && spec->usage)
        spec->usage(argv0);
}

static int sensor_field(int opt, int cameras, int *cam, int *which)
{
    int index;
    int field;

    if (opt >= DEMO_OPT_SW && opt <= DEMO_OPT_SF) {
        if (cameras != 1) {
            die("多摄请用 -s1w -s1h -s1f，-sw 只给单摄");
            return -1;
        }
        *cam = 0;
        *which = opt - DEMO_OPT_SW;
        return 0;
    }
    if (opt < DEMO_OPT_S1W || opt > DEMO_OPT_S3F)
        return 1;
    index = (opt - DEMO_OPT_S1W) / 3;
    field = (opt - DEMO_OPT_S1W) % 3;
    if (index >= cameras) {
        fprintf(stderr, "这个程序只有 %d 路，不能写 -s%d*\n", cameras, index + 1);
        return -1;
    }
    *cam = index;
    *which = field;
    return 0;
}

/* which: 0 w, 1 h, 2 x, 3 y, 4 l. Numbered flags do not move the -c cursor. */
static int output_field(int opt, int cameras, int *cam, int *which)
{
    static const char *tag[] = {"w", "h", "x", "y", "l"};
    int index;
    int field;

    if (opt < DEMO_OPT_W1 || opt > DEMO_OPT_L3)
        return 1;
    index = (opt - DEMO_OPT_W1) / 5;
    field = (opt - DEMO_OPT_W1) % 5;
    if (index >= cameras) {
        fprintf(stderr, "这个程序只有 %d 路，不能写 -%s%d\n", cameras, tag[field], index + 1);
        return -1;
    }
    *cam = index;
    *which = field;
    return 0;
}

static int finish(const struct demo_args_spec *spec, struct demo_args *out,
                  int global_wh, unsigned gw, unsigned gh, const unsigned mask[DEMO_MAX_CAM])
{
    int i;
    int seen_layer[4] = {0};

    out->cameras = spec->cameras;
    if (out->buffers == 0)
        out->buffers = 4;
    if (out->lane == 0)
        out->lane = 2;

    for (i = 0; i < spec->cameras; i++) {
        struct demo_cam *cam = &out->cam[i];

        if (mask[i] != 0 && (mask[i] & 3) != 3) {
            fprintf(stderr, "第 %d 路的 sensor 宽和高要一起写\n", i + 1);
            return -1;
        }
        if ((mask[i] & 3) == 3) {
            cam->sensor_set = 1;
            if (!(mask[i] & 4))
                cam->sf = 30;
        }
        if (!cam->sensor_set) {
            if (out->lane == 2 || i > 0) {
                cam->sw = 1920;
                cam->sh = 1080;
                cam->sf = 30;
                cam->sensor_set = 1;
            }
        }
        if (!cam->wh_set && global_wh) {
            cam->w = gw;
            cam->h = gh;
            cam->wh_set = 1;
        }
        if (!cam->layer)
            cam->layer = 3 - i;
        if (cam->layer < 1 || cam->layer > 3) {
            die("-l 只接受 1、2、3");
            return -1;
        }
        if (seen_layer[cam->layer]) {
            fprintf(stderr, "两路 -l 都是 %d\n", cam->layer);
            return -1;
        }
        seen_layer[cam->layer] = 1;
        if (cam->ae != 0 && cam->ae != 1) {
            die("--ae 只接受 0 或 1");
            return -1;
        }
        if ((cam->exp_us || cam->again_milli) && cam->ae != 0) {
            die("--exp 和 --again 必须同时 --ae 0");
            return -1;
        }
        if (cam->csi_set && (cam->csi < 0 || cam->csi > 2)) {
            die("-c 只接受 0、1、2");
            return -1;
        }
        if (!cam->csi_set)
            cam->csi = -1;
    }
    return 0;
}

int demo_args_parse(int argc, char **argv, const struct demo_args_spec *spec, struct demo_args *out)
{
    struct option opts[DEMO_OPT_MAX + 1];
    unsigned mask[DEMO_MAX_CAM] = {0};
    unsigned omask[DEMO_MAX_CAM] = {0};
    unsigned gw = 0;
    unsigned gh = 0;
    int global_w = 0;
    int global_h = 0;
    int cur = -1;
    int ch;
    int i;

    if (!spec || spec->cameras < 1 || spec->cameras > DEMO_MAX_CAM || !out ||
        !spec->opts || spec->nopts < 1 || spec->nopts > DEMO_OPT_MAX) {
        die("内部错误: demo 路数");
        return -1;
    }
    memset(opts, 0, sizeof(opts));
    for (i = 0; i < spec->nopts; i++) {
        opts[i].name = spec->opts[i].name;
        opts[i].has_arg = spec->opts[i].has_arg;
        opts[i].val = spec->opts[i].id;
    }
    memset(out, 0, sizeof(*out));
    for (i = 0; i < DEMO_MAX_CAM; i++) {
        out->cam[i].csi = -1;
        out->cam[i].ae = 1;
    }
    out->awb = 1;
    out->dnr3 = 1;
    snprintf(out->cfg, sizeof(out->cfg), "/etc/vvcam");
    snprintf(out->format, sizeof(out->format), "nv12");

    optind = 0;
    opterr = 0;
    while ((ch = getopt_long_only(argc, argv, "", opts, NULL)) != -1) {
        unsigned value = 0;
        int cam = cur;
        int field = 0;
        int sensor_opt;

        sensor_opt = sensor_field(ch, spec->cameras, &cam, &field);
        if (sensor_opt < 0)
            return -1;
        if (sensor_opt == 0) {
            cur = cam;
            if (parse_u(optarg, &value, 1, 100000) < 0) {
                fprintf(stderr, "无效的 sensor 参数 %s\n", optarg ? optarg : "");
                return -1;
            }
            if (field == 0)
                out->cam[cam].sw = value;
            else if (field == 1)
                out->cam[cam].sh = value;
            else
                out->cam[cam].sf = value;
            mask[cam] |= 1u << field;
            continue;
        }
        sensor_opt = output_field(ch, spec->cameras, &cam, &field);
        if (sensor_opt < 0)
            return -1;
        if (sensor_opt == 0) {
            if (field == 4) {
                if (parse_u(optarg, &value, 1, 3) < 0) {
                    die("-lN 只接受 1、2、3");
                    return -1;
                }
                out->cam[cam].layer = (int)value;
            } else if (field <= 1) {
                if (parse_u(optarg, &value, 1, 10000) < 0) {
                    die("-wN 和 -hN 要是正整数");
                    return -1;
                }
                if (field == 0)
                    out->cam[cam].w = value;
                else
                    out->cam[cam].h = value;
                omask[cam] |= 1u << field;
            } else {
                if (parse_u(optarg, &value, 0, 10000) < 0) {
                    die("-xN 和 -yN 无效");
                    return -1;
                }
                if (field == 2) {
                    out->cam[cam].x = value;
                    out->cam[cam].x_set = 1;
                } else {
                    out->cam[cam].y = value;
                }
            }
            continue;
        }

        switch (ch) {
        case DEMO_OPT_HELP:
            show_usage(spec, argv[0]);
            return -1;
        case DEMO_OPT_LANE:
            if (parse_u(optarg, &value, 2, 4) < 0 || (value != 2 && value != 4)) {
                die("-lane 只接受 2 或 4");
                return -1;
            }
            out->lane = (int)value;
            break;
        case 'c':
            if (parse_u(optarg, &value, 0, 2) < 0) {
                die("-c 只接受 0、1、2");
                return -1;
            }
            if (cur >= 0 && out->cam[cur].csi_set)
                cur++;
            else if (cur < 0)
                cur = 0;
            if (cur >= spec->cameras) {
                die("-c 的个数超过了这个程序的路数");
                return -1;
            }
            out->cam[cur].csi = (int)value;
            out->cam[cur].csi_set = 1;
            break;
        case 'w':
        case 'h':
            if (parse_u(optarg, &value, 1, 10000) < 0) {
                die("-w 和 -h 要是正整数");
                return -1;
            }
            if (cur < 0) {
                if (ch == 'w') {
                    gw = value;
                    global_w = 1;
                } else {
                    gh = value;
                    global_h = 1;
                }
            } else if (ch == 'w') {
                out->cam[cur].w = value;
                out->cam[cur].wh_set = 1;
            } else {
                out->cam[cur].h = value;
                out->cam[cur].wh_set = 1;
            }
            break;
        case 'x':
        case 'y':
        case 'l':
        case DEMO_OPT_AE:
        case DEMO_OPT_EXP:
        case DEMO_OPT_AGAIN:
        case DEMO_OPT_HFLIP:
        case DEMO_OPT_VFLIP:
            if (cur < 0) {
                if (spec->cameras == 1)
                    cur = 0;
                else {
                    die("多摄的 -l、-x、-y、--ae 要写在 -c 或 -sNw 后面");
                    return -1;
                }
            }
            if (ch == 'l') {
                if (parse_u(optarg, &value, 1, 3) < 0) {
                    die("-l 只接受 1、2、3");
                    return -1;
                }
                out->cam[cur].layer = (int)value;
                break;
            }
            if (ch == 'x' || ch == 'y') {
                if (parse_u(optarg, &value, 0, 10000) < 0) {
                    die("-x 和 -y 无效");
                    return -1;
                }
                if (ch == 'x') {
                    out->cam[cur].x = value;
                    out->cam[cur].x_set = 1;
                } else {
                    out->cam[cur].y = value;
                }
                break;
            }
            if (ch == DEMO_OPT_HFLIP || ch == DEMO_OPT_VFLIP) {
                if (parse_u(optarg, &value, 0, 1) < 0) {
                    die("--hflip 和 --vflip 只接受 0 或 1");
                    return -1;
                }
                if (ch == DEMO_OPT_HFLIP)
                    out->cam[cur].hflip = (int)value;
                else
                    out->cam[cur].vflip = (int)value;
                break;
            }
            if (ch == DEMO_OPT_AE) {
                if (parse_u(optarg, &value, 0, 1) < 0) {
                    die("--ae 只接受 0 或 1");
                    return -1;
                }
                out->cam[cur].ae = (int)value;
                break;
            }
            if (parse_u(optarg, &value, 1, 100000000) < 0) {
                die("--exp 和 --again 要是正整数");
                return -1;
            }
            if (ch == DEMO_OPT_EXP)
                out->cam[cur].exp_us = (int)value;
            else
                out->cam[cur].again_milli = (int)value;
            break;
        case 's':
            out->no_display = 1;
            break;
        case 'n':
            if (parse_u(optarg, &value, 2, 32) < 0) {
                die("-n 要在 2 到 32 之间");
                return -1;
            }
            out->buffers = (int)value;
            break;
        case 'r':
        case 'f':
        case DEMO_OPT_AWB:
        case DEMO_OPT_3DNR:
        case DEMO_OPT_MIRROR:
        case DEMO_OPT_FLIP:
        case DEMO_OPT_CFG:
        case DEMO_OPT_SCENE:
        case DEMO_OPT_MODE:
        case DEMO_OPT_STYPE:
        case DEMO_OPT_DUMP:
            if (ch == 'r') {
                if (parse_u(optarg, &value, 0, 270) < 0 ||
                    (value != 0 && value != 90 && value != 180 && value != 270)) {
                    die("-r 只接受 0、90、180、270");
                    return -1;
                }
                out->rotation = (int)value;
                break;
            }
            if (ch == 'f') {
                if (strcmp(optarg, "nv12") && strcmp(optarg, "nv16") &&
                    strcmp(optarg, "bgr24") && strcmp(optarg, "bg3p") &&
                    strcmp(optarg, "raw")) {
                    die("-f 只接受 nv12、nv16、bgr24、bg3p、raw");
                    return -1;
                }
                snprintf(out->format, sizeof(out->format), "%s", optarg);
                break;
            }
            if (ch == DEMO_OPT_CFG || ch == DEMO_OPT_SCENE) {
                char *dest = ch == DEMO_OPT_CFG ? out->cfg : out->scene;

                if (!optarg || strlen(optarg) >= 256) {
                    die(ch == DEMO_OPT_CFG ? "-cfg 路径太长" : "-scene 路径太长");
                    return -1;
                }
                snprintf(dest, 256, "%s", optarg);
                break;
            }
            if (ch == DEMO_OPT_MODE) {
                if (parse_u(optarg, &value, 0, 1000) < 0) {
                    die("-mode 无效");
                    return -1;
                }
                out->mode = value;
                break;
            }
            if (ch == DEMO_OPT_STYPE) {
                if (parse_u(optarg, &value, 0, 1023) < 0) {
                    die("-stype 无效");
                    return -1;
                }
                out->stype = value;
                out->stype_set = 1;
                break;
            }
            if (ch == DEMO_OPT_DUMP) {
                if (parse_u(optarg, &value, 1, 1000) < 0) {
                    die("-dump 要是正整数");
                    return -1;
                }
                out->dump_count = (int)value;
                break;
            }
            if (parse_u(optarg, &value, 0, 1) < 0) {
                die("这个开关只接受 0 或 1");
                return -1;
            }
            if (ch == DEMO_OPT_AWB)
                out->awb = (int)value;
            else if (ch == DEMO_OPT_3DNR)
                out->dnr3 = (int)value;
            else if (ch == DEMO_OPT_MIRROR)
                out->mirror = (int)value;
            else
                out->flip = (int)value;
            break;
        default:
            show_usage(spec, argv[0]);
            return -1;
        }
    }
    if (optind < argc) {
        fprintf(stderr, "无法识别的参数 %s\n", argv[optind]);
        show_usage(spec, argv[0]);
        return -1;
    }
    if (global_w != global_h) {
        die("-w 和 -h 要一起写");
        return -1;
    }
    for (i = 0; i < spec->cameras; i++) {
        if ((omask[i] & 3) && (omask[i] & 3) != 3) {
            fprintf(stderr, "第 %d 路的 -w%d 和 -h%d 要一起写\n", i + 1, i + 1, i + 1);
            return -1;
        }
        if ((omask[i] & 3) == 3)
            out->cam[i].wh_set = 1;
        if (out->cam[i].wh_set && (out->cam[i].w == 0 || out->cam[i].h == 0)) {
            die("每一路的 -w 和 -h 要一起写");
            return -1;
        }
    }
    return finish(spec, out, global_w, gw, gh, mask);
}
