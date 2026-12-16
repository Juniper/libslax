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
 * FILE *, with newlines, indentation and the debug comments.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "slaxconfig.h"
#include <libpsu/psucommon.h>
#include <libnus/nus_common.h>
#include <libnus/nus_output.h>

typedef struct nus_output_xml_s {
    FILE *nox_out;		/* Where we write */
    const char *nox_encoding;	/* Encoding for XML declaration (NULL=omit) */
    unsigned nox_indent;	/* Current indent amount */
    unsigned nox_incr;		/* Indent increment */
    unsigned nox_debug;		/* Write debug comments */
    unsigned nox_empty;		/* Open element has had no end_attribs */
    unsigned nox_last;		/* Last event, as a NUS_TYPE_* */
    unsigned nox_depth;		/* Depth of the innermost open element */
    unsigned nox_mixed;		/* Depth of the outermost element with text */
} nus_output_xml_t;

static void
nus_output_xml_debug (nus_output_xml_t *xp, unsigned type, const char *data)
{
    if (xp->nox_debug)
	fprintf(xp->nox_out, "<!-- [[%u]%s%s%s] -->", type, data ? "[" : "",
		data ?: "", data ? "]" : "");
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
nus_output_xml_escape (FILE *out, const char *data, size_t len, int attrib)
{
    const char *run = data;
    const char *endp = data + len;

    for (const char *cp = data; cp < endp; cp++) {
	const char *esc = nus_output_escape_char((unsigned char) *cp, attrib);
	if (esc == NULL)
	    continue;

	if (cp > run)
	    fwrite(run, 1, cp - run, out);
	fputs(esc, out);
	run = cp + 1;
    }

    if (endp > run)
	fwrite(run, 1, endp - run, out);
}

static int
nus_output_xml_start (NUS_OUTPUT_START_ARGS)
{
    nus_output_xml_t *xp = opaque;

    nus_output_xml_debug(xp, NUS_TYPE_ROOT, NULL);

    if (xp->nox_encoding)
	fprintf(xp->nox_out, "<?xml version=\"1.0\" encoding=\"%s\"?>\n",
		xp->nox_encoding);
    if (xp->nox_debug)
	fprintf(xp->nox_out, "<!-- start of output>\n");

    xp->nox_last = NUS_TYPE_ROOT;
    return 0;
}

static int
nus_output_xml_open (NUS_OUTPUT_OPEN_ARGS)
{
    nus_output_xml_t *xp = opaque;

    nus_output_xml_debug(xp, NUS_TYPE_OPEN, name);

    /*
     * Indenting inside mixed content would add text, so an element
     * with text has its children written inline.
     */
    if (xp->nox_mixed) {
	fprintf(xp->nox_out, "<%s%s%s", prefix ?: "", prefix ? ":" : "", name);
    } else {
	if (xp->nox_last != NUS_TYPE_ROOT && xp->nox_last != NUS_TYPE_CLOSE
		&& xp->nox_last != NUS_TYPE_EMPTY)
	    fprintf(xp->nox_out, "\n");

	fprintf(xp->nox_out, "%*s<%s%s%s", xp->nox_indent, "",
		prefix ?: "", prefix ? ":" : "", name);
    }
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
    fprintf(xp->nox_out, " xmlns%s%s=\"", prefix ? ":" : "", prefix ?: "");
    if (uri)
	nus_output_xml_escape(xp->nox_out, uri, strlen(uri), 1);
    fputc('"', xp->nox_out);
    xp->nox_last = NUS_TYPE_NS;
    return 0;
}

static int
nus_output_xml_attrib (NUS_OUTPUT_ATTRIB_ARGS)
{
    nus_output_xml_t *xp = opaque;

    nus_output_xml_debug(xp, NUS_TYPE_ATTRIB, value);
    fprintf(xp->nox_out, " %s%s%s=\"", prefix ?: "", prefix ? ":" : "", name);

    if (value)
	nus_output_xml_escape(xp->nox_out, value, strlen(value), 1);
    fputc('"', xp->nox_out);
    xp->nox_last = NUS_TYPE_ATTRIB;
    return 0;
}

static int
nus_output_xml_attrib_raw (NUS_OUTPUT_ATTRIB_RAW_ARGS)
{
    nus_output_xml_t *xp = opaque;

    nus_output_xml_debug(xp, NUS_TYPE_ATSTR, text);
    fprintf(xp->nox_out, " %s", text ?: "");
    xp->nox_last = NUS_TYPE_ATSTR;
    return 0;
}

static int
nus_output_xml_end_attribs (NUS_OUTPUT_END_ATTRIBS_ARGS)
{
    nus_output_xml_t *xp = opaque;

    nus_output_xml_debug(xp, NUS_TYPE_EOL_ATTRIB, NULL);
    fprintf(xp->nox_out, ">");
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
	    fputs("[unes]", xp->nox_out);
	nus_output_xml_escape(xp->nox_out, data, len, 0);
	if (xp->nox_debug)
	    fputs("[/unes]", xp->nox_out);
	xp->nox_last = NUS_TYPE_UNESC;

    } else {
	if (xp->nox_debug)
	    fputs("[text]", xp->nox_out);
	nus_output_xml_escape(xp->nox_out, data, len, 0);
	if (xp->nox_debug)
	    fputs("[/text]", xp->nox_out);
	xp->nox_last = NUS_TYPE_TEXT;
    }

    return 0;
}

static int
nus_output_xml_comment (NUS_OUTPUT_COMMENT_ARGS)
{
    nus_output_xml_t *xp = opaque;

    nus_output_xml_debug(xp, NUS_TYPE_COMMENT, data);
    if (data)
	fprintf(xp->nox_out, "\n<!--%s-->", data);
    xp->nox_last = NUS_TYPE_COMMENT;
    return 0;
}

static int
nus_output_xml_pi (NUS_OUTPUT_PI_ARGS)
{
    nus_output_xml_t *xp = opaque;

    nus_output_xml_debug(xp, NUS_TYPE_PI, target);
    if (target) {
	if (data)
	    fprintf(xp->nox_out, "\n<?%s %s?>", target, data);
	else
	    fprintf(xp->nox_out, "\n<?%s?>", target);
    }
    xp->nox_last = NUS_TYPE_PI;
    return 0;
}

static int
nus_output_xml_close (NUS_OUTPUT_CLOSE_ARGS)
{
    nus_output_xml_t *xp = opaque;

    /* A child inside mixed content ends inline, with no newline */
    int in_mixed = xp->nox_mixed && xp->nox_depth > xp->nox_mixed;

    if (xp->nox_empty) {
	/* No children: write it as an empty element */
	nus_output_xml_debug(xp, NUS_TYPE_EOL_EMPTY, NULL);
	fprintf(xp->nox_out, in_mixed ? "/>" : "/>\n");
	xp->nox_empty = 0;
	nus_output_xml_debug(xp, NUS_TYPE_CLOSE, name);
	xp->nox_indent -= xp->nox_incr;

    } else {
	nus_output_xml_debug(xp, NUS_TYPE_CLOSE, name);
	xp->nox_indent -= xp->nox_incr;

	if (in_mixed)
	    fprintf(xp->nox_out, "</%s%s%s>",
		    prefix ?: "", prefix ? ":" : "", name);
	else if (xp->nox_last == NUS_TYPE_UNESC || xp->nox_last == NUS_TYPE_TEXT
		|| xp->nox_depth == xp->nox_mixed)
	    fprintf(xp->nox_out, "</%s%s%s>\n",
		    prefix ?: "", prefix ? ":" : "", name);
	else
	    fprintf(xp->nox_out, "%*s</%s%s%s>\n", xp->nox_indent, "",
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
	fprintf(xp->nox_out, "<!-- end of output>\n");
    xp->nox_last = NUS_TYPE_EOF;

    return ferror(xp->nox_out) ? -1 : 0;
}

/*
 * Errors go to stderr, not to the output file, in the same form as
 * nus_source_failure().
 */
static void
nus_output_xml_error (NUS_OUTPUT_ERROR_ARGS)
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
    .nof_error       = nus_output_xml_error,
    .nof_free        = nus_output_xml_free,
};

int
nus_output_xml_init (nus_output_t *sinkp, FILE *out,
		     const nus_output_xml_opts_t *optsp)
{
    nus_output_xml_t *xp = calloc(1, sizeof(*xp));
    if (xp == NULL)
	return -1;

    xp->nox_out = out;
    xp->nox_incr = 3;
    if (optsp) {
	xp->nox_encoding = optsp->noxo_encoding;
	xp->nox_incr = optsp->noxo_indent;
	xp->nox_debug = optsp->noxo_debug;
    }

    sinkp->no_funcs = &nus_output_xml_funcs;
    sinkp->no_opaque = xp;
    return 0;
}
