#include "params.h"
#include "scene.h"
#include "v4l2_preview.h"

#include <stdio.h>

int main(int argc, char **argv)
{
    struct demo_args_spec spec;
    struct demo_args args;
    struct demo_preview_hook hook;

    demo_v4l2_scene_spec(&spec);
    if (demo_args_parse(argc, argv, &spec, &args) < 0)
        return 1;
    if (!args.scene[0]) {
        fprintf(stderr, "要写 -scene <json>\n");
        spec.usage(argv[0]);
        return 1;
    }
    if (demo_scene_load(args.scene) < 0)
        return 1;
    hook.on_key = demo_scene_on_key;
    hook.after_setup = demo_scene_after_setup;
    hook.user = NULL;
    return demo_run_preview_hook(argc, argv, &spec, &hook);
}
