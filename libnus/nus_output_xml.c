/*
 * Copyright (c) 2026, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer, November 2026
 *
 * nus_output_xml -- the XML sink: writes output events as XML to a
 * stream, with newlines, indentation and the debug comments.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <ctype.h>

#include "slaxconfig.h"
#include <libpsu/psucommon.h>
#include <libnus/nus_common.h>
#include <libnus/nus_output.h>
#include <libnus/nus_output_stream.h>

typedef struct nus_output_xml_s {
    nus_output_stream_t nox_stream; /* Where we write (not ours) */
    unsigned nox_failed;	/* A write to nox_stream has failed */
    const char *nox_encoding;	/* Encoding for XML declaration (NULL=omit) */
    unsigned nox_indent;	/* Current indent amount */
    unsigned nox_incr;		/* Indent increment */
    unsigned nox_debug;		/* Write debug comments */
    unsigned nox_empty;		/* Open element has had no end_attribs */
    unsigned nox_last;		/* Last event, as a NUS_TYPE_* */
    unsigned nox_depth;		/* Depth of the innermost open element */
    unsigned nox_mixed;		/* Depth of the outermost element with text */
} nus_output_xml_t;

/*
 * Write to the sink's stream.  A failure is recorded, and reported
 * by finish, so the event callbacks don't each check.
 */
static void
nus_output_xml_write (nus_output_xml_t *xp, const char *buf, size_t len)
{
    if (nus_output_stream_write(&xp->nox_stream, buf, len) < 0)
        xp->nox_failed = 1;
}

static void
nus_output_xml_puts (nus_output_xml_t *xp, const char *str)
{
    nus_output_xml_write(xp, str, strlen(str));
}

static void
nus_output_xml_printf (nus_output_xml_t *xp, const char *fmt, ...)
    PSU_PRINTFLIKE(2, 3);

static void
nus_output_xml_printf (nus_output_xml_t *xp, const char *fmt, ...)
{
    va_list vap;

    va_start(vap, fmt);
    if (nus_output_stream_vprintf(&xp->nox_stream, fmt, vap) < 0)
        xp->nox_failed = 1;
    va_end(vap);
}

static void
nus_output_xml_debug (nus_output_xml_t *xp, unsigned type, const char *data)
{
    if (xp->nox_debug)
	nus_output_xml_printf(xp, "<!-- [[%u]%s%s%s] -->", type,
                              data ? "[" : "", data ?: "", data ? "]" : "");
}

static int
nus_output_xml_is_ws (const char *data, size_t len)
{
    for (size_t i = 0; i < len; i++)
	if (!isspace((unsigned char) data[i]))
	    return 0;
    return 1;
}

/*
 * Write "len" bytes of decoded "data", escaped for text content
 * (attrib == 0) or for a double-quoted attribute value.  Unescaped
 * runs are written whole.
 */
static void
nus_output_xml_escape (nus_output_xml_t *xp, const char *data, size_t len,
		       int attrib)
{
    const char *run = data;
    const char *endp = data + len;

    for (const char *cp = data; cp < endp; cp++) {
	const char *esc = nus_output_escape_char((unsigned char) *cp, attrib);
	if (esc == NULL)
	    continue;

	if (cp > run)
	    nus_output_xml_write(xp, run, cp - run);
	nus_output_xml_puts(xp, esc);
	run = cp + 1;
    }

    if (endp > run)
	nus_output_xml_write(xp, run, endp - run);
}

/*
 * Markup is written inline (no newline or indent) when the output is
 * flat (an indent of 0) or inside an element with text, since
 * indenting there would add text.
 */
static int
nus_output_xml_inline (nus_output_xml_t *xp)
{
    return xp->nox_incr == 0 || xp->nox_mixed;
}

/*
 * Start a line at the current indent.  After a close, comment or PI
 * (or at the start) we're already at a line's start.
 */
static void
nus_output_xml_newline (nus_output_xml_t *xp)
{
    switch (xp->nox_last) {
    case NUS_TYPE_ROOT:
    case NUS_TYPE_CLOSE:
    case NUS_TYPE_EMPTY:
    case NUS_TYPE_COMMENT:
    case NUS_TYPE_PI:
	break;

    default:
	nus_output_xml_puts(xp, "\n");
    }

    nus_output_xml_printf(xp, "%*s", xp->nox_indent, "");
}

static int
nus_output_xml_start (NUS_OUTPUT_START_ARGS)
{
    nus_output_xml_t *xp = opaque;

    nus_output_xml_debug(xp, NUS_TYPE_ROOT, NULL);

    if (xp->nox_encoding)
	nus_output_xml_printf(xp, "<?xml version=\"1.0\" encoding=\"%s\"?>\n",
		xp->nox_encoding);
    if (xp->nox_debug)
	nus_output_xml_puts(xp, "<!-- start of output>\n");

    xp->nox_last = NUS_TYPE_ROOT;
    return 0;
}

static int
nus_output_xml_open (NUS_OUTPUT_OPEN_ARGS)
{
    nus_output_xml_t *xp = opaque;

    nus_output_xml_debug(xp, NUS_TYPE_OPEN, name);

    if (!nus_output_xml_inline(xp))
	nus_output_xml_newline(xp);

    nus_output_xml_printf(xp, "<%s%s%s", prefix ?: "", prefix ? ":" : "", name);
    xp->nox_indent += xp->nox_incr;
    xp->nox_depth += 1;
    xp->nox_empty = 1;
    xp->nox_last = NUS_TYPE_OPEN;
    return 0;
}

static int
nus_output_xml_ns (NUS_OUTPUT_NS_ARGS)
{
    nus_output_xml_t *xp = opaque;

    nus_output_xml_debug(xp, NUS_TYPE_NS, NULL);
    nus_output_xml_printf(xp, " xmlns%s%s=\"", prefix ? ":" : "", prefix ?: "");
    if (uri)
	nus_output_xml_escape(xp, uri, strlen(uri), 1);
    nus_output_xml_write(xp, "\"", 1);
    xp->nox_last = NUS_TYPE_NS;
    return 0;
}

static int
nus_output_xml_attrib (NUS_OUTPUT_ATTRIB_ARGS)
{
    nus_output_xml_t *xp = opaque;

    nus_output_xml_debug(xp, NUS_TYPE_ATTRIB, value);
    nus_output_xml_printf(xp, " %s%s%s=\"", prefix ?: "", prefix ? ":" : "", name);

    if (value)
	nus_output_xml_escape(xp, value, strlen(value), 1);
    nus_output_xml_write(xp, "\"", 1);
    xp->nox_last = NUS_TYPE_ATTRIB;
    return 0;
}

static int
nus_output_xml_attrib_raw (NUS_OUTPUT_ATTRIB_RAW_ARGS)
{
    nus_output_xml_t *xp = opaque;

    nus_output_xml_debug(xp, NUS_TYPE_ATSTR, text);
    nus_output_xml_printf(xp, " %s", text ?: "");
    xp->nox_last = NUS_TYPE_ATSTR;
    return 0;
}

static int
nus_output_xml_end_attribs (NUS_OUTPUT_END_ATTRIBS_ARGS)
{
    nus_output_xml_t *xp = opaque;

    nus_output_xml_debug(xp, NUS_TYPE_EOL_ATTRIB, NULL);
    nus_output_xml_puts(xp, ">");
    xp->nox_empty = 0;
    xp->nox_last = NUS_TYPE_EOL_ATTRIB;
    return 0;
}

static int
nus_output_xml_text (NUS_OUTPUT_TEXT_ARGS)
{
    nus_output_xml_t *xp = opaque;
    int unesc = (flags & NUS_OUTPUT_TEXT_UNESC) ? 1 : 0;

    if (data == NULL)
	data = "";

    nus_output_xml_debug(xp, unesc ? NUS_TYPE_UNESC : NUS_TYPE_TEXT, data);

    if (xp->nox_mixed == 0 && !nus_output_xml_is_ws(data, len))
	xp->nox_mixed = xp->nox_depth;

    if (unesc) {
	/* Whitespace-only unescaped text is dropped, and isn't "last" */
	if (nus_output_xml_is_ws(data, len))
	    return 0;

	if (xp->nox_debug)
	    nus_output_xml_puts(xp, "[unes]");
	nus_output_xml_escape(xp, data, len, 0);
	if (xp->nox_debug)
	    nus_output_xml_puts(xp, "[/unes]");
	xp->nox_last = NUS_TYPE_UNESC;

    } else {
	if (xp->nox_debug)
	    nus_output_xml_puts(xp, "[text]");
	nus_output_xml_escape(xp, data, len, 0);
	if (xp->nox_debug)
	    nus_output_xml_puts(xp, "[/text]");
	xp->nox_last = NUS_TYPE_TEXT;
    }

    return 0;
}

static int
nus_output_xml_comment (NUS_OUTPUT_COMMENT_ARGS)
{
    nus_output_xml_t *xp = opaque;

    nus_output_xml_debug(xp, NUS_TYPE_COMMENT, data);
    if (data == NULL)
	return 0;

    int inl = nus_output_xml_inline(xp);
    if (!inl)
	nus_output_xml_newline(xp);

    nus_output_xml_printf(xp, "<!--%s-->%s", data, inl ? "" : "\n");
    xp->nox_last = NUS_TYPE_COMMENT;
    return 0;
}

static int
nus_output_xml_pi (NUS_OUTPUT_PI_ARGS)
{
    nus_output_xml_t *xp = opaque;

    nus_output_xml_debug(xp, NUS_TYPE_PI, target);
    if (target == NULL)
	return 0;

    int inl = nus_output_xml_inline(xp);
    if (!inl)
	nus_output_xml_newline(xp);

    nus_output_xml_printf(xp, "<?%s%s%s?>%s", target, data ? " " : "",
			  data ?: "", inl ? "" : "\n");
    xp->nox_last = NUS_TYPE_PI;
    return 0;
}

static int
nus_output_xml_close (NUS_OUTPUT_CLOSE_ARGS)
{
    nus_output_xml_t *xp = opaque;

    /*
     * Flat output, and a child inside mixed content, end inline, with
     * no newline
     */
    int in_mixed = xp->nox_incr == 0
	|| (xp->nox_mixed && xp->nox_depth > xp->nox_mixed);

    if (xp->nox_empty) {
	/* No children: write it as an empty element */
	nus_output_xml_debug(xp, NUS_TYPE_EOL_EMPTY, NULL);
	nus_output_xml_puts(xp, in_mixed ? "/>" : "/>\n");
	xp->nox_empty = 0;
	nus_output_xml_debug(xp, NUS_TYPE_CLOSE, name);
	xp->nox_indent -= xp->nox_incr;

    } else {
	nus_output_xml_debug(xp, NUS_TYPE_CLOSE, name);
	xp->nox_indent -= xp->nox_incr;

	if (in_mixed)
	    nus_output_xml_printf(xp, "</%s%s%s>",
		    prefix ?: "", prefix ? ":" : "", name);
	else if (xp->nox_last == NUS_TYPE_UNESC || xp->nox_last == NUS_TYPE_TEXT
		|| xp->nox_depth == xp->nox_mixed)
	    nus_output_xml_printf(xp, "</%s%s%s>\n",
		    prefix ?: "", prefix ? ":" : "", name);
	else
	    nus_output_xml_printf(xp, "%*s</%s%s%s>\n", xp->nox_indent, "",
		    prefix ?: "", prefix ? ":" : "", name);
    }

    if (xp->nox_depth == xp->nox_mixed)
	xp->nox_mixed = 0;
    if (xp->nox_depth > 0)
	xp->nox_depth -= 1;
    xp->nox_last = NUS_TYPE_CLOSE;
    return 0;
}

static int
nus_output_xml_finish (NUS_OUTPUT_FINISH_ARGS)
{
    nus_output_xml_t *xp = opaque;

    nus_output_xml_debug(xp, NUS_TYPE_EOF, NULL);
    if (xp->nox_debug)
	nus_output_xml_puts(xp, "<!-- end of output>\n");
    xp->nox_last = NUS_TYPE_EOF;

    if (nus_output_stream_flush(&xp->nox_stream) < 0)
	xp->nox_failed = 1;

    return xp->nox_failed ? -1 : 0;
}

/*
 * Errors go to stderr, not to the output file, in the same form as
 * nus_source_failure().
 */
void
nus_output_error_stderr (NUS_OUTPUT_ERROR_ARGS)
{
    static const char *sev_names[] = {
	[NUS_OUTPUT_SEV_MESSAGE] = "",
	[NUS_OUTPUT_SEV_WARNING] = "warning: ",
	[NUS_OUTPUT_SEV_ERROR] = "error: ",
	[NUS_OUTPUT_SEV_FATAL] = "error: ",
    };
    const char *sev_name = ((unsigned) sev < sizeof(sev_names) / sizeof(sev_names[0]))
	? sev_names[sev] : "";

    if (locp && locp->nol_filename) {
	if (locp->nol_line)
	    fprintf(stderr, "%s:%u:(%u): ", locp->nol_filename,
		    locp->nol_line, locp->nol_offset);
	else
	    fprintf(stderr, "%s:(%u): ", locp->nol_filename,
		    locp->nol_offset);
    }

    fprintf(stderr, "%s%s\n", sev_name, msg ?: "");
    fflush(stderr);
}

static void
nus_output_xml_free (NUS_OUTPUT_FREE_ARGS)
{
    free(opaque);
}

static const nus_output_funcs_t nus_output_xml_funcs = {
    .nof_version     = NUS_OUTPUT_FUNCS_VERSION,
    .nof_name        = "xml",
    .nof_start       = nus_output_xml_start,
    .nof_open        = nus_output_xml_open,
    .nof_ns          = nus_output_xml_ns,
    .nof_attrib      = nus_output_xml_attrib,
    .nof_attrib_raw  = nus_output_xml_attrib_raw,
    .nof_end_attribs = nus_output_xml_end_attribs,
    .nof_text        = nus_output_xml_text,
    .nof_comment     = nus_output_xml_comment,
    .nof_pi          = nus_output_xml_pi,
    .nof_close       = nus_output_xml_close,
    .nof_finish      = nus_output_xml_finish,
    .nof_error       = nus_output_error_stderr,
    .nof_free        = nus_output_xml_free,
};

int
nus_output_xml_init_stream (nus_output_t *sinkp,
			    const nus_output_stream_t *streamp,
			    const nus_output_xml_opts_t *optsp)
{
    nus_output_xml_t *xp = calloc(1, sizeof(*xp));
    if (xp == NULL)
	return -1;

    xp->nox_stream = *streamp;
    xp->nox_incr = NUS_OUTPUT_XML_INDENT;
    if (optsp) {
	xp->nox_encoding = optsp->noxo_encoding;
	xp->nox_incr = optsp->noxo_indent;
	xp->nox_debug = optsp->noxo_debug;
    }

    sinkp->no_funcs = &nus_output_xml_funcs;
    sinkp->no_opaque = xp;
    return 0;
}

/*
 * A FILE stream has no state of its own, so the sink can hold it by
 * value with nothing to free.
 */
int
nus_output_xml_init (nus_output_t *sinkp, FILE *out,
		     const nus_output_xml_opts_t *optsp)
{
    nus_output_stream_t stream;

    if (nus_output_stream_file_init(&stream, out) < 0)
	return -1;

    return nus_output_xml_init_stream(sinkp, &stream, optsp);
}
