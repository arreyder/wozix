/* A2-1869 CLI: fixed-memory predictor parity runner, footprint and sweep. */
#include "wpu_predictor.h"

#include <stdio.h>
#include <string.h>

static int usage(void)
{
    fprintf(stderr,
            "usage: wpu_predictor --parity DIR\n"
            "       wpu_predictor --footprint\n"
            "       wpu_predictor --sweep TRACEDIR\n");
    return 2;
}

int main(int argc, char **argv)
{
    wp_pool pool;
    pool.n = 0;
    if (argc < 2) {
        return usage();
    }
    if (strcmp(argv[1], "--parity") == 0) {
        if (argc < 3) {
            return usage();
        }
        return wp_run_parity(&pool, argv[2]);
    }
    if (strcmp(argv[1], "--footprint") == 0) {
        wp_print_footprint();
        return 0;
    }
    if (strcmp(argv[1], "--sweep") == 0) {
        if (argc < 3) {
            return usage();
        }
        return wp_run_sweep(&pool, argv[2]);
    }
    return usage();
}
