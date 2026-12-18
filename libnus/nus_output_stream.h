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
 * nus_output_stream -- where an output method's bytes go.
 *
 * A stream is built like a sink: a pointer to a shared, constant
 * funcs structure and an opaque pointer for that stream's own state.
 * A method writes only through its stream, so it doesn't know whether
 * the bytes go to a FILE, a memory buffer, or a caller's callback.
 *
 * The creator of a stream owns it: a sink writes to the stream it is
 * given but never closes or frees it.  The built-ins are a FILE
 * (which is never closed by us) and a growing memory buffer.
 */

#ifndef LIBSLAX_NUS_OUTPUT_STREAM_H
#define LIBSLAX_NUS_OUTPUT_STREAM_H

#include <stdio.h>
#include <stdarg.h>
#include <stddef.h>
#include <string.h>
#include <sys/types.h>

#include <libpsu/psucommon.h>

#define NUS_OUTPUT_STREAM_FUNCS_VERSION 1

/*
 * Write "len" bytes; return "len" on success, -1 on failure.  A
 * NULL flush, close or free means the stream has nothing to do for
 * that call.  flush and close return 0 on success, -1 on failure.
 */
typedef ssize_t (*nus_output_stream_write_fn_t)(void *opaque,
                                                const char *buf, size_t len);
typedef int (*nus_output_stream_flush_fn_t)(void *opaque);
typedef int (*nus_output_stream_close_fn_t)(void *opaque);
typedef void (*nus_output_stream_free_fn_t)(void *opaque);

/* The callbacks for one kind of stream */
typedef struct nus_output_stream_funcs_s {
    unsigned nosf_version;      /* NUS_OUTPUT_STREAM_FUNCS_VERSION */
    const char *nosf_name;      /* Developer-friendly name ("file") */

    nus_output_stream_write_fn_t nosf_write;
    nus_output_stream_flush_fn_t nosf_flush;
    nus_output_stream_close_fn_t nosf_close; /* No more writes */
    nus_output_stream_free_fn_t nosf_free; /* Release the stream's state */
} nus_output_stream_funcs_t;

/* A stream: shared funcs plus this stream's state */
typedef struct nus_output_stream_s {
    const nus_output_stream_funcs_t *nost_funcs; /* Callbacks */
    void *nost_opaque;          /* This stream's state */
} nus_output_stream_t;

/* Set up a stream that writes to "out", which it never closes */
int
nus_output_stream_file_init (nus_output_stream_t *streamp, FILE *out);

/* Set up a stream that collects its bytes in memory */
int
nus_output_stream_buf_init (nus_output_stream_t *streamp);

/*
 * Return the bytes a buffer stream holds, NUL-terminated, with their
 * count (not including the NUL) in "*lenp" if "lenp" isn't NULL.
 * The string is the stream's; it lasts until the next write or the
 * free.  Returns NULL if "streamp" isn't a buffer stream.
 */
const char *
nus_output_stream_buf_data (const nus_output_stream_t *streamp,
                            size_t *lenp);

/* Write "len" bytes; return 0 on success, -1 on failure */
int
nus_output_stream_write (const nus_output_stream_t *streamp,
                         const char *buf, size_t len);

/* Write a NUL-terminated string; return 0 or -1 */
static inline int
nus_output_stream_puts (const nus_output_stream_t *streamp, const char *str)
{
    return nus_output_stream_write(streamp, str, strlen(str));
}

/* Write formatted text; return 0 or -1 */
int
nus_output_stream_vprintf (const nus_output_stream_t *streamp,
                           const char *fmt, va_list vap);

int
nus_output_stream_printf (const nus_output_stream_t *streamp,
                          const char *fmt, ...) PSU_PRINTFLIKE(2, 3);

int
nus_output_stream_flush (const nus_output_stream_t *streamp);

int
nus_output_stream_close (const nus_output_stream_t *streamp);

/* Release a stream's state (via nosf_free) and clear it */
void
nus_output_stream_free (nus_output_stream_t *streamp);

#endif /* LIBSLAX_NUS_OUTPUT_STREAM_H */
