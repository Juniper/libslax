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

#include <libnus/nus_common.h>
#include <libnus/nus_source.h>
#include <libpin/pin_rules.h>
#include <libpin/pin_body.h>
#include <libnus/nus_tree.h>
#include <libnus/nus_workspace.h>
#include <libpin/pin_parse.h>
#include <libpin/pin_exec.h>
#include <libnus/nus_output.h>
#include <libnus/nus_output_store.h>
#include <libnus/nus_output_method.h>
#include <libpin/pin_output_select.h>
#include <libpin/pin_filter.h>
#include <libnus/nus_nav.h>

/* Forward declarations */
static void pin_body_exec_advance(pin_parse_t *parsep);
static void pin_insert_emit_open(pin_parse_t *parsep,
				 struct nus_output_writer_s *wrp,
				 nus_node_t *nodep);
static void pin_insert_emit_text(pin_parse_t *parsep, const char *data,
				 size_t len, nus_node_type_t type,
				 back_data_type_t data_type, unsigned oflags);
static void pin_insert_emit_close(pin_parse_t *parsep);
static void pin_insert_emit_attrib(pin_parse_t *parsep, const char *prefix,
				   const char *uri, const char *name,
				   const char *value);
static void pin_parse_output_finish(pin_parse_t *parsep);
static struct nus_output_writer_s *pin_parse_emit_writer(pin_parse_t *parsep,
							 pin_istack_t *psp);
static int pin_is_ws_only(const char *data, size_t len);
static nus_ns_map_id_t pin_insert_find_ns(pin_parse_t *parsep,
					  struct nus_output_writer_s *wrp,
					  nus_node_t *nodep,
					  const char *prefix);

#include <libxo/xo.h>
#include <libxo/xo_filter.h>
#include <libpin/pin_filter.h>
#include <libpin/pin_alloc.h>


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
	size_t dlen = nus_source_unescape(NULL, vp, vlen);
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
pin_body_eval_if (pin_parse_t *parsep, nus_body_instr_t *instr,
		  pin_body_frame_t *bfp)
{
    pin_rulebook_t *rb = parsep->pp_rulebook;
    if (rb == NULL || instr->nbi_filter_idx >= rb->prb_if_filter_count)
	return 0;

    xo_filter_t *xfp = rb->prb_if_filters[instr->nbi_filter_idx];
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
pin_parse_open (pa_mmap_t *pmp, nus_workspace_t *workp, const char *name,
	       const char *input, nus_source_flags_t flags)
{
    nus_source_t *srcp = NULL;
    pin_parse_t *parsep = NULL;
    pin_insert_t *pip = NULL;
    nus_tree_t *ptp = NULL;
    nus_node_t *nodep = NULL;
    char namebuf[PA_MMAP_HEADER_NAME_LEN];

    /*
     * needs to be broken out in distinct functions.
     */

    srcp = nus_source_open(input, flags);
    if (srcp == NULL)
	goto fail;	/* nus_source_open already reported the error */

    /* The nus_tree_t is the tree we'll be inserting into */
    ptp = pin_calloc(1, sizeof(*ptp));
    if (ptp == NULL) {
	psu_error(input, 0, "out of memory (nus_tree_t)");
	goto fail;
    }

    ptp->nt_infop = pa_mmap_header(pmp, nus_mk_name(namebuf, name, "tree"),
				   PA_TYPE_TREE, 0, sizeof(*ptp->nt_infop));
    ptp->nt_max_depth = 0;
    ptp->nt_workspace = workp;

    /* The pin_insert_t is the point in the tree at which we are inserting */
    pip = pin_calloc(1, sizeof(*pip));
    if (pip == NULL) {
	psu_error(input, 0, "out of memory (pin_insert_t)");
	goto fail;
    }
    pip->pin_tree = ptp;
    pip->pin_depth = 0;
    pip->pin_relation = PIR_CHILD;

    /* And finally, fill in the parse structure */
    parsep = pin_calloc(1, sizeof(*parsep));
    if (parsep == NULL) {
	psu_error(input, 0, "out of memory (pin_parse_t)");
	goto fail;
    }
    parsep->pp_srcp = srcp;
    parsep->pp_insert = pip;

    /* A miss only costs document() its base, which falls back */
    if (input && strcmp(input, "-") != 0)
	parsep->pp_input_url = pin_strdup(input);

    /* Fill in the default default rule */
    parsep->pp_default_rule.nr_flags = PRF_MATCH_ALL;
    parsep->pp_default_rule.nr_action = PIA_SAVE;

    nus_node_id_t node_atom;
    nodep = nus_node_alloc(workp, &node_atom);
    if (nodep == NULL) {
	psu_error(input, 0, "node pool exhausted");
	goto fail;
    }
    pip->pin_live = 1;
    pip->pin_live_max = 1;
    nodep->nn_type = NUS_TYPE_ROOT;
    nodep->nn_depth = 0;
    nodep->nn_flags = 0;
    nodep->nn_ns_map = PA_NULL_ATOM;
    nodep->nn_name = nus_name_id_null_atom();
    nodep->nn_parent = nus_node_id_null_atom();
    nodep->nn_next = nus_node_id_null_atom();
    nodep->nn_contents = PA_NULL_ATOM;

    ptp->nt_root = node_atom;
    pip->pin_stack[pip->pin_depth].ps_atom = node_atom;
    pip->pin_stack[pip->pin_depth].ps_node = nodep;

    return parsep;

 fail:
    if (pip)
	xo_free(pip);
    if (ptp)
	xo_free(ptp);
    if (parsep)
	xo_free(parsep);
    if (srcp)
	nus_source_destroy(srcp);
    return NULL;
}

static inline nus_boolean_t
pin_parse_building (pin_parse_t *parsep)
{
    return (parsep->pp_builds && parsep->pp_builds->nos_depth > 0);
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
	while (parsep->pp_builds->nos_depth > 0)
	    pin_parse_sink_pop(parsep);
	nus_output_stack_cleanup(parsep->pp_builds);
	xo_free(parsep->pp_builds);
	parsep->pp_builds = NULL;
    }
    if (parsep->pp_dests) {
	nus_output_stack_cleanup(parsep->pp_dests);
	xo_free(parsep->pp_dests);
	parsep->pp_dests = NULL;
    }
    if (parsep->pp_result) {
	nus_output_free(parsep->pp_result);
	xo_free(parsep->pp_result);
	parsep->pp_result = NULL;
    }

    pin_exec_docs_free(&parsep->pp_exec, pin_parse_workspace(parsep));
    pin_exec_state_cleanup(&parsep->pp_exec);
    nus_source_destroy(parsep->pp_srcp);
    xo_free(parsep->pp_input_url);
    parsep->pp_input_url = NULL;
    if (parsep->pp_ws_pending) {
	xo_free(parsep->pp_ws_pending);
	parsep->pp_ws_pending = NULL;
    }
    if (parsep->pp_strip_stack) {
	xo_free(parsep->pp_strip_stack);
	parsep->pp_strip_stack = NULL;
    }
    xo_free(parsep->pp_dns_stack);
    parsep->pp_dns_stack = NULL;

    xo_free(parsep->pp_cap_data);
    parsep->pp_cap_data = NULL;

    pin_insert_t *pip = parsep->pp_insert;
    if (pip) {
	/* A parse that stops early can leave body frames on the stack */
	pin_body_exec_t *body = &pip->pin_body;
	for (int i = 0; i < body->pbe_depth; i++)
	    pin_body_frame_cleanup(&body->pbe_stack[i]);
	xo_free(body->pbe_stack);

	xo_free(pip->pin_tree);
	xo_free(pip);
    }
    xo_free(parsep);
}

nus_name_id_t
pin_parse_namepool_atom (pin_parse_t *parsep, const char *name)
{
    return nus_namepool_atom(pin_parse_workspace(parsep), name, TRUE);
}

const char *
pin_parse_namepool_string (pin_parse_t *parsep, nus_name_id_t name_id)
{
    return nus_namepool_string(pin_parse_workspace(parsep), name_id);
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
pin_insert_node_free (pin_insert_t *pip, nus_node_id_t node_atom)
{
    nus_node_free(pip->pin_tree->nt_workspace, node_atom);
    pip->pin_live -= 1;
}

static void
pin_insert_push (pin_insert_t *pip, nus_node_id_t atom, nus_node_t *nodep)
{
    pin_istack_t *parent = &pip->pin_stack[pip->pin_depth];
    nus_rstate_t *statep = parent->ps_statep;
    int parent_retain = parent->ps_context_retain;
    nus_boolean_t parent_hold = parent->ps_hold;
    nus_boolean_t parent_scratch = parent->ps_scratch;
    uint8_t parent_read = parent->ps_stream_read;

    pip->pin_depth += 1;
    pin_istack_t *frame = &pip->pin_stack[pip->pin_depth];
    frame->ps_atom = atom;
    frame->ps_node = nodep;
    frame->ps_statep = statep;
    frame->ps_action = PIA_NONE;
    frame->ps_old_name = nus_name_id_null_atom();
    frame->ps_context_retain = parent_retain;
    frame->ps_emit = 0;
    frame->ps_prev_atom = pip->pin_prev_atom;
    frame->ps_prev_node = pip->pin_prev_node;
    frame->ps_hold = parent_hold;
    frame->ps_keep_below = FALSE;
    frame->ps_scratch = parent_scratch;
    frame->ps_sib_defer = FALSE;
    frame->ps_sib_emit = 0;
    frame->ps_sib_first = nus_node_id_null_atom();
    frame->ps_stream_read = parent_read;
    frame->ps_misc = PIN_MISC_NONE;
    frame->ps_misc_here = FALSE;
    frame->ps_late_keep = PIN_LATE_NONE;
    frame->ps_late_node = 0;
    frame->ps_late_defer = FALSE;
    frame->ps_late_hold = FALSE;
    frame->ps_late_first = nus_node_id_null_atom();
    frame->ps_late_prev = nus_node_id_null_atom();
}

/*
 * Report an element in the late globals' input set that opens after
 * they were built.  With prb_globals_once, the input set's steps above
 * the last occur once; this one is a second, so the globals' values
 * would be wrong.
 */
static void
pin_insert_late_again (pin_parse_t *parsep, nus_name_id_t name_id)
{
    const char *name = pin_parse_namepool_string(parsep, name_id);

    fflush(stdout);
    psu_complain(NULL, 0, 0, PSU_COMPLAIN_FATAL, NULL,
                 "--globals-once: element '%s' opens after the globals"
                 " that read it were built", name ? name : "");
    exit(1);
}

/*
 * Return the place in the late globals' input set (a ps_late_keep
 * value) of a child named 'name_id' of an element whose place is
 * 'parent'
 */
static uint32_t
pin_parse_late_child (pin_rulebook_t *rb, uint32_t parent,
                      nus_name_id_t name_id)
{
    if (parent == PIN_LATE_ALL)
        return PIN_LATE_ALL;

    if (parent == PIN_LATE_NONE || rb == NULL
            || parent >= rb->prb_keep_count)
        return PIN_LATE_NONE;

    for (uint32_t idx = rb->prb_keeps[parent].pk_child; idx;
            idx = rb->prb_keeps[idx].pk_next) {
        pin_keep_t *pkp = &rb->prb_keeps[idx];
        if (pkp->pk_wild || nus_name_id_equal(pkp->pk_name, name_id)) {
            /* A last step's node is a global's value, read whole */
            return (pkp->pk_all || pkp->pk_child == 0) ? PIN_LATE_ALL : idx;
        }
    }

    return PIN_LATE_NONE;
}

/*
 * Return the node in the late globals' input set of a child named
 * 'name_id' of the set's node 'parent', or 0 if it isn't in the set
 */
static uint32_t
pin_parse_late_node (pin_rulebook_t *rb, uint32_t parent,
                     nus_name_id_t name_id)
{
    if (parent == PIN_LATE_NONE || parent == PIN_LATE_ALL || rb == NULL
            || parent >= rb->prb_keep_count)
        return 0;

    for (uint32_t idx = rb->prb_keeps[parent].pk_child; idx;
            idx = rb->prb_keeps[idx].pk_next) {
        pin_keep_t *pkp = &rb->prb_keeps[idx];
        if (pkp->pk_wild || nus_name_id_equal(pkp->pk_name, name_id))
            return idx;
    }

    return 0;
}

/* The groups whose input set holds node 'node' (prb_late_in) */
static uint32_t
pin_parse_late_in (pin_rulebook_t *rb, uint32_t node)
{
    return (node && node < rb->prb_late_mask_count)
        ? rb->prb_late_in[node] : 0;
}

/* The groups whose K is at or below node 'node' (prb_late_spine) */
static uint32_t
pin_parse_late_spine (pin_rulebook_t *rb, uint32_t node)
{
    return (node && node < rb->prb_late_mask_count)
        ? rb->prb_late_spine[node] : 0;
}

/* The groups of kind 'kind' */
static uint32_t
pin_parse_late_kinds (pin_rulebook_t *rb, unsigned kind)
{
    uint32_t mask = 0;

    for (uint32_t g = 0; g < rb->prb_late_group_count; g++) {
        if (rb->prb_late_groups[g].plg_kind == kind)
            mask |= 1u << g;
    }

    return mask;
}

/*
 * Return those of the groups 'mask' that templates must wait for:
 * built when an element closes (CLOSE or FIRST), and not built yet
 */
static uint32_t
pin_parse_late_waiting (pin_parse_t *parsep, uint32_t mask)
{
    pin_rulebook_t *rb = parsep->pp_rulebook;

    mask &= ~parsep->pp_late_built;
    if (rb == NULL || !parsep->pp_late_bound || mask == 0)
        return 0;

    return mask & (pin_parse_late_kinds(rb, PIN_GLATE_CLOSE)
                   | pin_parse_late_kinds(rb, PIN_GLATE_FIRST));
}

/*
 * Place the input element just pushed, named 'name_id', in the late
 * globals' input set, below its parent's place.  Return TRUE if it is
 * in the set.  Once all the groups whose set holds it are built, it
 * isn't read; if one of those is not first-only, it's a second
 * element where one was expected (pin_insert_late_again).
 */
static nus_boolean_t
pin_insert_late_open (pin_parse_t *parsep, nus_name_id_t name_id)
{
    pin_rulebook_t *rb = parsep->pp_rulebook;
    pin_insert_t *pip = parsep->pp_insert;
    pin_istack_t *psp = pin_insert_input_frame(pip);
    pin_istack_t *parentp = &pip->pin_stack[pip->pin_depth - 1];
    uint32_t parent = parentp->ps_late_keep;

    psp->ps_late_keep = pin_parse_late_child(rb, parent, name_id);
    if (psp->ps_late_keep == PIN_LATE_NONE) {
        psp->ps_late_node = 0;
        return FALSE;
    }

    psp->ps_late_node = (parent == PIN_LATE_ALL) ? parentp->ps_late_node
        : pin_parse_late_node(rb, parent, name_id);

    uint32_t in = pin_parse_late_in(rb, psp->ps_late_node);
    uint32_t built = in & parsep->pp_late_built;
    if (built == 0)
        return TRUE;

    /* A later match of a first-only path isn't read */
    if (built & ~pin_parse_late_kinds(rb, PIN_GLATE_FIRST))
        pin_insert_late_again(parsep, name_id);

    if (in & ~parsep->pp_late_built)
        return TRUE;

    psp->ps_late_keep = PIN_LATE_NONE;
    psp->ps_late_node = 0;
    return FALSE;
}

/*
 * Build late group 'group', with the document node as its context:
 * its input set is complete.  Then build each join whose groups are
 * all built.  A group is one bit of pp_late_built.
 */
static void
pin_parse_late_build (pin_parse_t *parsep, uint32_t group)
{
    pin_rulebook_t *rb = parsep->pp_rulebook;
    pin_insert_t *pip = parsep->pp_insert;

    parsep->pp_late_built |= 1u << group;
    if (PSU_BIT_TEST(parsep->pp_flags, PIN_PF_DEBUG)) {
        psu_log("pin_parse_late_build: store before the late globals"
                " (group %u)", group);
        pin_parse_dump(parsep);
    }

    pin_exec_run_late(&parsep->pp_exec, parsep,
                      rb->prb_late_groups[group].plg_ops,
                      pip->pin_stack[0].ps_atom);

    /* Joins come after the groups they need, those needing fewer first */
    for (uint32_t g = 0; g < rb->prb_late_group_count; g++) {
        pin_late_group_t *plgp = &rb->prb_late_groups[g];
        if (plgp->plg_kind != PIN_GLATE_NONE
                || (parsep->pp_late_built & (1u << g))
                || (plgp->plg_needs & ~parsep->pp_late_built))
            continue;

        parsep->pp_late_built |= 1u << g;
        pin_exec_run_late(&parsep->pp_exec, parsep, plgp->plg_ops,
                          pip->pin_stack[0].ps_atom);
    }

    /*
     * What's below an open element is kept no longer once its groups
     * are built.  The spine stays, so a second element on it is found
     * (pin_insert_late_open).
     */
    for (nus_depth_t depth = 0; depth <= pip->pin_depth; depth++) {
        pin_istack_t *psp = &pip->pin_stack[depth];
        if (psp->ps_late_keep == PIN_LATE_ALL
                && !(pin_parse_late_in(rb, psp->ps_late_node)
                     & ~parsep->pp_late_built))
            psp->ps_late_keep = PIN_LATE_NONE;
    }
}

/*
 * An element in the input set, at 'level' (the root element is 1),
 * is closing.  A CLOSE group is complete at the close of its K or of
 * an element above K (its spine): with prb_globals_once, no more of
 * its set can follow.  A FIRST group's K is a first-only path's last
 * step, and its first close completes the set; the root's close
 * means there's no match.
 */
static void
pin_parse_late_close (pin_parse_t *parsep, pin_istack_t *psp,
                      unsigned level)
{
    pin_rulebook_t *rb = parsep->pp_rulebook;

    if (rb == NULL || !parsep->pp_late_bound
            || psp->ps_late_keep == PIN_LATE_NONE)
        return;

    uint32_t spine = pin_parse_late_spine(rb, psp->ps_late_node);
    for (uint32_t g = 0; g < rb->prb_late_group_count; g++) {
        pin_late_group_t *plgp = &rb->prb_late_groups[g];
        if (parsep->pp_late_built & (1u << g))
            continue;

        if ((plgp->plg_kind == PIN_GLATE_CLOSE && level <= plgp->plg_k_level
                 && (spine & (1u << g)))
                || (plgp->plg_kind == PIN_GLATE_FIRST
                    && (level == 1 || (level == plgp->plg_k_level
                                       && psp->ps_late_node == plgp->plg_k))))
            pin_parse_late_build(parsep, g);
    }
}

/*
 * The root element's attributes are in the store.  If they are all
 * a group reads (PIN_GLATE_OPEN), build it now, before the root's
 * rule runs.
 */
static void
pin_insert_late_attribs (pin_parse_t *parsep)
{
    pin_rulebook_t *rb = parsep->pp_rulebook;
    pin_insert_t *pip = parsep->pp_insert;

    if (rb == NULL || pip->pin_depth != 1 || !parsep->pp_late_bound)
        return;

    pin_istack_t *psp = pin_insert_input_frame(pip);
    if (psp->ps_late_keep == PIN_LATE_NONE)
        return;

    for (uint32_t g = 0; g < rb->prb_late_group_count; g++) {
        pin_late_group_t *plgp = &rb->prb_late_groups[g];
        if (plgp->plg_kind == PIN_GLATE_OPEN
                && !(parsep->pp_late_built & (1u << g))
                && psp->ps_late_node == plgp->plg_k)
            pin_parse_late_build(parsep, g);
    }
}

/*
 * Return the misc cursor for keep node 'idx' (see PIN_MISC_NONE), and
 * in *herep whether its own misc children are kept
 */
static uint32_t
pin_insert_misc_node (pin_rulebook_t *rb, uint32_t idx, nus_boolean_t *herep)
{
    *herep = FALSE;
    if (idx == PIN_MISC_NONE)
	return PIN_MISC_NONE;

    if (idx == PIN_MISC_ALL || rb == NULL || idx >= rb->prb_keep_count
	    || (rb->prb_keeps[idx].pk_misc & PIN_KMISC_ALL)) {
	*herep = TRUE;
	return PIN_MISC_ALL;
    }

    *herep = (rb->prb_keeps[idx].pk_misc & PIN_KMISC_HERE) ? TRUE : FALSE;
    return idx;
}

/* Return the child named 'name_id' of misc cursor 'misc' */
static uint32_t
pin_insert_misc_child (pin_rulebook_t *rb, uint32_t misc,
		       nus_name_id_t name_id)
{
    if (misc == PIN_MISC_ALL || misc == PIN_MISC_NONE)
	return misc;
    if (rb == NULL || misc >= rb->prb_keep_count)
	return PIN_MISC_ALL;

    for (uint32_t idx = rb->prb_keeps[misc].pk_child; idx;
	    idx = rb->prb_keeps[idx].pk_next) {
	if (nus_name_id_equal(rb->prb_keeps[idx].pk_name, name_id))
	    return idx;
    }

    return PIN_MISC_NONE;
}

/*
 * Add misc set 'misc', rooted at frame 'psp''s element, to what the
 * frame keeps.  When both sets go on below the frame, it keeps all.
 */
static void
pin_insert_misc_merge (pin_rulebook_t *rb, pin_istack_t *psp, uint32_t misc)
{
    nus_boolean_t here;
    uint32_t add = pin_insert_misc_node(rb, misc, &here);

    if (here)
	psp->ps_misc_here = TRUE;

    if (add == PIN_MISC_NONE || psp->ps_misc == PIN_MISC_ALL)
	return;

    if (psp->ps_misc == PIN_MISC_NONE || add == PIN_MISC_ALL
	    || rb->prb_keeps[psp->ps_misc].pk_child == 0)
	psp->ps_misc = add;
    else if (rb->prb_keeps[add].pk_child != 0)
	psp->ps_misc = PIN_MISC_ALL;
}

static void
pin_insert_pop (pin_insert_t *pip)
{
    pip->pin_stack[pip->pin_depth].ps_atom = nus_node_id_null_atom();
    pip->pin_stack[pip->pin_depth].ps_node = NULL;
    pip->pin_depth -= 1;
}

/*
 * Push a frame for an output element, nested in the innermost open
 * element.  It has no node; "name_id" is kept to match its close.
 */
static pin_istack_t *
pin_insert_push_output (pin_insert_t *pip, nus_name_id_t name_id,
			nus_action_type_t action, unsigned emit)
{
    pin_istack_t *parent = pin_insert_top_frame(pip);
    nus_rstate_t *statep = parent->ps_statep;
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

static inline nus_boolean_t
pin_parse_is_attrib (nus_node_type_t type)
{
    if (type == NUS_TYPE_ATSTR || type == NUS_TYPE_ATTRIB
	|| type == NUS_TYPE_NS)
	return TRUE;
    return FALSE;
}

/*
 * Insert a node into the insertion point
 */
static nus_node_id_t
pin_insert_node (pin_insert_t *pip, const char *msg,
		const char *data, size_t len,
		nus_node_type_t type, nus_name_id_t name_id, pa_atom_t contents)
{
    /*
     * Below a discarded element, only elements (with their attributes
     * and namespaces) are kept, as ancestors for what's inside them.
     */
    pin_istack_t *psp = pin_insert_input_frame(pip);
    if (psp->ps_action == PIA_DISCARD && type != NUS_TYPE_ELT
	    && !pin_parse_is_attrib(type)
            && psp->ps_late_keep != PIN_LATE_ALL)
	return nus_node_id_null_atom();

    nus_node_id_t node_atom;
    nus_node_t *nodep = nus_node_alloc(pip->pin_tree->nt_workspace, &node_atom);
    if (nodep == NULL)
	return nus_node_id_null_atom();
    pin_insert_count_node(pip);

    /* Initialize our fields */
    nodep->nn_type = type;
    nodep->nn_flags = 0;
    nodep->nn_ns_map = PA_NULL_ATOM;
    nodep->nn_name = name_id;
    nodep->nn_contents = contents;

    /*
     * If we don't have a child, make one.  Otherwise append it.  The
     * previous last child is kept so the new node can be unlinked
     * again while it is still the last.
     */
    psu_log("%s: [%.*s] %u / %u (depth %u)", msg, (int) len, data,
	    nus_name_id_atom_of(name_id), contents, psp->ps_node->nn_depth + 1);

    if (psp->ps_node->nn_contents == PA_NULL_ATOM) {
	/* Record us as the child of the current stack node */
	nus_node_set_child(psp->ps_node, node_atom);
	pip->pin_prev_atom = nus_node_id_null_atom();
	pip->pin_prev_node = NULL;

	/* Set our "parent" as the current node */
	nodep->nn_next = psp->ps_atom;

    } else {
	/* Append our node as the next child */
	nodep->nn_next = psp->ps_atom;
	psp->ps_last_node->nn_next = node_atom;
	pip->pin_prev_atom = psp->ps_last_atom;
	pip->pin_prev_node = psp->ps_last_node;
    }

    /* Mark the "last" as us */
    psp->ps_last_atom = node_atom;
    psp->ps_last_node = nodep;

    nodep->nn_parent = psp->ps_atom;
    nodep->nn_depth = psp->ps_node->nn_depth + 1;

    /* Update pin_maxdepth */
    if (nodep->nn_depth > pip->pin_maxdepth)
	pip->pin_maxdepth = nodep->nn_depth;

    return node_atom;
}

/*
 * Insert a namespace node as the next in the NS chain for parent_atom.
 * prev_ns_nodep is NULL for the first NS node (sets parent's nn_contents),
 * or points to the previous NS node (updates its nn_next).
 * Returns the newly allocated NS node so the caller can pass it as prev on
 * the next call.
 */
static nus_node_t *
pin_insert_ns_node (pin_insert_t *pip, const char *msg,
		   const char *data, size_t len, nus_node_id_t parent_atom,
		   nus_node_t *prev_ns_nodep,
		   nus_node_type_t type, nus_name_id_t name_id,
		   pa_atom_t contents)
{
    nus_node_id_t node_atom;
    nus_node_t *nodep = nus_node_alloc(pip->pin_tree->nt_workspace, &node_atom);
    if (nodep == NULL)
	return NULL;
    pin_insert_count_node(pip);

    /* Initialize our fields */
    nodep->nn_type = type;
    nodep->nn_ns_map = PA_NULL_ATOM;
    nodep->nn_name = name_id;
    nodep->nn_contents = contents;

    psu_log("%s: [%.*s] %u / %u (depth %u)", msg, (int) len, data,
	    nus_name_id_atom_of(name_id), contents, pip->pin_depth + 1);

    nodep->nn_flags = 0;
    nodep->nn_parent = parent_atom;

    /*
     * Namespace nodes come before the attributes, which may already be
     * there when an "xmlns" follows an attribute.  So the new node goes
     * after the previous NS node, or first, and is the last child only
     * when nothing follows it.
     */
    pin_istack_t *psp = &pip->pin_stack[pip->pin_depth];
    if (prev_ns_nodep) {
	nodep->nn_next = prev_ns_nodep->nn_next;
	prev_ns_nodep->nn_next = node_atom;
    } else if (psp->ps_node->nn_contents != PA_NULL_ATOM) {
	nodep->nn_next = nus_node_child(psp->ps_node);
	nus_node_set_child(psp->ps_node, node_atom);
    } else {
	nodep->nn_next = parent_atom;
	nus_node_set_child(psp->ps_node, node_atom);
    }

    if (nus_node_id_equal(nodep->nn_next, parent_atom)) {
	psp->ps_last_atom = node_atom;
	psp->ps_last_node = nodep;
    }

    /* Set our depth */
    nodep->nn_depth = psp->ps_node->nn_depth + 1;

    /* Update pin_maxdepth */
    if (nodep->nn_depth > pip->pin_maxdepth)
	pip->pin_maxdepth = nodep->nn_depth;

    return nodep;
}

/*
 * Find the parent of a node
 */
static inline nus_node_t *
pin_node_parent (nus_workspace_t *pwp, nus_node_t *nodep)
{
    if (nus_node_id_is_null(nodep->nn_parent))
	return NULL;

    return nus_node_addr(pwp, nodep->nn_parent);
}

/*
 * We follow each node up the hierarchy, looking at each child.  When
 * we're past the namespace nodes, we move on.  Then we have follow
 * the chain of siblings to find our parent.  If we get to the root,
 * we're done.
 */
static nus_ns_map_id_t
pin_parse_find_ns_atom (pin_parse_t *parsep, nus_node_t *nodep,
		       nus_name_id_t pref_id)
{
    nus_workspace_t *pwp = parsep->pp_insert->pin_tree->nt_workspace;
    nus_node_t *curp, *childp;
    nus_ns_map_t *ns_map;

    for (curp = nodep; curp; curp = pin_node_parent(pwp, curp)) {
	for (childp = nus_node_addr(pwp, nus_node_child(curp)); childp;
	     childp = nus_node_addr(pwp, childp->nn_next)) {
	    if (childp->nn_type != NUS_TYPE_NS)
		break;		/* Done with namespaces */

	    /* The namespace mapping number is in the node's contents */
	    nus_ns_map_id_t ns_id = nus_node_ns_contents(childp);
	    ns_map = nus_ns_map_addr(pwp, ns_id);
	    if (ns_map != NULL && nus_name_id_equal(ns_map->nnm_prefix, pref_id))
		return ns_id; /* Match! */
	}
    }

    return nus_ns_map_id_null_atom();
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
 * instead), so an element in a namespace never matches a name test,
 * save "*:local", which compares only the part after the last ":".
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

static nus_ns_map_id_t
pin_parse_find_ns (pin_parse_t *parsep, nus_node_t *nodep, const char *prefix)
{
    nus_workspace_t *pwp = parsep->pp_insert->pin_tree->nt_workspace;
    nus_name_id_t pref_id;

    if (prefix == NULL) {
	/* If the prefix is NULL, we're looking for the default prefix */
	pref_id = nus_name_id_null_atom();

    } else {
	/*
	 * Find the atom for the prefix; if there isn't one, then it
	 * cannot have been defined, which is likely a syntax error.
	 */
	pref_id = nus_namepool_atom(pwp, prefix, FALSE);
	if (nus_name_id_is_null(pref_id))
	    return nus_ns_map_id_null_atom();
    }

    return pin_parse_find_ns_atom(parsep, nodep, pref_id);
}

static void
pin_insert_attribs (pin_parse_t *parsep, nus_node_t *nodep, const char *data)
{
    pin_insert_t *pip = parsep->pp_insert;
    pa_arb_t *prp = pip->pin_tree->nt_workspace->nw_textpool;
    size_t len = strlen(data);
    pa_arb_atom_t data_atom = pa_arb_alloc(prp, len + 1);
    char *cp = pa_arb_atom_addr(prp, data_atom);

    if (cp == NULL)
	return;

    memcpy(cp, data, len);
    cp[len] = '\0';

    nus_node_id_t node_atom;
    node_atom = pin_insert_node(pip, "pin_insert_attribs", data, len,
			       NUS_TYPE_ATSTR, nus_name_id_null_atom(), pa_arb_atom_of(data_atom));
    if (nus_node_id_is_null(node_atom)) {
	pa_arb_free_atom(prp, data_atom);
	return;
    }

    /* Mark the attributes as present (but not extracted) */
    nodep->nn_flags |= NNF_ATTRIBS_PRESENT;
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

    char *name = nus_skipws(cp, endp - cp, 1);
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
    sp = nus_skipws(sp, sp - name, -1); /* Trim trailing ws */
    if (sp != NULL)
	namelen = &sp[1] - name;

    cp += 1;			/* Move over '=' */

    char *value = nus_skipws(cp, endp - cp, 1);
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

    if (attribs == NULL || strstr(attribs, NUS_XMLNS_LEADER) == NULL)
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

	if (namelen == sizeof(NUS_XMLNS_LEADER) - 1
		&& strncmp(name, NUS_XMLNS_LEADER, namelen) == 0) {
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
 * namespace and attribute nodes.  Namespaces (NUS_TYPE_NS) are handled
 * distinctly from other attributes (NUS_TYPE_ATTRIB).  For namespaces,
 * the nn_name is the PA_NULL_ATOM and the nn_contents is the prefix
 * mapping, which is an index into the prefix mapping table, providing
 * some reuse of prefix-to-uri relationships.  For attributes, the
 * nn_name is the name (an index into the namepool) and the
 * nn_contents is the value (an index into the string table).
 *
 * Namespaces are a pain, but a necessary one; they are handled
 * differently from other attributes, in that they use the namepool
 * for both their prefixes and their values, since we assume the
 * strings will continue to appear.  It also allows us to compare
 * namespace URIs by comparing atom numbers, rather than strcmp.  We
 * record the prefix-to-namespace mapping in the ns_map, and then
 * record that mapping as the value (nn_contents) of the NUS_TYPE_NS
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
#define PIN_IAX_APPEND	(1<<2)	/* Namespaces go after the element's own */

static void
pin_insert_attribs_extract (pin_parse_t *parsep, nus_output_writer_t *wrp,
			   nus_node_id_t node_atom, nus_node_t *nodep,
			   char *attrib, unsigned which)
{
    pin_insert_t *pip = parsep->pp_insert;
    nus_workspace_t *pwp = pip->pin_tree->nt_workspace;
    pa_arb_t *prp = pwp->nw_textpool;
    size_t len = strlen(attrib);
    char *content = attrib, *endp = content + len, *name, *value;
    size_t namelen, valuelen;
    nus_name_id_t name_id;
    nus_node_id_t attrib_atom;
    pa_arb_atom_t value_atom;
    int hit = FALSE;
    const char *msg;
    nus_node_t *prev_ns_nodep = NULL; /* Previous NS node for chaining */

    if (which & PIN_IAX_APPEND) {
	for (nus_node_t *cp = nus_node_addr(pwp, nus_node_child(nodep));
	     cp && cp->nn_type == NUS_TYPE_NS
		 && cp->nn_depth > nodep->nn_depth;
	     cp = nus_node_addr(pwp, cp->nn_next))
	    prev_ns_nodep = cp;
    }

    for (;;) {
	msg = pin_parse_next_attrib(&content, endp, &name, &namelen,
				   &value, &valuelen);
	if (msg) {
	    nus_source_failure(parsep->pp_srcp, 0, msg);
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
	    valuelen = nus_source_unescape(parsep->pp_srcp, value, valuelen);
	    value[valuelen] = '\0';

	    /* Skip the "xmlns:?" leading string */
	    name += xmlns_len;
	    if (*name == ':')
		name += 1;	/* Skip over the ':' */
	    if (*name == '\0')
		name = NULL;	/* Empty prefix == the "default" namespace */
	    if (*value == '\0')
		value = NULL;	/* Empty value == the "null" namespace */

	    nus_ns_map_id_t ns_id = nus_ns_find(pwp, name, value, TRUE);
	    if (nus_ns_map_id_is_null(ns_id)) {
		nus_source_failure(parsep->pp_srcp, 0,
				  "namespace create/find failed");
		break;
	    }

	    prev_ns_nodep = pin_insert_ns_node(pip,
					 "pin_insert_attribs_extract(ns)",
					 name, name ? strlen(name) : 0,
					 node_atom, prev_ns_nodep,
					 NUS_TYPE_NS, nus_name_id_null_atom(),
					 pa_fixed_atom_of(nus_ns_map_id_atom_of(ns_id)));
	    if (prev_ns_nodep == NULL) {
		nus_source_failure(parsep->pp_srcp, 0,
				  "attribute insert (ns) failed");
		break;
	    }

	} else if (!(which & PIN_IAX_ATTRIB)) {
	    continue;		/* Skip other attributes */

	} else {
	    char *prefix;
	    nus_name_id_t pref_id;
	    char *localp = strchr(name, ':');
	    if (localp) {
		*localp++ = '\0';
		prefix = name;
		pref_id = nus_namepool_atom(pwp, prefix, TRUE);
	    } else {
		localp = name;
		prefix = NULL;
		pref_id = nus_name_id_null_atom();
	    }

	    /* Normal attribute */
	    name_id = nus_namepool_atom(pwp, localp, TRUE);
	    if (nus_name_id_is_null(name_id))
		break;

	    value_atom = pa_arb_alloc_string(prp, value);
	    if (pa_arb_is_null(value_atom))
		break;

	    /* Values are stored decoded; decode the copy, not "attrib" */
	    char *vp = pa_arb_atom_addr(prp, value_atom);
	    vp[nus_source_unescape(parsep->pp_srcp, vp, valuelen)] = '\0';

	    attrib_atom = pin_insert_node(pip, "pin_insert_attribs_extract",
				 name, strlen(name),
				 NUS_TYPE_ATTRIB, name_id, pa_arb_atom_of(value_atom));
	    if (nus_node_id_is_null(attrib_atom)) {
		nus_source_failure(parsep->pp_srcp, 0,
				  "attribute insert failed");
		pa_arb_free_atom(prp, value_atom);
		break;
	    }

	    if (!nus_name_id_is_null(pref_id)) {
		/*
		 * We have to stash our prefix atom in a special
		 * temporary node of type NUS_TYPE_NSPREF.  After all
		 * the attributes are processed and all namespaces
		 * have been defined, we'll loop thru and set
		 * real ns_map values.
		 */
		nus_node_id_t stash_id = pin_insert_node(pip,
				 "pin_insert_attribs_extract (stash)",
				 name, strlen(name),
				 NUS_TYPE_NSPREF, nus_name_id_null_atom(),
				 nus_name_id_atom_of(pref_id));
		if (nus_node_id_is_null(stash_id)) {
		    nus_source_failure(parsep->pp_srcp, 0,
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
     * attribute its mapping.  The NUS_TYPE_NSPREF node that follows
     * the attribute holds the prefix atom; it is unlinked and freed.
     */
    pin_istack_t *psp = &pip->pin_stack[pip->pin_depth];
    nus_node_id_t child_id = nus_node_child(nodep);
    nus_node_id_t prev_id = nus_node_id_null_atom();
    nus_node_t *prev = NULL;

    while (!nus_node_id_is_null(child_id)) {
	nus_node_t *childp = nus_node_addr(pwp, child_id);
	if (childp == NULL)
	    break;

	if (childp->nn_type == NUS_TYPE_NSPREF && prev != NULL) {
	    nus_name_id_t stashed_pref = nus_name_id(childp->nn_contents);
	    const char *prefix = nus_namepool_string(pwp, stashed_pref);
	    nus_ns_map_id_t ns_id = pin_insert_find_ns(parsep, wrp, nodep,
						       prefix ?: "");
	    if (nus_ns_map_id_is_null(ns_id)) {
		const char *local = nus_namepool_string(pwp, prev->nn_name);
		nus_source_failure(parsep->pp_srcp, 0,
				  "namespace mapping not found for %s:%s",
				  prefix ?: "", local ?: "");
	    }
	    nus_node_set_ns_map(prev, ns_id);

	    prev->nn_next = childp->nn_next;
	    if (psp->ps_last_node == childp) {
		psp->ps_last_atom = prev_id;
		psp->ps_last_node = prev;
	    }
	    pin_insert_node_free(pip, child_id);
	    child_id = prev->nn_next;
	    continue;
	}

	if (!pin_parse_is_attrib(childp->nn_type))
	    break;

	prev = childp;
	prev_id = child_id;
	child_id = childp->nn_next;
    }

    /* Mark the attributes as present and extracted */
    if (hit)
	nodep->nn_flags |= NNF_ATTRIBS_PRESENT | NNF_ATTRIBS_EXTRACTED;
}

/*
 * The mode an element is dispatched in: the parse-wide mode, or null
 * for the default mode.
 */
nus_name_id_t
pin_parse_current_mode (pin_parse_t *parsep)
{
    const char *ctx_mode = parsep->pp_context.pctx_mode;
    if (ctx_mode != NULL && ctx_mode[0] != '\0')
	return nus_namepool_atom(pin_parse_workspace(parsep), ctx_mode, FALSE);

    return nus_name_id_null_atom();
}

unsigned
pin_parse_error_count (pin_parse_t *parsep)
{
    return parsep->pp_exec.pes_errors;
}

/*
 * Returns the xo_filter_t for the current mode: if a parse-wide mode
 * was set via pin_parse_set_mode(), that mode's filter; otherwise
 * parsep->pp_filter, the default-mode filter.
 */
static xo_filter_t *
pin_parse_current_filter (pin_parse_t *parsep)
{
    const char *ctx_mode = parsep->pp_context.pctx_mode;
    if (ctx_mode != NULL && ctx_mode[0] != '\0' && parsep->pp_rulebook) {
	nus_name_id_t mode_id = nus_namepool_atom(pin_parse_workspace(parsep),
						  ctx_mode, FALSE);
	if (!nus_name_id_is_null(mode_id)) {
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
#define PIN_IOF_COPY	(1<<2)	/* The top of a copy: it also declares
				   the namespaces in scope from its
				   ancestors */
#define PIN_IOF_MISC	(1<<3)	/* Text: a comment or PI, sent only
				   inside an element copied to the
				   output */
#define PIN_IOF_NOESC	(1<<4)	/* Text: written unescaped
				   (disable-output-escaping) */

static void pin_insert_open_attribs(pin_parse_t *parsep,
				    struct nus_output_writer_s *wrp,
				    nus_node_id_t node_atom, nus_node_t *nodep,
				    const char *prefix, const char *uri,
				    const char *name, char *attribs,
				    nus_action_type_t type,
				    nus_boolean_t input);
static void pin_insert_open_ns(pin_parse_t *parsep, nus_name_id_t name_id,
			       const char *prefix, const char *uri,
			       const char *name, char *attribs,
			       nus_action_type_t type, unsigned flags,
			       back_data_type_t data_type);
static void pin_body_open_match(pin_parse_t *parsep, pin_body_frame_t *bfp);
static void pin_insert_open_discard(pin_parse_t *parsep,
				    nus_name_id_t name_id, const char *prefix,
				    const char *name, const char *attribs,
				    nus_rstate_t *statep);
static void pin_insert_text_flags(pin_parse_t *parsep, const char *data,
				  size_t len, nus_node_type_t type,
				  unsigned flags, back_data_type_t data_type);

/*
 * Find the namespace for an element's or attribute's prefix: in the
 * store (the element and its stored ancestors), then the implicit
 * "xml" binding, then in the scope of the output
 * "wrp" it is sent to, since the declaration may be on an output
 * ancestor, which isn't in the store.
 */
static nus_ns_map_id_t
pin_insert_find_ns (pin_parse_t *parsep, nus_output_writer_t *wrp,
		    nus_node_t *nodep, const char *prefix)
{
    nus_ns_map_id_t ns_id = pin_parse_find_ns(parsep, nodep, prefix);
    if (!nus_ns_map_id_is_null(ns_id))
	return ns_id;

    pin_insert_t *pip = parsep->pp_insert;

    /* "xml" is bound without a declaration (xml:lang, xml:space) */
    if (strcmp(prefix, "xml") == 0)
	return nus_ns_find(pip->pin_tree->nt_workspace, prefix,
			   "http://www.w3.org/XML/1998/namespace", TRUE);

    if (wrp == NULL)
	return ns_id;

    const char *uri = nus_output_ns_lookup(wrp, prefix);
    if (uri == NULL)
	return ns_id;

    return nus_ns_find(pip->pin_tree->nt_workspace, prefix, uri, TRUE);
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
		      nus_boolean_t had_child, nus_node_id_t last_atom,
		      nus_node_t *last_nodep, nus_node_id_t node_atom,
		      nus_node_t *nodep)
{
    nus_workspace_t *pwp = parsep->pp_insert->pin_tree->nt_workspace;

    if (had_child)
	last_nodep->nn_next = sfp->ps_atom;
    else
	nus_node_set_child(sfp->ps_node, nus_node_id_null_atom());
    sfp->ps_last_atom = last_atom;
    sfp->ps_last_node = last_nodep;

    nus_node_id_t cid = nus_node_child(nodep);
    while (!nus_node_id_is_null(cid)
	       && !nus_node_id_equal(cid, node_atom)) {
	nus_node_t *childp = nus_node_addr(pwp, cid);
	if (childp == NULL || childp->nn_depth <= nodep->nn_depth)
	    break;

	nus_node_id_t next = childp->nn_next;
	if (childp->nn_type == NUS_TYPE_ATTRIB
		|| childp->nn_type == NUS_TYPE_ATSTR)
	    pa_arb_free_atom(pwp->nw_textpool, nus_node_text(childp));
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
 * and its content are dropped.  Its namespace isn't known here; see
 * pin_insert_open_ns().
 */
static void
pin_insert_open_flags (pin_parse_t *parsep, nus_name_id_t name_id,
		       const char *prefix, const char *name, char *attribs,
		       nus_action_type_t type, unsigned flags)
{
    pin_insert_open_ns(parsep, name_id, prefix, NULL, name, attribs,
		       type, flags, BACK_DATA_TYPE_NONE);
}

/*
 * pin_insert_open_flags(), for an output element whose namespace is
 * known: "uri" is it, "" for no namespace, or NULL when not known.
 * An unprefixed one keeps it, so the writer can declare it (xmlns="",
 * when a default is in scope).  "data_type" is the element's own type
 * (a copy of a typed element), sent with its open.
 */
static void
pin_insert_open_ns (pin_parse_t *parsep, nus_name_id_t name_id,
		    const char *prefix, const char *uri, const char *name,
		    char *attribs, nus_action_type_t type, unsigned flags,
		    back_data_type_t data_type)
{
    if (parsep->pp_capture > 0)
	return;

    pin_insert_t *pip = parsep->pp_insert;

    if (nus_name_id_is_null(name_id))
	return;

    nus_boolean_t output = !(flags & (PIN_IOF_RETAIN | PIN_IOF_INPUT));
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

    nus_output_writer_t *wrp = NULL;
    if (!(flags & PIN_IOF_RETAIN))
	wrp = pin_parse_emit_writer(parsep, top);

    if (output && wrp == NULL) {
	pin_insert_push_output(pip, name_id, PIA_DISCARD, 0);
	return;
    }

    /* Remember where an output element goes, to take it out again */
    nus_boolean_t had_child = (sfp->ps_node->nn_contents != PA_NULL_ATOM);
    nus_node_id_t last_atom = sfp->ps_last_atom;
    nus_node_t *last_nodep = sfp->ps_last_node;

    nus_node_id_t node_atom;
    node_atom = pin_insert_node(pip, "pin_insert_open",
			       name, strlen(name),
			       NUS_TYPE_ELT, name_id, PA_NULL_ATOM);
    if (nus_node_id_is_null(node_atom))
	return;

    nus_node_t *nodep = nus_node_addr(pip->pin_tree->nt_workspace, node_atom);
    if (data_type != BACK_DATA_TYPE_NONE)
	nus_node_set_data_type(nodep, data_type);

    /*
     * An input element sent to the output keeps all its attributes in
     * the store, since its descendants may read them, but only the ones
     * the rule asked for are sent.  The rest are added after the open
     * is sent, from a copy, since extracting changes the string.
     */
    char *rest_attribs = NULL;
    if (!output && wrp && attribs && type != PIA_SAVE_ATTRIB
	    && type != PIA_SAVE_ATSTR)
	rest_attribs = pin_strdup(attribs);

    /* Push our node on the stack, with our part of the misc set */
    uint32_t parent_misc = sfp->ps_misc;
    pin_insert_push(pip, node_atom, nodep);
    if (flags & PIN_IOF_RETAIN)
	pin_insert_input_frame(pip)->ps_hold = TRUE;
    if (parent_misc != PIN_MISC_NONE)
	pin_insert_misc_merge(parsep->pp_rulebook, pin_insert_input_frame(pip),
			      pin_insert_misc_child(parsep->pp_rulebook,
						    parent_misc, name_id));

    /* The late globals may read any of its attributes */
    if (!output && pin_insert_late_open(parsep, name_id) && wrp == NULL)
        type = PIA_SAVE_ATTRIB;

    /* The filter tracks input nodes; an output one won't last */
    xo_filter_t *cur_filter = pin_parse_current_filter(parsep);
    if (cur_filter && !output)
	pin_filter_set_cur_node(cur_filter, node_atom);

    pin_insert_open_attribs(parsep, wrp, node_atom, nodep, prefix,
			    output ? uri : NULL, name, attribs, type, !output);
    if (!output)
        pin_insert_late_attribs(parsep);

    if ((flags & PIN_IOF_COPY) && wrp) {
	xo_buffer_t nsbuf;
	xo_buf_zero(&nsbuf);
	nus_nav_inherited_ns(pip->pin_tree->nt_workspace, nodep, &nsbuf);
	if (xo_buf_len(&nsbuf) > 0)
	    pin_insert_attribs_extract(parsep, wrp, node_atom, nodep,
				       xo_buf_data(&nsbuf, 0),
				       PIN_IAX_NS | PIN_IAX_APPEND);
	xo_buf_cleanup(&nsbuf);
    }

    if (wrp)
	pin_insert_emit_open(parsep, wrp, nodep);

    if (rest_attribs) {
	pin_insert_attribs_extract(parsep, wrp, node_atom, nodep, rest_attribs,
				   PIN_IAX_ATTRIB);
	xo_free(rest_attribs);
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
 * store; an output one takes "uri" if it's known (the empty map for
 * no namespace), and the writer declares what it needs.
 */
static void
pin_insert_open_attribs (pin_parse_t *parsep, nus_output_writer_t *wrp,
			 nus_node_id_t node_atom, nus_node_t *nodep,
			 const char *prefix, const char *uri,
			 const char *name, char *attribs,
			 nus_action_type_t type, nus_boolean_t input)
{
    nus_workspace_t *pwp = parsep->pp_insert->pin_tree->nt_workspace;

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
	} else if (strstr(attribs, NUS_XMLNS_LEADER) == NULL) {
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
	nus_ns_map_id_t ns_id = pin_insert_find_ns(parsep, wrp, nodep, prefix);
	nus_node_set_ns_map(nodep, ns_id);
	if (nus_ns_map_id_is_null(ns_id))
	    nus_source_failure(parsep->pp_srcp, 0,
			      "namespace mapping not found for %s:%s",
			      prefix, name);
    } else if (!input) {
	if (uri != NULL)
	    nus_node_set_ns_map(nodep, nus_ns_find(pwp, NULL, uri, TRUE));
    } else if (parsep->pp_dns_seen) {
	/* xmlns="" maps to no URI: back in no namespace */
	nus_ns_map_id_t ns_id = pin_parse_find_ns(parsep, nodep, NULL);
	nus_ns_map_t *mp = nus_ns_map_addr(pwp, ns_id);
	if (mp && !nus_name_id_is_null(mp->nnm_uri))
	    nus_node_set_ns_map(nodep, ns_id);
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
pin_insert_open_input (pin_parse_t *parsep, nus_name_id_t name_id,
		       const char *prefix, const char *name,
		       const char *attribs, nus_action_type_t action,
		       nus_rstate_t *statep, unsigned emit)
{
    pin_insert_t *pip = parsep->pp_insert;
    nus_node_id_t node_atom;
    nus_node_t *nodep = NULL;

    node_atom = pin_insert_node(pip, "pin_insert_open_input",
				name, strlen(name),
				NUS_TYPE_ELT, name_id, PA_NULL_ATOM);
    if (!nus_node_id_is_null(node_atom))
	nodep = nus_node_addr(pip->pin_tree->nt_workspace, node_atom);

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
    (void) pin_insert_late_open(parsep, name_id);

    pin_istack_t *psp = pin_insert_input_frame(pip);
    psp->ps_scratch = TRUE;
    psp->ps_action = action;
    psp->ps_statep = statep;
    psp->ps_emit = emit;

    xo_filter_t *cur_filter = pin_parse_current_filter(parsep);
    if (cur_filter)
	pin_filter_set_cur_node(cur_filter, node_atom);

    char *copy = attribs ? pin_strdup(attribs) : NULL;
    pin_insert_open_attribs(parsep, NULL, node_atom, nodep, prefix, NULL,
			    name, copy, PIA_SAVE_ATTRIB, TRUE);
    xo_free(copy);
    pin_insert_late_attribs(parsep);
}

/*
 * Open a discarded input element: nothing below it is retained or
 * output.
 */
static void
pin_insert_open_discard (pin_parse_t *parsep, nus_name_id_t name_id,
			 const char *prefix, const char *name,
			 const char *attribs, nus_rstate_t *statep)
{
    pin_insert_open_input(parsep, name_id, prefix, name, attribs,
			  PIA_DISCARD, statep, 0);
}

/*
 * Open an input element whose content goes where the innermost open
 * element's content goes, without the element itself.
 */
static void
pin_insert_open_pass (pin_parse_t *parsep, nus_name_id_t name_id,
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
 * namespace matches only "*" or "*:local"), opening now, matches: 1
 * for a child of the matched element, 2 for a grandchild, and so on,
 * or 0 if it isn't on the path.  Below the first step, its parent
 * must have matched the step before; those are opened to pass their
 * content through, and every other element there is discarded.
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

    if (len > 2 && cp[0] == '*' && cp[1] == ':') {
        /* "*:local": the local name, in any namespace or none */
        const char *local = strrchr(name, ':');
        local = local ? local + 1 : name;
        if (strlen(local) == len - 2 && strncmp(cp + 2, local, len - 2) == 0)
            return step;
        return 0;
    }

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
		    nus_name_id_t name_id)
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
	    if (nus_name_id_equal(pkp->pk_name, name_id)) {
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

/*
 * A template reads its element's siblings (prb_sib_names), so when
 * one of them opens under a live dispatch, it and every later child
 * of its parent are kept, without dispatch, until the parent closes.
 * Meanwhile the parent's text isn't sent, but kept.  Returns TRUE if
 * the element was opened that way.
 */
static nus_boolean_t
pin_parse_sib_defer (pin_parse_t *parsep, nus_name_id_t name_id,
		     const char *prefix, const char *name, char *attribs)
{
    pin_rulebook_t *rb = parsep->pp_rulebook;
    pin_insert_t *pip = parsep->pp_insert;

    if (rb == NULL || rb->prb_sib_name_count == 0 || pip->pin_depth == 0
	    || pin_insert_top_is_output(pip))
	return FALSE;

    pin_istack_t *parent = pin_insert_input_frame(pip);
    if (parent->ps_node == NULL || parent->ps_context_retain
	    || parent->ps_action == PIA_DISCARD)
	return FALSE;

    if (!parent->ps_sib_defer) {
	if (!pin_rulebook_sib_find(rb, name_id))
	    return FALSE;

	parent->ps_sib_defer = TRUE;
	parent->ps_sib_emit = parent->ps_emit & PSE_CONTENT;
	parent->ps_emit &= ~PSE_CONTENT;
	parent->ps_hold = TRUE;
    }

    pin_insert_open_flags(parsep, name_id, prefix, name, attribs,
			  PIA_SAVE_ATTRIB, PIN_IOF_RETAIN);

    pin_istack_t *framep = pin_insert_input_frame(pip);
    framep->ps_context_retain = 1;

    /* Any template may be applied to it */
    if (rb->prb_misc_any)
	pin_insert_misc_merge(rb, framep, PIN_MISC_ALL);
    if (nus_node_id_is_null(parent->ps_sib_first))
	parent->ps_sib_first = framep->ps_atom;

    return TRUE;
}

static void pin_insert_free_subtree (pin_insert_t *pip,
				     nus_node_id_t top_atom);

/*
 * While the late globals wait, keep a child of an element on their
 * input set's path from the first child that isn't on it: a template
 * it runs may read them.  It, and each later child, opens retained,
 * without dispatch, and the parent's text is held.  They run once the
 * globals are built (pin_parse_late_flush).  Return TRUE if it's kept.
 */
static nus_boolean_t
pin_parse_late_defer (pin_parse_t *parsep, nus_name_id_t name_id,
		      const char *prefix, const char *name, char *attribs)
{
    pin_rulebook_t *rb = parsep->pp_rulebook;
    pin_insert_t *pip = parsep->pp_insert;

    if (rb == NULL || !rb->prb_late_read || pip->pin_depth == 0)
	return FALSE;

    pin_istack_t *parent = pin_insert_input_frame(pip);
    if (parent->ps_node == NULL || parent->ps_context_retain
	    || parent->ps_action == PIA_DISCARD || parent->ps_sib_defer
	    || parent->ps_late_keep == PIN_LATE_NONE
	    || parent->ps_late_keep == PIN_LATE_ALL)
	return FALSE;

    /* The groups read that wait, with K at or below the parent */
    uint32_t node = parent->ps_late_node;
    uint32_t wait = pin_parse_late_waiting(parsep, rb->prb_late_read_groups
					   & pin_parse_late_spine(rb, node));
    if (wait == 0)
	return FALSE;

    if (!parent->ps_late_defer) {
	/*
	 * A child on the path of each waiting group, above its K, runs
	 * live; its own children may wait.  Not for a first-only
	 * path: one of its elements may close before the first match
	 * does.
	 */
	uint32_t child = pin_parse_late_node(rb, parent->ps_late_keep,
					     name_id);
	nus_boolean_t live = (child != 0);
	for (uint32_t g = 0; live && g < rb->prb_late_group_count; g++) {
	    pin_late_group_t *plgp = &rb->prb_late_groups[g];
	    if ((wait & (1u << g))
		    && (plgp->plg_kind == PIN_GLATE_FIRST
			|| plgp->plg_k == node
			|| !(pin_parse_late_in(rb, child) & (1u << g))))
		live = FALSE;
	}
	if (live)
	    return FALSE;

	parent->ps_late_defer = TRUE;
	parent->ps_late_hold = parent->ps_hold;
	parent->ps_late_prev = parent->ps_last_atom;
	parent->ps_hold = TRUE;
    }

    pin_insert_open_flags(parsep, name_id, prefix, name, attribs,
			  PIA_SAVE_ATTRIB, PIN_IOF_RETAIN);

    pin_istack_t *framep = pin_insert_input_frame(pip);
    framep->ps_context_retain = 1;

    /* Any template may be applied to it */
    if (rb->prb_misc_any)
	pin_insert_misc_merge(rb, framep, PIN_MISC_ALL);
    if (nus_node_id_is_null(parent->ps_late_first))
	parent->ps_late_first = framep->ps_atom;

    return TRUE;
}

/*
 * Free the children of "psp" from "first", kept by
 * pin_parse_late_defer() and now applied, except those in the late
 * globals' input set, whose nodes the globals' values hold.  "prev"
 * is the child before "first", or null.
 */
static void
pin_parse_late_prune (pin_parse_t *parsep, pin_istack_t *psp,
		      nus_node_id_t first, nus_node_id_t prev)
{
    pin_insert_t *pip = parsep->pp_insert;
    nus_workspace_t *pwp = pip->pin_tree->nt_workspace;
    nus_node_t *prevp = nus_node_id_is_null(prev) ? NULL
	: nus_node_addr(pwp, prev);

    for (nus_node_id_t cid = first; !nus_node_id_is_null(cid)
	    && !nus_node_id_equal(cid, psp->ps_atom); ) {
	nus_node_t *nodep = nus_node_addr(pwp, cid);
	if (nodep == NULL)
	    break;

	nus_node_id_t next = nodep->nn_next;
	if (nodep->nn_type == NUS_TYPE_ELT
		&& pin_parse_late_child(parsep->pp_rulebook,
					psp->ps_late_keep, nodep->nn_name)
		!= PIN_LATE_NONE) {
	    if (prevp)
		prevp->nn_next = cid;
	    else
		nus_node_set_child(psp->ps_node, cid);
	    prev = cid;
	    prevp = nodep;
	} else
	    pin_insert_free_subtree(pip, cid);

	cid = next;
    }

    if (prevp)
	prevp->nn_next = psp->ps_atom;
    else
	nus_node_set_child(psp->ps_node, nus_node_id_null_atom());

    psp->ps_last_atom = prev;
    psp->ps_last_node = prevp;
}

/*
 * The late globals are built: apply templates to the children kept
 * by pin_parse_late_defer(), in the parse's mode, then free them.
 * Their output goes where the live dispatch's would have, and the
 * live dispatch resumes.
 */
static void
pin_parse_late_flush (pin_parse_t *parsep, pin_istack_t *psp)
{
    nus_node_id_t first = psp->ps_late_first;
    nus_node_id_t prev = psp->ps_late_prev;

    psp->ps_late_defer = FALSE;
    psp->ps_hold = psp->ps_late_hold;
    psp->ps_late_first = nus_node_id_null_atom();
    psp->ps_late_prev = nus_node_id_null_atom();

    if (PSU_BIT_TEST(parsep->pp_flags, PIN_PF_DEBUG)) {
	psu_log("pin_parse_late_flush: store before kept children");
	pin_parse_dump(parsep);
    }

    if (nus_node_id_is_null(first))
	return;

    (void) pin_exec_apply_nodes(&parsep->pp_exec, parsep, psp->ps_atom,
				first, pin_parse_current_mode(parsep));

    if (!psp->ps_hold)
	pin_parse_late_prune(parsep, psp, first, prev);
}

/*
 * The parent of children kept by pin_parse_sib_defer() is closing:
 * send its content again, and apply templates to the kept children,
 * as the live dispatch would have, in the parse's mode.  The output
 * goes in the parent's place.
 */
static void
pin_parse_sib_flush (pin_parse_t *parsep, pin_istack_t *psp)
{
    nus_node_id_t first = psp->ps_sib_first;

    psp->ps_sib_defer = FALSE;
    psp->ps_sib_first = nus_node_id_null_atom();
    psp->ps_emit |= psp->ps_sib_emit;
    psp->ps_sib_emit = 0;

    if (PSU_BIT_TEST(parsep->pp_flags, PIN_PF_DEBUG)) {
	psu_log("pin_parse_sib_flush: store before kept children");
	pin_parse_dump(parsep);
    }

    (void) pin_exec_apply_nodes(&parsep->pp_exec, parsep, psp->ps_atom,
				first, pin_parse_current_mode(parsep));
}

/*
 * Close an input element.  A body paused on it, at a streaming
 * for-each, apply-templates, copy-of or value-of, closes the element
 * it opened and resumes after the reader.  A match="/" body paused at its
 * apply-templates resumes once the root element has closed.
 */
static void
pin_parse_close_element (pin_parse_t *parsep, const char *prefix,
			 const char *name)
{
    pin_insert_t *pip = parsep->pp_insert;

    /*
     * Children kept for the late globals or for their siblings run
     * first, inside us.  Our close may complete the globals' input.
     */
    pin_istack_t *inp = pin_insert_input_frame(pip);
    if (inp->ps_late_defer || inp->ps_sib_defer)
	pin_parse_late_close(parsep, inp, pip->pin_depth);
    if (inp->ps_late_defer)
	pin_parse_late_flush(parsep, inp);
    if (inp->ps_sib_defer && !pin_insert_top_is_output(pip))
	pin_parse_sib_flush(parsep, inp);

    pin_body_exec_t *body = &pip->pin_body;
    pin_body_frame_t *bfp = (body->pbe_depth > 0)
	? &body->pbe_stack[body->pbe_depth - 1] : NULL;

    if (bfp && (((bfp->pbf_mode == PBMODE_FOR_EACH_STREAM
		  || bfp->pbf_mode == PBMODE_APPLY_STREAM)
		 && !bfp->pbf_doc_context)
		|| bfp->pbf_mode == PBMODE_COPY_STREAM
		|| bfp->pbf_mode == PBMODE_VALUE_STREAM)
	    && pip->pin_depth == bfp->pbf_copy_depth) {
	pin_body_close_match(parsep, bfp, prefix, name);
	bfp->pbf_position = 0;
	bfp->pbf_stream_ops = 0;
	bfp->pbf_mode = PBMODE_EXEC;
	pin_body_exec_advance(parsep);
    } else
	pin_insert_close(parsep, prefix, name);

    /* Our close built the groups our parent waits for, so its kept
       children run */
    inp = pin_insert_input_frame(pip);
    pin_rulebook_t *rb = parsep->pp_rulebook;
    if (inp->ps_late_defer && rb
	    && !pin_parse_late_waiting(parsep, rb->prb_late_read_groups
				       & pin_parse_late_spine(rb,
							inp->ps_late_node)))
	pin_parse_late_flush(parsep, inp);

    if (pip->pin_depth != 0 || body->pbe_depth == 0)
	return;

    bfp = &body->pbe_stack[body->pbe_depth - 1];
    if (bfp->pbf_mode == PBMODE_APPLY_STREAM && bfp->pbf_doc_context) {
	bfp->pbf_mode = PBMODE_EXEC;
	pin_body_exec_advance(parsep);
    }
}

void
pin_insert_open (pin_parse_t *parsep, nus_name_id_t name_id,
		const char *prefix, const char *name, char *attribs,
		nus_action_type_t type)
{
    pin_insert_open_flags(parsep, name_id, prefix, name, attribs, type, 0);
}

/* pin_insert_open() for an element whose namespace "uri" is known */
void
pin_insert_open_uri (pin_parse_t *parsep, nus_name_id_t name_id,
		     const char *prefix, const char *uri, const char *name,
		     char *attribs, nus_action_type_t type)
{
    pin_insert_open_ns(parsep, name_id, prefix, uri, name, attribs, type, 0,
		       BACK_DATA_TYPE_NONE);
}

/* pin_insert_open() for a copy of an element with a data type */
void
pin_insert_open_typed (pin_parse_t *parsep, nus_name_id_t name_id,
		       const char *prefix, const char *name, char *attribs,
		       nus_action_type_t type, back_data_type_t data_type)
{
    pin_insert_open_ns(parsep, name_id, prefix, NULL, name, attribs, type, 0,
		       data_type);
}

/*
 * True if this input frame's element is part of the result: with no
 * output destination, the store itself is the result, less what's
 * held for later reading or opened only to frame its content.
 */
static nus_boolean_t
pin_insert_kept (pin_parse_t *parsep, pin_istack_t *psp)
{
    return (parsep->pp_dests == NULL && psp->ps_node != NULL
	    && !psp->ps_hold && !psp->ps_scratch);
}

/*
 * True if a comment or PI in this input frame's element is kept in the
 * store: something reads it (see pin_keep_t's misc sets), or the store
 * is the result
 */
static nus_boolean_t
pin_insert_misc_kept (pin_parse_t *parsep, pin_istack_t *psp)
{
    pin_rulebook_t *rb = parsep->pp_rulebook;

    return (rb == NULL || rb->prb_misc_all || psp->ps_misc_here
	    || pin_insert_kept(parsep, psp));
}

/*
 * True if this input frame's element keeps its content in the store
 * past its close: it is kept, or it is read after it closes (ps_hold,
 * set for retained input and inherited by what's inside).
 */
static nus_boolean_t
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
pin_insert_free_subtree (pin_insert_t *pip, nus_node_id_t top_atom)
{
    pip->pin_live -= nus_tree_free_subtree(pip->pin_tree->nt_workspace,
					   top_atom);
}

/*
 * Free the children of "parentp" (at "parent_atom") marked NNF_DROP,
 * with their subtrees, and look below the rest.  Return the last
 * child left, or null.
 */
static nus_node_id_t
pin_parse_drop_below (pin_insert_t *pip, nus_node_t *parentp,
		      nus_node_id_t parent_atom)
{
    nus_workspace_t *pwp = pip->pin_tree->nt_workspace;
    nus_node_t *prevp = NULL;
    nus_node_id_t prev = nus_node_id_null_atom();

    for (nus_node_id_t cid = nus_node_child(parentp);
	    !nus_node_id_is_null(cid) && !nus_node_id_equal(cid, parent_atom); ) {
	nus_node_t *nodep = nus_node_addr(pwp, cid);
	if (nodep == NULL)
	    break;

	nus_node_id_t next = nodep->nn_next;
	if (nodep->nn_type != NUS_TYPE_ELT) {
	    prev = cid;
	    prevp = nodep;
	} else if (nodep->nn_flags & NNF_DROP) {
	    if (prevp)
		prevp->nn_next = next;
	    else
		nus_node_set_child(parentp, nus_node_id_equal(next, parent_atom)
				   ? nus_node_id_null_atom() : next);
	    pin_insert_free_subtree(pip, cid);
	} else {
	    (void) pin_parse_drop_below(pip, nodep, cid);
	    prev = cid;
	    prevp = nodep;
	}

	cid = next;
    }

    return prev;
}

/*
 * The parse is done.  With no destination, free what was kept only
 * for the late globals (NNF_DROP), so it isn't in the stored result.
 */
static void
pin_parse_drop (pin_parse_t *parsep)
{
    pin_insert_t *pip = parsep->pp_insert;
    pin_istack_t *docp = &pip->pin_stack[0];

    if (parsep->pp_dests != NULL || !parsep->pp_late_bound
	    || docp->ps_node == NULL)
	return;

    docp->ps_last_atom = pin_parse_drop_below(pip, docp->ps_node,
					      docp->ps_atom);
    docp->ps_last_node = nus_node_id_is_null(docp->ps_last_atom) ? NULL
	: nus_node_addr(pip->pin_tree->nt_workspace, docp->ps_last_atom);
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
    nus_node_t *nodep = closedp->ps_node;

    if (nodep == NULL)
	return;

    /*
     * The late globals read it, and their values hold its nodes.  With
     * no destination, the store is the result, so one that would be
     * freed now is marked, and freed when the parse ends.
     */
    if (closedp->ps_late_keep != PIN_LATE_NONE) {
        if (parsep->pp_dests == NULL
                && !(parent->ps_hold && closedp->ps_action != PIA_DISCARD)
                && !closedp->ps_keep_below
                && !pin_insert_kept(parsep, closedp))
            nodep->nn_flags |= NNF_DROP;
        return;
    }

    if (parent->ps_hold && closedp->ps_action != PIA_DISCARD)
	return;

    if (closedp->ps_keep_below || pin_insert_kept(parsep, closedp)) {
	parent->ps_keep_below = TRUE;
	return;
    }

    /* Something was added after it; leave it be */
    if (!nus_node_id_equal(parent->ps_last_atom, closedp->ps_atom))
	return;

    if (nus_node_id_is_null(closedp->ps_prev_atom))
	nus_node_set_child(parent->ps_node, nus_node_id_null_atom());
    else
	closedp->ps_prev_node->nn_next = parent->ps_atom;

    parent->ps_last_atom = closedp->ps_prev_atom;
    parent->ps_last_node = closedp->ps_prev_node;

    psu_log("pin_insert_release: %u (depth %u)",
	    pa_fixed_atom_of(nus_node_id_atom_of(closedp->ps_atom)),
	    nodep->nn_depth);

    pin_insert_free_subtree(parsep->pp_insert, closedp->ps_atom);
}

void
pin_insert_close (pin_parse_t *parsep, const char *prefix UNUSED, const char *name)
{
    if (parsep->pp_capture > 0)
	return;

    pin_insert_t *pip = parsep->pp_insert;
    nus_name_id_t name_id;

    name_id = nus_namepool_atom(pip->pin_tree->nt_workspace, name, FALSE);

    psu_log("pin_insert_close: [%s] %u (depth %u)", name,
	   nus_name_id_atom_of(name_id), pip->pin_depth);

    if (nus_name_id_is_null(name_id)) {
	nus_source_failure(parsep->pp_srcp, 0, "close tag failed: %s", name);
	return;
    }

    if (pin_insert_top_is_output(pip)) {
	if (!nus_name_id_equal(pip->pin_ostack[pip->pin_odepth].ps_old_name,
			       name_id)) {
	    nus_source_failure(parsep->pp_srcp, 0,
			      "close doesn't match: %s", name);
	    return;
	}
	pin_insert_pop_output(parsep);
	return;
    }

    pin_istack_t *psp = &pip->pin_stack[pip->pin_depth];

    if (pip->pin_depth == 0) {
	nus_source_failure(parsep->pp_srcp, 0,
			  "close for open that doesn't exist: %s", name);
	return;
    }

    /* Phantom frame pushed for PIA_DISCARD -- verify name and pop */
    if (psp->ps_node == NULL) {
	if (psp->ps_action != PIA_DISCARD) {
	    nus_source_failure(parsep->pp_srcp, 0,
			      "close for open that doesn't exist: %s", name);
	    return;
	}
	if (!nus_name_id_is_null(name_id)
	        && !nus_name_id_equal(psp->ps_old_name, name_id)) {
	    nus_source_failure(parsep->pp_srcp, 0,
			      "close doesn't match: %s", name);
	    return;
	}
	bzero(psp, sizeof(*psp));
	pin_insert_pop(pip);
	return;
    }

    if (!nus_name_id_is_null(psp->ps_old_name)) {
	if (!nus_name_id_equal(psp->ps_old_name, name_id)) {
	    nus_source_failure(parsep->pp_srcp, 0,
			      "close doesn't match original: %s", name);
	    return;
	}
    } else if (!nus_name_id_equal(psp->ps_node->nn_name, name_id)) {
	nus_source_failure(parsep->pp_srcp, 0, "close doesn't match: %s", name);
	return;
    }

    nus_op_id_t close_ops = psp->ps_close_ops;
    pin_cur_rule_t close_rule = psp->ps_rule;
    nus_node_id_t context_node = psp->ps_atom;
    if (psp->ps_doc_context && psp->ps_node != NULL)
	context_node = psp->ps_node->nn_parent;
    nus_action_type_t popped_action = psp->ps_action;
    unsigned popped_emit = psp->ps_emit;
    pin_istack_t closed = *psp;
    bzero(psp, sizeof(*psp));
    pin_insert_pop(pip);

    /* K, or an element above it, has closed: the input set is complete */
    pin_parse_late_close(parsep, &closed, pip->pin_depth + 1u);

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
    if (!nus_op_id_is_null(close_ops)) {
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
				 closed.ps_node->nn_parent);
	}

	pin_exec_run(&parsep->pp_exec, parsep, close_ops, context_node,
		     &close_rule);
	pin_insert_release(parsep, &closed);
	return;
    }

    /*
     * Body FSM: a streaming for-each's item has closed.  pbf_copy_depth
     * is the input depth of the matched element.
     */
    pin_body_exec_t *body = &pip->pin_body;
    if (body->pbe_depth > 0) {
	pin_body_frame_t *bfp = &body->pbe_stack[body->pbe_depth - 1];
	if (bfp->pbf_mode == PBMODE_FOR_EACH_ITEM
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
			 nus_op_id(bfp->pbf_stream_ops), context_node, NULL);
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
		nus_node_type_t type)
{
    pin_insert_text_flags(parsep, data, len, type, 0, BACK_DATA_TYPE_NONE);
}

void
pin_insert_text_typed (pin_parse_t *parsep, const char *data, size_t len,
		       nus_node_type_t type, back_data_type_t data_type)
{
    pin_insert_text_flags(parsep, data, len, type, 0, data_type);
}

/* pin_insert_text_typed(), written unescaped if "noesc" */
void
pin_insert_text_esc (pin_parse_t *parsep, const char *data, size_t len,
		     nus_node_type_t type, back_data_type_t data_type,
		     nus_boolean_t noesc)
{
    pin_insert_text_flags(parsep, data, len, type,
			  noesc ? PIN_IOF_NOESC : 0, data_type);
}

/*
 * The data type goes only to the output: input text has none, and
 * the store of retained input doesn't record one.
 */
static void
pin_insert_text_flags (pin_parse_t *parsep, const char *data, size_t len,
		       nus_node_type_t type, unsigned flags,
		       back_data_type_t data_type)
{
    if (parsep->pp_capture > 0) {
	/* Redirect text to capture buffer (for comment/PI/message bodies) */
	int newlen = parsep->pp_cap_len + (int) len;
	if (newlen >= parsep->pp_cap_size) {
	    int newsize = parsep->pp_cap_size ? parsep->pp_cap_size * 2 : 64;
	    while (newsize <= newlen)
		newsize *= 2;
	    char *nd = xo_realloc(parsep->pp_cap_data, (size_t) newsize);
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
    pa_arb_t *prp = pip->pin_tree->nt_workspace->nw_textpool;
    pa_arb_atom_t data_atom = pa_arb_alloc(prp, len + 1);
    char *cp = pa_arb_atom_addr(prp, data_atom);

    if (cp == NULL)
	return;

    memcpy(cp, data, len);
    cp[len] = '\0';

    nus_boolean_t sent = (pin_parse_emit_writer(parsep,
						pin_insert_top_frame(pip))
			  != NULL);

    /* Input text, held while its element's children wait */
    nus_boolean_t held = ((flags & PIN_IOF_INPUT)
			  && pin_insert_input_frame(pip)->ps_late_defer);
    if (held)
	sent = FALSE;

    /*
     * A comment or PI is part of a copy, but not of the text the
     * built-in templates or value-of pass through.
     */
    if (sent && (flags & PIN_IOF_MISC)) {
	pin_istack_t *inp = pin_insert_input_frame(pip);
	unsigned both = PSE_CONTENT | PSE_OPEN;
	if (pin_insert_top_is_output(pip)
		|| ((inp->ps_emit & both) != both
		    && inp->ps_stream_read != PSR_NODES))
	    sent = FALSE;
    }

    if (sent)
	pin_insert_emit_text(parsep, cp, len, type, data_type,
			     (flags & PIN_IOF_NOESC)
			     ? NUS_OUTPUT_TEXT_NOESC : 0);

    /*
     * Output text, and content of an output element, isn't kept; a
     * stylesheet's output isn't, even with no destination, since its
     * store result is the input it kept.  Neither is text in an
     * element that will be freed at its close.
     * Input text the late globals read is kept until they're built,
     * and so is misc in their values, when something reads it.
     */
    pin_rulebook_t *rb = parsep->pp_rulebook;
    nus_boolean_t late = FALSE;
    if (flags & PIN_IOF_INPUT) {
        nus_boolean_t in_value = (pin_insert_input_frame(pip)->ps_late_keep
                                  == PIN_LATE_ALL);
        if (!(flags & PIN_IOF_MISC))
            late = (held || in_value);
        else
            late = (in_value && rb && rb->prb_late_misc);
    }
    nus_boolean_t output = (!(flags & PIN_IOF_INPUT)
                            && (sent || (rb && rb->prb_stylesheet)));
    if (!late && (output
                  || pin_insert_top_is_output(pip)
                  || !pin_insert_retained(parsep, pin_insert_input_frame(pip))
                  || ((flags & PIN_IOF_MISC)
                      && !pin_insert_misc_kept(parsep,
                                               pin_insert_input_frame(pip))))) {
	pa_arb_free_atom(prp, data_atom);
	return;
    }

    nus_node_id_t node_atom;
    node_atom = pin_insert_node(pip, "pin_insert_text", data, len,
			       type, nus_name_id_null_atom(), pa_arb_atom_of(data_atom));
    if (nus_node_id_is_null(node_atom)) {
	pa_arb_free_atom(prp, data_atom);
	return;
    }

    if (flags & PIN_IOF_NOESC) {
	nus_node_t *nodep = nus_node_addr(pip->pin_tree->nt_workspace,
					  node_atom);
	if (nodep)
	    nodep->nn_flags |= NNF_NOESC;
    }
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
	pin_insert_text(parsep, data, (size_t) len, NUS_TYPE_COMMENT);
    } else if (mode == 3) {
	/* xsl:processing-instruction: "target\ncontent" format */
	nus_workspace_t *pwp = pin_parse_workspace(parsep);
	nus_name_id_t nid = nus_name_id(parsep->pp_cap_name);
	const char *target = nus_namepool_string(pwp, nid);
	if (target) {
	    size_t tlen = strlen(target);
	    size_t total = tlen + 1 + (size_t) len;
	    char *buf = xo_realloc(NULL, total + 1);
	    if (buf) {
		memcpy(buf, target, tlen);
		buf[tlen] = '\n';
		memcpy(buf + tlen + 1, data, (size_t) len);
		buf[total] = '\0';
		pin_insert_text(parsep, buf, total, NUS_TYPE_PI);
		xo_free(buf);
	    }
	}
    }
}

/*
 * For-each helpers
 */

/*
 * Append the value of global variable "name" (nlen bytes, without the
 * '$') to "bufp": its binding, made when the globals were built, or
 * else the literal value the rulebook keeps.
 */
static void
pin_body_var_append (pin_parse_t *parsep, const char *name, size_t nlen,
		     xo_buffer_t *bufp)
{
    char nbuf[nlen + 1];
    memcpy(nbuf, name, nlen);
    nbuf[nlen] = '\0';

    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    nus_name_id_t nid = nus_namepool_atom(pwp, nbuf, FALSE);
    if (nus_name_id_is_null(nid))
	return;

    xo_buffer_t vbuf;
    xo_buf_init(&vbuf);
    const char *val = pin_exec_var_string(&parsep->pp_exec, pwp,
					  nus_name_id_atom_of(nid), &vbuf);
    if (val == NULL && parsep->pp_rulebook) {
	nus_name_id_t gval = pin_rulebook_global_find(parsep->pp_rulebook,
						      nid);
	if (!nus_name_id_is_null(gval))
	    val = nus_namepool_string(pwp, gval);
    }

    if (val)
	xo_buf_append_str(bufp, val);
    xo_buf_cleanup(&vbuf);
}

/*
 * Free heap storage owned by a body frame.  Called before pbe_depth is
 * decremented so the frame can be reused (zeroed) on the next push.
 */
static void
pin_body_frame_cleanup (pin_body_frame_t *bfp)
{
    xo_free(bfp->pbf_attribs_owned);
    bfp->pbf_attribs_owned = NULL;
}

/*
 * Make a fragment holding a copy of the matched element, with its
 * attributes but no content, as the context node for an AVT's
 * program: the element isn't in the store when its body runs at its
 * open.  Returns the copy, setting *rootp to the fragment's root for
 * nus_output_store_free_root(), or the null id.
 */
static nus_node_id_t
pin_body_ctx_make (pin_parse_t *parsep, pin_body_frame_t *bfp,
		   nus_node_id_t *rootp)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    const char *name = pin_parse_namepool_string(parsep, bfp->pbf_match_name);
    nus_node_id_t root = nus_output_store_root(pwp);
    nus_output_t sink = { .no_funcs = NULL };

    *rootp = root;
    if (nus_node_id_is_null(root))
	return root;

    if (nus_output_store_init(&sink, pwp, root) < 0)
	return nus_node_id_null_atom();

    const nus_output_funcs_t *funcs = sink.no_funcs;
    void *opaque = sink.no_opaque;
    char *copy = bfp->pbf_match_attribs
	? pin_strdup(bfp->pbf_match_attribs) : NULL;

    (void) funcs->nof_open(opaque, NULL, NULL, name ? name : "", 0);

    char *content = copy;
    char *endp = copy ? copy + strlen(copy) : NULL;
    while (content) {
	char *aname, *value;
	size_t namelen, valuelen;

	if (pin_parse_next_attrib(&content, endp, &aname, &namelen,
				  &value, &valuelen) != NULL
		|| content == NULL)
	    break;

	aname[namelen] = '\0';
	if (strncmp(aname, "xmlns", 5) == 0
		&& (aname[5] == '\0' || aname[5] == ':'))
	    continue;

	/* The raw string is escaped; the program sees decoded values */
	valuelen = nus_source_unescape(NULL, value, valuelen);
	value[valuelen] = '\0';
	(void) funcs->nof_attrib(opaque, NULL, NULL, aname, value);
    }

    (void) funcs->nof_close(opaque, NULL, NULL, name ? name : "");
    nus_output_free(&sink);
    xo_free(copy);

    nus_node_t *rootnp = nus_node_addr(pwp, root);
    return rootnp ? nus_node_child(rootnp) : nus_node_id_null_atom();
}

/* Append str to bufp, escaped for an attribute string if "escape" */
static void
pin_body_avt_append (xo_buffer_t *bufp, const char *str, size_t len,
		     nus_boolean_t escape)
{
    const char *run = str;
    const char *ep = str + len;

    for (const char *cp = str; escape && cp < ep; cp++) {
	const char *esc = nus_output_escape_char((unsigned char) *cp, 1);
	if (esc == NULL)
	    continue;

	xo_buf_append(bufp, run, cp - run);
	xo_buf_append_str(bufp, esc);
	run = cp + 1;
    }

    xo_buf_append(bufp, run, ep - run);
}

/*
 * Expand an attribute value template (AVT) string: {$var} is the
 * global variable's value, {@name} the matched element's attribute,
 * and {#N} the value of eval program N (see pin_compile_body_avt()),
 * run against a copy of the matched element.  When "escape" is set,
 * tmpl is an escaped attribute string, and the values are escaped to
 * match.  Returns a newly-allocated string (caller must free), or
 * NULL on allocation failure.
 */
static char *
pin_body_avt_expand (pin_parse_t *parsep, pin_body_frame_t *bfp,
		     const char *tmpl, nus_boolean_t escape)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    nus_node_id_t root = nus_node_id_null_atom();
    nus_node_id_t ctx = nus_node_id_null_atom();
    xo_buffer_t buf, vbuf;
    const char *p = tmpl;

    xo_buf_init(&buf);
    xo_buf_init(&vbuf);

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

	xo_buf_reset(&vbuf);
	if (expr[0] == '$') {
	    pin_body_var_append(parsep, expr + 1, elen - 1, &vbuf);

	} else if (expr[0] == '@') {
	    /*
	     * {@name}: the matched element isn't retained (a streaming
	     * for-each), but its attribute string is saved in the frame.
	     * That string is escaped; the value is decoded.
	     */
	    char *aname = pin_strndup(expr + 1, elen - 1);
	    size_t vlen = 0;
	    const char *aval = aname
		? pin_body_find_attrib(bfp->pbf_match_attribs, aname, &vlen)
		: NULL;
	    char *dval = (aval && vlen > 0) ? pin_strndup(aval, vlen) : NULL;
	    if (dval) {
		vlen = nus_source_unescape(NULL, dval, vlen);
		xo_buf_append(&vbuf, dval, (ssize_t) vlen);
	    }
	    xo_free(dval);
	    xo_free(aname);

	} else if (expr[0] == '#' && parsep->pp_rulebook) {
	    if (nus_node_id_is_null(root))
		ctx = pin_body_ctx_make(parsep, bfp, &root);

	    pin_exec_marks_t marks;
	    pin_exec_marks_save(&parsep->pp_exec, &marks);
	    char *val = pin_exec_eval_string(parsep->pp_rulebook,
					     &parsep->pp_exec,
					     (uint32_t) strtoul(expr + 1,
								NULL, 10),
					     ctx, 1, 1);
	    pin_exec_marks_restore(&parsep->pp_exec, parsep, &marks);
	    xo_buf_append_str(&vbuf, val);
	    xo_free(val);
	}

	pin_body_avt_append(&buf, xo_buf_data(&vbuf, 0), xo_buf_offset(&vbuf),
			    escape);
    }

    if (!nus_node_id_is_null(root))
	nus_output_store_free_root(pwp, root);

    xo_buf_append(&buf, "", 1);
    char *res = pin_strdup(xo_buf_data(&buf, 0));
    xo_buf_cleanup(&buf);
    xo_buf_cleanup(&vbuf);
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
	xname = pin_body_avt_expand(parsep, bfp, name, FALSE);
    if (bfp && avt && *avt)
	xval = pin_body_avt_expand(parsep, bfp, avt, FALSE);

    const char *aname = xname ? xname : name;
    if (*aname != '\0')
	pin_insert_attrib_pair(parsep, aname, xval ? xval : "");

    xo_free(xname);
    xo_free(xval);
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
    nus_workspace_t *pwp = pip->pin_tree->nt_workspace;

    if (prefix == NULL || uri == NULL)
	prefix = uri = NULL;

    if (pin_insert_top_is_output(pip)) {
	pin_insert_emit_attrib(parsep, prefix, uri, name, value);
	return;
    }

    nus_name_id_t name_id = nus_namepool_atom(pwp, name, TRUE);
    if (nus_name_id_is_null(name_id))
	return;

    nus_ns_map_id_t ns_id = nus_ns_map_id_null_atom();
    if (prefix) {
	ns_id = nus_ns_find(pwp, prefix, uri, TRUE);
	if (nus_ns_map_id_is_null(ns_id))
	    return;
    }

    size_t vlen = strlen(value);
    pa_arb_t *prp = pwp->nw_textpool;
    pa_arb_atom_t val_atom = pa_arb_alloc(prp, vlen + 1);
    char *cp = pa_arb_atom_addr(prp, val_atom);
    if (cp == NULL)
	return;
    memcpy(cp, value, vlen);
    cp[vlen] = '\0';

    nus_node_id_t node_atom = pin_insert_node(pip, "pin_insert_attrib_ns",
					      name, strlen(name),
					      NUS_TYPE_ATTRIB, name_id,
					      pa_arb_atom_of(val_atom));
    if (nus_node_id_is_null(node_atom)) {
	pa_arb_free_atom(prp, val_atom);
	return;
    }

    if (prefix) {
	nus_node_t *nodep = nus_node_addr(pwp, node_atom);
	if (nodep)
	    nus_node_set_ns_map(nodep, ns_id);
    }

    pin_istack_t *psp = &pip->pin_stack[pip->pin_depth];
    if (psp->ps_node)
	psp->ps_node->nn_flags |= NNF_ATTRIBS_PRESENT;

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
    nus_output_writer_t *wrp = pin_parse_emit_writer(parsep,
				    pin_insert_top_frame(parsep->pp_insert));
    char name[32] = "ns_1";

    for (unsigned n = 1; wrp; n++) {
	const char *cp = nus_output_ns_lookup(wrp, name);
	if (cp == NULL || strcmp(cp, uri) == 0)
	    break;
	snprintf(name, sizeof(name), "ns_1_%u", n);
    }

    if (wrp && wrp->nwr_attribs_open)
	nus_output_ns(wrp, name, uri);

    xo_buf_reset(xbp);
    xo_buf_append_str(xbp, name);
    xo_buf_force_nul(xbp);
    return xo_buf_data(xbp, 0);
}

/*
 * The template's streaming copy-of or value-of (see
 * pin_template_stream_self()): open the matched element so that its
 * content goes to the output as it arrives, without dispatch (see
 * ps_stream_read).  For copy-of ".", the element is copied; for
 * value-of ".", it is a pass, and only its text goes out; for copy-of
 * of a child step, it is a pass, and only the children the step
 * selects are copied.  For match="/", the matched element is the root
 * element.  Returns TRUE if the body must pause until the element's
 * close, which then resumes with what follows the reader.
 */
static nus_boolean_t
pin_body_stream_self (pin_parse_t *parsep, pin_body_frame_t *bfp,
		      nus_body_instr_t *instr)
{
    pin_insert_t *pip = parsep->pp_insert;

    if (!bfp->pbf_at_open)
	return FALSE;

    const char *match_str = pin_parse_namepool_string(parsep,
						      bfp->pbf_match_name);
    if (match_str == NULL)
	return FALSE;

    /*
     * What follows runs at the matched element's close, when the
     * parser's attribute string is long gone.
     */
    if (bfp->pbf_match_attribs && bfp->pbf_attribs_owned == NULL) {
	bfp->pbf_attribs_owned = pin_strdup(bfp->pbf_match_attribs);
	bfp->pbf_match_attribs = bfp->pbf_attribs_owned;
    }

    nus_depth_t depth = pip->pin_depth;
    uint8_t mark;
    nus_boolean_t self = (nus_name_id_is_null(instr->nbi_select)
			  && instr->nbi_filter_idx != PIN_COPY_NODES);
    nus_boolean_t drop = FALSE;

    if (instr->nbi_type == BIA_COPY_OF && !self && bfp->pbf_doc_context) {
	/*
	 * For match="/", the one child is the root element, opening
	 * now: copy it as for "." if the step selects it, else drop it.
	 * The step is matched as pin_parse_stream_read_open() matches
	 * a child, from its parent's depth.
	 */
	self = (instr->nbi_filter_idx == PIN_COPY_NODES);
	if (!self) {
	    char *ap = bfp->pbf_match_attribs
		? pin_strdup(bfp->pbf_match_attribs) : NULL;
	    bool dns = pin_parse_open_dns(parsep, ap);
	    xo_free(ap);

	    char qbuf[256];
	    const char *filtp = pin_parse_filter_name(qbuf, sizeof(qbuf),
					bfp->pbf_match_prefix, match_str, dns);
	    bfp->pbf_stream_select = instr->nbi_select;
	    bfp->pbf_stream_steps = 1;
	    bfp->pbf_copy_depth = depth;
	    self = (pin_body_stream_step(parsep, bfp, filtp) == 1);
	    drop = !self;
	}
    }

    if (instr->nbi_type == BIA_VALUE_SELF) {
	pin_body_open_match(parsep, bfp);
	mark = PSR_TEXT;
	bfp->pbf_mode = PBMODE_VALUE_STREAM;

    } else if (drop) {
	pin_insert_open_discard(parsep, bfp->pbf_match_name,
				bfp->pbf_match_prefix, match_str,
				bfp->pbf_match_attribs,
				pin_insert_input_frame(pip)->ps_statep);
	bfp->pbf_match_framed = (pip->pin_depth > depth);
	mark = PSR_DROP;
	bfp->pbf_mode = PBMODE_COPY_STREAM;

    } else if (self) {
	/* The open extracts the attributes in place, so use a copy */
	char *copy = bfp->pbf_match_attribs
	    ? pin_strdup(bfp->pbf_match_attribs) : NULL;
	pin_insert_open_flags(parsep, bfp->pbf_match_name,
			      bfp->pbf_match_prefix, match_str, copy,
			      PIA_SAVE_ATTRIB, PIN_IOF_INPUT | PIN_IOF_COPY);
	xo_free(copy);
	bfp->pbf_match_framed = (pip->pin_depth > depth);
	mark = PSR_COPY;
	bfp->pbf_mode = PBMODE_COPY_STREAM;

    } else {
	pin_body_open_match(parsep, bfp);
	mark = (instr->nbi_filter_idx == PIN_COPY_NODES)
	    ? PSR_NODES : PSR_CHILD;
	bfp->pbf_stream_select = instr->nbi_select;
	bfp->pbf_stream_steps = 1;
	bfp->pbf_mode = PBMODE_COPY_STREAM;
    }

    bfp->pbf_copy_depth = pip->pin_depth;
    if (pip->pin_depth > depth)
	pin_insert_input_frame(pip)->ps_stream_read = mark;

    return TRUE;
}

/*
 * Execute body instructions while in PBMODE_EXEC mode.
 * Returns when the instruction list is exhausted (body frame popped) or
 * when a BIA_FOR_EACH is reached (mode switches to PBMODE_FOR_EACH_STREAM).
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

	nus_body_instr_id_t pc = bfp->pbf_pc;
	if (nus_body_instr_id_is_null(pc)) {
	    /* End of instruction list; body complete */
	    pin_body_frame_cleanup(bfp);
	    body->pbe_depth -= 1;
	    continue;		/* Check for parent body frame */
	}

	nus_body_instr_t *instr = pin_body_instr_addr(parsep->pp_rulebook, pc);
	if (instr == NULL) {
	    pin_body_frame_cleanup(bfp);
	    body->pbe_depth -= 1;
	    break;
	}

	bfp->pbf_pc = instr->nbi_next;	/* Advance PC before executing */

	switch (instr->nbi_type) {
	case BIA_EMIT_OPEN: {
	    const char *tag = pin_parse_namepool_string(parsep, instr->nbi_tag);
	    if (tag) {
		char *attribs = NULL;
		nus_action_type_t act = PIA_SAVE;
		if (!nus_name_id_is_null(instr->nbi_text)) {
		    /* AVT template: expand {$var} references */
		    const char *avt = pin_parse_namepool_string(parsep, instr->nbi_text);
		    if (avt && *avt) {
			attribs = pin_body_avt_expand(parsep, bfp, avt, TRUE);
			act = PIA_SAVE_ATTRIB;
		    }
		} else if (!nus_name_id_is_null(instr->nbi_select)) {
		    const char *astr = pin_parse_namepool_string(parsep,
							    instr->nbi_select);
		    if (astr && *astr) {
			attribs = pin_strdup(astr);
			act = PIA_SAVE_ATTRIB;
		    }
		}
		pin_insert_open(parsep, instr->nbi_tag,
				pin_parse_namepool_string(parsep,
							  instr->nbi_prefix),
				tag, attribs, act);
		xo_free(attribs);
	    }
	    break;
	}
	case BIA_EMIT_TEXT: {
	    const char *text = pin_parse_namepool_string(parsep, instr->nbi_text);
	    if (text)
		pin_insert_text(parsep, text, strlen(text), NUS_TYPE_TEXT);
	    break;
	}
	case BIA_EMIT_CLOSE: {
	    const char *tag = pin_parse_namepool_string(parsep, instr->nbi_tag);
	    if (tag)
		pin_insert_close(parsep, NULL, tag);
	    break;
	}
	case BIA_VALUE_OF: {
	    /*
	     * select="@attr": emit the named attribute value from the
	     * matched element as text.  Any other select is the AVT
	     * "{select}" in nbi_text.
	     */
	    if (!nus_name_id_is_null(instr->nbi_text)) {
		const char *avt = pin_parse_namepool_string(parsep,
							    instr->nbi_text);
		char *val = avt ? pin_body_avt_expand(parsep, bfp, avt, FALSE)
		    : NULL;
		if (val && *val)
		    pin_insert_text(parsep, val, strlen(val), NUS_TYPE_TEXT);
		xo_free(val);
		break;
	    }

	    const char *aname = pin_parse_namepool_string(parsep,
							  instr->nbi_select);
	    if (aname) {
		size_t vlen = 0;
		const char *aval = pin_body_find_attrib(bfp->pbf_match_attribs,
							aname, &vlen);
		if (aval && vlen > 0)
		    pin_insert_text(parsep, aval, vlen, NUS_TYPE_TEXT);
	    }
	    break;
	}
	case BIA_JUMP:
	    /* Unconditional join point; PC already set to nbi_next above. */
	    break;
	case BIA_GOTO:
	    /* Unconditional jump to nbi_else (used to skip else-branches). */
	    bfp->pbf_pc = instr->nbi_else;
	    break;
	case BIA_IF: {
	    /*
	     * Evaluate the pre-compiled per-instruction filter against the
	     * matched element and its attributes (on demand).  On false, jump
	     * to nbi_else (the BIA_JUMP join point after the true-body).
	     */
	    if (!pin_body_eval_if(parsep, instr, bfp))
		bfp->pbf_pc = instr->nbi_else;
	    break;
	}
	case BIA_ELEMENT_OPEN: {
	    const char *name_expr = !nus_name_id_is_null(instr->nbi_select)
				    ? pin_parse_namepool_string(parsep, instr->nbi_select) : NULL;
	    if (name_expr) {
		pin_body_frame_t *abfp = (body->pbe_depth > 0)
					 ? &body->pbe_stack[body->pbe_depth - 1] : NULL;
		char *tagname = abfp
		    ? pin_body_avt_expand(parsep, abfp, name_expr, FALSE)
		    : pin_strdup(name_expr);
		const char *tag = tagname ? tagname : name_expr;
		nus_name_id_t tag_id = pin_parse_namepool_atom(parsep, tag);
		char *attribs = NULL;
		nus_action_type_t act = PIA_SAVE;
		if (!nus_name_id_is_null(instr->nbi_text)) {
		    const char *avt = pin_parse_namepool_string(parsep, instr->nbi_text);
		    if (avt && *avt && abfp) {
			attribs = pin_body_avt_expand(parsep, abfp, avt,
						      TRUE);
			act = PIA_SAVE_ATTRIB;
		    }
		}
		pin_insert_open(parsep, tag_id, NULL, tag, attribs, act);
		xo_free(attribs);
		xo_free(tagname);
	    }
	    break;
	}
	case BIA_ELEMENT_CLOSE: {
	    nus_name_id_t top_name = pin_insert_top_name(pip);
	    if (!nus_name_id_is_null(top_name)) {
		nus_workspace_t *pwp = pin_parse_workspace(parsep);
		const char *tag = nus_namepool_string(pwp, top_name);
		if (tag)
		    pin_insert_close(parsep, NULL, tag);
	    }
	    break;
	}
	case BIA_ATTRIB: {
	    const char *aname = !nus_name_id_is_null(instr->nbi_tag)
				? pin_parse_namepool_string(parsep, instr->nbi_tag) : NULL;
	    if (aname) {
		const char *avt = !nus_name_id_is_null(instr->nbi_text)
		    ? pin_parse_namepool_string(parsep, instr->nbi_text) : NULL;
		pin_body_frame_t *abfp = (body->pbe_depth > 0)
		    ? &body->pbe_stack[body->pbe_depth - 1] : NULL;
		pin_body_emit_attrib(parsep, abfp, aname, avt);
	    }
	    break;
	}
	case BIA_FOR_EACH: {
	    /*
	     * The template's streaming for-each (see pin_compile_body_r):
	     * don't retain the matched element's content.  Switch to
	     * PBMODE_FOR_EACH_STREAM, which keeps one selected child at a
	     * time and runs the body's ops (nbi_filter_idx) as each one
	     * closes.  The PC already points past the for-each, so the
	     * matched element's close resumes with what follows it.
	     */
	    pin_body_open_match(parsep, bfp);
	    bfp->pbf_copy_depth = pip->pin_depth;
	    bfp->pbf_position = 0;
	    bfp->pbf_stream_ops = instr->nbi_filter_idx;
	    bfp->pbf_keep_root = instr->nbi_eval_idx;
	    bfp->pbf_misc_root = instr->nbi_misc;
	    bfp->pbf_stream_select = instr->nbi_select;
	    bfp->pbf_stream_steps = 1;
	    const char *ssel = pin_parse_namepool_string(parsep,
							 instr->nbi_select);
	    for (const char *cp = ssel; cp && *cp; cp++) {
		if (*cp == '/')
		    bfp->pbf_stream_steps += 1;
	    }
	    /*
	     * Instructions after the loop run at the matched element's
	     * close, when the parser's attribute string is long gone.
	     */
	    if (bfp->pbf_match_attribs && bfp->pbf_attribs_owned == NULL) {
		bfp->pbf_attribs_owned = pin_strdup(bfp->pbf_match_attribs);
		bfp->pbf_match_attribs = bfp->pbf_attribs_owned;
	    }
	    bfp->pbf_mode = PBMODE_FOR_EACH_STREAM;
	    return;		/* Pause; resume on matched element CLOSE */
	}
	case BIA_APPLY:
	    /*
	     * The template's streaming apply-templates (see
	     * pin_template_stream_apply()): open the matched element as a
	     * pass, so each child is dispatched as it opens and its text
	     * is copied, as the built-in template does.  For match="/",
	     * the root element is dispatched as usual (pp_root_dispatch).
	     * What follows runs at the element's close, when the parser's
	     * attribute string is long gone.
	     */
	    if (bfp->pbf_match_attribs && bfp->pbf_attribs_owned == NULL) {
		bfp->pbf_attribs_owned = pin_strdup(bfp->pbf_match_attribs);
		bfp->pbf_match_attribs = bfp->pbf_attribs_owned;
	    }
	    if (bfp->pbf_doc_context)
		parsep->pp_root_dispatch = 1;
	    else {
		pin_body_open_match(parsep, bfp);
		bfp->pbf_copy_depth = pip->pin_depth;
	    }
	    bfp->pbf_mode = PBMODE_APPLY_STREAM;
	    return;		/* Pause; resume on matched element CLOSE */

	case BIA_COPY_OF:
	case BIA_VALUE_SELF:
	    if (!pin_body_stream_self(parsep, bfp, instr))
		break;		/* Resumed: the element has closed */
	    return;		/* Pause; resume on matched element CLOSE */

	case BIA_MESSAGE_OPEN:
	    pin_capture_start(parsep, 1, 0);
	    break;
	case BIA_MESSAGE_CLOSE:
	    pin_capture_flush(parsep);
	    if (!nus_name_id_is_null(instr->nbi_tag))
		exit(1);
	    break;
	case BIA_COMMENT_OPEN:
	    pin_capture_start(parsep, 2, 0);
	    break;
	case BIA_COMMENT_CLOSE:
	    pin_capture_flush(parsep);
	    break;
	default:
	    break;
	}
    }
}

/*
 * Open an element below one a streaming copy-of or value-of reads
 * (see ps_stream_read), without dispatch.  "filtp" is its name for
 * the filter, which is walked as for any element.
 */
static void
pin_parse_stream_read_open (pin_parse_t *parsep, nus_name_id_t name_id,
			    const char *prefix, const char *name,
			    char *attribs, const char *filtp)
{
    pin_insert_t *pip = parsep->pp_insert;
    pin_istack_t *inp = pin_insert_input_frame(pip);
    uint8_t psr = inp->ps_stream_read;
    nus_rstate_t *statep = inp->ps_statep;

    xo_filter_t *filter = pin_parse_current_filter(parsep);
    if (filter) {
	pin_filter_set_attribs(filter, attribs);
	xo_filter_walk_open(NULL, filter, filtp, -1);
    }

    if (psr == PSR_COPY) {
	pin_insert_open_flags(parsep, name_id, prefix, name, attribs,
			      PIA_SAVE_ATTRIB, PIN_IOF_INPUT);
	return;
    }

    if (psr == PSR_TEXT) {
	pin_insert_open_pass(parsep, name_id, prefix, name, attribs);
	return;
    }

    nus_boolean_t copy = (psr == PSR_NODES);
    if (psr == PSR_CHILD) {
	pin_body_exec_t *body = &pip->pin_body;
	pin_body_frame_t *bfp = (body->pbe_depth > 0)
	    ? &body->pbe_stack[body->pbe_depth - 1] : NULL;
	copy = (bfp && bfp->pbf_mode == PBMODE_COPY_STREAM
		&& pin_body_stream_step(parsep, bfp, filtp) == 1);
    }

    nus_depth_t depth = pip->pin_depth;
    if (copy)
	pin_insert_open_flags(parsep, name_id, prefix, name, attribs,
			      PIA_SAVE_ATTRIB, PIN_IOF_INPUT | PIN_IOF_COPY);
    else
	pin_insert_open_discard(parsep, name_id, prefix, name, attribs,
				statep);

    if (pip->pin_depth > depth)
	pin_insert_input_frame(pip)->ps_stream_read
	    = copy ? PSR_COPY : PSR_DROP;
}

/*
 * Return TRUE if rulep's mode (nr_mode) matches the context's current mode.
 * Both NULL/PA_NULL_ATOM -> default-mode match.
 */
static int
pin_parse_mode_matches (pin_parse_t *parsep, nus_rule_t *rulep)
{
    const char *ctx_mode = parsep->pp_context.pctx_mode;
    nus_name_id_t rule_mode = rulep->nr_mode;

    if (ctx_mode == NULL || ctx_mode[0] == '\0') {
	/* Context is default mode: match only default-mode rules */
	return nus_name_id_is_null(rule_mode);
    }

    if (nus_name_id_is_null(rule_mode))
	return FALSE;	/* Rule is default mode; context is not */

    /* Look up context mode in namepool without creating it */
    nus_name_id_t ctx_id = nus_namepool_atom(pin_parse_workspace(parsep),
					     ctx_mode, FALSE);
    return (!nus_name_id_is_null(ctx_id) && nus_name_id_equal(ctx_id, rule_mode));
}

static void
pin_parse_handle_rule (pin_parse_t *parsep, nus_name_id_t name_id,
		      const char *prefix UNUSED, const char *name,
		      char *attribs, nus_rule_t *prp)
{
    pin_insert_t *pip = parsep->pp_insert;
    nus_action_type_t act = prp->nr_action;
    nus_name_id_t use_tag = prp->nr_use_tag;
    nus_name_id_t save_name_id = name_id;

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
     * match="/" fires at the root element's open, but its context is
     * the document node above it.
     */
    pin_rulebook_t *rb = parsep->pp_rulebook;
    nus_boolean_t doc_context = (rb != NULL
	    && !nus_rule_id_is_null(rb->prb_root_rule)
	    && nus_name_id_is_null(rb->prb_root_name)
	    && prp == pin_rulebook_rule(rb, rb->prb_root_rule));

    /*
     * A rule with both ops and a streaming body (apply-templates,
     * copy-of or value-of) runs the body only when the stylesheet
     * allows it (prb_apply_stream, prb_self_stream).
     */
    nus_boolean_t use_body = !nus_body_instr_id_is_null(prp->nr_body);
    if (use_body && (prp->nr_flags & PRF_STREAM_APPLY)
	    && (rb == NULL || !rb->prb_apply_stream))
	use_body = FALSE;
    if (use_body && (prp->nr_flags & PRF_STREAM_SELF)
	    && (rb == NULL || !rb->prb_self_stream))
	use_body = FALSE;

    /*
     * Its body reads a late global that isn't built yet.  Only the
     * elements on the globals' input path dispatch live while they
     * wait, and those close after the globals are built, so run it as
     * ops at its close, over its retained subtree.
     */
    nus_rule_t late_rule;
    if (use_body && (prp->nr_flags & PRF_LATE_SELF)
	    && pin_parse_late_waiting(parsep, prp->nr_late_groups)
	    && !nus_op_id_is_null(prp->nr_tree_ops)
	    && nus_rstate_id_is_null(prp->nr_new_state)) {
	late_rule = *prp;
	late_rule.nr_close_ops = prp->nr_tree_ops;
	prp = &late_rule;
	use_body = FALSE;
    }

    /*
     * Op-dispatch path: retain the element as context for the op sequence
     * that executes on CLOSE.  It is freed, with its descendants, once
     * the ops have run.  Op-emitted nodes go at the parent's depth.
     */
    if (!nus_op_id_is_null(prp->nr_close_ops) && !use_body
	    && nus_rstate_id_is_null(prp->nr_new_state)) {
	pin_insert_open_flags(parsep, name_id, prefix, name, attribs,
			      PIA_SAVE_ATTRIB, PIN_IOF_RETAIN);
	pin_istack_t *new_frame = &pip->pin_stack[pip->pin_depth];
	new_frame->ps_close_ops = prp->nr_close_ops;
	new_frame->ps_rule.pcr_mode = prp->nr_mode;
	new_frame->ps_rule.pcr_prec = prp->nr_import_prec;
	new_frame->ps_rule.pcr_set = 1;
	new_frame->ps_context_retain = 1;
	new_frame->ps_doc_context = doc_context;

	/* match="/"'s set is rooted at the document, above us */
	pin_insert_misc_merge(rb, new_frame, doc_context
			      ? pin_insert_misc_child(rb, prp->nr_misc, name_id)
			      : prp->nr_misc);
	return;
    }

    /*
     * Body FSM path: if the rule has a compiled body instruction list,
     * push a body frame, run the FSM, and return.  The simple nr_action
     * dispatch below is bypassed.
     */
    if (use_body) {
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
	    bfp->pbf_pc = prp->nr_body;
	    bfp->pbf_mode = PBMODE_EXEC;
	    bfp->pbf_match_name = name_id;
	    bfp->pbf_match_prefix = prefix;
	    bfp->pbf_match_attribs = attribs;
	    bfp->pbf_at_open = 1;
	    bfp->pbf_doc_context = doc_context;
	    body->pbe_depth += 1;
	}

	pin_body_exec_advance(parsep);

	if (body->pbe_depth > initial_depth)
	    body->pbe_stack[initial_depth].pbf_at_open = 0;

	/*
	 * If the body completed without reaching its for-each (an
	 * xsl:if skipped it), push a phantom DISCARD frame so the
	 * matched element's content and close tag are absorbed.
	 */
	if (body->pbe_depth == initial_depth)
	    pin_insert_open_discard(parsep, save_name_id, prefix, name,
				    attribs,
				    pip->pin_stack[pip->pin_depth].ps_statep);

	return;
    }

    /* Use a different tag if directed */
    if (!nus_name_id_is_null(use_tag))
	name_id = use_tag;

    switch (act) {
    case PIA_SAVE:
    case PIA_SAVE_ATSTR:
    case PIA_SAVE_ATTRIB:
    case PIA_EMIT:
	pin_insert_open_flags(parsep, name_id, prefix, name, attribs, act,
			      PIN_IOF_INPUT);

	/* Apply rulebook state transition if directed */
	if (!nus_rstate_id_is_null(prp->nr_new_state) && parsep->pp_rulebook) {
	    pin_istack_t *new_frame = &pip->pin_stack[pip->pin_depth];
	    new_frame->ps_statep = pin_rstate_element(parsep->pp_rulebook,
						     prp->nr_new_state);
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
	nus_rstate_t *statep = pip->pin_stack[pip->pin_depth].ps_statep;
	if (!nus_rstate_id_is_null(prp->nr_new_state) && parsep->pp_rulebook)
	    statep = pin_rstate_element(parsep->pp_rulebook,
					prp->nr_new_state);
	pin_insert_open_discard(parsep, save_name_id, prefix, name, attribs,
				statep);
	break;

    case PIA_LITERAL: {
	/*
	 * name_id is already the literal element tag (substituted from
	 * nr_use_tag at the top of this function).  Emit <tag>text</tag>
	 * and then push a phantom DISCARD frame to swallow the matched
	 * element's content and closing tag from the input stream.
	 */
	const char *emit_tag_str = pin_parse_namepool_string(parsep, name_id);
	if (emit_tag_str == NULL)
	    break;

	/* Capture parent state before pin_insert_open increments depth */
	nus_rstate_t *parent_statep = pip->pin_stack[pip->pin_depth].ps_statep;

	pin_insert_open(parsep, name_id, NULL, emit_tag_str, NULL, PIA_SAVE);

	if (!nus_name_id_is_null(prp->nr_literal_text)) {
	    const char *text = pin_parse_namepool_string(parsep, prp->nr_literal_text);
	    if (text && *text)
		pin_insert_text(parsep, text, strlen(text), NUS_TYPE_TEXT);
	}

	pin_insert_close(parsep, NULL, emit_tag_str);

	/* The matched element itself is discarded */
	if (!nus_rstate_id_is_null(prp->nr_new_state) && parsep->pp_rulebook)
	    parent_statep = pin_rstate_element(parsep->pp_rulebook,
					       prp->nr_new_state);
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
	 * name_id is already nr_use_tag (the wrapper tag name) from above.
	 * save_name_id is the original matched element name.
	 *
	 * If nr_pre_tag is set, emit <pre_tag>nr_literal_text</pre_tag>
	 * before opening the wrapper.
	 */
	const char *wrap_str = pin_parse_namepool_string(parsep, name_id);
	if (wrap_str == NULL)
	    break;

	if (!nus_name_id_is_null(prp->nr_pre_tag)) {
	    const char *pre_str = pin_parse_namepool_string(parsep, prp->nr_pre_tag);
	    if (pre_str) {
		pin_insert_open(parsep, prp->nr_pre_tag, NULL, pre_str, NULL, PIA_SAVE);
		if (!nus_name_id_is_null(prp->nr_literal_text)) {
		    const char *text = pin_parse_namepool_string(parsep, prp->nr_literal_text);
		    if (text && *text)
			pin_insert_text(parsep, text, strlen(text), NUS_TYPE_TEXT);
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

	if (!nus_rstate_id_is_null(prp->nr_new_state) && parsep->pp_rulebook) {
	    pip->pin_stack[pip->pin_depth].ps_statep =
		pin_rstate_element(parsep->pp_rulebook, prp->nr_new_state);
	}
	break;
    }

    default:
	break;
    }

    if (!nus_name_id_is_null(use_tag) && act != PIA_WRAP) {
	pin_istack_t *psp = &pip->pin_stack[pip->pin_depth];
	psp->ps_old_name = save_name_id;
    }
}

/*
 * A comment or processing instruction ("target" and "rest") in the
 * input.  Inside the root element, it is kept where text is, and is
 * sent when the element it's in is copied to the output (see
 * PIN_IOF_MISC).  The prolog's and epilog's are left out.  For the
 * whitespace stripping, it separates text as an element would.
 */
/*
 * Apply templates to text, a comment or a PI whose element passes its
 * content through (the built-in template, dispatching children as
 * they open), when the parse's mode has a pattern that can match it.
 * The node is stored only while its template runs.  Returns TRUE if
 * it was dispatched.
 */
static nus_boolean_t
pin_parse_node_dispatch (pin_parse_t *parsep, nus_node_type_t type,
			 const char *data, size_t len)
{
    pin_rulebook_t *rb = parsep->pp_rulebook;
    pin_insert_t *pip = parsep->pp_insert;
    unsigned both = PSE_CONTENT | PSE_OPEN;
    nus_boolean_t text = (type == NUS_TYPE_TEXT || type == NUS_TYPE_UNESC);

    if (rb == NULL
	    || (text ? rb->prb_mode_text_count : rb->prb_mode_misc_count) == 0
	    || pin_insert_top_is_output(pip)
	    || pin_parse_emit_writer(parsep, pin_insert_top_frame(pip)) == NULL)
	return FALSE;

    /* A copy writes it; a retained element's templates read it later */
    pin_istack_t *inp = pin_insert_input_frame(pip);
    if (inp->ps_node == NULL || inp->ps_stream_read != PSR_NONE
	    || (inp->ps_emit & both) == both || inp->ps_action == PIA_DISCARD
	    || pin_insert_retained(parsep, inp))
	return FALSE;

    nus_name_id_t mode = pin_parse_current_mode(parsep);
    if (text ? !pin_rulebook_mode_text_find(rb, mode)
	    : !pin_rulebook_mode_misc_find(rb, mode))
	return FALSE;

    pa_arb_t *prp = pip->pin_tree->nt_workspace->nw_textpool;
    pa_arb_atom_t data_atom = pa_arb_alloc(prp, len + 1);
    char *cp = pa_arb_atom_addr(prp, data_atom);
    if (cp == NULL)
	return FALSE;

    memcpy(cp, data, len);
    cp[len] = '\0';

    nus_node_id_t node_atom = pin_insert_node(pip, "pin_parse_node_dispatch",
					      data, len, type,
					      nus_name_id_null_atom(),
					      pa_arb_atom_of(data_atom));
    if (nus_node_id_is_null(node_atom)) {
	pa_arb_free_atom(prp, data_atom);
	return FALSE;
    }

    nus_node_id_t prev_atom = pip->pin_prev_atom;
    nus_node_t *prev_node = pip->pin_prev_node;

    (void) pin_exec_apply_nodes(&parsep->pp_exec, parsep, inp->ps_atom,
				node_atom, mode);

    /* Unlink it again (it is still the last child), unless it's read */
    if (nus_node_id_equal(inp->ps_last_atom, node_atom)
            && inp->ps_late_keep != PIN_LATE_ALL) {
	if (nus_node_id_is_null(prev_atom))
	    nus_node_set_child(inp->ps_node, nus_node_id_null_atom());
	else
	    prev_node->nn_next = inp->ps_atom;

	inp->ps_last_atom = prev_atom;
	inp->ps_last_node = prev_node;
	pin_insert_free_subtree(pip, node_atom);
    }

    return TRUE;
}

/* Input text: its template runs, or it goes where content goes */
static void
pin_parse_text_input (pin_parse_t *parsep, const char *data, size_t len,
		      nus_node_type_t type)
{
    if (!pin_parse_node_dispatch(parsep, type, data, len))
	pin_insert_text_flags(parsep, data, len, type, PIN_IOF_INPUT,
			      BACK_DATA_TYPE_NONE);
}

static void
pin_parse_misc (pin_parse_t *parsep, nus_node_type_t type,
		const char *data, const char *rest)
{
    pin_insert_t *pip = parsep->pp_insert;

    if (pip->pin_depth == 0 || data == NULL)
	return;

    pin_body_exec_t *body = &pip->pin_body;
    if (body->pbe_depth > 0
	    && body->pbe_stack[body->pbe_depth - 1].pbf_mode
	       == PBMODE_FOR_EACH_STREAM)
	return;			/* Not inside an item; see NUS_TYPE_TEXT */

    if (parsep->pp_ws_pending) {
	xo_free(parsep->pp_ws_pending);
	parsep->pp_ws_pending = NULL;
	parsep->pp_ws_pending_len = 0;
    }
    parsep->pp_last_structural = NUS_TYPE_CLOSE;

    if (type == NUS_TYPE_COMMENT) {
	if (!pin_parse_node_dispatch(parsep, type, data, strlen(data)))
	    pin_insert_text_flags(parsep, data, strlen(data), type,
				  PIN_IOF_INPUT | PIN_IOF_MISC,
				  BACK_DATA_TYPE_NONE);
	return;
    }

    /* The store holds a PI as "target\ncontent" */
    size_t tlen = strlen(data);
    size_t rlen = rest ? strlen(rest) : 0;
    size_t total = rest ? tlen + 1 + rlen : tlen;
    char *buf = xo_realloc(NULL, total + 1);
    if (buf == NULL)
	return;

    memcpy(buf, data, tlen);
    if (rest) {
	buf[tlen] = '\n';
	memcpy(buf + tlen + 1, rest, rlen);
    }
    buf[total] = '\0';
    if (!pin_parse_node_dispatch(parsep, type, buf, total))
	pin_insert_text_flags(parsep, buf, total, type,
			      PIN_IOF_INPUT | PIN_IOF_MISC, BACK_DATA_TYPE_NONE);
    xo_free(buf);
}

/*
 * A stylesheet's output goes to stdout when the caller attached no
 * destination, unless PIN_PF_STORE asks for the store as the result.
 * The method is the selector's choice: xsl:output's, else "xml".
 * Without a stylesheet (a rulebook alone, or index mode), the store
 * is the result.
 */
static void
pin_parse_default_output (pin_parse_t *parsep)
{
    pin_rulebook_t *rb = parsep->pp_rulebook;

    if (parsep->pp_dests != NULL || rb == NULL || !rb->prb_stylesheet
	    || pin_parse_flags_isset(parsep, PIN_PF_STORE))
	return;

    nus_output_stream_t stream;
    if (nus_output_stream_file_init(&stream, stdout) < 0
	    || pin_parse_add_output_method(parsep, NULL, &stream, 0) < 0)
	psu_error(NULL, 0, "unable to write the output to stdout");
}

int
pin_parse (pin_parse_t *parsep)
{
    nus_source_t *srcp = parsep->pp_srcp;
    char *data, *rest, *localp;
    char qbuf[256];		/* "prefix:local", for the live filters */
    const char *filtp;		/* Name the live filters see */
    bool dns;			/* Element is in a default namespace */
    nus_node_type_t type;
    nus_boolean_t opt_quiet = PSU_BIT_TEST(parsep->pp_flags, PIN_PF_DEBUG);
    nus_name_id_t name_id;
    nus_rule_t *rulep = NULL;
    pin_insert_t *pip = parsep->pp_insert;

    pin_parse_default_output(parsep);

    if (parsep->pp_dests
	    && parsep->pp_output_state == PIN_OUTPUT_STATE_NONE) {
	parsep->pp_output_state = PIN_OUTPUT_STATE_STARTED;
	nus_output_start(nus_output_stack_top(parsep->pp_dests));
    }

    pin_rulebook_t *prbp = parsep->pp_rulebook;
    if (prbp && !parsep->pp_globals_built && !prbp->prb_globals_late
	    && !nus_op_id_is_null(prbp->prb_global_ops)) {
	parsep->pp_globals_built = 1;
	pin_exec_run_globals(&parsep->pp_exec, parsep, prbp->prb_global_ops,
			     nus_node_id_null_atom());
    }

    /* The late globals have their places from the start */
    if (prbp && !parsep->pp_late_bound && prbp->prb_late_group_count) {
	parsep->pp_late_bound = 1;
	for (uint32_t g = 0; g < prbp->prb_late_group_count; g++)
	    pin_exec_bind_late(&parsep->pp_exec, parsep,
			       prbp->prb_late_groups[g].plg_ops);

        /* Keep their input from the document node down */
        uint32_t late_keep = prbp->prb_late_keep;
        if (late_keep != 0 && late_keep < prbp->prb_keep_count
                && prbp->prb_late_kind != PIN_GLATE_ALL) {
            pip->pin_stack[0].ps_late_keep
                = prbp->prb_keeps[late_keep].pk_all ? PIN_LATE_ALL : late_keep;
            pip->pin_stack[0].ps_late_node = late_keep;
        }
    }

    for (;;) {

	type = nus_source_next_token(srcp, &data, &rest);

	switch (type) {
	case NUS_TYPE_NONE:	/* Unknown type */
	    return 1;

	case NUS_TYPE_EOF:	/* End of file */
	    pin_parse_output_finish(parsep);
	    pin_parse_drop(parsep);
	    if (PSU_BIT_TEST(parsep->pp_flags, PIN_PF_DEBUG))
		psu_log("store high-water mark: %u nodes (%u at end)",
			pip->pin_live_max, pip->pin_live);
	    return 0;

	case NUS_TYPE_FAIL:	/* Failure mode */
	    pin_parse_output_finish(parsep);
	    return -1;

	case NUS_TYPE_TEXT:	/* Text content */
	case NUS_TYPE_CDATA:	/* CDATA section */
	    {
		/*
		 * Text is stored decoded; CDATA content is already.
		 * Input text is typed UNESC.
		 */
		/*
		 * Outside the root element, text can only be the
		 * whitespace around the prolog and epilog, which isn't
		 * part of the document.
		 */
		if (pip->pin_depth == 0)
		    break;

		size_t len = (data && rest) ? (size_t) (rest - data) : 0;
		if (type == NUS_TYPE_TEXT && len > 0)
		    len = nus_source_unescape(srcp, data, len);
		type = NUS_TYPE_UNESC;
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

		    /*
		     * A copy-of of a child step copies no text of the
		     * matched element.  A value-of's text is TEXT.
		     */
		    uint8_t psr = pin_insert_input_frame(pip)->ps_stream_read;
		    if (psr == PSR_CHILD)
			break;
		    if (psr == PSR_TEXT)
			type = NUS_TYPE_TEXT;
		}
		{
		    uint8_t smode = parsep->pp_strip_len > 0
				    ? parsep->pp_strip_stack[parsep->pp_strip_len - 1]
				    : PIN_STRIP_NONE;
		    if (pin_is_ws_only(data, len)) {
			if (smode == PIN_STRIP_DEEP)
			    break;
			if (smode == PIN_STRIP_SHALLOW) {
			    if (parsep->pp_last_structural == NUS_TYPE_CLOSE)
				break;
			    if (parsep->pp_last_structural == NUS_TYPE_OPEN) {
				xo_free(parsep->pp_ws_pending);
				parsep->pp_ws_pending = xo_realloc(NULL, len + 1);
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
			pin_parse_text_input(parsep, parsep->pp_ws_pending,
					     (size_t) parsep->pp_ws_pending_len,
					     NUS_TYPE_TEXT);
			xo_free(parsep->pp_ws_pending);
			parsep->pp_ws_pending = NULL;
			parsep->pp_ws_pending_len = 0;
		    }
		}
		pin_parse_text_input(parsep, data, len, type);
	    }
	    break;

	case NUS_TYPE_OPEN:	/* Open tag */
	case NUS_TYPE_EMPTY:	/* Empty tag */
	    {
		if (parsep->pp_ws_pending) {
		    xo_free(parsep->pp_ws_pending);
		    parsep->pp_ws_pending = NULL;
		    parsep->pp_ws_pending_len = 0;
		}
		parsep->pp_last_structural = (type == NUS_TYPE_EMPTY)
		    ? NUS_TYPE_CLOSE : NUS_TYPE_OPEN;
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
	    name_id = nus_namepool_atom(pip->pin_tree->nt_workspace, localp, TRUE);

	    /* Push the strip mode for non-EMPTY elements */
	    if (type != NUS_TYPE_EMPTY) {
		pin_rulebook_t *srb = parsep->pp_rulebook;
		uint8_t smode = srb
		    ? pin_rulebook_strip_mode(srb, name_id) : PIN_STRIP_NONE;
		if (parsep->pp_strip_len >= parsep->pp_strip_size) {
		    uint32_t newsize = parsep->pp_strip_size
			? parsep->pp_strip_size * 2 : 32;
		    uint8_t *np = xo_realloc(parsep->pp_strip_stack,
					  newsize * sizeof(*np));
		    if (np != NULL)
			parsep->pp_strip_stack = np;
		    uint8_t *dp = xo_realloc(parsep->pp_dns_stack,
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
	    nus_boolean_t root_walked = FALSE; /* Root intercept walked it */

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
			pin_insert_misc_merge(parsep->pp_rulebook,
					      pin_insert_input_frame(pip),
					      sbfp->pbf_misc_root);
		    } else if (step != 0) {
			pin_insert_open_pass(parsep, name_id, data, localp,
					     rest);
		    } else if (keep) {
			nus_rule_t save_rule;
			bzero(&save_rule, sizeof(save_rule));
			save_rule.nr_action = PIA_SAVE_ATTRIB;
			pin_parse_handle_rule(parsep, name_id, data, localp,
					     rest, &save_rule);
		    } else {
			pin_insert_open_discard(parsep, name_id, data, localp,
				rest, pin_insert_input_frame(pip)->ps_statep);
		    }

		    if (type == NUS_TYPE_EMPTY) {
			pin_insert_close(parsep, data, localp);
			if (fs_filter)
			    xo_filter_walk_close(NULL, fs_filter, filtp, -1);
		    }
		    break;
		}
	    }

	    /*
	     * A streaming copy-of or value-of is reading this element's
	     * parent (ps_stream_read): it opens without dispatch, as a
	     * copy, a pass for its text, or discarded.
	     */
	    if (pin_insert_input_frame(pip)->ps_stream_read != PSR_NONE) {
		pin_parse_stream_read_open(parsep, name_id, data, localp,
					   rest, filtp);
		if (type == NUS_TYPE_EMPTY) {
		    pin_insert_close(parsep, data, localp);
		    xo_filter_t *sr_filter = pin_parse_current_filter(parsep);
		    if (sr_filter)
			xo_filter_walk_close(NULL, sr_filter, filtp, -1);
		}
		break;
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
		if (rb && !nus_rule_id_is_null(rb->prb_root_rule)
			&& !parsep->pp_root_rule_fired
			&& pip->pin_depth == 0
			&& (nus_name_id_is_null(rb->prb_root_name)
			    || nus_name_id_equal(rb->prb_root_name, name_id))) {
		    parsep->pp_root_rule_fired = 1;
		    nus_rule_t *root_rulep =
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
			if (parsep->pp_root_dispatch) {
			    /* The rule's apply-templates takes the root */
			    parsep->pp_root_dispatch = 0;
			    root_walked = TRUE;
			} else {
			    if (type == NUS_TYPE_EMPTY) {
				pin_parse_close_element(parsep, data, localp);
				if (parsep->pp_filter)
				    xo_filter_walk_close(NULL,
							 parsep->pp_filter,
							 filtp, -1);
			    }
			    break;
			}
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
	    if (filter && !(root_walked && filter == parsep->pp_filter)) {
		pin_filter_set_attribs(filter, rest);
		xo_filter_walk_open(NULL, filter, filtp, -1);
	    }

	    xo_filter_status_t fstatus = filter
		? xo_filter_walk_status(NULL, filter) : XO_STATUS_ZERO;

	    /*
	     * FULL also covers the descendants of a matched element, with
	     * its action.  One that didn't match itself (a child of a
	     * streaming apply-templates) gets the rulebook's answer.
	     */
	    if (fstatus == XO_STATUS_FULL
		    && !xo_filter_walk_matched(NULL, filter))
		fstatus = XO_STATUS_TRACK;

	    /*
	     * Kept for the late globals, or for its siblings' templates,
	     * it runs once they're built, or at its parent's close
	     */
	    if (pin_parse_late_defer(parsep, name_id, data, localp, rest)
		    || pin_parse_sib_defer(parsep, name_id, data, localp,
					   rest)) {
		if (type == NUS_TYPE_EMPTY) {
		    pin_parse_close_element(parsep, data, localp);
		    if (filter)
			xo_filter_walk_close(NULL, filter, filtp, -1);
		}
		break;
	    }

	    if (filter && fstatus == XO_STATUS_DEAD) {
		/*
		 * Filter says no registered pattern can match in this subtree.
		 * An active rulebook state (e.g. a for-each) may still apply.
		 */
		nus_rstate_t *statep = pin_parse_stack_state(parsep);
		if (statep != NULL && parsep->pp_rulebook != NULL) {
		    rulep = pin_rulebook_find(parsep, parsep->pp_rulebook, statep,
					     name_id, data, localp, rest);
		}
		if (rulep == NULL) {
		    /*
		     * Under a stylesheet, the built-in template still
		     * copies the subtree's text.
		     */
		    nus_rule_t dead_rule;
		    bzero(&dead_rule, sizeof(dead_rule));
		    dead_rule.nr_action =
			(parsep->pp_default_rule.nr_action == PIA_BUILTIN)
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
		nus_rstate_t *statep = pin_parse_stack_state(parsep);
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
			nus_rule_id_t rid = nus_rule_id(action_id);
			nus_rule_t *candidate = pin_rulebook_rule(parsep->pp_rulebook, rid);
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
		nus_rstate_t *statep = pin_parse_stack_state(parsep);
		nus_rule_t pred_rule;
		rulep = pin_rulebook_find(parsep, parsep->pp_rulebook,
					 statep, name_id, data, localp, rest);
		if (rulep == NULL && filter && fstatus == XO_STATUS_PRED
			&& parsep->pp_rulebook != NULL
			&& !nus_op_id_is_null(parsep->pp_rulebook->prb_apply_self)) {
		    /*
		     * A pattern's predicate reads the element's content,
		     * so the filter can't decide until its close.  Keep
		     * the element, and at its close apply templates to
		     * it from the retained tree, which picks the winner,
		     * or the built-in rule, as apply-templates does.
		     */
		    bzero(&pred_rule, sizeof(pred_rule));
		    pred_rule.nr_close_ops = parsep->pp_rulebook->prb_apply_self;
		    pred_rule.nr_misc = parsep->pp_rulebook->prb_misc_any
			? PIN_MISC_ALL : PIN_MISC_NONE;
		    rulep = &pred_rule;
		}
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
	    if (type == NUS_TYPE_EMPTY) {
		pin_parse_close_element(parsep, data, localp);
		if (filter)
		    xo_filter_walk_close(NULL, filter, filtp, -1);
	    }
	    break;

	case NUS_TYPE_CLOSE:	/* Close tag */
	    {
		if (parsep->pp_ws_pending) {
		    pin_insert_text_flags(parsep, parsep->pp_ws_pending,
					  (size_t) parsep->pp_ws_pending_len,
					  NUS_TYPE_TEXT, PIN_IOF_INPUT,
					  BACK_DATA_TYPE_NONE);
		    xo_free(parsep->pp_ws_pending);
		    parsep->pp_ws_pending = NULL;
		    parsep->pp_ws_pending_len = 0;
		}
		parsep->pp_last_structural = NUS_TYPE_CLOSE;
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

	    /* Pop the filter frame before popping the tree frame */
	    {
		xo_filter_t *close_filter = pin_parse_current_filter(parsep);
		if (close_filter)
		    xo_filter_walk_close(NULL, close_filter, filtp, -1);
	    }

	    /*
	     * An item's close, in PBMODE_FOR_EACH_ITEM, goes through
	     * pin_insert_close; the matched element's resumes its body.
	     */
	    pin_parse_close_element(parsep, data, localp);
	    break;

	case NUS_TYPE_PI:	/* Processing instruction */
	    if (!opt_quiet)
		psu_log("pi [%s] [%s]", data ?: "", rest ?: "");
	    pin_parse_misc(parsep, type, data, rest);
	    break;

	case NUS_TYPE_DTD:	/* DTD nonsense */
	    if (!opt_quiet)
		psu_log("dtd [%s] [%s]", data ?: "", rest ?: "");
	    break;

	case NUS_TYPE_COMMENT:	/* Comment */
	    if (!opt_quiet)
		psu_log("comment [%s] [%s]", data ?: "", rest ?: "");
	    pin_parse_misc(parsep, type, data, NULL);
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
pin_node_dump (nus_workspace_t *pwp, nus_node_type_t op,
	      nus_node_t *nodep, nus_node_id_t atom)
{
    if (!nus_node_id_is_null(atom))
	nodep = nus_node_addr(pwp, atom);
    if (nodep == NULL)
	return;

    const char *name = nus_namepool_string(pwp, nodep->nn_name);
    nus_ns_map_t *ns_map = nus_ns_map_addr(pwp, nus_ns_map_id(nodep->nn_ns_map));
    const char *pref = ns_map ?
	nus_namepool_string(pwp, ns_map->nnm_prefix) : NULL;
    const char *uri = ns_map ? nus_namepool_string(pwp, ns_map->nnm_uri) : NULL;
    const char *type = (nodep->nn_type < PSU_NUM_ELTS(pin_type_names) - 1)
	? pin_type_names[nodep->nn_type] : "unknown";
    const char *opname = (op < PSU_NUM_ELTS(pin_type_names) - 1)
	? pin_type_names[op] : "unknown";

    psu_log("%s%s%snode %u [%p]: type %u(%s), name %u [%s], "
	    "depth %u, flags %#x, "
	    "ns-map %u [%s]=[%s], next %u, contents %u",
	    (op > 0) ? "Op: " : "", (op > 0) ? opname : "",
	    (op > 0) ? ", " : "",
	    pa_fixed_atom_of(nus_node_id_atom_of(atom)), nodep,
	    nodep->nn_type, type, nus_name_id_atom_of(nodep->nn_name), name ?: "",
	    nodep->nn_depth, nodep->nn_flags,
	    nodep->nn_ns_map, pref ?: "", uri ?: "",
	    pa_fixed_atom_of(nus_node_id_atom_of(nodep->nn_next)),
	    nodep->nn_contents);
}

static int
pin_parse_dump_cb (pin_parse_t *parsep, nus_node_type_t type,
		  nus_node_id_t node_atom, nus_node_t *nodep,
		  const char *data, void *opaque UNUSED)
{
    nus_workspace_t *pwp = parsep->pp_insert->pin_tree->nt_workspace;
    const char *cp;
    nus_ns_map_t *ns_map;

    pin_node_dump(pwp, type, nodep, node_atom);

    switch (type) {
    case NUS_TYPE_ROOT:
	psu_log("(root)");
	break;

    case NUS_TYPE_ELT:
	psu_log("element: [%s]", data ?: "[error]");
	if (nodep->nn_ns_map != PA_NULL_ATOM) {
	    ns_map = nus_ns_map_addr(pwp, nus_ns_map_id(nodep->nn_ns_map));
	    if (ns_map != NULL) {
		const char *pref = nus_namepool_string(pwp, ns_map->nnm_prefix);
		const char *uri = nus_namepool_string(pwp, ns_map->nnm_uri);

		psu_log("element nsmap: [%s]=[%s]", pref ?: "", uri ?: "");
	    } else {
		psu_log("element nsmap: null");
	    }
	}
	break;

    case NUS_TYPE_TEXT:
	psu_log("text: [%s]", data ?: "[error]");
	break;

    case NUS_TYPE_UNESC:		/* Unescaped/cdata */
	psu_log("cdata: [%s]", data ?: "[error]");
	break;

    case NUS_TYPE_ATTRIB:
	cp = pin_parse_namepool_string(parsep, nodep->nn_name);
	psu_log("attrib: [%s=\"%s\"]", cp, data);
	break;

    case NUS_TYPE_NS:
	ns_map = nus_ns_map_addr(pwp, nus_node_ns_contents(nodep));
	if (ns_map != NULL) {
	    const char *pref = nus_namepool_string(pwp, ns_map->nnm_prefix);
	    const char *uri = nus_namepool_string(pwp, ns_map->nnm_uri);

	    psu_log("namespace: [%s]=[%s]", pref ?: "", uri ?: "");
	} else {
	    psu_log("namespace: null");
	}
	break;

    case NUS_TYPE_ATSTR:
	psu_log("atrstr: [%s]", data ?: "[error]");
	break;

    case NUS_TYPE_EOL_ATTRIB:
	psu_log("eol-attrib: %p", nodep);
	break;

    case NUS_TYPE_EOL_EMPTY:
	psu_log("eol-empty: %p", nodep);
	break;

    case NUS_TYPE_CLOSE:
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
    nus_output_writer_t *pes_writer; /* Where the events go */
    nus_workspace_t *pes_workspace; /* For names and namespaces */
} pin_parse_emit_sink_t;

static void
pin_parse_emit_ns_names (nus_workspace_t *pwp, nus_node_t *nodep,
			 const char **prefixp, const char **urip)
{
    *prefixp = *urip = NULL;

    if (nodep == NULL || nodep->nn_ns_map == PA_NULL_ATOM)
	return;

    nus_ns_map_t *ns_map = nus_ns_map_addr(pwp,
					   nus_ns_map_id(nodep->nn_ns_map));
    if (ns_map == NULL)
	return;

    *prefixp = nus_namepool_string(pwp, ns_map->nnm_prefix);
    *urip = nus_namepool_string(pwp, ns_map->nnm_uri);
}

/* The data type a stored text node carries when it's written */
static back_data_type_t
pin_parse_emit_data_type (nus_workspace_t *pwp, nus_node_id_t node_atom)
{
    if (nus_node_id_is_null(node_atom))
	return BACK_DATA_TYPE_NONE;

    return nus_tree_text_data_type(pwp, node_atom);
}

static int
pin_parse_emit_sink_cb (pin_parse_t *parsep UNUSED, nus_node_type_t type,
			nus_node_id_t node_atom, nus_node_t *nodep,
			const char *data, void *opaque)
{
    pin_parse_emit_sink_t *pesp = opaque;
    nus_output_writer_t *wrp = pesp->pes_writer;
    nus_workspace_t *pwp = pesp->pes_workspace;
    const char *prefix, *uri;
    nus_ns_map_t *ns_map;

    switch (type) {
    case NUS_TYPE_ROOT:
	return nus_output_start(wrp);

    case NUS_TYPE_OPEN:
	pin_parse_emit_ns_names(pwp, nodep, &prefix, &uri);
	/* The empty map: an output element known to be in no namespace */
	if (uri == NULL && nodep && nodep->nn_ns_map != PA_NULL_ATOM)
	    uri = "";
	return nus_output_open(wrp, prefix, uri, data,
			       nodep ? NUS_OUTPUT_TEXT_TYPE(
				   nus_node_data_type(nodep)) : 0);

    case NUS_TYPE_EOL_ATTRIB:
	return nus_output_end_attribs(wrp);

    case NUS_TYPE_EOL_EMPTY:
	return 0;

    case NUS_TYPE_CLOSE:
	return nus_output_close(wrp);

    case NUS_TYPE_COMMENT:
	return nus_output_comment(wrp, data);

    case NUS_TYPE_PI: {
	/* The store holds a PI as "target\ncontent" */
	const char *nl = data ? strchr(data, '\n') : NULL;
	if (nl == NULL)
	    return nus_output_pi(wrp, data, NULL);

	char *target = pin_strndup(data, nl - data);
	if (target == NULL)
	    return -1;

	int rc = nus_output_pi(wrp, target, nl + 1);
	xo_free(target);
	return rc;
    }

    case NUS_TYPE_TEXT:
    case NUS_TYPE_UNESC:;
	unsigned tflags = NUS_OUTPUT_TEXT_TYPE(
	    pin_parse_emit_data_type(pwp, node_atom));
	if (type == NUS_TYPE_UNESC)
	    tflags |= NUS_OUTPUT_TEXT_UNESC;
	if (nodep && (nodep->nn_flags & NNF_NOESC))
	    tflags |= NUS_OUTPUT_TEXT_NOESC;
	return nus_output_text(wrp, data, data ? strlen(data) : 0, tflags);

    case NUS_TYPE_ATSTR:
	return nus_output_attrib_raw(wrp, data);

    case NUS_TYPE_ATTRIB:
	pin_parse_emit_ns_names(pwp, nodep, &prefix, &uri);
	return nus_output_attrib(wrp, prefix, uri,
				 nus_namepool_string(pwp, nodep->nn_name),
				 data);

    case NUS_TYPE_NS:
	ns_map = nus_ns_map_addr(pwp, nus_node_ns_contents(nodep));
	if (ns_map == NULL)
	    return 0;

	return nus_output_ns(wrp, nus_namepool_string(pwp, ns_map->nnm_prefix),
			     nus_namepool_string(pwp, ns_map->nnm_uri));

    case NUS_TYPE_EOF:
	return nus_output_finish(wrp);
    }

    return 0;
}

/*
 * Walk the store into a sink.
 */
void
pin_parse_emit_sink (pin_parse_t *parsep, const nus_output_t *sinkp)
{
    nus_output_writer_t writer;
    pin_parse_emit_sink_t pes = {
	.pes_writer = &writer,
	.pes_workspace = parsep->pp_insert->pin_tree->nt_workspace,
    };

    nus_output_writer_init(&writer, sinkp);
    pin_parse_emit(parsep, pin_parse_emit_sink_cb, &pes);
    nus_output_writer_cleanup(&writer);
}

/*
 * Selector flags from the parser's flags
 */
static unsigned
pin_parse_select_flags (pin_parse_t *parsep, unsigned flags)
{
    if (pin_parse_flags_isset(parsep, PIN_PF_DEBUG))
        flags |= PIN_OUTPUT_SELECT_F_DEBUG;
    if (PIN_OUTPUT_SELECT_WIDTH(flags) == 0)
        flags |= PIN_OUTPUT_SELECT_F_WIDTH(parsep->pp_indent_width);

    return flags;
}

/*
 * Dump the store as XML, using the rulebook's output settings.  This
 * is always XML, whatever method the rulebook names.
 */
void
pin_parse_emit_xml (pin_parse_t *parsep, FILE *out)
{
    nus_output_stream_t stream;
    if (nus_output_stream_file_init(&stream, out) < 0)
        return;

    const nus_output_method_t *methodp = nus_output_method_find("xml");
    nus_output_method_args_t args;
    pin_output_select_args(parsep->pp_rulebook, methodp, &stream,
                           pin_parse_select_flags(parsep, 0), &args);

    nus_output_t sink;
    if (nus_output_method_init(&sink, methodp, &args) < 0)
        return;

    pin_parse_emit_sink(parsep, &sink);
    nus_output_free(&sink);
}

/*
 * Attach a sink.  The first one sets up the result (a fan-out of all
 * attached sinks) as the bottom of the destination stack, and marks
 * the root frame so its content goes to the output.
 */
int
pin_parse_add_output (pin_parse_t *parsep, const nus_output_funcs_t *funcs,
		      void *opaque)
{
    if (parsep->pp_output_state != PIN_OUTPUT_STATE_NONE)
	return -1;		/* Too late; output has started */

    if (parsep->pp_result == NULL) {
	nus_output_t *resultp = pin_calloc(1, sizeof(*resultp));
	nus_output_stack_t *destp = pin_calloc(1, sizeof(*destp));
	if (resultp == NULL || destp == NULL
		|| nus_output_fanout_init(resultp) < 0) {
	    xo_free(resultp);
	    xo_free(destp);
	    return -1;
	}

	nus_output_stack_init(destp);
	if (nus_output_stack_push(destp, resultp) == NULL) {
	    nus_output_free(resultp);
	    xo_free(resultp);
	    xo_free(destp);
	    return -1;
	}

	parsep->pp_result = resultp;
	parsep->pp_dests = destp;
	parsep->pp_insert->pin_stack[0].ps_emit = PSE_CONTENT;
    }

    nus_output_t sink = { .no_funcs = funcs, .no_opaque = opaque };
    return nus_output_fanout_add(parsep->pp_result, &sink);
}

int
pin_parse_add_output_method (pin_parse_t *parsep, const char *name,
                             const nus_output_stream_t *streamp,
                             unsigned flags)
{
    nus_output_t sink;
    if (pin_output_select_init(&sink, parsep->pp_rulebook,
                               parsep->pp_insert->pin_tree->nt_workspace,
                               name, streamp,
                               pin_parse_select_flags(parsep, flags)) < 0)
        return -1;

    if (pin_parse_add_output(parsep, sink.no_funcs, sink.no_opaque) < 0) {
        nus_output_free(&sink);
        return -1;
    }

    return 0;
}

int
pin_parse_add_output_xml (pin_parse_t *parsep, FILE *out)
{
    nus_output_stream_t stream;
    if (nus_output_stream_file_init(&stream, out) < 0)
        return -1;

    return pin_parse_add_output_method(parsep, "xml", &stream, 0);
}

static void
pin_parse_output_finish (pin_parse_t *parsep)
{
    if (parsep->pp_output_state != PIN_OUTPUT_STATE_STARTED)
	return;

    parsep->pp_output_state = PIN_OUTPUT_STATE_DONE;
    nus_output_finish(nus_output_stack_top(parsep->pp_dests));
}

nus_node_id_t
pin_parse_build_push (pin_parse_t *parsep, nus_node_id_t root)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);

    if (parsep->pp_builds == NULL) {
	parsep->pp_builds = pin_calloc(1, sizeof(*parsep->pp_builds));
	if (parsep->pp_builds == NULL)
	    return nus_node_id_null_atom();
	nus_output_stack_init(parsep->pp_builds);
    }

    nus_boolean_t made = FALSE;
    if (nus_node_id_is_null(root)) {
	root = nus_output_store_root(pwp);
	if (nus_node_id_is_null(root))
	    return root;
	made = TRUE;
    }

    nus_output_t sink;
    if (nus_output_store_init(&sink, pwp, root) < 0) {
	if (made)
	    nus_output_store_free_root(pwp, root);
	return nus_node_id_null_atom();
    }

    nus_output_writer_t *wrp = nus_output_stack_push(parsep->pp_builds, &sink);
    if (wrp == NULL) {
	nus_output_free(&sink);
	if (made)
	    nus_output_store_free_root(pwp, root);
	return nus_node_id_null_atom();
    }

    nus_output_start(wrp);
    return root;
}

nus_node_id_t
pin_parse_build_pop (pin_parse_t *parsep)
{
    if (!pin_parse_building(parsep))
	return nus_node_id_null_atom();

    nus_output_writer_t *wrp = nus_output_stack_top(parsep->pp_builds);
    nus_output_t sink = wrp->nwr_sink;
    nus_node_id_t root = nus_output_store_root_of(&sink);

    nus_output_finish(wrp);
    nus_output_stack_pop(parsep->pp_builds);
    nus_output_free(&sink);

    return root;
}

int
pin_parse_sink_push (pin_parse_t *parsep, struct nus_output_s *sinkp)
{
    if (parsep->pp_builds == NULL) {
        parsep->pp_builds = pin_calloc(1, sizeof(*parsep->pp_builds));
        if (parsep->pp_builds == NULL) {
            nus_output_free(sinkp);
            return -1;
        }
        nus_output_stack_init(parsep->pp_builds);
    }

    nus_output_writer_t *wrp = nus_output_stack_push(parsep->pp_builds, sinkp);
    if (wrp == NULL) {
        nus_output_free(sinkp);
        return -1;
    }

    nus_output_start(wrp);
    return 0;
}

void
pin_parse_sink_pop (pin_parse_t *parsep)
{
    if (!pin_parse_building(parsep))
        return;

    nus_output_writer_t *wrp = nus_output_stack_top(parsep->pp_builds);
    nus_output_t sink = wrp->nwr_sink;

    nus_output_finish(wrp);
    nus_output_stack_pop(parsep->pp_builds);
    nus_output_free(&sink);
}

/*
 * The writer that content in frame "psp" goes to, or NULL if it
 * doesn't go to the output (no sink attached, or the frame is
 * retained input or discarded).  While a fragment is being built,
 * everything goes to it.
 */
static nus_output_writer_t *
pin_parse_emit_writer (pin_parse_t *parsep, pin_istack_t *psp)
{
    if (pin_parse_building(parsep))
	return nus_output_stack_top(parsep->pp_builds);

    if (parsep->pp_dests == NULL || !(psp->ps_emit & PSE_CONTENT))
	return NULL;

    return nus_output_stack_top(parsep->pp_dests);
}

/*
 * Send the element just opened to the output "wrp".  Its attributes
 * and namespaces were inserted with it, so they are its first
 * children.
 */
static void
pin_insert_emit_open (pin_parse_t *parsep, nus_output_writer_t *wrp,
		      nus_node_t *nodep)
{
    pin_insert_t *pip = parsep->pp_insert;
    nus_workspace_t *pwp = pip->pin_tree->nt_workspace;
    pin_parse_emit_sink_t pes = {
	.pes_writer = wrp,
	.pes_workspace = pwp,
    };

    pin_parse_emit_sink_cb(parsep, NUS_TYPE_ELT, nus_node_id_null_atom(),
			   nodep, nus_namepool_string(pwp, nodep->nn_name),
			   &pes);

    nus_node_id_t cid = nus_node_child(nodep);
    while (!nus_node_id_is_null(cid)) {
	nus_node_t *childp = nus_node_addr(pwp, cid);
	if (childp == NULL || childp->nn_depth <= nodep->nn_depth
		|| !pin_parse_is_attrib(childp->nn_type))
	    break;

	const char *cp = NULL;
	if (childp->nn_type != NUS_TYPE_NS)
	    cp = pa_arb_atom_addr(pwp->nw_textpool,
				  pa_arb_atom(childp->nn_contents));

	pin_parse_emit_sink_cb(parsep, childp->nn_type, cid, childp, cp, &pes);
	cid = childp->nn_next;
    }
}

/*
 * Text (or a comment or PI, in the store's "target\ncontent" form)
 * goes to the output if the innermost element's content does.  "data"
 * is NUL-terminated.  "oflags" adds output text flags (NOESC).
 */
static void
pin_insert_emit_text (pin_parse_t *parsep, const char *data, size_t len,
		      nus_node_type_t type, back_data_type_t data_type,
		      unsigned oflags)
{
    nus_output_writer_t *wrp = pin_parse_emit_writer(parsep,
				    pin_insert_top_frame(parsep->pp_insert));
    if (wrp == NULL)
	return;

    switch (type) {
    case NUS_TYPE_TEXT:
	nus_output_text(wrp, data, len, NUS_OUTPUT_TEXT_TYPE(data_type)
			| oflags);
	break;

    case NUS_TYPE_UNESC:
	nus_output_text(wrp, data, len, NUS_OUTPUT_TEXT_UNESC
			| NUS_OUTPUT_TEXT_TYPE(data_type) | oflags);
	break;

    case NUS_TYPE_COMMENT:
    case NUS_TYPE_PI: {
	pin_parse_emit_sink_t pes = {
	    .pes_writer = wrp,
	    .pes_workspace = parsep->pp_insert->pin_tree->nt_workspace,
	};
	pin_parse_emit_sink_cb(parsep, type, nus_node_id_null_atom(), NULL,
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

    nus_output_writer_t *wrp = pin_parse_emit_writer(parsep, psp);
    if (wrp)
	nus_output_attrib(wrp, prefix, uri, name, value);
}

static void
pin_insert_emit_close (pin_parse_t *parsep)
{
    if (pin_parse_building(parsep))
	nus_output_close(nus_output_stack_top(parsep->pp_builds));
    else if (parsep->pp_dests)
	nus_output_close(nus_output_stack_top(parsep->pp_dests));
}

void
pin_parse_emit (pin_parse_t *parsep, pin_parse_emit_fn func, void *opaque)
{
    pin_insert_t *pip = parsep->pp_insert;
    nus_tree_t *ptp = pip->pin_tree;
    nus_workspace_t *pwp = ptp->nt_workspace;
    const char *cp;
    nus_node_id_t node_atom = ptp->nt_root;
    nus_node_id_t next_node_atom;
    nus_node_t *nodep;
    nus_depth_t last_depth = 0;
    unsigned need_eol_attrib = FALSE;

    while (!nus_node_id_is_null(node_atom)) {
	nodep = nus_node_addr(pwp, node_atom);
	if (nodep == NULL) {
	    psu_log("pin_parse_emit sees a null atom!");
	    break;
	}

	/* If this is the first non-attrib, let the emitter know */
	if (need_eol_attrib && !pin_parse_is_attrib(nodep->nn_type)) {
	    if (last_depth && last_depth > nodep->nn_depth) {
		func(parsep, NUS_TYPE_EOL_EMPTY, node_atom, nodep,
		     NULL, opaque);
	    } else {
		func(parsep, NUS_TYPE_EOL_ATTRIB, node_atom, nodep,
		     NULL, opaque);
	    }

	    /* Clear the need flag in case we hit the "if" below */
	    need_eol_attrib = FALSE;
	}

	/* We're looking at the first step out of layer of hierarchy */
	if (last_depth && last_depth > nodep->nn_depth) {
	    cp = nus_namepool_string(pwp, nodep->nn_name);
	    func(parsep, NUS_TYPE_CLOSE, node_atom, nodep, cp, opaque);
	    node_atom = nodep->nn_next;
	    last_depth = nodep->nn_depth;
	    continue;
	}

	need_eol_attrib = FALSE; /* Don't need it (yet) */

	if (nodep->nn_type == NUS_TYPE_ROOT) {
	    next_node_atom = (nodep->nn_contents != PA_NULL_ATOM)
		? nus_node_id(nodep->nn_contents) : nodep->nn_next;
	    func(parsep, nodep->nn_type, node_atom, nodep, NULL, opaque);

	} else if (nodep->nn_type == NUS_TYPE_ELT) {
	    cp = nus_namepool_string(pwp, nodep->nn_name);
	    func(parsep, nodep->nn_type, node_atom, nodep, cp, opaque);

	    /*
	     * If an ELT's contents are NULL, then this is an empty ELT.
	     * Otherwise we follow them to visit the children.  We have
	     * to handle this case explicitly, since there's not depth
	     * change to trigger the normal EMPTY logic above.
	     */
	    if (nodep->nn_contents == PA_NULL_ATOM) {
		next_node_atom = nodep->nn_next;
		func(parsep, NUS_TYPE_EOL_EMPTY, node_atom, nodep,
		     NULL, opaque);
		func(parsep, NUS_TYPE_CLOSE, node_atom, nodep, NULL, opaque);
	    } else {
		need_eol_attrib = TRUE;
		next_node_atom = nus_node_id(nodep->nn_contents);
	    }

	} else if (nodep->nn_type == NUS_TYPE_TEXT
		   || nodep->nn_type == NUS_TYPE_UNESC) {
	    cp = nus_textpool_string(pwp, nodep->nn_contents);
	    next_node_atom = nodep->nn_next;
	    func(parsep, nodep->nn_type, node_atom, nodep, cp, opaque);

	} else if (nodep->nn_type == NUS_TYPE_COMMENT
		   || nodep->nn_type == NUS_TYPE_PI) {
	    cp = nus_textpool_string(pwp, nodep->nn_contents);
	    next_node_atom = nodep->nn_next;
	    func(parsep, nodep->nn_type, node_atom, nodep, cp, opaque);

	} else if (nodep->nn_type == NUS_TYPE_ATSTR) {
	    cp = pa_arb_atom_addr(pwp->nw_textpool,
				  pa_arb_atom(nodep->nn_contents));
	    next_node_atom = nodep->nn_next;
	    func(parsep, nodep->nn_type, node_atom, nodep, cp, opaque);
	    need_eol_attrib = TRUE;

	} else if (nodep->nn_type == NUS_TYPE_ATTRIB) {
	    cp = pa_arb_atom_addr(pwp->nw_textpool,
				  pa_arb_atom(nodep->nn_contents));
	    next_node_atom = nodep->nn_next;
	    func(parsep, nodep->nn_type, node_atom, nodep, cp, opaque);
	    need_eol_attrib = TRUE;

	} else if (nodep->nn_type == NUS_TYPE_NS) {
	    next_node_atom = nodep->nn_next;
	    func(parsep, nodep->nn_type, node_atom, nodep, NULL, opaque);
	    need_eol_attrib = TRUE;

	} else {
	    psu_log("unhandled node: %u", nodep->nn_type);
	    next_node_atom = nus_node_id_null_atom();
	}

	node_atom = next_node_atom;
	last_depth = nodep->nn_depth;
    }

    func(parsep, NUS_TYPE_EOF, nus_node_id_null_atom(), NULL, NULL, opaque);
}

#if 0
typedef struct pin_parse_as_source_s {
    nus_node_type_t pps_type;	/* Current type (NUS_TYPE_*) */
    pa_atom_t pps_atom;		/* Current atom number */
    pa_atom_t pps_next_atom;	/* Next atom number */
    nus_node_t *pps_nodep;	/* Current node */
    const char *pps_string;	/* String value */
    nus_depth_t pps_last_depth;	/* Previous depth */
} pin_parse_as_source_t;

{
    pin_parse_as_source_t data;

    for (type = pin_parse_as_source(parsep, pwp, PIN_TYPE_INIT, &data);
	 type != NUS_TYPE_EOF;
	 type = pin_parse_as_source(parsep, pwp, type, &data)) {
	continue;
    }
}

nus_node_type_t
pin_parse_as_source (pin_parse_t *parsep, nus_workspace_t *pwp,
		    nus_node_type_t type, pin_parse_as_source_t *datap)
{
    if (type == PIN_TYPE_INIT) {
	bzero(datap, sizeof(*datap));
	datap->pps_atom = parsep->pp_insert->pin_tree->nt_root;
    }
    
    pa_atom_t node_atom = *datap->pps_atom;

    while (node_atom != PA_NULL_ATOM) {
	nodep = nus_node_addr(pwp, node_atom);
	if (nodep == NULL) {
	    psu_log("pin_parse_emit sees a null atom!");
	    break;
	}

	/* We're looking at the first step out of layer of hierarchy */
	if (last_depth && last_depth > nodep->nn_depth) {
	    cp = nus_namepool_string(pwp, nodep->nn_name);
	    func(parsep, NUS_TYPE_CLOSE, node_atom, nodep, cp, opaque);
	    node_atom = nodep->nn_next;
	    last_depth = nodep->nn_depth;
	    continue;
	}

	need_eol_attrib = FALSE; /* Don't need it (yet) */

	if (nodep->nn_type == NUS_TYPE_ROOT) {
	    next_node_atom = nodep->nn_contents ?: nodep->nn_next;
	    func(parsep, nodep->nn_type, node_atom, nodep, NULL, opaque);

	} else if (nodep->nn_type == NUS_TYPE_ELT) {
	    cp = nus_namepool_string(pwp, nodep->nn_name);
	    func(parsep, nodep->nn_type, node_atom, nodep, cp, opaque);

	    /*
	     * If an ELT's contents are NULL, then this is an empty ELT.
	     * Otherwise we follow them to visit the children.  We have
	     * to handle this case explicitly, since there's not depth
	     * change to trigger the normal EMPTY logic above.
	     */
	    if (nodep->nn_contents == PA_NULL_ATOM) {
		next_node_atom = nodep->nn_next;
		func(parsep, NUS_TYPE_EOL_EMPTY, node_atom, nodep,
		     NULL, opaque);
		func(parsep, NUS_TYPE_CLOSE, node_atom, nodep, NULL, opaque);
	    } else {
		need_eol_attrib = TRUE;
		next_node_atom = nodep->nn_contents;
	    }

	} else if (nodep->nn_type == NUS_TYPE_TEXT
		   || nodep->nn_type == NUS_TYPE_UNESC) {
	    cp = nus_textpool_string(pwp, nodep->nn_contents);
	    next_node_atom = nodep->nn_next;
	    func(parsep, nodep->nn_type, node_atom, nodep, cp, opaque);

	} else if (nodep->nn_type == NUS_TYPE_ATSTR) {
	    cp = pa_arb_atom_addr(pwp->nw_textpool, pa_arb_atom(nodep->nn_contents));
	    next_node_atom = nodep->nn_next;
	    func(parsep, nodep->nn_type, node_atom, nodep, cp, opaque);
	    need_eol_attrib = TRUE;

	} else if (nodep->nn_type == NUS_TYPE_ATTRIB) {
	    cp = pa_arb_atom_addr(pwp->nw_textpool, pa_arb_atom(nodep->nn_contents));
	    next_node_atom = nodep->nn_next;
	    func(parsep, nodep->nn_type, node_atom, nodep, cp, opaque);
	    need_eol_attrib = TRUE;

	} else if (nodep->nn_type == NUS_TYPE_NS) {
	    next_node_atom = nodep->nn_next;
	    func(parsep, nodep->nn_type, node_atom, nodep, NULL, opaque);
	    need_eol_attrib = TRUE;

	} else {
	    psu_log("unhandled node: %u", nodep->nn_type);
	    next_node_atom = PA_NULL_ATOM;
	}

	node_atom = next_node_atom;
	last_depth = nodep->nn_depth;
    }

    func(parsep, NUS_TYPE_EOF, PA_NULL_ATOM, NULL, NULL, opaque);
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
	? pin_rulebook_state(rulebook, nus_rstate_id(PIN_STATE_INITIAL)) : NULL;

    if (rulebook && rulebook->prb_builtin)
	pin_parse_set_default_rule(parsep, PIA_BUILTIN);
}

void
pin_parse_set_default_rule (pin_parse_t *parsep, nus_action_type_t type)
{
    parsep->pp_default_rule.nr_flags = PRF_MATCH_ALL;
    parsep->pp_default_rule.nr_action = type;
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

void
pin_parse_set_indent_width (pin_parse_t *parsep, unsigned width)
{
    parsep->pp_indent_width = (width > 0xff) ? 0xff : width;
}

int
pin_parse_set_param (pin_parse_t *parsep, const char *name, const char *value)
{
    pin_rulebook_t *rb = parsep->pp_rulebook;
    if (rb == NULL) {
	psu_warning(NULL, 0, "pin_parse_set_param: no rulebook attached");
	return -1;
    }

    nus_workspace_t *pwp = rb->prb_workspace;
    nus_name_id_t name_id = nus_namepool_atom(pwp, name, TRUE);

    if (!pin_rulebook_global_defined(rb, name_id)) {
	psu_warning(NULL, 0, "parameter '%s' is not defined in the stylesheet", name);
	return -1;
    }

    nus_name_id_t value_id = nus_namepool_atom(pwp, value, TRUE);
    pin_rulebook_global_add(rb, name_id, value_id, TRUE);
    return 0;
}
