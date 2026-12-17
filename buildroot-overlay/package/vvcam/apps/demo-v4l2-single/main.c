#include "params.h"
#include "v4l2_preview.h"

int main(int argc, char **argv)
{
    struct demo_args_spec spec;

    demo_v4l2_single_spec(&spec);
    return demo_run_preview(argc, argv, &spec);
}
