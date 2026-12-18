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
 * nus_output_text -- the text sink: writes the text of the output,
 * unescaped, and nothing else.  This is XSLT's "text" method: no
 * declaration, no markup, no indentation, no final newline, and
 * whitespace-only text is kept.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "slaxconfig.h"
#include <libpsu/psucommon.h>
#include <libnus/nus_output.h>
#include <libnus/nus_output_stream.h>

typedef struct nus_output_text_s {
    nus_output_stream_t notx_stream; /* Where we write (not ours) */
    unsigned notx_failed;       /* A write to notx_stream has failed */
} nus_output_text_t;

static int
nus_output_text_text (NUS_OUTPUT_TEXT_ARGS)
{
    nus_output_text_t *txp = opaque;

    if (nus_output_stream_write(&txp->notx_stream, data, len) < 0)
        txp->notx_failed = 1;

    return 0;
}

/*
 * Flush, and report any write that failed along the way.
 */
static int
nus_output_text_finish (NUS_OUTPUT_FINISH_ARGS)
{
    nus_output_text_t *txp = opaque;

    if (nus_output_stream_flush(&txp->notx_stream) < 0)
        txp->notx_failed = 1;

    return txp->notx_failed ? -1 : 0;
}

static void
nus_output_text_free (NUS_OUTPUT_FREE_ARGS)
{
    free(opaque);
}

/*
 * Every other event writes nothing, so its callback is NULL.  Errors
 * go to stderr, as for the XML sink.
 */
static const nus_output_funcs_t nus_output_text_funcs = {
    .nof_version     = NUS_OUTPUT_FUNCS_VERSION,
    .nof_name        = "text",
    .nof_text        = nus_output_text_text,
    .nof_finish      = nus_output_text_finish,
    .nof_error       = nus_output_error_stderr,
    .nof_free        = nus_output_text_free,
};

int
nus_output_text_init_stream (nus_output_t *sinkp,
                             const nus_output_stream_t *streamp)
{
    nus_output_text_t *txp = calloc(1, sizeof(*txp));
    if (txp == NULL)
        return -1;

    txp->notx_stream = *streamp;

    sinkp->no_funcs = &nus_output_text_funcs;
    sinkp->no_opaque = txp;
    return 0;
}
