// SPDX-License-Identifier: MIT
// Written with assistance from Claude (Anthropic); reviewed by the author.
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "env.h"
#include "value.h"

// Memory management for the running program.
//
// Values and Envs (scopes) are garbage collected: a mark-and-sweep collector
// frees the ones that nothing can reach any more. Collection only happens at
// the start of a statement, and everything created while a statement runs is
// kept alive until that statement is over ("frames"), so the interpreter's
// C variables never point at freed memory.
//
// Short-lived text buffers (the result of value_to_string() and the like) are
// "scratch": they are freed when the current frame ends.

void gc_track_value(Value *v); // called by the Value constructors
void gc_track_env(Env *e);     // called by env_new()
void gc_note_value(Value *v);  // keeps a result alive until the end of the frame
char *gc_scratch(char *buf);   // takes ownership of buf, frees it at the end of the frame

size_t gc_frame_begin(void);
void gc_frame_end(size_t mark);

void gc_mark_value(Value *v); // for the root callback
void gc_mark_env(Env *e);

typedef void (*GcRootsFn)(void);
bool gc_wanted(void);
void gc_collect(GcRootsFn mark_roots);
void gc_set_stress(bool on); // collect before every statement (for testing)
