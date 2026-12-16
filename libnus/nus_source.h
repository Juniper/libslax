/*
 * Copyright (c) 2016, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer (phil@) June 2016
 */

#ifndef LIBSLAX_NUS_SOURCE_H
#define LIBSLAX_NUS_SOURCE_H

#include <libnus/nus_common.h>

/*
 * A note about attribute encoding: There are two distinct schemes.
 * Under the first, the complete, unparsed, still-escaped string of
 * attributes is recorded as an NUS_TYPE_ATSTR.  The second handles
 * parsed attributes by pulling them into name/value pairs and
 * recording the name as NUS_TYPE_ATNAME and the value as
 * NUS_TYPE_ATVALUE under a node of type NUS_TYPE_ATTRIB.
 */

/*
 * Parser source object
 *
 * Note that we return pointers directly into our buffer.
 */
struct nus_source_s {
    int nps_fd;			/* File being read */
    char *nps_filename;		/* Filename */
    unsigned nps_lineno;	/* Line number of input */
    unsigned nps_offset;	/* Offset in the file */
    nus_source_flags_t nps_flags; /* Flags for this source */
    char *nps_bufp;		/* Input buffer */
    char *nps_curp;		/* Current data point */
    unsigned nps_len;		/* Number of bytes in the input buffer */
    unsigned nps_size;		/* Size of the input buffer (max) */
    nus_node_type_t nps_last;	/* Type of last token returned */
}; /* nus_source_t */

/* Flags for nps_flags: */
#define NPSF_MMAP_INPUT	(1<<0)	/* File is mmap'd */
#define NPSF_IGNORE_WS	(1<<1)	/* Ignore whitespace-only mixed content */
#define NPSF_NO_READ	(1<<2)	/* Don't read() on this fd */
#define NPSF_EOF_SEEN	(1<<3)	/* EOF has been seen; read should fail */
#define NPSF_READ_ALL	(1<<4)	/* File is read completely into memory */
#define NPSF_CLOSE_FD	(1<<5)	/* Close fd when cleaning up */
#define NPSF_TRIM_WS	(1<<6)	/* Trim whitespace from data */
#define NPSF_VALIDATE	(1<<7)	/* Validate input */
#define NPSF_LINE_NO	(1<<8)	/* Track line numbers for input */
#define NPSF_IGNORE_COMMENTS (1<<9) /* Discard comments */
#define NPSF_IGNORE_DTD (1<<10) /* Discard DTDs */

nus_source_t *
nus_source_create (int fd, nus_source_flags_t flags);

nus_source_t *
nus_source_open (const char *path, nus_source_flags_t flags);

void
nus_source_destroy (nus_source_t *srcp);

nus_node_type_t
nus_source_next_token (nus_source_t *srcp, char **datap, char **restp);

size_t
nus_source_unescape (nus_source_t *srcp, char *start, unsigned len);

void
nus_source_failure (nus_source_t *srcp, int errnum, const char *fmt, ...);

#endif /* LIBSLAX_NUS_SOURCE_H */
