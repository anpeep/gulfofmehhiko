// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>  // 0/1
#include <unistd.h>
#include <getopt.h>

#include "runcmd.h"
// file out both success and error
static void usage(FILE *out, const char *prog) {  // caller decides errors on stderr
    fprintf(out,
        "Usage: %s [-n SECS] COMMAND [ARGS...]\n\n"
        "Periodically run COMMAND, clearing the screen between runs.\n\n"
        "Options:\n"
        "  -n SECS      seconds to wait between runs (default: 2)\n"
        "  -h, --help   show this help text\n",
        prog);
}

static void clear_screen(void) {
    const char *clear = "\033[2J\033[H";  // [2J=clear, 3[H=next plz
    write(STDOUT_FILENO, clear, 7);  // 7=esc byte length
}  // we hate line-buffered printf

int main(int argc, char *argv[]) {
    const char *prog = argv[0];  // call us argv[0]
    int interval = 2;  // clock_gettime in future

    struct option long_opts[] = {
        { "help", no_argument, NULL, 'h' },
        { 0 },  // terminator is here! here to fill ya all
    };

    int opt;  // not option if +
    while ((opt = getopt_long(argc, argv, "+n:h", long_opts, NULL)) != -1) {
        switch (opt) {
            case 'n':
                interval = atoi(optarg);  // are you int?
                if (interval <= 0) {  // garbage under 0
                    fprintf(stderr, "Invalid interval: %s\n", optarg);
                    return EXIT_FAILURE;
                }
                break;
            case 'h':  // yippie!!
                usage(stdout, prog);
                return EXIT_SUCCESS;
            default:
                usage(stderr, prog);
                return EXIT_FAILURE;
        }
    }

    argc -= optind;  // your command ended
    argv += optind;  // something new

    if (argc == 0) {  // where are flags?
        fprintf(stderr, "Need a command to run\n");
        usage(stderr, prog);
        return EXIT_FAILURE;
    }

    while (1) {
        clear_screen();
        run_command(argv);
        sleep(interval);
    }

    return EXIT_SUCCESS;  // formally unreachable
}