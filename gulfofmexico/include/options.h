// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

typedef struct {
    const char *path; // source file, or "-" for stdin
    bool no_tariff;   // disable the import tariff (useful for tests)
    bool has_seed;    // seed the random number generator ("maybe", tariff)
    unsigned seed;
    const char *state_path;  // where `const const const` and <Infinity> values are kept
    bool no_persist;         // do not read or write that file
    bool gc_stress;          // collect garbage before every statement (to test the collector)
    const char *events_file; // events for addEventListener, one `type[:key]` per line
    const char *event_specs[64];
    size_t nevent_specs;
} Options;

typedef enum { OPT_RUN, OPT_HELP, OPT_VERSION, OPT_ERROR } OptStatus;

OptStatus options_parse(int argc, char **argv, Options *opts);
void options_usage(FILE *out, const char *argv0);
void options_version(FILE *out);
