// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#include "options.h"

#include <errno.h>
#include <getopt.h>
#include <stdlib.h>
#include <string.h>

#define GOM_VERSION "0.1.0"

void options_version(FILE *out) {
    fprintf(out, "gulfofmexico %s\n", GOM_VERSION);
}

void options_usage(FILE *out, const char *argv0) {
    const char *slash = strrchr(argv0, '/');
    if (slash) argv0 = slash + 1;

    fprintf(out,
            "Usage: %s [options] FILE\n\n"
            "Interpret a Gulf of Mexico program. Use '-' to read from stdin.\n\n"
            "Options:\n"
            "  -s, --seed N    seed the random number generator\n"
            "      --no-tariff do not apply the tariff to imported code\n"
            "      --state FILE  keep const const const / <Infinity> values in FILE\n"
            "                    (default: $GOM_STATE_FILE or ~/.gulfofmexico_state)\n"
            "      --no-persist  do not read or write that file\n"
            "      --event SPEC  queue an event for addEventListener: TYPE or TYPE:KEY\n"
            "                    (click, keydown:a, ...); can be repeated\n"
            "      --events FILE read events from FILE, one per line\n"
            "      --gc-stress   collect garbage before every statement (testing)\n"
            "  -V, --version   print the version and exit\n"
            "  -h, --help      print this help text and exit\n",
            argv0);
}

OptStatus options_parse(int argc, char **argv, Options *opts) {
    static const struct option longopts[] = {
        {"help", no_argument, NULL, 'h'},        {"version", no_argument, NULL, 'V'},
        {"seed", required_argument, NULL, 's'},  {"no-tariff", no_argument, NULL, 'T'},
        {"state", required_argument, NULL, 'S'}, {"no-persist", no_argument, NULL, 'P'},
        {"event", required_argument, NULL, 'E'}, {"events", required_argument, NULL, 'F'},
        {"gc-stress", no_argument, NULL, 'G'},   {0, 0, 0, 0},
    };

    memset(opts, 0, sizeof *opts);
    opterr = 0;
    optind = 1;

    int c;
    while ((c = getopt_long(argc, argv, "hVs:", longopts, NULL)) != -1) {
        switch (c) {
        case 'h':
            return OPT_HELP;
        case 'V':
            return OPT_VERSION;
        case 's': {
            char *end = NULL;
            errno = 0;
            unsigned long v = strtoul(optarg, &end, 10);
            if (errno != 0 || end == optarg || *end != '\0') {
                fprintf(stderr, "%s: invalid seed '%s'\n", argv[0], optarg);
                return OPT_ERROR;
            }
            opts->has_seed = true;
            opts->seed = (unsigned)v;
            break;
        }
        case 'T':
            opts->no_tariff = true;
            break;
        case 'S':
            opts->state_path = optarg;
            break;
        case 'P':
            opts->no_persist = true;
            break;
        case 'E':
            if (opts->nevent_specs >= sizeof opts->event_specs / sizeof *opts->event_specs) {
                fprintf(stderr, "%s: too many --event options (use --events FILE)\n", argv[0]);
                return OPT_ERROR;
            }
            opts->event_specs[opts->nevent_specs++] = optarg;
            break;
        case 'F':
            opts->events_file = optarg;
            break;
        case 'G':
            opts->gc_stress = true;
            break;
        default:
            if (optopt) {
                fprintf(stderr, "%s: unknown option '-%c'\n", argv[0], optopt);
            } else {
                fprintf(stderr, "%s: unknown option '%s'\n", argv[0], argv[optind - 1]);
            }
            return OPT_ERROR;
        }
    }

    if (optind >= argc) {
        fprintf(stderr, "%s: missing input file\n", argv[0]);
        return OPT_ERROR;
    }
    if (optind + 1 < argc) {
        fprintf(stderr, "%s: too many arguments\n", argv[0]);
        return OPT_ERROR;
    }
    opts->path = argv[optind];
    return OPT_RUN;
}
