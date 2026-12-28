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

#ifndef LIBSLAX_NUS_TREE_H
#define LIBSLAX_NUS_TREE_H

#include <libnus/nus_common.h>
#include <libnus/nus_node.h>
#include <libnus/nus_workspace.h>

#define NUS_MAX_ATOMS	(1<<26)	/* Max number of nodes in a document */
#define NUS_SHIFT	12	/* Bit shift for packed array paging */

#define NUS_ISTR_SHIFT	2	/* Bit shift for immutable string storage */

/*
 * Each tree (document or RTF) is represented as a tree.  The
 * nus_tree_info_t is the information that needs to persist in
 * the database.
 */
typedef struct nus_tree_info_s {
    nus_node_id_t nti_root;	/* Number of the root node */
    nus_depth_t nti_max_depth;	/* Max depth of the tree */
} nus_tree_info_t;

/*
 * The in-memory representation of a tree
 */
typedef struct nus_tree_s {
    nus_tree_info_t *nt_infop;	/* Base information */
    nus_workspace_t *nt_workspace; /* Our workspace */
} nus_tree_t;

#define nt_root nt_infop->nti_root
#define nt_max_depth nt_infop->nti_max_depth

static inline const char *
nus_mk_name (char *namebuf, const char *name, const char *ext)
{
    return pa_config_name(namebuf, PA_MMAP_HEADER_NAME_LEN, name, ext);
}

/*
 * Append new_node_atom as the last child of parent_atom.
 *
 * last_hint should be the return value of the previous nus_tree_append_child
 * call on this same parent, giving O(1) append for sequential builds.
 * Pass nus_node_id_null_atom() when the hint is unavailable; the sibling
 * chain will be scanned to locate the last child (O(n_children)).
 *
 * Returns new_node_atom so callers can chain: pass it as last_hint on the
 * next append to this parent.  Returns nus_node_id_null_atom() on error.
 */
nus_node_id_t
nus_tree_append_child (nus_workspace_t *pwp,
		      nus_node_id_t parent_atom, nus_node_id_t last_hint,
		      nus_node_id_t new_node_atom);

/*
 * Free the subtree at top_atom (already unlinked from any parent) and
 * the text its nodes hold.  Returns the number of nodes freed.
 */
uint32_t
nus_tree_free_subtree (nus_workspace_t *pwp, nus_node_id_t top_atom);

/*
 * Return the data type a copy of the text node "text_atom" carries:
 * its parent's type if it's the parent's first content (not an
 * attribute or namespace), otherwise BACK_DATA_TYPE_NONE.  See
 * NUS_OUTPUT_TEXT_TYPE.
 */
back_data_type_t
nus_tree_text_data_type (nus_workspace_t *pwp, nus_node_id_t text_atom);

#endif /* LIBSLAX_NUS_TREE_H */
