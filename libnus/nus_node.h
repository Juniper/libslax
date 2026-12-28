/*
 * Copyright (c) 2016, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer (phil@) June 2017
 *
 * nus_node.h: all the definition needed for nus_node_t, which is the
 * representation of a node in the tree.
 */

#ifndef LIBSLAX_NUS_NODE_H
#define LIBSLAX_NUS_NODE_H

#include <parrotdb/pacommon.h>
#include <parrotdb/pafixed.h>
#include <parrotdb/paarb.h>
#include <libnus/nus_common.h>

/* Generated strongly-typed atoms for nodes, namespace map entries, and names */
#include "gen/nus_node_id_gen.h"
#include "gen/nus_ns_map_id_gen.h"
#include "gen/nus_name_id_gen.h"

typedef pa_atom_t nus_ns_map_id_raw_t;	/* Namespace identifier (raw) */

static inline psu_boolean_t
nus_name_id_equal (nus_name_id_t a, nus_name_id_t b)
{
    return a.nnid_atom == b.nnid_atom;
}

/*
 * A node in an XML hierarchy, made as small as possible.  We use the
 * trick where the last sibling points to the parent, allowing us to
 * work back up the hierarchy, guided by nn_depth.
 *
 * If nn_name == PA_NULL_ATOM, the node is the top node in the
 * hierarchy.  We call this the "top" node, as opposed to the "root"
 * node, which appears as a child of the root node.  This scheme
 * allows the hierarchies with multipe root nodes, which is needed for
 * RTFs.
 *
 * nn_contents is overloaded based on nn_type:
 *   ELT/ROOT  -> nus_node_id_t  (first child atom)
 *   TEXT/UNESC/ATTRIB/ATSTR -> pa_arb_atom_t (text atom)
 *   NS        -> nus_ns_map_id_t (namespace map atom)
 *   NSPREF    -> pa_atom_t (prefix atom, temporary during attribute parsing)
 * Use the typed accessors below rather than nn_contents directly.
 */
typedef struct nus_node_s {
    nus_node_type_t nn_type;	/* Type of this node */
    nus_depth_t nn_depth;	/* Depth of this node (origin NUS_DEPTH_MIN) */
    nus_node_flags_t nn_flags;	/* Flags (NNF_*) */
    nus_ns_map_id_raw_t nn_ns_map;	/* Namespace map for this node (raw) */
    nus_name_id_t nn_name;	/* Name of this node (in name db) */
    nus_node_id_t nn_parent;	/* Parent node (NULL if root) */
    nus_node_id_t nn_next;	/* Next node (or parent if last) */
    pa_atom_t nn_contents;	/* First child, text, or ns_map atom (overloaded) */
} nus_node_t;

/*
 * Each node has a prefix mapping that tells us which namespace it's
 * in.  We want to make this simple and reusable, but since prefixes
 * can be remapped within any hierarchy, it's only reusable in the
 * window where that mapping isn't changed.  But this makes finding
 * the prefix and url a simple lookup.  This means that it two nodes
 * have the same mapping (nus_ns_map_id_t) then they are in the same
 * namespace, but if they are different, then those two mappings'
 * nnm_uri fields must be compared to see if they have the same atom
 * number.  Since they are in a name-pool, "There can be only one!"
 * applies, so comparing the url atom number is sufficient.
 */
typedef struct nus_ns_map_s {
    nus_name_id_t nnm_prefix;   /* Atom of prefix string (in namepool) */
    nus_name_id_t nnm_uri;      /* Atom of URL string (in namepool) */
} nus_ns_map_t;

/* Type-checked read accessors for nn_contents */

static inline nus_node_id_t
nus_node_child (nus_node_t *nodep)
{
    if (nodep->nn_type == NUS_TYPE_ELT || nodep->nn_type == NUS_TYPE_ROOT)
	return nus_node_id(nodep->nn_contents);
    return nus_node_id_null_atom();
}

static inline pa_arb_atom_t
nus_node_text (nus_node_t *nodep)
{
    if (nodep->nn_type == NUS_TYPE_TEXT || nodep->nn_type == NUS_TYPE_UNESC
	    || nodep->nn_type == NUS_TYPE_ATTRIB || nodep->nn_type == NUS_TYPE_ATSTR)
	return pa_arb_atom(nodep->nn_contents);
    return pa_arb_atom(PA_NULL_ATOM);
}

static inline nus_ns_map_id_t
nus_node_ns_contents (nus_node_t *nodep)
{
    if (nodep->nn_type == NUS_TYPE_NS)
	return nus_ns_map_id(nodep->nn_contents);
    return nus_ns_map_id_null_atom();
}

/* Type-checked write accessors for nn_contents */

static inline void
nus_node_set_child (nus_node_t *nodep, nus_node_id_t id)
{
    nodep->nn_contents = pa_fixed_atom_of(nus_node_id_atom_of(id));
}

static inline void
nus_node_set_text (nus_node_t *nodep, pa_arb_atom_t atom)
{
    nodep->nn_contents = pa_arb_atom_of(atom);
}

static inline void
nus_node_set_ns_contents (nus_node_t *nodep, nus_ns_map_id_t id)
{
    nodep->nn_contents = pa_fixed_atom_of(nus_ns_map_id_atom_of(id));
}

/* Write accessor for nn_ns_map */
static inline void
nus_node_set_ns_map (nus_node_t *nodep, nus_ns_map_id_t id)
{
    nodep->nn_ns_map = pa_fixed_atom_of(nus_ns_map_id_atom_of(id));
}

/* The data type recorded for a node (BACK_DATA_TYPE_*) */
static inline back_data_type_t
nus_node_data_type (const nus_node_t *nodep)
{
    return (nodep->nn_flags & NNF_DATA_TYPE_MASK) >> NNF_DATA_TYPE_SHIFT;
}

static inline void
nus_node_set_data_type (nus_node_t *nodep, back_data_type_t data_type)
{
    nodep->nn_flags = (nodep->nn_flags & ~NNF_DATA_TYPE_MASK)
	| ((data_type << NNF_DATA_TYPE_SHIFT) & NNF_DATA_TYPE_MASK);
}

/* Equality comparison for nus_node_id_t */
static inline psu_boolean_t
nus_node_id_equal (nus_node_id_t a, nus_node_id_t b)
{
    return pa_fixed_atom_of(nus_node_id_atom_of(a))
	    == pa_fixed_atom_of(nus_node_id_atom_of(b));
}

#endif /* LIBSLAX_NUS_NODE_H */
