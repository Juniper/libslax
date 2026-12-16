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
 * nus_output_stream -- the built-in streams (FILE and memory buffer)
 * and the calls that write through any stream.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>

#include "slaxconfig.h"
#include <libpsu/psucommon.h>
#include <libxo/xo_buf.h>
#include <libnus/nus_output_stream.h>

/* Small enough for the stack; longer output is formatted on the heap */
#define NUS_OUTPUT_STREAM_PRINTF_BUFSIZ 256

/*
 * The FILE stream keeps the FILE * as its opaque pointer, so it has
 * no state to free.
 */
static ssize_t
nus_output_stream_file_write (void *opaque, const char *buf, size_t len)
{
    FILE *out = opaque;

    if (len == 0)
        return 0;

    if (fwrite(buf, 1, len, out) != len)
        return -1;

    return (ssize_t) len;
}

static int
nus_output_stream_file_flush (void *opaque)
{
    FILE *out = opaque;

    if (fflush(out) != 0 || ferror(out))
        return -1;

    return 0;
}

static const nus_output_stream_funcs_t nus_output_stream_file_funcs = {
    .nosf_version = NUS_OUTPUT_STREAM_FUNCS_VERSION,
    .nosf_name = "file",
    .nosf_write = nus_output_stream_file_write,
    .nosf_flush = nus_output_stream_file_flush,
};

int
nus_output_stream_file_init (nus_output_stream_t *streamp, FILE *out)
{
    if (out == NULL)
        return -1;

    streamp->nost_funcs = &nus_output_stream_file_funcs;
    streamp->nost_opaque = out;
    return 0;
}

/*
 * The buffer stream keeps a NUL after its bytes, so
 * nus_output_stream_buf_data() can hand back a string.
 */
static ssize_t
nus_output_stream_buf_write (void *opaque, const char *buf, size_t len)
{
    xo_buffer_t *xbp = opaque;

    if (!xo_buf_has_room(xbp, (ssize_t) len + 1))
        return -1;

    memcpy(xbp->xb_curp, buf, len);
    xbp->xb_curp += len;
    *xbp->xb_curp = '\0';

    return (ssize_t) len;
}

static void
nus_output_stream_buf_free (void *opaque)
{
    xo_buffer_t *xbp = opaque;

    xo_buf_cleanup(xbp);
    free(xbp);
}

static const nus_output_stream_funcs_t nus_output_stream_buf_funcs = {
    .nosf_version = NUS_OUTPUT_STREAM_FUNCS_VERSION,
    .nosf_name = "buf",
    .nosf_write = nus_output_stream_buf_write,
    .nosf_free = nus_output_stream_buf_free,
};

int
nus_output_stream_buf_init (nus_output_stream_t *streamp)
{
    xo_buffer_t *xbp = calloc(1, sizeof(*xbp));
    if (xbp == NULL)
        return -1;

    xo_buf_init(xbp);
    if (xbp->xb_bufp == NULL) {
        free(xbp);
        return -1;
    }

    *xbp->xb_curp = '\0';

    streamp->nost_funcs = &nus_output_stream_buf_funcs;
    streamp->nost_opaque = xbp;
    return 0;
}

const char *
nus_output_stream_buf_data (const nus_output_stream_t *streamp,
                            size_t *lenp)
{
    if (streamp == NULL || streamp->nost_funcs != &nus_output_stream_buf_funcs)
        return NULL;

    xo_buffer_t *xbp = streamp->nost_opaque;

    if (lenp)
        *lenp = (size_t) xo_buf_len(xbp);

    return xbp->xb_bufp;
}

int
nus_output_stream_write (const nus_output_stream_t *streamp,
                         const char *buf, size_t len)
{
    if (streamp->nost_funcs == NULL || streamp->nost_funcs->nosf_write == NULL)
        return -1;

    ssize_t rc = streamp->nost_funcs->nosf_write(streamp->nost_opaque,
                                                 buf, len);
    if (rc < 0 || (size_t) rc != len)
        return -1;

    return 0;
}

int
nus_output_stream_vprintf (const nus_output_stream_t *streamp,
                           const char *fmt, va_list vap)
{
    char buf[NUS_OUTPUT_STREAM_PRINTF_BUFSIZ];
    va_list vap2;

    /* A second pass, for long output, needs its own copy */
    va_copy(vap2, vap);
    int len = vsnprintf(buf, sizeof(buf), fmt, vap);

    int rc = -1;
    if (len < 0)
        goto done;

    if ((size_t) len < sizeof(buf)) {
        rc = nus_output_stream_write(streamp, buf, (size_t) len);
        goto done;
    }

    /* Too long for the stack buffer: format it again on the heap */
    char *cp = malloc((size_t) len + 1);
    if (cp == NULL)
        goto done;

    (void) vsnprintf(cp, (size_t) len + 1, fmt, vap2);
    rc = nus_output_stream_write(streamp, cp, (size_t) len);
    free(cp);

 done:
    va_end(vap2);
    return rc;
}

int
nus_output_stream_printf (const nus_output_stream_t *streamp,
                          const char *fmt, ...)
{
    va_list vap;

    va_start(vap, fmt);
    int rc = nus_output_stream_vprintf(streamp, fmt, vap);
    va_end(vap);

    return rc;
}

int
nus_output_stream_flush (const nus_output_stream_t *streamp)
{
    if (streamp->nost_funcs == NULL || streamp->nost_funcs->nosf_flush == NULL)
        return 0;

    return streamp->nost_funcs->nosf_flush(streamp->nost_opaque);
}

int
nus_output_stream_close (const nus_output_stream_t *streamp)
{
    if (streamp->nost_funcs == NULL || streamp->nost_funcs->nosf_close == NULL)
        return 0;

    return streamp->nost_funcs->nosf_close(streamp->nost_opaque);
}

void
nus_output_stream_free (nus_output_stream_t *streamp)
{
    if (streamp == NULL)
        return;

    if (streamp->nost_funcs && streamp->nost_funcs->nosf_free)
        streamp->nost_funcs->nosf_free(streamp->nost_opaque);

    streamp->nost_funcs = NULL;
    streamp->nost_opaque = NULL;
}
