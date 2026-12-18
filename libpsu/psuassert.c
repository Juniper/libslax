/*
 * Copyright (c) 2026, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer, December 2026
 *
 * Assertion reporting for PSU_ASSERT() (see psucommon.h).  By default
 * a failing PSU_ASSERT() prints a message to stderr and aborts,
 * matching <assert.h>'s assert().  Call psu_assert_set_callback() to
 * redirect failures (to syslog(), for example); once a callback is
 * installed, it runs instead of the default stderr/abort() pair, and
 * control returns to the caller -- the callback decides whether to
 * abort().
 */

#include <stdio.h>
#include <stdlib.h>

#include <libpsu/psucommon.h>
#include <libpsu/psuthread.h>

static THREAD_GLOBAL(psu_assert_callback_t) psu_assert_callback;
static THREAD_GLOBAL(void *) psu_assert_callback_data;

void
psu_assert_set_callback (psu_assert_callback_t func, void *opaque)
{
    psu_assert_callback = func;
    psu_assert_callback_data = opaque;
}

void
psu_assert (const char *filename, int line, const char *expr)
{
    if (psu_assert_callback) {
        psu_assert_callback(psu_assert_callback_data, filename, line, expr);
        return;
    }

    fprintf(stderr, "%s:%d: assertion failed: %s\n",
            filename ? filename : "<unknown>", line, expr);
    abort();
}
