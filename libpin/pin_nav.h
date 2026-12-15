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

#ifndef LIBSLAX_PIN_NAV_H
#define LIBSLAX_PIN_NAV_H

#include <stdint.h>
#include <libxo/xo_buf.h>
#include <libpin/pin_common.h>
#include <libpin/pin_node.h>
#include <libpin/pin_workspace.h>

/*
 * Attributes and namespace nodes are children in the store, but they
 * aren't on the child or descendant axes.
 */
static inline int
pin_nav_is_child_type (pin_node_type_t type)
{
    return type != PIN_TYPE_ATTRIB && type != PIN_TYPE_NS
        && type != PIN_TYPE_ATSTR && type != PIN_TYPE_NSPREF;
}

/*
 * Append the text of nodep's descendants to xbp, in document order.
 */
void
pin_nav_text_collect (pin_workspace_t *pwp, pin_node_t *nodep,
                      xo_buffer_t *xbp);

/*
 * Return the string value of the node at nid: an attribute's or text
 * node's own text, or all its descendant text, which is appended to
 * xbp (initialized and cleaned up by the caller).  Returns NULL when
 * there is no text.  Nothing is interned, so the result is good until
 * xbp changes or the node goes away.
 */
const char *
pin_nav_node_text (pin_workspace_t *pwp, pin_node_id_t nid,
                   xo_buffer_t *xbp);

/*
 * Return the XPath string value of nodep, or "".  An element or root
 * resets xbp and builds its value there.
 */
const char *
pin_nav_string_value (pin_workspace_t *pwp, pin_node_t *nodep,
                      xo_buffer_t *xbp);

/*
 * Return the qualified name of nodep, for name(): "prefix:local" for
 * an element or attribute whose namespace has a prefix (built in xbp,
 * after a reset), else the local name.  Other nodes give "".
 */
const char *
pin_nav_node_name (pin_workspace_t *pwp, pin_node_t *nodep,
                   xo_buffer_t *xbp);

/*
 * Return the namespace URI of nodep, or null when it has none.
 */
pin_name_id_t
pin_nav_node_uri (pin_workspace_t *pwp, pin_node_t *nodep);

/*
 * Set *prefixp and *urip to the strings of nodep's namespace, or
 * NULLs for none.
 */
void
pin_nav_node_ns (pin_workspace_t *pwp, pin_node_t *nodep,
                 const char **prefixp, const char **urip);

/*
 * Walk a slash-separated element path from start, returning the node
 * at the end of the path.  Each step descends to the first direct
 * child element in no namespace with that name; a "." step leaves the
 * current node unchanged, and ".." moves to its parent.  Returns null
 * if any non-trivial step is not found.
 */
pin_node_id_t
pin_nav_node_at_path (pin_workspace_t *pwp, pin_node_id_t start,
                      const char *path, size_t plen);

/*
 * Return the parent of the node at id, or null.
 */
static inline pin_node_id_t
pin_nav_node_parent (pin_workspace_t *pwp, pin_node_id_t id)
{
    pin_node_t *nodep = pin_node_addr(pwp, id);
    return nodep ? nodep->pn_parent : pin_node_id_null_atom();
}

/*
 * Return the number of ancestors of the node at id.
 */
uint32_t
pin_nav_node_height (pin_workspace_t *pwp, pin_node_id_t id);

/*
 * Compare two nodes in document order: negative, zero or positive,
 * as for qsort().  Nodes in different trees are ordered by their
 * roots' ids.
 */
int
pin_nav_doc_compare (pin_workspace_t *pwp, pin_node_id_t id1,
                     pin_node_id_t id2);

/*
 * Sort count ids into document order, using tmp (count entries) as
 * scratch.  The sort is stable.
 */
void
pin_nav_doc_sort (pin_workspace_t *pwp, pin_node_id_t *ids,
                  pin_node_id_t *tmp, uint32_t count);

/*
 * Compare two pin_node_id_t by id, for qsort() and bsearch().
 */
int
pin_nav_id_cmp (const void *one, const void *two);

/*
 * Return TRUE if a proper ancestor of id is in ids, which holds count
 * ids sorted by pin_nav_id_cmp.
 */
int
pin_nav_has_ancestor (pin_workspace_t *pwp, pin_node_id_t id,
                      const pin_node_id_t *ids, uint32_t count);

/*
 * The node test for one step.  The principal node type is attribute
 * on the attribute axis and element everywhere else, so "*" and a
 * name only match that type.  A name test also needs the namespace
 * URI to match: null for an unprefixed name, which matches only a
 * node in no namespace.  "p:*" (pnvt_ns_star) needs only the URI.
 */
typedef uint8_t pin_nav_test_type_t; /* PIN_NAV_TEST_* */

#define PIN_NAV_TEST_NONE	0 /* Matches nothing */
#define PIN_NAV_TEST_NAME	1 /* A name */
#define PIN_NAV_TEST_STAR	2 /* "*" */
#define PIN_NAV_TEST_TEXT	3 /* "text()" */
#define PIN_NAV_TEST_NODE	4 /* "node()" */
#define PIN_NAV_TEST_COMMENT	5 /* "comment()" */

typedef struct pin_nav_test_s {
    pin_nav_test_type_t pnvt_type; /* PIN_NAV_TEST_* */
    pin_node_type_t pnvt_principal; /* PIN_TYPE_ELT or PIN_TYPE_ATTRIB */
    pin_name_id_t pnvt_name;	/* PIN_NAV_TEST_NAME: the local name */
    pin_name_id_t pnvt_uri;	/* PIN_NAV_TEST_NAME: namespace URI, or null */
    int pnvt_ns_star;		/* PIN_NAV_TEST_NAME: "p:*" (any local name) */
} pin_nav_test_t;

/*
 * Return TRUE if nodep passes the test.
 */
int
pin_nav_test_node (pin_workspace_t *pwp, const pin_nav_test_t *ptp,
                   pin_node_t *nodep);

/* XPath axes, for pin_nav_step */
typedef uint8_t pin_nav_axis_t; /* PIN_NAV_AXIS_* */

#define PIN_NAV_AXIS_SELF		1 /* self:: */
#define PIN_NAV_AXIS_CHILD		2 /* child:: */
#define PIN_NAV_AXIS_ATTRIBUTE		3 /* attribute:: */
#define PIN_NAV_AXIS_PARENT		4 /* parent:: */
#define PIN_NAV_AXIS_ANCESTOR		5 /* ancestor:: */
#define PIN_NAV_AXIS_ANCESTOR_OR_SELF	6 /* ancestor-or-self:: */
#define PIN_NAV_AXIS_DESCENDANT		7 /* descendant:: */
#define PIN_NAV_AXIS_DESCENDANT_OR_SELF	8 /* descendant-or-self:: */
#define PIN_NAV_AXIS_FOLLOWING_SIBLING	9 /* following-sibling:: */
#define PIN_NAV_AXIS_PRECEDING_SIBLING	10 /* preceding-sibling:: */

/*
 * Callback for pin_nav_step: add one node to the caller's result.
 * Returns negative to stop the step with an error.
 */
typedef int (*pin_nav_add_func_t)(void *opaque, pin_node_id_t id);

/*
 * Take one step along "axis" from the node at id, passing each node
 * that passes "ptp" to add_func, in axis order (reverse axes nearest
 * first).  Returns 0, or negative on error or an unknown axis.
 */
int
pin_nav_step (pin_workspace_t *pwp, pin_node_id_t id, pin_nav_axis_t axis,
              const pin_nav_test_t *ptp, pin_nav_add_func_t add_func,
              void *opaque);

/*
 * Append name="value" to the attribute string in "buf" (of "size"
 * bytes) at "pos", with a separating space after the first.  The
 * value is escaped (see pin_output_escape_char), at most 6 bytes per
 * character ("&quot;").  Returns the new end, with buf
 * NUL-terminated there; an attribute that doesn't fit is left out.
 */
size_t
pin_nav_format_attrib (char *buf, size_t size, size_t pos,
                       const char *name, const char *value);

/*
 * A sink for pin_nav_emit_node: what to do with each piece of the
 * subtree.  "open" gets the element's attributes and namespace
 * declarations as one string (see pin_nav_format_attrib), or NULL
 * for none, and "prefix" only when the element is in a namespace.
 * "attrib" gets an attribute node copied by itself, and "text" gets
 * text, comment and processing instruction contents, by node type.
 */
typedef void (*pin_nav_open_func_t)(void *opaque, pin_name_id_t name_id,
                                    const char *prefix, const char *name,
                                    char *attribs);
typedef void (*pin_nav_close_func_t)(void *opaque, const char *name);
typedef void (*pin_nav_attrib_func_t)(void *opaque, const char *prefix,
                                      const char *uri, const char *name,
                                      const char *value);
typedef void (*pin_nav_text_func_t)(void *opaque, const char *data,
                                    size_t len, pin_node_type_t type);

typedef struct pin_nav_sink_s {
    pin_nav_open_func_t pnvs_open;	/* Open an element */
    pin_nav_close_func_t pnvs_close;	/* Close an element */
    pin_nav_attrib_func_t pnvs_attrib;	/* A lone attribute */
    pin_nav_text_func_t pnvs_text;	/* Text, comment, or PI */
} pin_nav_sink_t;

/*
 * Emit the node at nid and its subtree to the sink.  An element keeps
 * its prefix, its attributes' prefixes and its namespace nodes; the
 * top one also gets those it inherits, as copy-of copies every
 * namespace node in scope.  A root emits its children.
 */
void
pin_nav_emit_node (pin_workspace_t *pwp, pin_node_id_t nid,
                   const pin_nav_sink_t *sinkp, void *opaque);

#endif /* LIBSLAX_PIN_NAV_H */
