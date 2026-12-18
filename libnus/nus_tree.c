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

#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdarg.h>
#include <unistd.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <assert.h>
#include <ctype.h>
#include <limits.h>

#include "slaxconfig.h"
#include <libpsu/psulog.h>
#include <parrotdb/pacommon.h>
#include <parrotdb/paconfig.h>
#include <parrotdb/pammap.h>
#include <parrotdb/pafixed.h>
#include <parrotdb/paarb.h>
#include <parrotdb/paistr.h>
#include <parrotdb/papat.h>
#include <parrotdb/pabitmap.h>
#include <libnus/nus_common.h>
#include <libnus/nus_tree.h>
#include <libnus/nus_workspace.h>

int nus_dead_code;

/*
 * Append new_node_atom as the last child of parent_atom.
 *
 * If last_hint is non-null and its nn_next still points to parent_atom
 * (i.e. it is still the last child), use it directly -- O(1).  Otherwise
 * scan the sibling chain from nn_contents to find the last child -- O(n).
 *
 * The caller must have already set all fields of the new node except
 * nn_next; this function wires nn_next and updates nn_contents if needed.
 */
nus_node_id_t
nus_tree_append_child (nus_workspace_t *pwp,
		      nus_node_id_t parent_atom, nus_node_id_t last_hint,
		      nus_node_id_t new_node_atom)
{
    nus_node_t *parentp = nus_node_addr(pwp, parent_atom);
    nus_node_t *newp    = nus_node_addr(pwp, new_node_atom);
    if (parentp == NULL || newp == NULL)
	return nus_node_id_null_atom();

    /* New node is always the last child: its nn_next points up to parent */
    newp->nn_next = parent_atom;
    newp->nn_parent = parent_atom;

    if (parentp->nn_contents == PA_NULL_ATOM) {
	/* No children yet -- new node is the first and last */
	nus_node_set_child(parentp, new_node_atom);
	return new_node_atom;
    }

    /* Locate the current last child */
    nus_node_id_t last_atom = nus_node_id_null_atom();
    nus_node_t *lastp = NULL;

    if (!nus_node_id_is_null(last_hint)) {
	nus_node_t *hintp = nus_node_addr(pwp, last_hint);
	/* A last child's nn_next is the parent atom -- O(1) validation */
	if (hintp != NULL && nus_node_id_equal(hintp->nn_next, parent_atom)) {
	    lastp = hintp;
	    last_atom = last_hint;
	}
    }

    if (lastp == NULL) {
	/* Scan: walk nn_next until we reach the entry pointing to parent */
	last_atom = nus_node_child(parentp);
	for (;;) {
	    nus_node_t *childp = nus_node_addr(pwp, last_atom);
	    if (childp == NULL || nus_node_id_equal(childp->nn_next, parent_atom))
		break;
	    last_atom = childp->nn_next;
	}
	lastp = nus_node_addr(pwp, last_atom);
    }

    if (lastp)
	lastp->nn_next = new_node_atom;

    return new_node_atom;
}

/*
 * Free the subtree at top_atom, with the text its nodes hold, in one
 * pass that needs no stack: free a leaf, and when it was its parent's
 * last child, the parent becomes a leaf.  The caller has already
 * unlinked top_atom from its parent, if it has one.  Returns the
 * number of nodes freed.
 */
uint32_t
nus_tree_free_subtree (nus_workspace_t *pwp, nus_node_id_t top_atom)
{
    nus_node_id_t cur = top_atom;
    uint32_t count = 0;

    for (;;) {
	nus_node_t *nodep = nus_node_addr(pwp, cur);
	if (nodep == NULL)
	    return count;

	nus_node_id_t child = nus_node_child(nodep);
	if (!nus_node_id_is_null(child)) {
	    cur = child;
	    continue;
	}

	nus_node_id_t next = nodep->nn_next;
	nus_node_id_t parent = nodep->nn_parent;

	if (nodep->nn_type == NUS_TYPE_COMMENT || nodep->nn_type == NUS_TYPE_PI)
	    pa_arb_free_atom(pwp->nw_textpool, pa_arb_atom(nodep->nn_contents));
	else
	    pa_arb_free_atom(pwp->nw_textpool, nus_node_text(nodep));
	nus_node_free(pwp, cur);
	count += 1;

	if (nus_node_id_equal(cur, top_atom))
	    return count;

	if (nus_node_id_equal(next, parent)) {
	    /* That was the last child, so the parent is now a leaf */
	    nus_node_t *parentp = nus_node_addr(pwp, parent);
	    if (parentp == NULL)
		return count;

	    nus_node_set_child(parentp, nus_node_id_null_atom());
	    cur = parent;
	} else {
	    cur = next;
	}
    }
}

back_data_type_t
nus_tree_text_data_type (nus_workspace_t *pwp, nus_node_id_t text_atom)
{
    nus_node_t *nodep = nus_node_addr(pwp, text_atom);
    if (nodep == NULL || nus_node_id_is_null(nodep->nn_parent))
	return BACK_DATA_TYPE_NONE;

    nus_node_t *parentp = nus_node_addr(pwp, nodep->nn_parent);
    if (parentp == NULL || nus_node_data_type(parentp) == BACK_DATA_TYPE_NONE)
	return BACK_DATA_TYPE_NONE;

    for (nus_node_id_t cid = nus_node_child(parentp);
	    !nus_node_id_is_null(cid); ) {
	nus_node_t *childp = nus_node_addr(pwp, cid);
	if (childp == NULL || childp->nn_depth <= parentp->nn_depth)
	    break;

	if (childp->nn_type != NUS_TYPE_ATTRIB
		&& childp->nn_type != NUS_TYPE_ATSTR
		&& childp->nn_type != NUS_TYPE_NS)
	    return nus_node_id_equal(cid, text_atom)
		? nus_node_data_type(parentp) : BACK_DATA_TYPE_NONE;

	cid = childp->nn_next;
    }

    return BACK_DATA_TYPE_NONE;
}
