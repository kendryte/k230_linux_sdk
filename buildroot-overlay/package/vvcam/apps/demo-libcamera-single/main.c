#include "params.h"
#include "libcamera_preview.h"

int main(int argc, char **argv)
{
    struct demo_args_spec spec;

    demo_libcamera_single_spec(&spec);
    return demo_run_libcamera(argc, argv, &spec);
}
