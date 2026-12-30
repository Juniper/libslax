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
 * nus_output_json -- the JSON sink: keeps the whole result in a store
 * fragment, then writes it as JSON at finish.  The rules are those of
 * libslax's jsonwriter.c, so "--pin" and "--run" write the same
 * bytes:
 *
 * - the top element isn't written; its children are members of the
 *   top object (or array, with type="array");
 * - children are grouped by name (the "name" attribute, else the
 *   element name) in first-seen order, and a group of more than one
 *   becomes an array, even when its members are not adjacent;
 * - "type" is "number", "true", "false", "null" (written bare),
 *   "array" or "member";
 * - an element with no element, comment or PI children is a string,
 *   unless it has no "type" and its data type is a number or boolean,
 *   which is written bare.
 *
 * A member can't be written until its parent closes, since a later
 * sibling with the same name makes it an array, and the top element
 * is every member's parent, so nothing can be written early.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "slaxconfig.h"
#include <libpsu/psucommon.h>
#include <parrotdb/pacommon.h>
#include <parrotdb/paconfig.h>
#include <parrotdb/pammap.h>
#include <parrotdb/pafixed.h>
#include <parrotdb/paarb.h>
#include <parrotdb/paistr.h>
#include <parrotdb/papat.h>
#include <libxo/xo_buf.h>
#include <libnus/nus_common.h>
#include <libnus/nus_workspace.h>
#include <libnus/nus_source.h>
#include <libnus/nus_output.h>
#include <libnus/nus_output_store.h>
#include <libnus/nus_output_stream.h>

#define NUS_OUTPUT_JSON_INDENT	4 /* Spaces per level, as jsonwriter.c */

/* Flags for the writing functions, as JWF_* in jsonwriter.c */
#define NOJF_ARRAY	(1<<0)	/* Inside an array: members have no names */
#define NOJF_NOCOMMA	(1<<1)	/* Last of its list: no trailing comma */

#define NOJ_NEWL_INDENT	1	/* Indent after this line */
#define NOJ_NEWL_OUTDENT (-1)	/* Outdent this line */

typedef struct nus_output_json_s {
    nus_output_stream_t nojs_stream; /* Where we write (not ours) */
    nus_workspace_t *nojs_workp; /* Holds the fragment */
    nus_node_id_t nojs_root;	/* The fragment: the whole result */
    nus_output_t nojs_store;	/* Store sink building nojs_root */
    xo_buffer_t nojs_line;	/* The line being built */
    unsigned nojs_pretty;	/* Newlines and indentation */
    int nojs_level;		/* Indent level of the next line */
    unsigned nojs_failed;	/* A write to nojs_stream has failed */
} nus_output_json_t;

/* Children of one element that share a name, in document order */
typedef struct nus_output_json_group_s {
    char *nojg_name;		/* The shared name (ours) */
    nus_node_id_t *nojg_nodes;	/* The elements */
    unsigned nojg_count;	/* Entries in use */
    unsigned nojg_max;		/* Entries allocated */
} nus_output_json_group_t;

typedef struct nus_output_json_groups_s {
    nus_output_json_group_t *nojgs_groups; /* First-seen order */
    unsigned nojgs_count;	/* Groups in use */
    unsigned nojgs_max;		/* Groups allocated */
} nus_output_json_groups_t;

static int
nus_output_json_write_children (nus_output_json_t *jsp, nus_node_t *parentp,
				unsigned flags);

static void
nus_output_json_puts (nus_output_json_t *jsp, const char *str)
{
    xo_buf_append_str(&jsp->nojs_line, str);
}

/*
 * Append "str" with the escapes jsonwriter.c uses; a control
 * character with no short escape becomes \u00XX.
 */
static void
nus_output_json_escape (nus_output_json_t *jsp, const char *str)
{
    xo_buffer_t *xbp = &jsp->nojs_line;

    for (const char *cp = str; cp && *cp; cp++) {
	char esc;

	switch (*cp) {
	case '\b':
	    esc = 'b';
	    break;

	case '\n':
	    esc = 'n';
	    break;

	case '\r':
	    esc = 'r';
	    break;

	case '\t':
	    esc = 't';
	    break;

	case '\f':
	    esc = 'f';
	    break;

	case '"':
	case '\\':
	    esc = *cp;
	    break;

	default:
	    if ((unsigned char) *cp < 0x20) {
		char hex[sizeof("\\u0000")];

		snprintf(hex, sizeof(hex), "\\u%04x", (unsigned char) *cp);
		xo_buf_append_str(xbp, hex);

	    } else
		xo_buf_append(xbp, cp, 1);
	    continue;
	}

	char pair[2] = { '\\', esc };
	xo_buf_append(xbp, pair, sizeof(pair));
    }
}

/*
 * End the current line.  An outdent applies to this line, an indent
 * to the next one, as slaxWriteNewline() does.
 */
static void
nus_output_json_newline (nus_output_json_t *jsp, int change)
{
    xo_buffer_t *xbp = &jsp->nojs_line;

    if (change < 0)
	jsp->nojs_level += change;

    unsigned width = jsp->nojs_level > 0
	? jsp->nojs_level * NUS_OUTPUT_JSON_INDENT : 0;
    if (nus_output_stream_printf(&jsp->nojs_stream, "%*s", width, "") < 0
	    || nus_output_stream_write(&jsp->nojs_stream, xbp->xb_bufp,
				       xo_buf_len(xbp)) < 0
	    || nus_output_stream_puts(&jsp->nojs_stream, "\n") < 0)
	jsp->nojs_failed = 1;

    if (change > 0)
	jsp->nojs_level += change;

    xo_buf_reset(xbp);
}

/* A newline when pretty, else a space */
static void
nus_output_json_break (nus_output_json_t *jsp, int change)
{
    if (jsp->nojs_pretty)
	nus_output_json_newline(jsp, change);
    else
	nus_output_json_puts(jsp, " ");
}

/*
 * Return the first child of "nodep" (an element or root), or NULL.
 * nus_output_json_next() returns the next one.  A last child's
 * nn_next leads back up, to a node no deeper than its parent.
 */
static nus_node_t *
nus_output_json_first (nus_output_json_t *jsp, nus_node_t *nodep)
{
    nus_node_t *childp = nus_node_addr(jsp->nojs_workp,
				       nus_node_child(nodep));

    return (childp && childp->nn_depth > nodep->nn_depth) ? childp : NULL;
}

static nus_node_t *
nus_output_json_next (nus_output_json_t *jsp, nus_node_t *parentp,
		      nus_node_t *childp)
{
    nus_node_t *nextp = nus_node_addr(jsp->nojs_workp, childp->nn_next);

    return (nextp && nextp->nn_depth > parentp->nn_depth) ? nextp : NULL;
}

/*
 * Find "name" in a raw attribute string (as copied from the input),
 * and put its decoded value in "xbp".  Returns the value or NULL.
 */
static const char *
nus_output_json_atstr (const char *raw, const char *name, xo_buffer_t *xbp)
{
    static const char ws[] = " \t\r\n";
    size_t nlen = strlen(name);
    const char *cp = raw;

    for (;;) {
	cp += strspn(cp, ws);
	if (*cp == '\0')
	    return NULL;

	const char *np = cp;
	cp += strcspn(cp, "= \t\r\n");
	size_t len = cp - np;

	cp += strspn(cp, ws);
	if (*cp != '=')		/* Not an attribute; give up */
	    return NULL;

	cp += 1;
	cp += strspn(cp, ws);
	if (*cp != '"' && *cp != '\'')
	    return NULL;

	const char *ep = strchr(cp + 1, *cp);
	if (ep == NULL)
	    return NULL;

	if (len == nlen && memcmp(np, name, nlen) == 0) {
	    size_t vlen = ep - (cp + 1);

	    xo_buf_reset(xbp);
	    if (!xo_buf_has_room(xbp, vlen + 1))
		return NULL;

	    memcpy(xbp->xb_bufp, cp + 1, vlen);
	    vlen = nus_source_unescape(NULL, xbp->xb_bufp, vlen);
	    xbp->xb_bufp[vlen] = '\0';
	    xbp->xb_curp = xbp->xb_bufp + vlen;
	    return xbp->xb_bufp;
	}

	cp = ep + 1;
    }
}

/*
 * Return the value of the attribute "name" on "eltp", or NULL.  A
 * value from a raw attribute string is decoded into "xbp".
 */
static const char *
nus_output_json_attrib (nus_output_json_t *jsp, nus_node_t *eltp,
			const char *name, xo_buffer_t *xbp)
{
    nus_workspace_t *pwp = jsp->nojs_workp;

    for (nus_node_t *childp = nus_output_json_first(jsp, eltp); childp;
	    childp = nus_output_json_next(jsp, eltp, childp)) {
	const char *str;

	switch (childp->nn_type) {
	case NUS_TYPE_ATTRIB:
	    str = nus_namepool_string(pwp, childp->nn_name);
	    if (str && strcmp(str, name) == 0)
		return nus_textpool_string(pwp, childp->nn_contents) ?: "";
	    break;

	case NUS_TYPE_ATSTR:
	    str = nus_textpool_string(pwp, childp->nn_contents);
	    str = str ? nus_output_json_atstr(str, name, xbp) : NULL;
	    if (str)
		return str;
	    break;

	case NUS_TYPE_NS:
	    break;

	default:
	    return NULL;	/* Attributes come first */
	}
    }

    return NULL;
}

/* The member name of "eltp": its "name" attribute, else its name */
static const char *
nus_output_json_name (nus_output_json_t *jsp, nus_node_t *eltp,
		      xo_buffer_t *xbp)
{
    const char *name = nus_output_json_attrib(jsp, eltp, "name", xbp);
    if (name == NULL)
	name = nus_namepool_string(jsp->nojs_workp, eltp->nn_name);

    return name;
}

/*
 * Does "eltp" have children other than text and attributes?  (In
 * libxml2's terms, a non-text child node.)
 */
static int
nus_output_json_has_children (nus_output_json_t *jsp, nus_node_t *eltp)
{
    for (nus_node_t *childp = nus_output_json_first(jsp, eltp); childp;
	    childp = nus_output_json_next(jsp, eltp, childp)) {
	switch (childp->nn_type) {
	case NUS_TYPE_ATTRIB:
	case NUS_TYPE_ATSTR:
	case NUS_TYPE_NS:
	case NUS_TYPE_TEXT:
	case NUS_TYPE_UNESC:
	    break;

	default:
	    return TRUE;
	}
    }

    return FALSE;
}

/*
 * Put the text that starts the content of "eltp" into "xbp", and
 * return it, or NULL if the content doesn't start with text.  The
 * store can hold adjacent text nodes, which libxml2 would have merged,
 * so they are joined.
 */
static const char *
nus_output_json_value (nus_output_json_t *jsp, nus_node_t *eltp,
		       xo_buffer_t *xbp)
{
    nus_workspace_t *pwp = jsp->nojs_workp;
    int found = FALSE;

    xo_buf_reset(xbp);

    for (nus_node_t *childp = nus_output_json_first(jsp, eltp); childp;
	    childp = nus_output_json_next(jsp, eltp, childp)) {
	if (childp->nn_type == NUS_TYPE_ATTRIB
		|| childp->nn_type == NUS_TYPE_ATSTR
		|| childp->nn_type == NUS_TYPE_NS)
	    continue;

	if (childp->nn_type != NUS_TYPE_TEXT
		&& childp->nn_type != NUS_TYPE_UNESC)
	    break;

	const char *str = nus_textpool_string(pwp, childp->nn_contents);
	if (str)
	    xo_buf_append_str(xbp, str);
	found = TRUE;
    }

    if (!found)
	return NULL;

    xo_buf_force_nul(xbp);
    return xbp->xb_bufp ?: "";
}

/*
 * The text of a bare value, as jsonwriter.c's jsonBareValue(): an
 * empty one has no JSON form, so for a "true" or "false" type, the
 * type is the value; for any other, it is null.
 */
static const char *
nus_output_json_bare (const char *value, const char *type)
{
    if (value && value[strspn(value, " \t\n\r")] != '\0')
        return value;

    if (type && (strcmp(type, "true") == 0 || strcmp(type, "false") == 0))
        return type;

    return "null";
}

/* Write "name": unless inside an array */
static void
nus_output_json_member (nus_output_json_t *jsp, const char *name,
			unsigned flags)
{
    if (flags & NOJF_ARRAY)
	return;

    nus_output_json_puts(jsp, "\"");
    nus_output_json_escape(jsp, name);
    nus_output_json_puts(jsp, "\": ");
}

/*
 * Write one element as a member (or, in an array, a value).
 */
static int
nus_output_json_write_node (nus_output_json_t *jsp, nus_node_t *eltp,
			    unsigned flags)
{
    const char *comma = (flags & NOJF_NOCOMMA) ? "" : ",";
    xo_buffer_t namebuf, typebuf, valbuf;
    int rc = 0;

    flags &= ~NOJF_NOCOMMA;	/* Not passed on */

    xo_buf_init(&namebuf);
    xo_buf_init(&typebuf);
    xo_buf_init(&valbuf);

    const char *name = nus_output_json_name(jsp, eltp, &namebuf);
    const char *type = nus_output_json_attrib(jsp, eltp, "type", &typebuf);
    if (name == NULL)
	goto done;

    if (type && (strcmp(type, "number") == 0 || strcmp(type, "true") == 0
		 || strcmp(type, "false") == 0
		 || strcmp(type, "null") == 0)) {
	nus_output_json_member(jsp, name, flags);
	nus_output_json_escape(jsp, nus_output_json_bare(
		    nus_output_json_value(jsp, eltp, &valbuf), type));
	nus_output_json_puts(jsp, comma);
	nus_output_json_break(jsp, 0);
	goto done;
    }

    if (type && strcmp(type, "array") == 0) {
	nus_output_json_member(jsp, name, flags);
	nus_output_json_puts(jsp, "[");
	nus_output_json_break(jsp, NOJ_NEWL_INDENT);

	rc = nus_output_json_write_children(jsp, eltp, flags | NOJF_ARRAY);

	nus_output_json_puts(jsp, "]");
	nus_output_json_puts(jsp, comma);
	nus_output_json_break(jsp, NOJ_NEWL_OUTDENT);
	goto done;
    }

    if (type && strcmp(type, "member") == 0)
	flags |= NOJF_ARRAY;

    if (nus_output_json_has_children(jsp, eltp)) {
	nus_output_json_member(jsp, name, flags);
	nus_output_json_puts(jsp, "{");
	nus_output_json_break(jsp, NOJ_NEWL_INDENT);

	rc = nus_output_json_write_children(jsp, eltp, flags & ~NOJF_ARRAY);

	nus_output_json_puts(jsp, "}");
	nus_output_json_puts(jsp, comma);
	nus_output_json_break(jsp, NOJ_NEWL_OUTDENT);

    } else if (type == NULL
	       && back_data_type_is_bare(nus_node_data_type(eltp))) {
	/* No "type", but its data type says it's a number or boolean */
	nus_output_json_member(jsp, name, flags);
	nus_output_json_puts(jsp, nus_output_json_bare(
		    nus_output_json_value(jsp, eltp, &valbuf), NULL));
	nus_output_json_puts(jsp, comma);
	nus_output_json_break(jsp, 0);

    } else {
	nus_output_json_member(jsp, name, flags);
	nus_output_json_puts(jsp, "\"");
	nus_output_json_escape(jsp, nus_output_json_value(jsp, eltp,
							  &valbuf));
	nus_output_json_puts(jsp, "\"");
	nus_output_json_puts(jsp, comma);
	nus_output_json_break(jsp, 0);
    }

 done:
    xo_buf_cleanup(&namebuf);
    xo_buf_cleanup(&typebuf);
    xo_buf_cleanup(&valbuf);
    return rc;
}

static void
nus_output_json_groups_free (nus_output_json_groups_t *grpsp)
{
    for (unsigned i = 0; i < grpsp->nojgs_count; i++) {
	free(grpsp->nojgs_groups[i].nojg_name);
	free(grpsp->nojgs_groups[i].nojg_nodes);
    }

    free(grpsp->nojgs_groups);
}

/*
 * Add "id" to the group for "name", making the group if this is the
 * first element with that name.
 */
static int
nus_output_json_groups_add (nus_output_json_groups_t *grpsp,
			    const char *name, nus_node_id_t id)
{
    nus_output_json_group_t *grpp = NULL;

    for (unsigned i = 0; i < grpsp->nojgs_count; i++) {
	if (strcmp(grpsp->nojgs_groups[i].nojg_name, name) == 0) {
	    grpp = &grpsp->nojgs_groups[i];
	    break;
	}
    }

    if (grpp == NULL) {
	if (grpsp->nojgs_count >= grpsp->nojgs_max) {
	    unsigned max = grpsp->nojgs_max ? grpsp->nojgs_max * 2 : 8;
	    nus_output_json_group_t *newp
		= realloc(grpsp->nojgs_groups, max * sizeof(*newp));
	    if (newp == NULL)
		return -1;

	    grpsp->nojgs_groups = newp;
	    grpsp->nojgs_max = max;
	}

	grpp = &grpsp->nojgs_groups[grpsp->nojgs_count];
	bzero(grpp, sizeof(*grpp));
	grpp->nojg_name = strdup(name);
	if (grpp->nojg_name == NULL)
	    return -1;

	grpsp->nojgs_count += 1;
    }

    if (grpp->nojg_count >= grpp->nojg_max) {
	unsigned max = grpp->nojg_max ? grpp->nojg_max * 2 : 4;
	nus_node_id_t *newp = realloc(grpp->nojg_nodes, max * sizeof(*newp));
	if (newp == NULL)
	    return -1;

	grpp->nojg_nodes = newp;
	grpp->nojg_max = max;
    }

    grpp->nojg_nodes[grpp->nojg_count] = id;
    grpp->nojg_count += 1;
    return 0;
}

/*
 * Write the element children of "parentp", grouped by name.  As in
 * jsonwriter.c, a group inside an array is written as a run of
 * values with no array of its own.
 */
static int
nus_output_json_write_children (nus_output_json_t *jsp, nus_node_t *parentp,
				unsigned flags)
{
    nus_workspace_t *pwp = jsp->nojs_workp;
    nus_output_json_groups_t grps = { 0 };
    xo_buffer_t namebuf;
    int rc = 0;

    xo_buf_init(&namebuf);

    nus_node_id_t id = nus_node_child(parentp);
    for (nus_node_t *childp = nus_output_json_first(jsp, parentp); childp;
	    childp = nus_output_json_next(jsp, parentp, childp)) {
	if (childp->nn_type == NUS_TYPE_ELT) {
	    const char *name = nus_output_json_name(jsp, childp, &namebuf);
	    if (name && nus_output_json_groups_add(&grps, name, id) < 0) {
		rc = -1;
		goto done;
	    }
	}

	id = childp->nn_next;
    }

    for (unsigned i = 0; i < grps.nojgs_count; i++) {
	nus_output_json_group_t *grpp = &grps.nojgs_groups[i];
	int last_group = (i + 1 == grps.nojgs_count);

	if (grpp->nojg_count == 1) {
	    nus_node_t *eltp = nus_node_addr(pwp, grpp->nojg_nodes[0]);
	    rc = nus_output_json_write_node(jsp, eltp, flags
					    | (last_group ? NOJF_NOCOMMA : 0));
	    if (rc < 0)
		goto done;
	    continue;
	}

	if (!(flags & NOJF_ARRAY)) {
	    nus_output_json_member(jsp, grpp->nojg_name, flags);
	    nus_output_json_puts(jsp, "[");
	    nus_output_json_break(jsp, NOJ_NEWL_INDENT);
	}

	for (unsigned j = 0; j < grpp->nojg_count; j++) {
	    nus_node_t *eltp = nus_node_addr(pwp, grpp->nojg_nodes[j]);
	    unsigned nocomma = (j + 1 == grpp->nojg_count) ? NOJF_NOCOMMA : 0;

	    rc = nus_output_json_write_node(jsp, eltp,
					    flags | NOJF_ARRAY | nocomma);
	    if (rc < 0)
		goto done;
	}

	if (!(flags & NOJF_ARRAY)) {
	    nus_output_json_puts(jsp, last_group ? "]" : "],");
	    nus_output_json_break(jsp, NOJ_NEWL_OUTDENT);
	}
    }

 done:
    nus_output_json_groups_free(&grps);
    xo_buf_cleanup(&namebuf);
    return rc;
}

/*
 * Write the result: the first element under the fragment root is the
 * top object (or array); a result with no element writes nothing.
 */
static int
nus_output_json_write (nus_output_json_t *jsp)
{
    nus_node_t *rootp = nus_node_addr(jsp->nojs_workp, jsp->nojs_root);
    nus_node_t *topp = NULL;
    xo_buffer_t typebuf;
    unsigned flags = 0;

    if (rootp == NULL)
	return -1;

    for (nus_node_t *childp = nus_output_json_first(jsp, rootp); childp;
	    childp = nus_output_json_next(jsp, rootp, childp)) {
	if (childp->nn_type == NUS_TYPE_ELT) {
	    topp = childp;
	    break;
	}
    }

    if (topp == NULL)
	return 0;

    xo_buf_init(&typebuf);
    const char *type = nus_output_json_attrib(jsp, topp, "type", &typebuf);
    if (type && strcmp(type, "array") == 0)
	flags |= NOJF_ARRAY;
    xo_buf_cleanup(&typebuf);

    nus_output_json_puts(jsp, (flags & NOJF_ARRAY) ? "[" : "{");
    nus_output_json_break(jsp, NOJ_NEWL_INDENT);

    int rc = nus_output_json_write_children(jsp, topp, flags);

    nus_output_json_puts(jsp, (flags & NOJF_ARRAY) ? "]" : "}");
    nus_output_json_newline(jsp, jsp->nojs_pretty ? NOJ_NEWL_OUTDENT : 0);

    return rc;
}

/*
 * Every event but finish goes to the store sink.
 */
#define NUS_OUTPUT_JSON_PASS(_opaque, _fn, _pass)			\
    do {								\
	nus_output_json_t *_jsp = (_opaque);				\
	const nus_output_funcs_t *_funcs = _jsp->nojs_store.no_funcs;	\
	return _funcs->_fn						\
	    ? _funcs->_fn(_jsp->nojs_store.no_opaque _pass) : 0;	\
    } while (0)

static int
nus_output_json_open (NUS_OUTPUT_OPEN_ARGS)
{
    NUS_OUTPUT_JSON_PASS(opaque, nof_open, NUS_OUTPUT_OPEN_PASS);
}

static int
nus_output_json_ns (NUS_OUTPUT_NS_ARGS)
{
    NUS_OUTPUT_JSON_PASS(opaque, nof_ns, NUS_OUTPUT_NS_PASS);
}

static int
nus_output_json_attrib_event (NUS_OUTPUT_ATTRIB_ARGS)
{
    NUS_OUTPUT_JSON_PASS(opaque, nof_attrib, NUS_OUTPUT_ATTRIB_PASS);
}

static int
nus_output_json_attrib_raw (NUS_OUTPUT_ATTRIB_RAW_ARGS)
{
    NUS_OUTPUT_JSON_PASS(opaque, nof_attrib_raw, NUS_OUTPUT_ATTRIB_RAW_PASS);
}

static int
nus_output_json_text (NUS_OUTPUT_TEXT_ARGS)
{
    NUS_OUTPUT_JSON_PASS(opaque, nof_text, NUS_OUTPUT_TEXT_PASS);
}

static int
nus_output_json_comment (NUS_OUTPUT_COMMENT_ARGS)
{
    NUS_OUTPUT_JSON_PASS(opaque, nof_comment, NUS_OUTPUT_COMMENT_PASS);
}

static int
nus_output_json_pi (NUS_OUTPUT_PI_ARGS)
{
    NUS_OUTPUT_JSON_PASS(opaque, nof_pi, NUS_OUTPUT_PI_PASS);
}

static int
nus_output_json_close (NUS_OUTPUT_CLOSE_ARGS)
{
    NUS_OUTPUT_JSON_PASS(opaque, nof_close, NUS_OUTPUT_CLOSE_PASS);
}

/*
 * Write the JSON, flush, and report any write that failed.
 */
static int
nus_output_json_finish (NUS_OUTPUT_FINISH_ARGS)
{
    nus_output_json_t *jsp = opaque;

    if (nus_output_json_write(jsp) < 0)
	jsp->nojs_failed = 1;

    if (nus_output_stream_flush(&jsp->nojs_stream) < 0)
	jsp->nojs_failed = 1;

    return jsp->nojs_failed ? -1 : 0;
}

static void
nus_output_json_free (NUS_OUTPUT_FREE_ARGS)
{
    nus_output_json_t *jsp = opaque;

    if (jsp == NULL)
	return;

    nus_output_free(&jsp->nojs_store);
    nus_output_store_free_root(jsp->nojs_workp, jsp->nojs_root);
    xo_buf_cleanup(&jsp->nojs_line);
    free(jsp);
}

static const nus_output_funcs_t nus_output_json_funcs = {
    .nof_version     = NUS_OUTPUT_FUNCS_VERSION,
    .nof_name        = "json",
    .nof_open        = nus_output_json_open,
    .nof_ns          = nus_output_json_ns,
    .nof_attrib      = nus_output_json_attrib_event,
    .nof_attrib_raw  = nus_output_json_attrib_raw,
    .nof_text        = nus_output_json_text,
    .nof_comment     = nus_output_json_comment,
    .nof_pi          = nus_output_json_pi,
    .nof_close       = nus_output_json_close,
    .nof_finish      = nus_output_json_finish,
    .nof_error       = nus_output_error_stderr,
    .nof_free        = nus_output_json_free,
};

int
nus_output_json_init_stream (nus_output_t *sinkp,
			     const nus_output_stream_t *streamp,
			     nus_workspace_t *pwp, unsigned pretty)
{
    if (pwp == NULL)
	return -1;

    nus_output_json_t *jsp = calloc(1, sizeof(*jsp));
    if (jsp == NULL)
	return -1;

    jsp->nojs_stream = *streamp;
    jsp->nojs_workp = pwp;
    jsp->nojs_pretty = pretty;
    xo_buf_init(&jsp->nojs_line);

    jsp->nojs_root = nus_output_store_root(pwp);
    if (nus_node_id_is_null(jsp->nojs_root)) {
	free(jsp);
	return -1;
    }

    if (nus_output_store_init(&jsp->nojs_store, pwp, jsp->nojs_root) < 0) {
	nus_output_store_free_root(pwp, jsp->nojs_root);
	free(jsp);
	return -1;
    }

    sinkp->no_funcs = &nus_output_json_funcs;
    sinkp->no_opaque = jsp;
    return 0;
}
