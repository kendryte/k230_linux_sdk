#include "params.h"

#include <getopt.h>
#include <stdio.h>

static const struct demo_opt_def opts[] = {
    {"lane", required_argument, DEMO_OPT_LANE},
    {"c", required_argument, 'c'},
    {"sw", required_argument, DEMO_OPT_SW},
    {"sh", required_argument, DEMO_OPT_SH},
    {"sf", required_argument, DEMO_OPT_SF},
    {"s1w", required_argument, DEMO_OPT_S1W},
    {"s1h", required_argument, DEMO_OPT_S1H},
    {"s1f", required_argument, DEMO_OPT_S1F},
    {"w", required_argument, 'w'},
    {"h", required_argument, 'h'},
    {"x", required_argument, 'x'},
    {"y", required_argument, 'y'},
    {"l", required_argument, 'l'},
    {"n", required_argument, 'n'},
    {"scene", required_argument, DEMO_OPT_SCENE},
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
        "用法: %s -scene <json> [-lane 2|4] [-c <csi>] [-sw <宽> -sh <高>] [-w <宽> -h <高>]\n"
        "  -lane 2|4     主路模式档，默认 2。整个进程一个值\n"
        "  -c 0|1|2      物理 CSI。不写则按 ISP 槽位顺序挑口，lane 够用即可，优先正好相等\n"
        "  -sw -sh [-sf]  sensor 宽和高。帧率不写则是 30\n"
        "  -w -h         ISP 输出，也是画面大小。不写则用屏幕大小\n"
        "  -x -y         画面左上角。不写则是 0 0\n"
        "  -l 1|2|3      video layer，默认 3\n"
        "  -n <个数>     buffer 个数，默认 4\n"
        "  -scene <json>  scene 列表。每一项只有 name、calib_dir、mode\n"
        "  --ae 0|1      自动曝光，默认 1。--exp 和 --again 必须同时 --ae 0\n"
        "  --exp <微秒>  手动曝光\n"
        "  --again <毫倍>  模拟增益，1000 表示 1.0 倍\n"
        "  --hflip 0|1   水平镜像，默认 0\n"
        "  --vflip 0|1   垂直翻转，默认 0\n"
        "JSON 只改 ISP 的 calib 路径和 scene mode，不开关子模块。\n"
        "预览格式固定 NV12。1 到 9 切 scene，g 读回，d 抓当前画面，q 退出。\n",
        argv0 ? argv0 : "demo-v4l2-scene");
}

void demo_v4l2_scene_spec(struct demo_args_spec *spec)
{
    spec->cameras = 1;
    spec->opts = opts;
    spec->nopts = (int)(sizeof(opts) / sizeof(opts[0]));
    spec->usage = usage;
}
