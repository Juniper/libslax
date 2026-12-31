/*
 * Copyright (c) 2016, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer, August 2026
 *
 * User-visible error and warning reporting in C compiler message format.
 */

#include <stdio.h>
#include <stdarg.h>

#include <libpsu/psucommon.h>
#include <libpsu/psuthread.h>
#include <libpsu/psuerror.h>

static THREAD_GLOBAL(psu_error_callback_t) psu_error_callback;
static THREAD_GLOBAL(void *) psu_error_callback_data;

void
psu_error_set_callback (psu_error_callback_t func, void *opaque)
{
    psu_error_callback = func;
    psu_error_callback_data = opaque;
}

/*
 * Common emitter: format the message, prepend location and severity label,
 * then hand off to the callback or write directly to stderr.
 */
static void
psu_emit (const char *filename, int line, int is_warning,
          const char *fmt, va_list vap)
{
    char msgbuf[2048];
    vsnprintf(msgbuf, sizeof(msgbuf), fmt, vap);

    if (psu_error_callback) {
        psu_error_callback(psu_error_callback_data,
                           filename, line, is_warning, msgbuf);
        return;
    }

    const char *severity = is_warning ? "warning" : "error";
    if (filename && filename[0] != '\0' && line > 0)
        fprintf(stderr, "%s:%d: %s: %s\n", filename, line, severity, msgbuf);
    else if (filename && filename[0] != '\0')
        fprintf(stderr, "%s: %s: %s\n", filename, severity, msgbuf);
    else
        fprintf(stderr, "%s: %s\n", severity, msgbuf);
}

void
psu_errorv (const char *filename, int line, const char *fmt, va_list vap)
{
    psu_emit(filename, line, 0, fmt, vap);
}

void
psu_error (const char *filename, int line, const char *fmt, ...)
{
    va_list vap;
    va_start(vap, fmt);
    psu_emit(filename, line, 0, fmt, vap);
    va_end(vap);
}

void
psu_warningv (const char *filename, int line, const char *fmt, va_list vap)
{
    psu_emit(filename, line, 1, fmt, vap);
}

void
psu_warning (const char *filename, int line, const char *fmt, ...)
{
    va_list vap;
    va_start(vap, fmt);
    psu_emit(filename, line, 1, fmt, vap);
    va_end(vap);
}

/*
 * Holds the pending "consider" (hint) text between a psu_complain_consider()
 * call and the psu_complain() that consumes it.  See the doc comment on
 * both in psuerror.h.
 */
static THREAD_GLOBAL(char) psu_complain_consider_buf[256];
static THREAD_GLOBAL(int) psu_complain_consider_set;

void
psu_complain_considerv (const char *fmt, va_list vap)
{
    vsnprintf(psu_complain_consider_buf, sizeof(psu_complain_consider_buf),
	       fmt, vap);
    psu_complain_consider_set = 1;
}

void
psu_complain_consider (const char *fmt, ...)
{
    va_list vap;
    va_start(vap, fmt);
    psu_complain_considerv(fmt, vap);
    va_end(vap);
}

/* The pending "note" text, as for "consider" */
static THREAD_GLOBAL(char) psu_complain_note_buf[2048];
static THREAD_GLOBAL(int) psu_complain_note_set;

void
psu_complain_notev (const char *fmt, va_list vap)
{
    vsnprintf(psu_complain_note_buf, sizeof(psu_complain_note_buf),
	       fmt, vap);
    psu_complain_note_set = 1;
}

void
psu_complain_note (const char *fmt, ...)
{
    va_list vap;
    va_start(vap, fmt);
    psu_complain_notev(fmt, vap);
    va_end(vap);
}

void
psu_complainv (const char *filename, int line, int col, int is_warning,
	       const char *source_line, const char *fmt, va_list vap)
{
    char msgbuf[2048];
    vsnprintf(msgbuf, sizeof(msgbuf), fmt, vap);

    const char *consider = psu_complain_consider_set
	? psu_complain_consider_buf : NULL;
    const char *note = psu_complain_note_set ? psu_complain_note_buf : NULL;

    if (psu_error_callback) {
	/*
	 * The plain callback only knows filename/line/is_warning/msg; the
	 * richer location (col), source line, and consider hint have no
	 * home in that older signature, so callers wanting them must use
	 * psu_complain() without a callback installed (stderr output).
	 */
	psu_error_callback(psu_error_callback_data, filename, line,
			   is_warning == PSU_COMPLAIN_WARNING, msgbuf);
	psu_complain_consider_set = 0;
	psu_complain_note_set = 0;
	return;
    }

    const char *severity = (is_warning == PSU_COMPLAIN_WARNING) ? "warning"
	: (is_warning == PSU_COMPLAIN_FATAL) ? "fatal error" : "error";
    int gutter = 0;
    if (filename && filename[0] != '\0' && line > 0) {
	if (col > 0)
	    fprintf(stderr, "%s:%d:%d: %s: %s\n",
		    filename, line, col, severity, msgbuf);
	else
	    fprintf(stderr, "%s:%d: %s: %s\n", filename, line, severity, msgbuf);
    } else if (filename && filename[0] != '\0') {
	fprintf(stderr, "%s: %s: %s\n", filename, severity, msgbuf);
    } else {
	fprintf(stderr, "%s: %s\n", severity, msgbuf);
    }

    if (source_line != NULL) {
	char linebuf[32];
	snprintf(linebuf, sizeof(linebuf), "%d", line > 0 ? line : 0);
	gutter = (int) strlen(linebuf);

	fprintf(stderr, "%*s | %s\n", gutter, linebuf, source_line);

	if (col > 0) {
	    /*
	     * Copy tabs from the source line into the padding, so the
	     * caret lands under its column however tabs are expanded.
	     */
	    const char *sp = source_line;
	    int i;

	    fprintf(stderr, "%*s | ", gutter, "");
	    for (i = 1; i < col; i++) {
		fputc((*sp == '\t') ? '\t' : ' ', stderr);
		if (*sp != '\0')
		    sp += 1;
	    }
	    fputs("^\n", stderr);
	}
    }

    /* A note sits under the gutter's bar, as xsltReportFatalError's */
    if (note != NULL)
	fprintf(stderr, "%*snote: %s\n", gutter ? gutter + 1 : 0, "", note);

    if (consider != NULL)
	fprintf(stderr, "consider: %s\n", consider);

    psu_complain_consider_set = 0;
    psu_complain_note_set = 0;
}

void
psu_complain (const char *filename, int line, int col, int is_warning,
	      const char *source_line, const char *fmt, ...)
{
    va_list vap;
    va_start(vap, fmt);
    psu_complainv(filename, line, col, is_warning, source_line, fmt, vap);
    va_end(vap);
}
