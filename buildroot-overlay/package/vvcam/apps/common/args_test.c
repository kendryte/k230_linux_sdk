#include "args.h"
#include "params.h"
#include "topology.h"

#include <getopt.h>
#include <stdio.h>
#include <string.h>

static int failures;

static void expect(int cond, const char *name)
{
    if (cond)
        return;
    fprintf(stderr, "FAIL %s\n", name);
    failures++;
}

static void quiet_usage(const char *argv0)
{
    (void)argv0;
}

static const struct demo_opt_def preview_opts[] = {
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
    {"scene", required_argument, DEMO_OPT_SCENE},
};

static int parse_with(const struct demo_args_spec *spec, char **argv, struct demo_args *out)
{
    int argc = 0;

    while (argv[argc])
        argc++;
    return demo_args_parse(argc, argv, spec, out);
}

static int parse_sensor(char **argv, struct demo_args *out)
{
    struct demo_args_spec spec;

    demo_v4l2_sensor_spec(&spec);
    spec.usage = quiet_usage;
    return parse_with(&spec, argv, out);
}

static int parse_preview(int cameras, char **argv, struct demo_args *out)
{
    struct demo_args_spec spec = {
        .cameras = cameras,
        .opts = preview_opts,
        .nopts = (int)(sizeof(preview_opts) / sizeof(preview_opts[0])),
        .usage = quiet_usage,
    };

    return parse_with(&spec, argv, out);
}

static void test_parser(void)
{
    struct demo_args a, b;
    char *sw[] = {"demo", "-sw", "1920", "-sh", "1080", "-sf", "30", NULL};
    char *s1[] = {"demo", "-s1w", "1920", "-s1h", "1080", "-s1f", "30", NULL};
    char *s3[] = {"demo", "-s3w", "1920", "-s3h", "1080", "-s3f", "30", NULL};
    char *s2single[] = {"demo", "-s2w", "1920", "-s2h", "1080", "-s2f", "30", NULL};
    char *exp[] = {"demo", "--exp", "10000", NULL};
    char *manual[] = {"demo", "--ae", "0", "--exp", "10000", "--again", "2000", NULL};
    char *lane3[] = {"demo", "-lane", "3", NULL};
    char *lane4[] = {"demo", "-lane", "4", NULL};
    char *layer4[] = {"demo", "-l", "4", NULL};
    char *layer2[] = {"demo", "-l", "2", NULL};
    char *same[] = {"demo", "-c", "0", "-l1", "1", "-c", "1", "-l2", "1", NULL};
    char *layers[] = {"demo", "-c", "0", "-l1", "3", "-c", "2", "-l2", "2", NULL};
    char *tile[] = {"demo", "-w1", "240", "-h1", "800", "-x1", "10", "-y1", "20", NULL};
    char *half[] = {"demo", "-w1", "240", NULL};
    char *w3[] = {"demo", "-w3", "160", "-h3", "800", NULL};
    char *flip[] = {"demo", "-flip", "1", "-f", "nv16", "-3dnr", "0", NULL};
    char *partial[] = {"demo", "-sw", "1920", NULL};
    char *wh[] = {"demo", "-sw", "1280", "-sh", "720", NULL};
    char *only_fps[] = {"demo", "-sf", "30", NULL};
    char *scene[] = {"demo", "-scene", "/etc/vvcam/scene.json", NULL};

    expect(parse_sensor(sw, &a) == 0, "parse -sw");
    expect(parse_sensor(s1, &b) == 0, "parse -s1w");
    expect(a.cam[0].sw == b.cam[0].sw && a.cam[0].sh == b.cam[0].sh && a.cam[0].sf == b.cam[0].sf,
           "-sw equals -s1w");
    expect(a.cam[0].sw == 1920 && a.cam[0].sf == 30, "sensor size");
    expect(parse_preview(2, s3, &a) != 0, "dual rejects camera 3");
    expect(parse_sensor(s2single, &a) != 0, "single rejects -s2");
    expect(parse_sensor(exp, &a) != 0, "--exp with ae 1 fails");
    expect(parse_sensor(manual, &a) == 0, "manual ae");
    expect(a.cam[0].ae == 0 && a.cam[0].exp_us == 10000 && a.cam[0].again_milli == 2000, "manual values");
    expect(parse_sensor(lane3, &a) != 0, "lane 3 rejected");
    expect(parse_sensor(lane4, &a) == 0 && a.lane == 4 && !a.cam[0].sensor_set, "lane 4 leaves size open");
    expect(parse_sensor(layer4, &a) != 0, "layer 4 rejected");
    expect(parse_sensor(layer2, &a) == 0 && a.cam[0].layer == 2, "layer 2");
    expect(parse_preview(2, same, &a) != 0, "duplicate layer rejected");
    expect(parse_preview(2, layers, &a) == 0 && a.cam[0].csi == 0 && a.cam[1].csi == 2, "two csi");
    expect(a.cam[0].layer == 3 && a.cam[1].layer == 2, "two layers");
    expect(parse_preview(2, tile, &a) == 0 && a.cam[0].w == 240 && a.cam[0].h == 800 &&
               a.cam[0].x == 10 && a.cam[0].y == 20 && a.cam[0].x_set && !a.cam[1].wh_set,
           "numbered output is per camera");
    expect(parse_preview(2, half, &a) != 0, "w1 without h1 rejected");
    expect(parse_preview(2, w3, &a) != 0, "dual rejects camera 3 output");
    expect(parse_sensor(flip, &a) == 0 && a.flip == 1 && strcmp(a.format, "nv16") == 0 && a.dnr3 == 0,
           "-flip is not -f");
    expect(parse_sensor(partial, &a) != 0, "width without height rejected");
    expect(parse_sensor(only_fps, &a) != 0, "fps without size rejected");
    expect(parse_sensor(wh, &a) == 0 && a.cam[0].sw == 1280 && a.cam[0].sh == 720 && a.cam[0].sf == 30,
           "width and height default fps to 30");
    expect(parse_preview(1, scene, &a) == 0 && strcmp(a.scene, "/etc/vvcam/scene.json") == 0, "scene path");
    expect(parse_sensor((char *[]){"demo", "-s", "-stype", "27", NULL}, &a) == 0 &&
               a.no_display && a.stype_set && a.stype == 27, "-s disables display");
    expect(parse_sensor((char *[]){"demo", NULL}, &a) == 0 && !a.no_display, "display stays on");
    expect(parse_sensor((char *[]){"demo", "-stype", "27", NULL}, &a) == 0 &&
               a.stype_set && a.stype == 27, "stype 27");
    expect(parse_sensor((char *[]){"demo", "-stype", "-1", NULL}, &a) != 0, "stype negative");
    expect(parse_sensor((char *[]){"demo", NULL}, &a) == 0 && a.lane == 2 && a.cam[0].sw == 1920 &&
               a.cam[0].layer == 3 && a.cam[0].csi == -1,
           "defaults");
    expect(parse_sensor((char *[]){"demo", "--hflip", "1", NULL}, &a) != 0,
           "sensor demo has no --hflip");
}

static void fill(struct demo_port *p, unsigned csi, unsigned lanes, int slot)
{
    memset(p, 0, sizeof(*p));
    p->csi = csi;
    p->lanes = lanes;
    p->isp_slot = slot;
    p->mp = slot * 3 + 1;
    p->sp1 = p->mp + 1;
    snprintf(p->state, sizeof(p->state), "detected");
    snprintf(p->sensor, sizeof(p->sensor), "cam");
}

static void test_pick(void)
{
    struct demo_port studio[3];
    struct demo_port wide[2];
    struct demo_args args;
    int chosen[DEMO_MAX_CAM];
    char err[512];

    fill(&studio[0], 0, 2, 1);
    fill(&studio[1], 1, 2, 2);
    fill(&studio[2], 2, 2, 0);
    memset(&args, 0, sizeof(args));
    args.lane = 2;
    args.cameras = 1;
    args.cam[0].csi = -1;
    expect(demo_pick_ports(studio, 3, &args, chosen, err, sizeof(err)) == 0 &&
               studio[chosen[0]].csi == 2,
           "default single is first isp slot");
    args.cameras = 2;
    expect(demo_pick_ports(studio, 3, &args, chosen, err, sizeof(err)) == 0 &&
               studio[chosen[0]].csi == 2 && studio[chosen[1]].csi == 0,
           "default dual is slot order");
    args.cameras = 3;
    expect(demo_pick_ports(studio, 3, &args, chosen, err, sizeof(err)) == 0 &&
               studio[chosen[2]].csi == 1,
           "default triple");
    args.cameras = 1;
    args.lane = 4;
    expect(demo_pick_ports(studio, 3, &args, chosen, err, sizeof(err)) != 0,
           "lane 4 without a 4-lane port exits");

    fill(&wide[0], 0, 4, 1);
    fill(&wide[1], 2, 2, 0);
    args.cameras = 1;
    args.cam[0].csi_set = 0;
    expect(demo_pick_ports(wide, 2, &args, chosen, err, sizeof(err)) == 0 &&
               wide[chosen[0]].csi == 0,
           "lane 4 primary is the lanes=4 port");
    args.cam[0].csi_set = 1;
    args.cam[0].csi = 2;
    expect(demo_pick_ports(wide, 2, &args, chosen, err, sizeof(err)) != 0,
           "lane 4 rejects a csi that is not the 4-lane port");
    args.cam[0].csi_set = 0;
    args.cameras = 2;
    expect(demo_pick_ports(wide, 2, &args, chosen, err, sizeof(err)) == 0 &&
               wide[chosen[0]].csi == 0 && wide[chosen[1]].csi == 2,
           "lane 4 dual is 4-lane then 2-lane");
    args.cameras = 3;
    expect(demo_pick_ports(wide, 2, &args, chosen, err, sizeof(err)) != 0,
           "lane 4 triple exits");
    args.lane = 2;
    args.cameras = 1;
    expect(demo_pick_ports(wide, 2, &args, chosen, err, sizeof(err)) == 0 &&
               wide[chosen[0]].csi == 2,
           "lane 2 on a 4-lane tree still picks the 2-lane port");

    fill(&wide[0], 0, 4, 0);
    args.lane = 2;
    args.cameras = 1;
    args.cam[0].csi_set = 1;
    args.cam[0].csi = 0;
    expect(demo_pick_ports(wide, 1, &args, chosen, err, sizeof(err)) == 0 &&
               wide[chosen[0]].csi == 0,
           "lane 2 runs on the 4-lane port when csi is set");
    args.cam[0].csi_set = 0;
    expect(demo_pick_ports(wide, 1, &args, chosen, err, sizeof(err)) == 0 &&
               wide[chosen[0]].csi == 0,
           "lane 2 uses the only 4-lane port");
    args.lane = 4;
    args.cam[0].csi_set = 1;
    args.cam[0].csi = 0;
    expect(demo_pick_ports(wide, 1, &args, chosen, err, sizeof(err)) == 0 &&
               wide[chosen[0]].csi == 0,
           "lane 4 still runs on the 4-lane port");
}

int main(void)
{
    test_parser();
    test_pick();
    if (failures) {
        fprintf(stderr, "%d failed\n", failures);
        return 1;
    }
    printf("ok\n");
    return 0;
}
