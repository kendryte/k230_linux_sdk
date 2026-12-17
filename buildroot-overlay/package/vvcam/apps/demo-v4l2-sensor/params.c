#include "params.h"

#include <getopt.h>
#include <stdio.h>

static const struct demo_opt_def sensor_opts[] = {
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
    {"ae", required_argument, DEMO_OPT_AE},
    {"exp", required_argument, DEMO_OPT_EXP},
    {"again", required_argument, DEMO_OPT_AGAIN},
    {"r", required_argument, 'r'},
    {"f", required_argument, 'f'},
    {"s", no_argument, 's'},
    {"dump", required_argument, DEMO_OPT_DUMP},
    {"awb", required_argument, DEMO_OPT_AWB},
    {"3dnr", required_argument, DEMO_OPT_3DNR},
    {"mirror", required_argument, DEMO_OPT_MIRROR},
    {"flip", required_argument, DEMO_OPT_FLIP},
    {"cfg", required_argument, DEMO_OPT_CFG},
    {"mode", required_argument, DEMO_OPT_MODE},
    {"stype", required_argument, DEMO_OPT_STYPE},
    {"help", no_argument, DEMO_OPT_HELP},
};

static void usage(const char *argv0)
{
    fprintf(stderr,
        "用法: %s [-lane 2|4] [-c <csi>] [-w <宽> -h <高>] [-s] [-l 1|2|3]\n"
        "  -lane 2|4     主路模式档，默认 2。整个进程一个值\n"
        "  -c 0|1|2      这一路的物理 CSI。不写则按 ISP 槽位顺序挑口，lane 够用即可，优先正好相等\n"
        "  -sw -sh [-sf]  sensor 宽和高。帧率不写则是 30\n"
        "  -w -h         这一路的 ISP 输出，也是画面大小\n"
        "  -s            不接屏幕。帧仍从视频节点取出，按 d 或 -dump 写到当前目录\n"
        "  -x -y         画面左上角，默认 0 0\n"
        "  -l 1|2|3      video layer。不写时第 1 路用 3\n"
        "  -n <个数>     buffer 个数，默认 4\n"
        "  --ae 0|1      自动曝光，默认 1。--exp 和 --again 必须同时 --ae 0\n"
        "  --exp <微秒>  手动曝光\n"
        "  --again <毫倍>  模拟增益，1000 表示 1.0 倍\n"
        "  -r 0|90|180|270  显示旋转\n"
        "  -f nv12|nv16|bgr24|bg3p|raw  SP1 的 dump 格式，默认 nv12\n"
        "  -dump <n>     抓 n 帧后退出。不写则一直预览，按 d 抓一帧\n"
        "  -awb 0|1      自动白平衡，默认 1\n"
        "  -3dnr 0|1     3DNR，默认 1。-f raw 时强制为 0\n"
        "  -mirror 0|1   水平镜像，默认 0\n"
        "  -flip 0|1     垂直翻转，默认 0\n"
        "  -cfg <目录>   标定目录，默认 /etc/vvcam\n"
        "  -mode <n>     scene mode，默认 0\n"
        "  -stype <类型> 按 /proc/k230-sensor 的类型号选模式，例如 27\n",
        argv0 ? argv0 : "demo-v4l2-sensor");
}

void demo_v4l2_sensor_spec(struct demo_args_spec *spec)
{
    spec->cameras = 1;
    spec->opts = sensor_opts;
    spec->nopts = (int)(sizeof(sensor_opts) / sizeof(sensor_opts[0]));
    spec->usage = usage;
}
