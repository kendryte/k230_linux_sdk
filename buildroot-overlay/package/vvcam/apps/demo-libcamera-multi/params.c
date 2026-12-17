#include "params.h"

#include <getopt.h>
#include <stdio.h>

static const struct demo_opt_def opts[] = {
    {"lane", required_argument, DEMO_OPT_LANE},
    {"c", required_argument, 'c'},
    {"s1w", required_argument, DEMO_OPT_S1W},
    {"s1h", required_argument, DEMO_OPT_S1H},
    {"s1f", required_argument, DEMO_OPT_S1F},
    {"s2w", required_argument, DEMO_OPT_S2W},
    {"s2h", required_argument, DEMO_OPT_S2H},
    {"s2f", required_argument, DEMO_OPT_S2F},
    {"s3w", required_argument, DEMO_OPT_S3W},
    {"s3h", required_argument, DEMO_OPT_S3H},
    {"s3f", required_argument, DEMO_OPT_S3F},
    {"w1", required_argument, DEMO_OPT_W1},
    {"h1", required_argument, DEMO_OPT_H1},
    {"x1", required_argument, DEMO_OPT_X1},
    {"y1", required_argument, DEMO_OPT_Y1},
    {"l1", required_argument, DEMO_OPT_L1},
    {"w2", required_argument, DEMO_OPT_W2},
    {"h2", required_argument, DEMO_OPT_H2},
    {"x2", required_argument, DEMO_OPT_X2},
    {"y2", required_argument, DEMO_OPT_Y2},
    {"l2", required_argument, DEMO_OPT_L2},
    {"w3", required_argument, DEMO_OPT_W3},
    {"h3", required_argument, DEMO_OPT_H3},
    {"x3", required_argument, DEMO_OPT_X3},
    {"y3", required_argument, DEMO_OPT_Y3},
    {"l3", required_argument, DEMO_OPT_L3},
    {"n", required_argument, 'n'},
    {"ae", required_argument, DEMO_OPT_AE},
    {"exp", required_argument, DEMO_OPT_EXP},
    {"again", required_argument, DEMO_OPT_AGAIN},
    {"hflip", required_argument, DEMO_OPT_HFLIP},
    {"vflip", required_argument, DEMO_OPT_VFLIP},
    {"help", no_argument, DEMO_OPT_HELP},
};

static void usage(const char *argv0)
{
    fprintf(stderr,
        "用法: %s [-lane 2|4] [-c <csi> -c <csi> -c <csi>] [-wN -hN -xN -yN -lN]\n"
        "  -lane 2|4     主路模式档，默认 2。整个进程一个值。-lane 4 口不够 3 个就退出\n"
        "  -c 0|1|2      这一路的物理 CSI。写三次，按顺序给三路\n"
        "  -sNw -sNh [-sNf]  第 N 路的 sensor 宽和高，N 是 1、2、3。帧率不写则是 30\n"
        "  -wN -hN       第 N 路的 ISP 输出。不写则按屏幕宽度三等分、高度用满\n"
        "  -xN -yN       第 N 路的左上角。不写则从左到右并排\n"
        "  -lN 1|2|3     第 N 路的 video layer。不写时第 1 路用 3，第 2 路用 2，第 3 路用 1\n"
        "  -n <个数>     buffer 个数，默认 4\n"
        "  --ae 0|1      这一路自动曝光，默认 1。--exp 和 --again 必须同时 --ae 0\n"
        "  --exp <微秒>  手动曝光\n"
        "  --again <毫倍>  模拟增益，1000 表示 1.0 倍\n"
        "  --hflip 0|1   这一路水平镜像，默认 0\n"
        "  --vflip 0|1   这一路垂直翻转，默认 0\n"
        "通过 libcamera 预览，格式固定 NV12。某一路开流失败就全部停下。按 d 抓第 1 路画面，按 q 退出。\n",
        argv0 ? argv0 : "demo-libcamera-multi");
}

void demo_libcamera_multi_spec(struct demo_args_spec *spec)
{
    spec->cameras = 3;
    spec->opts = opts;
    spec->nopts = (int)(sizeof(opts) / sizeof(opts[0]));
    spec->usage = usage;
}
