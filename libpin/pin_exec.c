/*
 * Copyright (c) 2016, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer, August 2026
 *
 * Op-dispatch execution engine for libpin template bodies.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <stdbool.h>
#include <math.h>
#include <ctype.h>
#include <errno.h>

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
#include <libpin/pin_rules.h>
#include <libnus/nus_tree.h>
#include <libnus/nus_nav.h>
#include <libnus/nus_workspace.h>
#include <libpin/pin_parse.h>
#include <libpin/pin_filter.h>
#include <libpin/pin_alloc.h>
#include <libnus/nus_output.h>
#include <libnus/nus_output_store.h>
#include <libnus/nus_output_stream.h>
#include <libpin/pin_output_select.h>
#include <libxo/xo.h>
#include <libxo/xo_filter.h>

/*
 * Helpers used by multiple op functions
 */

static void pin_exec_str_free (pin_exec_state_t *esp, uint32_t idx);

/*
 * Check whether a node is truly a boolean-true nodeset value
 * (non-null index AND that slot has at least one node).
 */
static int
pin_exec_nodeset_is_true (pin_exec_state_t *esp, pin_value_t v)
{
    return v.pv_type == PVT_NODESET
        && v.pv_atom < (uint32_t) esp->pes_nodeset_count
        && esp->pes_nodesets[v.pv_atom].pne_count > 0;
}

/*
 * Variable bindings are a stack.  Each frame records the count when
 * its scope began, and the count goes back there when the scope ends
 * (a call returns, or a loop moves to its next item).  A lookup finds
 * the newest binding, so an inner declaration hides an outer one.
 *
 * A template sees only its own bindings and the globals, which are
 * the first pes_global_var_count bindings.  A call frame, or the loop
 * frame of an apply-templates, starts a template, so a lookup stops
 * at the newest one and skips to the globals.
 */
/*
 * Stop the run for a read of the late global "vp" before it's built.
 * The compiler makes a template that reads one wait for it, so this
 * is an internal error.
 */
static void
pin_exec_var_unbuilt (pin_exec_state_t *esp, const pin_var_binding_t *vp)
{
    const char *vname = esp->pes_late_wsp
        ? nus_namepool_string(esp->pes_late_wsp, nus_name_id(vp->pvb_name))
        : NULL;

    fflush(stdout);
    psu_complain(NULL, 0, 0, PSU_COMPLAIN_FATAL, NULL,
                 "internal error: global '$%s' read before it was built",
                 vname ? vname : "");
    exit(1);
}

pin_var_binding_t *
pin_exec_var_find (pin_exec_state_t *esp, uint32_t name_atom)
{
    uint32_t base = 0;
    for (int top = esp->pes_seq_top; top > 0; top--) {
        pin_exec_seq_frame_t *sfp = &esp->pes_seq[top - 1];
        if (sfp->psf_is_call
                || (sfp->psf_iter && sfp->psf_iter->pei_kind == PEIK_APPLY)) {
            base = sfp->psf_saved_var_count;
            break;
        }
    }

    for (uint32_t i = esp->pes_var_count; i > base; i--) {
        pin_var_binding_t *vp = &esp->pes_vars[i - 1];
        if (vp->pvb_name != name_atom)
            continue;

        if (vp->pvb_flags & PVBF_UNBUILT)
            pin_exec_var_unbuilt(esp, vp);
        return vp;
    }

    uint32_t globals = esp->pes_global_var_count;
    if (globals > base)
        globals = base;

    for (uint32_t i = globals; i > 0; i--) {
        pin_var_binding_t *vp = &esp->pes_vars[i - 1];
        if (vp->pvb_name != name_atom)
            continue;

        if (vp->pvb_flags & PVBF_UNBUILT)
            pin_exec_var_unbuilt(esp, vp);
        return vp;
    }

    return NULL;
}

/*
 * Return the unbuilt place of late global "name_atom", or NULL.
 */
static pin_var_binding_t *
pin_exec_var_place (pin_exec_state_t *esp, uint32_t name_atom)
{
    for (uint32_t i = esp->pes_global_var_count; i > 0; i--) {
        pin_var_binding_t *vp = &esp->pes_vars[i - 1];
        if (vp->pvb_name == name_atom && (vp->pvb_flags & PVBF_UNBUILT))
            return vp;
    }

    return NULL;
}

static pin_var_binding_t *
pin_exec_var_new (pin_exec_state_t *esp, uint32_t name_atom)
{
    pin_var_binding_t *vp;

    if (esp->pes_var_count >= esp->pes_var_size) {
        int newsize = esp->pes_var_size ? esp->pes_var_size * 2 : 8;
        vp = xo_realloc(esp->pes_vars, newsize * sizeof(*vp));
        if (vp == NULL)
            return NULL;

        esp->pes_vars = vp;
        esp->pes_var_size = newsize;
    }

    vp = &esp->pes_vars[esp->pes_var_count];
    vp->pvb_name = name_atom;
    vp->pvb_flags = 0;
    vp->pvb_own = 0;
    vp->pvb_value = pin_value_null();
    esp->pes_var_count += 1;
    return vp;
}

/*
 * Mark each owned fragment that value "v" holds as shared, since v
 * is being bound to another variable or param, which must keep
 * seeing what it holds now.  Only the fragment root counts: a node
 * inside the fragment isn't a snapshot in libslax either.
 */
static void
pin_exec_value_capture (pin_exec_state_t *esp, pin_value_t v)
{
    if (!esp->pes_owned)        /* No append has owned anything */
        return;

    uint32_t count = 1;
    const uint32_t *nodes = &v.pv_atom;

    if (v.pv_type == PVT_NODESET) {
        if (v.pv_atom >= esp->pes_nodeset_count)
            return;
        count = esp->pes_nodesets[v.pv_atom].pne_count;
        nodes = esp->pes_nodesets[v.pv_atom].pne_nodes;

    } else if (v.pv_type != PVT_NODE)
        return;

    for (uint32_t i = 0; i < esp->pes_var_count; i++) {
        pin_var_binding_t *vp = &esp->pes_vars[i];
        if (vp->pvb_own == 0 || (vp->pvb_flags & PVBF_SHARED))
            continue;

        for (uint32_t j = 0; j < count; j++) {
            if (nodes[j] == vp->pvb_own) {
                vp->pvb_flags |= PVBF_SHARED;
                break;
            }
        }
    }
}

/*
 * Give binding "vp" the value "v".  With "own", v is a fragment just
 * built for it, which it alone holds.
 */
static void
pin_exec_var_assign (pin_exec_state_t *esp, pin_var_binding_t *vp,
                     pin_value_t v, int own)
{
    vp->pvb_value = v;
    vp->pvb_flags = 0;
    vp->pvb_own = 0;

    if (own && v.pv_type == PVT_NODESET && v.pv_atom < esp->pes_nodeset_count
            && esp->pes_nodesets[v.pv_atom].pne_count == 1) {
        vp->pvb_own = esp->pes_nodesets[v.pv_atom].pne_nodes[0];
        esp->pes_owned = 1;
    }
}

/*
 * Stop the run for a read of variable "vname" that has no
 * binding in scope and isn't a global, as libslax does.  Only the run
 * can tell: the read may sit in a branch that's never taken, and a
 * template sees its caller's variables only through parameters.  "opp"
 * gives the source location.
 */
static void
pin_exec_var_undefined (pin_parse_t *parsep, const nus_op_t *opp,
                        const char *vname)
{
    fflush(stdout);
    pin_report_src(pin_parse_workspace(parsep), &opp->nop_src,
                   PSU_COMPLAIN_FATAL, "the variable '$%s' is undefined",
                   vname ? vname : "");
    exit(1);
}

/*
 * Is "name" (an atom) a global whose value the rulebook keeps?
 */
static int
pin_exec_var_is_global (pin_parse_t *parsep, uint32_t name)
{
    nus_name_id_t gval = pin_rulebook_global_find(parsep->pp_rulebook,
                                                  nus_name_id(name));
    return nus_name_id_is_null(gval) ? FALSE : TRUE;
}

/*
 * The visible binding for an assignment by "opp", made if there is
 * none and the name is a global.  A name with neither is a warning,
 * and the assignment is skipped (NULL), as libslax does.
 */
static pin_var_binding_t *
pin_exec_var_alloc (pin_exec_state_t *esp, pin_parse_t *parsep,
                    const nus_op_t *opp, uint32_t name_atom)
{
    pin_var_binding_t *vp = pin_exec_var_find(esp, name_atom);
    if (vp)
        return vp;

    if (!pin_exec_var_is_global(parsep, name_atom)) {
        nus_workspace_t *pwp = pin_parse_workspace(parsep);
        const char *vname = nus_namepool_string(pwp, nus_name_id(name_atom));

        pin_report_src(pwp, &opp->nop_src, PSU_COMPLAIN_WARNING,
                       "the variable '$%s' is undefined; not assigned",
                       vname ? vname : "");
        return NULL;
    }

    return pin_exec_var_new(esp, name_atom);
}

/*
 * The binding for a declaration in the current scope.  A binding
 * from an outer scope is hidden, not changed.
 */
static pin_var_binding_t *
pin_exec_var_bind (pin_exec_state_t *esp, uint32_t name_atom)
{
    uint32_t base = (esp->pes_seq_top > 0)
        ? esp->pes_seq[esp->pes_seq_top - 1].psf_saved_var_count : 0;

    for (uint32_t i = esp->pes_var_count; i > base; i--) {
        if (esp->pes_vars[i - 1].pvb_name == name_atom)
            return &esp->pes_vars[i - 1];
    }

    return pin_exec_var_new(esp, name_atom);
}

/*
 * Op functions
 */

/* Stub for ops not yet implemented: logs the op name */
/*
 * PIN_OP_NOP: do nothing.  It gives an empty loop body an op id, so
 * the loop can stream.
 */
static pin_value_t
pin_op_nop (PIN_OP_FUNC_ARGS)
{
    return pin_value_null();
}

static pin_value_t
pin_op_stub (PIN_OP_FUNC_ARGS)
{
    if (opp->nop_type < PIN_OP_MAX)
        psu_log("pin_exec: stub: %s", pin_op_table[opp->nop_type].pod_name);

    return pin_value_null();
}

static pin_value_t
pin_op_emit_open (PIN_OP_FUNC_ARGS)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    const char *tag = nus_namepool_string(pwp, opp->nop_name);
    const char *prefix = nus_namepool_string(pwp, opp->nop_prefix);
    const char *astr = nus_namepool_string(pwp, opp->nop_name2);
    char *attribs = astr ? pin_strdup(astr) : NULL;
    pin_insert_t *pip = parsep->pp_insert;
    nus_action_type_t act = pin_insert_top_frame(pip)->ps_action;
    if (attribs || opp->nop_count)
	act = PIA_SAVE_ATTRIB;
    pin_insert_open(parsep, opp->nop_name, prefix, tag, attribs, act);
    xo_free(attribs);
    return pin_value_null();
}

static pin_value_t
pin_op_emit_close (PIN_OP_FUNC_ARGS)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    const char *tag = nus_namepool_string(pwp, opp->nop_name);
    pin_insert_close(parsep, NULL, tag);
    return pin_value_null();
}

/*
 * The string value of any value: a node set's is its first node's, as
 * XPath's string() gives.  A node's text may be collected into bufp,
 * so the result is good until bufp changes.
 */
static const char *
pin_exec_value_string (pin_exec_state_t *esp, nus_workspace_t *pwp,
                       pin_value_t v, xo_buffer_t *bufp)
{
    nus_node_id_t nid = nus_node_id_null_atom();

    switch (v.pv_type) {
    case PVT_STRING:
    case PVT_NUMBER:
        return pin_exec_value_str(esp, pwp, v);

    case PVT_BOOLEAN:
        return (v.pv_flags & PVF_TRUE) ? "true" : "false";

    case PVT_NODE:
        nid = nus_node_id(v.pv_atom);
        break;

    case PVT_NODESET:
        if (v.pv_atom < (uint32_t) esp->pes_nodeset_count
                && esp->pes_nodesets[v.pv_atom].pne_count > 0)
            nid = nus_node_id(esp->pes_nodesets[v.pv_atom].pne_nodes[0]);
        break;

    default:
        break;
    }

    if (nus_node_id_is_null(nid))
        return "";

    return nus_nav_node_text(pwp, nid, bufp) ?: "";
}

/*
 * The URI "prefix" (NULL for the default namespace) is bound to in the
 * stylesheet where the running op is, or NULL if it isn't bound.
 */
static const char *
pin_exec_ns_uri (pin_exec_state_t *esp, nus_workspace_t *pwp,
		 const char *prefix)
{
    for (uint32_t i = esp->pes_ns_cur; i > 0; i--) {
	nus_ns_map_t *np = &esp->pes_ns[i - 1];
	const char *cp = nus_namepool_string(pwp, np->nnm_prefix);
	if (cp == NULL)
	    cp = "";
	if (strcmp(cp, prefix ? prefix : "") == 0)
	    return nus_namepool_string(pwp, np->nnm_uri);
    }

    return NULL;
}

/*
 * Find the namespace of the name "qname" of xsl:element ("elt") or
 * xsl:attribute: "ns" (its namespace=) if not NULL, else the
 * stylesheet's binding for its prefix (for an element, with no prefix,
 * the default namespace).  Returns the local name, with the prefix in
 * *prefixp (copied into "pbp") and the URI in *urip.  With no binding,
 * the name is used whole, as written, in no namespace; with an empty
 * namespace=, the prefix is dropped.
 */
static const char *
pin_exec_qname_ns (pin_exec_state_t *esp, nus_workspace_t *pwp,
		   const char *qname, const char *ns, bool elt,
		   xo_buffer_t *pbp, const char **prefixp, const char **urip)
{
    const char *colon = strchr(qname, ':');
    const char *local = colon ? colon + 1 : qname;

    *prefixp = *urip = NULL;
    if (colon) {
	xo_buf_append(pbp, qname, colon - qname);
	xo_buf_force_nul(pbp);
	*prefixp = xo_buf_data(pbp, 0);
    }

    if (ns == NULL && (colon || elt))
	ns = pin_exec_ns_uri(esp, pwp, *prefixp);

    if (ns == NULL) {
	*prefixp = NULL;
	return qname;
    }

    if (*ns == '\0') {
	*prefixp = NULL;
	return local;
    }

    *urip = ns;
    return local;
}

/*
 * Pop the value and emit it as attribute nop_name.  A null nop_name
 * means the name was computed (an AVT): it was pushed under the value.
 * With PIN_NS_PUSHED, a namespace= value is between them.  A name from
 * xsl:attribute ("prefix:local", no nop_name2) takes its namespace as
 * pin_exec_qname_ns says; a literal element's has its own.
 */
static pin_value_t
pin_op_emit_attrib (PIN_OP_FUNC_ARGS)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    pin_value_t v = pin_exec_pop(esp);
    xo_buffer_t buf, nbuf, nsbuf, pbuf, gbuf;
    const char *aname, *prefix, *uri, *ns = NULL;

    xo_buf_init(&nbuf);
    xo_buf_init(&nsbuf);
    if (opp->nop_count & PIN_NS_PUSHED)
	ns = pin_exec_value_string(esp, pwp, pin_exec_pop(esp), &nsbuf);

    if (nus_name_id_is_null(opp->nop_name)) {
	pin_value_t nv = pin_exec_pop(esp);
	aname = pin_exec_value_string(esp, pwp, nv, &nbuf);
    } else {
	aname = nus_namepool_string(pwp, opp->nop_name);
    }

    if (aname == NULL || *aname == '\0') {
	xo_buf_cleanup(&nbuf);
	xo_buf_cleanup(&nsbuf);
	return pin_value_null();
    }

    xo_buf_init(&pbuf);
    xo_buf_init(&gbuf);
    if (!nus_name_id_is_null(opp->nop_name2)) {
	prefix = nus_namepool_string(pwp, opp->nop_prefix);
	uri = nus_namepool_string(pwp, opp->nop_name2);
    } else {
	aname = pin_exec_qname_ns(esp, pwp, aname, ns, false, &pbuf,
				  &prefix, &uri);
	if (uri && prefix == NULL)
	    prefix = pin_insert_ns_prefix(parsep, uri, &gbuf);
    }

    xo_buf_init(&buf);
    pin_insert_attrib_ns(parsep, prefix, uri, aname,
			 pin_exec_value_string(esp, pwp, v, &buf));
    xo_buf_cleanup(&buf);
    xo_buf_cleanup(&gbuf);
    xo_buf_cleanup(&pbuf);
    xo_buf_cleanup(&nsbuf);
    xo_buf_cleanup(&nbuf);
    return pin_value_null();
}

/*
 * Open an element from xsl:element: nop_name, or a computed name
 * popped from the stack.  With PIN_NS_PUSHED, a namespace= value was
 * pushed over it.  The namespace (pin_exec_qname_ns) is declared in
 * the element's attribute string; the output drops it if it is
 * already in scope.
 */
static pin_value_t
pin_op_element_open (PIN_OP_FUNC_ARGS)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    pin_insert_t *pip = parsep->pp_insert;
    xo_buffer_t nsbuf, pbuf, abuf;
    const char *tag, *prefix, *uri, *ns = NULL;

    xo_buf_init(&nsbuf);
    if (opp->nop_count & PIN_NS_PUSHED)
	ns = pin_exec_value_string(esp, pwp, pin_exec_pop(esp), &nsbuf);

    if (!nus_name_id_is_null(opp->nop_name)) {
        /* Static element name */
        tag = nus_namepool_string(pwp, opp->nop_name);
    } else {
        /* Computed element name: pop string from value stack */
        pin_value_t v = pin_exec_pop(esp);
        tag = (v.pv_type == PVT_STRING) ? pin_exec_value_str(esp, pwp, v)
	    : NULL;
    }

    if (tag == NULL || *tag == '\0') {
	xo_buf_cleanup(&nsbuf);
	return pin_value_null();
    }

    xo_buf_init(&pbuf);
    xo_buf_init(&abuf);
    tag = pin_exec_qname_ns(esp, pwp, tag, ns, true, &pbuf, &prefix, &uri);

    nus_name_id_t tag_id = nus_namepool_atom(pwp, tag, TRUE);
    tag = nus_namepool_string(pwp, tag_id);

    if (uri) {
	xo_buffer_t dbuf;
	xo_buf_init(&dbuf);
	xo_buf_append_str(&dbuf, "xmlns");
	if (prefix) {
	    xo_buf_append(&dbuf, ":", 1);
	    xo_buf_append_str(&dbuf, prefix);
	}
	xo_buf_force_nul(&dbuf);
	nus_output_append_attrib(&abuf, xo_buf_data(&dbuf, 0), uri);
	xo_buf_cleanup(&dbuf);
    }

    const char *astr = nus_namepool_string(pwp, opp->nop_name2);
    if (astr) {
	if (!xo_buf_is_empty(&abuf))
	    xo_buf_append(&abuf, " ", 1);
	xo_buf_append_str(&abuf, astr);
    }

    char *attribs = NULL;
    if (!xo_buf_is_empty(&abuf)) {
	xo_buf_force_nul(&abuf);
	attribs = xo_buf_data(&abuf, 0);
    }

    nus_action_type_t act = pin_insert_top_frame(pip)->ps_action;
    if (attribs)
        act = PIA_SAVE_ATTRIB;
    if (tag)
	pin_insert_open(parsep, tag_id, prefix, tag, attribs, act);

    xo_buf_cleanup(&abuf);
    xo_buf_cleanup(&pbuf);
    xo_buf_cleanup(&nsbuf);
    return pin_value_null();
}

static pin_value_t
pin_op_element_close (PIN_OP_FUNC_ARGS)
{
    pin_insert_t *pip = parsep->pp_insert;
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    nus_name_id_t top_name = pin_insert_top_name(pip);
    if (!nus_name_id_is_null(top_name)) {
        const char *tag = nus_namepool_string(pwp, top_name);
        if (tag)
            pin_insert_close(parsep, NULL, tag);
    }
    return pin_value_null();
}

static void
pin_exec_emit_subtree (pin_parse_t *parsep, nus_node_id_t src_id,
                       nus_depth_t stop_depth);

/*
 * Start an xsl:copy of the context node.  An element opens its copy
 * and runs the body.  The root runs the body alone.  Any other node
 * is copied whole, and its body is skipped (XSLT 1.0 7.5), by jumping
 * to the PIN_OP_COPY_CLOSE at nop_alt.
 */
static pin_value_t
pin_op_copy_open (PIN_OP_FUNC_ARGS)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    int top = esp->pes_seq_top;
    if (top <= 0)
        return pin_value_null();
    nus_node_id_t ctx = esp->pes_seq[top - 1].psf_context;
    nus_node_t *ctx_node = nus_node_addr(pwp, ctx);
    if (ctx_node == NULL)
        return pin_value_null();

    if (ctx_node->nn_type == NUS_TYPE_ROOT)
        return pin_value_null();

    if (ctx_node->nn_type != NUS_TYPE_ELT) {
        pin_exec_emit_subtree(parsep, ctx, ctx_node->nn_depth - 1);
        esp->pes_seq[top - 1].psf_pc = opp->nop_alt;
        return pin_value_null();
    }

    const char *tag = nus_namepool_string(pwp, ctx_node->nn_name);
    if (tag == NULL)
        return pin_value_null();

    /* The copy keeps the element's namespace and those in scope */
    const char *prefix, *uri;
    nus_nav_node_ns(pwp, ctx_node, &prefix, &uri);

    xo_buffer_t abuf;
    xo_buf_zero(&abuf);
    nus_nav_scope_ns(pwp, ctx_node, &abuf);
    char *attribs = xo_buf_len(&abuf) > 0 ? xo_buf_data(&abuf, 0) : NULL;

    pin_insert_t *pip = parsep->pp_insert;
    nus_action_type_t act = attribs ? PIA_SAVE_ATTRIB
        : pin_insert_top_frame(pip)->ps_action;
    pin_insert_open(parsep, ctx_node->nn_name, uri ? prefix : NULL, tag,
                    attribs, act);
    xo_buf_cleanup(&abuf);
    return pin_value_null();
}

/*
 * End an xsl:copy: close the copy that pin_op_copy_open opened, which
 * it did only for an element.  The body leaves the context as it
 * found it.
 */
static pin_value_t
pin_op_copy_close (PIN_OP_FUNC_ARGS)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    int top = esp->pes_seq_top;
    if (top <= 0)
        return pin_value_null();
    nus_node_id_t ctx = esp->pes_seq[top - 1].psf_context;
    nus_node_t *ctx_node = nus_node_addr(pwp, ctx);
    if (ctx_node == NULL || ctx_node->nn_type != NUS_TYPE_ELT
            || nus_namepool_string(pwp, ctx_node->nn_name) == NULL)
        return pin_value_null();

    return pin_op_element_close(esp, parsep, opp);
}

static pin_value_t
pin_op_message_open (PIN_OP_FUNC_ARGS)
{
    pin_capture_start(parsep, 1, 0);
    return pin_value_null();
}

static pin_value_t
pin_op_message_close (PIN_OP_FUNC_ARGS)
{
    pin_capture_flush(parsep);
    if (!nus_name_id_is_null(opp->nop_name))
        exit(1);
    return pin_value_null();
}

/*
 * Report a run-time error at op 'opp''s source, and count it in
 * pes_errors.  The run goes on.
 */
PSU_PRINTFLIKE(4, 5)
static void
pin_exec_error (pin_exec_state_t *esp, struct pin_parse_s *parsep,
                const nus_op_t *opp, const char *fmt, ...)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    va_list vap;

    fflush(stdout);
    va_start(vap, fmt);
    pin_report_srcv(pwp, &opp->nop_src, PSU_COMPLAIN_ERROR, fmt, vap);
    va_end(vap);

    esp->pes_errors += 1;
}

/*
 * Stop the run with the error in nop_name, for an instruction that
 * can only fail when it runs, like an extension element nothing
 * provides
 */
static pin_value_t
pin_op_fail (PIN_OP_FUNC_ARGS)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);

    fflush(stdout);
    pin_report_src(pwp, &opp->nop_src, PSU_COMPLAIN_FATAL, "%s",
                   nus_namepool_string(pwp, opp->nop_name));
    exit(1);
}

static pin_value_t
pin_op_comment_open (PIN_OP_FUNC_ARGS)
{
    pin_capture_start(parsep, 2, 0);
    return pin_value_null();
}

static pin_value_t
pin_op_comment_close (PIN_OP_FUNC_ARGS)
{
    pin_capture_flush(parsep);
    return pin_value_null();
}

static pin_value_t
pin_op_pi_open (PIN_OP_FUNC_ARGS)
{
    unsigned name_atom = (unsigned) nus_name_id_atom_of(opp->nop_name);
    pin_capture_start(parsep, 3, name_atom);
    return pin_value_null();
}

static pin_value_t
pin_op_pi_close (PIN_OP_FUNC_ARGS)
{
    pin_capture_flush(parsep);
    return pin_value_null();
}

/*
 * Append 'n' (a whole number) to 'xbp' as format token 'tok' (of
 * length 'toklen') writes it.  As in libxslt, the token's first
 * character picks the style: letters for "a" or "A", roman numerals
 * for "i" or "I" (up to 5000), else decimal, zero-padded to the
 * length of a token like "001".  Zero is always decimal, and
 * grouping applies to decimal only.
 */
static void
pin_exec_number_token (xo_buffer_t *xbp, double n, const char *tok,
		       size_t toklen, const char *gsep, int gsize)
{
    char buf[400];

    if ((*tok == 'a' || *tok == 'A') && n >= 1) {
	size_t len = 0;
	char base = *tok;
	for (double v = n; v >= 1 && len < sizeof(buf); ) {
	    v -= 1;
	    double digit = fmod(v, 26);
	    buf[len++] = base + (int) digit;
	    v = floor(v / 26);
	}
	while (len > 0)
	    xo_buf_append(xbp, &buf[--len], 1);
	return;
    }

    if ((*tok == 'i' || *tok == 'I') && n >= 1 && n <= 5000) {
	static const char *lower[] = { "m", "cm", "d", "cd", "c", "xc", "l",
				       "xl", "x", "ix", "v", "iv", "i" };
	static const char *upper[] = { "M", "CM", "D", "CD", "C", "XC", "L",
				       "XL", "X", "IX", "V", "IV", "I" };
	static const int vals[] = { 1000, 900, 500, 400, 100, 90, 50, 40,
				    10, 9, 5, 4, 1 };
	const char **names = (*tok == 'i') ? lower : upper;
	int v = (int) n;
	for (int i = 0; i < 13; i++) {
	    while (v >= vals[i]) {
		xo_buf_append_str(xbp, names[i]);
		v -= vals[i];
	    }
	}
	return;
    }

    int width = 1;
    if (toklen > 1 && tok[toklen - 1] == '1' && strspn(tok, "0") == toklen - 1)
	width = (int) toklen;

    int len = snprintf(buf, sizeof(buf), "%0*.0f", width, n);
    if (len < 0 || (size_t) len >= sizeof(buf))
	return;

    if (gsep == NULL || *gsep == '\0' || gsize <= 0) {
	xo_buf_append(xbp, buf, len);
	return;
    }

    for (int i = 0; i < len; i++) {
	if (i > 0 && (len - i) % gsize == 0)
	    xo_buf_append_str(xbp, gsep);
	xo_buf_append(xbp, &buf[i], 1);
    }
}

/*
 * Append the numbers nums[0..count) to xbp, written by format "fmt"
 * as XSLT says: the format alternates runs of letters and digits
 * (tokens) with other runs (separators).  A leading and a trailing
 * separator wrap the whole list.  Each number takes the next token,
 * and the last one once they run out; each one after the first is
 * preceded by the separator ahead of its token, or the last such
 * separator, or "." when there are none.  NaN and infinity are
 * written by name.  An empty list writes nothing.
 */
static void
pin_exec_number_format (xo_buffer_t *xbp, const char *fmt,
			const double *nums, uint32_t count,
			const char *gsep, int gsize)
{
    const char *tok = fmt;
    while (*tok && !isalnum((unsigned char) *tok))
	tok += 1;

    if (count == 0)
	return;

    /* The prefix; with no token at all, the whole format is one */
    xo_buf_append(xbp, fmt, tok - fmt);

    const char *suffix = tok + strlen(tok);
    while (suffix > tok && !isalnum((unsigned char) suffix[-1]))
	suffix -= 1;

    const char *sep = ".";
    size_t seplen = 1;
    size_t toklen = 0;
    const char *cp = tok;

    for (uint32_t i = 0; i < count; i++) {
	/* Move to the next token, if there's one before the suffix */
	if (i == 0 || cp < suffix) {
	    if (i > 0) {
		const char *sp = cp;
		while (cp < suffix && !isalnum((unsigned char) *cp))
		    cp += 1;
		sep = sp;
		seplen = cp - sp;
		tok = cp;
	    }

	    cp = tok;
	    while (cp < suffix && isalnum((unsigned char) *cp))
		cp += 1;
	    toklen = cp - tok;
	}

	if (i > 0)
	    xo_buf_append(xbp, sep, seplen);

	double n = nums[i];
	if (isnan(n))
	    xo_buf_append_str(xbp, "NaN");
	else if (isinf(n) && n > 0)
	    xo_buf_append_str(xbp, "Infinity");
	else if (toklen == 0)
	    pin_exec_number_token(xbp, n, "1", 1, gsep, gsize);
	else
	    pin_exec_number_token(xbp, n, tok, toklen, gsep, gsize);
    }

    xo_buf_append_str(xbp, suffix);
}

/*
 * Return the nodes of value v, in document order, as a new array (to
 * be freed by the caller), with their number in *countp.  The value
 * is freed.
 */
static nus_node_id_t *
pin_exec_number_nodes (pin_exec_state_t *esp, nus_workspace_t *pwp,
		       pin_value_t v, uint32_t *countp)
{
    const uint32_t *atoms = NULL;
    uint32_t count = 0;

    if (v.pv_type == PVT_NODESET && v.pv_atom < esp->pes_nodeset_count) {
	atoms = esp->pes_nodesets[v.pv_atom].pne_nodes;
	count = esp->pes_nodesets[v.pv_atom].pne_count;
    } else if (v.pv_type == PVT_NODE) {
	atoms = &v.pv_atom;
	count = 1;
    }

    nus_node_id_t *ids = xo_realloc(NULL, (count + 1) * sizeof(*ids) * 2);
    if (ids) {
	for (uint32_t i = 0; i < count; i++)
	    ids[i] = nus_node_id(atoms[i]);
	nus_nav_doc_sort(pwp, ids, ids + count + 1, count);
    } else
	count = 0;

    if (v.pv_type == PVT_NODESET)
	pin_exec_nodeset_free(esp, v.pv_atom);

    *countp = count;
    return ids;
}

/*
 * Keep only the nodes of ids[0..*countp) that are like "like": the
 * same type and expanded name, as xsl:number's default count wants.
 */
static void
pin_exec_number_like (nus_workspace_t *pwp, nus_node_id_t like,
		      nus_node_id_t *ids, uint32_t *countp)
{
    nus_node_t *lp = nus_node_addr(pwp, like);
    uint32_t kept = 0;

    for (uint32_t i = 0; i < *countp; i++) {
	nus_node_t *np = nus_node_addr(pwp, ids[i]);
	if (lp && np && np->nn_type == lp->nn_type
		&& nus_name_id_equal(np->nn_name, lp->nn_name)
		&& nus_name_id_equal(nus_nav_node_uri(pwp, np),
				     nus_nav_node_uri(pwp, lp)))
	    ids[kept++] = ids[i];
    }

    *countp = kept;
}

/*
 * Fill nums with the numbers for xsl:number's position levels (see
 * PIN_NUM_*), popping their nodes, and return how many there are, or
 * -1 for none.
 */
static int
pin_exec_number_count (pin_exec_state_t *esp, nus_workspace_t *pwp,
		       unsigned flags, double **numsp)
{
    int lvl = flags & PIN_NUM_LEVEL_MASK;
    nus_node_id_t *from = NULL, *sibs = NULL, *cands;
    uint32_t from_count = 0, sib_count = 0, cand_count;
    int top = esp->pes_seq_top;
    nus_node_id_t ctx = (top > 0) ? esp->pes_seq[top - 1].psf_context
	: nus_node_id_null_atom();
    int count = 0;

    if (flags & PIN_NUM_FROM)
	from = pin_exec_number_nodes(esp, pwp, pin_exec_pop(esp), &from_count);
    if (lvl != PIN_NUM_ANY)
	sibs = pin_exec_number_nodes(esp, pwp, pin_exec_pop(esp), &sib_count);
    cands = pin_exec_number_nodes(esp, pwp, pin_exec_pop(esp), &cand_count);

    if (flags & PIN_NUM_DEFAULT) {
	pin_exec_number_like(pwp, ctx, cands, &cand_count);
	if (sibs)
	    pin_exec_number_like(pwp, ctx, sibs, &sib_count);
    }

    /*
     * The nodes counted come after the last from= match.  For
     * level="any", that match is counted too; for the others, an
     * ancestor that matches from= stops the search before it's
     * counted.
     */
    uint32_t first = 0;
    if (from_count > 0) {
	nus_node_id_t last = from[from_count - 1];
	while (first < cand_count) {
	    int rc = nus_nav_doc_compare(pwp, cands[first], last);
	    if (rc > 0 || (rc == 0 && lvl == PIN_NUM_ANY))
		break;
	    first += 1;
	}
    }

    if (lvl == PIN_NUM_SINGLE && first < cand_count)
	first = cand_count - 1;	/* The nearest one */

    double *nums = xo_realloc(NULL, (cand_count + 1) * sizeof(*nums));
    if (nums == NULL) {
	count = -1;

    } else if (lvl == PIN_NUM_ANY) {
	nums[0] = cand_count - first;
	count = 1;

    } else {
	/*
	 * Each ancestor's number is one more than its counted preceding
	 * siblings.  Ancestors have different parents, so the siblings
	 * with its parent are its own.
	 */
	for (uint32_t i = first; i < cand_count; i++) {
	    nus_node_t *np = nus_node_addr(pwp, cands[i]);
	    nus_node_id_t parent = np ? np->nn_parent : nus_node_id_null_atom();
	    double n = 1;
	    for (uint32_t j = 0; j < sib_count; j++) {
		nus_node_t *sp = nus_node_addr(pwp, sibs[j]);
		if (sp && nus_node_id_equal(sp->nn_parent, parent))
		    n += 1;
	    }
	    nums[count++] = n;
	}
    }

    xo_free(from);
    xo_free(sibs);
    xo_free(cands);
    *numsp = nums;
    return count;
}

/*
 * The number of value v for xsl:number's value=: the value as a
 * number, rounded to an integer.  A negative value is 0, as libxslt
 * makes it.  The value is freed.
 */
static double
pin_exec_number_value (pin_exec_state_t *esp, nus_workspace_t *pwp,
		       pin_value_t v)
{
    double n;

    if (v.pv_type == PVT_BOOLEAN) {
	n = (v.pv_flags & PVF_TRUE) ? 1 : 0;
    } else {
	xo_buffer_t buf;
	xo_buf_init(&buf);
	const char *str = pin_exec_value_string(esp, pwp, v, &buf);
	char *ep;
	while (*str == ' ' || *str == '\t' || *str == '\n' || *str == '\r')
	    str += 1;
	n = strtod(str, &ep);
	while (*ep == ' ' || *ep == '\t' || *ep == '\n' || *ep == '\r')
	    ep += 1;
	if (ep == str || *ep != '\0')
	    n = NAN;
	xo_buf_cleanup(&buf);
    }

    if (v.pv_type == PVT_NODESET)
	pin_exec_nodeset_free(esp, v.pv_atom);

    if (isnan(n) || isinf(n))
	return n;

    n = floor(n + 0.5);
    return (n < 0) ? 0 : n;
}

/*
 * xsl:number: write the numbers, by the format.  nop_count's PIN_NUM_*
 * says what was pushed: a value, or the nodes to count by position.
 * The spec, "format\ngrouping-separator\ngrouping-size", is nop_name2
 * or was pushed (an AVT).
 */
static pin_value_t
pin_op_number (PIN_OP_FUNC_ARGS)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    unsigned flags = opp->nop_count;
    xo_buffer_t specbuf;
    const char *spec;

    xo_buf_init(&specbuf);
    if (flags & PIN_NUM_SPEC) {
	pin_value_t sv = pin_exec_pop(esp);
	spec = pin_exec_value_string(esp, pwp, sv, &specbuf);
	if (sv.pv_type == PVT_NODESET)
	    pin_exec_nodeset_free(esp, sv.pv_atom);
    } else
	spec = nus_namepool_string(pwp, opp->nop_name2);

    char *copy = pin_strdup(spec ? spec : "");
    xo_buf_cleanup(&specbuf);

    double value, *nums = NULL;
    int count;
    if ((flags & PIN_NUM_LEVEL_MASK) == PIN_NUM_VALUE) {
	value = pin_exec_number_value(esp, pwp, pin_exec_pop(esp));
	count = 1;
    } else
	count = pin_exec_number_count(esp, pwp, flags, &nums);

    if (copy == NULL || count < 0) {
	xo_free(nums);
	xo_free(copy);
	return pin_value_null();
    }

    char *gsep = strchr(copy, '\n');
    char *gsize = NULL;
    if (gsep) {
	*gsep++ = '\0';
	gsize = strchr(gsep, '\n');
	if (gsize)
	    *gsize++ = '\0';
    }
    const char *fmt = *copy ? copy : "1";

    xo_buffer_t xb;
    xo_buf_init(&xb);
    pin_exec_number_format(&xb, fmt, nums ? nums : &value, count, gsep,
			   gsize ? atoi(gsize) : 0);

    xo_buf_force_nul(&xb);
    const char *out = xo_buf_data(&xb, 0);
    if (*out)
	pin_insert_text(parsep, out, strlen(out), NUS_TYPE_TEXT);

    xo_buf_cleanup(&xb);
    xo_free(nums);
    xo_free(copy);
    return pin_value_null();
}

/*
 * Return the data type of a value written as text, as
 * xsltGetXPathDataType() classifies an XPath result: a number by
 * what it holds, a boolean as such, and anything else a string.
 */
static back_data_type_t
pin_exec_value_data_type (pin_exec_state_t *esp, nus_workspace_t *pwp,
			  pin_value_t v)
{
    if (v.pv_type == PVT_BOOLEAN)
	return BACK_DATA_TYPE_BOOLEAN;

    if (v.pv_type != PVT_NUMBER)
	return BACK_DATA_TYPE_STRING;

    double fval = strtod(pin_exec_value_str(esp, pwp, v), NULL);

    if (!isfinite(fval) || fval != trunc(fval))
	return BACK_DATA_TYPE_DOUBLE;
    if (fval >= (double) INT64_MIN && fval <= (double) INT64_MAX)
	return BACK_DATA_TYPE_INT64;
    if (fval >= 0 && fval <= (double) UINT64_MAX)
	return BACK_DATA_TYPE_UINT64;

    return BACK_DATA_TYPE_DOUBLE;
}

static pin_value_t
pin_op_emit (PIN_OP_FUNC_ARGS)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    pin_value_t v = pin_exec_pop(esp);
    nus_boolean_t noesc = (opp->nop_count & PIN_EMIT_NOESC) != 0;

    if (v.pv_type == PVT_NODESET) {
        /* Emit string value of first node in the nodeset */
        if (v.pv_atom < (uint32_t) esp->pes_nodeset_count) {
            pin_ns_entry_t *nsp = &esp->pes_nodesets[v.pv_atom];
            if (nsp->pne_count > 0) {
                nus_node_id_t nid = nus_node_id(nsp->pne_nodes[0]);
                xo_buffer_t buf;
                xo_buf_init(&buf);
                const char *str = nus_nav_node_text(pwp, nid, &buf);
                if (str)
                    pin_insert_text_esc(parsep, str, strlen(str),
                                          NUS_TYPE_TEXT, *str
                                          ? BACK_DATA_TYPE_STRING
                                          : BACK_DATA_TYPE_NONE, noesc);
                xo_buf_cleanup(&buf);
            }
        }
    } else if (v.pv_type == PVT_STRING || v.pv_type == PVT_NUMBER) {
        const char *str = pin_exec_value_str(esp, pwp, v);
        back_data_type_t data_type = (opp->nop_count & PIN_EMIT_LITERAL)
            ? (opp->nop_count & PIN_EMIT_DATA_TYPE_MASK)
            : pin_exec_value_data_type(esp, pwp, v);

        if (*str)
            pin_insert_text_esc(parsep, str, strlen(str), NUS_TYPE_TEXT,
                                  data_type, noesc);
    } else if (v.pv_type == PVT_BOOLEAN) {
        const char *str = (v.pv_flags & PVF_TRUE) ? "true" : "false";
        pin_insert_text_esc(parsep, str, strlen(str), NUS_TYPE_TEXT,
                              BACK_DATA_TYPE_BOOLEAN, noesc);
    } else if (v.pv_type == PVT_NODE) {
        /* A node's string value is the text of its whole subtree */
        nus_node_t *nodep = nus_node_addr(pwp, nus_node_id(v.pv_atom));
        if (nodep) {
            xo_buffer_t buf;
            xo_buf_init(&buf);
            nus_nav_text_collect(pwp, nodep, &buf);
            if (xo_buf_offset(&buf) > 0)
                pin_insert_text_esc(parsep, xo_buf_data(&buf, 0),
                                      xo_buf_offset(&buf), NUS_TYPE_TEXT,
                                      BACK_DATA_TYPE_STRING, noesc);
            xo_buf_cleanup(&buf);
        }
    }
    return pin_value_null();
}

static pin_value_t
pin_op_push_string (PIN_OP_FUNC_ARGS)
{
    pin_exec_push(esp, pin_value_string(nus_name_id_atom_of(opp->nop_name)));
    return pin_value_null();
}

static pin_value_t
pin_op_push_number (PIN_OP_FUNC_ARGS)
{
    pin_exec_push(esp, pin_value_number(nus_name_id_atom_of(opp->nop_name)));
    return pin_value_null();
}

static pin_value_t
pin_op_push_attr (PIN_OP_FUNC_ARGS)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    nus_node_t *nodep = nus_node_addr(pwp,
            esp->pes_seq[esp->pes_seq_top - 1].psf_context);

    pin_value_t result = pin_value_string(0);
    const char *str = nodep ? nus_get_attrib_string(pwp, nodep, opp->nop_name)
	: NULL;

    if (opp->nop_count & PIN_ATTR_TEST)
	result = pin_value_bool(str != NULL);
    else if (str)
	result = pin_exec_str_value(esp, PVT_STRING, str, strlen(str));

    pin_exec_push(esp, result);
    return pin_value_null();
}

static pin_value_t
pin_op_push_text (PIN_OP_FUNC_ARGS)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    nus_node_id_t ctx = esp->pes_seq[esp->pes_seq_top - 1].psf_context;

    const char *sel = nus_namepool_string(pwp, opp->nop_name);
    size_t slen = sel ? strlen(sel) : 0;
    nus_node_id_t target = nus_nav_node_at_path(pwp, ctx, sel ? sel : ".",
                                                 slen ? slen : 1);
    pin_value_t result = pin_value_string(0);
    if (!nus_node_id_is_null(target)) {
        xo_buffer_t buf;
        xo_buf_init(&buf);
        const char *str = nus_nav_node_text(pwp, target, &buf);
        if (str)
            result = pin_exec_str_value(esp, PVT_STRING, str, strlen(str));
        xo_buf_cleanup(&buf);
    }
    pin_exec_push(esp, result);
    return pin_value_null();
}

/*
 * Collect all nodes reachable from 'start' by descending the slash-separated
 * 'path', appending each terminal node to nodeset 'ns_idx'.
 * Only direct children are visited at each step (child:: axis).
 * A "." step leaves the current node unchanged; an empty step is a no-op.
 */
static void
pin_exec_collect_path (nus_workspace_t *pwp, pin_exec_state_t *esp,
                       nus_node_id_t start, const char *path, size_t plen,
                       uint32_t ns_idx)
{
    const char *slash = memchr(path, '/', plen);
    size_t step_len = slash ? (size_t)(slash - path) : plen;
    int last_step = (slash == NULL);
    const char *rest = slash ? slash + 1 : NULL;
    size_t rest_len = slash ? plen - step_len - 1 : 0;

    /* "." or empty step: current node is the anchor */
    if (step_len == 0 || (step_len == 1 && path[0] == '.')) {
        if (last_step)
            pin_exec_nodeset_append(esp, ns_idx,
                    pa_fixed_atom_of(nus_node_id_atom_of(start)));
        else
            pin_exec_collect_path(pwp, esp, start, rest, rest_len, ns_idx);
        return;
    }

    /* Named step: intern the name, then walk direct children only */
    char stepbuf[step_len + 1];
    memcpy(stepbuf, path, step_len);
    stepbuf[step_len] = '\0';

    nus_name_id_t step_name = nus_namepool_atom(pwp, stepbuf, FALSE);
    if (nus_name_id_is_null(step_name))
        return;  /* name not in pool -> no such elements exist */

    nus_node_t *node = nus_node_addr(pwp, start);
    if (node == NULL)
        return;

    nus_depth_t target_depth = node->nn_depth + 1;
    for (nus_node_id_t cid = nus_node_child(node);
            !nus_node_id_is_null(cid); ) {
        nus_node_t *child = nus_node_addr(pwp, cid);
        if (child == NULL || child->nn_depth < target_depth)
            break;
        if (child->nn_depth == target_depth
                && child->nn_type == NUS_TYPE_ELT
                && child->nn_ns_map == PA_NULL_ATOM
                && nus_name_id_equal(child->nn_name, step_name)) {
            if (last_step)
                pin_exec_nodeset_append(esp, ns_idx,
                        pa_fixed_atom_of(nus_node_id_atom_of(cid)));
            else
                pin_exec_collect_path(pwp, esp, cid, rest, rest_len, ns_idx);
        }
        cid = child->nn_next;
    }
}

static pin_value_t
pin_op_push_nodes (PIN_OP_FUNC_ARGS)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    nus_node_id_t ctx = esp->pes_seq[esp->pes_seq_top - 1].psf_context;

    uint32_t ns_idx = pin_exec_nodeset_alloc(esp);
    if (ns_idx == UINT32_MAX) {
        pin_exec_push(esp, pin_value_null());
        return pin_value_null();
    }

    const char *path = nus_namepool_string(pwp, opp->nop_name);
    if (path && path[0] != '\0')
        pin_exec_collect_path(pwp, esp, ctx, path, strlen(path), ns_idx);

    pin_exec_push(esp, pin_value_nodeset(ns_idx));
    return pin_value_null();
}

/*
 * XPath boolean() of any value type (XPath section 4.3).
 * For strings: "a string is true if and only if its length is non-zero."
 * Requires pwp to resolve a name pool atom for PVT_STRING.
 */
static int
pin_exec_value_is_true (pin_exec_state_t *esp, pin_value_t v,
			nus_workspace_t *pwp)
{
    if (v.pv_type == PVT_NODESET)
	return pin_exec_nodeset_is_true(esp, v);
    if (v.pv_type == PVT_STRING)
	return pin_exec_value_str(esp, pwp, v)[0] != '\0';
    if (v.pv_type == PVT_NUMBER) {
	/* Zero and NaN are false */
	double num = strtod(pin_exec_value_str(esp, pwp, v), NULL);
	return num == num && num != 0;
    }
    return pin_value_is_true(v);
}

static pin_value_t
pin_op_push_bool (PIN_OP_FUNC_ARGS)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    pin_value_t v = pin_exec_pop(esp);
    pin_exec_push(esp, pin_value_bool(pin_exec_value_is_true(esp, v, pwp)));
    return pin_value_null();
}

static pin_value_t
pin_op_push_node (PIN_OP_FUNC_ARGS)
{
    nus_node_id_t ctx = esp->pes_seq[esp->pes_seq_top - 1].psf_context;
    pin_exec_push(esp, pin_value_node(pa_fixed_atom_of(nus_node_id_atom_of(ctx))));
    return pin_value_null();
}

/* Stub for complex test expressions not yet supported; always evaluates false */
static pin_value_t
pin_op_complex_expr (PIN_OP_FUNC_ARGS)
{
    pin_exec_push(esp, pin_value_bool(0));
    return pin_value_null();
}

static pin_value_t
pin_op_if (PIN_OP_FUNC_ARGS)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    pin_value_t v = pin_exec_pop(esp);
    int truth = pin_exec_value_is_true(esp, v, pwp);

    if (!truth && esp->pes_seq_top > 0)
        esp->pes_seq[esp->pes_seq_top - 1].psf_pc = opp->nop_alt;

    return pin_value_null();
}

static pin_value_t
pin_op_goto (PIN_OP_FUNC_ARGS)
{
    if (esp->pes_seq_top > 0)
        esp->pes_seq[esp->pes_seq_top - 1].psf_pc = opp->nop_alt;
    return pin_value_null();
}

static pin_value_t
pin_op_jump (PIN_OP_FUNC_ARGS)
{
    return pin_value_null();
}

static pin_value_t
pin_op_discard (PIN_OP_FUNC_ARGS)
{
    pin_exec_pop(esp);
    return pin_value_null();
}

static pin_value_t
pin_op_store_var (PIN_OP_FUNC_ARGS)
{
    pin_value_t v = pin_exec_pop(esp);

    /* A global parameter given a value at run time takes that value */
    if (opp->nop_count & PIN_STORE_OVERRIDE) {
        nus_name_id_t ov = pin_rulebook_global_override_find(
                parsep->pp_rulebook, opp->nop_name);
        if (!nus_name_id_is_null(ov))
            v = pin_value_string(nus_name_id_atom_of(ov));
    }

    int own = (opp->nop_count & PIN_STORE_OWN) ? 1 : 0;
    if (!own)
        pin_exec_value_capture(esp, v);

    uint32_t name = nus_name_id_atom_of(opp->nop_name);
    pin_var_binding_t *vp = NULL;
    if (esp->pes_late_build && (opp->nop_count & PIN_STORE_GLOBAL)) {
        vp = pin_exec_var_place(esp, name);
        if (vp)
            esp->pes_unbuilt -= 1;
    }
    if (vp == NULL)
        vp = pin_exec_var_bind(esp, name);
    if (vp == NULL)
        return pin_value_null();

    pin_exec_var_assign(esp, vp, v, own);

    /*
     * A template or function that a later global calls must see this
     * one, before pin_exec_run_globals() finishes.
     */
    uint32_t count = (uint32_t) (vp - esp->pes_vars) + 1;
    if ((opp->nop_count & PIN_STORE_GLOBAL)
            && esp->pes_global_var_count < count)
        esp->pes_global_var_count = count;

    return pin_value_null();
}

static pin_value_t
pin_op_set_var (PIN_OP_FUNC_ARGS)
{
    pin_value_t v = pin_exec_pop(esp);

    int own = (opp->nop_count & PIN_STORE_OWN) ? 1 : 0;
    if (!own)
        pin_exec_value_capture(esp, v);

    pin_var_binding_t *vp = pin_exec_var_alloc(esp, parsep, opp,
            nus_name_id_atom_of(opp->nop_name));
    if (vp)
        pin_exec_var_assign(esp, vp, v, own);
    return pin_value_null();
}

/*
 * Return the value of variable "name": the newest binding in scope,
 * or else a global whose literal value is kept in the rulebook (it
 * gets a binding only when something assigns to it).
 */
static pin_value_t
pin_exec_var_value (pin_exec_state_t *esp, pin_parse_t *parsep,
                    nus_name_id_t name)
{
    pin_var_binding_t *vp = pin_exec_var_find(esp,
                                              nus_name_id_atom_of(name));
    if (vp)
        return vp->pvb_value;

    nus_name_id_t gval = pin_rulebook_global_find(parsep->pp_rulebook, name);
    if (nus_name_id_is_null(gval))
        return pin_value_null();

    return pin_value_string(nus_name_id_atom_of(gval));
}

static pin_value_t
pin_op_load_var (PIN_OP_FUNC_ARGS)
{
    uint32_t name = nus_name_id_atom_of(opp->nop_name);
    if (pin_exec_var_find(esp, name) == NULL
            && !pin_exec_var_is_global(parsep, name))
        pin_exec_var_undefined(parsep, opp,
                nus_namepool_string(pin_parse_workspace(parsep),
                                    opp->nop_name));

    pin_exec_push(esp, pin_exec_var_value(esp, parsep, opp->nop_name));
    return pin_value_null();
}

/*
 * Evaluate an AVT (Attribute Value Template) string stored in nop_name2.
 * Text outside braces is copied literally; {$var} and {@attr} are expanded.
 * {{ and }} are escapes for literal braces.  The result is pushed as a string.
 */
static pin_value_t
pin_op_push_avt (PIN_OP_FUNC_ARGS)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    const char *tmpl = nus_namepool_string(pwp, opp->nop_name2);
    if (tmpl == NULL) {
        pin_exec_push(esp, pin_value_null());
        return pin_value_null();
    }

    int top = esp->pes_seq_top;
    nus_node_id_t ctx = (top > 0) ? esp->pes_seq[top - 1].psf_context
                                   : nus_node_id_null_atom();
    xo_buffer_t buf;
    xo_buf_init(&buf);

    for (const char *p = tmpl; *p; ) {
        if (p[0] == '{' && p[1] == '{') {
            xo_buf_append(&buf, "{", 1);
            p += 2;
        } else if (p[0] == '}' && p[1] == '}') {
            xo_buf_append(&buf, "}", 1);
            p += 2;
        } else if (p[0] == '{') {
            const char *end = strchr(p + 1, '}');
            if (end == NULL)
                break;
            size_t elen = (size_t)(end - (p + 1));
            char expr[elen + 1];
            memcpy(expr, p + 1, elen);
            expr[elen] = '\0';

            if (expr[0] == '$') {
                /* Variable reference: look up in exec vars then globals */
                nus_name_id_t nid = nus_namepool_atom(pwp, expr + 1, FALSE);
                if (!nus_name_id_is_null(nid)) {
                    pin_var_binding_t *vp = pin_exec_var_find(esp,
                            nus_name_id_atom_of(nid));
                    if (vp) {
                        xo_buffer_t tbuf;
                        xo_buf_init(&tbuf);
                        xo_buf_append_str(&buf,
                                 pin_exec_value_string(esp, pwp,
                                                       vp->pvb_value, &tbuf));
                        xo_buf_cleanup(&tbuf);
                    } else {
                        pin_rulebook_t *rb = parsep->pp_rulebook;
                        nus_name_id_t gval = pin_rulebook_global_find(rb, nid);
                        if (nus_name_id_is_null(gval))
                            pin_exec_var_undefined(parsep, opp, expr + 1);

                        const char *gs = nus_namepool_string(pwp, gval);
                        if (gs)
                            xo_buf_append_str(&buf, gs);
                    }
                } else {
                    pin_exec_var_undefined(parsep, opp, expr + 1);
                }
            } else {
                pin_exec_eval_expr_append(pwp, ctx, expr, elen, &buf);
            }
            p = end + 1;
        } else {
            xo_buf_append(&buf, p, 1);
            p += 1;
        }
    }

    pin_value_t result = pin_value_null();
    if (xo_buf_offset(&buf) > 0)
        result = pin_exec_str_value(esp, PVT_STRING, xo_buf_data(&buf, 0),
                                    xo_buf_offset(&buf));
    xo_buf_cleanup(&buf);

    pin_exec_push(esp, result);
    return pin_value_null();
}

/* Forward declaration -- defined after the dispatch table */
static int pin_exec_seq_grow (pin_exec_state_t *esp);

/*
 * Push a new frame onto the op-sequence stack.
 * Returns 0 on success, -1 if realloc fails.
 */
int
pin_exec_push_seq_frame (pin_exec_state_t *esp, nus_op_id_t pc,
			 nus_node_id_t ctx)
{
    if (pin_exec_seq_grow(esp) < 0)
        return -1;

    int top = esp->pes_seq_top;
    esp->pes_seq[top].psf_pc = pc;
    esp->pes_seq[top].psf_context = ctx;
    esp->pes_seq[top].psf_is_call = PSF_CALL_NONE;
    esp->pes_seq[top].psf_saved_var_count = esp->pes_var_count;
    esp->pes_seq[top].psf_saved_nodeset_count = esp->pes_nodeset_count;
    esp->pes_seq[top].psf_saved_str_count = esp->pes_str_count;
    esp->pes_seq[top].psf_saved_frag_count = esp->pes_frag_count;
    esp->pes_seq[top].psf_param_base = 0;
    esp->pes_seq[top].psf_param_count = 0;
    esp->pes_seq[top].psf_iter = NULL;
    bzero(&esp->pes_seq[top].psf_rule, sizeof(esp->pes_seq[top].psf_rule));
    esp->pes_seq_top += 1;
    return 0;
}

/*
 * Evaluate a simple arithmetic binary expression of the form
 * "lhs OP rhs" where OP is + - * / surrounded by single spaces.
 * Hyphens within element names (like "life-span") do NOT contain spaces
 * so they are never mistaken for minus operators.
 * Returns 1 on success with result in *outp; 0 if not arithmetic.
 */
static int
pin_eval_arith (nus_workspace_t *pwp, nus_node_id_t cid,
                const char *expr, size_t elen, long *outp)
{
    /* Scan for " OP " pattern (spaces required around operator) */
    for (size_t i = 1; i + 2 < elen; i++) {
        if (expr[i] != ' ')
            continue;

        char op = expr[i + 1];
        if ((op != '+' && op != '-' && op != '*' && op != '/')
	    	|| expr[i + 2] != ' ')
            continue;

        /* Found: lhs is expr[0..i-1], rhs is expr[i+3..] */
        size_t llen = i;
        const char *rhs = expr + i + 3;
        size_t rlen = elen - i - 3;
        if (llen == 0 || rlen == 0)
            continue;

        /* Evaluate both sides: first try arithmetic (recursive), then path */
        long lval = 0, rval = 0;
        char lbuf[64] = "", rbuf[64] = "";

        /* Left side */
        long tmp;
        if (pin_eval_arith(pwp, cid, expr, llen, &tmp))
            lval = tmp;
        else {
            nus_node_id_t tgt = nus_nav_node_at_path(pwp, cid, expr, llen);
            if (nus_node_id_is_null(tgt))
                return 0;
            xo_buffer_t tbuf;
            xo_buf_init(&tbuf);
            const char *tx = nus_nav_node_text(pwp, tgt, &tbuf);
            if (tx)
                snprintf(lbuf, sizeof(lbuf), "%s", tx);
            xo_buf_cleanup(&tbuf);
            if (!tx)
                return 0;
            char *endp;
            lval = strtol(lbuf, &endp, 10);
            if (endp == lbuf)
                return 0;
        }

        /* Right side */
        if (pin_eval_arith(pwp, cid, rhs, rlen, &tmp))
            rval = tmp;
        else {
            nus_node_id_t tgt = nus_nav_node_at_path(pwp, cid, rhs, rlen);
            if (nus_node_id_is_null(tgt))
                return 0;
            xo_buffer_t tbuf;
            xo_buf_init(&tbuf);
            const char *tx = nus_nav_node_text(pwp, tgt, &tbuf);
            if (tx)
                snprintf(rbuf, sizeof(rbuf), "%s", tx);
            xo_buf_cleanup(&tbuf);
            if (!tx)
                return 0;
            char *endp;
            rval = strtol(rbuf, &endp, 10);
            if (endp == rbuf)
                return 0;
        }

        switch (op) {
        case '+': *outp = lval + rval; break;
        case '-': *outp = lval - rval; break;
        case '*': *outp = lval * rval; break;
        case '/': *outp = rval ? lval / rval : 0; break;
        }
        return 1;
    }
    return 0;
}

/*
 * Evaluate a general expression (path or arithmetic) against ctx_node,
 * appending the result as a natural string (no zero-padding) to bufp.
 * Used for xsl:variable and attribute-value expressions.
 */
void
pin_exec_eval_expr_append (nus_workspace_t *pwp, nus_node_id_t ctx_node,
                           const char *expr, size_t elen, xo_buffer_t *bufp)
{
    if (elen == 0 || nus_node_id_is_null(ctx_node))
        return;

    long arith_result;
    if (pin_eval_arith(pwp, ctx_node, expr, elen, &arith_result)) {
        char nbuf[32];
        int nlen = snprintf(nbuf, sizeof(nbuf), "%ld", arith_result);
        xo_buf_append(bufp, nbuf, nlen);
        return;
    }

    if (elen > 1 && expr[0] == '@') {
        nus_node_t *nodep = nus_node_addr(pwp, ctx_node);
        if (nodep) {
            char aname[elen];
            memcpy(aname, expr + 1, elen - 1);
            aname[elen - 1] = '\0';
            nus_name_id_t anid = nus_namepool_atom(pwp, aname, FALSE);
            if (!nus_name_id_is_null(anid)) {
                const char *val = nus_get_attrib_string(pwp, nodep, anid);
                if (val)
                    xo_buf_append_str(bufp, val);
            }
        }
        return;
    }

    /* "path/@name": the attribute of the node at path */
    const char *at = NULL;
    for (const char *cp = expr + elen; cp > expr; cp--) {
        if (cp[-1] == '/') {
            if (cp[0] == '@')
                at = cp;
            break;
        }
    }
    if (at != NULL) {
        nus_node_id_t owner = nus_nav_node_at_path(pwp, ctx_node, expr,
                                                    (size_t) (at - expr - 1));
        nus_node_t *nodep = nus_node_addr(pwp, owner);
        size_t alen = elen - (size_t) (at - expr) - 1;
        if (nodep && alen > 0) {
            char aname[alen + 1];
            memcpy(aname, at + 1, alen);
            aname[alen] = '\0';
            nus_name_id_t anid = nus_namepool_atom(pwp, aname, FALSE);
            if (!nus_name_id_is_null(anid)) {
                const char *val = nus_get_attrib_string(pwp, nodep, anid);
                if (val)
                    xo_buf_append_str(bufp, val);
            }
        }
        return;
    }

    nus_node_id_t target = nus_nav_node_at_path(pwp, ctx_node, expr, elen);
    if (!nus_node_id_is_null(target)) {
        /* nus_nav_node_text collects into bufp; a text node's own
         * string comes back instead, so append that */
        xo_off_t off = xo_buf_offset(bufp);
        const char *text = nus_nav_node_text(pwp, target, bufp);
        if (text && xo_buf_offset(bufp) == off)
            xo_buf_append_str(bufp, text);
        else if (text)
            bufp->xb_curp -= 1;	/* Drop node_text's NUL */
    }
}


/*
 * Parse val as an XPath number (optional whitespace, optional '-',
 * digits with an optional '.' fraction, and, as libxslt allows, an
 * optional exponent).  Returns false for anything else, which
 * XPath's number() turns into NaN.
 */
static bool
pin_sort_parse_number (const char *val, double *dp)
{
    const char *p = val;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        p += 1;

    const char *start = p;
    if (*p == '-')
        p += 1;

    int digits = 0;
    while (*p >= '0' && *p <= '9') {
        digits += 1;
        p += 1;
    }
    if (*p == '.') {
        p += 1;
        while (*p >= '0' && *p <= '9') {
            digits += 1;
            p += 1;
        }
    }
    if (digits == 0)
        return false;

    /* libxslt also accepts an exponent ("1e3"); match it */
    if (*p == 'e' || *p == 'E') {
        const char *q = p + 1;
        if (*q == '+' || *q == '-')
            q += 1;
        if (*q >= '0' && *q <= '9') {
            while (*q >= '0' && *q <= '9')
                q += 1;
            p = q;
        }
    }

    const char *end = p;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        p += 1;
    if (*p != '\0')
        return false;

    char nbuf[end - start + 1];
    memcpy(nbuf, start, end - start);
    nbuf[end - start] = '\0';
    *dp = strtod(nbuf, NULL);
    return true;
}

/*
 * An error reported while program 'idx' ran (e.g. an extension
 * function that failed) is fatal, as it is for XSLT: report it at
 * the expression's source line and stop, as xsl:message with
 * terminate does.  Callers clear the error before the run.
 */
void
pin_exec_eval_check (pin_rulebook_t *rb, uint32_t idx)
{
    const char *msg = pin_filter_last_compile_error();
    if (msg == NULL)
	return;

    nus_name_id_t text = nus_name_id_null_atom();
    nus_srcloc_t loc = pin_rulebook_eval_prog_src(rb, idx, &text);
    const char *fn = nus_srcloc_path(rb->prb_workspace, &loc);
    const char *expr = nus_name_id_is_null(text) ? NULL
	: nus_namepool_string(rb->prb_workspace, text);

    pin_report_run_fail(fn, (int) loc.nsl_line, expr, msg);
    exit(1);
}

/*
 * Does match pattern "pmp" match "node"?
 */
static nus_boolean_t
pin_exec_match_pat (pin_rulebook_t *rb, pin_exec_state_t *esp,
                    pin_match_pat_t *pmp, nus_node_id_t node)
{
    xo_filter_t *xfp = rb->prb_eval_xfp;
    if (xfp == NULL || pmp->pmp_prog >= rb->prb_eval_prog_count)
        return FALSE;

    pin_filter_set_esp(xfp, esp);

    uint32_t ns_count = 0;
    const nus_ns_map_t *ns_bindings = pin_rulebook_eval_prog_ns(rb,
            pmp->pmp_prog, &ns_count);
    pin_filter_set_compile_ns(xfp, ns_bindings, ns_count);

    xo_eval_ctx_t ctx = {
        .xec_node = pin_filter_eval_node(node),
        .xec_position = 1,
        .xec_size = 1,
    };
    struct xo_xparse_data_s *xdp = xo_filter_xparse_data(NULL, xfp);
    int is_boolean = 0, bool_value = 0, is_missing = 0;
    pin_filter_clear_compile_error();
    char *str = xo_eval_prog_run_ctx(NULL, xfp, xdp,
                                     rb->prb_eval_progs[pmp->pmp_prog],
                                     &ctx, &is_boolean, &bool_value,
                                     &is_missing);
    pin_exec_eval_check(rb, pmp->pmp_prog);
    nus_boolean_t matched = is_boolean ? (bool_value != 0)
        : (str != NULL && strcmp(str, "true") == 0);
    xo_free(str);

    return matched;
}

/*
 * Does a rule with import precedence "prec", priority "pri" and id
 * "rid" beat the best so far?  XSLT picks the higher import
 * precedence, then the higher priority, then the later in the
 * document.  Rule ids are allocated in document order, so they give
 * the order.
 */
static nus_boolean_t
pin_exec_rule_beats (int16_t prec, float pri, nus_rule_id_t rid,
                     int16_t best_prec, float best_pri, nus_rule_id_t best)
{
    if (nus_rule_id_is_null(best))
        return TRUE;
    if (prec != best_prec)
        return prec > best_prec;
    if (pri != best_pri)
        return pri > best_pri;

    return pa_fixed_atom_of(nus_rule_id_atom_of(rid))
        > pa_fixed_atom_of(nus_rule_id_atom_of(best));
}

/*
 * The current template rule, or NULL if there's none.  It is that of
 * the newest apply-templates loop's item, or of the template whose
 * ops the base frame runs.  A for-each makes it null; a call and a
 * slax:while keep the one below them.
 */
static const pin_cur_rule_t *
pin_exec_cur_rule (pin_exec_state_t *esp)
{
    for (int top = esp->pes_seq_top; top > 0; top--) {
        pin_exec_seq_frame_t *sfp = &esp->pes_seq[top - 1];
        pin_exec_iter_t *iterp = sfp->psf_iter;

        if (iterp != NULL) {
            if (iterp->pei_kind == PEIK_APPLY)
                return iterp->pei_rule.pcr_set ? &iterp->pei_rule : NULL;
            if (iterp->pei_kind != PEIK_WHILE)
                return NULL;	/* A for-each */

        } else if (sfp->psf_is_call == PSF_CALL_NONE)
            return sfp->psf_rule.pcr_set ? &sfp->psf_rule : NULL;
    }

    return NULL;
}

/*
 * The rule apply-templates runs for "child" in the loop's mode, or
 * NULL if none matches.  The name table gives the starting best; a
 * pattern is run only when it could beat that.
 *
 * For xsl:apply-imports (pei_imports), only rules below pei_prec
 * count.  The name table holds only each name's best rule, so the
 * ones it dropped come from prb_shadows.  The document node gets
 * prb_root_rule in the default mode, and the "/" rules in prb_shadows
 * in any mode.
 *
 * *pcp gets the rule's nr_tree_ops.  Every template's body is compiled
 * to them (pin_compile_template), so they are null only for an empty
 * body: the child is skipped, since the template writes nothing.  The
 * rule becomes the loop's current template rule (pei_rule).
 */
static nus_rule_t *
pin_exec_apply_rule (nus_workspace_t *pwp, pin_rulebook_t *rb,
                     pin_exec_state_t *esp, pin_exec_iter_t *iterp,
                     nus_node_id_t nid, nus_node_t *child, nus_op_id_t *pcp)
{
    nus_name_id_t mode = iterp->pei_name;
    nus_boolean_t imports = iterp->pei_imports;
    int16_t ceiling = iterp->pei_prec;

    *pcp = nus_op_id_null_atom();
    bzero(&iterp->pei_rule, sizeof(iterp->pei_rule));

    nus_rule_id_t best = nus_rule_id_null_atom();
    float best_pri = 0;
    int16_t best_prec = 0;

    /* A simple-name entry is unprefixed: it's in no namespace */
    nus_apply_entry_t *ep = NULL;
    nus_name_id_t name = nus_name_id_null_atom();
    if (child->nn_type == NUS_TYPE_ELT && child->nn_ns_map == PA_NULL_ATOM) {
        name = child->nn_name;
        ep = pin_rulebook_apply_find_entry(rb, mode, name);
    }
    if (ep != NULL && (!imports || ep->nae_import_prec < ceiling)) {
        best = ep->nae_rule;
        best_pri = ep->nae_priority;
        best_prec = ep->nae_import_prec;
    }

    /* A null name is the document node's: the "/" rules */
    nus_boolean_t is_root = (child->nn_type == NUS_TYPE_ROOT);
    if (is_root || (imports && !nus_name_id_is_null(name))) {
        if (is_root && !nus_rule_id_is_null(rb->prb_root_rule)
                && nus_name_id_is_null(rb->prb_root_name)
                && (!imports || rb->prb_root_prec < ceiling)) {
            nus_rule_t *root = pin_rulebook_rule(rb, rb->prb_root_rule);
            if (root && nus_name_id_equal(root->nr_mode, mode)) {
                best = rb->prb_root_rule;
                best_pri = rb->prb_root_pri;
                best_prec = rb->prb_root_prec;
            }
        }

        for (uint32_t i = 0; i < rb->prb_shadow_count; i++) {
            pin_shadow_rule_t *psrp = &rb->prb_shadows[i];
            if ((imports && psrp->psr_import_prec >= ceiling)
                    || !nus_name_id_equal(psrp->psr_mode, mode)
                    || !nus_name_id_equal(psrp->psr_name, name))
                continue;

            if (pin_exec_rule_beats(psrp->psr_import_prec,
                                    psrp->psr_priority, psrp->psr_rule,
                                    best_prec, best_pri, best)) {
                best = psrp->psr_rule;
                best_pri = psrp->psr_priority;
                best_prec = psrp->psr_import_prec;
            }
        }
    }

    for (uint32_t i = 0; !is_root && i < rb->prb_match_pat_count; i++) {
        pin_match_pat_t *pmp = &rb->prb_match_pats[i];
        if (!nus_name_id_equal(pmp->pmp_mode, mode))
            continue;
        if (imports && pmp->pmp_import_prec >= ceiling)
            continue;
        if (!pin_exec_rule_beats(pmp->pmp_import_prec, pmp->pmp_priority,
                                 pmp->pmp_rule, best_prec, best_pri, best))
            continue;
        if (!pin_exec_match_pat(rb, esp, pmp, nid))
            continue;

        best = pmp->pmp_rule;
        best_pri = pmp->pmp_priority;
        best_prec = pmp->pmp_import_prec;
    }

    if (nus_rule_id_is_null(best))
        return NULL;

    nus_rule_t *rule = pin_rulebook_rule(rb, best);
    if (rule == NULL)
        return NULL;

    iterp->pei_rule.pcr_mode = mode;
    iterp->pei_rule.pcr_prec = best_prec;
    iterp->pei_rule.pcr_set = 1;

    *pcp = rule->nr_tree_ops;
    if (nus_op_id_is_null(*pcp)) {
        const char *cname = (child->nn_type == NUS_TYPE_ELT)
            ? nus_namepool_string(pwp, child->nn_name) : NULL;
        psu_log("pin_exec: apply-templates: the template for \"%s\" "
                "is empty", cname ?: "text()");
    }

    return rule;
}

/*
 * Does a child belong to a PEIK_CHILD loop?
 */
static nus_boolean_t
pin_exec_iter_wants (pin_exec_iter_t *iterp, nus_node_t *child)
{
    return child->nn_type == NUS_TYPE_ELT
        && child->nn_ns_map == PA_NULL_ATOM
        && nus_name_id_equal(child->nn_name, iterp->pei_name);
}

/*
 * The next node of an apply-templates loop that has something to run,
 * with *pcp set to its ops.  Each node in the list counts for
 * position(), whatever runs for it.  The built-in templates are
 * XSLT's: an element with no rule applies templates to its children,
 * text is copied, and anything else gives nothing.
 */
static nus_node_id_t
pin_exec_iter_next_apply (pin_exec_state_t *esp, struct pin_parse_s *parsep,
                          pin_exec_iter_t *iterp, nus_op_id_t *pcp)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    pin_rulebook_t *rb = parsep->pp_rulebook;

    while (iterp->pei_pos < esp->pes_nodesets[iterp->pei_ns].pne_count) {
        pin_ns_entry_t *nsp = &esp->pes_nodesets[iterp->pei_ns];
        nus_node_id_t nid = nus_node_id(nsp->pne_nodes[iterp->pei_pos]);
        iterp->pei_pos += 1;

        nus_node_t *nodep = nus_node_addr(pwp, nid);
        if (nodep == NULL)
            continue;

        if (nodep->nn_type == NUS_TYPE_ELT
                || nodep->nn_type == NUS_TYPE_ROOT) {
            if (pin_exec_apply_rule(pwp, rb, esp, iterp, nid,
                                    nodep, pcp) == NULL)
                *pcp = rb->prb_apply_builtin;
            if (!nus_op_id_is_null(*pcp))
                return nid;

        } else if (nodep->nn_type == NUS_TYPE_TEXT
                   || nodep->nn_type == NUS_TYPE_UNESC) {
            /*
             * A text() or node() pattern's rule runs for text; an
             * empty one (no ops) drops it.
             */
            if (rb->prb_node_pats
                    && pin_exec_apply_rule(pwp, rb, esp, iterp,
                                           nid, nodep, pcp) != NULL) {
                if (!nus_op_id_is_null(*pcp))
                    return nid;
                continue;
            }

            const char *text = nus_textpool_string(pwp,
                    pa_arb_atom_of(nus_node_text(nodep)));
            if (text && *text)
                pin_insert_text(parsep, text, strlen(text), nodep->nn_type);

        } else if (nodep->nn_type == NUS_TYPE_COMMENT
                   || nodep->nn_type == NUS_TYPE_PI) {
            /* Only a pattern's rule gives anything for these */
            if (rb->prb_node_pats
                    && pin_exec_apply_rule(pwp, rb, esp, iterp,
                                           nid, nodep, pcp) != NULL
                    && !nus_op_id_is_null(*pcp))
                return nid;
        }
    }

    return nus_node_id_null_atom();
}

static nus_node_id_t
pin_exec_iter_next_item (pin_exec_state_t *esp, struct pin_parse_s *parsep,
                         pin_exec_iter_t *iterp, nus_op_id_t *pcp)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);

    *pcp = iterp->pei_body;

    switch (iterp->pei_kind) {
    case PEIK_NODESET:;
        pin_ns_entry_t *nsp = &esp->pes_nodesets[iterp->pei_ns];
        if (iterp->pei_pos >= nsp->pne_count)
            break;

        uint32_t pos = iterp->pei_pos;
        iterp->pei_pos += 1;
        return nus_node_id(nsp->pne_nodes[pos]);

    case PEIK_APPLY:
        return pin_exec_iter_next_apply(esp, parsep, iterp, pcp);

    case PEIK_CHILD:
        /*
         * The last child's nn_next points back at the parent, so the
         * walk ends on depth, not on a null link.
         */
        while (!nus_node_id_is_null(iterp->pei_next)) {
            nus_node_id_t cid = iterp->pei_next;
            nus_node_t *child = nus_node_addr(pwp, cid);
            if (child == NULL || child->nn_depth <= iterp->pei_depth)
                break;

            iterp->pei_next = child->nn_next;
            if (pin_exec_iter_wants(iterp, child))
                return cid;
        }
        iterp->pei_next = nus_node_id_null_atom();
        break;
    }

    return nus_node_id_null_atom();
}

static nus_node_id_t
pin_exec_iter_next (pin_exec_state_t *esp, struct pin_parse_s *parsep,
                    pin_exec_iter_t *iterp, nus_op_id_t *pcp)
{
    nus_node_id_t item = pin_exec_iter_next_item(esp, parsep, iterp, pcp);
    if (nus_node_id_is_null(item))
        return item;

    /* An apply loop's position counts the nodes it ran nothing for */
    if (iterp->pei_kind == PEIK_APPLY)
        iterp->pei_count = iterp->pei_pos;
    else
        iterp->pei_count += 1;

    return item;
}

/*
 * The loop's size, for last().  A child loop counts what's left of its
 * walk the first time it's asked.
 */
static uint32_t
pin_exec_iter_size (pin_exec_state_t *esp, struct pin_parse_s *parsep,
                    pin_exec_iter_t *iterp)
{
    if (iterp->pei_size != 0)
        return iterp->pei_size;

    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    uint32_t size = iterp->pei_count;

    switch (iterp->pei_kind) {
    case PEIK_NODESET:
    case PEIK_APPLY:
        size = esp->pes_nodesets[iterp->pei_ns].pne_count;
        break;

    case PEIK_CHILD:
        for (nus_node_id_t cid = iterp->pei_next; !nus_node_id_is_null(cid); ) {
            nus_node_t *child = nus_node_addr(pwp, cid);
            if (child == NULL || child->nn_depth <= iterp->pei_depth)
                break;

            if (pin_exec_iter_wants(iterp, child))
                size += 1;
            cid = child->nn_next;
        }
        break;
    }

    iterp->pei_size = size;
    return size;
}

/*
 * The XPath context for an expression run in the top frame: its
 * context node, and the position and size from the loop that gave
 * that node.  A call keeps its caller's context, so the walk passes
 * through call frames.  Outside any loop, the node is alone: 1 of 1.
 */
static void
pin_exec_eval_ctx (pin_exec_state_t *esp, struct pin_parse_s *parsep,
                   xo_eval_ctx_t *ctxp)
{
    int top = esp->pes_seq_top - 1;
    nus_node_id_t ctx = esp->pes_seq[top].psf_context;

    ctxp->xec_node = pin_filter_eval_node(ctx);
    ctxp->xec_position = 1;
    ctxp->xec_size = 1;

    for (int i = top; i >= 0; i--) {
        pin_exec_seq_frame_t *frame = &esp->pes_seq[i];
        pin_exec_iter_t *iterp = frame->psf_iter;

        /* A while loop has no items; its context is the enclosing one */
        if (iterp != NULL && iterp->pei_kind == PEIK_WHILE)
            continue;

        if (iterp != NULL) {
            if (nus_node_id_equal(frame->psf_context, ctx)) {
                ctxp->xec_position = iterp->pei_count;
                ctxp->xec_size = pin_exec_iter_size(esp, parsep, iterp);
            }
            break;
        }

        if (!frame->psf_is_call)
            break;
    }
}

static void
pin_exec_iter_free (pin_exec_state_t *esp, pin_exec_iter_t *iterp)
{
    if (iterp->pei_kind == PEIK_NODESET || iterp->pei_kind == PEIK_APPLY)
        pin_exec_nodeset_free(esp, iterp->pei_ns);

    xo_free(iterp);
}

/*
 * Start a loop: push one frame for its first item, which keeps
 * "iterp" and takes each next item from it.  The frame frees it when
 * the loop ends.
 */
static void
pin_exec_push_iter (pin_exec_state_t *esp, struct pin_parse_s *parsep,
                    pin_exec_iter_t *iterp)
{
    nus_op_id_t pc;
    nus_node_id_t item = pin_exec_iter_next(esp, parsep, iterp, &pc);

    if (nus_node_id_is_null(item)
            || pin_exec_push_seq_frame(esp, pc, item) < 0) {
        pin_exec_iter_free(esp, iterp);
        return;
    }

    esp->pes_seq[esp->pes_seq_top - 1].psf_iter = iterp;
}

/*
 * One xsl:sort key, from a spec line built by pin_compile_sort_spec().
 */
typedef struct pin_sort_key_s {
    uint32_t psk_prog;          /* Index of the key's program */
    bool psk_desc;              /* order="descending" */
    bool psk_number;            /* data-type="number" */
} pin_sort_key_t;

/*
 * What the comparison function needs.  qsort() has no portable way to
 * pass it, and a sort never runs inside another one's comparisons (the
 * keys are all evaluated first), so a file-scope pointer serves.
 */
typedef struct pin_sort_ctx_s {
    pin_sort_key_t *psc_keys;   /* The keys, primary first */
    uint32_t psc_nkeys;         /* Number of keys */
    char **psc_text;            /* Item i, key k: psc_text[i * nkeys + k] */
    double *psc_num;            /* Same layout; NAN for not a number */
} pin_sort_ctx_t;

static pin_sort_ctx_t *pin_sort_ctx;

/*
 * Compare two items by their keys, then by their place in the input,
 * so ties keep document order in both directions.  A text key compares
 * bytes, as libxslt does.  A number key puts NaN before every number,
 * and descending reverses that along with the rest.
 */
static int
pin_sort_compare (const void *ap, const void *bp)
{
    uint32_t a = *(const uint32_t *) ap;
    uint32_t b = *(const uint32_t *) bp;
    pin_sort_ctx_t *ctxp = pin_sort_ctx;

    for (uint32_t k = 0; k < ctxp->psc_nkeys; k++) {
        size_t ia = (size_t) a * ctxp->psc_nkeys + k;
        size_t ib = (size_t) b * ctxp->psc_nkeys + k;
        int rc;

        if (ctxp->psc_keys[k].psk_number) {
            double da = ctxp->psc_num[ia];
            double db = ctxp->psc_num[ib];
            if (isnan(da) || isnan(db))
                rc = isnan(da) ? (isnan(db) ? 0 : -1) : 1;
            else
                rc = (da < db) ? -1 : (da > db) ? 1 : 0;
        } else {
            rc = strcmp(ctxp->psc_text[ia], ctxp->psc_text[ib]);
        }

        if (rc != 0)
            return ctxp->psc_keys[k].psk_desc ? -rc : rc;
    }

    return (a < b) ? -1 : (a > b) ? 1 : 0;
}

char *
pin_exec_eval_string (pin_rulebook_t *rb, pin_exec_state_t *esp, uint32_t idx,
                      nus_node_id_t node, uint32_t position, uint32_t size)
{
    char *str = NULL;

    if (idx < rb->prb_eval_prog_count && rb->prb_eval_xfp != NULL) {
        xo_filter_t *xfp = rb->prb_eval_xfp;
        pin_filter_set_esp(xfp, esp);

        uint32_t ns_count = 0;
        const nus_ns_map_t *ns_bindings = pin_rulebook_eval_prog_ns(rb, idx,
                                                                    &ns_count);
        pin_filter_set_compile_ns(xfp, ns_bindings, ns_count);

        xo_eval_ctx_t ctx = {
            .xec_node = pin_filter_eval_node(node),
            .xec_position = position,
            .xec_size = size,
        };
        struct xo_xparse_data_s *xdp = xo_filter_xparse_data(NULL, xfp);
        int is_boolean = 0, bool_value = 0, is_missing = 0;
        pin_filter_clear_compile_error();
        str = xo_eval_prog_run_ctx(NULL, xfp, xdp, rb->prb_eval_progs[idx],
                                   &ctx, &is_boolean, &bool_value,
                                   &is_missing);
        pin_exec_eval_check(rb, idx);
        if (is_boolean && str == NULL)
            str = pin_strdup(bool_value ? "true" : "false");
    }

    return str ?: pin_strdup("");
}

/*
 * Sort nodes[count] in place by the keys in spec (see
 * pin_compile_sort_spec()), for both engines.  Each key is evaluated
 * once per item, with the item as the context node and its place in
 * the unsorted list as position(), as XSLT says.  esp gives the
 * variables the keys can see.
 */
void
pin_sort_nodes (struct pin_parse_s *parsep, pin_exec_state_t *esp,
                const char *spec, nus_node_id_t *nodes, uint32_t count)
{
    if (spec == NULL || *spec == '\0' || count < 2)
        return;

    uint32_t nkeys = 1;
    for (const char *cp = spec; *cp; cp++)
        if (*cp == '\n')
            nkeys += 1;

    pin_sort_key_t keys[nkeys];
    const char *cp = spec;
    for (uint32_t k = 0; k < nkeys; k++) {
        keys[k].psk_desc = false;
        keys[k].psk_number = false;
        while (*cp == '-' || *cp == '#') {
            if (*cp == '-')
                keys[k].psk_desc = true;
            else
                keys[k].psk_number = true;
            cp += 1;
        }

        char *ep;
        keys[k].psk_prog = (uint32_t) strtoul(cp, &ep, 10);
        cp = (*ep == '\n') ? ep + 1 : ep;
    }

    size_t nvals = (size_t) count * nkeys;
    char **text = pin_calloc(nvals, sizeof(*text));
    double *num = pin_calloc(nvals, sizeof(*num));
    uint32_t *order = pin_calloc(count, sizeof(*order));
    nus_node_id_t *sorted = pin_calloc(count, sizeof(*sorted));
    if (text == NULL || num == NULL || order == NULL || sorted == NULL)
        goto done;

    pin_rulebook_t *rb = parsep->pp_rulebook;
    for (uint32_t i = 0; i < count; i++) {
        order[i] = i;
        for (uint32_t k = 0; k < nkeys; k++) {
            size_t vi = (size_t) i * nkeys + k;
            text[vi] = pin_exec_eval_string(rb, esp, keys[k].psk_prog,
                                            nodes[i], i + 1, count);
            if (keys[k].psk_number) {
                double d;
                num[vi] = (text[vi] && pin_sort_parse_number(text[vi], &d))
                    ? d : NAN;
            }
        }
    }

    pin_sort_ctx_t ctx = {
        .psc_keys = keys,
        .psc_nkeys = nkeys,
        .psc_text = text,
        .psc_num = num,
    };
    pin_sort_ctx = &ctx;
    qsort(order, count, sizeof(*order), pin_sort_compare);
    pin_sort_ctx = NULL;

    for (uint32_t i = 0; i < count; i++)
        sorted[i] = nodes[order[i]];
    memcpy(nodes, sorted, count * sizeof(*nodes));

 done:
    if (text) {
        for (size_t i = 0; i < nvals; i++)
            xo_free(text[i]);
    }
    xo_free(text);
    xo_free(num);
    xo_free(order);
    xo_free(sorted);
}

static pin_value_t
pin_op_for_each (PIN_OP_FUNC_ARGS)
{
    /*
     * A stacked selection is a fresh slot from PIN_OP_EVAL_VALUE,
     * which the loop owns.  Selecting anything but nodes is an error
     * in XSLT; here it selects nothing.
     */
    uint32_t sel_ns = UINT32_MAX;
    if (opp->nop_count) {
        pin_value_t v = pin_exec_pop(esp);
        if (v.pv_type == PVT_NODESET)
            sel_ns = v.pv_atom;
        else if (v.pv_type != PVT_NULL)
            psu_log("pin_exec: for-each: select is not a node-set");
    }

    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    nus_node_id_t parent_id = esp->pes_seq[esp->pes_seq_top - 1].psf_context;
    nus_node_t *parent = nus_node_addr(pwp, parent_id);
    if (nus_op_id_is_null(opp->nop_alt) || parent == NULL
            || (opp->nop_count && sel_ns == UINT32_MAX)) {
        if (sel_ns != UINT32_MAX)
            pin_exec_nodeset_free(esp, sel_ns);
        return pin_value_null();
    }

    const char *spec = nus_namepool_string(pwp, opp->nop_name2);
    bool has_sort = (spec && *spec);

    pin_exec_iter_t *iterp = pin_calloc(1, sizeof(*iterp));
    if (iterp == NULL)
        return pin_value_null();

    iterp->pei_body = opp->nop_alt;
    iterp->pei_name = opp->nop_name;

    /*
     * A single step is matched against the context node's children as
     * the loop goes.  A multi-step path ("a/b/c") is collected in
     * document order by pin_exec_collect_path().
     */
    const char *path = nus_namepool_string(pwp, opp->nop_name);
    if (sel_ns != UINT32_MAX) {
        iterp->pei_ns = sel_ns;
        iterp->pei_kind = PEIK_NODESET;
    } else if (path && strchr(path, '/') != NULL) {
        iterp->pei_ns = pin_exec_nodeset_alloc(esp);
        if (iterp->pei_ns == UINT32_MAX) {
            xo_free(iterp);
            return pin_value_null();
        }
        pin_exec_collect_path(pwp, esp, parent_id, path, strlen(path),
                              iterp->pei_ns);
        iterp->pei_kind = PEIK_NODESET;
    } else {
        iterp->pei_kind = PEIK_CHILD;
        iterp->pei_depth = parent->nn_depth;
        iterp->pei_next = nus_node_child(parent);
    }

    /*
     * A sorted loop needs all its items before the first one runs:
     * they're collected, sorted, and given out as a node-set.
     */
    if (has_sort) {
        uint32_t count = 0, size = 0;
        nus_node_id_t *items = NULL;
        for (;;) {
            nus_op_id_t pc;
            nus_node_id_t item = pin_exec_iter_next_item(esp, parsep, iterp,
                                                         &pc);
            if (nus_node_id_is_null(item))
                break;

            if (count >= size) {
                uint32_t newsize = size ? size * 2 : 16;
                nus_node_id_t *np = xo_realloc(items, newsize * sizeof(*np));
                if (np == NULL)
                    break;
                items = np;
                size = newsize;
            }
            items[count] = item;
            count += 1;
        }

        pin_sort_nodes(parsep, esp, spec, items, count);

        if (iterp->pei_kind == PEIK_NODESET)
            pin_exec_nodeset_free(esp, iterp->pei_ns);

        iterp->pei_ns = pin_exec_nodeset_alloc(esp);
        if (iterp->pei_ns == UINT32_MAX) {
            xo_free(items);
            xo_free(iterp);
            return pin_value_null();
        }
        for (uint32_t i = 0; i < count; i++)
            pin_exec_nodeset_append(esp, iterp->pei_ns,
                    pa_fixed_atom_of(nus_node_id_atom_of(items[i])));
        xo_free(items);

        iterp->pei_kind = PEIK_NODESET;
        iterp->pei_pos = 0;
        iterp->pei_count = 0;
        iterp->pei_size = count;
    }

    pin_exec_push_iter(esp, parsep, iterp);
    return pin_value_null();
}

/*
 * slax:while: run a loop frame whose pass (nop_alt) is the test, a
 * WHILE_TEST, and the body.  The frame keeps the context node, and
 * each pass ends as a for-each item does, so its locals go.
 */
static pin_value_t
pin_op_while (PIN_OP_FUNC_ARGS)
{
    if (nus_op_id_is_null(opp->nop_alt))
        return pin_value_null();

    pin_exec_iter_t *iterp = pin_calloc(1, sizeof(*iterp));
    if (iterp == NULL)
        return pin_value_null();

    iterp->pei_kind = PEIK_WHILE;
    iterp->pei_body = opp->nop_alt;

    nus_node_id_t ctx = esp->pes_seq[esp->pes_seq_top - 1].psf_context;
    if (pin_exec_push_seq_frame(esp, iterp->pei_body, ctx) < 0) {
        xo_free(iterp);
        return pin_value_null();
    }

    esp->pes_seq[esp->pes_seq_top - 1].psf_iter = iterp;
    return pin_value_null();
}

/*
 * The while loop's test: when it's false, the pass and the loop end.
 * Only the loop frame runs this op, so it's the top frame.
 */
static pin_value_t
pin_op_while_test (PIN_OP_FUNC_ARGS)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    pin_value_t v = pin_exec_pop(esp);

    if (pin_exec_value_is_true(esp, v, pwp))
        return pin_value_null();

    pin_exec_seq_frame_t *sfp = &esp->pes_seq[esp->pes_seq_top - 1];
    if (sfp->psf_iter && sfp->psf_iter->pei_kind == PEIK_WHILE)
        sfp->psf_iter->pei_pos = 1;
    sfp->psf_pc = nus_op_id_null_atom();

    return pin_value_null();
}

/*
 * Start a redirect (redirect:write, exsl:document, saxon:output): pop
 * the URL, open the file, and send output to a sink for it until the
 * REDIRECT_CLOSE.  The URL is a path relative to the cwd.  If the
 * file won't open, the body's output is built and dropped.
 */
static pin_value_t
pin_op_redirect_open (PIN_OP_FUNC_ARGS)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    pin_value_t v = pin_exec_pop(esp);
    xo_buffer_t xb;

    if (esp->pes_redirect_count == esp->pes_redirect_max) {
        uint32_t max = esp->pes_redirect_max ? esp->pes_redirect_max * 2 : 4;
        FILE **fpp = xo_realloc(esp->pes_redirects, max * sizeof(*fpp));
        if (fpp == NULL)
            return pin_value_null();
        esp->pes_redirects = fpp;
        esp->pes_redirect_max = max;
    }

    xo_buf_init(&xb);
    const char *url = pin_exec_value_string(esp, pwp, v, &xb);
    unsigned flags = opp->nop_count;
    FILE *fp = NULL;

    if (url == NULL || *url == '\0')
        pin_exec_error(esp, parsep, opp, "redirect: empty file name");
    else {
        fp = fopen(url, (flags & PIN_REDIRECT_APPEND) ? "a" : "w");
        if (fp == NULL)
            pin_exec_error(esp, parsep, opp, "redirect: cannot open '%s': %s",
                           url, strerror(errno));
    }
    xo_buf_cleanup(&xb);

    if (fp) {
        const char *method = nus_name_id_is_null(opp->nop_name)
            ? NULL : nus_namepool_string(pwp, opp->nop_name);
        unsigned sflags = PIN_OUTPUT_SELECT_F_FLAT
            | PIN_OUTPUT_SELECT_F_WIDTH(parsep->pp_indent_width);
        nus_output_stream_t stream;
        nus_output_t sink;

        if (flags & PIN_REDIRECT_INDENT)
            sflags |= PIN_OUTPUT_SELECT_F_INDENT;
        if (flags & PIN_REDIRECT_DECL)
            sflags |= PIN_OUTPUT_SELECT_F_DECL;

        if (nus_output_stream_file_init(&stream, fp) < 0
                || pin_output_select_init(&sink, NULL, pwp, method,
                                          &stream, sflags) < 0
                || pin_parse_sink_push(parsep, &sink) < 0) {
            fclose(fp);
            fp = NULL;
        }
    }

    if (fp == NULL) {
        nus_node_id_t root = pin_parse_build_push(parsep,
                                                  nus_node_id_null_atom());
        if (nus_node_id_is_null(root))
            return pin_value_null();
        pin_exec_frag_add(esp, root);
    }

    esp->pes_redirects[esp->pes_redirect_count] = fp;
    esp->pes_redirect_count += 1;
    return pin_value_null();
}

/*
 * End the innermost redirect: finish its sink and close its file, so
 * a later document() reads it whole.
 */
static pin_value_t
pin_op_redirect_close (PIN_OP_FUNC_ARGS)
{
    if (esp->pes_redirect_count == 0)
        return pin_value_null();

    pin_parse_sink_pop(parsep);

    esp->pes_redirect_count -= 1;
    FILE *fp = esp->pes_redirects[esp->pes_redirect_count];
    if (fp)
        fclose(fp);

    return pin_value_null();
}

/*
 * slax:trace: when there's no trace output, skip past the TRACE (to
 * nop_alt), so the select or body isn't run, as in libslax.
 */
static pin_value_t
pin_op_trace_test (PIN_OP_FUNC_ARGS)
{
    if (!pin_filter_trace_enabled() && esp->pes_seq_top > 0)
        esp->pes_seq[esp->pes_seq_top - 1].psf_pc = opp->nop_alt;
    return pin_value_null();
}

/*
 * Pop the slax:trace value and write it to the trace.
 */
static pin_value_t
pin_op_trace (PIN_OP_FUNC_ARGS)
{
    pin_value_t v = pin_exec_pop(esp);

    pin_filter_trace(pin_rulebook_get_eval_filter(parsep->pp_rulebook),
                     esp, v);
    return pin_value_null();
}

/*
 * Sort node-set "idx" in place by "spec".
 */
static void
pin_exec_nodeset_sort (pin_exec_state_t *esp, struct pin_parse_s *parsep,
                       uint32_t idx, const char *spec)
{
    uint32_t count = esp->pes_nodesets[idx].pne_count;
    if (count < 2)
        return;

    nus_node_id_t *items = pin_calloc(count, sizeof(*items));
    if (items == NULL)
        return;

    for (uint32_t i = 0; i < count; i++)
        items[i] = nus_node_id(esp->pes_nodesets[idx].pne_nodes[i]);

    pin_sort_nodes(parsep, esp, spec, items, count);

    /* The keys can make node-sets, so the array may have moved */
    uint32_t *nodes = esp->pes_nodesets[idx].pne_nodes;
    for (uint32_t i = 0; i < count; i++)
        nodes[i] = pa_fixed_atom_of(nus_node_id_atom_of(items[i]));

    xo_free(items);
}

/*
 * xsl:apply-templates: run each selected node's rule, in order, with
 * the selected list as the context for position() and last().  The
 * nodes are the context node's children, or a node-set the select
 * pushed.  The built-in template for an element (prb_apply_builtin)
 * comes here too, and takes the mode of the loop that reached it.
 *
 * The loop's frame holds the staged with-params, so each template it
 * runs reads them as a called one does; they're dropped when the
 * loop ends.
 *
 * xsl:apply-imports comes here too: a one-node loop over the context
 * node in the template's mode, with only rules below the template's
 * import precedence (nop_count) in the running.  In a named template
 * (PIN_AI_CALLER), the template is the current template rule.
 */
static pin_value_t
pin_op_apply (PIN_OP_FUNC_ARGS)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    pin_exec_seq_frame_t *frame = &esp->pes_seq[esp->pes_seq_top - 1];
    nus_node_id_t parent_id = frame->psf_context;
    nus_name_id_t mode = opp->nop_name;
    nus_boolean_t imports = (opp->nop_type == PIN_OP_APPLY_IMPORTS);
    unsigned kind = imports ? PIN_APPLY_SELF
        : opp->nop_count & PIN_APPLY_KIND_MASK;
    uint32_t nparams = imports ? 0 : opp->nop_count >> PIN_APPLY_PARAM_SHIFT;
    uint32_t param_base = (esp->pes_pending_count >= nparams)
        ? esp->pes_pending_count - nparams : 0;
    uint32_t ns = UINT32_MAX;
    int16_t prec = (int16_t) opp->nop_count;

    if (imports && opp->nop_count == PIN_AI_CALLER) {
        const pin_cur_rule_t *rulep = pin_exec_cur_rule(esp);
        if (rulep == NULL) {
            pin_exec_error(esp, parsep, opp, "xsl:apply-imports: there's "
                           "no current template rule here");
            return pin_value_null();
        }

        mode = rulep->pcr_mode;
        prec = rulep->pcr_prec;
    }

    if (kind == PIN_APPLY_POP) {
        pin_value_t v = pin_exec_pop(esp);
        if (v.pv_type == PVT_NODESET)
            ns = v.pv_atom;
        else if (v.pv_type != PVT_NULL)
            psu_log("pin_exec: apply-templates: select is not a node-set");
        if (ns == UINT32_MAX) {
            esp->pes_pending_count = param_base;
            return pin_value_null();
        }

    } else if (kind == PIN_APPLY_SELF) {
        if (!imports)
            mode = pin_parse_current_mode(parsep);

        ns = pin_exec_nodeset_alloc(esp);
        if (ns == UINT32_MAX) {
            esp->pes_pending_count = param_base;
            return pin_value_null();
        }

        pin_exec_nodeset_append(esp, ns,
                pa_fixed_atom_of(nus_node_id_atom_of(parent_id)));

    } else {
        if (kind == PIN_APPLY_BUILTIN && frame->psf_iter != NULL)
            mode = frame->psf_iter->pei_name;

        nus_node_t *parent = nus_node_addr(pwp, parent_id);
        ns = parent ? pin_exec_nodeset_alloc(esp) : UINT32_MAX;
        if (ns == UINT32_MAX) {
            esp->pes_pending_count = param_base;
            return pin_value_null();
        }

        /* The last child's nn_next is the parent, so stop on depth */
        for (nus_node_id_t cid = nus_node_child(parent);
                !nus_node_id_is_null(cid); ) {
            nus_node_t *child = nus_node_addr(pwp, cid);
            if (child == NULL || child->nn_depth <= parent->nn_depth)
                break;

            nus_node_type_t type = child->nn_type;
            if (type != NUS_TYPE_ATTRIB && type != NUS_TYPE_ATSTR
                    && type != NUS_TYPE_NS && type != NUS_TYPE_NSPREF)
                pin_exec_nodeset_append(esp, ns,
                        pa_fixed_atom_of(nus_node_id_atom_of(cid)));
            cid = child->nn_next;
        }
    }

    const char *spec = nus_namepool_string(pwp, opp->nop_name2);
    if (spec && *spec)
        pin_exec_nodeset_sort(esp, parsep, ns, spec);

    pin_exec_iter_t *iterp = pin_calloc(1, sizeof(*iterp));
    if (iterp == NULL) {
        pin_exec_nodeset_free(esp, ns);
        esp->pes_pending_count = param_base;
        return pin_value_null();
    }

    iterp->pei_kind = PEIK_APPLY;
    iterp->pei_name = mode;
    iterp->pei_imports = imports;
    iterp->pei_prec = imports ? prec : 0;
    iterp->pei_ns = ns;
    iterp->pei_size = esp->pes_nodesets[ns].pne_count;

    int top = esp->pes_seq_top;
    pin_exec_push_iter(esp, parsep, iterp);
    if (esp->pes_seq_top > top) {
        esp->pes_seq[top].psf_param_base = param_base;
        esp->pes_seq[top].psf_param_count = nparams;
    } else {
        esp->pes_pending_count = param_base;
    }

    return pin_value_null();
}

/*
 * The sink nus_nav_emit_node writes the copy to: the insert stack of
 * the parse in "opaque".  An element with attributes is opened with
 * PIA_SAVE_ATTRIB so they're kept; otherwise it takes the action of
 * the frame it lands in.
 */
static void
pin_exec_sink_open (void *opaque, nus_name_id_t name_id, const char *prefix,
                    const char *name, char *attribs,
                    back_data_type_t data_type)
{
    pin_parse_t *parsep = opaque;
    nus_action_type_t act = attribs ? PIA_SAVE_ATTRIB
        : pin_insert_top_frame(parsep->pp_insert)->ps_action;

    pin_insert_open_typed(parsep, name_id, prefix, name, attribs, act,
                          data_type);
}

static void
pin_exec_sink_close (void *opaque, const char *name)
{
    pin_insert_close(opaque, NULL, name);
}

static void
pin_exec_sink_attrib (void *opaque, const char *prefix, const char *uri,
                      const char *name, const char *value)
{
    pin_insert_attrib_ns(opaque, prefix, uri, name, value);
}

static void
pin_exec_sink_text (void *opaque, const char *data, size_t len,
                    nus_node_type_t type, back_data_type_t data_type,
                    nus_boolean_t noesc)
{
    pin_insert_text_esc(opaque, data, len, type, data_type, noesc);
}

static const nus_nav_sink_t pin_exec_sink = {
    .nnvs_open = pin_exec_sink_open,
    .nnvs_close = pin_exec_sink_close,
    .nnvs_attrib = pin_exec_sink_attrib,
    .nnvs_text = pin_exec_sink_text,
};

/*
 * Copy the node at nid and its subtree to the output
 */
static void
pin_exec_emit_node (pin_parse_t *parsep, nus_workspace_t *pwp,
                    nus_node_id_t nid)
{
    nus_nav_emit_node(pwp, nid, &pin_exec_sink, parsep);
}

static void
pin_exec_emit_subtree (pin_parse_t *parsep, nus_node_id_t src_id,
                       nus_depth_t stop_depth UNUSED)
{
    if (nus_node_id_is_null(src_id))
        return;
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    pin_exec_emit_node(parsep, pwp, src_id);
}

/*
 * Copy a value to the output, as xsl:copy-of does: a node-set is
 * deep-copied node by node; any other value is converted to its
 * string value and inserted as a text node.
 */
static void
pin_exec_copy_value (pin_exec_state_t *esp, struct pin_parse_s *parsep,
                     pin_value_t v, nus_depth_t stop_depth)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    const char *str = NULL;

    switch (v.pv_type) {
    case PVT_NODESET:
        if (v.pv_atom < (uint32_t) esp->pes_nodeset_count) {
            pin_ns_entry_t *nsp = &esp->pes_nodesets[v.pv_atom];
            for (uint32_t i = 0; i < nsp->pne_count; i++)
                pin_exec_emit_subtree(parsep, nus_node_id(nsp->pne_nodes[i]),
                                      stop_depth);
        }
        break;

    case PVT_NODE:
        pin_exec_emit_subtree(parsep, nus_node_id(v.pv_atom), stop_depth);
        break;

    case PVT_STRING:
    case PVT_NUMBER:
        str = pin_exec_value_str(esp, pwp, v);
        break;

    case PVT_BOOLEAN:
        str = (v.pv_flags & PVF_TRUE) ? "true" : "false";
        break;

    default:
        break;
    }

    if (str && *str)
        pin_insert_text_typed(parsep, str, strlen(str), NUS_TYPE_TEXT,
                              pin_exec_value_data_type(esp, pwp, v));
}

static pin_value_t
pin_op_copy_of (PIN_OP_FUNC_ARGS)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    nus_node_id_t ctx = esp->pes_seq[esp->pes_seq_top - 1].psf_context;
    nus_node_t *ctx_node = nus_node_addr(pwp, ctx);
    nus_depth_t stop_depth = ctx_node ? ctx_node->nn_depth - 1 : 0;

    /* A stacked value is a fresh slot from PIN_OP_EVAL_VALUE */
    if (opp->nop_count) {
        pin_value_t v = pin_exec_pop(esp);
        pin_exec_copy_value(esp, parsep, v, stop_depth);
        if (v.pv_type == PVT_NODESET)
            pin_exec_nodeset_free(esp, v.pv_atom);
        return pin_value_null();
    }

    const char *path = nus_namepool_string(pwp, opp->nop_name);
    if (path && path[0] == '$') {
        nus_name_id_t vname = nus_namepool_atom(pwp, path + 1, FALSE);
        uint32_t name = nus_name_id_atom_of(vname);
        pin_var_binding_t *vp = nus_name_id_is_null(vname) ? NULL
            : pin_exec_var_find(esp, name);
        if (vp) {
            pin_exec_copy_value(esp, parsep, vp->pvb_value, stop_depth);
        } else if (nus_name_id_is_null(vname)
                   || !pin_exec_var_is_global(parsep, name)) {
            pin_exec_var_undefined(parsep, opp, path + 1);
        } else {
            pin_exec_copy_value(esp, parsep,
                    pin_exec_var_value(esp, parsep, vname), stop_depth);
        }
        return pin_value_null();
    }

    /* Path or null (meaning "."): collect into an ephemeral nodeset */
    uint32_t ns_idx = pin_exec_nodeset_alloc(esp);
    if (ns_idx == UINT32_MAX)
        return pin_value_null();

    if (path && path[0] != '\0' && strcmp(path, ".") != 0)
        pin_exec_collect_path(pwp, esp, ctx, path, strlen(path), ns_idx);
    else
        pin_exec_nodeset_append(esp, ns_idx,
                                pa_fixed_atom_of(nus_node_id_atom_of(ctx)));

    pin_exec_copy_value(esp, parsep, pin_value_nodeset(ns_idx), stop_depth);
    pin_exec_nodeset_free(esp, ns_idx);
    return pin_value_null();
}

/*
 * Append {name_atom, v} to the pending-param staging buffer, growing it
 * as needed, for the next PIN_OP_CALL or pin_exec_run_function().
 * Returns 0 on success, -1 on OOM.
 */
int
pin_exec_stage_pending_param (pin_exec_state_t *esp, uint32_t name_atom,
			      pin_value_t v)
{
    if (esp->pes_pending_count >= esp->pes_pending_size) {
        uint32_t newsize = esp->pes_pending_size ? esp->pes_pending_size * 2 : 8;
        pin_pending_param_t *np = xo_realloc(esp->pes_pending,
                                          newsize * sizeof(*np));
        if (np == NULL)
            return -1;
        esp->pes_pending = np;
        esp->pes_pending_size = newsize;
    }
    pin_exec_value_capture(esp, v);
    esp->pes_pending[esp->pes_pending_count].ppp_name  = name_atom;
    esp->pes_pending[esp->pes_pending_count].ppp_value = v;
    esp->pes_pending_count += 1;
    return 0;
}

static pin_value_t
pin_op_with_param (PIN_OP_FUNC_ARGS)
{
    pin_value_t v = pin_exec_pop(esp);
    uint32_t name_atom = nus_name_id_atom_of(opp->nop_name);

    pin_exec_stage_pending_param(esp, name_atom, v);
    return pin_value_null();
}

/*
 * The frame that started the running template: a call, or an
 * apply-templates loop.  Its params are the template's.  NULL when
 * there's none.
 */
static pin_exec_seq_frame_t *
pin_exec_find_call_frame (pin_exec_state_t *esp)
{
    for (int i = esp->pes_seq_top - 1; i >= 0; i--) {
        pin_exec_seq_frame_t *sfp = &esp->pes_seq[i];
        if (sfp->psf_is_call
                || (sfp->psf_iter && sfp->psf_iter->pei_kind == PEIK_APPLY))
            return sfp;
    }
    return NULL;
}

static pin_value_t
pin_op_load_param (PIN_OP_FUNC_ARGS)
{
    uint32_t name_atom = nus_name_id_atom_of(opp->nop_name);
    pin_exec_seq_frame_t *frame = pin_exec_find_call_frame(esp);

    pin_value_t val = pin_value_null();
    int found = 0;

    if (frame != NULL) {
        for (uint32_t i = frame->psf_param_base;
                i < frame->psf_param_base + frame->psf_param_count; i++) {
            if (esp->pes_pending[i].ppp_name == name_atom) {
                val = esp->pes_pending[i].ppp_value;
                found = 1;
                break;
            }
        }
    }

    pin_exec_push(esp, val);
    pin_exec_push(esp, pin_value_bool(found));
    return pin_value_null();
}

/*
 * func:result: the value on top of the stack is the running
 * function's result.
 */
static pin_value_t
pin_op_result (PIN_OP_FUNC_ARGS)
{
    esp->pes_result = pin_exec_pop(esp);
    return pin_value_null();
}

static pin_value_t
pin_op_call (PIN_OP_FUNC_ARGS)
{
    pin_rulebook_t *prbp = parsep->pp_rulebook;
    nus_op_id_t callee_ops = pin_rulebook_named_find(prbp, opp->nop_name);
    uint32_t nparams = opp->nop_count;
    uint32_t param_base = (esp->pes_pending_count >= nparams)
        ? esp->pes_pending_count - nparams : 0;

    /* An empty template does nothing, but its params are still dropped */
    if (nus_op_id_is_null(callee_ops)) {
        esp->pes_pending_count = param_base;
        return pin_value_null();
    }

    if (pin_exec_seq_grow(esp) < 0)
        return pin_value_null();

    int top = esp->pes_seq_top;
    nus_node_id_t ctx = esp->pes_seq[top > 0 ? top - 1 : 0].psf_context;
    esp->pes_seq[top].psf_pc = callee_ops;
    esp->pes_seq[top].psf_context = ctx;
    esp->pes_seq[top].psf_is_call = PSF_CALL_TEMPLATE;
    esp->pes_seq[top].psf_saved_var_count = esp->pes_var_count;
    esp->pes_seq[top].psf_saved_nodeset_count = esp->pes_nodeset_count;
    esp->pes_seq[top].psf_saved_str_count = esp->pes_str_count;
    esp->pes_seq[top].psf_saved_frag_count = esp->pes_frag_count;
    esp->pes_seq[top].psf_param_base = param_base;
    esp->pes_seq[top].psf_param_count = nparams;
    esp->pes_seq[top].psf_iter = NULL;
    bzero(&esp->pes_seq[top].psf_rule, sizeof(esp->pes_seq[top].psf_rule));
    esp->pes_seq_top += 1;
    return pin_value_null();
}

/*
 * Under "rtfs", a path in program "idx" mustn't step from a variable
 * that holds a result tree fragment, nor may "|" take one.  One that isn't known to at
 * compile time (a param) is checked here.  As in libxslt, that's
 * fatal.
 */
static void
pin_exec_eval_rtf_check (pin_exec_state_t *esp, pin_rulebook_t *rb,
			 uint32_t idx)
{
    const pin_eval_ns_t *penp = &rb->prb_eval_ns[idx];

    for (uint32_t i = 0; i < penp->pen_rtf_count; i++) {
	pin_var_binding_t *pvbp
	    = pin_exec_var_find(esp, nus_name_id_atom_of(penp->pen_rtf_vars[i]));
	if (pvbp == NULL || !(pvbp->pvb_value.pv_flags & PVF_RTF))
	    continue;

	nus_name_id_t text = nus_name_id_null_atom();
	nus_srcloc_t loc = pin_rulebook_eval_prog_src(rb, idx, &text);
	const char *fn = nus_srcloc_path(rb->prb_workspace, &loc);
	const char *expr = nus_name_id_is_null(text) ? NULL
	    : nus_namepool_string(rb->prb_workspace, text);
	char msg[256];

	const char *name = nus_namepool_string(rb->prb_workspace,
					       penp->pen_rtf_vars[i]);
	const pin_expr_pos_t *posp = &penp->pen_rtf_pos[i];
	fflush(stdout);

	/* A union operand has its place, for a caret */
	if (i >= penp->pen_rtf_paths && posp->pep_col != 0) {
	    psu_complain_note("use ext:node-set($%s) or an mvar", name);
	    pin_report_expr(fn, (int) loc.nsl_line, expr, posp->pep_line,
			    posp->pep_col, PSU_COMPLAIN_FATAL,
			    "variable '$%s' holds a result tree fragment, "
			    "which can't be an operand of '|'", name);
	    exit(1);
	}

	snprintf(msg, sizeof(msg), "variable '$%.100s' holds a result tree "
		 "fragment, which a path can't step into; use "
		 "ext:node-set($%.100s) or an mvar", name, name);
	pin_report_run_fail(fn, (int) loc.nsl_line, expr, msg);
	exit(1);
    }
}

/*
 * Get PIN_OP_EVAL's program ready to run: point the shared filter at
 * this exec state and this program's own namespace bindings, and fill
 * in the context triple.  Returns NULL when there's nothing to run.
 */
static xo_eval_prog_t *
pin_exec_eval_setup (pin_exec_state_t *esp, struct pin_parse_s *parsep,
		     nus_op_t *opp, xo_eval_ctx_t *ctxp)
{
    pin_rulebook_t *rb = parsep->pp_rulebook;
    uint32_t idx = nus_name_id_atom_of(opp->nop_name);
    xo_eval_prog_t *prog = (idx < rb->prb_eval_prog_count)
			  ? rb->prb_eval_progs[idx] : NULL;

    if (prog == NULL || rb->prb_eval_xfp == NULL)
	return NULL;

    pin_exec_eval_rtf_check(esp, rb, idx);

    xo_filter_t *xfp = rb->prb_eval_xfp;
    pin_filter_set_esp(xfp, esp);
    pin_exec_eval_ctx(esp, parsep, ctxp);

    /*
     * xfdo_find_function is consulted again at run time for a prefixed
     * call, and prb_eval_xfp is shared by every program in the
     * rulebook, so each run needs its own program's bindings back.
     */
    uint32_t ns_count = 0;
    const nus_ns_map_t *ns_bindings = pin_rulebook_eval_prog_ns(rb, idx,
								   &ns_count);
    pin_filter_set_compile_ns(xfp, ns_bindings, ns_count);
    pin_filter_clear_compile_error();

    return prog;
}

/*
 * Run the compiled xo_eval_prog_t that nop_name indexes into
 * parsep->pp_rulebook's prb_eval_progs[] (a plain array index, not a
 * namepool atom -- see pin_rulebook_eval_prog_add) against the current
 * context node and the active call frame's local variables (resolved via
 * pin_filter_data_variable_of, through the rulebook's shared eval filter).
 * Pushes PVT_BOOLEAN for a native boolean result (comparisons, boolean
 * functions), PVT_STRING for everything else, or PVT_NULL if the
 * expression's value is missing (e.g. an unbound variable).
 */
static pin_value_t
pin_op_eval (PIN_OP_FUNC_ARGS)
{
    xo_eval_ctx_t ctx;
    xo_eval_prog_t *prog = pin_exec_eval_setup(esp, parsep, opp, &ctx);
    pin_value_t result = pin_value_null();

    if (prog == NULL) {
	pin_exec_push(esp, result);
	return pin_value_null();
    }

    xo_filter_t *xfp = parsep->pp_rulebook->prb_eval_xfp;
    struct xo_xparse_data_s *xdp = xo_filter_xparse_data(NULL, xfp);

    int is_boolean = 0, bool_value = 0, is_missing = 0;
    char *str = xo_eval_prog_run_ctx(NULL, xfp, xdp, prog, &ctx,
				      &is_boolean, &bool_value, &is_missing);
    pin_exec_eval_check(parsep->pp_rulebook,
			nus_name_id_atom_of(opp->nop_name));

    if (is_missing) {
	result = pin_value_null();
    } else if (is_boolean) {
	result = pin_value_bool(bool_value);
    } else if (str != NULL) {
	result = pin_exec_str_value(esp, PVT_STRING, str, strlen(str));
    }
    if (str != NULL)
	xo_free(str);

    pin_exec_push(esp, result);
    return pin_value_null();
}

/*
 * PIN_OP_EVAL for a value that's kept rather than written: a variable,
 * a parameter, or the selection of a for-each or copy-of.  A node-set
 * stays a node-set, so "$v[2]" and "count($v)" see its nodes.
 */
static pin_value_t
pin_op_eval_value (PIN_OP_FUNC_ARGS)
{
    xo_eval_ctx_t ctx;
    xo_eval_prog_t *prog = pin_exec_eval_setup(esp, parsep, opp, &ctx);
    pin_value_t result = pin_value_null();

    if (prog == NULL) {
	pin_exec_push(esp, result);
	return pin_value_null();
    }

    xo_filter_t *xfp = parsep->pp_rulebook->prb_eval_xfp;
    struct xo_xparse_data_s *xdp = xo_filter_xparse_data(NULL, xfp);
    char *str = NULL;
    xo_eval_ext_value_t rv = xo_eval_prog_run_value(NULL, xfp, xdp, prog,
						     &ctx, &str);
    pin_exec_eval_check(parsep->pp_rulebook,
			nus_name_id_atom_of(opp->nop_name));

    switch (rv.xee_type) {
    case XO_EVAL_EXT_NODESET:;
	uint32_t ns_idx = pin_filter_ns_take(xfp, rv.xee_ns);
	if (ns_idx != UINT32_MAX)
	    result = pin_value_nodeset(ns_idx);
	break;

    case XO_EVAL_EXT_BOOLEAN:
	result = pin_value_bool(rv.xee_bool);
	break;

    case XO_EVAL_EXT_STRING:
	result = pin_exec_str_value(esp, PVT_STRING, str ?: "",
				    str ? strlen(str) : 0);
	break;

    case XO_EVAL_EXT_NUMBER:;
	const char *num = str ?: "NaN";
	result = pin_exec_str_value(esp, PVT_NUMBER, num, strlen(num));
	break;

    default:
	break;
    }

    xo_free(str);
    pin_exec_push(esp, result);
    return pin_value_null();
}

/*
 * PIN_OP_EVAL for an xsl:if, xsl:when or while test: push the result's
 * XPath boolean.  A node-set is true when it has a node, whatever its
 * text, and a number when it's neither zero nor NaN.
 */
static pin_value_t
pin_op_eval_test (PIN_OP_FUNC_ARGS)
{
    xo_eval_ctx_t ctx;
    xo_eval_prog_t *prog = pin_exec_eval_setup(esp, parsep, opp, &ctx);
    int truth = 0;

    if (prog == NULL) {
	pin_exec_push(esp, pin_value_bool(0));
	return pin_value_null();
    }

    xo_filter_t *xfp = parsep->pp_rulebook->prb_eval_xfp;
    struct xo_xparse_data_s *xdp = xo_filter_xparse_data(NULL, xfp);
    char *str = NULL;
    xo_eval_ext_value_t rv = xo_eval_prog_run_value(NULL, xfp, xdp, prog,
						     &ctx, &str);
    pin_exec_eval_check(parsep->pp_rulebook,
			nus_name_id_atom_of(opp->nop_name));

    switch (rv.xee_type) {
    case XO_EVAL_EXT_NODESET:
	truth = pin_filter_ns_test(xfp, rv.xee_ns);
	break;

    case XO_EVAL_EXT_BOOLEAN:
	truth = rv.xee_bool;
	break;

    case XO_EVAL_EXT_STRING:
	truth = str && str[0] != '\0';
	break;

    case XO_EVAL_EXT_NUMBER:;
	double num = str ? strtod(str, NULL) : 0;
	truth = num == num && num != 0;
	break;

    default:
	break;
    }

    xo_free(str);
    pin_exec_push(esp, pin_value_bool(truth));
    return pin_value_null();
}

/*
 * Push one prefix/uri binding onto the runtime namespace stack.
 * nop_name is the prefix atom (null = default namespace), nop_name2 the uri atom.
 */
static pin_value_t
pin_op_ns_push (PIN_OP_FUNC_ARGS)
{
    if (esp->pes_ns_cur >= esp->pes_ns_max) {
        uint32_t newsize = esp->pes_ns_max ? esp->pes_ns_max * 2 : 8;
        nus_ns_map_t *np = xo_realloc(esp->pes_ns, newsize * sizeof(*np));
        if (np == NULL)
            return pin_value_null();

        esp->pes_ns = np;
        esp->pes_ns_max = newsize;
    }

    nus_ns_map_t *np = &esp->pes_ns[esp->pes_ns_cur];
    np->nnm_prefix = opp->nop_name;
    np->nnm_uri = opp->nop_name2;
    esp->pes_ns_cur += 1;
    return pin_value_null();
}

/*
 * Pop nop_count bindings pushed by the preceding NS_PUSH ops.
 */
static pin_value_t
pin_op_ns_pop (PIN_OP_FUNC_ARGS)
{
    uint32_t count = opp->nop_count;
    if (count > esp->pes_ns_cur)
        count = esp->pes_ns_cur;
    esp->pes_ns_cur -= count;
    return pin_value_null();
}

/*
 * Fragments: content built for a value.  Each is recorded so it can
 * be freed when the scope that made it ends.
 */
void
pin_exec_frag_add (pin_exec_state_t *esp, nus_node_id_t root)
{
    if (esp->pes_frag_count >= esp->pes_frag_size) {
        uint32_t newsize = esp->pes_frag_size ? esp->pes_frag_size * 2 : 8;
        nus_node_id_t *np = xo_realloc(esp->pes_frags, newsize * sizeof(*np));
        if (np == NULL)
            return;

        esp->pes_frags = np;
        esp->pes_frag_size = newsize;
    }

    esp->pes_frags[esp->pes_frag_count] = root;
    esp->pes_frag_count += 1;
    if (esp->pes_frag_count > esp->pes_frag_max)
        esp->pes_frag_max = esp->pes_frag_count;
}

/*
 * The fragment a value is, or the null atom: a node set holding just
 * one fragment root.
 */
static nus_node_id_t
pin_exec_value_frag (pin_exec_state_t *esp, pin_value_t v)
{
    if (v.pv_type != PVT_NODESET || v.pv_atom >= esp->pes_nodeset_count)
        return nus_node_id_null_atom();

    pin_ns_entry_t *nsp = &esp->pes_nodesets[v.pv_atom];
    if (nsp->pne_count != 1)
        return nus_node_id_null_atom();

    nus_node_id_t nid = nus_node_id(nsp->pne_nodes[0]);
    for (uint32_t i = 0; i < esp->pes_frag_count; i++) {
        if (nus_node_id_equal(esp->pes_frags[i], nid))
            return nid;
    }

    return nus_node_id_null_atom();
}

/* A node set holding just "root" */
static pin_value_t
pin_exec_frag_value (pin_exec_state_t *esp, nus_node_id_t root)
{
    uint32_t idx = pin_exec_nodeset_alloc(esp);
    if (idx == UINT32_MAX)
        return pin_value_null();

    pin_exec_nodeset_append(esp, idx,
            pa_fixed_atom_of(nus_node_id_atom_of(root)));

    return pin_value_nodeset(idx);
}

/*
 * The string value of a scalar (a string, number or boolean), or NULL
 * for anything else.
 */
static const char *
pin_exec_scalar_string (pin_exec_state_t *esp, nus_workspace_t *pwp,
                        pin_value_t v)
{
    if (v.pv_type == PVT_STRING || v.pv_type == PVT_NUMBER)
        return pin_exec_value_str(esp, pwp, v);

    if (v.pv_type == PVT_BOOLEAN)
        return (v.pv_flags & PVF_TRUE) ? "true" : "false";

    return NULL;
}

/*
 * Send a value to the output as an mvar append does: a node set is
 * copied, and a non-empty scalar becomes a <text> element holding its
 * string value.
 */
static void
pin_exec_emit_value (pin_exec_state_t *esp, pin_parse_t *parsep,
                     pin_value_t v)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);

    switch (v.pv_type) {
    case PVT_NODESET:
        if (v.pv_atom < esp->pes_nodeset_count) {
            pin_ns_entry_t *nsp = &esp->pes_nodesets[v.pv_atom];
            for (uint32_t i = 0; i < nsp->pne_count; i++)
                pin_exec_emit_node(parsep, pwp, nus_node_id(nsp->pne_nodes[i]));
        }
        return;

    case PVT_NODE:
        pin_exec_emit_node(parsep, pwp, nus_node_id(v.pv_atom));
        return;

    default:
        break;
    }

    const char *str = pin_exec_scalar_string(esp, pwp, v);
    if (str == NULL || *str == '\0')
        return;

    nus_name_id_t tag = nus_namepool_atom(pwp, "text", TRUE);
    pin_insert_open(parsep, tag, NULL, "text", NULL, PIA_NONE);
    pin_insert_text(parsep, str, strlen(str), NUS_TYPE_TEXT);
    pin_insert_close(parsep, NULL, "text");
}

/*
 * Send the output that follows to a new fragment, until BUILD_CLOSE.
 */
static pin_value_t
pin_op_build_open (PIN_OP_FUNC_ARGS)
{
    nus_node_id_t root = pin_parse_build_push(parsep, nus_node_id_null_atom());
    if (!nus_node_id_is_null(root))
        pin_exec_frag_add(esp, root);

    return pin_value_null();
}

/*
 * End a BUILD_OPEN and push the fragment.  nop_count marks it as a
 * result tree fragment (PVF_RTF), under "rtfs".
 */
static pin_value_t
pin_op_build_close (PIN_OP_FUNC_ARGS)
{
    nus_node_id_t root = pin_parse_build_pop(parsep);

    if (nus_node_id_is_null(root))
        pin_exec_push(esp, pin_value_string(0));
    else {
        pin_value_t val = pin_exec_frag_value(esp, root);
        if (opp->nop_count && val.pv_type == PVT_NODESET)
            val.pv_flags |= PVF_RTF;
        pin_exec_push(esp, val);
    }

    return pin_value_null();
}

/*
 * Send the output that follows to the end of the variable named by
 * "name", until pin_parse_build_pop.  As in libslax, what the
 * variable holds is a snapshot that nothing else sees change: the
 * append grows the variable's fragment in place only when the
 * variable owns it and its value hasn't been bound elsewhere.
 * Otherwise it makes a new fragment that the variable owns, holding
 * a copy of the old value if that's a node set (libslax drops a
 * scalar).  Returns the null atom on failure.
 */
static nus_node_id_t
pin_exec_append_begin (pin_exec_state_t *esp, pin_parse_t *parsep,
                       const nus_op_t *opp, nus_name_id_t name)
{
    uint32_t name_atom = nus_name_id_atom_of(name);
    pin_value_t old = pin_exec_var_value(esp, parsep, name);
    pin_var_binding_t *vp = pin_exec_var_find(esp, name_atom);

    nus_node_id_t root = pin_exec_value_frag(esp, old);
    if (vp && !nus_node_id_is_null(root)
            && vp->pvb_own == pa_fixed_atom_of(nus_node_id_atom_of(root))
            && !(vp->pvb_flags & PVBF_SHARED))
        return pin_parse_build_push(parsep, root);

    root = pin_parse_build_push(parsep, nus_node_id_null_atom());
    if (nus_node_id_is_null(root))
        return root;

    pin_exec_frag_add(esp, root);
    if (old.pv_type == PVT_NODESET || old.pv_type == PVT_NODE)
        pin_exec_emit_value(esp, parsep, old);

    if (vp == NULL)
        vp = pin_exec_var_alloc(esp, parsep, opp, name_atom);
    if (vp)
        pin_exec_var_assign(esp, vp, pin_exec_frag_value(esp, root), 1);

    return root;
}

/* Append the content built until APPEND_CLOSE to variable nop_name */
static pin_value_t
pin_op_append_open (PIN_OP_FUNC_ARGS)
{
    pin_exec_append_begin(esp, parsep, opp, opp->nop_name);
    return pin_value_null();
}

/*
 * Append the value on the stack to variable nop_name.  As in libslax,
 * a scalar appended to a scalar makes their concatenation; otherwise
 * the variable becomes a fragment and the value is added to it.
 */
static pin_value_t
pin_op_append_value (PIN_OP_FUNC_ARGS)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    uint32_t name_atom = nus_name_id_atom_of(opp->nop_name);
    pin_value_t v = pin_exec_pop(esp);

    if (v.pv_type == PVT_NULL)
        return pin_value_null();

    const char *str = pin_exec_scalar_string(esp, pwp, v);
    if (str) {
        pin_value_t old = pin_exec_var_value(esp, parsep, opp->nop_name);
        const char *ostr = (old.pv_type == PVT_NULL)
            ? "" : pin_exec_scalar_string(esp, pwp, old);

        if (ostr) {
            size_t olen = strlen(ostr);
            size_t len = olen + strlen(str) + 1;
            char *buf = alloca(len);

            memcpy(buf, ostr, olen);
            strlcpy(buf + olen, str, len - olen);

            pin_var_binding_t *vp = pin_exec_var_alloc(esp, parsep, opp,
                                                       name_atom);
            if (vp)
                pin_exec_var_assign(esp, vp,
                        pin_exec_str_value(esp, PVT_STRING, buf, len - 1), 0);
            return pin_value_null();
        }
    }

    nus_node_id_t root = pin_exec_append_begin(esp, parsep, opp,
                                               opp->nop_name);
    if (nus_node_id_is_null(root))
        return pin_value_null();

    pin_exec_emit_value(esp, parsep, v);
    pin_parse_build_pop(parsep);
    return pin_value_null();
}

static pin_value_t
pin_op_append_close (PIN_OP_FUNC_ARGS)
{
    pin_parse_build_pop(parsep);
    return pin_value_null();
}

/*
 * Op dispatch table
 */

pin_op_def_t pin_op_table[PIN_OP_MAX] = {
    /* complex ops (types < PIN_OP_MAX_COMPLEX) */
    [PIN_OP_NONE]         = { "none",         pin_op_stub,         0 },
    [PIN_OP_APPLY]        = { "apply",        pin_op_apply,        0 },
    [PIN_OP_PUSH_NODE]    = { "push-node",    pin_op_push_node,    0 },
    [PIN_OP_COMPLEX_EXPR] = { "complex-expr", pin_op_complex_expr, 0 },
    /* slots 4-7: reserved for future complex ops (NULL handler -> skipped) */
    /* non-complex ops (types >= PIN_OP_MAX_COMPLEX) */
    [PIN_OP_EMIT_OPEN]    = { "emit-open",    pin_op_emit_open,    0 },
    [PIN_OP_EMIT_CLOSE]   = { "emit-close",   pin_op_emit_close,   0 },
    [PIN_OP_EMIT_ATTRIB]  = { "emit-attrib",  pin_op_emit_attrib,  0 },
    [PIN_OP_EMIT]         = { "emit",         pin_op_emit,         0 },
    [PIN_OP_PUSH_STRING]  = { "push-string",  pin_op_push_string,  0 },
    [PIN_OP_PUSH_ATTR]    = { "push-attr",    pin_op_push_attr,    0 },
    [PIN_OP_PUSH_TEXT]    = { "push-text",    pin_op_push_text,    0 },
    [PIN_OP_PUSH_NODES]   = { "push-nodes",   pin_op_push_nodes,   0 },
    [PIN_OP_PUSH_BOOL]    = { "push-bool",    pin_op_push_bool,    0 },
    [PIN_OP_CONVERT]      = { "convert",      pin_op_stub,         0 },
    [PIN_OP_IF]           = { "if",           pin_op_if,           0 },
    [PIN_OP_GOTO]         = { "goto",         pin_op_goto,         0 },
    [PIN_OP_JUMP]         = { "jump",         pin_op_jump,         0 },
    [PIN_OP_CALL]         = { "call",         pin_op_call,         0 },
    [PIN_OP_RETURN]       = { "return",       pin_op_stub,         0 },
    [PIN_OP_DISCARD]      = { "discard",      pin_op_discard,      0 },
    [PIN_OP_STORE_VAR]    = { "store-var",    pin_op_store_var,    0 },
    [PIN_OP_LOAD_VAR]     = { "load-var",     pin_op_load_var,     0 },
    [PIN_OP_FOR_EACH]     = { "for-each",     pin_op_for_each,     0 },
    [PIN_OP_COPY_OF]      = { "copy-of",      pin_op_copy_of,      0 },
    [PIN_OP_WITH_PARAM]   = { "with-param",   pin_op_with_param,   0 },
    [PIN_OP_LOAD_PARAM]   = { "load-param",   pin_op_load_param,   0 },
    [PIN_OP_ELEMENT_OPEN]  = { "element-open",  pin_op_element_open,  0 },
    [PIN_OP_ELEMENT_CLOSE] = { "element-close", pin_op_element_close, 0 },
    [PIN_OP_COPY_OPEN]     = { "copy-open",     pin_op_copy_open,     0 },
    [PIN_OP_COPY_CLOSE]    = { "copy-close",    pin_op_copy_close,    0 },
    [PIN_OP_MESSAGE_OPEN]  = { "message-open",  pin_op_message_open,  0 },
    [PIN_OP_MESSAGE_CLOSE] = { "message-close", pin_op_message_close, 0 },
    [PIN_OP_COMMENT_OPEN]  = { "comment-open",  pin_op_comment_open,  0 },
    [PIN_OP_COMMENT_CLOSE] = { "comment-close", pin_op_comment_close, 0 },
    [PIN_OP_PI_OPEN]       = { "pi-open",       pin_op_pi_open,       0 },
    [PIN_OP_PI_CLOSE]      = { "pi-close",      pin_op_pi_close,      0 },
    [PIN_OP_NUMBER]        = { "number",        pin_op_number,        0 },
    [PIN_OP_PUSH_AVT]      = { "push-avt",      pin_op_push_avt,      0 },
    [PIN_OP_NOP]           = { "nop",           pin_op_nop,           0 },
    [PIN_OP_APPLY_IMPORTS] = { "apply-imports", pin_op_apply,         0 },
    [PIN_OP_WHILE]         = { "while",         pin_op_while,         0 },
    [PIN_OP_WHILE_TEST]    = { "while-test",    pin_op_while_test,    0 },
    [PIN_OP_TRACE_TEST]    = { "trace-test",    pin_op_trace_test,    0 },
    [PIN_OP_TRACE]         = { "trace",         pin_op_trace,         0 },
    [PIN_OP_REDIRECT_OPEN] = { "redirect-open", pin_op_redirect_open, 0 },
    [PIN_OP_REDIRECT_CLOSE] = { "redirect-close", pin_op_redirect_close, 0 },
    [PIN_OP_EVAL]          = { "eval",          pin_op_eval,          0 },
    [PIN_OP_NS_PUSH]       = { "ns-push",       pin_op_ns_push,       0 },
    [PIN_OP_NS_POP]        = { "ns-pop",        pin_op_ns_pop,        0 },
    [PIN_OP_BUILD_OPEN]    = { "build-open",    pin_op_build_open,    0 },
    [PIN_OP_BUILD_CLOSE]   = { "build-close",   pin_op_build_close,   0 },
    [PIN_OP_APPEND_OPEN]   = { "append-open",   pin_op_append_open,   0 },
    [PIN_OP_APPEND_VALUE]  = { "append-value",  pin_op_append_value,  0 },
    [PIN_OP_APPEND_CLOSE]  = { "append-close",  pin_op_append_close,  0 },
    [PIN_OP_SET_VAR]       = { "set-var",       pin_op_set_var,       0 },
    [PIN_OP_EVAL_VALUE]    = { "eval-value",    pin_op_eval_value,    0 },
    [PIN_OP_EVAL_TEST]     = { "eval-test",     pin_op_eval_test,     0 },
    [PIN_OP_PUSH_NUMBER]   = { "push-number",   pin_op_push_number,   0 },
    [PIN_OP_RESULT]        = { "result",        pin_op_result,        0 },
    [PIN_OP_FAIL]          = { "fail",          pin_op_fail,          0 },
};

/*
 * Dispatch loop
 */

/*
 * Bounds call-template recursion depth: without this, a named template
 * that recurses without a terminating condition grows pes_seq[] by
 * doubling forever instead of failing with a clear error.
 */
#define PIN_EXEC_SEQ_MAX_DEPTH 4096

static int
pin_exec_seq_grow (pin_exec_state_t *esp)
{
    if (esp->pes_seq_top < esp->pes_seq_size)
        return 0;

    if (esp->pes_seq_size >= PIN_EXEC_SEQ_MAX_DEPTH) {
        psu_log("pin_exec: call-template recursion exceeded %d frames; "
                "aborting call", PIN_EXEC_SEQ_MAX_DEPTH);
        return -1;
    }

    int newsize = esp->pes_seq_size ? esp->pes_seq_size * 2 : 8;
    if (newsize > PIN_EXEC_SEQ_MAX_DEPTH)
        newsize = PIN_EXEC_SEQ_MAX_DEPTH;
    pin_exec_seq_frame_t *seq = xo_realloc(esp->pes_seq,
					    newsize * sizeof(*seq));
    if (seq == NULL)
        return -1;

    esp->pes_seq = seq;
    esp->pes_seq_size = newsize;
    return 0;
}

/*
 * The root of the tree holding node "nid"
 */
static nus_node_id_t
pin_exec_node_top (nus_workspace_t *pwp, nus_node_id_t nid)
{
    for (;;) {
        nus_node_t *nodep = nus_node_addr(pwp, nid);
        if (nodep == NULL || nus_node_id_is_null(nodep->nn_parent))
            return nid;
        nid = nodep->nn_parent;
    }
}

/*
 * Does a variable hold a node in the fragment "root"?  Only node sets
 * made since the loop began (index "snc" and up) can.
 */
static bool
pin_exec_frag_held (pin_exec_state_t *esp, nus_workspace_t *pwp,
                    nus_node_id_t root, uint32_t snc)
{
    for (uint32_t i = 0; i < esp->pes_var_count; i++) {
        pin_value_t v = esp->pes_vars[i].pvb_value;

        if (v.pv_type == PVT_NODE) {
            if (nus_node_id_equal(pin_exec_node_top(pwp,
                    nus_node_id(v.pv_atom)), root))
                return true;
            continue;
        }

        if (v.pv_type != PVT_NODESET || v.pv_atom < snc
                || v.pv_atom >= esp->pes_nodeset_count)
            continue;

        pin_ns_entry_t *nsp = &esp->pes_nodesets[v.pv_atom];
        for (uint32_t j = 0; j < nsp->pne_count; j++) {
            if (nus_node_id_equal(pin_exec_node_top(pwp,
                    nus_node_id(nsp->pne_nodes[j])), root))
                return true;
        }
    }

    return false;
}

/* Does v's string live in pes_strs[idx]? */
static inline bool
pin_exec_value_holds_str (pin_value_t v, uint32_t idx)
{
    return (v.pv_type == PVT_STRING || v.pv_type == PVT_NUMBER)
        && (v.pv_flags & PVF_RSTR) && v.pv_atom == idx + 1;
}

/*
 * End a scope whose frame saved the counts in "sfp": drop the
 * variables it declared, and free the node sets, strings and
 * fragments made since it began that no remaining variable holds.  A
 * variable that outlives the scope (an mvar it assigned, even a
 * global) keeps what it holds.  For a loop, what that variable held
 * before an assignment is freed at the next item's end, so the loop
 * runs in space that doesn't grow with its item count.
 */
static void
pin_exec_scope_release (pin_exec_state_t *esp, pin_parse_t *parsep,
                        const pin_exec_seq_frame_t *sfp)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    uint32_t snc = sfp->psf_saved_nodeset_count;
    uint32_t sfc = sfp->psf_saved_frag_count;

    esp->pes_var_count = sfp->psf_saved_var_count;

    uint32_t keep = sfc;
    for (uint32_t i = sfc; i < esp->pes_frag_count; i++) {
        nus_node_id_t root = esp->pes_frags[i];
        if (pin_exec_frag_held(esp, pwp, root, snc)) {
            esp->pes_frags[keep] = root;
            keep += 1;
        } else {
            nus_output_store_free_root(pwp, root);
        }
    }
    esp->pes_frag_count = keep;

    for (uint32_t i = esp->pes_nodeset_count; i > snc; i--) {
        bool held = false;
        for (uint32_t j = 0; j < esp->pes_var_count; j++) {
            pin_value_t v = esp->pes_vars[j].pvb_value;
            if (v.pv_type == PVT_NODESET && v.pv_atom == i - 1) {
                held = true;
                break;
            }
        }
        if (!held)
            pin_exec_nodeset_free(esp, i - 1);
    }

    /* Strings likewise; a function's result also holds its string */
    for (uint32_t i = esp->pes_str_count; i > sfp->psf_saved_str_count; i--) {
        bool held = pin_exec_value_holds_str(esp->pes_result, i - 1);
        for (uint32_t j = 0; !held && j < esp->pes_var_count; j++)
            held = pin_exec_value_holds_str(esp->pes_vars[j].pvb_value, i - 1);
        if (!held)
            pin_exec_str_free(esp, i - 1);
    }
}

/* End one item of the loop in frame "top" */
static void
pin_exec_item_end (pin_exec_state_t *esp, pin_parse_t *parsep, int top)
{
    pin_exec_scope_release(esp, parsep, &esp->pes_seq[top]);
}

/*
 * Shared core for pin_exec_run() and friends: push one seq frame for
 * 'start' and drain the dispatch loop until that frame (and anything it
 * calls) finishes.  is_call/param_base/param_count mirror what
 * pin_op_call() stages for an in-sequence PIN_OP_CALL, letting a fresh
 * top-level call (e.g. pin_exec_run_function()) hand parameters to the
 * callee's PIN_OP_LOAD_PARAM ops exactly as a nested call would.
 */
static int
pin_exec_run_frame (pin_exec_state_t *esp, struct pin_parse_s *parsep,
		     nus_op_id_t start, nus_node_id_t context_node,
		     uint8_t is_call, uint32_t param_base, uint32_t param_count,
		     nus_boolean_t keep, pin_exec_iter_t *first_iterp,
		     const pin_cur_rule_t *rulep)
{
    pin_rulebook_t *prbp = parsep->pp_rulebook;

    /*
     * Save variable and nodeset watermarks so bindings made in this
     * template invocation are discarded on return, keeping variables
     * scoped to one template body.
     */
    uint32_t saved_var_count = esp->pes_var_count;
    uint32_t saved_nodeset_count  = esp->pes_nodeset_count;
    uint32_t saved_str_count = esp->pes_str_count;
    uint32_t saved_frag_count = esp->pes_frag_count;

    if (pin_exec_seq_grow(esp) < 0)
        return -1;

    /*
     * A function runs from inside an op that's still running, so the
     * frames below this one aren't ours to finish.
     */
    int base = esp->pes_seq_top;
    int top = base;
    esp->pes_seq[top].psf_pc = start;
    esp->pes_seq[top].psf_context = context_node;
    esp->pes_seq[top].psf_is_call = is_call;
    esp->pes_seq[top].psf_saved_var_count = saved_var_count;
    esp->pes_seq[top].psf_saved_nodeset_count = saved_nodeset_count;
    esp->pes_seq[top].psf_saved_str_count = saved_str_count;
    esp->pes_seq[top].psf_saved_frag_count = saved_frag_count;
    esp->pes_seq[top].psf_param_base = param_base;
    esp->pes_seq[top].psf_param_count = param_count;
    esp->pes_seq[top].psf_iter = NULL;
    if (rulep)
        esp->pes_seq[top].psf_rule = *rulep;
    else
        bzero(&esp->pes_seq[top].psf_rule, sizeof(esp->pes_seq[top].psf_rule));
    esp->pes_seq_top += 1;

    /* A loop with no op before it starts right away */
    if (first_iterp)
        pin_exec_push_iter(esp, parsep, first_iterp);

    while (esp->pes_seq_top > base) {
        top = esp->pes_seq_top - 1;

        nus_op_id_t pc = esp->pes_seq[top].psf_pc;
        if (nus_op_id_is_null(pc)) {
            pin_exec_iter_t *iterp = esp->pes_seq[top].psf_iter;
            if (iterp) {
                pin_exec_item_end(esp, parsep, top);

                /* A while loop runs its pass again, in the same context */
                if (iterp->pei_kind == PEIK_WHILE && iterp->pei_pos == 0) {
                    esp->pes_seq[top].psf_pc = iterp->pei_body;
                    continue;
                }

                nus_node_id_t item = pin_exec_iter_next(esp, parsep, iterp,
                                                        &pc);
                if (!nus_node_id_is_null(item)) {
                    esp->pes_seq[top].psf_pc = pc;
                    esp->pes_seq[top].psf_context = item;
                    continue;
                }
                pin_exec_iter_free(esp, iterp);
            }

            if (esp->pes_seq[top].psf_is_call == PSF_CALL_TEMPLATE) {
                pin_exec_scope_release(esp, parsep, &esp->pes_seq[top]);
                esp->pes_pending_count = esp->pes_seq[top].psf_param_base;
            } else if (esp->pes_seq[top].psf_param_count > 0) {
                /* An apply-templates loop's with-params */
                esp->pes_pending_count = esp->pes_seq[top].psf_param_base;
            }
            esp->pes_seq_top -= 1;
            continue;
        }

        nus_op_t *opp = pin_op_addr(prbp, pc);
        if (opp == NULL) {
            esp->pes_seq_top -= 1;
            continue;
        }

        /* Advance PC before dispatch; pod_func may override for branches.
         * Do not hold a pointer into pes_seq across the pod_func call --
         * ops that push new frames (CALL, APPLY) may realloc pes_seq. */
        esp->pes_seq[top].psf_pc = opp->nop_next;

        nus_op_type_t type = opp->nop_type;
        if (type < PIN_OP_MAX && pin_op_table[type].pod_func)
            pin_op_table[type].pod_func(esp, parsep, opp);
    }

    if (keep)
        return 0;

    pin_exec_seq_frame_t saved = {
        .psf_saved_var_count = saved_var_count,
        .psf_saved_nodeset_count = saved_nodeset_count,
        .psf_saved_str_count = saved_str_count,
        .psf_saved_frag_count = saved_frag_count,
    };
    pin_exec_scope_release(esp, parsep, &saved);

    return 0;
}

int
pin_exec_run (pin_exec_state_t *esp, struct pin_parse_s *parsep,
	      nus_op_id_t start, nus_node_id_t context_node,
	      const pin_cur_rule_t *rulep)
{
    return pin_exec_run_frame(esp, parsep, start, context_node,
                              PSF_CALL_NONE, 0, 0, FALSE, NULL, rulep);
}

int
pin_exec_apply_nodes (pin_exec_state_t *esp, struct pin_parse_s *parsep,
                      nus_node_id_t parent_id, nus_node_id_t first_id,
                      nus_name_id_t mode)
{
    nus_workspace_t *pwp = pin_parse_workspace(parsep);
    nus_node_t *parent = nus_node_addr(pwp, parent_id);
    if (parent == NULL || nus_node_id_is_null(first_id))
        return 0;

    uint32_t ns = pin_exec_nodeset_alloc(esp);
    if (ns == UINT32_MAX)
        return -1;

    /* The last child's nn_next is the parent, so stop on depth */
    for (nus_node_id_t cid = first_id; !nus_node_id_is_null(cid); ) {
        nus_node_t *child = nus_node_addr(pwp, cid);
        if (child == NULL || child->nn_depth <= parent->nn_depth)
            break;

        uint8_t type = child->nn_type;
        if (type != NUS_TYPE_ATTRIB && type != NUS_TYPE_ATSTR
                && type != NUS_TYPE_NS && type != NUS_TYPE_NSPREF)
            pin_exec_nodeset_append(esp, ns,
                    pa_fixed_atom_of(nus_node_id_atom_of(cid)));
        cid = child->nn_next;
    }

    pin_exec_iter_t *iterp = pin_calloc(1, sizeof(*iterp));
    if (iterp == NULL) {
        pin_exec_nodeset_free(esp, ns);
        return -1;
    }

    iterp->pei_kind = PEIK_APPLY;
    iterp->pei_name = mode;
    iterp->pei_ns = ns;
    iterp->pei_size = esp->pes_nodesets[ns].pne_count;

    return pin_exec_run_frame(esp, parsep, nus_op_id_null_atom(), parent_id,
                              PSF_CALL_NONE, 0, 0, FALSE, iterp, NULL);
}

int
pin_exec_run_globals (pin_exec_state_t *esp, struct pin_parse_s *parsep,
                      nus_op_id_t start, nus_node_id_t doc_node)
{
    int rc = pin_exec_run_frame(esp, parsep, start, doc_node,
                                PSF_CALL_NONE, 0, 0, TRUE, NULL, NULL);
    esp->pes_global_var_count = esp->pes_var_count;
    return rc;
}

const char *
pin_exec_var_string (pin_exec_state_t *esp, nus_workspace_t *pwp,
                     uint32_t name_atom, xo_buffer_t *bufp)
{
    pin_var_binding_t *vp = pin_exec_var_find(esp, name_atom);
    if (vp == NULL)
        return NULL;

    return pin_exec_value_string(esp, pwp, vp->pvb_value, bufp);
}

int
pin_exec_bind_late (pin_exec_state_t *esp, struct pin_parse_s *parsep,
                    nus_op_id_t start)
{
    pin_rulebook_t *prbp = parsep->pp_rulebook;

    /* A global's own store is on the top level of its ops */
    for (nus_op_id_t oid = start; !nus_op_id_is_null(oid); ) {
        nus_op_t *opp = pin_op_addr(prbp, oid);
        if (opp == NULL)
            break;

        if (opp->nop_type == PIN_OP_STORE_VAR
                && (opp->nop_count & PIN_STORE_GLOBAL)) {
            pin_var_binding_t *vp = pin_exec_var_new(esp,
                    nus_name_id_atom_of(opp->nop_name));
            if (vp == NULL)
                return -1;

            vp->pvb_flags = PVBF_UNBUILT;
            esp->pes_unbuilt += 1;
        }
        oid = opp->nop_next;
    }

    esp->pes_global_var_count = esp->pes_var_count;
    esp->pes_late_wsp = pin_parse_workspace(parsep);
    return 0;
}

int
pin_exec_run_late (pin_exec_state_t *esp, struct pin_parse_s *parsep,
                   nus_op_id_t start, nus_node_id_t doc_node)
{
    if (esp->pes_seq_top != 0
            || esp->pes_var_count != esp->pes_global_var_count) {
        fflush(stdout);
        psu_complain(NULL, 0, 0, PSU_COMPLAIN_FATAL, NULL,
                     "internal error: late globals built inside a template");
        exit(1);
    }

    esp->pes_late_build = 1;
    int rc = pin_exec_run_frame(esp, parsep, start, doc_node,
                                PSF_CALL_NONE, 0, 0, TRUE, NULL, NULL);
    esp->pes_late_build = 0;
    esp->pes_global_var_count = esp->pes_var_count;
    return rc;
}

int
pin_exec_run_function (pin_exec_state_t *esp, struct pin_parse_s *parsep,
		       nus_op_id_t start, nus_node_id_t context_node,
		       uint32_t nparams, pin_value_t *resultp)
{
    uint32_t param_base = (esp->pes_pending_count >= nparams)
	? esp->pes_pending_count - nparams : 0;
    pin_value_t saved = esp->pes_result;

    esp->pes_result = pin_value_null();

    int rc = pin_exec_run_frame(esp, parsep, start, context_node,
				PSF_CALL_FUNCTION, param_base, nparams, TRUE,
				NULL, NULL);

    *resultp = esp->pes_result;
    esp->pes_result = saved;
    return rc;
}

void
pin_exec_marks_save (pin_exec_state_t *esp, pin_exec_marks_t *pemp)
{
    pemp->pem_vars = esp->pes_var_count;
    pemp->pem_nodesets = esp->pes_nodeset_count;
    pemp->pem_strs = esp->pes_str_count;
    pemp->pem_pending = esp->pes_pending_count;
}

void
pin_exec_marks_restore (pin_exec_state_t *esp, struct pin_parse_s *parsep,
                        const pin_exec_marks_t *pemp)
{
    /* Fragments stay with the caller's scope, so none are released */
    pin_exec_seq_frame_t saved = {
        .psf_saved_var_count = pemp->pem_vars,
        .psf_saved_nodeset_count = pemp->pem_nodesets,
        .psf_saved_str_count = pemp->pem_strs,
        .psf_saved_frag_count = esp->pes_frag_count,
    };
    pin_exec_scope_release(esp, parsep, &saved);

    esp->pes_pending_count = pemp->pem_pending;
}

nus_node_id_t
pin_exec_context (pin_exec_state_t *esp)
{
    if (esp->pes_seq_top == 0)
	return nus_node_id_null_atom();

    return esp->pes_seq[esp->pes_seq_top - 1].psf_context;
}

/*
 * Rulebook stack helpers
 */

static int
pin_exec_rb_grow (pin_exec_state_t *esp)
{
    if (esp->pes_rb_top < esp->pes_rb_size)
        return 0;

    int newsize = esp->pes_rb_size ? esp->pes_rb_size * 2 : 8;
    pin_exec_rb_frame_t *rb = xo_realloc(esp->pes_rb, newsize * sizeof(*rb));
    if (rb == NULL)
        return -1;

    esp->pes_rb = rb;
    esp->pes_rb_size = newsize;
    return 0;
}

int
pin_exec_rb_push (pin_exec_state_t *esp, nus_rstate_id_t sid, nus_depth_t depth)
{
    if (pin_exec_rb_grow(esp) < 0)
        return -1;

    esp->pes_rb[esp->pes_rb_top].prf_sid = sid;
    esp->pes_rb[esp->pes_rb_top].prf_depth = depth;
    esp->pes_rb_top += 1;
    return 0;
}

void
pin_exec_rb_pop (pin_exec_state_t *esp)
{
    if (esp->pes_rb_top > 0)
        esp->pes_rb_top -= 1;
}

/*
 * Dump helpers
 */

static void
pin_exec_dump_ops (pin_rulebook_t *prbp, nus_op_id_t oid, FILE *out)
{
    while (!nus_op_id_is_null(oid)) {
        nus_op_t *opp = pin_op_addr(prbp, oid);
        if (opp == NULL)
            break;

        pa_atom_t oidn = pa_fixed_atom_of(nus_op_id_atom_of(oid));
        const char *opname = (opp->nop_type < PIN_OP_MAX)
            ? pin_op_table[opp->nop_type].pod_name : "?";
        const char *name = nus_namepool_string(prbp->prb_workspace, opp->nop_name);
        const char *name2 = nus_namepool_string(prbp->prb_workspace, opp->nop_name2);

        fprintf(out, "      op %u: %s", (unsigned) oidn, opname);
        if (name)
            fprintf(out, " '%s'", name);
        if (name2)
            fprintf(out, " '%s'", name2);

        pa_atom_t alt = pa_fixed_atom_of(nus_op_id_atom_of(opp->nop_alt));
        if (alt != 0)
            fprintf(out, " alt=%u", (unsigned) alt);

        const char *src = nus_srcloc_path(prbp->prb_workspace,
                                          &opp->nop_src);
        if (src && opp->nop_src.nsl_line)
            fprintf(out, " [%s:%u:%u]", src, opp->nop_src.nsl_line,
                    opp->nop_src.nsl_col);

        fprintf(out, "\n");
        oid = opp->nop_next;
    }
}

static void
pin_exec_dump_rules (pin_rulebook_t *prbp, nus_rule_id_t rid, FILE *out)
{
    while (!nus_rule_id_is_null(rid)) {
        nus_rule_t *rulep = pin_rulebook_rule(prbp, rid);
        if (rulep == NULL)
            break;

        pa_atom_t ridn = pa_fixed_atom_of(nus_rule_id_atom_of(rid));
        fprintf(out, "    rule %u: action %u flags %#x reach %s%s%s\n",
                (unsigned) ridn, rulep->nr_action, rulep->nr_flags,
                rulep->nr_reach ? "" : "self",
                (rulep->nr_reach & XO_REACH_SUBTREE) ? "subtree " : "",
                (rulep->nr_reach & XO_REACH_SPINE) ? "spine" : "");

        if (!nus_op_id_is_null(rulep->nr_close_ops))
            pin_exec_dump_ops(prbp, rulep->nr_close_ops, out);

        rid = rulep->nr_next;
    }
}

void
pin_exec_dump (struct pin_rulebook_s *rbp, struct pin_parse_s *parsep UNUSED,
	       FILE *out)
{
    pin_rulebook_t *prbp = rbp;

    if (prbp == NULL || prbp->prb_infop == NULL || out == NULL)
        return;

    pa_atom_t max_sid = pa_fixed_atom_of(
            nus_rstate_id_atom_of(prbp->prb_infop->prsi_max_state));
    fprintf(out, "rulebook: %u states\n", (unsigned) max_sid);

    for (pa_atom_t sid = 1; sid <= max_sid; sid++) {
        nus_rstate_t *statep =
            (nus_rstate_t *) pa_fixed_element(prbp->prb_states, sid);
        if (statep == NULL)
            continue;

        fprintf(out, "  state %u: flags %#x\n",
                (unsigned) sid, statep->nrs_flags);

        pin_exec_dump_rules(prbp, statep->nrs_first_rule, out);

        if (!nus_rule_id_is_null(statep->nrs_default_rule)) {
            fprintf(out, "    (default):\n");
            pin_exec_dump_rules(prbp, statep->nrs_default_rule, out);
        }
    }
}

/* Value stack helpers */

static int
pin_exec_val_grow (pin_exec_state_t *esp)
{
    if (esp->pes_val_top < esp->pes_val_size)
        return 0;

    int newsize = esp->pes_val_size ? esp->pes_val_size * 2 : 16;
    pin_value_t *val = xo_realloc(esp->pes_val, newsize * sizeof(*val));
    if (val == NULL)
        return -1;

    esp->pes_val = val;
    esp->pes_val_size = newsize;
    return 0;
}

int
pin_exec_push (pin_exec_state_t *esp, pin_value_t val)
{
    if (pin_exec_val_grow(esp) < 0)
        return -1;

    esp->pes_val[esp->pes_val_top++] = val;
    return 0;
}

pin_value_t
pin_exec_pop (pin_exec_state_t *esp)
{
    if (esp->pes_val_top <= 0)
	return pin_value_null();
    return esp->pes_val[--esp->pes_val_top];
}

pin_value_t
pin_exec_peek (pin_exec_state_t *esp)
{
    if (esp->pes_val_top <= 0)
	return pin_value_null();
    return esp->pes_val[esp->pes_val_top - 1];
}

/* Nodeset table helpers */

uint32_t
pin_exec_nodeset_alloc (pin_exec_state_t *esp)
{
    if (esp->pes_nodeset_count >= esp->pes_nodeset_size) {
	uint32_t newsize = esp->pes_nodeset_size ? esp->pes_nodeset_size * 2 : 8;
	pin_ns_entry_t *nsp = xo_realloc(esp->pes_nodesets,
					  newsize * sizeof(*nsp));
	if (nsp == NULL)
	    return UINT32_MAX;

	memset(nsp + esp->pes_nodeset_size, 0,
	       (newsize - esp->pes_nodeset_size) * sizeof(*nsp));
	esp->pes_nodesets = nsp;
	esp->pes_nodeset_size = newsize;
    }

    esp->pes_nodesets[esp->pes_nodeset_count].pne_freed = 0;
    return esp->pes_nodeset_count++;
}

/* Run-time string table helpers */

/*
 * A run-time string value holding a copy of str[0..len).  An empty
 * string (or a failed allocation) gives the unflagged atom 0.
 */
pin_value_t
pin_exec_str_value (pin_exec_state_t *esp, pin_value_type_t type,
                    const char *str, size_t len)
{
    pin_value_t v = { .pv_type = type, .pv_flags = 0, .pv_atom = 0 };

    if (len == 0)
        return v;

    if (esp->pes_str_count >= esp->pes_str_size) {
	uint32_t newsize = esp->pes_str_size ? esp->pes_str_size * 2 : 16;
	pin_str_entry_t *sp = xo_realloc(esp->pes_strs, newsize * sizeof(*sp));
	if (sp == NULL)
	    return v;

	esp->pes_strs = sp;
	esp->pes_str_size = newsize;
    }

    char *data = xo_realloc(NULL, len + 1);
    if (data == NULL)
        return v;

    memcpy(data, str, len);
    data[len] = '\0';

    uint32_t idx = esp->pes_str_count;
    esp->pes_strs[idx].pse_data = data;
    esp->pes_strs[idx].pse_freed = 0;
    esp->pes_str_count += 1;

    v.pv_flags = PVF_RSTR;
    v.pv_atom = idx + 1;
    return v;
}

/*
 * The string of a PVT_STRING or PVT_NUMBER value: a run-time string
 * from pes_strs[], or a name pool string.  Never NULL.
 */
const char *
pin_exec_value_str (pin_exec_state_t *esp, nus_workspace_t *pwp,
                    pin_value_t v)
{
    if (v.pv_atom == 0)
        return "";

    if (v.pv_flags & PVF_RSTR) {
        uint32_t idx = v.pv_atom - 1;
        if (esp == NULL || idx >= esp->pes_str_count
                || esp->pes_strs[idx].pse_data == NULL)
            return "";
        return esp->pes_strs[idx].pse_data;
    }

    return nus_namepool_string(pwp, nus_name_id(v.pv_atom)) ?: "";
}

static void
pin_exec_str_free (pin_exec_state_t *esp, uint32_t idx)
{
    if (idx >= esp->pes_str_count)
	return;

    xo_free(esp->pes_strs[idx].pse_data);
    esp->pes_strs[idx].pse_data = NULL;
    esp->pes_strs[idx].pse_freed = 1;

    /* As with node-sets, give back the top slot and freed ones below */
    while (esp->pes_str_count > 0
	       && esp->pes_strs[esp->pes_str_count - 1].pse_freed)
	esp->pes_str_count -= 1;
}

/*
 * Free everything esp holds, leaving it zeroed.  The fragments' nodes
 * belong to the workspace, so only the array that lists them is freed
 * here.
 */
void
pin_exec_state_cleanup (pin_exec_state_t *esp)
{
    for (int i = 0; i < esp->pes_seq_top; i++)
        xo_free(esp->pes_seq[i].psf_iter);

    for (uint32_t i = 0; i < esp->pes_nodeset_count; i++)
        xo_free(esp->pes_nodesets[i].pne_nodes);

    for (uint32_t i = 0; i < esp->pes_str_count; i++)
        xo_free(esp->pes_strs[i].pse_data);

    xo_free(esp->pes_rb);
    xo_free(esp->pes_val);
    xo_free(esp->pes_seq);
    xo_free(esp->pes_nodesets);
    xo_free(esp->pes_strs);
    xo_free(esp->pes_vars);
    xo_free(esp->pes_frags);
    xo_free(esp->pes_pending);
    xo_free(esp->pes_ns);

    for (uint32_t i = 0; i < esp->pes_key_index_count; i++) {
        pin_key_index_t *pkip = &esp->pes_key_indexes[i];
        for (uint32_t j = 0; j < pkip->pki_entry_count; j++)
            xo_free(pkip->pki_entries[j].pke_value);
        xo_free(pkip->pki_entries);
    }
    xo_free(esp->pes_key_indexes);

    /* The parse has finished the redirects' sinks by now */
    for (uint32_t i = 0; i < esp->pes_redirect_count; i++)
        if (esp->pes_redirects[i])
            fclose(esp->pes_redirects[i]);
    xo_free(esp->pes_redirects);

    for (uint32_t i = 0; i < esp->pes_doc_count; i++)
        xo_free(esp->pes_docs[i].ped_url);
    xo_free(esp->pes_docs);

    memset(esp, 0, sizeof(*esp));
}

void
pin_exec_docs_free (pin_exec_state_t *esp, nus_workspace_t *pwp)
{
    for (uint32_t i = 0; i < esp->pes_doc_count; i++) {
        pin_exec_doc_t *pedp = &esp->pes_docs[i];

        if (!nus_node_id_is_null(pedp->ped_root))
            nus_output_store_free_root(pwp, pedp->ped_root);
        xo_free(pedp->ped_url);
    }

    xo_free(esp->pes_docs);
    esp->pes_docs = NULL;
    esp->pes_doc_count = 0;
    esp->pes_doc_max = 0;
}

void
pin_exec_nodeset_free (pin_exec_state_t *esp, uint32_t idx)
{
    if (idx >= esp->pes_nodeset_count)
	return;

    pin_ns_entry_t *nsp = &esp->pes_nodesets[idx];
    xo_free(nsp->pne_nodes);

    nsp->pne_nodes = NULL;
    nsp->pne_count = 0;
    nsp->pne_size = 0;
    nsp->pne_freed = 1;

    /*
     * Slots are used like a stack, so a temporary is usually the top
     * one when it's freed.  Give back the top slot, and any freed
     * slots it was hiding, so the next allocation reuses them.
     */
    while (esp->pes_nodeset_count > 0
	       && esp->pes_nodesets[esp->pes_nodeset_count - 1].pne_freed)
	esp->pes_nodeset_count -= 1;
}

int
pin_exec_nodeset_append (pin_exec_state_t *esp, uint32_t idx,
			 uint32_t node_atom)
{
    if (idx >= esp->pes_nodeset_count)
	return -1;

    pin_ns_entry_t *nsp = &esp->pes_nodesets[idx];
    if (nsp->pne_count >= nsp->pne_size) {
	uint32_t newsize = nsp->pne_size ? nsp->pne_size * 2 : 8;
	uint32_t *nodes = xo_realloc(nsp->pne_nodes, newsize * sizeof(*nodes));
	if (nodes == NULL)
	    return -1;

	nsp->pne_nodes = nodes;
	nsp->pne_size = newsize;
    }

    nsp->pne_nodes[nsp->pne_count++] = node_atom;
    return 0;
}
