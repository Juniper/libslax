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
 * Parsing input means three distinct areas of work: parsing input, deciding
 * what to do with that input, and then doing it.  Our "pin_source" module
 * does the parsing, giving us back a "token" of input, which we pass to the
 * "rules" code to determine what needs done.  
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
#include <libpsu/psuerror.h>
#include <parrotdb/pacommon.h>
#include <parrotdb/paconfig.h>
#include <parrotdb/pammap.h>
#include <parrotdb/pafixed.h>
#include <parrotdb/paarb.h>
#include <parrotdb/paistr.h>
#include <parrotdb/papat.h>
#include <parrotdb/pabitmap.h>

#include <libpin/pin_common.h>
#include <libpin/pin_source.h>
#include <libpin/pin_rules.h>
#include <libpin/pin_body.h>
#include <libpin/pin_tree.h>
#include <libpin/pin_workspace.h>
#include <libpin/pin_parse.h>
#include <libpin/pin_exec.h>
#include <libpin/pin_output.h>
#include <libpin/pin_output_store.h>
#include <libpin/pin_filter.h>

/* Forward declarations */
static void pin_body_exec_advance(pin_parse_t *parsep);
static void pin_insert_emit_open(pin_parse_t *parsep,
				 struct pin_output_writer_s *wrp,
				 pin_node_t *nodep);
static void pin_insert_emit_text(pin_parse_t *parsep, const char *data,
				 size_t len, pin_node_type_t type);
static void pin_insert_emit_close(pin_parse_t *parsep);
static void pin_insert_emit_attrib(pin_parse_t *parsep, const char *prefix,
				   const char *uri, const char *name,
				   const char *value);
static void pin_parse_output_finish(pin_parse_t *parsep);
static struct pin_output_writer_s *pin_parse_emit_writer(pin_parse_t *parsep,
							 pin_istack_t *psp);
static int pin_is_ws_only(const char *data, size_t len);
static pin_ns_map_id_t pin_insert_find_ns(pin_parse_t *parsep,
					  struct pin_output_writer_s *wrp,
					  pin_node_t *nodep,
					  const char *prefix);
static void pin_body_foreach_body(pin_parse_t *parsep, pin_body_instr_id_t head,
				  pin_body_frame_t *bfp);

#include <libxo/xo.h>
#include <libxo/xo_filter.h>
#include <libpin/pin_filter.h>


/*
 * Find 'name' in the raw attribute string (format: name="value" ...).
 * Returns a pointer to the value and sets *lenp to its length, or
 * returns NULL if the attribute is not found.  The returned pointer
 * points into 'attribs'; it is NOT NUL-terminated.
 */
static const char *
pin_body_find_attrib (const char *attribs, const char *name, size_t *lenp)
{
    if (attribs == NULL || name == NULL)
	return NULL;

    size_t nlen = strlen(name);
    const char *cp = attribs;

    while (*cp) {
	/* Skip whitespace between attributes */
	while (isspace((unsigned char) *cp))
	    cp += 1;
	if (*cp == '\0')
	    break;

	/* Read attribute name */
	const char *aname = cp;
	while (*cp && *cp != '=' && !isspace((unsigned char) *cp))
	    cp += 1;
	size_t alen = cp - aname;

	/* Skip whitespace and '=' */
	while (isspace((unsigned char) *cp))
	    cp += 1;
	if (*cp != '=')
	    break;
	cp += 1;

	/* Skip whitespace before quoted value */
	while (isspace((unsigned char) *cp))
	    cp += 1;
	if (*cp != '"' && *cp != '\'')
	    break;

	/* Read quoted value */
	char q = *cp;
	cp += 1;
	const char *aval = cp;
	while (*cp && *cp != q)
	    cp += 1;
	size_t vlen = cp - aval;
	if (*cp == q)
	    cp += 1;

	/* Check for a match */
	if (alen == nlen && strncmp(aname, name, nlen) == 0) {
	    if (lenp)
		*lenp = vlen;
	    return aval;
	}
    }
    return NULL;
}

/*
 * Parse the raw XML attribute string and feed each name=value pair to
 * the filter via xo_filter_walk_attr.  Called on demand from BIA_IF
 * evaluation -- attributes are only parsed when a condition check needs them.
 */
static void
pin_body_feed_attribs (xo_filter_t *xfp, const char *attribs)
{
    if (xfp == NULL || attribs == NULL || *attribs == '\0')
	return;

    const char *cp = attribs;
    while (*cp) {
	while (isspace((unsigned char) *cp))
	    cp += 1;
	if (*cp == '\0')
	    break;

	const char *name = cp;
	while (*cp && *cp != '=' && !isspace((unsigned char) *cp))
	    cp += 1;
	size_t nlen = cp - name;
	if (nlen == 0)
	    break;

	while (isspace((unsigned char) *cp))
	    cp += 1;
	if (*cp != '=')
	    break;
	cp += 1;

	while (isspace((unsigned char) *cp))
	    cp += 1;
	if (*cp != '"' && *cp != '\'')
	    break;
	char q = *cp++;
	const char *val = cp;
	while (*cp && *cp != q)
	    cp += 1;
	size_t vlen = cp - val;
	if (*cp == q)
	    cp += 1;

	if (memchr(val, '&', vlen) == NULL) {
	    xo_filter_walk_attr(NULL, xfp, name, (ssize_t) nlen,
				val, (ssize_t) vlen);
	    continue;
	}

	/* The string is escaped; the filter sees the decoded value */
	char vbuf[256];
	char *vp = vbuf;
	if (vlen > sizeof(vbuf)) {
	    vp = xo_realloc(NULL, vlen);
	    if (vp == NULL)
		break;
	}

	memcpy(vp, val, vlen);
	size_t dlen = pin_source_unescape(NULL, vp, vlen);
	xo_filter_walk_attr(NULL, xfp, name, (ssize_t) nlen,
			    vp, (ssize_t) dlen);
	if (vp != vbuf)
	    xo_free(vp);
    }
}

/*
 * Evaluate a BIA_IF condition by walking the matched element + attributes
 * through its pre-compiled per-instruction filter.
 * Returns 1 if the condition is true, 0 if false.
 *
 * The filter is "*[test]", and the test reads only attributes,
 * variables and literals (pin_expr_attrs_only), so the element name
 * passed here meets nothing but the "*" step.  That's why the local
 * name will do, without the prefix (or the ":" of a default
 * namespace) the other live filters get from pin_parse_filter_name.
 * If pin_expr_attrs_only ever lets a name test through, keep that
 * name with the frame and pass it here.
 */
static int
pin_body_eval_if (pin_parse_t *parsep, pin_body_instr_t *instr,
		  pin_body_frame_t *bfp)
{
    pin_rulebook_t *rb = parsep->pp_rulebook;
    if (rb == NULL || instr->bi_filter_idx >= rb->prb_if_filter_count)
	return 0;

    xo_filter_t *xfp = rb->prb_if_filters[instr->bi_filter_idx];
    if (xfp == NULL)
	return 0;

    const char *elt = pin_parse_namepool_string(parsep, bfp->pbf_match_name);
    if (elt == NULL)
	return 0;

    xo_filter_walk_open(NULL, xfp, elt, -1);
    pin_body_feed_attribs(xfp, bfp->pbf_match_attribs);

    int result = (xo_filter_walk_status(NULL, xfp) == XO_STATUS_FULL);

    xo_filter_walk_close(NULL, xfp, elt, -1);

    return result;
}

pin_parse_t *
pin_parse_open (pa_mmap_t *pmp, pin_workspace_t *workp, const char *name,
	       const char *input, pin_source_flags_t flags)
{
    pin_source_t *srcp = NULL;
    pin_parse_t *parsep = NULL;
    pin_insert_t *pip = NULL;
    pin_tree_t *ptp = NULL;
    pin_node_t *nodep = NULL;
    char namebuf[PA_MMAP_HEADER_NAME_LEN];

    /*
     * XXX okay, so this is crap, just a bunch of initialization that
     * needs to be broken out in distinct functions.
     */

    srcp = pin_source_open(input, flags);
    if (srcp == NULL)
	goto fail;	/* pin_source_open already reported the error */

    /* The pin_tree_t is the tree we'll be inserting into */
    ptp = calloc(1, sizeof(*ptp));
    if (ptp == NULL) {
	psu_error(input, 0, "out of memory (pin_tree_t)");
	goto fail;
    }

    ptp->pt_infop = pa_mmap_header(pmp, pin_mk_name(namebuf, name, "tree"),
				   PA_TYPE_TREE, 0, sizeof(*ptp->pt_infop));
    ptp->pt_max_depth = 0;
    ptp->pt_workspace = workp;

    /* The pin_insert_t is the point in the tree at which we are inserting */
    pip = calloc(1, sizeof(*pip));
    if (pip == NULL) {
	psu_error(input, 0, "out of memory (pin_insert_t)");
	goto fail;
    }
    pip->pin_tree = ptp;
    pip->pin_depth = 0;
    pip->pin_relation = PIR_CHILD;

    /* And finally, fill in the parse structure */
    parsep = calloc(1, sizeof(*parsep));
    if (parsep == NULL) {
	psu_error(input, 0, "out of memory (pin_parse_t)");
	goto fail;
    }
    parsep->pp_srcp = srcp;
    parsep->pp_insert = pip;

    /* Fill in the default default rule */
    parsep->pp_default_rule.pr_flags = PRF_MATCH_ALL;
    parsep->pp_default_rule.pr_action = PIA_SAVE;

    pin_node_id_t node_atom;
    nodep = pin_node_alloc(workp, &node_atom);
    if (nodep == NULL) {
	psu_error(input, 0, "node pool exhausted");
	goto fail;
    }
    pip->pin_live = 1;
    pip->pin_live_max = 1;
    nodep->pn_type = PIN_TYPE_ROOT;
    nodep->pn_depth = 0;
    nodep->pn_flags = 0;
    nodep->pn_ns_map = PA_NULL_ATOM;
    nodep->pn_name = pin_name_id_null_atom();
    nodep->pn_parent = pin_node_id_null_atom();
    nodep->pn_next = pin_node_id_null_atom();
    nodep->pn_contents = PA_NULL_ATOM;

    ptp->pt_root = node_atom;
    pip->pin_stack[pip->pin_depth].ps_atom = node_atom;
    pip->pin_stack[pip->pin_depth].ps_node = nodep;

    return parsep;

 fail:
    if (pip)
	free(pip);
    if (ptp)
	free(ptp);
    if (parsep)
	free(parsep);
    if (srcp)
	pin_source_destroy(srcp);
    return NULL;
}

static inline pin_boolean_t
pin_parse_building (pin_parse_t *parsep)
{
    return (parsep->pp_builds && parsep->pp_builds->pos_depth > 0);
}

static void
pin_body_frame_cleanup (pin_body_frame_t *bfp);

/*
 * Free the parse handle and everything it owns.  The workspace and the
 * rulebook belong to the caller and must still be open, since cleanup
 * releases store nodes and output state that live in the workspace.
 */
void
pin_parse_destroy (pin_parse_t *parsep)
{
    if (parsep == NULL)
	return;

    pin_parse_output_finish(parsep);
    if (parsep->pp_builds) {
	while (parsep->pp_builds->pos_depth > 0)
	    pin_parse_build_pop(parsep);
	pin_output_stack_cleanup(parsep->pp_builds);
	free(parsep->pp_builds);
	parsep->pp_builds = NULL;
    }
    if (parsep->pp_dests) {
	pin_output_stack_cleanup(parsep->pp_dests);
	free(parsep->pp_dests);
	parsep->pp_dests = NULL;
    }
    if (parsep->pp_result) {
	pin_output_free(parsep->pp_result);
	free(parsep->pp_result);
	parsep->pp_result = NULL;
    }

    pin_exec_state_cleanup(&parsep->pp_exec);
    pin_source_destroy(parsep->pp_srcp);
    if (parsep->pp_ws_pending) {
	free(parsep->pp_ws_pending);
	parsep->pp_ws_pending = NULL;
    }
    if (parsep->pp_strip_stack) {
	free(parsep->pp_strip_stack);
	parsep->pp_strip_stack = NULL;
    }
    free(parsep->pp_dns_stack);
    parsep->pp_dns_stack = NULL;

    free(parsep->pp_cap_data);
    parsep->pp_cap_data = NULL;

    pin_insert_t *pip = parsep->pp_insert;
    if (pip) {
	/* A parse that stops early can leave body frames on the stack */
	pin_body_exec_t *body = &pip->pin_body;
	for (int i = 0; i < body->pbe_depth; i++)
	    pin_body_frame_cleanup(&body->pbe_stack[i]);
	xo_free(body->pbe_stack);

	free(pip->pin_tree);
	free(pip);
    }
    free(parsep);
}

pin_name_id_t
pin_parse_namepool_atom (pin_parse_t *parsep, const char *name)
{
    return pin_namepool_atom(pin_parse_workspace(parsep), name, TRUE);
}

const char *
pin_parse_namepool_string (pin_parse_t *parsep, pin_name_id_t name_id)
{
    return pin_namepool_string(pin_parse_workspace(parsep), name_id);
}

/*
 * Count the nodes in the store, so the debug output can show how
 * large it got.
 */
static void
pin_insert_count_node (pin_insert_t *pip)
{
    pip->pin_live += 1;
    if (pip->pin_live > pip->pin_live_max)
	pip->pin_live_max = pip->pin_live;
}

static void
pin_insert_node_free (pin_insert_t *pip, pin_node_id_t node_atom)
{
    pin_node_free(pip->pin_tree->pt_workspace, node_atom);
    pip->pin_live -= 1;
}

static void
pin_insert_push (pin_insert_t *pip, pin_node_id_t atom, pin_node_t *nodep)
{
    pin_istack_t *parent = &pip->pin_stack[pip->pin_depth];
    pin_rstate_t *statep = parent->ps_statep;
    int parent_retain = parent->ps_context_retain;
    pin_boolean_t parent_hold = parent->ps_hold;
    pin_boolean_t parent_scratch = parent->ps_scratch;

    pip->pin_depth += 1;
    pin_istack_t *frame = &pip->pin_stack[pip->pin_depth];
    frame->ps_atom = atom;
    frame->ps_node = nodep;
    frame->ps_statep = statep;
    frame->ps_action = PIA_NONE;
    frame->ps_old_name = pin_name_id_null_atom();
    frame->ps_context_retain = parent_retain;
    frame->ps_emit = 0;
    frame->ps_prev_atom = pip->pin_prev_atom;
    frame->ps_prev_node = pip->pin_prev_node;
    frame->ps_hold = parent_hold;
    frame->ps_keep_below = FALSE;
    frame->ps_scratch = parent_scratch;
}

static void
pin_insert_pop (pin_insert_t *pip)
{
    pip->pin_stack[pip->pin_depth].ps_atom = pin_node_id_null_atom();
    pip->pin_stack[pip->pin_depth].ps_node = NULL;
    pip->pin_depth -= 1;
}

/*
 * Push a frame for an output element, nested in the innermost open
 * element.  It has no node; "name_id" is kept to match its close.
 */
static pin_istack_t *
pin_insert_push_output (pin_insert_t *pip, pin_name_id_t name_id,
			pin_action_type_t action, unsigned emit)
{
    pin_istack_t *parent = pin_insert_top_frame(pip);
    pin_rstate_t *statep = parent->ps_statep;
    int parent_retain = parent->ps_context_retain;

    pip->pin_odepth += 1;
    pin_istack_t *frame = &pip->pin_ostack[pip->pin_odepth];
    bzero(frame, sizeof(*frame));
    frame->ps_statep = statep;
    frame->ps_action = action;
    frame->ps_old_name = name_id;
    frame->ps_context_retain = parent_retain;
    frame->ps_emit = emit;
    frame->ps_idepth = pip->pin_depth;

    return frame;
}

/*
 * Pop the innermost output element, closing it in the output if it
 * was opened there.
 */
static void
pin_insert_pop_output (pin_parse_t *parsep)
{
    pin_insert_t *pip = parsep->pp_insert;
    pin_istack_t *psp = &pip->pin_ostack[pip->pin_odepth];
    unsigned emit = psp->ps_emit;

    bzero(psp, sizeof(*psp));
    pip->pin_odepth -= 1;

    if (emit & PSE_OPEN)
	pin_insert_emit_close(parsep);
}

static inline pin_boolean_t
pin_parse_is_attrib (pin_node_type_t type)
{
    if (type == PIN_TYPE_ATSTR || type == PIN_TYPE_ATTRIB
	|| type == PIN_TYPE_NS)
	return TRUE;
    return FALSE;
}

/*
 * Insert a node into the insertion point
 */
static pin_node_id_t
pin_insert_node (pin_insert_t *pip, const char *msg,
		const char *data, size_t len,
		pin_node_type_t type, pin_name_id_t name_id, pa_atom_t contents)
{
    /*
     * Below a discarded element, only elements (with their attributes
     * and namespaces) are kept, as ancestors for what's inside them.
     */
    pin_istack_t *psp = pin_insert_input_frame(pip);
    if (psp->ps_action == PIA_DISCARD && type != PIN_TYPE_ELT
	    && !pin_parse_is_attrib(type))
	return pin_node_id_null_atom();

    pin_node_id_t node_atom;
    pin_node_t *nodep = pin_node_alloc(pip->pin_tree->pt_workspace, &node_atom);
    if (nodep == NULL)
	return pin_node_id_null_atom();
    pin_insert_count_node(pip);

    /* Initialize our fields */
    nodep->pn_type = type;
    nodep->pn_flags = 0;
    nodep->pn_ns_map = PA_NULL_ATOM;
    nodep->pn_name = name_id;
    nodep->pn_contents = contents;

    /*
     * If we don't have a child, make one.  Otherwise append it.  The
     * previous last child is kept so the new node can be unlinked
     * again while it is still the last.
     */
    psu_log("%s: [%.*s] %u / %u (depth %u)", msg, (int) len, data,
	    pin_name_id_atom_of(name_id), contents, psp->ps_node->pn_depth + 1);

    if (psp->ps_node->pn_contents == PA_NULL_ATOM) {
	/* Record us as the child of the current stack node */
	pin_node_set_child(psp->ps_node, node_atom);
	pip->pin_prev_atom = pin_node_id_null_atom();
	pip->pin_prev_node = NULL;

	/* Set our "parent" as the current node */
	nodep->pn_next = psp->ps_atom;

    } else {
	/* Append our node as the next child */
	nodep->pn_next = psp->ps_atom;
	psp->ps_last_node->pn_next = node_atom;
	pip->pin_prev_atom = psp->ps_last_atom;
	pip->pin_prev_node = psp->ps_last_node;
    }

    /* Mark the "last" as us */
    psp->ps_last_atom = node_atom;
    psp->ps_last_node = nodep;

    nodep->pn_parent = psp->ps_atom;
    nodep->pn_depth = psp->ps_node->pn_depth + 1;

    /* Update pin_maxdepth */
    if (nodep->pn_depth > pip->pin_maxdepth)
	pip->pin_maxdepth = nodep->pn_depth;

    return node_atom;
}

/*
 * Insert a namespace node as the next in the NS chain for parent_atom.
 * prev_ns_nodep is NULL for the first NS node (sets parent's pn_contents),
 * or points to the previous NS node (updates its pn_next).
 * Returns the newly allocated NS node so the caller can pass it as prev on
 * the next call.
 */
static pin_node_t *
pin_insert_ns_node (pin_insert_t *pip, const char *msg,
		   const char *data, size_t len, pin_node_id_t parent_atom,
		   pin_node_t *prev_ns_nodep,
		   pin_node_type_t type, pin_name_id_t name_id,
		   pa_atom_t contents)
{
    pin_node_id_t node_atom;
    pin_node_t *nodep = pin_node_alloc(pip->pin_tree->pt_workspace, &node_atom);
    if (nodep == NULL)
	return NULL;
    pin_insert_count_node(pip);

    /* Initialize our fields */
    nodep->pn_type = type;
    nodep->pn_ns_map = PA_NULL_ATOM;
    nodep->pn_name = name_id;
    nodep->pn_contents = contents;

    psu_log("%s: [%.*s] %u / %u (depth %u)", msg, (int) len, data,
	    pin_name_id_atom_of(name_id), contents, pip->pin_depth + 1);

    nodep->pn_flags = 0;
    nodep->pn_parent = parent_atom;

    /*
     * Namespace nodes come before the attributes, which may already be
     * there when an "xmlns" follows an attribute.  So the new node goes
     * after the previous NS node, or first, and is the last child only
     * when nothing follows it.
     */
    pin_istack_t *psp = &pip->pin_stack[pip->pin_depth];
    if (prev_ns_nodep) {
	nodep->pn_next = prev_ns_nodep->pn_next;
	prev_ns_nodep->pn_next = node_atom;
    } else if (psp->ps_node->pn_contents != PA_NULL_ATOM) {
	nodep->pn_next = pin_node_child(psp->ps_node);
	pin_node_set_child(psp->ps_node, node_atom);
    } else {
	nodep->pn_next = parent_atom;
	pin_node_set_child(psp->ps_node, node_atom);
    }

    if (pin_node_id_equal(nodep->pn_next, parent_atom)) {
	psp->ps_last_atom = node_atom;
	psp->ps_last_node = nodep;
    }

    /* Set our depth */
    nodep->pn_depth = psp->ps_node->pn_depth + 1;

    /* Update pin_maxdepth */
    if (nodep->pn_depth > pip->pin_maxdepth)
	pip->pin_maxdepth = nodep->pn_depth;

    return nodep;
}

/*
 * Find the parent of a node
 */
static inline pin_node_t *
pin_node_parent (pin_workspace_t *pwp, pin_node_t *nodep)
{
    if (pin_node_id_is_null(nodep->pn_parent))
	return NULL;

    return pin_node_addr(pwp, nodep->pn_parent);
}

/*
 * We follow each node up the hierarchy, looking at each child.  When
 * we're past the namespace nodes, we move on.  Then we have follow
 * the chain of siblings to find our parent.  If we get to the root,
 * we're done.
 */
static pin_ns_map_id_t
pin_parse_find_ns_atom (pin_parse_t *parsep, pin_node_t *nodep,
		       pin_name_id_t pref_id)
{
    pin_workspace_t *pwp = parsep->pp_insert->pin_tree->pt_workspace;
    pin_node_t *curp, *childp;
    pin_ns_map_t *ns_map;

    for (curp = nodep; curp; curp = pin_node_parent(pwp, curp)) {
	for (childp = pin_node_addr(pwp, pin_node_child(curp)); childp;
	     childp = pin_node_addr(pwp, childp->pn_next)) {
	    if (childp->pn_type != PIN_TYPE_NS)
		break;		/* Done with namespaces */

	    /* The namespace mapping number is in the node's contents */
	    pin_ns_map_id_t ns_id = pin_node_ns_contents(childp);
	    ns_map = pin_ns_map_addr(pwp, ns_id);
	    if (ns_map != NULL && pin_name_id_equal(ns_map->pnm_prefix, pref_id))
		return ns_id; /* Match! */
	}
    }

    return pin_ns_map_id_null_atom();
}

/*
 * Find a namespace mapping for the given prefix and return it.  We are
 * forced to search upward thru the hierarchy to find the mapping, which
 * is expensive, but this operation will mostly naturally be done as the
 * tree is being built, so the number of trailing subling nodes should be
 * very low.
 */
/*
 * The name the live filters see for an element: its local name, or
 * "prefix:local" when it has a prefix, or ":local" when it is in a
 * default namespace ("dns").  Every name the live filters hold is
 * unprefixed (a prefixed match pattern keeps the whole input
 * instead), so an element in a namespace never matches a name test.
 */
static const char *
pin_parse_filter_name (char *buf, size_t bufsiz, const char *prefix,
		       const char *local, bool dns)
{
    if (prefix == NULL) {
	if (!dns)
	    return local;
	prefix = "";
    }

    /* Too long to fit: any string with a colon will do */
    if (snprintf(buf, bufsiz, "%s:%s", prefix, local) >= (int) bufsiz)
	return ":";

    return buf;
}

static pin_ns_map_id_t
pin_parse_find_ns (pin_parse_t *parsep, pin_node_t *nodep, const char *prefix)
{
    pin_workspace_t *pwp = parsep->pp_insert->pin_tree->pt_workspace;
    pin_name_id_t pref_id;

    if (prefix == NULL) {
	/* If the prefix is NULL, we're looking for the default prefix */
	pref_id = pin_name_id_null_atom();

    } else {
	/*
	 * Find the atom for the prefix; if there isn't one, then it
	 * cannot have been defined, which is likely a syntax error.
	 */
	pref_id = pin_namepool_atom(pwp, prefix, FALSE);
	if (pin_name_id_is_null(pref_id))
	    return pin_ns_map_id_null_atom();
    }

    return pin_parse_find_ns_atom(parsep, nodep, pref_id);
}

static void
pin_insert_attribs (pin_parse_t *parsep, pin_node_t *nodep, const char *data)
{
    pin_insert_t *pip = parsep->pp_insert;
    pa_arb_t *prp = pip->pin_tree->pt_workspace->pw_textpool;
    size_t len = strlen(data);
    pa_arb_atom_t data_atom = pa_arb_alloc(prp, len + 1);
    char *cp = pa_arb_atom_addr(prp, data_atom);

    if (cp == NULL)
	return;

    memcpy(cp, data, len);
    cp[len] = '\0';

    pin_node_id_t node_atom;
    node_atom = pin_insert_node(pip, "pin_insert_attribs", data, len,
			       PIN_TYPE_ATSTR, pin_name_id_null_atom(), pa_arb_atom_of(data_atom));
    if (pin_node_id_is_null(node_atom)) {
	pa_arb_free_atom(prp, data_atom);
	return;
    }

    /* Mark the attributes as present (but not extracted) */
    nodep->pn_flags |= PNF_ATTRIBS_PRESENT;
}

size_t
pin_parse_format_attrib (char *buf, size_t size, size_t pos,
			 const char *name, const char *value)
{
    size_t start = pos;

    if (pos > 0 && pos < size)
	buf[pos++] = ' ';

    for (const char *cp = name; *cp && pos < size; cp++)
	buf[pos++] = *cp;
    if (pos < size)
	buf[pos++] = '=';
    if (pos < size)
	buf[pos++] = '"';

    for (const char *cp = value; *cp && pos < size; cp++) {
	const char *esc = pin_output_escape_char((unsigned char) *cp, 1);
	if (esc == NULL) {
	    buf[pos++] = *cp;
	} else {
	    size_t elen = strlen(esc);
	    if (pos + elen <= size) {
		memcpy(buf + pos, esc, elen);
		pos += elen;
	    } else {
		pos = size;
	    }
	}
    }

    if (pos + 2 > size) {
	if (start < size)
	    buf[start] = '\0';
	return start;
    }

    buf[pos++] = '"';
    buf[pos] = '\0';
    return pos;
}

/*
 * Returns NULL for success, or static error message text
 */
static const char *
pin_parse_next_attrib (char **content, char *endp,
		      char **namep, size_t *namelenp,
		      char **valuep, size_t *valuelenp)
{
    char *cp = *content;

    if (cp == NULL)
	return NULL;		/* Should not occur */

    char *name = pin_skipws(cp, endp - cp, 1);
    if (name == NULL) {		/* End of attributes */
	*content = NULL;	/* Mark end of attributes */
	return NULL;
    }

    cp = memchr(name, '=', endp - name);
    if (cp == NULL)
	return "invalid attribute; missing '='";

    /* Trim space off end of attribute name */
    size_t namelen = cp - name;
    char *sp = cp - 1;
    sp = pin_skipws(sp, sp - name, -1); /* Trim trailing ws */
    if (sp != NULL)
	namelen = &sp[1] - name;

    cp += 1;			/* Move over '=' */

    char *value = pin_skipws(cp, endp - cp, 1);
    if (value == NULL || value[1] == '\0')
	return "invalid attribute; missing value";

    char quote = *value++; /* Record and skip leading quote character */
    cp = memchr(value, quote, endp - value);
    if (cp == NULL)
	return "invalid attribute; missing trailing quote";

    /* Fill in the caller's value */
    *valuelenp = cp - value;
    *valuep = value;
    *content = cp + 1;		/* Move over the closing quote */
    *namep = name;
    *namelenp = namelen;

    return NULL;
}

/*
 * Return true if an element opening now, with attributes "attribs",
 * is in a default namespace: it declares a non-empty "xmlns", or
 * declares none and its parent is.  Notes in pp_dns_seen that the
 * input has one, so element opens know to look for it.
 */
static bool
pin_parse_open_dns (pin_parse_t *parsep, char *attribs)
{
    bool dns = parsep->pp_strip_len > 0 && parsep->pp_dns_stack
	&& parsep->pp_dns_stack[parsep->pp_strip_len - 1];

    if (attribs == NULL || strstr(attribs, PIN_XMLNS_LEADER) == NULL)
	return dns;

    char *content = attribs;
    char *endp = content + strlen(content);
    char *name, *value;
    size_t namelen, valuelen;

    for (;;) {
	if (pin_parse_next_attrib(&content, endp, &name, &namelen,
				  &value, &valuelen) != NULL
		|| content == NULL)
	    break;

	if (namelen == sizeof(PIN_XMLNS_LEADER) - 1
		&& strncmp(name, PIN_XMLNS_LEADER, namelen) == 0) {
	    dns = (valuelen != 0);
	    if (dns)
		parsep->pp_dns_seen = TRUE;
	    break;
	}
    }

    return dns;
}

/*
 * Extract attributes into proper nodes.  Loop through the input
 * string, parsing out attributes (name=value), and generating
 * namespace and attribute nodes.  Namespaces (PIN_TYPE_NS) are handled
 * distinctly from other attributes (PIN_TYPE_ATTRIB).  For namespaces,
 * the pn_name is the PA_NULL_ATOM and the pn_contents is the prefix
 * mapping, which is an index into the prefix mapping table, providing
 * some reuse of prefix-to-uri relationships.  For attributes, the
 * pn_name is the name (an index into the namepool) and the
 * pn_contents is the value (an index into the string table).
 *
 * Namespaces are a pain, but a necessary one; they are handled
 * differently from other attributes, in that they use the namepool
 * for both their prefixes and their values, since we assume the
 * strings will continue to appear.  It also allows us to compare
 * namespace URIs by comparing atom numbers, rather than strcmp.  We
 * record the prefix-to-namespace mapping in the ns_map, and then
 * record that mapping as the value (pn_contents) of the PIN_TYPE_NS
 * node.
 *
 * For attributes, our "name" can be a prefix:local-name so we need to
 * look for a ':' to know.  If we find one, we find an atom number for
 * that prefix and record it in the node.  We'll come back later and
 * turn this into a proper prefix mapping, but at this point, we might
 * not have seen the namespace definition for this prefix.  This can
 * occur legally, since XML attributes are defined as unordered:
 *
 *    <a b:foo="x" xmlns:b="b.org"/>
 *
 * So we're forced to whiffle thru the attributes twice, once to build
 * them and once to ns_map them.  Note: This is sad, since it means that
 * we have to allocate a node just to hold our prefix atom until we have
 * processed all attributes and can safely perform the prefix mapping.
 *
 * With this long a comment, you're sure to realize this is a tricky
 * part, right?
 */
#define PIN_IAX_NS	(1<<0)	/* Extract namespace declarations */
#define PIN_IAX_ATTRIB	(1<<1)	/* Extract other attributes */

static void
pin_insert_attribs_extract (pin_parse_t *parsep, pin_output_writer_t *wrp,
			   pin_node_id_t node_atom, pin_node_t *nodep,
			   char *attrib, unsigned which)
{
    pin_insert_t *pip = parsep->pp_insert;
    pin_workspace_t *pwp = pip->pin_tree->pt_workspace;
    pa_arb_t *prp = pwp->pw_textpool;
    size_t len = strlen(attrib);
    char *content = attrib, *endp = content + len, *name, *value;
    size_t namelen, valuelen;
    pin_name_id_t name_id;
    pin_node_id_t attrib_atom;
    pa_arb_atom_t value_atom;
    int hit = FALSE;
    const char *msg;
    pin_node_t *prev_ns_nodep = NULL; /* Previous NS node for chaining */

    for (;;) {
	msg = pin_parse_next_attrib(&content, endp, &name, &namelen,
				   &value, &valuelen);
	if (msg) {
	    pin_source_failure(parsep->pp_srcp, 0, msg);
	    break;
	}
	if (content == NULL)
	    break;		/* Normal end-of-attributes detected */

	if (name == NULL || value == NULL)
	    break;		/* Should not occur */

	name[namelen] = '\0'; /* NUL-terminate our name */
	value[valuelen] = '\0'; /* NUL-terminate our value */

	/* Namespace attributes start with "xmlns" */
	static const char xmlns[] = "xmlns";
	size_t xmlns_len = sizeof(xmlns) - 1;

	/*
	 * Is it a namespace?  Does it start with the magic leading "xmlns"
	 * string?
	 */
	if (name != NULL && strncmp(name, xmlns, xmlns_len) == 0) {
	    if (!(which & PIN_IAX_NS))
		continue;

	    /* Values are stored decoded */
	    valuelen = pin_source_unescape(parsep->pp_srcp, value, valuelen);
	    value[valuelen] = '\0';

	    /* Skip the "xmlns:?" leading string */
	    name += xmlns_len;
	    if (*name == ':')
		name += 1;	/* Skip over the ':' */
	    if (*name == '\0')
		name = NULL;	/* Empty prefix == the "default" namespace */
	    if (*value == '\0')
		value = NULL;	/* Empty value == the "null" namespace */

	    pin_ns_map_id_t ns_id = pin_ns_find(pwp, name, value, TRUE);
	    if (pin_ns_map_id_is_null(ns_id)) {
		pin_source_failure(parsep->pp_srcp, 0,
				  "namespace create/find failed");
		break;
	    }

	    prev_ns_nodep = pin_insert_ns_node(pip,
					 "pin_insert_attribs_extract(ns)",
					 name, name ? strlen(name) : 0,
					 node_atom, prev_ns_nodep,
					 PIN_TYPE_NS, pin_name_id_null_atom(),
					 pa_fixed_atom_of(pin_ns_map_id_atom_of(ns_id)));
	    if (prev_ns_nodep == NULL) {
		pin_source_failure(parsep->pp_srcp, 0,
				  "attribute insert (ns) failed");
		break;
	    }

	} else if (!(which & PIN_IAX_ATTRIB)) {
	    continue;		/* Skip other attributes */

	} else {
	    char *prefix;
	    pin_name_id_t pref_id;
	    char *localp = strchr(name, ':');
	    if (localp) {
		*localp++ = '\0';
		prefix = name;
		pref_id = pin_namepool_atom(pwp, prefix, TRUE);
	    } else {
		localp = name;
		prefix = NULL;
		pref_id = pin_name_id_null_atom();
	    }

	    /* Normal attribute */
	    name_id = pin_namepool_atom(pwp, localp, TRUE);
	    if (pin_name_id_is_null(name_id))
		break;

	    value_atom = pa_arb_alloc_string(prp, value);
	    if (pa_arb_is_null(value_atom))
		break;

	    /* Values are stored decoded; decode the copy, not "attrib" */
	    char *vp = pa_arb_atom_addr(prp, value_atom);
	    vp[pin_source_unescape(parsep->pp_srcp, vp, valuelen)] = '\0';

	    attrib_atom = pin_insert_node(pip, "pin_insert_attribs_extract",
				 name, strlen(name),
				 PIN_TYPE_ATTRIB, name_id, pa_arb_atom_of(value_atom));
	    if (pin_node_id_is_null(attrib_atom)) {
		pin_source_failure(parsep->pp_srcp, 0,
				  "attribute insert failed");
		pa_arb_free_atom(prp, value_atom);
		break;
	    }

	    if (!pin_name_id_is_null(pref_id)) {
		/*
		 * We have to stash our prefix atom in a special
		 * temporary node of type PIN_TYPE_NSPREF.  After all
		 * the attributes are processed and all namespaces
		 * have been defined, we'll loop thru and set
		 * real ns_map values.
		 */
		pin_node_id_t stash_id = pin_insert_node(pip,
				 "pin_insert_attribs_extract (stash)",
				 name, strlen(name),
				 PIN_TYPE_NSPREF, pin_name_id_null_atom(),
				 pin_name_id_atom_of(pref_id));
		if (pin_node_id_is_null(stash_id)) {
		    pin_source_failure(parsep->pp_srcp, 0,
				      "attribute (stash) insert failed");
		    pa_arb_free_atom(prp, value_atom);
		    break;
		}
	    }
	}

	hit = TRUE;
    }

    /*
     * Now that all the namespaces are known, give each prefixed
     * attribute its mapping.  The PIN_TYPE_NSPREF node that follows
     * the attribute holds the prefix atom; it is unlinked and freed.
     */
    pin_istack_t *psp = &pip->pin_stack[pip->pin_depth];
    pin_node_id_t child_id = pin_node_child(nodep);
    pin_node_id_t prev_id = pin_node_id_null_atom();
    pin_node_t *prev = NULL;

    while (!pin_node_id_is_null(child_id)) {
	pin_node_t *childp = pin_node_addr(pwp, child_id);
	if (childp == NULL)
	    break;

	if (childp->pn_type == PIN_TYPE_NSPREF && prev != NULL) {
	    pin_name_id_t stashed_pref = pin_name_id(childp->pn_contents);
	    const char *prefix = pin_namepool_string(pwp, stashed_pref);
	    pin_ns_map_id_t ns_id = pin_insert_find_ns(parsep, wrp, nodep,
						       prefix ?: "");
	    if (pin_ns_map_id_is_null(ns_id)) {
		const char *local = pin_namepool_string(pwp, prev->pn_name);
		pin_source_failure(parsep->pp_srcp, 0,
				  "namespace mapping not found for %s:%s",
				  prefix ?: "", local ?: "");
	    }
	    pin_node_set_ns_map(prev, ns_id);

	    prev->pn_next = childp->pn_next;
	    if (psp->ps_last_node == childp) {
		psp->ps_last_atom = prev_id;
		psp->ps_last_node = prev;
	    }
	    pin_insert_node_free(pip, child_id);
	    child_id = prev->pn_next;
	    continue;
	}

	if (!pin_parse_is_attrib(childp->pn_type))
	    break;

	prev = childp;
	prev_id = child_id;
	child_id = childp->pn_next;
    }

    /* Mark the attributes as present and extracted */
    if (hit)
	nodep->pn_flags |= PNF_ATTRIBS_PRESENT | PNF_ATTRIBS_EXTRACTED;
}

/*
 * The mode an element is dispatched in, with the precedence
 * pin_parse_current_filter() uses: an enclosing apply-templates' mode,
 * then the parse-wide mode; null for the default mode.
 */
static pin_name_id_t
pin_parse_current_mode (pin_parse_t *parsep)
{
    pin_body_exec_t *body = &parsep->pp_insert->pin_body;

    if (body->pbe_depth > 0) {
	pin_body_frame_t *bfp = &body->pbe_stack[body->pbe_depth - 1];
	if (!pin_name_id_is_null(bfp->pbf_apply_mode_id))
	    return bfp->pbf_apply_mode_id;
    }

    const char *ctx_mode = parsep->pp_context.pctx_mode;
    if (ctx_mode != NULL && ctx_mode[0] != '\0')
	return pin_namepool_atom(pin_parse_workspace(parsep), ctx_mode, FALSE);

    return pin_name_id_null_atom();
}

/*
 * Returns the xo_filter_t that should be used for the currently active
 * body frame: if the innermost frame is dispatching apply-templates
 * children under a named mode, that mode's own filter (looked up in
 * pp_rulebook); else if a parse-wide mode was set via pin_parse_set_mode(),
 * that mode's filter; otherwise parsep->pp_filter, the default-mode filter.
 */
static xo_filter_t *
pin_parse_current_filter (pin_parse_t *parsep)
{
    pin_insert_t *pip = parsep->pp_insert;
    pin_body_exec_t *body = &pip->pin_body;

    if (body->pbe_depth > 0) {
	pin_body_frame_t *bfp = &body->pbe_stack[body->pbe_depth - 1];
	if (!pin_name_id_is_null(bfp->pbf_apply_mode_id) && parsep->pp_rulebook) {
	    xo_filter_t *xfp = pin_rulebook_get_mode_filter(parsep->pp_rulebook,
							    bfp->pbf_apply_mode_id);
	    if (xfp)
		return xfp;
	}
    }

    const char *ctx_mode = parsep->pp_context.pctx_mode;
    if (ctx_mode != NULL && ctx_mode[0] != '\0' && parsep->pp_rulebook) {
	pin_name_id_t mode_id = pin_namepool_atom(pin_parse_workspace(parsep),
						  ctx_mode, FALSE);
	if (!pin_name_id_is_null(mode_id)) {
	    xo_filter_t *xfp = pin_rulebook_get_mode_filter(parsep->pp_rulebook,
							    mode_id);
	    if (xfp)
		return xfp;
	}
    }

    return parsep->pp_filter;
}

/* Flags for pin_insert_open_flags() */
#define PIN_IOF_RETAIN	(1<<0)	/* Retained input only; never output */
#define PIN_IOF_INPUT	(1<<1)	/* Input copied to the output; keep it */

static void pin_insert_open_attribs(pin_parse_t *parsep,
				    struct pin_output_writer_s *wrp,
				    pin_node_id_t node_atom, pin_node_t *nodep,
				    const char *prefix, const char *name,
				    char *attribs, pin_action_type_t type,
				    pin_boolean_t input);
static void pin_body_open_match(pin_parse_t *parsep, pin_body_frame_t *bfp);
static void pin_insert_open_discard(pin_parse_t *parsep,
				    pin_name_id_t name_id, const char *prefix,
				    const char *name, const char *attribs,
				    pin_rstate_t *statep);
static void pin_insert_text_flags(pin_parse_t *parsep, const char *data,
				  size_t len, pin_node_type_t type,
				  unsigned flags);

/*
 * Find the namespace for an element's or attribute's prefix: in the
 * store (the
 * element and its stored ancestors), then in the scope of the output
 * "wrp" it is sent to, since the declaration may be on an output
 * ancestor, which isn't in the store.
 */
static pin_ns_map_id_t
pin_insert_find_ns (pin_parse_t *parsep, pin_output_writer_t *wrp,
		    pin_node_t *nodep, const char *prefix)
{
    pin_ns_map_id_t ns_id = pin_parse_find_ns(parsep, nodep, prefix);
    if (!pin_ns_map_id_is_null(ns_id))
	return ns_id;

    pin_insert_t *pip = parsep->pp_insert;
    if (wrp == NULL)
	return ns_id;

    const char *uri = pin_output_ns_lookup(wrp, prefix);
    if (uri == NULL)
	return ns_id;

    return pin_ns_find(pip->pin_tree->pt_workspace, prefix, uri, TRUE);
}

/*
 * Take an output-only element out of the store, once it has been
 * sent to the output.  It is the last child of the store frame "sfp";
 * "had_child", "last_atom" and "last_nodep" are that frame's child
 * state from before the element was inserted.  The element's own
 * children are only its attributes and namespaces.
 */
static void
pin_insert_drop_open (pin_parse_t *parsep, pin_istack_t *sfp,
		      pin_boolean_t had_child, pin_node_id_t last_atom,
		      pin_node_t *last_nodep, pin_node_id_t node_atom,
		      pin_node_t *nodep)
{
    pin_workspace_t *pwp = parsep->pp_insert->pin_tree->pt_workspace;

    if (had_child)
	last_nodep->pn_next = sfp->ps_atom;
    else
	pin_node_set_child(sfp->ps_node, pin_node_id_null_atom());
    sfp->ps_last_atom = last_atom;
    sfp->ps_last_node = last_nodep;

    pin_node_id_t cid = pin_node_child(nodep);
    while (!pin_node_id_is_null(cid)
	       && !pin_node_id_equal(cid, node_atom)) {
	pin_node_t *childp = pin_node_addr(pwp, cid);
	if (childp == NULL || childp->pn_depth <= nodep->pn_depth)
	    break;

	pin_node_id_t next = childp->pn_next;
	if (childp->pn_type == PIN_TYPE_ATTRIB
		|| childp->pn_type == PIN_TYPE_ATSTR)
	    pa_arb_free_atom(pwp->pw_textpool, pin_node_text(childp));
	pin_insert_node_free(parsep->pp_insert, cid);
	cid = next;
    }

    pin_insert_node_free(parsep->pp_insert, node_atom);
}

/*
 * Open an element.  Input (PIN_IOF_RETAIN or PIN_IOF_INPUT) goes on
 * the input stack, with a node in the store.  Unless it's retained
 * input, it is also sent to the output if content goes there.
 *
 * Anything else is an output element: it goes on the output stack,
 * with no node.  It is built in the store just long enough to send it
 * (with its attributes) to the output.  With nowhere to send it, it
 * and its content are dropped.
 */
static void
pin_insert_open_flags (pin_parse_t *parsep, pin_name_id_t name_id,
		       const char *prefix, const char *name, char *attribs,
		       pin_action_type_t type, unsigned flags)
{
    if (parsep->pp_capture > 0)
	return;

    pin_insert_t *pip = parsep->pp_insert;

    if (pin_name_id_is_null(name_id))
	return;

    pin_boolean_t output = !(flags & (PIN_IOF_RETAIN | PIN_IOF_INPUT));
    pin_istack_t *top = pin_insert_top_frame(pip);
    pin_istack_t *sfp = pin_insert_input_frame(pip);

    /*
     * Inside a discarded element, push a phantom instead.  Discarding
     * input drops what's opened below it, input or output; an output
     * element only covers the output below it.
     */
    pin_istack_t *dfp = output ? top : sfp;
    if (dfp->ps_action == PIA_DISCARD
	    && !(output && pin_parse_building(parsep))) {
	if (output)
	    pin_insert_push_output(pip, name_id, PIA_DISCARD, 0);
	else
	    pin_insert_open_discard(parsep, name_id, prefix, name, attribs,
				    sfp->ps_statep);
	return;
    }

    pin_output_writer_t *wrp = NULL;
    if (!(flags & PIN_IOF_RETAIN))
	wrp = pin_parse_emit_writer(parsep, top);

    if (output && wrp == NULL) {
	pin_insert_push_output(pip, name_id, PIA_DISCARD, 0);
	return;
    }

    /* Remember where an output element goes, to take it out again */
    pin_boolean_t had_child = (sfp->ps_node->pn_contents != PA_NULL_ATOM);
    pin_node_id_t last_atom = sfp->ps_last_atom;
    pin_node_t *last_nodep = sfp->ps_last_node;

    pin_node_id_t node_atom;
    node_atom = pin_insert_node(pip, "pin_insert_open",
			       name, strlen(name),
			       PIN_TYPE_ELT, name_id, PA_NULL_ATOM);
    if (pin_node_id_is_null(node_atom))
	return;

    pin_node_t *nodep = pin_node_addr(pip->pin_tree->pt_workspace, node_atom);

    /*
     * An input element sent to the output keeps all its attributes in
     * the store, since its descendants may read them, but only the ones
     * the rule asked for are sent.  The rest are added after the open
     * is sent, from a copy, since extracting changes the string.
     */
    char *rest_attribs = NULL;
    if (!output && wrp && attribs && type != PIA_SAVE_ATTRIB
	    && type != PIA_SAVE_ATSTR)
	rest_attribs = strdup(attribs);

    /* Push our node on the stack */
    pin_insert_push(pip, node_atom, nodep);
    if (flags & PIN_IOF_RETAIN)
	pin_insert_input_frame(pip)->ps_hold = TRUE;

    /* The filter tracks input nodes; an output one won't last */
    xo_filter_t *cur_filter = pin_parse_current_filter(parsep);
    if (cur_filter && !output)
	pin_filter_set_cur_node(cur_filter, node_atom);

    pin_insert_open_attribs(parsep, wrp, node_atom, nodep, prefix, name,
			    attribs, type, !output);

    if (wrp)
	pin_insert_emit_open(parsep, wrp, nodep);

    if (rest_attribs) {
	pin_insert_attribs_extract(parsep, wrp, node_atom, nodep, rest_attribs,
				   PIN_IAX_ATTRIB);
	free(rest_attribs);
    }

    if (!output) {
	if (wrp)
	    pip->pin_stack[pip->pin_depth].ps_emit = PSE_CONTENT | PSE_OPEN;
	return;
    }

    pin_istack_t *psp = &pip->pin_stack[pip->pin_depth];
    bzero(psp, sizeof(*psp));
    pin_insert_pop(pip);
    pin_insert_drop_open(parsep, sfp, had_child, last_atom, last_nodep,
			 node_atom, nodep);
    pin_insert_push_output(pip, name_id, PIA_NONE, PSE_CONTENT | PSE_OPEN);
}

/*
 * Add the attributes and namespaces of a just-opened element, as
 * "type" (PIA_*) asks, and find its namespace.  An unprefixed input
 * element ("input") takes the default namespace in scope in the
 * store; an output one is written as it is, and the writer declares
 * what it needs.
 */
static void
pin_insert_open_attribs (pin_parse_t *parsep, pin_output_writer_t *wrp,
			 pin_node_id_t node_atom, pin_node_t *nodep,
			 const char *prefix, const char *name, char *attribs,
			 pin_action_type_t type, pin_boolean_t input)
{
    if (attribs) {
	enum { SAVE_NONE, SAVE_NS, SAVE_STRING, SAVE_FULL } save = SAVE_NONE;

	/*
	 * Do we need only namespaces?  Should we do full attributes?
	 *
	 * Use a trivial strstr() test for namespaces; might not be
	 * true, but it's dirt cheap.  We know that namespaces are
	 * either "xmlns:pref='url'" or "xmlns='url'", so we're sure
	 * not to miss one.
	 *
	 * Past that, it depends on the "act", but if we're asked
	 * to save-attributes-as-string (PIA_SAVE_ATSTR) and we
	 * see a namespace, we force the full save.
	 */
	if (type == PIA_SAVE_ATTRIB) {
	    save = SAVE_FULL;
	} else if (strstr(attribs, PIN_XMLNS_LEADER) == NULL) {
	    if (type == PIA_SAVE_ATSTR)
		save = SAVE_STRING;
	} else if (type == PIA_SAVE_ATSTR) {
	    save = SAVE_FULL;
	} else {
	    save = SAVE_NS;
	}

	if (save == SAVE_STRING) /* Save as string */
	    pin_insert_attribs(parsep, nodep, attribs);
	else if (save != SAVE_NONE) /* Save as parsed attributes */
	    pin_insert_attribs_extract(parsep, wrp, node_atom, nodep, attribs,
				       (save == SAVE_NS) ? PIN_IAX_NS
				       : PIN_IAX_NS | PIN_IAX_ATTRIB);
    }

    if (prefix != NULL) {
	pin_ns_map_id_t ns_id = pin_insert_find_ns(parsep, wrp, nodep, prefix);
	pin_node_set_ns_map(nodep, ns_id);
	if (pin_ns_map_id_is_null(ns_id))
	    pin_source_failure(parsep->pp_srcp, 0,
			      "namespace mapping not found for %s:%s",
			      prefix, name);
    } else if (input && parsep->pp_dns_seen) {
	/* xmlns="" maps to no URI: back in no namespace */
	pin_ns_map_id_t ns_id = pin_parse_find_ns(parsep, nodep, NULL);
	pin_workspace_t *pwp = parsep->pp_insert->pin_tree->pt_workspace;
	pin_ns_map_t *mp = pin_ns_map_addr(pwp, ns_id);
	if (mp && !pin_name_id_is_null(mp->pnm_uri))
	    pin_node_set_ns_map(nodep, ns_id);
    }
}

/*
 * Open an input element that isn't itself output.  It goes into the
 * store with its attributes and namespaces, so what's inside it has
 * its ancestors.  With PIA_DISCARD, nothing below it is retained or
 * output; otherwise its content goes to the output as "emit" says.
 * It isn't part of the result, and neither is anything below it.
 * "attribs" isn't changed.
 */
static void
pin_insert_open_input (pin_parse_t *parsep, pin_name_id_t name_id,
		       const char *prefix, const char *name,
		       const char *attribs, pin_action_type_t action,
		       pin_rstate_t *statep, unsigned emit)
{
    pin_insert_t *pip = parsep->pp_insert;
    pin_node_id_t node_atom;
    pin_node_t *nodep = NULL;

    node_atom = pin_insert_node(pip, "pin_insert_open_input",
				name, strlen(name),
				PIN_TYPE_ELT, name_id, PA_NULL_ATOM);
    if (!pin_node_id_is_null(node_atom))
	nodep = pin_node_addr(pip->pin_tree->pt_workspace, node_atom);

    if (nodep == NULL) {
	pip->pin_depth += 1;
	pin_istack_t *psp = &pip->pin_stack[pip->pin_depth];
	bzero(psp, sizeof(*psp));
	psp->ps_action = PIA_DISCARD;
	psp->ps_old_name = name_id;
	psp->ps_statep = statep;
	return;
    }

    pin_insert_push(pip, node_atom, nodep);

    pin_istack_t *psp = pin_insert_input_frame(pip);
    psp->ps_scratch = TRUE;
    psp->ps_action = action;
    psp->ps_statep = statep;
    psp->ps_emit = emit;

    xo_filter_t *cur_filter = pin_parse_current_filter(parsep);
    if (cur_filter)
	pin_filter_set_cur_node(cur_filter, node_atom);

    char *copy = attribs ? strdup(attribs) : NULL;
    pin_insert_open_attribs(parsep, NULL, node_atom, nodep, prefix, name,
			    copy, PIA_SAVE_ATTRIB, TRUE);
    free(copy);
}

/*
 * Open a discarded input element: nothing below it is retained or
 * output.
 */
static void
pin_insert_open_discard (pin_parse_t *parsep, pin_name_id_t name_id,
			 const char *prefix, const char *name,
			 const char *attribs, pin_rstate_t *statep)
{
    pin_insert_open_input(parsep, name_id, prefix, name, attribs,
			  PIA_DISCARD, statep, 0);
}

/*
 * Open an input element whose content goes where the innermost open
 * element's content goes, without the element itself.
 */
static void
pin_insert_open_pass (pin_parse_t *parsep, pin_name_id_t name_id,
		      const char *prefix, const char *name,
		      const char *attribs)
{
    pin_insert_t *pip = parsep->pp_insert;

    pin_insert_open_input(parsep, name_id, prefix, name, attribs, PIA_NONE,
			  pin_insert_input_frame(pip)->ps_statep,
			  pin_insert_top_frame(pip)->ps_emit & PSE_CONTENT);
}

/*
 * Return the step of a streaming for-each's select that an element
 * named "name" (as pin_parse_filter_name gives it, so one in a
 * namespace matches only "*"), opening now, matches: 1 for a child of the matched
 * element, 2 for a grandchild, and so on, or 0 if it isn't on the
 * path.  Below the first step, its parent must have matched the step
 * before; those are opened to pass their content through, and every
 * other element there is discarded.
 */
static unsigned
pin_body_stream_step (pin_parse_t *parsep, pin_body_frame_t *bfp,
		      const char *name)
{
    pin_insert_t *pip = parsep->pp_insert;

    if (pip->pin_depth < bfp->pbf_copy_depth)
	return 0;

    unsigned step = pip->pin_depth - bfp->pbf_copy_depth + 1;
    if (step > bfp->pbf_stream_steps)
	return 0;
    if (step > 1 && pin_insert_input_frame(pip)->ps_action != PIA_NONE)
	return 0;

    const char *cp = pin_parse_namepool_string(parsep,
					       bfp->pbf_stream_select);
    for (unsigned i = 1; cp && i < step; i++) {
	cp = strchr(cp, '/');
	if (cp)
	    cp += 1;
    }
    if (cp == NULL)
	return 0;

    size_t len = strcspn(cp, "/");
    if (len == 1 && *cp == '*')
	return step;
    if (strchr(name, ':') == NULL && strlen(name) == len
	    && strncmp(cp, name, len) == 0)
	return step;

    return 0;
}

/*
 * Decide whether an element opening below a streamed item is kept:
 * its parent must be, and must keep its whole subtree or list this
 * name in the item's keep-set.  Notes the element's keep-set node
 * for its own children.
 */
static bool
pin_body_keep_open (pin_parse_t *parsep, pin_body_frame_t *bfp,
		    pin_name_id_t name_id)
{
    pin_insert_t *pip = parsep->pp_insert;
    pin_rulebook_t *rb = parsep->pp_rulebook;
    unsigned level = pip->pin_depth + 1 - bfp->pbf_copy_depth
	- bfp->pbf_stream_steps;

    if (level == 0)
	return true;		/* Not below the item */

    unsigned up = (level <= PIN_KEEP_LEVELS) ? level - 1
	: PIN_KEEP_LEVELS - 1;
    uint32_t parent = bfp->pbf_keep[up];
    uint32_t mine = PIN_KEEP_NONE;

    if (parent == PIN_KEEP_ALL) {
	mine = PIN_KEEP_ALL;
    } else if (parent != PIN_KEEP_NONE && rb && parent < rb->prb_keep_count) {
	for (uint32_t idx = rb->prb_keeps[parent].pk_child; idx;
	     idx = rb->prb_keeps[idx].pk_next) {
	    pin_keep_t *pkp = &rb->prb_keeps[idx];
	    if (pin_name_id_equal(pkp->pk_name, name_id)) {
		mine = pkp->pk_all ? PIN_KEEP_ALL : idx;
		break;
	    }
	}
    }

    if (level < PIN_KEEP_LEVELS)
	bfp->pbf_keep[level] = mine;

    return (mine != PIN_KEEP_NONE);
}

/*
 * A body mode that reads the matched element's content without
 * output for the element itself (apply-templates, value-of, a
 * streaming for-each) opens it in the store when the body is running
 * at its open.  Resumed later, the element has already closed.
 */
static void
pin_body_open_match (pin_parse_t *parsep, pin_body_frame_t *bfp)
{
    if (!bfp->pbf_at_open)
	return;

    const char *match_str = pin_parse_namepool_string(parsep,
						      bfp->pbf_match_name);
    if (match_str == NULL)
	return;

    pin_insert_open_pass(parsep, bfp->pbf_match_name, bfp->pbf_match_prefix,
			 match_str, bfp->pbf_match_attribs);
    bfp->pbf_match_framed = 1;
}

/*
 * The matched element opened by pin_body_open_match is closing.
 */
static void
pin_body_close_match (pin_parse_t *parsep, pin_body_frame_t *bfp,
		      const char *prefix, const char *name)
{
    if (!bfp->pbf_match_framed)
	return;

    bfp->pbf_match_framed = 0;
    pin_insert_close(parsep, prefix, name);
}

void
pin_insert_open (pin_parse_t *parsep, pin_name_id_t name_id,
		const char *prefix, const char *name, char *attribs,
		pin_action_type_t type)
{
    pin_insert_open_flags(parsep, name_id, prefix, name, attribs, type, 0);
}

/*
 * True if this input frame's element is part of the result: with no
 * output destination, the store itself is the result, less what's
 * held for later reading or opened only to frame its content.
 */
static pin_boolean_t
pin_insert_kept (pin_parse_t *parsep, pin_istack_t *psp)
{
    return (parsep->pp_dests == NULL && psp->ps_node != NULL
	    && !psp->ps_hold && !psp->ps_scratch);
}

/*
 * True if this input frame's element keeps its content in the store
 * past its close: it is kept, or it is read after it closes (ps_hold,
 * set for retained input and inherited by what's inside).
 */
static pin_boolean_t
pin_insert_retained (pin_parse_t *parsep, pin_istack_t *psp)
{
    return psp->ps_hold || pin_insert_kept(parsep, psp);
}

/*
 * Free a subtree of the store, already unlinked from its parent,
 * children first.  Each node's last child points back up to it, so
 * the walk needs no stack.
 */
static void
pin_insert_free_subtree (pin_insert_t *pip, pin_node_id_t top_atom)
{
    pip->pin_live -= pin_tree_free_subtree(pip->pin_tree->pt_workspace,
					   top_atom);
}

/*
 * An input element has closed and everything that reads it at its
 * close has run.  Unless it stays in the store, unlink it from its
 * parent and free it.  It is still the parent's last child, so its
 * frame's ps_prev_atom is the new last child.  Below an element
 * that's held, nothing is freed on its own; it goes with the holder.
 * A discarded element is the exception: nothing reads it, so the
 * holder doesn't need it.
 */
static void
pin_insert_release (pin_parse_t *parsep, pin_istack_t *closedp)
{
    pin_insert_t *pip = parsep->pp_insert;
    pin_istack_t *parent = pin_insert_input_frame(pip);
    pin_node_t *nodep = closedp->ps_node;

    if (nodep == NULL)
	return;

    if (parent->ps_hold && closedp->ps_action != PIA_DISCARD)
	return;

    if (closedp->ps_keep_below || pin_insert_kept(parsep, closedp)) {
	parent->ps_keep_below = TRUE;
	return;
    }

    /* Something was added after it; leave it be */
    if (!pin_node_id_equal(parent->ps_last_atom, closedp->ps_atom))
	return;

    if (pin_node_id_is_null(closedp->ps_prev_atom))
	pin_node_set_child(parent->ps_node, pin_node_id_null_atom());
    else
	closedp->ps_prev_node->pn_next = parent->ps_atom;

    parent->ps_last_atom = closedp->ps_prev_atom;
    parent->ps_last_node = closedp->ps_prev_node;

    psu_log("pin_insert_release: %u (depth %u)",
	    pa_fixed_atom_of(pin_node_id_atom_of(closedp->ps_atom)),
	    nodep->pn_depth);

    pin_insert_free_subtree(parsep->pp_insert, closedp->ps_atom);
}

void
pin_insert_close (pin_parse_t *parsep, const char *prefix UNUSED, const char *name)
{
    if (parsep->pp_capture > 0)
	return;

    pin_insert_t *pip = parsep->pp_insert;
    pin_name_id_t name_id;

    name_id = pin_namepool_atom(pip->pin_tree->pt_workspace, name, FALSE);

    psu_log("pin_insert_close: [%s] %u (depth %u)", name,
	   pin_name_id_atom_of(name_id), pip->pin_depth);

    if (pin_name_id_is_null(name_id)) {
	pin_source_failure(parsep->pp_srcp, 0, "close tag failed: %s", name);
	return;
    }

    if (pin_insert_top_is_output(pip)) {
	if (!pin_name_id_equal(pip->pin_ostack[pip->pin_odepth].ps_old_name,
			       name_id)) {
	    pin_source_failure(parsep->pp_srcp, 0,
			      "close doesn't match: %s", name);
	    return;
	}
	pin_insert_pop_output(parsep);
	return;
    }

    pin_istack_t *psp = &pip->pin_stack[pip->pin_depth];

    if (pip->pin_depth == 0) {
	pin_source_failure(parsep->pp_srcp, 0,
			  "close for open that doesn't exist: %s", name);
	return;
    }

    /* Phantom frame pushed for PIA_DISCARD -- verify name and pop */
    if (psp->ps_node == NULL) {
	if (psp->ps_action != PIA_DISCARD) {
	    pin_source_failure(parsep->pp_srcp, 0,
			      "close for open that doesn't exist: %s", name);
	    return;
	}
	if (!pin_name_id_is_null(name_id)
	        && !pin_name_id_equal(psp->ps_old_name, name_id)) {
	    pin_source_failure(parsep->pp_srcp, 0,
			      "close doesn't match: %s", name);
	    return;
	}
	bzero(psp, sizeof(*psp));
	pin_insert_pop(pip);
	return;
    }

    if (!pin_name_id_is_null(psp->ps_old_name)) {
	if (!pin_name_id_equal(psp->ps_old_name, name_id)) {
	    pin_source_failure(parsep->pp_srcp, 0,
			      "close doesn't match original: %s", name);
	    return;
	}
    } else if (!pin_name_id_equal(psp->ps_node->pn_name, name_id)) {
	pin_source_failure(parsep->pp_srcp, 0, "close doesn't match: %s", name);
	return;
    }

    pin_op_id_t close_ops = psp->ps_close_ops;
    pin_node_id_t context_node = psp->ps_atom;
    if (psp->ps_doc_context && psp->ps_node != NULL)
	context_node = psp->ps_node->pn_parent;
    pin_action_type_t popped_action = psp->ps_action;
    unsigned popped_emit = psp->ps_emit;
    pin_istack_t closed = *psp;
    bzero(psp, sizeof(*psp));
    pin_insert_pop(pip);

    /* A discarded element was never seen by the rules or the output */
    if (popped_action == PIA_DISCARD) {
	pin_insert_release(parsep, &closed);
	return;
    }
    if (popped_emit & PSE_OPEN)
	pin_insert_emit_close(parsep);

    /* PIA_WRAP: also close the synthetic wrapper node */
    if (popped_action == PIA_WRAP && pin_insert_top_is_output(pip))
	pin_insert_pop_output(parsep);

    /*
     * Op-dispatch: execute the compiled op sequence against the retained
     * element.  Ops emit into the output at the current (post-pop) depth,
     * so emitted nodes are siblings of the retained element.
     */
    if (!pin_op_id_is_null(close_ops)) {
	if (PSU_BIT_TEST(parsep->pp_flags, PIN_PF_DEBUG)) {
	    psu_log("pin_insert_close: store before close ops");
	    pin_parse_dump(parsep);
	}

	/*
	 * Globals that read the input are built once the root element,
	 * which the root rule retains, has closed, with the document
	 * node as their context.
	 */
	pin_rulebook_t *rb = parsep->pp_rulebook;
	if (rb != NULL && rb->prb_globals_late && !parsep->pp_globals_built
		&& pip->pin_depth == 0 && closed.ps_node != NULL) {
	    parsep->pp_globals_built = 1;
	    pin_exec_run_globals(&parsep->pp_exec, parsep, rb->prb_global_ops,
				 closed.ps_node->pn_parent);
	}

	pin_exec_run(&parsep->pp_exec, parsep, close_ops, context_node);
	pin_insert_release(parsep, &closed);
	return;
    }

    /*
     * Body FSM: detect when the matched element (opened by BIA_COPY or
     * BIA_APPLY) closes.  pbf_copy_depth is the input depth set when
     * pin_insert_open(match_name) was called; after the pop above it is
     * pbf_copy_depth - 1.
     */
    pin_body_exec_t *body = &pip->pin_body;
    if (body->pbe_depth > 0) {
	pin_body_frame_t *bfp = &body->pbe_stack[body->pbe_depth - 1];
	if ((bfp->pbf_mode == PBMODE_COPY
		    || bfp->pbf_mode == PBMODE_FOR_EACH_WAIT)
		&& pip->pin_depth == (pin_depth_t)(bfp->pbf_copy_depth - 1)) {
	    bfp->pbf_mode = PBMODE_EXEC;
	    pin_body_exec_advance(parsep);
	} else if (bfp->pbf_mode == PBMODE_APPLY_WAIT
		&& pip->pin_depth == (pin_depth_t)(bfp->pbf_copy_depth - 1)) {
	    /*
	     * The apply-templates child whose dispatch was pending on a
	     * predicate has just closed; its retained subtree is complete.
	     * Prefer the winner latched while its descendants were walked
	     * (see the PBMODE_APPLY_WAIT bypass): FULL is only "live" in the
	     * filter FSM while inside the matched subtree, so by the time we
	     * get here the FSM has already popped back out (typically to
	     * TRACK) and a fresh status check can no longer see it.  Fall back
	     * to the remembered Patricia rule (predicate resolved false, or no
	     * predicate ever went FULL) otherwise.
	     */
	    pin_rulebook_t *rb = parsep->pp_rulebook;
	    pin_rule_t *winner = NULL;

	    if (rb != NULL && bfp->pbf_apply_winner_rid != PA_NULL_ATOM) {
		winner = pin_rulebook_rule(rb,
		    pin_rule_id(bfp->pbf_apply_winner_rid));
	    }
	    if (winner == NULL && rb != NULL
		    && bfp->pbf_apply_fallback_rid != PA_NULL_ATOM) {
		winner = pin_rulebook_rule(rb,
		    pin_rule_id(bfp->pbf_apply_fallback_rid));
	    }

	    /*
	     * The wait is over; the winner's body or copy only writes
	     * output, whose closes don't come back here.
	     */
	    bfp->pbf_apply_winner_rid = PA_NULL_ATOM;
	    bfp->pbf_apply_fallback_rid = PA_NULL_ATOM;
	    bfp->pbf_copy_depth = pip->pin_depth;
	    bfp->pbf_mode = PBMODE_APPLY;

	    if (winner != NULL) {
		pin_workspace_t *pwp = pin_parse_workspace(parsep);
		if (!pin_body_instr_id_is_null(winner->pr_body)) {
		    pin_body_frame_t tmp_bfp;
		    bzero(&tmp_bfp, sizeof(tmp_bfp));
		    tmp_bfp.pbf_ctx_node = context_node;
		    pin_body_foreach_body(parsep, winner->pr_body, &tmp_bfp);
		} else if (winner->pr_action != PIA_DISCARD) {
		    pin_exec_emit_node(parsep, pwp, context_node);
		}
	    }
	} else if (bfp->pbf_mode == PBMODE_FOR_EACH_ITEM
		&& pip->pin_depth
		   == bfp->pbf_copy_depth + bfp->pbf_stream_steps - 1) {
	    /*
	     * A streaming for-each item has closed and its retained
	     * subtree is complete: run the loop body's ops against it, as
	     * op dispatch does for each node of a buffered for-each.
	     */
	    bfp->pbf_mode = PBMODE_FOR_EACH_STREAM;
	    bfp->pbf_position += 1;
	    if (PSU_BIT_TEST(parsep->pp_flags, PIN_PF_DEBUG)) {
		psu_log("pin_insert_close: store before streamed item");
		pin_parse_dump(parsep);
	    }
	    pin_exec_run(&parsep->pp_exec, parsep,
			 pin_op_id(bfp->pbf_stream_ops), context_node);
	}
    }

    pin_insert_release(parsep, &closed);
}

/*
 * Add text (or a comment or PI).  Where content goes to the output,
 * it is sent there; output text (not PIN_IOF_INPUT) then isn't kept,
 * but input text is.  Otherwise it goes into the store.
 */
void
pin_insert_text (pin_parse_t *parsep, const char *data, size_t len,
		pin_node_type_t type)
{
    pin_insert_text_flags(parsep, data, len, type, 0);
}

static void
pin_insert_text_flags (pin_parse_t *parsep, const char *data, size_t len,
		       pin_node_type_t type, unsigned flags)
{
    if (parsep->pp_capture > 0) {
	/* Redirect text to capture buffer (for comment/PI/message bodies) */
	int newlen = parsep->pp_cap_len + (int) len;
	if (newlen >= parsep->pp_cap_size) {
	    int newsize = parsep->pp_cap_size ? parsep->pp_cap_size * 2 : 64;
	    while (newsize <= newlen)
		newsize *= 2;
	    char *nd = realloc(parsep->pp_cap_data, (size_t) newsize);
	    if (nd == NULL)
		return;
	    parsep->pp_cap_data = nd;
	    parsep->pp_cap_size = newsize;
	}
	memcpy(parsep->pp_cap_data + parsep->pp_cap_len, data, len);
	parsep->pp_cap_len += (int) len;
	parsep->pp_cap_data[parsep->pp_cap_len] = '\0';
	return;
    }

    pin_insert_t *pip = parsep->pp_insert;
    pa_arb_t *prp = pip->pin_tree->pt_workspace->pw_textpool;
    pa_arb_atom_t data_atom = pa_arb_alloc(prp, len + 1);
    char *cp = pa_arb_atom_addr(prp, data_atom);

    if (cp == NULL)
	return;

    memcpy(cp, data, len);
    cp[len] = '\0';

    pin_boolean_t sent = (pin_parse_emit_writer(parsep,
						pin_insert_top_frame(pip))
			  != NULL);
    pin_insert_emit_text(parsep, cp, len, type);

    /*
     * Output text, and content of an output element, isn't kept.
     * Neither is text in an element that will be freed at its close.
     */
    if ((sent && !(flags & PIN_IOF_INPUT)) || pin_insert_top_is_output(pip)
	    || !pin_insert_retained(parsep, pin_insert_input_frame(pip))) {
	pa_arb_free_atom(prp, data_atom);
	return;
    }

    pin_node_id_t node_atom;
    node_atom = pin_insert_node(pip, "pin_insert_text", data, len,
			       type, pin_name_id_null_atom(), pa_arb_atom_of(data_atom));
    if (pin_node_id_is_null(node_atom))
	pa_arb_free_atom(prp, data_atom);
}

void
pin_capture_start (pin_parse_t *parsep, int mode, unsigned name_atom)
{
    parsep->pp_capture = mode;
    parsep->pp_cap_name = name_atom;
    parsep->pp_cap_len = 0;
    /* Re-use existing buffer if already allocated */
}

void
pin_capture_flush (pin_parse_t *parsep)
{
    int mode = parsep->pp_capture;
    const char *data = parsep->pp_cap_data ? parsep->pp_cap_data : "";
    int len = parsep->pp_cap_len;

    parsep->pp_capture = 0;
    parsep->pp_cap_len = 0;

    if (mode == 1) {
	/* xsl:message: write to stderr */
	fprintf(stderr, "%.*s\n", len, data);
    } else if (mode == 2) {
	/* xsl:comment: insert as XML comment node */
	pin_insert_text(parsep, data, (size_t) len, PIN_TYPE_COMMENT);
    } else if (mode == 3) {
	/* xsl:processing-instruction: "target\ncontent" format */
	pin_workspace_t *pwp = pin_parse_workspace(parsep);
	pin_name_id_t nid = pin_name_id(parsep->pp_cap_name);
	const char *target = pin_namepool_string(pwp, nid);
	if (target) {
	    size_t tlen = strlen(target);
	    size_t total = tlen + 1 + (size_t) len;
	    char *buf = malloc(total + 1);
	    if (buf) {
		memcpy(buf, target, tlen);
		buf[tlen] = '\n';
		memcpy(buf + tlen + 1, data, (size_t) len);
		buf[total] = '\0';
		pin_insert_text(parsep, buf, total, PIN_TYPE_PI);
		free(buf);
	    }
	}
    }
}

/*
 * For-each helpers
 */

/*
 * Append one node id to a dynamically-grown array.
 */
static void
pin_body_collect_append (pin_node_id_t nid,
			 pin_node_id_t **outp, int *cntp, int *capp)
{
    if (*cntp >= *capp) {
	int newsize = *capp ? *capp * 2 : 8;
	pin_node_id_t *nd = realloc(*outp, (size_t) newsize * sizeof(**outp));
	if (nd == NULL)
	    return;
	*outp = nd;
	*capp = newsize;
    }
    (*outp)[(*cntp)++] = nid;
}

/*
 * Collect all terminal nodes reachable from start by walking slash-separated
 * path steps.  Each step descends to ALL direct children with that name,
 * or to every child element for "*"; "name[N]" takes only the Nth.  Any
 * other predicate matches nothing, so pin_compile_select_pred() must
 * have cut it out.
 * Results are appended to *outp / *cntp / *capp (caller must free *outp).
 */
static void
pin_body_collect_path (pin_workspace_t *pwp, pin_node_id_t start,
		       const char *path, size_t plen,
		       pin_node_id_t **outp, int *cntp, int *capp)
{
    const char *slash = memchr(path, '/', plen);
    size_t step_len = slash ? (size_t)(slash - path) : plen;
    int last_step = (slash == NULL);
    const char *rest = slash ? slash + 1 : NULL;
    size_t rest_len = slash ? plen - step_len - 1 : 0;

    if (step_len == 0 || (step_len == 1 && path[0] == '.')) {
	if (last_step)
	    pin_body_collect_append(start, outp, cntp, capp);
	else
	    pin_body_collect_path(pwp, start, rest, rest_len, outp, cntp, capp);
	return;
    }

    /* "name[N]" keeps only the Nth match under each parent */
    unsigned nth = 0;
    const char *open = memchr(path, '[', step_len);
    if (open && path[step_len - 1] == ']' && open + 1 < path + step_len - 1) {
	for (const char *cp = open + 1; cp < path + step_len - 1; cp++) {
	    if (!isdigit((unsigned char) *cp))
		return;
	    nth = nth * 10 + (unsigned) (*cp - '0');
	}
	if (nth == 0)
	    return;
	step_len = (size_t) (open - path);
    }

    bool any = (step_len == 1 && path[0] == '*');
    pin_name_id_t step_name = pin_name_id_null_atom();
    if (!any) {
	char stepbuf[step_len + 1];
	memcpy(stepbuf, path, step_len);
	stepbuf[step_len] = '\0';

	step_name = pin_namepool_atom(pwp, stepbuf, FALSE);
	if (pin_name_id_is_null(step_name))
	    return;
    }

    pin_node_t *node = pin_node_addr(pwp, start);
    if (node == NULL)
	return;

    pin_depth_t target_depth = node->pn_depth + 1;
    unsigned seen = 0;
    for (pin_node_id_t cid = pin_node_child(node);
	    !pin_node_id_is_null(cid); ) {
	pin_node_t *child = pin_node_addr(pwp, cid);
	if (child == NULL || child->pn_depth < target_depth)
	    break;
	if (child->pn_depth == target_depth
		&& child->pn_type == PIN_TYPE_ELT
		&& (any || (child->pn_ns_map == PA_NULL_ATOM
			    && pin_name_id_equal(child->pn_name, step_name)))) {
	    seen += 1;
	    if (nth != 0 && seen != nth) {
		cid = child->pn_next;
		continue;
	    }
	    if (last_step)
		pin_body_collect_append(cid, outp, cntp, capp);
	    else
		pin_body_collect_path(pwp, cid, rest, rest_len,
				      outp, cntp, capp);
	}
	cid = child->pn_next;
    }
}

/*
 * Look up a variable value (as a namepool string atom) from a body frame.
 * name/nlen are the variable name (without leading '$').
 * Returns a string or NULL if not found.
 */
static const char *
pin_body_var_get (pin_parse_t *parsep, pin_body_frame_t *bfp,
		  const char *name, size_t nlen)
{
    char nbuf[nlen + 1];
    memcpy(nbuf, name, nlen);
    nbuf[nlen] = '\0';

    pin_workspace_t *pwp = pin_parse_workspace(parsep);
    pin_name_id_t nid = pin_namepool_atom(pwp, nbuf, FALSE);
    if (pin_name_id_is_null(nid))
	return NULL;

    for (int i = 0; i < bfp->pbf_var_count; i++) {
	if (pin_name_id_equal(bfp->pbf_var_names[i], nid))
	    return pin_namepool_string(pwp, bfp->pbf_var_values[i]);
    }
    /* Fall back to global variables registered in the rulebook */
    pin_rulebook_t *rb = parsep->pp_rulebook;
    if (rb) {
	pin_name_id_t gval = pin_rulebook_global_find(rb, nid);
	if (!pin_name_id_is_null(gval))
	    return pin_namepool_string(pwp, gval);
    }
    return NULL;
}

/*
 * Free heap storage owned by a body frame.  Called before pbe_depth is
 * decremented so the frame can be reused (zeroed) on the next push.
 */
static void
pin_body_frame_cleanup (pin_body_frame_t *bfp)
{
    xo_buf_cleanup(&bfp->pbf_value_cache);
    free(bfp->pbf_attribs_owned);
    bfp->pbf_attribs_owned = NULL;
    xo_free(bfp->pbf_var_names);
    xo_free(bfp->pbf_var_values);
    bfp->pbf_var_names = NULL;
    bfp->pbf_var_values = NULL;
    bfp->pbf_var_count = 0;
    bfp->pbf_var_size = 0;
}

/*
 * Store a variable binding in the body frame, growing the arrays as needed.
 */
static void
pin_body_var_set (pin_body_frame_t *bfp, pin_name_id_t name, pin_name_id_t value)
{
    for (int i = 0; i < bfp->pbf_var_count; i++) {
	if (pin_name_id_equal(bfp->pbf_var_names[i], name)) {
	    bfp->pbf_var_values[i] = value;
	    return;
	}
    }
    if (bfp->pbf_var_count >= bfp->pbf_var_size) {
	int newsize = bfp->pbf_var_size ? bfp->pbf_var_size * 2 : 4;
	pin_name_id_t *nn = xo_realloc(bfp->pbf_var_names,
				       newsize * sizeof(*bfp->pbf_var_names));
	pin_name_id_t *nv = xo_realloc(bfp->pbf_var_values,
				       newsize * sizeof(*bfp->pbf_var_values));
	if (nn)
	    bfp->pbf_var_names = nn;
	if (nv)
	    bfp->pbf_var_values = nv;
	if (nn == NULL || nv == NULL)
	    return;
	bfp->pbf_var_size = newsize;
    }
    bfp->pbf_var_names[bfp->pbf_var_count] = name;
    bfp->pbf_var_values[bfp->pbf_var_count] = value;
    bfp->pbf_var_count += 1;
}

/*
 * Expand an attribute value template (AVT) string, substituting {$var}
 * with the bound variable's value.  Returns a newly-allocated string
 * (caller must free), or NULL on allocation failure.
 */
static char *
pin_body_avt_expand (pin_parse_t *parsep, pin_body_frame_t *bfp,
		     const char *tmpl)
{
    xo_buffer_t buf;
    const char *p = tmpl;

    xo_buf_init(&buf);

    while (*p) {
	/* Escaped {{ or }} -> a single brace */
	if ((p[0] == '{' && p[1] == '{') || (p[0] == '}' && p[1] == '}')) {
	    xo_buf_append(&buf, p, 1);
	    p += 2;
	    continue;
	}

	/* AVT expression: {expr} */
	const char *close = (p[0] == '{') ? strchr(p + 1, '}') : NULL;
	if (close == NULL) {
	    xo_buf_append(&buf, p, 1);
	    p += 1;
	    continue;
	}

	const char *expr = p + 1;
	size_t elen = (size_t)(close - expr);
	p = close + 1;
	if (elen == 0)
	    continue;

	if (expr[0] == '$') {
	    const char *val = pin_body_var_get(parsep, bfp, expr + 1, elen - 1);
	    if (val)
		xo_buf_append_str(&buf, val);

	} else if (expr[0] == '@' && pin_node_id_is_null(bfp->pbf_ctx_node)) {
	    /*
	     * {@name} outside a for-each: the context node is the matched
	     * element, which may not be retained (a streaming for-each),
	     * but its attribute string is saved in the frame.
	     */
	    char *aname = strndup(expr + 1, elen - 1);
	    size_t vlen = 0;
	    const char *aval = aname
		? pin_body_find_attrib(bfp->pbf_match_attribs, aname, &vlen)
		: NULL;
	    if (aval && vlen > 0)
		xo_buf_append(&buf, aval, vlen);
	    free(aname);

	} else if (!pin_node_id_is_null(bfp->pbf_ctx_node)) {
	    pin_exec_eval_expr_append(pin_parse_workspace(parsep),
				      bfp->pbf_ctx_node, expr, elen, &buf);
	}
    }

    xo_buf_append(&buf, "", 1);
    char *res = strdup(xo_buf_data(&buf, 0));
    xo_buf_cleanup(&buf);
    return res;
}

/*
 * BIA_ATTRIB: emit attribute "name" (an AVT) with the value of the
 * AVT "avt" (or "" if NULL).  bfp may be NULL, leaving both as they
 * are.
 */
static void
pin_body_emit_attrib (pin_parse_t *parsep, pin_body_frame_t *bfp,
		      const char *name, const char *avt)
{
    char *xname = NULL, *xval = NULL;

    if (bfp && strchr(name, '{'))
	xname = pin_body_avt_expand(parsep, bfp, name);
    if (bfp && avt && *avt)
	xval = pin_body_avt_expand(parsep, bfp, avt);

    const char *aname = xname ? xname : name;
    if (*aname != '\0')
	pin_insert_attrib_pair(parsep, aname, xval ? xval : "");

    free(xname);
    free(xval);
}

/*
 * Run a for-each body's compiled test (prb_eval_progs[idx]) against
 * ctx_node, an item in the retained tree.  Truth follows xsl:if: a
 * boolean is itself, and a string or node set is true when non-empty.
 * The body's variables (bfp's, or none when bfp is NULL) are lent to
 * the program as an exec state's bindings, the only part of the state
 * that variable lookup reads.
 */
static int
pin_body_eval_test (pin_parse_t *parsep, pin_body_frame_t *bfp,
		    uint32_t idx, pin_node_id_t ctx_node, uint32_t position,
		    uint32_t last)
{
    pin_rulebook_t *rb = parsep->pp_rulebook;
    if (idx >= rb->prb_eval_prog_count || rb->prb_eval_xfp == NULL
	    || pin_node_id_is_null(ctx_node))
	return 0;

    int nvars = bfp ? bfp->pbf_var_count : 0;
    pin_var_binding_t vars[nvars > 0 ? nvars : 1];
    for (int i = 0; i < nvars; i++) {
	vars[i].pvb_name = pin_name_id_atom_of(bfp->pbf_var_names[i]);
	vars[i].pvb_value
	    = pin_value_string(pin_name_id_atom_of(bfp->pbf_var_values[i]));
    }

    pin_exec_state_t vstate;
    memset(&vstate, 0, sizeof(vstate));
    vstate.pes_vars = vars;
    vstate.pes_var_count = (uint32_t) nvars;

    xo_filter_t *xfp = rb->prb_eval_xfp;
    pin_filter_set_esp(xfp, &vstate);

    xo_eval_ctx_t ctx = {
	.xec_node = pin_filter_eval_node(ctx_node),
	.xec_position = position ? position : 1,
	.xec_size = position ? last : 1,
    };

    uint32_t ns_count = 0;
    const pin_ns_map_t *ns_bindings = pin_rulebook_eval_prog_ns(rb, idx,
								   &ns_count);
    pin_filter_set_compile_ns(xfp, ns_bindings, ns_count);

    struct xo_xparse_data_s *xdp = xo_filter_xparse_data(NULL, xfp);
    int is_boolean = 0, bool_value = 0, is_missing = 0;
    char *str = xo_eval_prog_run_ctx(NULL, xfp, xdp, rb->prb_eval_progs[idx],
				      &ctx, &is_boolean, &bool_value,
				      &is_missing);

    int truth;
    if (is_missing)
	truth = 0;
    else if (is_boolean)
	truth = bool_value;
    else
	truth = (str != NULL && str[0] != '\0');
    free(str);
    pin_filter_set_esp(xfp, NULL);

    return truth;
}

/*
 * Evaluate a BIA_IF condition against a specific context node rather than
 * the matched element stored in the body frame.  A for-each body's
 * test comes here only when it won't compile as a full program, and
 * then it may hold a name test, so the element gets the same name
 * as in the other live filters: "prefix:local", ":local" in a
 * default namespace, else the local name.
 */
static int
pin_body_eval_if_ctx (pin_parse_t *parsep, pin_body_instr_t *instr,
		      pin_node_id_t ctx_node)
{
    pin_rulebook_t *rb = parsep->pp_rulebook;
    if (rb == NULL || instr->bi_filter_idx >= rb->prb_if_filter_count)
	return 0;

    xo_filter_t *xfp = rb->prb_if_filters[instr->bi_filter_idx];
    if (xfp == NULL)
	return 0;

    pin_workspace_t *pwp = pin_parse_workspace(parsep);
    pin_node_t *nodep = pin_node_addr(pwp, ctx_node);
    if (nodep == NULL)
	return 0;

    const char *local = pin_namepool_string(pwp, nodep->pn_name);
    if (local == NULL)
	return 0;

    const char *prefix = NULL;
    bool dns = false;
    pin_ns_map_t *mp = (nodep->pn_ns_map == PA_NULL_ATOM) ? NULL
	: pin_ns_map_addr(pwp, pin_ns_map_id(nodep->pn_ns_map));
    if (mp && !pin_name_id_is_null(mp->pnm_uri)) {
	prefix = pin_namepool_string(pwp, mp->pnm_prefix);
	if (prefix && *prefix == '\0')
	    prefix = NULL;
	dns = (prefix == NULL);
    }

    /*
     * The name and attribute string go in stack buffers, or on the
     * heap when they won't fit.
     */
    char qbuf[256];
    char *qp = qbuf;
    size_t qsize = sizeof(qbuf);
    if (prefix != NULL || dns) {
	size_t need = (prefix ? strlen(prefix) : 0) + 1 + strlen(local) + 1;
	if (need > qsize) {
	    qp = xo_realloc(NULL, need);
	    if (qp == NULL)
		return 0;
	    qsize = need;
	}
    }

    const char *elt = pin_parse_filter_name(qp, qsize, prefix, local, dns);

    /* Build attribute string from ctx_node's extracted attributes */
    char abuf[4096];
    char *ap_buf = abuf;
    size_t asize = sizeof(abuf);
    size_t apos = 0;
    pin_depth_t elt_depth = nodep->pn_depth;
    int result = 0;

    for (pin_node_id_t aid = pin_node_child(nodep);
	    !pin_node_id_is_null(aid); ) {
	pin_node_t *ap = pin_node_addr(pwp, aid);
	if (ap == NULL || ap->pn_depth <= elt_depth)
	    break;
	if (ap->pn_type == PIN_TYPE_ATTRIB) {
	    const char *aname = pin_namepool_string(pwp, ap->pn_name);
	    const char *aval = pin_textpool_string(pwp,
					pa_arb_atom_of(pin_node_text(ap)));
	    if (aname && aval) {
		size_t npos = pin_parse_format_attrib(ap_buf, asize, apos,
						      aname, aval);
		if (npos == apos) {
		    /*
		     * Didn't fit (it returns apos for that).  Grow to
		     * hold it: a space, name, '="', the value with each
		     * byte at most 6 ("&quot;"), '"' and the NUL.
		     */
		    size_t need = apos + 1 + strlen(aname) + 2
			+ 6 * strlen(aval) + 2;
		    char *nb = xo_realloc(ap_buf == abuf ? NULL : ap_buf,
					  need);
		    if (nb == NULL)
			goto done;
		    if (ap_buf == abuf)
			memcpy(nb, abuf, apos);
		    ap_buf = nb;
		    asize = need;
		    npos = pin_parse_format_attrib(ap_buf, asize, apos,
						   aname, aval);
		}
		apos = npos;
	    }
	}
	aid = ap->pn_next;
    }
    ap_buf[apos] = '\0';

    xo_filter_walk_open(NULL, xfp, elt, -1);
    pin_body_feed_attribs(xfp, apos > 0 ? ap_buf : NULL);
    result = (xo_filter_walk_status(NULL, xfp) == XO_STATUS_FULL);
    xo_filter_walk_close(NULL, xfp, elt, -1);

 done:
    if (ap_buf != abuf)
	xo_free(ap_buf);
    if (qp != qbuf)
	xo_free(qp);

    return result;
}

/*
 * Add a single name=value attribute node to the current element in the tree.
 * Must be called while the element is on top of the insert stack (i.e., after
 * pin_insert_open and before any non-attribute children are added).
 */
void
pin_insert_attrib_pair (pin_parse_t *parsep, const char *name, const char *value)
{
    pin_insert_attrib_ns(parsep, NULL, NULL, name, value);
}

/*
 * The same, for an attribute in a namespace: "prefix" bound to "uri".
 * The output declares the namespace if it isn't in scope there.  A
 * NULL prefix or URI is an attribute in no namespace.
 */
void
pin_insert_attrib_ns (pin_parse_t *parsep, const char *prefix,
		      const char *uri, const char *name, const char *value)
{
    pin_insert_t *pip = parsep->pp_insert;
    pin_workspace_t *pwp = pip->pin_tree->pt_workspace;

    if (prefix == NULL || uri == NULL)
	prefix = uri = NULL;

    if (pin_insert_top_is_output(pip)) {
	pin_insert_emit_attrib(parsep, prefix, uri, name, value);
	return;
    }

    pin_name_id_t name_id = pin_namepool_atom(pwp, name, TRUE);
    if (pin_name_id_is_null(name_id))
	return;

    pin_ns_map_id_t ns_id = pin_ns_map_id_null_atom();
    if (prefix) {
	ns_id = pin_ns_find(pwp, prefix, uri, TRUE);
	if (pin_ns_map_id_is_null(ns_id))
	    return;
    }

    size_t vlen = strlen(value);
    pa_arb_t *prp = pwp->pw_textpool;
    pa_arb_atom_t val_atom = pa_arb_alloc(prp, vlen + 1);
    char *cp = pa_arb_atom_addr(prp, val_atom);
    if (cp == NULL)
	return;
    memcpy(cp, value, vlen);
    cp[vlen] = '\0';

    pin_node_id_t node_atom = pin_insert_node(pip, "pin_insert_attrib_ns",
					      name, strlen(name),
					      PIN_TYPE_ATTRIB, name_id,
					      pa_arb_atom_of(val_atom));
    if (pin_node_id_is_null(node_atom)) {
	pa_arb_free_atom(prp, val_atom);
	return;
    }

    if (prefix) {
	pin_node_t *nodep = pin_node_addr(pwp, node_atom);
	if (nodep)
	    pin_node_set_ns_map(nodep, ns_id);
    }

    pin_istack_t *psp = &pip->pin_stack[pip->pin_depth];
    if (psp->ps_node)
	psp->ps_node->pn_flags |= PNF_ATTRIBS_PRESENT;

    pin_insert_emit_attrib(parsep, prefix, uri, name, value);
}

/*
 * Pick a prefix for an attribute in namespace "uri" whose name has
 * none, as libxslt does: "ns_1", or if that is bound to another URI,
 * the first of "ns_1_1", "ns_1_2", ... that isn't.  It is declared at
 * once, so another on the same element doesn't take it too.  The
 * prefix is put in "xbp", which is returned as a string.
 */
const char *
pin_insert_ns_prefix (pin_parse_t *parsep, const char *uri,
		      xo_buffer_t *xbp)
{
    pin_output_writer_t *wrp = pin_parse_emit_writer(parsep,
				    pin_insert_top_frame(parsep->pp_insert));
    char name[32] = "ns_1";

    for (unsigned n = 1; wrp; n++) {
	const char *cp = pin_output_ns_lookup(wrp, name);
	if (cp == NULL || strcmp(cp, uri) == 0)
	    break;
	snprintf(name, sizeof(name), "ns_1_%u", n);
    }

    if (wrp && wrp->pw_attribs_open)
	pin_output_ns(wrp, name, uri);

    xo_buf_reset(xbp);
    xo_buf_append_str(xbp, name);
    xo_buf_force_nul(xbp);
    return xo_buf_data(xbp, 0);
}

/*
 * Evaluate a value expression used inside a for-each body (xsl:variable
 * select= or xsl:with-param select=): a quoted string literal is unquoted,
 * a $name reference resolves against the frame's variable bindings (falling
 * back to rulebook globals via pin_body_var_get), and anything else is
 * evaluated as a path/arithmetic expression against the frame's current
 * for-each context node.
 */
static void
pin_body_eval_foreach_value (pin_parse_t *parsep, pin_body_frame_t *bfp,
			     const char *sel, size_t slen,
			     char *vbuf, size_t vcap)
{
    vbuf[0] = '\0';
    if (sel == NULL || slen == 0 || vcap == 0)
	return;

    if (slen >= 2
	    && ((sel[0] == '\'' && sel[slen - 1] == '\'')
		|| (sel[0] == '"' && sel[slen - 1] == '"'))) {
	size_t n = slen - 2;
	if (n >= vcap)
	    n = vcap - 1;
	memcpy(vbuf, sel + 1, n);
	vbuf[n] = '\0';
	return;
    }

    if (sel[0] == '$') {
	const char *val = pin_body_var_get(parsep, bfp, sel + 1, slen - 1);
	if (val)
	    snprintf(vbuf, vcap, "%s", val);
	return;
    }

    pin_workspace_t *pwp = pin_parse_workspace(parsep);
    pin_exec_eval_expr_string(pwp, bfp->pbf_ctx_node, sel, slen, vbuf, vcap);
}

/*
 * Execute a for-each body instruction sub-list synchronously.
 * All data is read from the retained tree; this function never pauses for
 * streaming events.  bfp->pbf_ctx_node / pbf_position / pbf_last must be
 * set by the caller before each invocation.
 */
static void
pin_body_foreach_body (pin_parse_t *parsep, pin_body_instr_id_t head,
		       pin_body_frame_t *bfp)
{
    pin_rulebook_t *rb = parsep->pp_rulebook;
    pin_workspace_t *pwp = pin_parse_workspace(parsep);

    for (pin_body_instr_id_t pc = head; !pin_body_instr_id_is_null(pc); ) {
	pin_body_instr_t *instr = pin_body_instr_addr(rb, pc);
	if (instr == NULL)
	    break;

	pc = instr->bi_next;

	switch (instr->bi_type) {
	case BIA_EMIT_OPEN: {
	    const char *tag = pin_namepool_string(pwp, instr->bi_tag);
	    if (tag) {
		char *attribs = NULL;
		pin_action_type_t act = PIA_SAVE;

		if (!pin_name_id_is_null(instr->bi_text)) {
		    /* AVT template: expand {$var} references */
		    const char *avt = pin_namepool_string(pwp, instr->bi_text);
		    if (avt && *avt) {
			attribs = pin_body_avt_expand(parsep, bfp, avt);
			act = PIA_SAVE_ATTRIB;
		    }
		} else if (!pin_name_id_is_null(instr->bi_select)) {
		    const char *astr = pin_namepool_string(pwp, instr->bi_select);
		    if (astr && *astr) {
			attribs = strdup(astr);
			act = PIA_SAVE_ATTRIB;
		    }
		}
		pin_insert_open(parsep, instr->bi_tag,
				pin_namepool_string(pwp, instr->bi_prefix),
				tag, attribs, act);
		free(attribs);
	    }
	    break;
	}
	case BIA_EMIT_TEXT: {
	    const char *text = pin_namepool_string(pwp, instr->bi_text);
	    if (text)
		pin_insert_text(parsep, text, strlen(text), PIN_TYPE_TEXT);
	    break;
	}
	case BIA_EMIT_CLOSE: {
	    const char *tag = pin_namepool_string(pwp, instr->bi_tag);
	    if (tag)
		pin_insert_close(parsep, NULL, tag);
	    break;
	}
	case BIA_COPY: {
	    /* Emit the context node from the retained tree (no streaming) */
	    if (!pin_node_id_is_null(bfp->pbf_ctx_node))
		pin_exec_emit_node(parsep, pwp, bfp->pbf_ctx_node);
	    break;
	}
	case BIA_VALUE_OF: {
	    if (!pin_name_id_is_null(instr->bi_text)) {
		/* select="path/or/expr" -- evaluate against context node */
		const char *path = pin_namepool_string(pwp, instr->bi_text);
		if (path && !pin_node_id_is_null(bfp->pbf_ctx_node)) {
		    char vbuf[512];
		    pin_exec_eval_expr_string(pwp, bfp->pbf_ctx_node,
					     path, strlen(path),
					     vbuf, sizeof(vbuf));
		    if (vbuf[0])
			pin_insert_text(parsep, vbuf, strlen(vbuf), PIN_TYPE_TEXT);
		}
	    } else if (!pin_name_id_is_null(instr->bi_select)) {
		/* select="@attr": get attribute from context node */
		const char *aname = pin_namepool_string(pwp, instr->bi_select);
		if (aname && !pin_node_id_is_null(bfp->pbf_ctx_node)) {
		    pin_node_t *ctx = pin_node_addr(pwp, bfp->pbf_ctx_node);
		    pin_name_id_t aid = pin_namepool_atom(pwp, aname, FALSE);
		    if (ctx && !pin_name_id_is_null(aid)) {
			const char *val = pin_get_attrib_string(pwp, ctx, aid);
			if (val)
			    pin_insert_text(parsep, val, strlen(val),
					    PIN_TYPE_TEXT);
		    }
		}
	    } else {
		/* select=".": get text of context node */
		if (!pin_node_id_is_null(bfp->pbf_ctx_node)) {
		    xo_buffer_t tbuf;
		    xo_buf_init(&tbuf);
		    const char *text = pin_exec_node_text(pwp,
					    bfp->pbf_ctx_node, &tbuf);
		    if (text)
			pin_insert_text(parsep, text, strlen(text),
					PIN_TYPE_TEXT);
		    xo_buf_cleanup(&tbuf);
		}
	    }
	    break;
	}
	case BIA_IF: {
	    int truth = (instr->bi_eval_idx != 0)
		? pin_body_eval_test(parsep, bfp, instr->bi_eval_idx - 1,
				     bfp->pbf_ctx_node, bfp->pbf_position,
				     bfp->pbf_last)
		: pin_body_eval_if_ctx(parsep, instr, bfp->pbf_ctx_node);
	    if (!truth)
		pc = instr->bi_else;
	    break;
	}
	case BIA_IF_POSITION: {
	    uint32_t N = instr->bi_filter_idx;
	    uint32_t op = pin_name_id_atom_of(instr->bi_tag);
	    uint32_t pos = bfp->pbf_position;
	    int truth;
	    switch (op) {
	    case PCMP_LT: truth = (pos <  N); break;
	    case PCMP_LE: truth = (pos <= N); break;
	    case PCMP_EQ: truth = (pos == N); break;
	    case PCMP_NE: truth = (pos != N); break;
	    case PCMP_GT: truth = (pos >  N); break;
	    case PCMP_GE: truth = (pos >= N); break;
	    default:      truth = 0;
	    }
	    if (!truth)
		pc = instr->bi_else;
	    break;
	}
	case BIA_VARIABLE: {
	    /* Evaluate select (literal, $var, path, or arithmetic) and store */
	    const char *sel = !pin_name_id_is_null(instr->bi_select)
			      ? pin_namepool_string(pwp, instr->bi_select) : NULL;
	    pin_name_id_t val = pin_name_id_null_atom();

	    if (sel && sel[0] != '\0') {
		char vbuf[128];
		pin_body_eval_foreach_value(parsep, bfp, sel, strlen(sel),
					    vbuf, sizeof(vbuf));
		if (vbuf[0] != '\0')
		    val = pin_namepool_atom(pwp, vbuf, TRUE);
	    }

	    if (!pin_name_id_is_null(instr->bi_tag))
		pin_body_var_set(bfp, instr->bi_tag, val);
	    break;
	}
	case BIA_ELEMENT_OPEN: {
	    const char *name_expr = !pin_name_id_is_null(instr->bi_select)
				    ? pin_namepool_string(pwp, instr->bi_select) : NULL;
	    if (name_expr) {
		char *tagname = pin_body_avt_expand(parsep, bfp, name_expr);
		const char *tag = tagname ? tagname : name_expr;
		pin_name_id_t tag_id = pin_namepool_atom(pwp, tag, TRUE);
		char *attribs = NULL;
		pin_action_type_t act = PIA_SAVE;
		if (!pin_name_id_is_null(instr->bi_text)) {
		    const char *avt = pin_namepool_string(pwp, instr->bi_text);
		    if (avt && *avt) {
			attribs = pin_body_avt_expand(parsep, bfp, avt);
			act = PIA_SAVE_ATTRIB;
		    }
		}
		pin_insert_open(parsep, tag_id, NULL, tag, attribs, act);
		free(attribs);
		free(tagname);
	    }
	    break;
	}
	case BIA_ELEMENT_CLOSE: {
	    pin_insert_t *pip = parsep->pp_insert;
	    pin_name_id_t top_name = pin_insert_top_name(pip);
	    if (!pin_name_id_is_null(top_name)) {
		const char *tag = pin_namepool_string(pwp, top_name);
		if (tag)
		    pin_insert_close(parsep, NULL, tag);
	    }
	    break;
	}
	case BIA_ATTRIB: {
	    const char *aname = !pin_name_id_is_null(instr->bi_tag)
				? pin_namepool_string(pwp, instr->bi_tag) : NULL;
	    if (aname) {
		const char *avt = !pin_name_id_is_null(instr->bi_text)
		    ? pin_namepool_string(pwp, instr->bi_text) : NULL;
		pin_body_emit_attrib(parsep, bfp, aname, avt);
	    }
	    break;
	}
	case BIA_FOR_EACH:
	    /* Nested for-each: not yet supported in foreach body */
	    break;
	case BIA_COPY_OPEN: {
	    /* Shallow copy: emit open tag of context node */
	    if (!pin_node_id_is_null(bfp->pbf_ctx_node)) {
		pin_node_t *ctx = pin_node_addr(pwp, bfp->pbf_ctx_node);
		if (ctx != NULL) {
		    const char *tag = pin_namepool_string(pwp, ctx->pn_name);
		    if (tag)
			pin_insert_open(parsep, ctx->pn_name, NULL, tag, NULL, PIA_SAVE);
		}
	    }
	    break;
	}
	case BIA_MESSAGE_OPEN:
	    pin_capture_start(parsep, 1, 0);
	    break;
	case BIA_MESSAGE_CLOSE:
	    pin_capture_flush(parsep);
	    if (!pin_name_id_is_null(instr->bi_tag))
		exit(1);
	    break;
	case BIA_COMMENT_OPEN:
	    pin_capture_start(parsep, 2, 0);
	    break;
	case BIA_COMMENT_CLOSE:
	    pin_capture_flush(parsep);
	    break;
	case BIA_PI_OPEN:
	    pin_capture_start(parsep, 3,
			      (unsigned) pin_name_id_atom_of(instr->bi_tag));
	    break;
	case BIA_PI_CLOSE:
	    pin_capture_flush(parsep);
	    break;
	case BIA_NUMBER: {
	    const char *expr = !pin_name_id_is_null(instr->bi_select)
			       ? pin_namepool_string(pwp, instr->bi_select) : NULL;
	    if (expr && !pin_node_id_is_null(bfp->pbf_ctx_node)) {
		char vbuf[64];
		pin_exec_eval_expr_string(pwp, bfp->pbf_ctx_node,
					  expr, strlen(expr), vbuf, sizeof(vbuf));
		if (vbuf[0]) {
		    long n = strtol(vbuf, NULL, 10);
		    char nbuf[32];
		    snprintf(nbuf, sizeof(nbuf), "%ld", n);
		    pin_insert_text(parsep, nbuf, strlen(nbuf), PIN_TYPE_TEXT);
		}
	    }
	    break;
	}
	case BIA_WITH_PARAM: {
	    /* Evaluate the value expression and stage it for the next BIA_CALL */
	    const char *sel = !pin_name_id_is_null(instr->bi_select)
			      ? pin_namepool_string(pwp, instr->bi_select) : NULL;
	    if (sel && !pin_name_id_is_null(instr->bi_tag)) {
		char vbuf[512];
		pin_body_eval_foreach_value(parsep, bfp, sel, strlen(sel),
					    vbuf, sizeof(vbuf));
		pin_name_id_t val_atom = pin_namepool_atom(pwp, vbuf, TRUE);
		uint32_t name_atom = pin_name_id_atom_of(instr->bi_tag);
		pin_exec_stage_pending_param(&parsep->pp_exec, name_atom,
					     pin_value_string(pin_name_id_atom_of(val_atom)));
	    }
	    break;
	}
	case BIA_CALL: {
	    /* Invoke the named template's compiled op-sequence against the
	     * fully-retained for-each context node; see pin_exec_run_call(). */
	    if (!pin_name_id_is_null(instr->bi_select)
		    && !pin_node_id_is_null(bfp->pbf_ctx_node)) {
		pin_op_id_t callee_ops = pin_rulebook_named_find(rb, instr->bi_select);
		pin_exec_state_t *esp = &parsep->pp_exec;
		if (!pin_op_id_is_null(callee_ops))
		    pin_exec_run_call(esp, parsep, callee_ops,
				      bfp->pbf_ctx_node, instr->bi_filter_idx);
		else if (esp->pes_pending_count >= instr->bi_filter_idx)
		    esp->pes_pending_count -= instr->bi_filter_idx;
		else
		    esp->pes_pending_count = 0;
	    }
	    break;
	}
	case BIA_JUMP:
	    break;
	case BIA_GOTO:
	    pc = instr->bi_else;
	    break;
	default:
	    break;
	}
    }
}

/*
 * Execute body instructions while in PBMODE_EXEC mode.
 * Returns when the instruction list is exhausted (body frame popped) or
 * when a BIA_COPY instruction is reached (mode switches to PBMODE_COPY).
 */
static void
pin_body_exec_advance (pin_parse_t *parsep)
{
    pin_insert_t *pip = parsep->pp_insert;
    pin_body_exec_t *body = &pip->pin_body;

    while (body->pbe_depth > 0) {
	pin_body_frame_t *bfp = &body->pbe_stack[body->pbe_depth - 1];

	if (bfp->pbf_mode != PBMODE_EXEC)
	    break;

	pin_body_instr_id_t pc = bfp->pbf_pc;
	if (pin_body_instr_id_is_null(pc)) {
	    /* End of instruction list; body complete */
	    pin_body_frame_cleanup(bfp);
	    body->pbe_depth -= 1;
	    continue;		/* Check for parent body frame */
	}

	pin_body_instr_t *instr = pin_body_instr_addr(parsep->pp_rulebook, pc);
	if (instr == NULL) {
	    pin_body_frame_cleanup(bfp);
	    body->pbe_depth -= 1;
	    break;
	}

	bfp->pbf_pc = instr->bi_next;	/* Advance PC before executing */

	switch (instr->bi_type) {
	case BIA_EMIT_OPEN: {
	    const char *tag = pin_parse_namepool_string(parsep, instr->bi_tag);
	    if (tag) {
		char *attribs = NULL;
		pin_action_type_t act = PIA_SAVE;
		if (!pin_name_id_is_null(instr->bi_text)) {
		    /* AVT template: expand {$var} references */
		    const char *avt = pin_parse_namepool_string(parsep, instr->bi_text);
		    if (avt && *avt) {
			attribs = pin_body_avt_expand(parsep, bfp, avt);
			act = PIA_SAVE_ATTRIB;
		    }
		} else if (!pin_name_id_is_null(instr->bi_select)) {
		    const char *astr = pin_parse_namepool_string(parsep,
							    instr->bi_select);
		    if (astr && *astr) {
			attribs = strdup(astr);
			act = PIA_SAVE_ATTRIB;
		    }
		}
		pin_insert_open(parsep, instr->bi_tag,
				pin_parse_namepool_string(parsep,
							  instr->bi_prefix),
				tag, attribs, act);
		free(attribs);
	    }
	    break;
	}
	case BIA_EMIT_TEXT: {
	    const char *text = pin_parse_namepool_string(parsep, instr->bi_text);
	    if (text)
		pin_insert_text(parsep, text, strlen(text), PIN_TYPE_TEXT);
	    break;
	}
	case BIA_EMIT_CLOSE: {
	    const char *tag = pin_parse_namepool_string(parsep, instr->bi_tag);
	    if (tag)
		pin_insert_close(parsep, NULL, tag);
	    break;
	}
	case BIA_COPY: {
	    /* Open the matched element in the output now */
	    const char *match_str = pin_parse_namepool_string(parsep,
							      bfp->pbf_match_name);
	    if (match_str) {
		pin_insert_open_flags(parsep, bfp->pbf_match_name,
				      bfp->pbf_match_prefix, match_str,
				      bfp->pbf_match_attribs, PIA_SAVE_ATTRIB,
				      PIN_IOF_INPUT);
		/* Null out the state so children use the parser default (PIA_SAVE) */
		pip->pin_stack[pip->pin_depth].ps_statep = NULL;
		bfp->pbf_copy_depth = pip->pin_depth;
	    }
	    bfp->pbf_mode = PBMODE_COPY;
	    return;		/* Pause; resume on matched element CLOSE */
	}
	case BIA_APPLY: {
	    /*
	     * xsl:apply-templates dispatches the CHILDREN of the current
	     * element, not the element itself.  Do NOT open the matched element
	     * in the output.  Record the current input depth so the CLOSE
	     * bypass in pin_parse can detect when the element closes.
	     *
	     * If bi_mode is set, record the mode atom for mode-aware dispatch.
	     */
	    pin_body_open_match(parsep, bfp);
	    bfp->pbf_copy_depth = pip->pin_depth;
	    bfp->pbf_mode = PBMODE_APPLY;
	    bfp->pbf_apply_mode_id = instr->bi_mode;
	    return;		/* Pause; resume on matched element CLOSE */
	}
	case BIA_VALUE_OF: {
	    if (!pin_name_id_is_null(instr->bi_select)) {
		/*
		 * select="@attr": emit the named attribute value from the
		 * matched element as text.  No streaming pause needed.
		 */
		const char *aname = pin_parse_namepool_string(parsep,
							      instr->bi_select);
		if (aname) {
		    size_t vlen = 0;
		    const char *aval = pin_body_find_attrib(bfp->pbf_match_attribs,
							    aname, &vlen);
		    if (aval && vlen > 0)
			pin_insert_text(parsep, aval, vlen, PIN_TYPE_TEXT);
		}
		break;		/* Synchronous: no pause */
	    }
	    /*
	     * select=".": if this is not the first use in this body frame,
	     * the matched element's content was already consumed and cached.
	     * Emit the cache synchronously rather than re-streaming.
	     */
	    if (xo_buf_data(&bfp->pbf_value_cache, 0) != NULL) {
		if (!xo_buf_is_empty(&bfp->pbf_value_cache))
		    pin_insert_text(parsep,
				    xo_buf_data(&bfp->pbf_value_cache, 0),
				    xo_buf_offset(&bfp->pbf_value_cache),
				    PIN_TYPE_TEXT);
		break;		/* Synchronous: no pause */
	    }
	    /*
	     * First use of select=".": collect text content of the matched
	     * element and emit it in place.  Its child elements pass their
	     * text through, and its close at pbf_copy_depth ends the mode.
	     * Text is also accumulated into pbf_value_cache for later reuse.
	     */
	    xo_buf_init(&bfp->pbf_value_cache);
	    pin_body_open_match(parsep, bfp);
	    bfp->pbf_copy_depth = pip->pin_depth;
	    bfp->pbf_mode = PBMODE_VALUE_OF;
	    return;		/* Pause; resume on matched element CLOSE */
	}
	case BIA_JUMP:
	    /* Unconditional join point; PC already set to bi_next above. */
	    break;
	case BIA_GOTO:
	    /* Unconditional jump to bi_else (used to skip else-branches). */
	    bfp->pbf_pc = instr->bi_else;
	    break;
	case BIA_IF: {
	    /*
	     * Evaluate the pre-compiled per-instruction filter against the
	     * matched element and its attributes (on demand).  On false, jump
	     * to bi_else (the BIA_JUMP join point after the true-body).
	     */
	    if (!pin_body_eval_if(parsep, instr, bfp))
		bfp->pbf_pc = instr->bi_else;
	    break;
	}
	case BIA_IF_POSITION: {
	    uint32_t N = instr->bi_filter_idx;
	    uint32_t op = pin_name_id_atom_of(instr->bi_tag);
	    uint32_t pos = bfp->pbf_position;
	    int truth;
	    switch (op) {
	    case PCMP_LT: truth = (pos <  N); break;
	    case PCMP_LE: truth = (pos <= N); break;
	    case PCMP_EQ: truth = (pos == N); break;
	    case PCMP_NE: truth = (pos != N); break;
	    case PCMP_GT: truth = (pos >  N); break;
	    case PCMP_GE: truth = (pos >= N); break;
	    default:      truth = 0;
	    }
	    if (!truth)
		bfp->pbf_pc = instr->bi_else;
	    break;
	}
	case BIA_VARIABLE: {
	    /*
	     * Local variable in a streaming template body.  Only constant
	     * select= values can be evaluated here (no context node).
	     * $var references within the same body will find this binding
	     * via pin_body_var_get on the current body frame (bfp).
	     */
	    if (!pin_name_id_is_null(instr->bi_tag)
		    && !pin_name_id_is_null(instr->bi_select)) {
		pin_workspace_t *swp = pin_parse_workspace(parsep);
		const char *sel = pin_parse_namepool_string(parsep,
							    instr->bi_select);
		pin_name_id_t val = pin_name_id_null_atom();
		if (sel && sel[0]) {
		    size_t slen = strlen(sel);
		    /* String literal: 'x' or "x" */
		    if (slen >= 2
			    && ((sel[0] == '\'' && sel[slen - 1] == '\'')
				|| (sel[0] == '"' && sel[slen - 1] == '"'))) {
			char *inner = strndup(sel + 1, slen - 2);
			if (inner) {
			    val = pin_namepool_atom(swp, inner, TRUE);
			    free(inner);
			}
		    } else {
			/* Arithmetic expression (no context node needed) */
				pin_node_id_t ctx = pin_insert_input_frame(pip)->ps_atom;
			char vbuf[128];
			pin_exec_eval_expr_string(swp, ctx, sel, slen,
						  vbuf, sizeof(vbuf));
			if (vbuf[0])
			    val = pin_namepool_atom(swp, vbuf, TRUE);
		    }
		}
		pin_body_var_set(bfp, instr->bi_tag, val);
	    }
	    break;
	}
	case BIA_ELEMENT_OPEN: {
	    const char *name_expr = !pin_name_id_is_null(instr->bi_select)
				    ? pin_parse_namepool_string(parsep, instr->bi_select) : NULL;
	    if (name_expr) {
		pin_body_frame_t *abfp = (body->pbe_depth > 0)
					 ? &body->pbe_stack[body->pbe_depth - 1] : NULL;
		char *tagname = abfp ? pin_body_avt_expand(parsep, abfp, name_expr)
				     : strdup(name_expr);
		const char *tag = tagname ? tagname : name_expr;
		pin_name_id_t tag_id = pin_parse_namepool_atom(parsep, tag);
		char *attribs = NULL;
		pin_action_type_t act = PIA_SAVE;
		if (!pin_name_id_is_null(instr->bi_text)) {
		    const char *avt = pin_parse_namepool_string(parsep, instr->bi_text);
		    if (avt && *avt && abfp) {
			attribs = pin_body_avt_expand(parsep, abfp, avt);
			act = PIA_SAVE_ATTRIB;
		    }
		}
		pin_insert_open(parsep, tag_id, NULL, tag, attribs, act);
		free(attribs);
		free(tagname);
	    }
	    break;
	}
	case BIA_ELEMENT_CLOSE: {
	    pin_name_id_t top_name = pin_insert_top_name(pip);
	    if (!pin_name_id_is_null(top_name)) {
		pin_workspace_t *pwp = pin_parse_workspace(parsep);
		const char *tag = pin_namepool_string(pwp, top_name);
		if (tag)
		    pin_insert_close(parsep, NULL, tag);
	    }
	    break;
	}
	case BIA_ATTRIB: {
	    const char *aname = !pin_name_id_is_null(instr->bi_tag)
				? pin_parse_namepool_string(parsep, instr->bi_tag) : NULL;
	    if (aname) {
		const char *avt = !pin_name_id_is_null(instr->bi_text)
		    ? pin_parse_namepool_string(parsep, instr->bi_text) : NULL;
		pin_body_frame_t *abfp = (body->pbe_depth > 0)
		    ? &body->pbe_stack[body->pbe_depth - 1] : NULL;
		pin_body_emit_attrib(parsep, abfp, aname, avt);
	    }
	    break;
	}
	case BIA_FOR_EACH: {
	    /*
	     * Phase 1 (pbf_depth_counter == 0): The matched element hasn't
	     * been retained yet.  Open it in the tree (to capture children)
	     * and switch to PBMODE_FOR_EACH_WAIT.  Children flow through the
	     * PBMODE_FOR_EACH_WAIT open-bypass and are saved as PIA_SAVE_ATTRIB.
	     * When the matched element closes, pin_insert_close resumes here.
	     *
	     * Phase 2 (pbf_depth_counter == 1): Matched element and all its
	     * children are now in the retained tree; execute the for-each.
	     *
	     * Streaming (bi_filter_idx set at compile time, for an unsorted
	     * select of one child name): don't retain the matched element's
	     * content.
	     * Switch to PBMODE_FOR_EACH_STREAM, which keeps one selected
	     * child at a time and runs the body as each one closes.  The
	     * PC already points past the for-each, so the matched element's
	     * close resumes with what follows it.
	     */
	    if (instr->bi_filter_idx != 0 && !bfp->pbf_is_root_match) {
		pin_body_open_match(parsep, bfp);
		bfp->pbf_copy_depth = pip->pin_depth;
		bfp->pbf_position = 0;
		bfp->pbf_last = 0;
		bfp->pbf_stream_ops = instr->bi_filter_idx;
		bfp->pbf_keep_root = instr->bi_eval_idx;
		bfp->pbf_stream_select = instr->bi_select;
		bfp->pbf_stream_steps = 1;
		const char *ssel = pin_parse_namepool_string(parsep,
							     instr->bi_select);
		for (const char *cp = ssel; cp && *cp; cp++) {
		    if (*cp == '/')
			bfp->pbf_stream_steps += 1;
		}
		/*
		 * Instructions after the loop run at the matched element's
		 * close, when the parser's attribute string is long gone.
		 */
		if (bfp->pbf_match_attribs && bfp->pbf_attribs_owned == NULL) {
		    bfp->pbf_attribs_owned = strdup(bfp->pbf_match_attribs);
		    bfp->pbf_match_attribs = bfp->pbf_attribs_owned;
		}
		bfp->pbf_mode = PBMODE_FOR_EACH_STREAM;
		return;		/* Pause; resume on matched element CLOSE */
	    }
	    /*
	     * A later for-each in the same body finds the matched element
	     * already retained and closed, so it runs Phase 2 at once.
	     */
	    if (bfp->pbf_depth_counter == 0
		    && pin_node_id_is_null(bfp->pbf_match_node)) {
		/* Save the current output node so Phase 2 can use it as the
		 * navigation root for absolute paths.  For /authors/author the
		 * retained <authors> is a child of this node, so navigating
		 * authors/author from here finds the right nodes. */
		bfp->pbf_match_root = pin_insert_input_frame(pip)->ps_atom;
		bfp->pbf_ctx_node = bfp->pbf_match_root;
		const char *match_str = pin_parse_namepool_string(parsep,
							      bfp->pbf_match_name);
		if (match_str) {
		    pin_insert_open_flags(parsep, bfp->pbf_match_name,
					  bfp->pbf_match_prefix, match_str,
					  bfp->pbf_match_attribs,
					  PIA_SAVE_ATTRIB, PIN_IOF_RETAIN);
		    pip->pin_stack[pip->pin_depth].ps_statep = NULL;
		    bfp->pbf_copy_depth = pip->pin_depth;
		    bfp->pbf_match_node = pip->pin_stack[pip->pin_depth].ps_atom;
		}
		bfp->pbf_depth_counter = 1;
		bfp->pbf_pc = pc;		/* Re-run BIA_FOR_EACH on resume */
		bfp->pbf_mode = PBMODE_FOR_EACH_WAIT;
		return;
	    }
	    bfp->pbf_depth_counter = 0;
	    /* fe_root: the output node that contains the retained matched element;
	     * used as the navigation root for absolute paths in Phase 2. */
	    pin_node_id_t fe_root = bfp->pbf_match_root;

	    /*
	     * Collect all nodes matching the select path, sort them, then
	     * execute the body sub-list synchronously for each node.
	     */
	    const char *sel = !pin_name_id_is_null(instr->bi_select)
			      ? pin_parse_namepool_string(parsep, instr->bi_select) : NULL;
	    if (sel == NULL || sel[0] == '\0' || pin_body_instr_id_is_null(instr->bi_else))
		break;

	    pin_workspace_t *pwp = pin_parse_workspace(parsep);
	    pin_tree_t *ptp = pip->pin_tree;

	    /* Determine start node for path navigation.
	     * Absolute paths: the retained matched element was opened inside
	     * fe_root (the output node current when Phase 1 ran), so navigating
	     * the stripped path from fe_root finds the right subtree.
	     * Relative paths: start from the current output stack top. */
	    pin_node_id_t start;
	    const char *path = sel;
	    if (sel[0] == '/') {
		start = !pin_node_id_is_null(fe_root) ? fe_root : ptp->pt_root;
		path = sel + 1;		/* strip leading '/' */
	    } else if (bfp->pbf_is_root_match) {
		/* match="/": the context node is the document root, and the
		 * retained element (the first document child) sits directly
		 * under fe_root -- same navigation root as an absolute path. */
		start = !pin_node_id_is_null(fe_root) ? fe_root : ptp->pt_root;
	    } else {
		start = !pin_node_id_is_null(bfp->pbf_match_node)
			? bfp->pbf_match_node
			: pin_insert_input_frame(pip)->ps_atom;
	    }

	    /* Collect matching nodes */
	    pin_node_id_t *nodes = NULL;
	    int node_count = 0, node_size = 0;
	    if (path[0] != '\0')
		pin_body_collect_path(pwp, start, path, strlen(path),
				      &nodes, &node_count, &node_size);

	    /*
	     * The predicate's position() counts the item among its parent's
	     * matches.  Those are adjacent in nodes[], since the last step
	     * collects each parent's children together.
	     */
	    if (instr->bi_eval_idx != 0) {
		int kept = 0;
		for (int i = 0; i < node_count; ) {
		    pin_node_t *first = pin_node_addr(pwp, nodes[i]);
		    pin_node_id_t parent = first ? first->pn_parent
			: pin_node_id_null_atom();
		    int end = i + 1;
		    while (end < node_count) {
			pin_node_t *np = pin_node_addr(pwp, nodes[end]);
			if (np == NULL
				|| np->pn_parent.pnid_atom.pfa_atom
				!= parent.pnid_atom.pfa_atom)
			    break;
			end += 1;
		    }

		    for (int j = i; j < end; j++) {
			if (pin_body_eval_test(parsep, bfp,
					       instr->bi_eval_idx - 1, nodes[j],
					       (uint32_t) (j - i + 1),
					       (uint32_t) (end - i)))
			    nodes[kept++] = nodes[j];
		    }
		    i = end;
		}
		node_count = kept;
	    }

	    /* Sort if a sort spec is present */
	    const char *sort_spec = !pin_name_id_is_null(instr->bi_text)
				    ? pin_parse_namepool_string(parsep, instr->bi_text) : NULL;

	    if (sort_spec && *sort_spec && node_count > 1) {
		/* The keys see this body's variables, as a test does */
		int nvars = bfp->pbf_var_count;
		pin_var_binding_t vars[nvars > 0 ? nvars : 1];
		for (int i = 0; i < nvars; i++) {
		    vars[i].pvb_name = pin_name_id_atom_of(bfp->pbf_var_names[i]);
		    vars[i].pvb_value = pin_value_string(
			pin_name_id_atom_of(bfp->pbf_var_values[i]));
		}

		pin_exec_state_t vstate;
		memset(&vstate, 0, sizeof(vstate));
		vstate.pes_vars = vars;
		vstate.pes_var_count = (uint32_t) nvars;

		pin_sort_nodes(parsep, &vstate, sort_spec, nodes,
			       (uint32_t) node_count);
		if (parsep->pp_rulebook->prb_eval_xfp)
		    pin_filter_set_esp(parsep->pp_rulebook->prb_eval_xfp, NULL);
	    }

	    /* Execute body for each node with updated context */
	    uint32_t save_pos = bfp->pbf_position;
	    uint32_t save_last = bfp->pbf_last;
	    int save_var_count = bfp->pbf_var_count;

	    bfp->pbf_last = (uint32_t) node_count;
	    for (int i = 0; i < node_count; i++) {
		bfp->pbf_ctx_node = nodes[i];
		bfp->pbf_position = (uint32_t)(i + 1);
		bfp->pbf_var_count = save_var_count;
		pin_body_foreach_body(parsep, instr->bi_else, bfp);
	    }

	    bfp->pbf_ctx_node = pin_node_id_null_atom();
	    bfp->pbf_position = save_pos;
	    bfp->pbf_last = save_last;
	    bfp->pbf_var_count = save_var_count;
	    free(nodes);
	    break;
	}
	case BIA_COPY_OPEN: {
	    const char *match_str = pin_parse_namepool_string(parsep, bfp->pbf_match_name);
	    if (match_str)
		pin_insert_open(parsep, bfp->pbf_match_name,
				bfp->pbf_match_prefix, match_str, NULL, PIA_SAVE);
	    break;
	}
	case BIA_MESSAGE_OPEN:
	    pin_capture_start(parsep, 1, 0);
	    break;
	case BIA_MESSAGE_CLOSE:
	    pin_capture_flush(parsep);
	    if (!pin_name_id_is_null(instr->bi_tag))
		exit(1);
	    break;
	case BIA_COMMENT_OPEN:
	    pin_capture_start(parsep, 2, 0);
	    break;
	case BIA_COMMENT_CLOSE:
	    pin_capture_flush(parsep);
	    break;
	case BIA_PI_OPEN:
	    pin_capture_start(parsep, 3,
			      (unsigned) pin_name_id_atom_of(instr->bi_tag));
	    break;
	case BIA_PI_CLOSE:
	    pin_capture_flush(parsep);
	    break;
	case BIA_NUMBER: {
	    const char *expr = !pin_name_id_is_null(instr->bi_select)
			       ? pin_parse_namepool_string(parsep, instr->bi_select) : NULL;
	    if (expr) {
		pin_node_id_t ctx = pin_insert_input_frame(pip)->ps_atom;
		if (!pin_node_id_is_null(ctx)) {
		    pin_workspace_t *pwp = pin_parse_workspace(parsep);
		    char vbuf[64];
		    pin_exec_eval_expr_string(pwp, ctx, expr, strlen(expr),
					     vbuf, sizeof(vbuf));
		    if (vbuf[0]) {
			long n = strtol(vbuf, NULL, 10);
			char nbuf[32];
			snprintf(nbuf, sizeof(nbuf), "%ld", n);
			pin_insert_text(parsep, nbuf, strlen(nbuf), PIN_TYPE_TEXT);
		    }
		}
	    }
	    break;
	}
	default:
	    break;
	}
    }
}

/*
 * Return TRUE if rulep's mode (pr_mode) matches the context's current mode.
 * Both NULL/PA_NULL_ATOM -> default-mode match.
 */
static int
pin_parse_mode_matches (pin_parse_t *parsep, pin_rule_t *rulep)
{
    const char *ctx_mode = parsep->pp_context.pctx_mode;
    pin_name_id_t rule_mode = rulep->pr_mode;

    if (ctx_mode == NULL || ctx_mode[0] == '\0') {
	/* Context is default mode: match only default-mode rules */
	return pin_name_id_is_null(rule_mode);
    }

    if (pin_name_id_is_null(rule_mode))
	return FALSE;	/* Rule is default mode; context is not */

    /* Look up context mode in namepool without creating it */
    pin_name_id_t ctx_id = pin_namepool_atom(pin_parse_workspace(parsep),
					     ctx_mode, FALSE);
    return (!pin_name_id_is_null(ctx_id) && pin_name_id_equal(ctx_id, rule_mode));
}

static void
pin_parse_handle_rule (pin_parse_t *parsep, pin_name_id_t name_id,
		      const char *prefix UNUSED, const char *name,
		      char *attribs, pin_rule_t *prp)
{
    pin_insert_t *pip = parsep->pp_insert;
    pin_action_type_t act = prp->pr_action;
    pin_name_id_t use_tag = prp->pr_use_tag;
    pin_name_id_t save_name_id = name_id;

    /*
     * Inside a context-retain frame: save the element without template
     * dispatch.  The frame's ps_context_retain propagates to the child
     * frame via pin_insert_push, so all descendants are also retained.
     */
    if (pip->pin_stack[pip->pin_depth].ps_context_retain) {
	pin_insert_open_flags(parsep, name_id, prefix, name, attribs,
			      PIA_SAVE_ATTRIB, PIN_IOF_RETAIN);
	return;
    }

    /*
     * Op-dispatch path: retain the element as context for the op sequence
     * that executes on CLOSE.  It is freed, with its descendants, once
     * the ops have run.  Op-emitted nodes go at the parent's depth.
     */
    if (!pin_op_id_is_null(prp->pr_close_ops)
	    && pin_body_instr_id_is_null(prp->pr_body)
	    && pin_rstate_id_is_null(prp->pr_new_state)) {
	pin_insert_open_flags(parsep, name_id, prefix, name, attribs,
			      PIA_SAVE_ATTRIB, PIN_IOF_RETAIN);
	pin_istack_t *new_frame = &pip->pin_stack[pip->pin_depth];
	new_frame->ps_close_ops = prp->pr_close_ops;
	new_frame->ps_context_retain = 1;

	/*
	 * match="/" fires at the root element's open, but its context is
	 * the document node above it.
	 */
	pin_rulebook_t *rb = parsep->pp_rulebook;
	new_frame->ps_doc_context = (rb != NULL
		&& !pin_rule_id_is_null(rb->prb_root_rule)
		&& pin_name_id_is_null(rb->prb_root_name)
		&& prp == pin_rulebook_rule(rb, rb->prb_root_rule));
	return;
    }

    /*
     * Body FSM path: if the rule has a compiled body instruction list,
     * push a body frame, run the FSM, and return.  The simple pr_action
     * dispatch below is bypassed.
     */
    if (!pin_body_instr_id_is_null(prp->pr_body)) {
	pin_body_exec_t *body = &pip->pin_body;
	int initial_depth = body->pbe_depth;

	if (body->pbe_depth >= body->pbe_size) {
	    int newsize = body->pbe_size ? body->pbe_size * 2 : 4;
	    pin_body_frame_t *ns = xo_realloc(body->pbe_stack,
					      newsize * sizeof(*body->pbe_stack));
	    if (ns != NULL) {
		body->pbe_stack = ns;
		body->pbe_size = newsize;
	    }
	}
	if (body->pbe_depth < body->pbe_size) {
	    pin_body_frame_t *bfp = &body->pbe_stack[body->pbe_depth];
	    bzero(bfp, sizeof(*bfp));
	    bfp->pbf_pc = prp->pr_body;
	    bfp->pbf_mode = PBMODE_EXEC;
	    bfp->pbf_match_name = name_id;
	    bfp->pbf_match_prefix = prefix;
	    bfp->pbf_match_attribs = attribs;
	    pin_rulebook_t *hrb = parsep->pp_rulebook;
	    bfp->pbf_is_root_match = (hrb != NULL
		    && !pin_rule_id_is_null(hrb->prb_root_rule)
		    && prp == pin_rulebook_rule(hrb, hrb->prb_root_rule));
	    bfp->pbf_at_open = 1;
	    body->pbe_depth += 1;
	}

	pin_body_exec_advance(parsep);

	if (body->pbe_depth > initial_depth)
	    body->pbe_stack[initial_depth].pbf_at_open = 0;

	/*
	 * If the body completed without hitting BIA_COPY (e.g. pure
	 * EMIT_* literal body), push a phantom DISCARD frame so the
	 * matched element's content and close tag are absorbed.
	 */
	if (body->pbe_depth == initial_depth)
	    pin_insert_open_discard(parsep, save_name_id, prefix, name,
				    attribs,
				    pip->pin_stack[pip->pin_depth].ps_statep);

	return;
    }

    /* Use a different tag if directed */
    if (!pin_name_id_is_null(use_tag))
	name_id = use_tag;

    switch (act) {
    case PIA_SAVE:
    case PIA_SAVE_ATSTR:
    case PIA_SAVE_ATTRIB:
    case PIA_EMIT:
	pin_insert_open_flags(parsep, name_id, prefix, name, attribs, act,
			      PIN_IOF_INPUT);

	/* Apply rulebook state transition if directed */
	if (!pin_rstate_id_is_null(prp->pr_new_state) && parsep->pp_rulebook) {
	    pin_istack_t *new_frame = &pip->pin_stack[pip->pin_depth];
	    new_frame->ps_statep = pin_rstate_element(parsep->pp_rulebook,
						     prp->pr_new_state);
	}
	break;

    case PIA_BUILTIN:
	/*
	 * XSLT's built-in template applies templates to the children:
	 * the element isn't output, its text is, and each child element
	 * is dispatched as it opens.
	 */
	pin_insert_open_pass(parsep, name_id, prefix, name, attribs);
	break;

    case PIA_DISCARD:;
	pin_rstate_t *statep = pip->pin_stack[pip->pin_depth].ps_statep;
	if (!pin_rstate_id_is_null(prp->pr_new_state) && parsep->pp_rulebook)
	    statep = pin_rstate_element(parsep->pp_rulebook,
					prp->pr_new_state);
	pin_insert_open_discard(parsep, save_name_id, prefix, name, attribs,
				statep);
	break;

    case PIA_LITERAL: {
	/*
	 * name_id is already the literal element tag (substituted from
	 * pr_use_tag at the top of this function).  Emit <tag>text</tag>
	 * and then push a phantom DISCARD frame to swallow the matched
	 * element's content and closing tag from the input stream.
	 */
	const char *emit_tag_str = pin_parse_namepool_string(parsep, name_id);
	if (emit_tag_str == NULL)
	    break;

	/* Capture parent state before pin_insert_open increments depth */
	pin_rstate_t *parent_statep = pip->pin_stack[pip->pin_depth].ps_statep;

	pin_insert_open(parsep, name_id, NULL, emit_tag_str, NULL, PIA_SAVE);

	if (!pin_name_id_is_null(prp->pr_literal_text)) {
	    const char *text = pin_parse_namepool_string(parsep, prp->pr_literal_text);
	    if (text && *text)
		pin_insert_text(parsep, text, strlen(text), PIN_TYPE_TEXT);
	}

	pin_insert_close(parsep, NULL, emit_tag_str);

	/* The matched element itself is discarded */
	if (!pin_rstate_id_is_null(prp->pr_new_state) && parsep->pp_rulebook)
	    parent_statep = pin_rstate_element(parsep->pp_rulebook,
					       prp->pr_new_state);
	pin_insert_open_discard(parsep, save_name_id, prefix, name, attribs,
				parent_statep);
	break;
    }

    case PIA_WRAP: {
	/*
	 * Open a synthetic wrapper tag, save the matched element inside it,
	 * and mark the element's frame PIA_WRAP so pin_insert_close also
	 * pops the wrapper when the element closes.
	 *
	 * name_id is already pr_use_tag (the wrapper tag name) from above.
	 * save_name_id is the original matched element name.
	 *
	 * If pr_pre_tag is set, emit <pre_tag>pr_literal_text</pre_tag>
	 * before opening the wrapper.
	 */
	const char *wrap_str = pin_parse_namepool_string(parsep, name_id);
	if (wrap_str == NULL)
	    break;

	if (!pin_name_id_is_null(prp->pr_pre_tag)) {
	    const char *pre_str = pin_parse_namepool_string(parsep, prp->pr_pre_tag);
	    if (pre_str) {
		pin_insert_open(parsep, prp->pr_pre_tag, NULL, pre_str, NULL, PIA_SAVE);
		if (!pin_name_id_is_null(prp->pr_literal_text)) {
		    const char *text = pin_parse_namepool_string(parsep, prp->pr_literal_text);
		    if (text && *text)
			pin_insert_text(parsep, text, strlen(text), PIN_TYPE_TEXT);
		}
		pin_insert_close(parsep, NULL, pre_str);
	    }
	}

	/* Open the wrapper node */
	pin_insert_open(parsep, name_id, NULL, wrap_str, NULL, PIA_SAVE);

	/* Open the matched element inside the wrapper */
	pin_insert_open_flags(parsep, save_name_id, prefix, name, attribs,
			      PIA_SAVE, PIN_IOF_INPUT);

	/* Mark the element frame so pin_insert_close triggers a wrapper close */
	pip->pin_stack[pip->pin_depth].ps_action = PIA_WRAP;

	if (!pin_rstate_id_is_null(prp->pr_new_state) && parsep->pp_rulebook) {
	    pip->pin_stack[pip->pin_depth].ps_statep =
		pin_rstate_element(parsep->pp_rulebook, prp->pr_new_state);
	}
	break;
    }

    default:
	break;
    }

    if (!pin_name_id_is_null(use_tag) && act != PIA_WRAP) {
	pin_istack_t *psp = &pip->pin_stack[pip->pin_depth];
	psp->ps_old_name = save_name_id;
    }
}

int
pin_parse (pin_parse_t *parsep)
{
    pin_source_t *srcp = parsep->pp_srcp;
    char *data, *rest, *localp;
    char qbuf[256];		/* "prefix:local", for the live filters */
    const char *filtp;		/* Name the live filters see */
    bool dns;			/* Element is in a default namespace */
    pin_node_type_t type;
    pin_boolean_t opt_quiet = PSU_BIT_TEST(parsep->pp_flags, PIN_PF_DEBUG);
    pin_name_id_t name_id;
    pin_rule_t *rulep = NULL;
    pin_insert_t *pip = parsep->pp_insert;

    if (parsep->pp_dests
	    && parsep->pp_output_state == PIN_OUTPUT_STATE_NONE) {
	parsep->pp_output_state = PIN_OUTPUT_STATE_STARTED;
	pin_output_start(pin_output_stack_top(parsep->pp_dests));
    }

    pin_rulebook_t *prbp = parsep->pp_rulebook;
    if (prbp && !parsep->pp_globals_built && !prbp->prb_globals_late
	    && !pin_op_id_is_null(prbp->prb_global_ops)) {
	parsep->pp_globals_built = 1;
	pin_exec_run_globals(&parsep->pp_exec, parsep, prbp->prb_global_ops,
			     pin_node_id_null_atom());
    }

    for (;;) {

	type = pin_source_next_token(srcp, &data, &rest);

	switch (type) {
	case PIN_TYPE_NONE:	/* Unknown type */
	    return 1;

	case PIN_TYPE_EOF:	/* End of file */
	    pin_parse_output_finish(parsep);
	    if (PSU_BIT_TEST(parsep->pp_flags, PIN_PF_DEBUG))
		psu_log("store high-water mark: %u nodes (%u at end)",
			pip->pin_live_max, pip->pin_live);
	    return 0;

	case PIN_TYPE_FAIL:	/* Failure mode */
	    pin_parse_output_finish(parsep);
	    return -1;

	case PIN_TYPE_TEXT:	/* Text content */
	case PIN_TYPE_CDATA:	/* CDATA section */
	    {
		/*
		 * Text is stored decoded; CDATA content is already.
		 * Input text is typed UNESC, which the writer drops
		 * when it's whitespace-only (and escapes otherwise).
		 */
		size_t len = (data && rest) ? (size_t) (rest - data) : 0;
		if (type == PIN_TYPE_TEXT && len > 0)
		    len = pin_source_unescape(srcp, data, len);
		type = PIN_TYPE_UNESC;
		psu_log("text [%.*s] (%u)", (int) len, data, type);
		{
		    /*
		     * A streaming for-each drops text that isn't inside an
		     * item: it belongs to the matched element (never opened)
		     * or to a dropped child.
		     */
		    pin_body_exec_t *sbody = &pip->pin_body;
		    if (sbody->pbe_depth > 0
			    && sbody->pbe_stack[sbody->pbe_depth - 1].pbf_mode
			       == PBMODE_FOR_EACH_STREAM)
			break;
		}
		{
		    uint8_t smode = parsep->pp_strip_len > 0
				    ? parsep->pp_strip_stack[parsep->pp_strip_len - 1]
				    : PIN_STRIP_NONE;
		    if (pin_is_ws_only(data, len)) {
			if (smode == PIN_STRIP_DEEP)
			    break;
			if (smode == PIN_STRIP_SHALLOW) {
			    if (parsep->pp_last_structural == PIN_TYPE_CLOSE)
				break;
			    if (parsep->pp_last_structural == PIN_TYPE_OPEN) {
				free(parsep->pp_ws_pending);
				parsep->pp_ws_pending = malloc(len + 1);
				if (parsep->pp_ws_pending) {
				    memcpy(parsep->pp_ws_pending, data, len);
				    parsep->pp_ws_pending[len] = '\0';
				    parsep->pp_ws_pending_len = (int) len;
				}
				break;
			    }
			}
		    }
		    if (parsep->pp_ws_pending) {
			pin_insert_text_flags(parsep, parsep->pp_ws_pending,
					      (size_t) parsep->pp_ws_pending_len,
					      PIN_TYPE_TEXT, PIN_IOF_INPUT);
			free(parsep->pp_ws_pending);
			parsep->pp_ws_pending = NULL;
			parsep->pp_ws_pending_len = 0;
		    }
		}
		pin_insert_text_flags(parsep, data, len, type, PIN_IOF_INPUT);
		/* If in VALUE_OF mode, also cache text for subsequent select="." reuse */
		{
		    pin_body_exec_t *vbody = &pip->pin_body;
		    if (vbody->pbe_depth > 0) {
			pin_body_frame_t *vbfp =
			    &vbody->pbe_stack[vbody->pbe_depth - 1];
			if (vbfp->pbf_mode == PBMODE_VALUE_OF)
			    xo_buf_append(&vbfp->pbf_value_cache, data, (ssize_t) len);
		    }
		}
	    }
	    break;

	case PIN_TYPE_OPEN:	/* Open tag */
	case PIN_TYPE_EMPTY:	/* Empty tag */
	    {
		if (parsep->pp_ws_pending) {
		    free(parsep->pp_ws_pending);
		    parsep->pp_ws_pending = NULL;
		    parsep->pp_ws_pending_len = 0;
		}
		parsep->pp_last_structural = (type == PIN_TYPE_EMPTY)
		    ? PIN_TYPE_CLOSE : PIN_TYPE_OPEN;
	    }
	    if (!opt_quiet)
		psu_log("open tag [%s] [%s]", data ?: "", rest ?: "");
	    localp = strchr(data, ':');
	    if (localp)
		*localp++ = '\0';
	    else {
		localp = data;
		data = NULL;
	    }
	    dns = pin_parse_open_dns(parsep, rest);
	    filtp = pin_parse_filter_name(qbuf, sizeof(qbuf), data, localp,
					  dns);

	    /* We need an atom to do the indexing to find rules */
	    name_id = pin_namepool_atom(pip->pin_tree->pt_workspace, localp, TRUE);

	    /* Push the strip mode for non-EMPTY elements */
	    if (type != PIN_TYPE_EMPTY) {
		pin_rulebook_t *srb = parsep->pp_rulebook;
		uint8_t smode = srb
		    ? pin_rulebook_strip_mode(srb, name_id) : PIN_STRIP_NONE;
		if (parsep->pp_strip_len >= parsep->pp_strip_size) {
		    uint32_t newsize = parsep->pp_strip_size
			? parsep->pp_strip_size * 2 : 32;
		    uint8_t *np = realloc(parsep->pp_strip_stack,
					  newsize * sizeof(*np));
		    if (np != NULL)
			parsep->pp_strip_stack = np;
		    uint8_t *dp = realloc(parsep->pp_dns_stack,
					  newsize * sizeof(*dp));
		    if (dp != NULL)
			parsep->pp_dns_stack = dp;
		    if (np != NULL && dp != NULL)
			parsep->pp_strip_size = newsize;
		}
		if (parsep->pp_strip_len < parsep->pp_strip_size) {
		    parsep->pp_strip_stack[parsep->pp_strip_len] = smode;
		    parsep->pp_dns_stack[parsep->pp_strip_len] = dns;
		    parsep->pp_strip_len += 1;
		}
	    }

	    rulep = NULL;		/* Reset for each element */

	    /*
	     * PBMODE_COPY bypass: while a BIA_COPY is consuming a matched
	     * element, all incoming children must be copied to output.
	     * Skip filter/rulebook dispatch; use a local PIA_SAVE_ATTRIB rule.
	     * Still advance the filter FSM to keep its depth counter in sync.
	     */
	    {
		pin_body_exec_t *body = &pip->pin_body;
		if (body->pbe_depth > 0
			&& body->pbe_stack[body->pbe_depth - 1].pbf_mode
			   == PBMODE_COPY) {
		    xo_filter_t *cpy_filter = pin_parse_current_filter(parsep);
		    if (cpy_filter) {
			pin_filter_set_attribs(cpy_filter, rest);
			xo_filter_walk_open(NULL, cpy_filter, filtp, -1);
		    }
		    pin_rule_t copy_rule;
		    bzero(&copy_rule, sizeof(copy_rule));
		    copy_rule.pr_action = PIA_SAVE_ATTRIB;
		    pin_parse_handle_rule(parsep, name_id, data, localp,
					 rest, &copy_rule);
		    if (type == PIN_TYPE_EMPTY) {
			pin_insert_close(parsep, data, localp);
			if (cpy_filter)
			    xo_filter_walk_close(NULL, cpy_filter, filtp, -1);
		    }
		    break;
		}
	    }

	    /*
	     * PBMODE_VALUE_OF bypass: collecting text from the matched element.
	     * Child elements aren't output; only their text flows through.
	     * Advance the filter to keep its depth counter in sync.
	     */
	    {
		pin_body_exec_t *body = &pip->pin_body;
		if (body->pbe_depth > 0
			&& body->pbe_stack[body->pbe_depth - 1].pbf_mode
			   == PBMODE_VALUE_OF) {
		    xo_filter_t *vof_filter = pin_parse_current_filter(parsep);
		    if (vof_filter) {
			pin_filter_set_attribs(vof_filter, rest);
			xo_filter_walk_open(NULL, vof_filter, filtp, -1);
		    }
		    pin_insert_open_pass(parsep, name_id, data, localp, rest);
		    if (type == PIN_TYPE_EMPTY) {
			pin_insert_close(parsep, data, localp);
			if (vof_filter)
			    xo_filter_walk_close(NULL, vof_filter, filtp, -1);
		    }
		    break;
		}
	    }

	    /*
	     * PBMODE_APPLY bypass: while a BIA_APPLY is waiting for its element
	     * to close, dispatch each child through the apply-templates patricia
	     * tree rather than through the normal filter+rulebook path.  The
	     * patricia tree maps element name atoms directly to template rules.
	     */
	    {
		pin_body_exec_t *body = &pip->pin_body;
		if (body->pbe_depth > 0
			&& body->pbe_stack[body->pbe_depth - 1].pbf_mode
			   == PBMODE_APPLY) {
		    xo_filter_t *apl_filter = pin_parse_current_filter(parsep);
		    if (apl_filter) {
			pin_filter_set_attribs(apl_filter, rest);
			xo_filter_walk_open(NULL, apl_filter, filtp, -1);
		    }
		    pin_rule_t *apl_rule = NULL;
		    pin_rule_t discard_rule;
		    pin_rule_id_t apl_rid = pin_rule_id_null_atom();
		    pin_rulebook_t *rb = parsep->pp_rulebook;
		    pin_body_frame_t *abfp = &body->pbe_stack[body->pbe_depth - 1];
		    pin_name_id_t apply_mode = abfp->pbf_apply_mode_id;
		    if (rb && rb->prb_apply_pat) {
			/* (mode, name) Patricia lookup -- covers every mode */
			pin_apply_key2_t apply_key;
			pin_apply_key2_build(&apply_key, apply_mode, name_id);
			pa_pat_node_t *pat_node = pa_pat_get(rb->prb_apply_pat,
							     sizeof(apply_key),
							     &apply_key);
			if (pat_node) {
			    pa_pat_data_atom_t datom =
				pa_pat_node_data(rb->prb_apply_pat, pat_node);
			    if (!pa_pat_data_is_null(datom)) {
				pin_apply_id_t aid = pin_apply_id(
				    pa_pat_data_atom_of(datom));
				pin_apply_entry_t *ep = pin_apply_addr(rb, aid);
				if (ep) {
				    apl_rid = ep->pae_rule;
				    apl_rule = pin_rulebook_rule(rb, apl_rid);
				}
			    }
			}
		    }

		    /*
		     * Remember the Patricia-resolved rule as the fallback to use
		     * if a pending predicate (below) resolves false, and prefer
		     * the filter's own resolved action when it has one: predicate
		     * patterns are always higher default-priority than the bare
		     * element names the Patricia tree indexes.
		     */
		    uint32_t apl_fallback_rid = !pin_rule_id_is_null(apl_rid)
			? pa_fixed_atom_of(pin_rule_id_atom_of(apl_rid))
			: PA_NULL_ATOM;

		    xo_filter_status_t apl_fstatus = apl_filter
			? xo_filter_walk_status(NULL, apl_filter)
			: XO_STATUS_ZERO;

		    if (apl_filter && apl_fstatus == XO_STATUS_PRED) {
			/*
			 * A predicate-bearing apply-templates candidate might
			 * match, but its predicate needs data (e.g. a child
			 * element) that hasn't streamed in yet.  Retain the
			 * whole subtree, transiently, and defer the dispatch
			 * decision to close time, when xo_filter_walk_close's
			 * internal force-resolve can consult the completed
			 * retained tree (see pin_filter_data_value_of_tree).
			 */
			pin_insert_open_flags(parsep, name_id, data, localp,
					      rest, PIA_SAVE_ATTRIB,
					      PIN_IOF_RETAIN);
			abfp->pbf_copy_depth = pip->pin_depth;
			abfp->pbf_apply_fallback_rid = apl_fallback_rid;
			abfp->pbf_apply_winner_rid = PA_NULL_ATOM;
			abfp->pbf_mode = PBMODE_APPLY_WAIT;
			if (type == PIN_TYPE_EMPTY) {
			    /* No children at all: force-resolve now rather
			     * than waiting, since none is coming. */
			    pin_insert_close(parsep, data, localp);
			    xo_filter_walk_close(NULL, apl_filter, filtp, -1);
			}
			break;
		    }

		    if (apl_filter && apl_fstatus == XO_STATUS_FULL) {
			uint32_t action_id = xo_filter_walk_get_action(NULL, apl_filter);
			if (action_id != PA_NULL_ATOM && rb != NULL) {
			    pin_rule_t *candidate =
				pin_rulebook_rule(rb, pin_rule_id(action_id));
			    if (candidate != NULL)
				apl_rule = candidate;
			}
		    }

		    if (apl_rule == NULL) {
			bzero(&discard_rule, sizeof(discard_rule));
			discard_rule.pr_action = PIA_DISCARD;
			apl_rule = &discard_rule;
		    }
		    pin_parse_handle_rule(parsep, name_id, data, localp,
					 rest, apl_rule);
		    if (type == PIN_TYPE_EMPTY) {
			pin_insert_close(parsep, data, localp);
			if (apl_filter)
			    xo_filter_walk_close(NULL, apl_filter, filtp, -1);
		    }
		    break;
		}
	    }

	    /*
	     * PBMODE_APPLY_WAIT bypass: an apply-templates child's dispatch
	     * decision is pending on a predicate (see the PBMODE_APPLY bypass
	     * above).  Save all of its descendants to the tree unconditionally,
	     * exactly like PBMODE_FOR_EACH_WAIT does, so the retained subtree
	     * is complete by the time the element closes.  The filter is still
	     * walked (open/close must stay balanced with the unconditional
	     * xo_filter_walk_close in the CLOSE case below), but its status is
	     * ignored here.
	     */
	    {
		pin_body_exec_t *body = &pip->pin_body;
		if (body->pbe_depth > 0
			&& body->pbe_stack[body->pbe_depth - 1].pbf_mode
			   == PBMODE_APPLY_WAIT) {
		    pin_body_frame_t *awbfp = &body->pbe_stack[body->pbe_depth - 1];
		    xo_filter_t *aw_filter = pin_parse_current_filter(parsep);
		    if (aw_filter) {
			pin_filter_set_attribs(aw_filter, rest);
			xo_filter_walk_open(NULL, aw_filter, filtp, -1);

			/*
			 * The predicate may resolve to FULL transiently, right
			 * here while its last required descendant opens; the FSM
			 * pops back to TRACK once that descendant closes (FULL is
			 * only "live" while inside the matched subtree), so latch
			 * the winning action now or it will be lost by the time
			 * the WAIT element itself closes.
			 */
			if (awbfp->pbf_apply_winner_rid == PA_NULL_ATOM
				&& xo_filter_walk_status(NULL, aw_filter)
				   == XO_STATUS_FULL) {
			    uint32_t won = xo_filter_walk_get_action(NULL, aw_filter);
			    if (won != PA_NULL_ATOM)
				awbfp->pbf_apply_winner_rid = won;
			}
		    }
		    pin_rule_t save_rule;
		    bzero(&save_rule, sizeof(save_rule));
		    save_rule.pr_action = PIA_SAVE_ATTRIB;
		    pin_parse_handle_rule(parsep, name_id, data, localp,
					 rest, &save_rule);
		    if (type == PIN_TYPE_EMPTY) {
			pin_insert_close(parsep, data, localp);
			if (aw_filter)
			    xo_filter_walk_close(NULL, aw_filter, filtp, -1);
		    }
		    break;
		}
	    }

	    /*
	     * PBMODE_FOR_EACH_STREAM bypass: a streaming for-each is reading
	     * the matched element's content.  An element that matches the
	     * select's last step is retained (transiently) as the next
	     * item, and PBMODE_FOR_EACH_ITEM saves its descendants.  One
	     * that matches an earlier step passes its content through, so
	     * the loop's output still goes to the matched element's place.
	     * Anything else is discarded.
	     */
	    {
		pin_body_exec_t *body = &pip->pin_body;
		if (body->pbe_depth > 0
			&& (body->pbe_stack[body->pbe_depth - 1].pbf_mode
			    == PBMODE_FOR_EACH_STREAM
			    || body->pbe_stack[body->pbe_depth - 1].pbf_mode
			    == PBMODE_FOR_EACH_ITEM)) {
		    pin_body_frame_t *sbfp = &body->pbe_stack[body->pbe_depth - 1];
		    xo_filter_t *fs_filter = pin_parse_current_filter(parsep);
		    if (fs_filter) {
			pin_filter_set_attribs(fs_filter, rest);
			xo_filter_walk_open(NULL, fs_filter, filtp, -1);
		    }

		    bool keep = (sbfp->pbf_mode == PBMODE_FOR_EACH_ITEM);
		    unsigned step = keep ? 0
			: pin_body_stream_step(parsep, sbfp, filtp);
		    if (keep)
			keep = pin_body_keep_open(parsep, sbfp, name_id);

		    if (step == sbfp->pbf_stream_steps) {
			pin_insert_open_flags(parsep, name_id, data, localp,
					      rest, PIA_SAVE_ATTRIB,
					      PIN_IOF_RETAIN);
			sbfp->pbf_mode = PBMODE_FOR_EACH_ITEM;
			sbfp->pbf_keep[0] = sbfp->pbf_keep_root;
		    } else if (step != 0) {
			pin_insert_open_pass(parsep, name_id, data, localp,
					     rest);
		    } else if (keep) {
			pin_rule_t save_rule;
			bzero(&save_rule, sizeof(save_rule));
			save_rule.pr_action = PIA_SAVE_ATTRIB;
			pin_parse_handle_rule(parsep, name_id, data, localp,
					     rest, &save_rule);
		    } else {
			pin_insert_open_discard(parsep, name_id, data, localp,
				rest, pin_insert_input_frame(pip)->ps_statep);
		    }

		    if (type == PIN_TYPE_EMPTY) {
			pin_insert_close(parsep, data, localp);
			if (fs_filter)
			    xo_filter_walk_close(NULL, fs_filter, filtp, -1);
		    }
		    break;
		}
	    }

	    /*
	     * PBMODE_FOR_EACH_WAIT bypass: BIA_FOR_EACH is waiting for the
	     * matched element to be fully retained before executing.  Save all
	     * children to the tree, exactly like PBMODE_COPY.
	     */
	    {
		pin_body_exec_t *body = &pip->pin_body;
		if (body->pbe_depth > 0
			&& body->pbe_stack[body->pbe_depth - 1].pbf_mode
			   == PBMODE_FOR_EACH_WAIT) {
		    xo_filter_t *fe_filter = parsep->pp_filter;
		    if (fe_filter) {
			pin_filter_set_attribs(fe_filter, rest);
			xo_filter_walk_open(NULL, fe_filter, filtp, -1);
		    }
		    pin_rule_t save_rule;
		    bzero(&save_rule, sizeof(save_rule));
		    save_rule.pr_action = PIA_SAVE_ATTRIB;
		    pin_parse_handle_rule(parsep, name_id, data, localp,
					 rest, &save_rule);
		    if (type == PIN_TYPE_EMPTY) {
			pin_insert_close(parsep, data, localp);
			if (fe_filter)
			    xo_filter_walk_close(NULL, fe_filter, filtp, -1);
		    }
		    break;
		}
	    }

	    /*
	     * Root template (match="/"): fires exactly once for the first
	     * depth-0 element (the document root's direct child).  The rule
	     * is not registered with the element filter (no document-root
	     * streaming event), so we intercept it here before the normal
	     * filter dispatch.
	     */
	    {
		pin_rulebook_t *rb = parsep->pp_rulebook;
		if (rb && !pin_rule_id_is_null(rb->prb_root_rule)
			&& !parsep->pp_root_rule_fired
			&& pip->pin_depth == 0
			&& (pin_name_id_is_null(rb->prb_root_name)
			    || pin_name_id_equal(rb->prb_root_name, name_id))) {
		    parsep->pp_root_rule_fired = 1;
		    pin_rule_t *root_rulep =
			pin_rulebook_rule(rb, rb->prb_root_rule);
		    if (root_rulep != NULL) {
			if (rb->prb_retain_all
				&& PSU_BIT_TEST(parsep->pp_flags,
						PIN_PF_DEBUG))
			    psu_log("pin_parse: retaining the whole input");
			if (parsep->pp_filter) {
			    pin_filter_set_attribs(parsep->pp_filter, rest);
			    xo_filter_walk_open(NULL, parsep->pp_filter,
					       filtp, -1);
			}
			pin_parse_handle_rule(parsep, name_id, data,
					      localp, rest, root_rulep);
			if (type == PIN_TYPE_EMPTY) {
			    pin_insert_close(parsep, data, localp);
			    if (parsep->pp_filter)
				xo_filter_walk_close(NULL, parsep->pp_filter,
						     filtp, -1);
			}
			break;
		    }
		}
	    }

	    /*
	     * Advance the filter FSM (always, to keep depth in sync).
	     * If the filter says DEAD, the pattern cannot match anywhere
	     * under this subtree; synthesize a discard rule so the
	     * rulebook is not consulted and no tree nodes are allocated.
	     */
	    xo_filter_t *filter = pin_parse_current_filter(parsep);
	    if (filter) {
		pin_filter_set_attribs(filter, rest);
		xo_filter_walk_open(NULL, filter, filtp, -1);
	    }

	    xo_filter_status_t fstatus = filter
		? xo_filter_walk_status(NULL, filter) : XO_STATUS_ZERO;

	    if (filter && fstatus == XO_STATUS_DEAD) {
		/*
		 * Filter says no registered pattern can match in this subtree.
		 * An active rulebook state (e.g. a for-each) may still apply.
		 */
		pin_rstate_t *statep = pin_parse_stack_state(parsep);
		if (statep != NULL && parsep->pp_rulebook != NULL) {
		    rulep = pin_rulebook_find(parsep, parsep->pp_rulebook, statep,
					     name_id, data, localp, rest);
		}
		if (rulep == NULL) {
		    /*
		     * Under a stylesheet, the built-in template still
		     * copies the subtree's text.
		     */
		    pin_rule_t dead_rule;
		    bzero(&dead_rule, sizeof(dead_rule));
		    dead_rule.pr_action =
			(parsep->pp_default_rule.pr_action == PIA_BUILTIN)
			? PIA_BUILTIN : PIA_DISCARD;
		    pin_parse_handle_rule(parsep, name_id, data, localp,
					 rest, &dead_rule);
		} else {
		    pin_parse_handle_rule(parsep, name_id, data, localp,
					 rest, rulep);
		}
	    } else if (filter && fstatus == XO_STATUS_FULL) {
		/*
		 * Filter says a registered pattern fully matched.  But the
		 * filter may carry a stale action_id from an earlier sibling
		 * match (e.g. "header" action leaking into "item").  Check
		 * the rulebook state machine first: if an active state (for-each,
		 * etc.) has rules, they take precedence over the filter action.
		 */
		pin_rstate_t *statep = pin_parse_stack_state(parsep);
		if (statep != NULL && parsep->pp_rulebook != NULL) {
		    rulep = pin_rulebook_find(parsep, parsep->pp_rulebook, statep,
					     name_id, data, localp, rest);
		}
		if (rulep == NULL) {
		    /*
		     * No rulebook-state rule; use the filter's terminal action_id.
		     * This is the common case: no active for-each context.
		     */
		    uint32_t action_id = xo_filter_walk_get_action(NULL, filter);
		    if (action_id != PA_NULL_ATOM && parsep->pp_rulebook != NULL) {
			pin_rule_id_t rid = pin_rule_id(action_id);
			pin_rule_t *candidate = pin_rulebook_rule(parsep->pp_rulebook, rid);
			if (candidate != NULL && pin_parse_mode_matches(parsep, candidate))
			    rulep = candidate;
		    }
		    if (rulep == NULL)
			rulep = &parsep->pp_default_rule;
		}
		pin_parse_handle_rule(parsep, name_id, data, localp, rest, rulep);
	    } else {
		/*
		 * TRACK/PRED or no filter: walk the rulebook state machine.
		 */
		pin_rstate_t *statep = pin_parse_stack_state(parsep);
		rulep = pin_rulebook_find(parsep, parsep->pp_rulebook,
					 statep, name_id, data, localp, rest);
		if (rulep == NULL && filter && fstatus == XO_STATUS_TRACK
			&& parsep->pp_rulebook != NULL) {
		    /*
		     * The trie keeps one predicate per node, so "item"
		     * and "item[@n > 3]" share one, and when the
		     * predicate is false the walk only tracks.  A
		     * bare-name template, always a structural match,
		     * still applies.
		     */
		    rulep = pin_rulebook_apply_find(parsep->pp_rulebook,
						    pin_parse_current_mode(parsep),
						    name_id);
		}
		if (rulep == NULL)
		    rulep = &parsep->pp_default_rule;
		pin_parse_handle_rule(parsep, name_id, data, localp, rest, rulep);
	    }

	    /*
	     * An empty tag is an open and a close.  Close both the tree
	     * frame and the filter frame.
	     */
	    if (type == PIN_TYPE_EMPTY) {
		pin_insert_close(parsep, data, localp);
		if (filter)
		    xo_filter_walk_close(NULL, filter, filtp, -1);
	    }
	    break;

	case PIN_TYPE_CLOSE:	/* Close tag */
	    {
		if (parsep->pp_ws_pending) {
		    pin_insert_text_flags(parsep, parsep->pp_ws_pending,
					  (size_t) parsep->pp_ws_pending_len,
					  PIN_TYPE_TEXT, PIN_IOF_INPUT);
		    free(parsep->pp_ws_pending);
		    parsep->pp_ws_pending = NULL;
		    parsep->pp_ws_pending_len = 0;
		}
		parsep->pp_last_structural = PIN_TYPE_CLOSE;
		if (parsep->pp_strip_len > 0)
		    parsep->pp_strip_len -= 1;
	    }
	    if (!opt_quiet)
		psu_log("close tag [%s] [%s]", data ?: "", rest ?: "");
	    localp = strchr(data, ':');
	    if (localp)
		*localp++ = '\0';
	    else {
		localp = data;
		data = NULL;
	    }
	    dns = parsep->pp_dns_stack
		&& parsep->pp_dns_stack[parsep->pp_strip_len];
	    filtp = pin_parse_filter_name(qbuf, sizeof(qbuf), data, localp,
					  dns);

	    /*
	     * Pop the filter frame before popping the tree frame.
	     *
	     * xo_filter_walk_close force-resolves any predicate still
	     * pending (XO_STATUS_PRED) on the frame being closed, using the
	     * completed retained subtree (see pin_filter_data_value_of_tree).
	     * That resolution -- and the resulting FULL status -- is only
	     * visible in this call's return value: xo_filter_close pops the
	     * trie frame in the same call, and the FSM's status reverts to
	     * whatever the parent frame implies (typically TRACK) once the
	     * pop completes.  If we're inside a PBMODE_APPLY_WAIT frame
	     * (an apply-templates child whose dispatch was pending on this
	     * predicate) and haven't already latched a winner, latch it now
	     * or it's lost by the time the WAIT element's own close runs the
	     * dispatch decision.
	     */
	    {
		xo_filter_t *close_filter = pin_parse_current_filter(parsep);
		if (close_filter) {
		    xo_filter_status_t wstat =
			xo_filter_walk_close(NULL, close_filter, filtp, -1);

		    pin_body_exec_t *wbody = &pip->pin_body;
		    if (wbody->pbe_depth > 0) {
			pin_body_frame_t *wbfp =
			    &wbody->pbe_stack[wbody->pbe_depth - 1];
			if (wbfp->pbf_mode == PBMODE_APPLY_WAIT
				&& wbfp->pbf_apply_winner_rid == PA_NULL_ATOM
				&& wstat == XO_STATUS_FULL) {
			    uint32_t won =
				xo_filter_walk_get_action(NULL, close_filter);
			    if (won != PA_NULL_ATOM)
				wbfp->pbf_apply_winner_rid = won;
			}
		    }
		}
	    }

	    /*
	     * PBMODE_VALUE_OF bypass: at pbf_copy_depth the matched element
	     * itself is closing, so we exit the mode and resume body
	     * execution.  It was never opened in the output.
	     */
	    {
		pin_body_exec_t *vbody = &pip->pin_body;
		if (vbody->pbe_depth > 0) {
		    pin_body_frame_t *vbfp =
			&vbody->pbe_stack[vbody->pbe_depth - 1];
		    if (vbfp->pbf_mode == PBMODE_VALUE_OF
			    && pip->pin_depth == vbfp->pbf_copy_depth) {
			pin_body_close_match(parsep, vbfp, data, localp);
			vbfp->pbf_mode = PBMODE_EXEC;
			pin_body_exec_advance(parsep);
			break;
		    }
		}
	    }

	    /*
	     * PBMODE_FOR_EACH_STREAM bypass: at pbf_copy_depth the matched
	     * element itself is closing, so the loop is done: resume the
	     * body after the for-each.  (An item's close, in
	     * PBMODE_FOR_EACH_ITEM, goes through pin_insert_close.)
	     */
	    {
		pin_body_exec_t *sbody = &pip->pin_body;
		if (sbody->pbe_depth > 0) {
		    pin_body_frame_t *sbfp =
			&sbody->pbe_stack[sbody->pbe_depth - 1];
		    if (sbfp->pbf_mode == PBMODE_FOR_EACH_STREAM
			    && pip->pin_depth == sbfp->pbf_copy_depth) {
			pin_body_close_match(parsep, sbfp, data, localp);
			sbfp->pbf_position = 0;
			sbfp->pbf_stream_ops = 0;
			sbfp->pbf_mode = PBMODE_EXEC;
			pin_body_exec_advance(parsep);
			break;
		    }
		}
	    }

	    /*
	     * PBMODE_APPLY bypass: the element that triggered apply-templates
	     * was never opened in the output, so its close must be
	     * intercepted here.  We match on name and input depth (which
	     * returns to pbf_copy_depth after all children are processed).
	     */
	    {
		pin_body_exec_t *abody = &pip->pin_body;
		if (abody->pbe_depth > 0) {
		    pin_body_frame_t *abfp =
			&abody->pbe_stack[abody->pbe_depth - 1];
		    if (abfp->pbf_mode == PBMODE_APPLY) {
			pin_name_id_t close_id = pin_namepool_atom(
			    pip->pin_tree->pt_workspace, localp, FALSE);
			if (!pin_name_id_is_null(close_id)
				&& pin_name_id_equal(close_id,
						     abfp->pbf_match_name)
				&& pip->pin_depth == abfp->pbf_copy_depth) {
			    pin_body_close_match(parsep, abfp, data, localp);
			    abfp->pbf_mode = PBMODE_EXEC;
			    pin_body_exec_advance(parsep);
			    break;
			}
		    }
		}
	    }
	    pin_insert_close(parsep, data, localp);
	    break;

	case PIN_TYPE_PI:	/* Processing instruction */
	    if (!opt_quiet)
		psu_log("pi [%s] [%s]", data ?: "", rest ?: "");
	    break;

	case PIN_TYPE_DTD:	/* DTD nonsense */
	    if (!opt_quiet)
		psu_log("dtd [%s] [%s]", data ?: "", rest ?: "");
	    break;

	case PIN_TYPE_COMMENT:	/* Comment */
	    if (!opt_quiet)
		psu_log("comment [%s] [%s]", data ?: "", rest ?: "");
	    break;

	}
    }

    return 0;
}

static const char *pin_type_names[] = {
    "NONE",
    "EOF",
    "SKIP",
    "FAIL",
    "ROOT",
    "TEXT",
    "UNESC",
    "OPEN",
    "CLOSE",
    "EMPTY",
    "PI",
    "DTD",
    "COMMENT",
    "ATSTR",
    "ATTRIB",
    "EOL_ATTRIB",
    "EOL_EMPTY",
    "NS",
    "NSPREF",
    NULL
};

void
pin_node_dump (pin_workspace_t *pwp, pin_node_type_t op,
	      pin_node_t *nodep, pin_node_id_t atom)
{
    if (!pin_node_id_is_null(atom))
	nodep = pin_node_addr(pwp, atom);
    if (nodep == NULL)
	return;

    const char *name = pin_namepool_string(pwp, nodep->pn_name);
    pin_ns_map_t *ns_map = pin_ns_map_addr(pwp, pin_ns_map_id(nodep->pn_ns_map));
    const char *pref = ns_map ?
	pin_namepool_string(pwp, ns_map->pnm_prefix) : NULL;
    const char *uri = ns_map ? pin_namepool_string(pwp, ns_map->pnm_uri) : NULL;
    const char *type = (nodep->pn_type < PSU_NUM_ELTS(pin_type_names) - 1)
	? pin_type_names[nodep->pn_type] : "unknown";
    const char *opname = (op < PSU_NUM_ELTS(pin_type_names) - 1)
	? pin_type_names[op] : "unknown";

    psu_log("%s%s%snode %u [%p]: type %u(%s), name %u [%s], "
	    "depth %u, flags %#x, "
	    "ns-map %u [%s]=[%s], next %u, contents %u",
	    (op > 0) ? "Op: " : "", (op > 0) ? opname : "",
	    (op > 0) ? ", " : "",
	    pa_fixed_atom_of(pin_node_id_atom_of(atom)), nodep,
	    nodep->pn_type, type, pin_name_id_atom_of(nodep->pn_name), name ?: "",
	    nodep->pn_depth, nodep->pn_flags,
	    nodep->pn_ns_map, pref ?: "", uri ?: "",
	    pa_fixed_atom_of(pin_node_id_atom_of(nodep->pn_next)),
	    nodep->pn_contents);
}

static int
pin_parse_dump_cb (pin_parse_t *parsep, pin_node_type_t type,
		  pin_node_id_t node_atom, pin_node_t *nodep,
		  const char *data, void *opaque UNUSED)
{
    pin_workspace_t *pwp = parsep->pp_insert->pin_tree->pt_workspace;
    const char *cp;
    pin_ns_map_t *ns_map;

    pin_node_dump(pwp, type, nodep, node_atom);

    switch (type) {
    case PIN_TYPE_ROOT:
	psu_log("(root)");
	break;

    case PIN_TYPE_ELT:
	psu_log("element: [%s]", data ?: "[error]");
	if (nodep->pn_ns_map != PA_NULL_ATOM) {
	    ns_map = pin_ns_map_addr(pwp, pin_ns_map_id(nodep->pn_ns_map));
	    if (ns_map != NULL) {
		const char *pref = pin_namepool_string(pwp, ns_map->pnm_prefix);
		const char *uri = pin_namepool_string(pwp, ns_map->pnm_uri);

		psu_log("element nsmap: [%s]=[%s]", pref ?: "", uri ?: "");
	    } else {
		psu_log("element nsmap: null");
	    }
	}
	break;

    case PIN_TYPE_TEXT:
	psu_log("text: [%s]", data ?: "[error]");
	break;

    case PIN_TYPE_UNESC:		/* Unescaped/cdata */
	psu_log("cdata: [%s]", data ?: "[error]");
	break;

    case PIN_TYPE_ATTRIB:
	cp = pin_parse_namepool_string(parsep, nodep->pn_name);
	psu_log("attrib: [%s=\"%s\"]", cp, data);
	break;

    case PIN_TYPE_NS:
	ns_map = pin_ns_map_addr(pwp, pin_node_ns_contents(nodep));
	if (ns_map != NULL) {
	    const char *pref = pin_namepool_string(pwp, ns_map->pnm_prefix);
	    const char *uri = pin_namepool_string(pwp, ns_map->pnm_uri);

	    psu_log("namespace: [%s]=[%s]", pref ?: "", uri ?: "");
	} else {
	    psu_log("namespace: null");
	}
	break;

    case PIN_TYPE_ATSTR:
	psu_log("atrstr: [%s]", data ?: "[error]");
	break;

    case PIN_TYPE_EOL_ATTRIB:
	psu_log("eol-attrib: %p", nodep);
	break;

    case PIN_TYPE_EOL_EMPTY:
	psu_log("eol-empty: %p", nodep);
	break;

    case PIN_TYPE_CLOSE:
	psu_log("close: [%s]", data ?: "[error]");
	break;
    }

    return 0;
}

void
pin_parse_dump (pin_parse_t *parsep)
{
    pin_parse_emit(parsep, pin_parse_dump_cb, NULL);
}

uint32_t
pin_parse_store_high_water (pin_parse_t *parsep)
{
    return parsep->pp_insert->pin_live_max;
}

uint32_t
pin_parse_frag_high_water (pin_parse_t *parsep)
{
    return parsep->pp_exec.pes_frag_max;
}

static int
pin_is_ws_only (const char *data, size_t len)
{
    for (size_t i = 0; i < len; i++)
	if (!isspace((unsigned char) data[i]))
	    return 0;
    return 1;
}

/*
 * Turn the events of a store walk (pin_parse_emit) into calls on an
 * output writer.  The walk's EOL_EMPTY needs no call: a close with no
 * end_attribs before it is an empty element.
 */
typedef struct pin_parse_emit_sink_s {
    pin_output_writer_t *pes_writer; /* Where the events go */
    pin_workspace_t *pes_workspace; /* For names and namespaces */
} pin_parse_emit_sink_t;

static void
pin_parse_emit_ns_names (pin_workspace_t *pwp, pin_node_t *nodep,
			 const char **prefixp, const char **urip)
{
    *prefixp = *urip = NULL;

    if (nodep == NULL || nodep->pn_ns_map == PA_NULL_ATOM)
	return;

    pin_ns_map_t *ns_map = pin_ns_map_addr(pwp,
					   pin_ns_map_id(nodep->pn_ns_map));
    if (ns_map == NULL)
	return;

    *prefixp = pin_namepool_string(pwp, ns_map->pnm_prefix);
    *urip = pin_namepool_string(pwp, ns_map->pnm_uri);
}

static int
pin_parse_emit_sink_cb (pin_parse_t *parsep UNUSED, pin_node_type_t type,
			pin_node_id_t node_atom UNUSED, pin_node_t *nodep,
			const char *data, void *opaque)
{
    pin_parse_emit_sink_t *pesp = opaque;
    pin_output_writer_t *wrp = pesp->pes_writer;
    pin_workspace_t *pwp = pesp->pes_workspace;
    const char *prefix, *uri;
    pin_ns_map_t *ns_map;

    switch (type) {
    case PIN_TYPE_ROOT:
	return pin_output_start(wrp);

    case PIN_TYPE_OPEN:
	pin_parse_emit_ns_names(pwp, nodep, &prefix, &uri);
	return pin_output_open(wrp, prefix, uri, data);

    case PIN_TYPE_EOL_ATTRIB:
	return pin_output_end_attribs(wrp);

    case PIN_TYPE_EOL_EMPTY:
	return 0;

    case PIN_TYPE_CLOSE:
	return pin_output_close(wrp);

    case PIN_TYPE_COMMENT:
	return pin_output_comment(wrp, data);

    case PIN_TYPE_PI: {
	/* The store holds a PI as "target\ncontent" */
	const char *nl = data ? strchr(data, '\n') : NULL;
	if (nl == NULL)
	    return pin_output_pi(wrp, data, NULL);

	char *target = strndup(data, nl - data);
	if (target == NULL)
	    return -1;

	int rc = pin_output_pi(wrp, target, nl + 1);
	free(target);
	return rc;
    }

    case PIN_TYPE_TEXT:
	return pin_output_text(wrp, data, data ? strlen(data) : 0, 0);

    case PIN_TYPE_UNESC:
	return pin_output_text(wrp, data, data ? strlen(data) : 0,
			       PIN_OUTPUT_TEXT_UNESC);

    case PIN_TYPE_ATSTR:
	return pin_output_attrib_raw(wrp, data);

    case PIN_TYPE_ATTRIB:
	pin_parse_emit_ns_names(pwp, nodep, &prefix, &uri);
	return pin_output_attrib(wrp, prefix, uri,
				 pin_namepool_string(pwp, nodep->pn_name),
				 data);

    case PIN_TYPE_NS:
	ns_map = pin_ns_map_addr(pwp, pin_node_ns_contents(nodep));
	if (ns_map == NULL)
	    return 0;

	return pin_output_ns(wrp, pin_namepool_string(pwp, ns_map->pnm_prefix),
			     pin_namepool_string(pwp, ns_map->pnm_uri));

    case PIN_TYPE_EOF:
	return pin_output_finish(wrp);
    }

    return 0;
}

/*
 * Walk the store into a sink.
 */
void
pin_parse_emit_sink (pin_parse_t *parsep, const pin_output_t *sinkp)
{
    pin_output_writer_t writer;
    pin_parse_emit_sink_t pes = {
	.pes_writer = &writer,
	.pes_workspace = parsep->pp_insert->pin_tree->pt_workspace,
    };

    pin_output_writer_init(&writer, sinkp);
    pin_parse_emit(parsep, pin_parse_emit_sink_cb, &pes);
    pin_output_writer_cleanup(&writer);
}

/*
 * XML sink options from the rulebook's output settings
 */
static void
pin_parse_xml_opts (pin_parse_t *parsep, pin_output_xml_opts_t *optsp)
{
    bzero(optsp, sizeof(*optsp));
    optsp->poxo_indent = 3;
    optsp->poxo_debug = pin_parse_flags_isset(parsep, PIN_PF_DEBUG);

    pin_rulebook_t *rb = parsep->pp_rulebook;
    if (rb) {
	pin_output_settings_t *op = &rb->prb_output;

	if (op->pos_omit_xml_decl_set && !op->pos_omit_xml_decl) {
	    const char *enc = NULL;
	    if (!pin_name_id_is_null(op->pos_encoding))
		enc = pin_namepool_string(rb->prb_workspace, op->pos_encoding);
	    optsp->poxo_encoding = enc ? enc : "UTF-8";
	}

	if (op->pos_indent_set && !op->pos_indent)
	    optsp->poxo_indent = 0;
    }
}

/*
 * Dump the store as XML, using the rulebook's output settings.
 */
void
pin_parse_emit_xml (pin_parse_t *parsep, FILE *out)
{
    pin_output_xml_opts_t opts;
    pin_parse_xml_opts(parsep, &opts);

    pin_output_t sink;
    if (pin_output_xml_init(&sink, out, &opts) < 0)
	return;

    pin_parse_emit_sink(parsep, &sink);
    pin_output_free(&sink);
}

/*
 * Attach a sink.  The first one sets up the result (a fan-out of all
 * attached sinks) as the bottom of the destination stack, and marks
 * the root frame so its content goes to the output.
 */
int
pin_parse_add_output (pin_parse_t *parsep, const pin_output_funcs_t *funcs,
		      void *opaque)
{
    if (parsep->pp_output_state != PIN_OUTPUT_STATE_NONE)
	return -1;		/* Too late; output has started */

    if (parsep->pp_result == NULL) {
	pin_output_t *resultp = calloc(1, sizeof(*resultp));
	pin_output_stack_t *destp = calloc(1, sizeof(*destp));
	if (resultp == NULL || destp == NULL
		|| pin_output_fanout_init(resultp) < 0) {
	    free(resultp);
	    free(destp);
	    return -1;
	}

	pin_output_stack_init(destp);
	if (pin_output_stack_push(destp, resultp) == NULL) {
	    pin_output_free(resultp);
	    free(resultp);
	    free(destp);
	    return -1;
	}

	parsep->pp_result = resultp;
	parsep->pp_dests = destp;
	parsep->pp_insert->pin_stack[0].ps_emit = PSE_CONTENT;
    }

    pin_output_t sink = { .po_funcs = funcs, .po_opaque = opaque };
    return pin_output_fanout_add(parsep->pp_result, &sink);
}

int
pin_parse_add_output_xml (pin_parse_t *parsep, FILE *out)
{
    pin_output_xml_opts_t opts;
    pin_parse_xml_opts(parsep, &opts);

    pin_output_t sink;
    if (pin_output_xml_init(&sink, out, &opts) < 0)
	return -1;

    if (pin_parse_add_output(parsep, sink.po_funcs, sink.po_opaque) < 0) {
	pin_output_free(&sink);
	return -1;
    }

    return 0;
}

static void
pin_parse_output_finish (pin_parse_t *parsep)
{
    if (parsep->pp_output_state != PIN_OUTPUT_STATE_STARTED)
	return;

    parsep->pp_output_state = PIN_OUTPUT_STATE_DONE;
    pin_output_finish(pin_output_stack_top(parsep->pp_dests));
}

pin_node_id_t
pin_parse_build_push (pin_parse_t *parsep, pin_node_id_t root)
{
    pin_workspace_t *pwp = pin_parse_workspace(parsep);

    if (parsep->pp_builds == NULL) {
	parsep->pp_builds = calloc(1, sizeof(*parsep->pp_builds));
	if (parsep->pp_builds == NULL)
	    return pin_node_id_null_atom();
	pin_output_stack_init(parsep->pp_builds);
    }

    pin_boolean_t made = FALSE;
    if (pin_node_id_is_null(root)) {
	root = pin_output_store_root(pwp);
	if (pin_node_id_is_null(root))
	    return root;
	made = TRUE;
    }

    pin_output_t sink;
    if (pin_output_store_init(&sink, pwp, root) < 0) {
	if (made)
	    pin_output_store_free_root(pwp, root);
	return pin_node_id_null_atom();
    }

    pin_output_writer_t *wrp = pin_output_stack_push(parsep->pp_builds, &sink);
    if (wrp == NULL) {
	pin_output_free(&sink);
	if (made)
	    pin_output_store_free_root(pwp, root);
	return pin_node_id_null_atom();
    }

    pin_output_start(wrp);
    return root;
}

pin_node_id_t
pin_parse_build_pop (pin_parse_t *parsep)
{
    if (!pin_parse_building(parsep))
	return pin_node_id_null_atom();

    pin_output_writer_t *wrp = pin_output_stack_top(parsep->pp_builds);
    pin_output_t sink = wrp->pw_sink;
    pin_node_id_t root = pin_output_store_root_of(&sink);

    pin_output_finish(wrp);
    pin_output_stack_pop(parsep->pp_builds);
    pin_output_free(&sink);

    return root;
}

/*
 * The writer that content in frame "psp" goes to, or NULL if it
 * doesn't go to the output (no sink attached, or the frame is
 * retained input or discarded).  While a fragment is being built,
 * everything goes to it.
 */
static pin_output_writer_t *
pin_parse_emit_writer (pin_parse_t *parsep, pin_istack_t *psp)
{
    if (pin_parse_building(parsep))
	return pin_output_stack_top(parsep->pp_builds);

    if (parsep->pp_dests == NULL || !(psp->ps_emit & PSE_CONTENT))
	return NULL;

    return pin_output_stack_top(parsep->pp_dests);
}

/*
 * Send the element just opened to the output "wrp".  Its attributes
 * and namespaces were inserted with it, so they are its first
 * children.
 */
static void
pin_insert_emit_open (pin_parse_t *parsep, pin_output_writer_t *wrp,
		      pin_node_t *nodep)
{
    pin_insert_t *pip = parsep->pp_insert;
    pin_workspace_t *pwp = pip->pin_tree->pt_workspace;
    pin_parse_emit_sink_t pes = {
	.pes_writer = wrp,
	.pes_workspace = pwp,
    };

    pin_parse_emit_sink_cb(parsep, PIN_TYPE_ELT, pin_node_id_null_atom(),
			   nodep, pin_namepool_string(pwp, nodep->pn_name),
			   &pes);

    pin_node_id_t cid = pin_node_child(nodep);
    while (!pin_node_id_is_null(cid)) {
	pin_node_t *childp = pin_node_addr(pwp, cid);
	if (childp == NULL || childp->pn_depth <= nodep->pn_depth
		|| !pin_parse_is_attrib(childp->pn_type))
	    break;

	const char *cp = NULL;
	if (childp->pn_type != PIN_TYPE_NS)
	    cp = pa_arb_atom_addr(pwp->pw_textpool,
				  pa_arb_atom(childp->pn_contents));

	pin_parse_emit_sink_cb(parsep, childp->pn_type, cid, childp, cp, &pes);
	cid = childp->pn_next;
    }
}

/*
 * Text (or a comment or PI, in the store's "target\ncontent" form)
 * goes to the output if the innermost element's content does.  "data"
 * is NUL-terminated.
 */
static void
pin_insert_emit_text (pin_parse_t *parsep, const char *data, size_t len,
		      pin_node_type_t type)
{
    pin_output_writer_t *wrp = pin_parse_emit_writer(parsep,
				    pin_insert_top_frame(parsep->pp_insert));
    if (wrp == NULL)
	return;

    switch (type) {
    case PIN_TYPE_TEXT:
	pin_output_text(wrp, data, len, 0);
	break;

    case PIN_TYPE_UNESC:
	pin_output_text(wrp, data, len, PIN_OUTPUT_TEXT_UNESC);
	break;

    case PIN_TYPE_COMMENT:
    case PIN_TYPE_PI: {
	pin_parse_emit_sink_t pes = {
	    .pes_writer = wrp,
	    .pes_workspace = parsep->pp_insert->pin_tree->pt_workspace,
	};
	pin_parse_emit_sink_cb(parsep, type, pin_node_id_null_atom(), NULL,
			       data, &pes);
	break;
    }

    default:
	break;
    }
}

/*
 * An attribute added to the innermost element after it was opened.
 */
static void
pin_insert_emit_attrib (pin_parse_t *parsep, const char *prefix,
			const char *uri, const char *name, const char *value)
{
    pin_istack_t *psp = pin_insert_top_frame(parsep->pp_insert);

    if (!(psp->ps_emit & PSE_OPEN))
	return;

    pin_output_writer_t *wrp = pin_parse_emit_writer(parsep, psp);
    if (wrp)
	pin_output_attrib(wrp, prefix, uri, name, value);
}

static void
pin_insert_emit_close (pin_parse_t *parsep)
{
    if (pin_parse_building(parsep))
	pin_output_close(pin_output_stack_top(parsep->pp_builds));
    else if (parsep->pp_dests)
	pin_output_close(pin_output_stack_top(parsep->pp_dests));
}

void
pin_parse_emit (pin_parse_t *parsep, pin_parse_emit_fn func, void *opaque)
{
    pin_insert_t *pip = parsep->pp_insert;
    pin_tree_t *ptp = pip->pin_tree;
    pin_workspace_t *pwp = ptp->pt_workspace;
    const char *cp;
    pin_node_id_t node_atom = ptp->pt_root;
    pin_node_id_t next_node_atom;
    pin_node_t *nodep;
    pin_depth_t last_depth = 0;
    unsigned need_eol_attrib = FALSE;

    while (!pin_node_id_is_null(node_atom)) {
	nodep = pin_node_addr(pwp, node_atom);
	if (nodep == NULL) {
	    psu_log("pin_parse_emit sees a null atom!");
	    break;
	}

	/* If this is the first non-attrib, let the emitter know */
	if (need_eol_attrib && !pin_parse_is_attrib(nodep->pn_type)) {
	    if (last_depth && last_depth > nodep->pn_depth) {
		func(parsep, PIN_TYPE_EOL_EMPTY, node_atom, nodep,
		     NULL, opaque);
	    } else {
		func(parsep, PIN_TYPE_EOL_ATTRIB, node_atom, nodep,
		     NULL, opaque);
	    }

	    /* Clear the need flag in case we hit the "if" below */
	    need_eol_attrib = FALSE;
	}

	/* We're looking at the first step out of layer of hierarchy */
	if (last_depth && last_depth > nodep->pn_depth) {
	    cp = pin_namepool_string(pwp, nodep->pn_name);
	    func(parsep, PIN_TYPE_CLOSE, node_atom, nodep, cp, opaque);
	    node_atom = nodep->pn_next;
	    last_depth = nodep->pn_depth;
	    continue;
	}

	need_eol_attrib = FALSE; /* Don't need it (yet) */

	if (nodep->pn_type == PIN_TYPE_ROOT) {
	    next_node_atom = (nodep->pn_contents != PA_NULL_ATOM)
		? pin_node_id(nodep->pn_contents) : nodep->pn_next;
	    func(parsep, nodep->pn_type, node_atom, nodep, NULL, opaque);

	} else if (nodep->pn_type == PIN_TYPE_ELT) {
	    cp = pin_namepool_string(pwp, nodep->pn_name);
	    func(parsep, nodep->pn_type, node_atom, nodep, cp, opaque);

	    /*
	     * If an ELT's contents are NULL, then this is an empty ELT.
	     * Otherwise we follow them to visit the children.  We have
	     * to handle this case explicitly, since there's not depth
	     * change to trigger the normal EMPTY logic above.
	     */
	    if (nodep->pn_contents == PA_NULL_ATOM) {
		next_node_atom = nodep->pn_next;
		func(parsep, PIN_TYPE_EOL_EMPTY, node_atom, nodep,
		     NULL, opaque);
		func(parsep, PIN_TYPE_CLOSE, node_atom, nodep, NULL, opaque);
	    } else {
		need_eol_attrib = TRUE;
		next_node_atom = pin_node_id(nodep->pn_contents);
	    }

	} else if (nodep->pn_type == PIN_TYPE_TEXT
		   || nodep->pn_type == PIN_TYPE_UNESC) {
	    cp = pin_textpool_string(pwp, nodep->pn_contents);
	    next_node_atom = nodep->pn_next;
	    func(parsep, nodep->pn_type, node_atom, nodep, cp, opaque);

	} else if (nodep->pn_type == PIN_TYPE_COMMENT
		   || nodep->pn_type == PIN_TYPE_PI) {
	    cp = pin_textpool_string(pwp, nodep->pn_contents);
	    next_node_atom = nodep->pn_next;
	    func(parsep, nodep->pn_type, node_atom, nodep, cp, opaque);

	} else if (nodep->pn_type == PIN_TYPE_ATSTR) {
	    cp = pa_arb_atom_addr(pwp->pw_textpool,
				  pa_arb_atom(nodep->pn_contents));
	    next_node_atom = nodep->pn_next;
	    func(parsep, nodep->pn_type, node_atom, nodep, cp, opaque);
	    need_eol_attrib = TRUE;

	} else if (nodep->pn_type == PIN_TYPE_ATTRIB) {
	    cp = pa_arb_atom_addr(pwp->pw_textpool,
				  pa_arb_atom(nodep->pn_contents));
	    next_node_atom = nodep->pn_next;
	    func(parsep, nodep->pn_type, node_atom, nodep, cp, opaque);
	    need_eol_attrib = TRUE;

	} else if (nodep->pn_type == PIN_TYPE_NS) {
	    next_node_atom = nodep->pn_next;
	    func(parsep, nodep->pn_type, node_atom, nodep, NULL, opaque);
	    need_eol_attrib = TRUE;

	} else {
	    psu_log("unhandled node: %u", nodep->pn_type);
	    next_node_atom = pin_node_id_null_atom();
	}

	node_atom = next_node_atom;
	last_depth = nodep->pn_depth;
    }

    func(parsep, PIN_TYPE_EOF, pin_node_id_null_atom(), NULL, NULL, opaque);
}

#if 0
typedef struct pin_parse_as_source_s {
    pin_node_type_t pps_type;	/* Current type (PIN_TYPE_*) */
    pa_atom_t pps_atom;		/* Current atom number */
    pa_atom_t pps_next_atom;	/* Next atom number */
    pin_node_t *pps_nodep;	/* Current node */
    const char *pps_string;	/* String value */
    pin_depth_t pps_last_depth;	/* Previous depth */
} pin_parse_as_source_t;

{
    pin_parse_as_source_t data;

    for (type = pin_parse_as_source(parsep, pwp, PIN_TYPE_INIT, &data);
	 type != PIN_TYPE_EOF;
	 type = pin_parse_as_source(parsep, pwp, type, &data)) {
	continue;
    }
}

pin_node_type_t
pin_parse_as_source (pin_parse_t *parsep, pin_workspace_t *pwp,
		    pin_node_type_t type, pin_parse_as_source_t *datap)
{
    if (type == PIN_TYPE_INIT) {
	bzero(datap, sizeof(*datap));
	datap->pps_atom = parsep->pp_insert->pin_tree->pt_root;
    }
    
    pa_atom_t node_atom = *datap->pps_atom;

    while (node_atom != PA_NULL_ATOM) {
	nodep = pin_node_addr(pwp, node_atom);
	if (nodep == NULL) {
	    psu_log("pin_parse_emit sees a null atom!");
	    break;
	}

	/* We're looking at the first step out of layer of hierarchy */
	if (last_depth && last_depth > nodep->pn_depth) {
	    cp = pin_namepool_string(pwp, nodep->pn_name);
	    func(parsep, PIN_TYPE_CLOSE, node_atom, nodep, cp, opaque);
	    node_atom = nodep->pn_next;
	    last_depth = nodep->pn_depth;
	    continue;
	}

	need_eol_attrib = FALSE; /* Don't need it (yet) */

	if (nodep->pn_type == PIN_TYPE_ROOT) {
	    next_node_atom = nodep->pn_contents ?: nodep->pn_next;
	    func(parsep, nodep->pn_type, node_atom, nodep, NULL, opaque);

	} else if (nodep->pn_type == PIN_TYPE_ELT) {
	    cp = pin_namepool_string(pwp, nodep->pn_name);
	    func(parsep, nodep->pn_type, node_atom, nodep, cp, opaque);

	    /*
	     * If an ELT's contents are NULL, then this is an empty ELT.
	     * Otherwise we follow them to visit the children.  We have
	     * to handle this case explicitly, since there's not depth
	     * change to trigger the normal EMPTY logic above.
	     */
	    if (nodep->pn_contents == PA_NULL_ATOM) {
		next_node_atom = nodep->pn_next;
		func(parsep, PIN_TYPE_EOL_EMPTY, node_atom, nodep,
		     NULL, opaque);
		func(parsep, PIN_TYPE_CLOSE, node_atom, nodep, NULL, opaque);
	    } else {
		need_eol_attrib = TRUE;
		next_node_atom = nodep->pn_contents;
	    }

	} else if (nodep->pn_type == PIN_TYPE_TEXT
		   || nodep->pn_type == PIN_TYPE_UNESC) {
	    cp = pin_textpool_string(pwp, nodep->pn_contents);
	    next_node_atom = nodep->pn_next;
	    func(parsep, nodep->pn_type, node_atom, nodep, cp, opaque);

	} else if (nodep->pn_type == PIN_TYPE_ATSTR) {
	    cp = pa_arb_atom_addr(pwp->pw_textpool, pa_arb_atom(nodep->pn_contents));
	    next_node_atom = nodep->pn_next;
	    func(parsep, nodep->pn_type, node_atom, nodep, cp, opaque);
	    need_eol_attrib = TRUE;

	} else if (nodep->pn_type == PIN_TYPE_ATTRIB) {
	    cp = pa_arb_atom_addr(pwp->pw_textpool, pa_arb_atom(nodep->pn_contents));
	    next_node_atom = nodep->pn_next;
	    func(parsep, nodep->pn_type, node_atom, nodep, cp, opaque);
	    need_eol_attrib = TRUE;

	} else if (nodep->pn_type == PIN_TYPE_NS) {
	    next_node_atom = nodep->pn_next;
	    func(parsep, nodep->pn_type, node_atom, nodep, NULL, opaque);
	    need_eol_attrib = TRUE;

	} else {
	    psu_log("unhandled node: %u", nodep->pn_type);
	    next_node_atom = PA_NULL_ATOM;
	}

	node_atom = next_node_atom;
	last_depth = nodep->pn_depth;
    }

    func(parsep, PIN_TYPE_EOF, PA_NULL_ATOM, NULL, NULL, opaque);
}
#endif

void
pin_parse_set_rulebook (pin_parse_t *parsep, pin_rulebook_t *rulebook)
{
    parsep->pp_rulebook = rulebook;

    /* func:function bodies run in this parser, from any of its filters */
    if (rulebook) {
	if (rulebook->prb_eval_xfp)
	    pin_filter_set_parse(rulebook->prb_eval_xfp, parsep);
	for (uint32_t i = 0; i < rulebook->prb_mode_filters_len; i++)
	    pin_filter_set_parse(rulebook->prb_mode_filters[i].pmf_xfp,
				 parsep);
    }

    pin_insert_t *pip = parsep->pp_insert;
    pip->pin_stack[pip->pin_depth].ps_statep = rulebook
	? pin_rulebook_state(rulebook, pin_rstate_id(PIN_STATE_INITIAL)) : NULL;

    if (rulebook && rulebook->prb_builtin)
	pin_parse_set_default_rule(parsep, PIA_BUILTIN);
}

void
pin_parse_set_default_rule (pin_parse_t *parsep, pin_action_type_t type)
{
    parsep->pp_default_rule.pr_flags = PRF_MATCH_ALL;
    parsep->pp_default_rule.pr_action = type;
}

void
pin_parse_passthru (pin_parse_t *parsep, int enable)
{
    pin_parse_set_default_rule(parsep,
                               enable ? PIA_SAVE : PIA_DISCARD);
}

void
pin_parse_set_filter (pin_parse_t *parsep, xo_filter_t *xfp)
{
    parsep->pp_filter = xfp;
    if (xfp)
	pin_filter_set_parse(xfp, parsep);
}

void
pin_parse_set_mode (pin_parse_t *parsep, const char *mode)
{
    parsep->pp_context.pctx_mode = mode;
}

int
pin_parse_set_param (pin_parse_t *parsep, const char *name, const char *value)
{
    pin_rulebook_t *rb = parsep->pp_rulebook;
    if (rb == NULL) {
	psu_warning(NULL, 0, "pin_parse_set_param: no rulebook attached");
	return -1;
    }

    pin_workspace_t *pwp = rb->prb_workspace;
    pin_name_id_t name_id = pin_namepool_atom(pwp, name, TRUE);

    if (!pin_rulebook_global_defined(rb, name_id)) {
	psu_warning(NULL, 0, "parameter '%s' is not defined in the stylesheet", name);
	return -1;
    }

    pin_name_id_t value_id = pin_namepool_atom(pwp, value, TRUE);
    pin_rulebook_global_add(rb, name_id, value_id, TRUE);
    return 0;
}
