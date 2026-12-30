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
 * nus_output -- the API for making output.
 *
 * Everything that makes output calls the callbacks of a sink.  A sink
 * is two pointers: a pointer to a shared, constant funcs structure
 * holding the callbacks (and a name for debugging), and an opaque
 * pointer for that sink's own state.  Every sink of one kind points
 * at the same funcs structure.  One kind writes XML to a file; another
 * (later) builds a fragment in the store; the fan-out kind passes
 * each event to a list of other sinks.  The code making the output
 * doesn't know which kind it has.
 *
 * Callers don't call the funcs directly; they use a writer
 * (nus_output_writer_t), which keeps the stack of open elements and
 * the end-of-attributes state, so every sink sees the same
 * well-formed event stream:
 *
 *   start (open (ns | attrib | attrib_raw)* end_attribs?
 *              (text | comment | pi | open ... close)* close)* finish
 *
 * end_attribs is sent before the first child of an element; an
 * element that closes with no children gets no end_attribs, so a sink
 * can write it as an empty element.  A NULL callback means the sink
 * ignores that event.  Callbacks return 0 on success and -1 on
 * failure.
 *
 * See build/plans/back-on-track.rst, B.1.
 */

#ifndef LIBSLAX_NUS_OUTPUT_H
#define LIBSLAX_NUS_OUTPUT_H

#include <stdio.h>
#include <stddef.h>

#include <libpsu/psucommon.h>
#include <libxo/xo_buf.h>
#include <libnus/nus_output_stream.h>

#define NUS_OUTPUT_FUNCS_VERSION	1

/*
 * Flags for the text callback.  Text is always decoded; writers
 * escape it.  UNESC marks text from the input document.
 *
 * The text's data type (BACK_DATA_TYPE_*) rides in the flags, for
 * sinks that keep it (the store, and so JSON).  Text written by
 * value-of carries its value's type; a copy carries its element's
 * type on the element's first content text.  The store gives the
 * type to the open element if this is its first content, and
 * otherwise marks it BACK_DATA_TYPE_STRING, as xsltValueOf() does.
 * The open callback's flags carry an element's own type in the same
 * bits, so a copy of an empty typed element keeps its type.
 * NUS_OUTPUT_TEXT_NOESC is disable-output-escaping: the XML writer
 * writes the text as is, and the store keeps the mark for copies.
 */
#define NUS_OUTPUT_TEXT_UNESC	(1<<0) /* Text is input document text */
#define NUS_OUTPUT_TEXT_TYPE_SHIFT 1	/* Data type bits */
#define NUS_OUTPUT_TEXT_TYPE_MASK (7<<NUS_OUTPUT_TEXT_TYPE_SHIFT)
#define NUS_OUTPUT_TEXT_NOESC	(1<<4) /* Write without escaping */

/* Make text flags carrying "_type", or get the type from "_flags" */
#define NUS_OUTPUT_TEXT_TYPE(_type) \
    (((unsigned) (_type) << NUS_OUTPUT_TEXT_TYPE_SHIFT) \
     & NUS_OUTPUT_TEXT_TYPE_MASK)
#define NUS_OUTPUT_TEXT_TYPE_OF(_flags) \
    (((_flags) & NUS_OUTPUT_TEXT_TYPE_MASK) >> NUS_OUTPUT_TEXT_TYPE_SHIFT)

/* Severity for the error callback */
typedef enum nus_output_severity_e {
    NUS_OUTPUT_SEV_MESSAGE = 0,	/* xsl:message (not an error) */
    NUS_OUTPUT_SEV_WARNING,	/* Keep going */
    NUS_OUTPUT_SEV_ERROR,	/* Something failed; keep going if we can */
    NUS_OUTPUT_SEV_FATAL,	/* The run stops */
} nus_output_severity_t;

/* Where an error happened; any field can be zero/NULL */
typedef struct nus_output_loc_s {
    const char *nol_filename;	/* Input file name */
    unsigned nol_line;		/* Line number (0 = unknown) */
    unsigned nol_offset;	/* Offset in the line or file */
} nus_output_loc_t;

/*
 * Argument lists for the callbacks, one macro per callback, so that
 * adding an argument means changing only the macro (and the callers).
 * An implementation is declared with its macro:
 *
 *     static int
 *     my_sink_open (NUS_OUTPUT_OPEN_ARGS)
 *
 * Every callback gets the sink's opaque pointer.  "prefix" and "uri"
 * are the namespace of a name; either can be NULL.  An element's
 * "uri" is NULL when it isn't known, "" for no namespace.  The _PASS macros
 * are the same lists without "opaque", for a sink (such as fan-out)
 * that hands an event on to other sinks.
 */
#define NUS_OUTPUT_START_ARGS \
    void *opaque UNUSED
#define NUS_OUTPUT_START_PASS

#define NUS_OUTPUT_OPEN_ARGS \
    void *opaque UNUSED, const char *prefix UNUSED, \
    const char *uri UNUSED, const char *name UNUSED, unsigned flags UNUSED
#define NUS_OUTPUT_OPEN_PASS , prefix, uri, name, flags

#define NUS_OUTPUT_NS_ARGS \
    void *opaque UNUSED, const char *prefix UNUSED, const char *uri UNUSED
#define NUS_OUTPUT_NS_PASS , prefix, uri

#define NUS_OUTPUT_ATTRIB_ARGS \
    void *opaque UNUSED, const char *prefix UNUSED, \
    const char *uri UNUSED, const char *name UNUSED, \
    const char *value UNUSED
#define NUS_OUTPUT_ATTRIB_PASS , prefix, uri, name, value

#define NUS_OUTPUT_ATTRIB_RAW_ARGS \
    void *opaque UNUSED, const char *text UNUSED
#define NUS_OUTPUT_ATTRIB_RAW_PASS , text

#define NUS_OUTPUT_END_ATTRIBS_ARGS \
    void *opaque UNUSED
#define NUS_OUTPUT_END_ATTRIBS_PASS

#define NUS_OUTPUT_TEXT_ARGS \
    void *opaque UNUSED, const char *data UNUSED, size_t len UNUSED, \
    unsigned flags UNUSED
#define NUS_OUTPUT_TEXT_PASS , data, len, flags

#define NUS_OUTPUT_COMMENT_ARGS \
    void *opaque UNUSED, const char *data UNUSED
#define NUS_OUTPUT_COMMENT_PASS , data

#define NUS_OUTPUT_PI_ARGS \
    void *opaque UNUSED, const char *target UNUSED, const char *data UNUSED
#define NUS_OUTPUT_PI_PASS , target, data

#define NUS_OUTPUT_CLOSE_ARGS \
    void *opaque UNUSED, const char *prefix UNUSED, \
    const char *uri UNUSED, const char *name UNUSED
#define NUS_OUTPUT_CLOSE_PASS , prefix, uri, name

#define NUS_OUTPUT_FINISH_ARGS \
    void *opaque UNUSED
#define NUS_OUTPUT_FINISH_PASS

#define NUS_OUTPUT_ERROR_ARGS \
    void *opaque UNUSED, nus_output_severity_t sev UNUSED, \
    const nus_output_loc_t *locp UNUSED, const char *msg UNUSED
#define NUS_OUTPUT_ERROR_PASS , sev, locp, msg

#define NUS_OUTPUT_FREE_ARGS \
    void *opaque UNUSED
#define NUS_OUTPUT_FREE_PASS

typedef int (*nus_output_start_fn_t)(NUS_OUTPUT_START_ARGS);
typedef int (*nus_output_open_fn_t)(NUS_OUTPUT_OPEN_ARGS);
typedef int (*nus_output_ns_fn_t)(NUS_OUTPUT_NS_ARGS);
typedef int (*nus_output_attrib_fn_t)(NUS_OUTPUT_ATTRIB_ARGS);
typedef int (*nus_output_attrib_raw_fn_t)(NUS_OUTPUT_ATTRIB_RAW_ARGS);
typedef int (*nus_output_end_attribs_fn_t)(NUS_OUTPUT_END_ATTRIBS_ARGS);
typedef int (*nus_output_text_fn_t)(NUS_OUTPUT_TEXT_ARGS);
typedef int (*nus_output_comment_fn_t)(NUS_OUTPUT_COMMENT_ARGS);
typedef int (*nus_output_pi_fn_t)(NUS_OUTPUT_PI_ARGS);
typedef int (*nus_output_close_fn_t)(NUS_OUTPUT_CLOSE_ARGS);
typedef int (*nus_output_finish_fn_t)(NUS_OUTPUT_FINISH_ARGS);
typedef void (*nus_output_error_fn_t)(NUS_OUTPUT_ERROR_ARGS);
typedef void (*nus_output_free_fn_t)(NUS_OUTPUT_FREE_ARGS);

/* The callbacks for one kind of sink */
typedef struct nus_output_funcs_s {
    unsigned nof_version;	/* NUS_OUTPUT_FUNCS_VERSION */
    const char *nof_name;	/* Developer-friendly name ("xml") */

    nus_output_start_fn_t nof_start;
    nus_output_open_fn_t nof_open;
    nus_output_ns_fn_t nof_ns;
    nus_output_attrib_fn_t nof_attrib;
    nus_output_attrib_raw_fn_t nof_attrib_raw;
    nus_output_end_attribs_fn_t nof_end_attribs;
    nus_output_text_fn_t nof_text;
    nus_output_comment_fn_t nof_comment;
    nus_output_pi_fn_t nof_pi;
    nus_output_close_fn_t nof_close;
    nus_output_finish_fn_t nof_finish;
    nus_output_error_fn_t nof_error;
    nus_output_free_fn_t nof_free; /* Release the sink's state */
} nus_output_funcs_t;

/* A sink: shared funcs plus this sink's state */
typedef struct nus_output_s {
    const nus_output_funcs_t *no_funcs; /* Callbacks (shared, constant) */
    void *no_opaque;		/* This sink's state */
} nus_output_t;

static inline const char *
nus_output_name (const nus_output_t *sinkp)
{
    return (sinkp && sinkp->no_funcs && sinkp->no_funcs->nof_name)
	? sinkp->no_funcs->nof_name : "unknown";
}

/* Release a sink's state (via nof_free) and clear it */
void
nus_output_free (nus_output_t *sinkp);

/*
 * A namespace declaration or attribute held for the open element.
 * Its strings are in nwr_pend_buf from nopd_off: "prefix\0uri\0" for
 * NUS_OUTPUT_PEND_NS, "prefix\0uri\0name\0value\0" for _ATTRIB,
 * and "text\0" for _RAW, which is attribute text copied from input.
 */
#define NUS_OUTPUT_PEND_NS	1
#define NUS_OUTPUT_PEND_ATTRIB	2
#define NUS_OUTPUT_PEND_RAW	3

typedef struct nus_output_pend_s {
    unsigned nopd_kind;		/* NUS_OUTPUT_PEND_* */
    size_t nopd_off;		/* Its strings, in nwr_pend_buf */
} nus_output_pend_t;

/*
 * The writer: the engine side of a sink.  It records each open
 * element so close needs no name, and sends end_attribs before the
 * first child.  The open element's attributes are held until then, so
 * a later one with the same name replaces an earlier one in place.  Names are copied into nwr_names, since the caller's
 * strings may live in an mmap that can move.  Namespace declarations
 * are kept there too, after their element's names, so a close drops
 * them with the element; nus_output_ns_lookup() finds the one in
 * scope for a prefix.
 */
typedef struct nus_output_writer_s {
    nus_output_t nwr_sink;	/* The sink we write to */
    unsigned nwr_depth;		/* Number of open elements */
    unsigned nwr_attribs_open;	/* Open element can still take attribs */
    unsigned nwr_failed;		/* A callback has failed */
    char *nwr_names;		/* Packed "prefix\0uri\0name\0" per depth */
    size_t nwr_names_len;	/* Bytes in use */
    size_t nwr_names_size;	/* Bytes allocated */
    size_t *nwr_offsets;		/* Start of each depth in nwr_names */
    unsigned nwr_offsets_size;	/* Slots allocated */
    size_t *nwr_ns;		/* "prefix\0uri\0" in nwr_names, per decl */
    unsigned nwr_ns_count;	/* Declarations in scope */
    unsigned nwr_ns_size;	/* Slots allocated */
    nus_output_pend_t *nwr_pend;	/* Held for the open element, in order */
    unsigned nwr_pend_count;	/* Entries in use */
    unsigned nwr_pend_size;	/* Entries allocated */
    char *nwr_pend_buf;		/* The held entries' strings */
    size_t nwr_pend_len;		/* Bytes in use */
    size_t nwr_pend_buf_size;	/* Bytes allocated */
} nus_output_writer_t;

void
nus_output_writer_init (nus_output_writer_t *wrp, const nus_output_t *sinkp);

void
nus_output_writer_cleanup (nus_output_writer_t *wrp);

int nus_output_start(nus_output_writer_t *wrp);
int nus_output_open(nus_output_writer_t *wrp, const char *prefix,
		    const char *uri, const char *name, unsigned flags);
int nus_output_ns(nus_output_writer_t *wrp, const char *prefix,
		  const char *uri);
int nus_output_attrib(nus_output_writer_t *wrp, const char *prefix,
		      const char *uri, const char *name, const char *value);
int nus_output_attrib_raw(nus_output_writer_t *wrp, const char *text);
int nus_output_end_attribs(nus_output_writer_t *wrp);
int nus_output_text(nus_output_writer_t *wrp, const char *data, size_t len,
		    unsigned flags);

/*
 * Return the XML escape for "ch" in text (attrib == 0) or in an
 * attribute value (attrib != 0), or NULL if it needs none.
 */
const char *nus_output_escape_char(int ch, int attrib);

/*
 * Append name="value" to the attribute string in "xbp", as
 * pin_insert_open() parses it, with the value escaped.
 */
void
nus_output_append_attrib (xo_buffer_t *xbp, const char *name,
			  const char *value);

int nus_output_comment(nus_output_writer_t *wrp, const char *data);
int nus_output_pi(nus_output_writer_t *wrp, const char *target,
		  const char *data);
int nus_output_close(nus_output_writer_t *wrp);
int nus_output_finish(nus_output_writer_t *wrp);

/*
 * The URI that "prefix" (NULL for the default namespace) is bound to
 * in the output's current scope, or NULL if none is.  The string is
 * the writer's; it lasts until the declaring element closes.
 */
const char *
nus_output_ns_lookup (nus_output_writer_t *wrp, const char *prefix);

void nus_output_error(nus_output_writer_t *wrp, nus_output_severity_t sev,
		      const nus_output_loc_t *locp, const char *fmt, ...);

/*
 * The fan-out sink passes each event to every sink in its list, in
 * order.  nus_output_fanout_add() takes over the added sink; freeing
 * the fan-out sink frees them all.
 */
int
nus_output_fanout_init (nus_output_t *sinkp);

int
nus_output_fanout_add (nus_output_t *fanoutp, const nus_output_t *sinkp);

unsigned
nus_output_fanout_count (const nus_output_t *fanoutp);

/*
 * The destination stack: output goes to the top writer.  The bottom
 * is the result (the fan-out of the attached sinks); later, a
 * variable with a content body pushes a store sink for the length of
 * that body.
 */
typedef struct nus_output_stack_s {
    nus_output_writer_t *nos_writers; /* Writers, bottom first */
    unsigned nos_depth;		/* Writers in use */
    unsigned nos_size;		/* Writers allocated */
} nus_output_stack_t;

void
nus_output_stack_init (nus_output_stack_t *stackp);

void
nus_output_stack_cleanup (nus_output_stack_t *stackp);

nus_output_writer_t *
nus_output_stack_push (nus_output_stack_t *stackp, const nus_output_t *sinkp);

void
nus_output_stack_pop (nus_output_stack_t *stackp);

static inline nus_output_writer_t *
nus_output_stack_top (nus_output_stack_t *stackp)
{
    return stackp->nos_depth
	? &stackp->nos_writers[stackp->nos_depth - 1] : NULL;
}

/*
 * The XML sink writes to a stream, which it doesn't close or free;
 * nus_output_xml_init() is the same over a FILE stream.  With no
 * options, it indents by 3 and writes no XML declaration.  An indent
 * of 0 is flat: no newlines or indentation.
 */
#define NUS_OUTPUT_XML_INDENT 3	/* Spaces per level, by default */

typedef struct nus_output_xml_opts_s {
    const char *noxo_encoding;	/* Write an XML declaration (NULL = don't) */
    unsigned noxo_indent;	/* Spaces per level (0 = flat) */
    unsigned noxo_debug;	/* Write debug comments */
} nus_output_xml_opts_t;

int
nus_output_xml_init_stream (nus_output_t *sinkp,
                            const nus_output_stream_t *streamp,
                            const nus_output_xml_opts_t *optsp);

int
nus_output_xml_init (nus_output_t *sinkp, FILE *out,
		     const nus_output_xml_opts_t *optsp);

/*
 * The text sink writes text events unescaped to a stream, which it
 * doesn't close or free, and ignores every other event.
 */
int
nus_output_text_init_stream (nus_output_t *sinkp,
                             const nus_output_stream_t *streamp);

/*
 * The JSON sink keeps the whole result in a fragment in "pwp", then
 * writes it as JSON to a stream, which it doesn't close or free.
 * "indent" is the spaces per level for newlines and indentation, or
 * 0 for one line.
 */
#define NUS_OUTPUT_JSON_INDENT 4 /* Spaces per level, as jsonwriter.c */

struct nus_workspace_s;

int
nus_output_json_init_stream (nus_output_t *sinkp,
                             const nus_output_stream_t *streamp,
                             struct nus_workspace_s *pwp, unsigned indent);

/*
 * An error callback for sinks whose output isn't the place for
 * errors: it writes "file:line:(offset): severity: msg" to stderr.
 */
void
nus_output_error_stderr (NUS_OUTPUT_ERROR_ARGS);

#endif /* LIBSLAX_NUS_OUTPUT_H */
