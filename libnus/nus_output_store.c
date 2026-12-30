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
 * nus_output_store -- the store sink.  Each event becomes a node,
 * appended at the end of the innermost open element, the same way
 * input is inserted.  The writer (nus_output_writer_t) guarantees
 * that attributes come before an element's other children.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "slaxconfig.h"
#include <libpsu/psucommon.h>
#include <libpsu/psulog.h>
#include <parrotdb/pacommon.h>
#include <parrotdb/paconfig.h>
#include <parrotdb/pammap.h>
#include <parrotdb/pafixed.h>
#include <parrotdb/paarb.h>
#include <parrotdb/paistr.h>
#include <parrotdb/papat.h>
#include <libnus/nus_common.h>
#include <libnus/nus_tree.h>
#include <libnus/nus_workspace.h>
#include <libnus/nus_output_store.h>

/* One open element: its node and its last child so far */
typedef struct nus_output_store_frame_s {
    nus_node_id_t nsf_atom;	/* The element (or the root) */
    nus_node_id_t nsf_last;	/* Its last child, or null */
    unsigned nsf_content;	/* Has a child other than attribs and ns */
} nus_output_store_frame_t;

typedef struct nus_output_store_s {
    nus_workspace_t *nst_workspace; /* Where the nodes go */
    nus_output_store_frame_t *nst_stack; /* Open elements; [0] is the root */
    unsigned nst_depth;		/* Frames in use */
    unsigned nst_size;		/* Frames allocated */
} nus_output_store_t;

nus_node_id_t
nus_output_store_root (nus_workspace_t *pwp)
{
    nus_node_id_t atom;
    nus_node_t *nodep = nus_node_alloc(pwp, &atom);
    if (nodep == NULL)
	return nus_node_id_null_atom();

    nodep->nn_type = NUS_TYPE_ROOT;
    nodep->nn_flags = NNF_FRAGMENT;
    nodep->nn_depth = 0;
    nodep->nn_ns_map = PA_NULL_ATOM;
    nodep->nn_name = nus_name_id_null_atom();
    nodep->nn_parent = nus_node_id_null_atom();
    nodep->nn_next = nus_node_id_null_atom();
    nodep->nn_contents = PA_NULL_ATOM;

    return atom;
}

void
nus_output_store_free_root (nus_workspace_t *pwp, nus_node_id_t root)
{
    nus_tree_free_subtree(pwp, root);
}

static int
nus_output_store_push (nus_output_store_t *pstp, nus_node_id_t atom,
		       nus_node_id_t last, unsigned content)
{
    if (pstp->nst_depth + 1 > pstp->nst_size) {
	unsigned newsize = pstp->nst_size ? pstp->nst_size * 2 : 16;
	nus_output_store_frame_t *np = realloc(pstp->nst_stack,
					       newsize * sizeof(*np));
	if (np == NULL)
	    return -1;

	pstp->nst_stack = np;
	pstp->nst_size = newsize;
    }

    nus_output_store_frame_t *frp = &pstp->nst_stack[pstp->nst_depth];
    frp->nsf_atom = atom;
    frp->nsf_last = last;
    frp->nsf_content = content;
    pstp->nst_depth += 1;

    return 0;
}

/*
 * Add a node as the last child of the innermost open element.
 * "contents" is its text (a textpool atom) or null.
 */
static nus_node_t *
nus_output_store_add (nus_output_store_t *pstp, nus_node_type_t type,
		      nus_name_id_t name_id, pa_atom_t contents,
		      nus_node_id_t *atomp)
{
    nus_workspace_t *pwp = pstp->nst_workspace;
    nus_output_store_frame_t *frp = &pstp->nst_stack[pstp->nst_depth - 1];
    nus_node_t *parentp = nus_node_addr(pwp, frp->nsf_atom);
    if (parentp == NULL)
	return NULL;

    nus_node_t *nodep = nus_node_alloc(pwp, atomp);
    if (nodep == NULL)
	return NULL;

    nodep->nn_type = type;
    nodep->nn_flags = 0;
    nodep->nn_depth = parentp->nn_depth + 1;
    nodep->nn_ns_map = PA_NULL_ATOM;
    nodep->nn_name = name_id;
    nodep->nn_contents = contents;

    nus_tree_append_child(pwp, frp->nsf_atom, frp->nsf_last, *atomp);
    frp->nsf_last = *atomp;

    if (type != NUS_TYPE_ATTRIB && type != NUS_TYPE_ATSTR
	    && type != NUS_TYPE_NS)
	frp->nsf_content = TRUE;

    return nodep;
}

/* Copy a string into the textpool; returns the null atom on failure */
static pa_atom_t
nus_output_store_text_atom (nus_workspace_t *pwp, const char *data,
			    size_t len)
{
    pa_arb_t *prp = pwp->nw_textpool;
    pa_arb_atom_t atom = pa_arb_alloc(prp, len + 1);
    char *cp = pa_arb_atom_addr(prp, atom);
    if (cp == NULL)
	return PA_NULL_ATOM;

    memcpy(cp, data, len);
    cp[len] = '\0';

    return pa_arb_atom_of(atom);
}

static int
nus_output_store_open (NUS_OUTPUT_OPEN_ARGS)
{
    nus_output_store_t *pstp = opaque;
    nus_workspace_t *pwp = pstp->nst_workspace;
    nus_name_id_t name_id = nus_namepool_atom(pwp, name, TRUE);
    nus_node_id_t atom;

    nus_node_t *nodep = nus_output_store_add(pstp, NUS_TYPE_ELT, name_id,
					     PA_NULL_ATOM, &atom);
    if (nodep == NULL)
	return -1;

    if (uri)
	nus_node_set_ns_map(nodep, nus_ns_find(pwp, prefix, uri, TRUE));

    /* An element's own type, as a copy of a typed element carries */
    back_data_type_t data_type = NUS_OUTPUT_TEXT_TYPE_OF(flags);
    if (data_type != BACK_DATA_TYPE_NONE)
	nus_node_set_data_type(nodep, data_type);

    return nus_output_store_push(pstp, atom, nus_node_id_null_atom(), FALSE);
}

/*
 * A namespace declaration is a NUS_TYPE_NS node holding the prefix
 * mapping.  The writer sends them before the attributes, so they come
 * first among the element's children, as the parser keeps them.
 */
static int
nus_output_store_ns (NUS_OUTPUT_NS_ARGS)
{
    nus_output_store_t *pstp = opaque;
    nus_workspace_t *pwp = pstp->nst_workspace;
    nus_node_id_t atom;

    nus_node_t *eltp = nus_node_addr(pwp,
			    pstp->nst_stack[pstp->nst_depth - 1].nsf_atom);
    if (eltp == NULL || eltp->nn_type != NUS_TYPE_ELT)
	return 0;		/* Not on an element */

    nus_ns_map_id_t ns_id = nus_ns_find(pwp, prefix, uri, TRUE);
    if (nus_ns_map_id_is_null(ns_id))
	return -1;

    if (nus_output_store_add(pstp, NUS_TYPE_NS, nus_name_id_null_atom(),
			     pa_fixed_atom_of(nus_ns_map_id_atom_of(ns_id)),
			     &atom) == NULL)
	return -1;

    return 0;
}

static int
nus_output_store_attrib (NUS_OUTPUT_ATTRIB_ARGS)
{
    nus_output_store_t *pstp = opaque;
    nus_workspace_t *pwp = pstp->nst_workspace;
    nus_name_id_t name_id = nus_namepool_atom(pwp, name, TRUE);
    pa_atom_t text = nus_output_store_text_atom(pwp, value, strlen(value));
    nus_node_id_t atom;

    nus_node_t *nodep = nus_output_store_add(pstp, NUS_TYPE_ATTRIB, name_id,
					     text, &atom);
    if (nodep == NULL)
	return -1;

    if (uri)
	nus_node_set_ns_map(nodep, nus_ns_find(pwp, prefix, uri, TRUE));

    nus_output_store_frame_t *frp = &pstp->nst_stack[pstp->nst_depth - 1];
    nus_node_t *eltp = nus_node_addr(pwp, frp->nsf_atom);
    if (eltp)
	eltp->nn_flags |= NNF_ATTRIBS_PRESENT;

    return 0;
}

static int
nus_output_store_attrib_raw (NUS_OUTPUT_ATTRIB_RAW_ARGS)
{
    nus_output_store_t *pstp = opaque;
    nus_workspace_t *pwp = pstp->nst_workspace;
    pa_atom_t data = nus_output_store_text_atom(pwp, text, strlen(text));
    nus_node_id_t atom;

    if (nus_output_store_add(pstp, NUS_TYPE_ATSTR, nus_name_id_null_atom(),
			     data, &atom) == NULL)
	return -1;

    return 0;
}

/*
 * Typed text gives its type to the open element when it's the
 * element's first content; later typed text makes it a string.
 */
static int
nus_output_store_text (NUS_OUTPUT_TEXT_ARGS)
{
    nus_output_store_t *pstp = opaque;
    nus_workspace_t *pwp = pstp->nst_workspace;
    nus_node_type_t type = (flags & NUS_OUTPUT_TEXT_UNESC)
	? NUS_TYPE_UNESC : NUS_TYPE_TEXT;
    back_data_type_t data_type = NUS_OUTPUT_TEXT_TYPE_OF(flags);
    nus_output_store_frame_t *frp = &pstp->nst_stack[pstp->nst_depth - 1];
    unsigned had_content = frp->nsf_content;
    pa_atom_t text = nus_output_store_text_atom(pwp, data, len);
    nus_node_id_t atom;

    nus_node_t *nodep = nus_output_store_add(pstp, type,
					     nus_name_id_null_atom(),
					     text, &atom);
    if (nodep == NULL)
	return -1;

    if (flags & NUS_OUTPUT_TEXT_NOESC)
	nodep->nn_flags |= NNF_NOESC;

    if (data_type != BACK_DATA_TYPE_NONE) {
	nus_node_t *eltp = nus_node_addr(pwp, frp->nsf_atom);
	if (eltp)
	    nus_node_set_data_type(eltp, had_content
				   ? BACK_DATA_TYPE_STRING : data_type);
    }

    return 0;
}

static int
nus_output_store_comment (NUS_OUTPUT_COMMENT_ARGS)
{
    nus_output_store_t *pstp = opaque;
    pa_atom_t text = nus_output_store_text_atom(pstp->nst_workspace,
						data, strlen(data));
    nus_node_id_t atom;

    if (nus_output_store_add(pstp, NUS_TYPE_COMMENT, nus_name_id_null_atom(),
			     text, &atom) == NULL)
	return -1;

    return 0;
}

/* A PI is kept in the store's "target\ncontent" form */
static int
nus_output_store_pi (NUS_OUTPUT_PI_ARGS)
{
    nus_output_store_t *pstp = opaque;
    size_t tlen = strlen(target);
    size_t dlen = data ? strlen(data) : 0;
    char *buf = malloc(tlen + 1 + dlen + 1);
    if (buf == NULL)
	return -1;

    memcpy(buf, target, tlen);
    buf[tlen] = '\n';
    if (dlen)
	memcpy(buf + tlen + 1, data, dlen);
    buf[tlen + 1 + dlen] = '\0';

    pa_atom_t text = nus_output_store_text_atom(pstp->nst_workspace,
						buf, tlen + 1 + dlen);
    free(buf);

    nus_node_id_t atom;
    if (nus_output_store_add(pstp, NUS_TYPE_PI, nus_name_id_null_atom(),
			     text, &atom) == NULL)
	return -1;

    return 0;
}

static int
nus_output_store_close (NUS_OUTPUT_CLOSE_ARGS)
{
    nus_output_store_t *pstp = opaque;

    /* The root (frame 0) stays open */
    if (pstp->nst_depth > 1)
	pstp->nst_depth -= 1;

    return 0;
}

static void
nus_output_store_free (NUS_OUTPUT_FREE_ARGS)
{
    nus_output_store_t *pstp = opaque;

    if (pstp == NULL)
	return;

    free(pstp->nst_stack);
    free(pstp);
}

static const nus_output_funcs_t nus_output_store_funcs = {
    .nof_version = NUS_OUTPUT_FUNCS_VERSION,
    .nof_name = "store",
    .nof_open = nus_output_store_open,
    .nof_ns = nus_output_store_ns,
    .nof_attrib = nus_output_store_attrib,
    .nof_attrib_raw = nus_output_store_attrib_raw,
    .nof_text = nus_output_store_text,
    .nof_comment = nus_output_store_comment,
    .nof_pi = nus_output_store_pi,
    .nof_close = nus_output_store_close,
    .nof_free = nus_output_store_free,
};

nus_node_id_t
nus_output_store_root_of (const nus_output_t *sinkp)
{
    const nus_output_store_t *pstp = sinkp->no_opaque;

    return pstp->nst_stack[0].nsf_atom;
}

int
nus_output_store_init (nus_output_t *sinkp, nus_workspace_t *pwp,
		       nus_node_id_t root)
{
    nus_node_t *rootp = nus_node_addr(pwp, root);
    if (rootp == NULL)
	return -1;

    nus_output_store_t *pstp = calloc(1, sizeof(*pstp));
    if (pstp == NULL)
	return -1;

    pstp->nst_workspace = pwp;

    /* Find the root's last child, so new nodes follow the old ones */
    nus_node_id_t last = nus_node_id_null_atom();
    for (nus_node_id_t cid = nus_node_child(rootp);
	     !nus_node_id_is_null(cid); ) {
	nus_node_t *childp = nus_node_addr(pwp, cid);
	if (childp == NULL || childp->nn_depth <= rootp->nn_depth)
	    break;

	last = cid;
	cid = childp->nn_next;
    }

    if (nus_output_store_push(pstp, root, last,
			      !nus_node_id_is_null(last)) < 0) {
	free(pstp);
	return -1;
    }

    sinkp->no_funcs = &nus_output_store_funcs;
    sinkp->no_opaque = pstp;

    return 0;
}
