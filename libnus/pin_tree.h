/*
 * Copyright (c) 2016, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer (phil@) June 2016
 *
 * Functions for manipulating trees.
 */

#ifndef LIBSLAX_PIN_TREE_H
#define LIBSLAX_PIN_TREE_H

#include <libnus/pin_common.h>
#include <libnus/pin_node.h>
#include <libnus/pin_workspace.h>

#define PIN_MAX_ATOMS	(1<<26)	/* Max number of nodes in a document */
#define PIN_SHIFT	12	/* Bit shift for packed array paging */

#define PIN_ISTR_SHIFT	2	/* Bit shift for immutable string storage */

/*
 * Each tree (document or RTF) is represented as a tree.  The
 * pin_tree_info_t is the information that needs to persist in
 * the database.
 */
typedef struct pin_tree_info_s {
    pin_node_id_t pti_root;	/* Number of the root node */
    pin_depth_t pti_max_depth;	/* Max depth of the tree */
} pin_tree_info_t;

/*
 * The in-memory representation of a tree
 */
typedef struct pin_tree_s {
    pin_tree_info_t *pt_infop;	/* Base information */
    pin_workspace_t *pt_workspace; /* Our workspace */
} pin_tree_t;

#define pt_root pt_infop->pti_root
#define pt_max_depth pt_infop->pti_max_depth

static inline const char *
pin_mk_name (char *namebuf, const char *name, const char *ext)
{
    return pa_config_name(namebuf, PA_MMAP_HEADER_NAME_LEN, name, ext);
}

/*
 * Append new_node_atom as the last child of parent_atom.
 *
 * last_hint should be the return value of the previous pin_tree_append_child
 * call on this same parent, giving O(1) append for sequential builds.
 * Pass pin_node_id_null_atom() when the hint is unavailable; the sibling
 * chain will be scanned to locate the last child (O(n_children)).
 *
 * Returns new_node_atom so callers can chain: pass it as last_hint on the
 * next append to this parent.  Returns pin_node_id_null_atom() on error.
 */
pin_node_id_t
pin_tree_append_child (pin_workspace_t *pwp,
		      pin_node_id_t parent_atom, pin_node_id_t last_hint,
		      pin_node_id_t new_node_atom);

/*
 * Free the subtree at top_atom (already unlinked from any parent) and
 * the text its nodes hold.  Returns the number of nodes freed.
 */
uint32_t
pin_tree_free_subtree (pin_workspace_t *pwp, pin_node_id_t top_atom);

#endif /* LIBSLAX_PIN_TREE_H */
