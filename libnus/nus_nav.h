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
 * Navigation over the node store: string values, names and
 * namespaces, path walks, axis steps with node tests, document
 * order, and emitting a subtree to a caller's sink.  These need
 * only the workspace, so the XPath evaluator, the op engine, and the
 * libxml2 bridge all share them.
 */

#ifndef LIBSLAX_NUS_NAV_H
#define LIBSLAX_NUS_NAV_H

#include <stdint.h>
#include <libxo/xo_buf.h>
#include <libnus/nus_common.h>
#include <libnus/nus_node.h>
#include <libnus/nus_workspace.h>

/*
 * Attributes and namespace nodes are children in the store, but they
 * aren't on the child or descendant axes.
 */
static inline int
nus_nav_is_child_type (nus_node_type_t type)
{
    return type != NUS_TYPE_ATTRIB && type != NUS_TYPE_NS
        && type != NUS_TYPE_ATSTR && type != NUS_TYPE_NSPREF;
}

/*
 * Append the text of nodep's descendants to xbp, in document order.
 */
void
nus_nav_text_collect (nus_workspace_t *pwp, nus_node_t *nodep,
                      xo_buffer_t *xbp);

/*
 * Return the string value of the node at nid: an attribute's or text
 * node's own text, or all its descendant text, which is appended to
 * xbp (initialized and cleaned up by the caller).  Returns NULL when
 * there is no text.  Nothing is interned, so the result is good until
 * xbp changes or the node goes away.
 */
const char *
nus_nav_node_text (nus_workspace_t *pwp, nus_node_id_t nid,
                   xo_buffer_t *xbp);

/*
 * Return the XPath string value of nodep, or "".  An element or root
 * resets xbp and builds its value there.
 */
const char *
nus_nav_string_value (nus_workspace_t *pwp, nus_node_t *nodep,
                      xo_buffer_t *xbp);

/*
 * Return the qualified name of nodep, for name(): "prefix:local" for
 * an element or attribute whose namespace has a prefix (built in xbp,
 * after a reset), else the local name.  Other nodes give "".
 */
const char *
nus_nav_node_name (nus_workspace_t *pwp, nus_node_t *nodep,
                   xo_buffer_t *xbp);

/*
 * Return the namespace URI of nodep, or null when it has none.
 */
nus_name_id_t
nus_nav_node_uri (nus_workspace_t *pwp, nus_node_t *nodep);

/*
 * Set *prefixp and *urip to the strings of nodep's namespace, or
 * NULLs for none.
 */
void
nus_nav_node_ns (nus_workspace_t *pwp, nus_node_t *nodep,
                 const char **prefixp, const char **urip);

/*
 * Walk a slash-separated element path from start, returning the node
 * at the end of the path.  Each step descends to the first direct
 * child element in no namespace with that name, or, for a "*:name"
 * step, with that local name in any namespace; a "." step leaves the
 * current node unchanged, and ".." moves to its parent.  Returns null
 * if any non-trivial step is not found.
 */
nus_node_id_t
nus_nav_node_at_path (nus_workspace_t *pwp, nus_node_id_t start,
                      const char *path, size_t plen);

/*
 * Return the parent of the node at id, or null.
 */
static inline nus_node_id_t
nus_nav_node_parent (nus_workspace_t *pwp, nus_node_id_t id)
{
    nus_node_t *nodep = nus_node_addr(pwp, id);
    return nodep ? nodep->nn_parent : nus_node_id_null_atom();
}

/*
 * Return the number of ancestors of the node at id.
 */
uint32_t
nus_nav_node_height (nus_workspace_t *pwp, nus_node_id_t id);

/*
 * Compare two nodes in document order: negative, zero or positive,
 * as for qsort().  Nodes in different trees are ordered by their
 * roots' ids.
 */
int
nus_nav_doc_compare (nus_workspace_t *pwp, nus_node_id_t id1,
                     nus_node_id_t id2);

/*
 * Sort count ids into document order, using tmp (count entries) as
 * scratch.  The sort is stable.
 */
void
nus_nav_doc_sort (nus_workspace_t *pwp, nus_node_id_t *ids,
                  nus_node_id_t *tmp, uint32_t count);

/*
 * Compare two nus_node_id_t by id, for qsort() and bsearch().
 */
int
nus_nav_id_cmp (const void *one, const void *two);

/*
 * Return TRUE if a proper ancestor of id is in ids, which holds count
 * ids sorted by nus_nav_id_cmp.
 */
int
nus_nav_has_ancestor (nus_workspace_t *pwp, nus_node_id_t id,
                      const nus_node_id_t *ids, uint32_t count);

/*
 * The node test for one step.  The principal node type is attribute
 * on the attribute axis and element everywhere else, so "*" and a
 * name only match that type.  A name test also needs the namespace
 * URI to match: null for an unprefixed name, which matches only a
 * node in no namespace.  "p:*" (nnvt_ns_star) needs only the URI,
 * and "*:name" (nnvt_any_ns) only the local name.
 */
typedef uint8_t nus_nav_test_type_t; /* NUS_NAV_TEST_* */

#define NUS_NAV_TEST_NONE	0 /* Matches nothing */
#define NUS_NAV_TEST_NAME	1 /* A name */
#define NUS_NAV_TEST_STAR	2 /* "*" */
#define NUS_NAV_TEST_TEXT	3 /* "text()" */
#define NUS_NAV_TEST_NODE	4 /* "node()" */
#define NUS_NAV_TEST_COMMENT	5 /* "comment()" */
#define NUS_NAV_TEST_PI		6 /* "processing-instruction()" */

typedef struct nus_nav_test_s {
    nus_nav_test_type_t nnvt_type; /* NUS_NAV_TEST_* */
    nus_node_type_t nnvt_principal; /* NUS_TYPE_ELT or NUS_TYPE_ATTRIB */
    nus_name_id_t nnvt_name;	/* NUS_NAV_TEST_NAME: the local name */
    nus_name_id_t nnvt_uri;	/* NUS_NAV_TEST_NAME: namespace URI, or null */
    int nnvt_ns_star;		/* NUS_NAV_TEST_NAME: "p:*" (any local name) */
    int nnvt_any_ns;            /* NUS_NAV_TEST_NAME: "*:name" (any namespace) */
    const char *nnvt_target;	/* NUS_NAV_TEST_PI: the target, or NULL */
    size_t nnvt_target_len;	/* NUS_NAV_TEST_PI: length of nnvt_target */
} nus_nav_test_t;

/*
 * Return TRUE if nodep passes the test.
 */
int
nus_nav_test_node (nus_workspace_t *pwp, const nus_nav_test_t *ptp,
                   nus_node_t *nodep);

/* XPath axes, for nus_nav_step */
typedef uint8_t nus_nav_axis_t; /* NUS_NAV_AXIS_* */

#define NUS_NAV_AXIS_SELF		1 /* self:: */
#define NUS_NAV_AXIS_CHILD		2 /* child:: */
#define NUS_NAV_AXIS_ATTRIBUTE		3 /* attribute:: */
#define NUS_NAV_AXIS_PARENT		4 /* parent:: */
#define NUS_NAV_AXIS_ANCESTOR		5 /* ancestor:: */
#define NUS_NAV_AXIS_ANCESTOR_OR_SELF	6 /* ancestor-or-self:: */
#define NUS_NAV_AXIS_DESCENDANT		7 /* descendant:: */
#define NUS_NAV_AXIS_DESCENDANT_OR_SELF	8 /* descendant-or-self:: */
#define NUS_NAV_AXIS_FOLLOWING_SIBLING	9 /* following-sibling:: */
#define NUS_NAV_AXIS_PRECEDING_SIBLING	10 /* preceding-sibling:: */

/*
 * Callback for nus_nav_step: add one node to the caller's result.
 * Returns negative to stop the step with an error.
 */
typedef int (*nus_nav_add_func_t)(void *opaque, nus_node_id_t id);

/*
 * Take one step along "axis" from the node at id, passing each node
 * that passes "ptp" to add_func, in axis order (reverse axes nearest
 * first).  Returns 0, or negative on error or an unknown axis.
 */
int
nus_nav_step (nus_workspace_t *pwp, nus_node_id_t id, nus_nav_axis_t axis,
              const nus_nav_test_t *ptp, nus_nav_add_func_t add_func,
              void *opaque);

/*
 * Append name="value" to the attribute string in "xbp", with a
 * separating space when it isn't empty.  The value is escaped (see
 * nus_output_escape_char).  The string's length doesn't count the
 * NUL kept after it, so xo_buf_data(xbp, 0) is the string.
 */
void
nus_nav_format_attrib (xo_buffer_t *xbp, const char *name, const char *value);

/*
 * Add to the attribute string in "xbp" (as nus_nav_format_attrib
 * does) an "xmlns" pair for each namespace in scope on the element
 * "nodep" from its ancestors, less any it or a nearer ancestor
 * declares: what a copy of the element declares beyond its own.
 */
void
nus_nav_inherited_ns (nus_workspace_t *pwp, nus_node_t *nodep,
                      xo_buffer_t *xbp);

/*
 * Add to the attribute string in "xbp" an "xmlns" pair for each
 * namespace in scope on the element "nodep": its own declarations,
 * then the inherited ones.
 */
void
nus_nav_scope_ns (nus_workspace_t *pwp, nus_node_t *nodep, xo_buffer_t *xbp);

/*
 * A sink for nus_nav_emit_node: what to do with each piece of the
 * subtree.  "open" gets the element's attributes and namespace
 * declarations as one string (see nus_nav_format_attrib), or NULL
 * for none, and "prefix" only when the element is in a namespace.
 * "open" also gets the element's own data type.  "attrib" gets an
 * attribute node copied by itself, and "text" gets text, comment and
 * processing instruction contents, by node type, with the data type
 * the text carries (see NUS_OUTPUT_TEXT_TYPE), and "noesc" for text
 * written unescaped (NNF_NOESC).
 */
typedef void (*nus_nav_open_func_t)(void *opaque, nus_name_id_t name_id,
                                    const char *prefix, const char *name,
                                    char *attribs,
                                    back_data_type_t data_type);
typedef void (*nus_nav_close_func_t)(void *opaque, const char *name);
typedef void (*nus_nav_attrib_func_t)(void *opaque, const char *prefix,
                                      const char *uri, const char *name,
                                      const char *value);
typedef void (*nus_nav_text_func_t)(void *opaque, const char *data,
                                    size_t len, nus_node_type_t type,
                                    back_data_type_t data_type,
                                    nus_boolean_t noesc);

typedef struct nus_nav_sink_s {
    nus_nav_open_func_t nnvs_open;	/* Open an element */
    nus_nav_close_func_t nnvs_close;	/* Close an element */
    nus_nav_attrib_func_t nnvs_attrib;	/* A lone attribute */
    nus_nav_text_func_t nnvs_text;	/* Text, comment, or PI */
} nus_nav_sink_t;

/*
 * Emit the node at nid and its subtree to the sink.  An element keeps
 * its prefix, its attributes' prefixes and its namespace nodes; the
 * top one also gets those it inherits, as copy-of copies every
 * namespace node in scope.  A root emits its children.
 */
void
nus_nav_emit_node (nus_workspace_t *pwp, nus_node_id_t nid,
                   const nus_nav_sink_t *sinkp, void *opaque);

#endif /* LIBSLAX_NUS_NAV_H */
