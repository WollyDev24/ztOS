#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "app.h"

/* The headless runner is ztCord's own verification harness: zrnui keeps
 * Zroot_render and the input injection, so a script can drive the exact same
 * page tree a phone would show and write the frame to PNG. */

bool headless_write_png(const char* path, const ZFrame* frame, char* err, size_t err_cap);

/* Pumps events and decodes until no media slot is waiting, or the timeout. */
void headless_wait_media(App* app, int timeout_ms);

/* Ticks once, with the code and handlers that a frame would run. */
void headless_tick(App* app, float delta_ms);

bool headless_render(App* app, const char* path, char* err, size_t err_cap);

/* Runs a small line based script (see README.md); stops at the first error. */
bool headless_run_script(App* app, const char* script_path, char* err, size_t err_cap);
