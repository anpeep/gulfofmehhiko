// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#pragma once

// Exit codes follow the BSD sysexits.h conventions.
enum {
    GOM_EXIT_OK = 0,
    GOM_EXIT_USAGE = 64,   // bad command line
    GOM_EXIT_SYNTAX = 65,  // the Gulf of Mexico source could not be parsed
    GOM_EXIT_IO = 66,      // input file could not be read
    GOM_EXIT_RUNTIME = 70, // the Gulf of Mexico program failed while running
    GOM_EXIT_INTERNAL = 71 // out of memory and similar
};
