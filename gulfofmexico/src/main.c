// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "diag.h"
#include "exitcodes.h"
#include "interp.h"
#include "options.h"
#include "parser.h"
#include "source.h"
#include "util.h"

// Reads a whole file (or stdin for "-") into memory. Returns NULL on failure.
static char *read_input(const char *path, size_t *len) {
    FILE *f = strcmp(path, "-") == 0 ? stdin : fopen(path, "rb");
    if (!f) {
        perror(path);
        return NULL;
    }

    StrBuf sb;
    sb_init(&sb);
    char buf[4096];
    size_t got;
    while ((got = fread(buf, 1, sizeof buf, f)) > 0)
        sb_append(&sb, buf, got);

    int failed = ferror(f);
    if (f != stdin) fclose(f);
    if (failed) {
        fprintf(stderr, "%s: read error\n", path);
        return NULL;
    }
    *len = sb.len;
    return sb.data;
}

int main(int argc, char **argv) {
    Options opts;
    switch (options_parse(argc, argv, &opts)) {
    case OPT_HELP:
        options_usage(stdout, argv[0]);
        return GOM_EXIT_OK;
    case OPT_VERSION:
        options_version(stdout);
        return GOM_EXIT_OK;
    case OPT_ERROR:
        options_usage(stderr, argv[0]);
        return GOM_EXIT_USAGE;
    case OPT_RUN:
        break;
    }

    if (opts.events_file) { // fail early, before anything runs
        FILE *probe = fopen(opts.events_file, "r");
        if (!probe) {
            perror(opts.events_file);
            return GOM_EXIT_IO;
        }
        fclose(probe);
    }

    size_t len = 0;
    const char *text = read_input(opts.path, &len);
    if (!text) {
        mem_free_all();
        return GOM_EXIT_IO;
    }

    size_t nunits = 0;
    const Unit *units =
        source_split(strcmp(opts.path, "-") == 0 ? "<stdin>" : opts.path, text, len, &nunits);
    Node **programs = mem_calloc(nunits * sizeof *programs);

    int status = GOM_EXIT_OK;
    jmp_buf jb;
    diag_set_handler(&jb);
    if (setjmp(jb) == 0) {
        // Parse everything first so that a syntax error stops the run
        // before the program prints anything.
        for (size_t i = 0; i < nunits; i++) {
            parse_prescan(units[i].name, units[i].text, units[i].len, units[i].first_line);
        }
        for (size_t i = 0; i < nunits; i++) {
            programs[i] =
                parse_unit(units[i].name, units[i].text, units[i].len, units[i].first_line);
        }
        interp_init(&opts);
        for (size_t i = 0; i < nunits; i++)
            interp_run_unit(units[i].name, programs[i]);
        interp_finish();
    } else {
        status = diag_status();
    }

    if (!interp_shutdown() && status == GOM_EXIT_OK) status = GOM_EXIT_IO;

    if (fflush(stdout) != 0 || ferror(stdout)) {
        fprintf(stderr, "%s: could not write the output\n", argv[0]);
        if (status == GOM_EXIT_OK) status = GOM_EXIT_IO;
    }
    mem_free_all();
    return status;
}
