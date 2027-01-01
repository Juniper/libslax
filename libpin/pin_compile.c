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
 * Selection-only compiler: SLAX/XSLT xmlDoc -> pin filter.
 *
 * Scans the top-level children of an xsl:stylesheet for xsl:template
 * elements that carry a match= attribute (match-pattern templates).
 * For each one, allocates a nus_rule_t in the provided rulebook (with
 * nr_mode set to the template's mode= as a namepool atom) and registers
 * the match pattern with the filter via pin_filter_add_parsed.
 * All modes are compiled in one pass; the parser's execution context
 * selects which rules fire at runtime based on the current mode.
 *
 * What is NOT handled here (deferred to later items):
 *   - variables and parameters (item 14)
 *   - template body expression language (item 17)
 *   - apply-templates body / frame stack (item 16)
 *
 * named templates / call-template (item 15) are handled by
 * pin_compile_template()'s named branch, and xsl:call-template/xsl:with-param
 * handling in pin_compile_ops_r().
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <ctype.h>
#include <math.h>
#include <sys/param.h>

#include "slaxconfig.h"
#include <libpsu/psulog.h>
#include <libpsu/psuerror.h>
#include <libxml/tree.h>
#include <libxml/parser.h>
#include <libxml/uri.h>

#include <parrotdb/pacommon.h>
#include <parrotdb/paconfig.h>
#include <parrotdb/pammap.h>
#include <parrotdb/pafixed.h>

#include <libxo/xo.h>
#include <libxo/xo_buf.h>
#include <libxo/xo_filter.h>

#include <libnus/nus_common.h>
#include <libnus/nus_workspace.h>
#include <libpin/pin_rules.h>
#include <libpin/pin_filter.h>
#include <libpin/pin_compile.h>
#include <libpin/pin_alloc.h>
#include <libnus/nus_output.h>

/* Standard XSLT namespace URI */
#define PIN_XSL_URI "http://www.w3.org/1999/XSL/Transform"
#define PIN_SLAX_URI "http://xml.libslax.org/slax"
#define PIN_FUNC_URI "http://exslt.org/functions"

/*
 * Return non-zero if nodep is an element in the XSLT namespace,
 * optionally requiring its local name to match 'name'.
 * name == NULL matches any XSLT element.
 */
static int
pin_is_xsl (xmlNodePtr nodep, const char *name)
{
    if (nodep == NULL || nodep->type != XML_ELEMENT_NODE)
	return 0;

    return nodep->ns && nodep->ns->href
	&& (name == NULL
	    || strcmp((const char *) nodep->name, name) == 0)
	&& strcmp((const char *) nodep->ns->href, PIN_XSL_URI) == 0;
}

static bool
pin_is_extension_element (xmlNodePtr node);

/*
 * Return non-zero if nodep is the extension element "name" in the
 * SLAX namespace, which is how SLAX statements with no XSLT
 * equivalent (mvar append and set) reach us.  Without the prefix in
 * extension-element-prefixes, it is a literal result element.
 */
static int
pin_is_slax (xmlNodePtr nodep, const char *name)
{
    if (nodep == NULL || nodep->type != XML_ELEMENT_NODE)
	return 0;

    return nodep->ns && nodep->ns->href
	&& strcmp((const char *) nodep->name, name) == 0
	&& strcmp((const char *) nodep->ns->href, PIN_SLAX_URI) == 0
	&& pin_is_extension_element(nodep);
}

/*
 * Return non-zero if nodep is an EXSLT functions element, optionally
 * requiring its local name to match 'name'.
 */
static int
pin_is_func (xmlNodePtr nodep, const char *name)
{
    if (nodep == NULL || nodep->type != XML_ELEMENT_NODE)
	return 0;

    return nodep->ns && nodep->ns->href
	&& (name == NULL
	    || strcmp((const char *) nodep->name, name) == 0)
	&& strcmp((const char *) nodep->ns->href, PIN_FUNC_URI) == 0;
}

/* Return non-zero if nodep has an element child */
static int
pin_has_element_child (xmlNodePtr nodep)
{
    for (xmlNodePtr cp = nodep->children; cp; cp = cp->next) {
	if (cp->type == XML_ELEMENT_NODE)
	    return 1;
    }

    return 0;
}


/*
 * Emit a compiler-style error or warning anchored to an XML source node.
 * The filename comes from the node's owning document URL; the line number
 * from libxml2's node annotation.  Either may be absent.
 */
static void PSU_PRINTFLIKE(3, 4)
pin_error (pin_rulebook_t *rb, xmlNodePtr nodep, const char *fmt, ...)
{
    const char *fn = (nodep && nodep->doc && nodep->doc->URL)
        ? (const char *) nodep->doc->URL : NULL;
    int line = nodep ? (int) xmlGetLineNo(nodep) : 0;
    if (rb && rb->prb_quiet > 0)	/* A trial compile; the real one reports */
        return;

    va_list vap;
    va_start(vap, fmt);
    psu_errorv(fn, line, fmt, vap);
    va_end(vap);
    if (rb)
        rb->prb_errors += 1;
}

static void PSU_PRINTFLIKE(3, 4)
pin_warn (pin_rulebook_t *rb, xmlNodePtr nodep, const char *fmt, ...)
{
    if (rb && rb->prb_quiet > 0)
        return;

    const char *fn = (nodep && nodep->doc && nodep->doc->URL)
        ? (const char *) nodep->doc->URL : NULL;
    int line = nodep ? (int) xmlGetLineNo(nodep) : 0;
    char qname[256];
    const char *qp = NULL;

    if (nodep && nodep->type == XML_ELEMENT_NODE && nodep->name) {
	if (nodep->ns && nodep->ns->prefix)
	    snprintf(qname, sizeof(qname), "%s:%s",
		     (const char *) nodep->ns->prefix,
		     (const char *) nodep->name);
	else
	    snprintf(qname, sizeof(qname), "%s", (const char *) nodep->name);
	qp = qname;
    }

    va_list vap;
    va_start(vap, fmt);
    pin_report_nodev(fn, line, qp, PSU_COMPLAIN_WARNING, fmt, vap);
    va_end(vap);
}

/*
 * Return the id of the script file 'nodep' is in, adding the file to
 * the workspace's table.  The id is null when the file has no name.
 */
static nus_srcfile_id_t
pin_src_file (pin_rulebook_t *rb, xmlNodePtr nodep)
{
    if (nodep == NULL || nodep->doc == NULL)
	return nus_srcfile_id_null_atom();

    return nus_srcfile_find(rb->prb_workspace,
			    (const char *) nodep->doc->URL, TRUE);
}

/* Return the location of element 'nodep': its file and line, no column */
static nus_srcloc_t
pin_src_node (pin_rulebook_t *rb, xmlNodePtr nodep)
{
    nus_srcloc_t loc = { 0 };

    if (nodep == NULL)
	return loc;

    long line = xmlGetLineNo(nodep);

    loc.nsl_file = nus_srcfile_index(pin_src_file(rb, nodep));
    loc.nsl_line = (line > 0) ? (uint32_t) line : 0;
    return loc;
}

/*
 * Return the location of the value of attribute 'attrp' of element
 * 'nodep'.  The parsers record where each value starts (see
 * xmlParseAttribute2() and slaxAttribAddSimple()); without that, it's
 * the element's line and no column.
 */
static nus_srcloc_t
pin_src_attrp (pin_rulebook_t *rb, xmlNodePtr nodep, xmlAttrPtr attrp)
{
    nus_srcloc_t loc = pin_src_node(rb, nodep);

    /* xmlHasProp() can return a DTD's default, which has no position */
    if (attrp == NULL || attrp->type != XML_ATTRIBUTE_NODE)
	return loc;

    short col = xmlAttrGetColumn(attrp);
    if (col <= 0)
	return loc;

    unsigned short line = xmlAttrGetLine(attrp);
    if (line != 0)
	loc.nsl_line = line;
    loc.nsl_col = (uint16_t) col;
    return loc;
}

/* Return the location of the value of 'nodep''s attribute 'name' */
static nus_srcloc_t
pin_src_attr (pin_rulebook_t *rb, xmlNodePtr nodep, const char *name)
{
    xmlAttrPtr attrp = nodep ? xmlHasProp(nodep, (const xmlChar *) name)
	: NULL;

    return pin_src_attrp(rb, nodep, attrp);
}

/*
 * Record where eval program 'idx' came from, and its text 'expr', for
 * a run-time error.
 */
static void
pin_eval_set_src (pin_rulebook_t *rb, uint32_t idx, const nus_srcloc_t *locp,
		  const char *expr)
{
    nus_name_id_t text = expr ? nus_namepool_atom(rb->prb_workspace, expr,
						  TRUE)
	: nus_name_id_null_atom();

    pin_rulebook_eval_prog_set_src(rb, idx, locp, text);
}

/*
 * Under "rtfs", record the variables a path in program "idx" steps
 * from, then those that are operands of "|".  Those whose binding is
 * a fragment were refused above; the rest (a param, or a variable set
 * from one) are checked at run time (pin_exec_eval_setup), since the
 * value comes from elsewhere.
 */
static void
pin_eval_rtf_vars (pin_rulebook_t *rb, uint32_t idx, const pin_xexpr_t *xexp)
{
    uint32_t paths = (uint32_t) xexp->px_path_var_count;
    uint32_t count = paths + (uint32_t) xexp->px_union_var_count;

    if (!pin_rulebook_get_rtfs(rb) || count == 0
	    || idx >= rb->prb_eval_prog_count)
	return;

    nus_name_id_t *vars = xo_realloc(NULL, count * sizeof(*vars));
    pin_expr_pos_t *pos = xo_realloc(NULL, count * sizeof(*pos));
    if (vars == NULL || pos == NULL) {
	xo_free(vars);
	xo_free(pos);
	return;
    }

    for (uint32_t i = 0; i < count; i++) {
	const char *name = (i < paths) ? xexp->px_path_vars[i]
	    : xexp->px_union_vars[i - paths];
	vars[i] = nus_namepool_atom(rb->prb_workspace, name, TRUE);
	pos[i] = (i < paths) ? (pin_expr_pos_t) { 0, 0 }
	    : xexp->px_union_pos[i - paths];
    }

    rb->prb_eval_ns[idx].pen_rtf_vars = vars;
    rb->prb_eval_ns[idx].pen_rtf_pos = pos;
    rb->prb_eval_ns[idx].pen_rtf_count = count;
    rb->prb_eval_ns[idx].pen_rtf_paths = paths;
}

/*
 * Parsed expressions.  pin_xexpr_get() is the one place an XPath
 * expression is parsed: it parses each distinct text once, into the
 * eval filter's parse data, and fills in a pin_xexpr_t from libxo's
 * views of the tree (xo_eval_expr_info, xo_eval_path_steps and
 * xo_eval_walk).  Everything else asks the record, not the text.
 */

#define PIN_XEXPR_STEPS_MAX 32	/* Steps looked at in one path */

/*
 * Functions that only work on strings, numbers and booleans: an
 * expression that calls nothing else, and reads only "@name" and
 * variables, can run with nothing but the context node's attributes.
 */
static const char *const pin_xexpr_string_funcs[] = {
    "not", "true", "false", "concat", "contains", "starts-with",
    "translate", "substring", "substring-before", "substring-after",
    "string", "string-length", "normalize-space", "number", "boolean",
    "floor", "ceiling", "round", NULL
};

/*
 * Functions in pin_xexpr_string_funcs that read the context node's
 * string value when called with no argument
 */
static const char *const pin_xexpr_context_funcs[] = {
    "string", "string-length", "normalize-space", "number", NULL
};

/*
 * Functions whose value is always a string, number or boolean, so
 * copy-of of a call to one is the same as value-of.  SLAX makes these
 * for a ternary ("a ? concat(b, c) : d").
 */
static const char *const pin_xexpr_scalar_funcs[] = {
    "boolean", "ceiling", "concat", "contains", "count", "false",
    "floor", "local-name", "name", "namespace-uri", "normalize-space",
    "not", "number", "round", "starts-with", "string",
    "string-length", "substring", "substring-after",
    "substring-before", "sum", "translate", "true", NULL
};

/* Return true if name is in the NULL-terminated list */
static bool
pin_xexpr_name_in (const char *name, const char *const *list)
{
    for (int i = 0; list[i]; i++) {
        if (strcmp(name, list[i]) == 0)
            return true;
    }

    return false;
}

/* Hash a text for the record cache */
static unsigned
pin_xexpr_hash (const char *text)
{
    unsigned hash = 5381;

    for (const unsigned char *cp = (const unsigned char *) text; *cp; cp++)
        hash = hash * 33 + *cp;

    return hash % PIN_XEXPR_HASH;
}

/* Append a copy of name to a record's string list; false if no memory */
static bool
pin_xexpr_list_add (char ***listp, int *countp, const char *name)
{
    char **list = xo_realloc(*listp, (*countp + 1) * sizeof(*list));
    if (list == NULL)
        return false;
    *listp = list;

    list[*countp] = pin_strdup(name);
    if (list[*countp] == NULL)
        return false;

    *countp += 1;
    return true;
}

/* The walk's state: the record and the parse data it reads */
typedef struct pin_xexpr_walk_s {
    pin_xexpr_t *pxw_xexp;	/* Record being filled in */
    struct xo_xparse_data_s *pxw_xdp; /* Parse data of the tree */
    ssize_t pxw_call;		/* The call that's the whole expr, or -1 */
} pin_xexpr_walk_t;

/* xo_eval_walk callback: set the record's flags from one use */
static int
pin_xexpr_walk_fn (void *opaque, const xo_eval_walk_t *xewp)
{
    pin_xexpr_walk_t *pxwp = opaque;
    pin_xexpr_t *xexp = pxwp->pxw_xexp;

    switch (xewp->xew_kind) {
    case XO_EVAL_WALK_CALL:;
        const char *func = xewp->xew_func;
        const char *colon = strchr(func, ':');
        const char *local = colon ? colon + 1 : func;

        if (colon == NULL && strcmp(func, "last") == 0)
            xexp->px_flags |= PXF_LAST;
        else if (colon == NULL && strcmp(func, "position") == 0)
            xexp->px_flags |= PXF_POSITION;
        else if (colon == NULL && strcmp(func, "document") == 0)
            xexp->px_flags |= PXF_DOCUMENT;
        else if (colon == NULL && strcmp(func, "key") == 0)
            xexp->px_flags |= PXF_KEY;

        if (strcmp(local, "node-set") == 0) {
            xexp->px_flags |= PXF_NODE_SET;

            /* The whole expr is "p:node-set($name)" */
            if (colon && xewp->xew_node == pxwp->pxw_call
                    && xewp->xew_args == 1 && xewp->xew_var) {
                xexp->px_kind = PXK_NODE_SET;
                xexp->px_name = pin_strdup(xewp->xew_var);
                xexp->px_func = pin_strdup(func);
                if (xexp->px_name == NULL || xexp->px_func == NULL)
                    return -1;
            }
        }

        if (colon || !pin_xexpr_name_in(func, pin_xexpr_string_funcs)
                || (xewp->xew_args == 0
                    && pin_xexpr_name_in(func, pin_xexpr_context_funcs)))
            xexp->px_flags |= PXF_CALLS;
        if (colon) {
            xexp->px_flags |= PXF_PCALL;

            /* A "{uri}local" name may have colons in its URI */
            const char *brace = (*func == '{') ? strchr(func, '}') : NULL;
            if (brace)
                local = brace + 1;
            if (!pin_xexpr_list_add(&xexp->px_funcs, &xexp->px_func_count,
                                    local))
                return -1;
        }
        break;

    case XO_EVAL_WALK_PATH:
        xexp->px_flags |= PXF_STEPS;
        if (xewp->xew_var
                && !pin_xexpr_list_add(&xexp->px_path_vars,
                                       &xexp->px_path_var_count,
                                       xewp->xew_var))
            return -1;
        break;

    case XO_EVAL_WALK_LPATH:;
        xo_eval_step_t steps[2];
        int abs = FALSE;
        ssize_t count = xo_eval_path_steps(pxwp->pxw_xdp, xewp->xew_node,
                                           steps, 2, &abs);
        if (abs)
            xexp->px_flags |= PXF_ABSOLUTE;

        if (count != 1 || abs || steps[0].xes_axis != XO_AXIS_ATTRIBUTE
                || steps[0].xes_ntest != XO_NTEST_NAME
                || steps[0].xes_prefix || steps[0].xes_pred_count)
            xexp->px_flags |= PXF_STEPS | PXF_LSTEPS;
        break;

    case XO_EVAL_WALK_UNION:;
        if (xewp->xew_var == NULL)
            break;

        int n = xexp->px_union_var_count;
        pin_expr_pos_t *pos = xo_realloc(xexp->px_union_pos,
                                         (n + 1) * sizeof(*pos));
        if (pos == NULL)
            return -1;
        xexp->px_union_pos = pos;
        pos[n].pep_line = xewp->xew_line;
        pos[n].pep_col = xewp->xew_col;

        if (!pin_xexpr_list_add(&xexp->px_union_vars,
                                &xexp->px_union_var_count, xewp->xew_var))
            return -1;
        break;

    case XO_EVAL_WALK_VAR:
        xexp->px_flags |= PXF_VARS;
        if (xewp->xew_var && strchr(xewp->xew_var, ':'))
            xexp->px_flags |= PXF_QVAR;
        if (xewp->xew_var
                && !pin_xexpr_list_add(&xexp->px_vars, &xexp->px_var_count,
                                       xewp->xew_var))
            return -1;
        break;
    }

    return 0;
}

/*
 * Set the record's kind from the path at node: ".", "@name", or child
 * steps by name.  Returns false if there's no memory for the names.
 */
static bool
pin_xexpr_path_kind (struct xo_xparse_data_s *xdp, ssize_t node,
                     pin_xexpr_t *xexp)
{
    xo_eval_step_t steps[PIN_XEXPR_STEPS_MAX];
    int abs = FALSE;
    ssize_t count = xo_eval_path_steps(xdp, node, steps,
                                       PIN_XEXPR_STEPS_MAX, &abs);

    if (count <= 0 || count > PIN_XEXPR_STEPS_MAX || abs)
        return true;

    xo_eval_step_t *first = &steps[0];
    if (count == 1 && first->xes_pred_count == 0) {
        if (first->xes_axis == XO_AXIS_SELF
                && first->xes_ntest == XO_NTEST_NODE
                && !(first->xes_flags & XESF_DESCENDANT)) {
            xexp->px_kind = PXK_SELF;
            return true;
        }

        if (first->xes_axis == XO_AXIS_ATTRIBUTE
                && first->xes_ntest == XO_NTEST_NAME
                && first->xes_prefix == NULL) {
            xexp->px_kind = PXK_ATTR;
            xexp->px_name = pin_strdup(first->xes_name);
            return (xexp->px_name != NULL);
        }
    }

    bool names = true;

    for (ssize_t i = 0; i < count; i++) {
        xo_eval_step_t *xesp = &steps[i];

        if (xesp->xes_axis != XO_AXIS_CHILD || xesp->xes_prefix
                || xesp->xes_pred_count
                || (xesp->xes_flags & XESF_DESCENDANT))
            return true;

        /* "*" and "*:name" don't say which name the step takes */
        if (xesp->xes_ntest == XO_NTEST_STAR
                || xesp->xes_ntest == XO_NTEST_NAME_ANY_NS)
            names = false;
        else if (xesp->xes_ntest != XO_NTEST_NAME)
            return true;
    }

    xexp->px_flags |= PXF_CHILD_STEPS;
    if (!names)
        return true;

    xexp->px_kind = PXK_DOWN;
    for (ssize_t i = 0; i < count; i++) {
        if (!pin_xexpr_list_add(&xexp->px_steps, &xexp->px_step_count,
                                steps[i].xes_name))
            return false;
    }

    return true;
}

/*
 * Fill in xexp from its parsed tree.  Returns false if there's no
 * memory for its strings.
 */
static bool
pin_xexpr_analyze (struct xo_xparse_data_s *xdp, pin_xexpr_t *xexp)
{
    xo_eval_expr_info_t xex;

    if (xo_eval_expr_info(xdp, xexp->px_root, &xex) < 0)
        return true;

    switch (xex.xex_kind) {
    case XO_EKIND_LITERAL:
        xexp->px_kind = PXK_LITERAL;
        xexp->px_name = pin_strdup(xex.xex_name ? xex.xex_name : "");
        if (xexp->px_name == NULL)
            return false;
        break;

    case XO_EKIND_NUMBER:
        xexp->px_kind = PXK_NUMBER;
        break;

    case XO_EKIND_VARIABLE:
        xexp->px_kind = PXK_VAR;
        xexp->px_name = pin_strdup(xex.xex_name);
        if (xexp->px_name == NULL)
            return false;
        break;

    case XO_EKIND_PATH:
        if (!pin_xexpr_path_kind(xdp, xex.xex_node, xexp))
            return false;
        break;

    case XO_EKIND_CALL:
        if (pin_xexpr_name_in(xex.xex_name, pin_xexpr_scalar_funcs))
            xexp->px_flags |= PXF_SCALAR;
        break;

    default:
        break;
    }

    pin_xexpr_walk_t pxw = {
        .pxw_xexp = xexp,
        .pxw_xdp = xdp,
        .pxw_call = (xex.xex_kind == XO_EKIND_CALL) ? xex.xex_node : -1,
    };

    return (xo_eval_walk(xdp, xexp->px_root, pin_xexpr_walk_fn, &pxw) == 0);
}

/*
 * Add the variable "nid" to the reads "rp", once
 */
static void
pin_reads_var_add_id (pin_reads_t *rp, nus_name_id_t nid)
{
    if (nus_name_id_is_null(nid))
        return;

    for (uint32_t i = 0; i < rp->prs_var_count; i++) {
        if (nus_name_id_equal(rp->prs_vars[i], nid))
            return;
    }

    if (rp->prs_var_count == rp->prs_var_max) {
        uint32_t newmax = rp->prs_var_max ? rp->prs_var_max * 2 : 4;
        nus_name_id_t *newp = xo_realloc(rp->prs_vars,
                                         newmax * sizeof(*newp));
        if (newp == NULL)
            return;

        rp->prs_vars = newp;
        rp->prs_var_max = newmax;
    }

    rp->prs_vars[rp->prs_var_count] = nid;
    rp->prs_var_count += 1;
}

/*
 * Add the variable "name" to the reads "rp", once
 */
static void
pin_reads_var_add (pin_rulebook_t *rb, pin_reads_t *rp, const char *name)
{
    if (name == NULL || *name == '\0')
        return;
    if (*name == '$')
        name += 1;

    pin_reads_var_add_id(rp,
                         nus_namepool_atom(rb->prb_workspace, name, TRUE));
}

/*
 * Add the callee of type "type" (PCE_*) and name "nid" to the reads
 * "rp", once
 */
static void
pin_reads_call_add (pin_reads_t *rp, uint8_t type, nus_name_id_t nid)
{
    for (uint32_t i = 0; i < rp->prs_call_count; i++) {
        if (rp->prs_calls[i].pce_type == type
                && nus_name_id_equal(rp->prs_calls[i].pce_name, nid))
            return;
    }

    if (rp->prs_call_count == rp->prs_call_max) {
        uint32_t newmax = rp->prs_call_max ? rp->prs_call_max * 2 : 4;
        pin_callee_t *newp = xo_realloc(rp->prs_calls,
                                        newmax * sizeof(*newp));
        if (newp == NULL)
            return;

        rp->prs_calls = newp;
        rp->prs_call_max = newmax;
    }

    rp->prs_calls[rp->prs_call_count].pce_type = type;
    rp->prs_calls[rp->prs_call_count].pce_name = nid;
    rp->prs_call_count += 1;
}

/* Free the reads' arrays */
static void
pin_reads_clean (pin_reads_t *rp)
{
    xo_free(rp->prs_vars);
    xo_free(rp->prs_calls);
    bzero(rp, sizeof(*rp));
}

/*
 * The reads of the global (prb_gdecl_cur) or the template or function
 * (prb_brec_cur) whose ops are being compiled, or NULL
 */
static pin_reads_t *
pin_reads_cur (pin_rulebook_t *rb)
{
    if (rb->prb_gdecl_cur != 0)
        return &rb->prb_gdecls[rb->prb_gdecl_cur - 1].pgd_reads;
    if (rb->prb_brec_cur != 0)
        return &rb->prb_brecs[rb->prb_brec_cur - 1].pbr_reads;
    return NULL;
}

/*
 * Note that the ops being compiled run the callee of type "type"
 * (PCE_*) and name "nid"
 */
static void
pin_reads_call_note (pin_rulebook_t *rb, uint8_t type, nus_name_id_t nid)
{
    pin_reads_t *rp = pin_reads_cur(rb);

    if (rp)
        pin_reads_call_add(rp, type, nid);
}

/*
 * While a global's, template's or function's ops are compiled, every
 * expression they use comes through pin_xexpr_get(), so the variables
 * it reads, and the functions it calls, are theirs.
 */
static void
pin_reads_note (pin_rulebook_t *rb, const pin_xexpr_t *xexp)
{
    pin_reads_t *rp = pin_reads_cur(rb);
    if (rp == NULL || xexp == NULL)
        return;

    if (rb->prb_gdecl_cur != 0 && (xexp->px_flags & PXF_PCALL))
        rb->prb_gdecls[rb->prb_gdecl_cur - 1].pgd_calls = 1;
    for (int i = 0; i < xexp->px_var_count; i++)
        pin_reads_var_add(rb, rp, xexp->px_vars[i]);
    for (int i = 0; i < xexp->px_path_var_count; i++)
        pin_reads_var_add(rb, rp, xexp->px_path_vars[i]);
    if (xexp->px_kind == PXK_VAR || xexp->px_kind == PXK_NODE_SET)
        pin_reads_var_add(rb, rp, xexp->px_name);
    for (int i = 0; i < xexp->px_func_count; i++)
        pin_reads_call_add(rp, PCE_FUNC,
                           nus_namepool_atom(rb->prb_workspace,
                                             xexp->px_funcs[i], TRUE));
}

/*
 * Note the variables a match pattern or key names (prb_pat_reads).  A
 * pattern is tested when an element opens, so one that reads a late
 * global can't wait for it to be built.
 */
static void
pin_pat_reads_note (pin_rulebook_t *rb, const pin_xexpr_t *xexp)
{
    if (xexp == NULL)
        return;

    for (int i = 0; i < xexp->px_var_count; i++)
        pin_reads_var_add(rb, &rb->prb_pat_reads, xexp->px_vars[i]);
    for (int i = 0; i < xexp->px_path_var_count; i++)
        pin_reads_var_add(rb, &rb->prb_pat_reads, xexp->px_path_vars[i]);
}

/*
 * The record for the expression text, from the cache or parsed now;
 * see pin_xexpr_get().
 */
static pin_xexpr_t *
pin_xexpr_lookup (pin_rulebook_t *rb, const char *text)
{
    if (rb->prb_xexprs == NULL) {
        rb->prb_xexprs = pin_calloc(PIN_XEXPR_HASH, sizeof(*rb->prb_xexprs));
        if (rb->prb_xexprs == NULL)
            return NULL;
    }

    unsigned hash = pin_xexpr_hash(text);

    for (pin_xexpr_t *xexp = rb->prb_xexprs[hash]; xexp;
            xexp = xexp->px_next) {
        if (strcmp(xexp->px_text, text) == 0)
            return xexp;
    }

    pin_xexpr_t *xexp = pin_calloc(1, sizeof(*xexp));
    if (xexp == NULL)
        return NULL;

    xexp->px_text = pin_strdup(text);
    if (xexp->px_text == NULL) {
        xo_free(xexp);
        return NULL;
    }

    xexp->px_root = -1;
    xexp->px_kind = PXK_COMPLEX;
    xexp->px_next = rb->prb_xexprs[hash];
    rb->prb_xexprs[hash] = xexp;

    const char *cp = text;
    while (isspace((unsigned char) *cp))
        cp += 1;
    if (*cp == '\0') {
        xexp->px_kind = PXK_EMPTY;
        return xexp;
    }

    xo_filter_t *xfp = pin_rulebook_get_eval_filter(rb);
    if (xfp == NULL)
        return xexp;

    xexp->px_root = xo_filter_parse_expr(NULL, xfp, text);
    if (xexp->px_root < 0)
        return xexp;

    if (!pin_xexpr_analyze(xo_filter_xparse_data(NULL, xfp), xexp))
        return NULL;

    return xexp;
}

/*
 * Return the record for the expression text, parsing it the first
 * time it's seen.  A text that doesn't parse gets a record with
 * px_root of -1 (and libxo says why, once).  An empty text is
 * PXK_EMPTY, and isn't parsed.  Returns NULL only when out of memory.
 */
static pin_xexpr_t *
pin_xexpr_get (pin_rulebook_t *rb, const char *text)
{
    pin_xexpr_t *xexp = pin_xexpr_lookup(rb, text);

    pin_reads_note(rb, xexp);
    return xexp;
}

/*
 * Return the record's kind, with a missing text as PXK_EMPTY and no
 * record (out of memory) as PXK_COMPLEX, which needs nothing from it.
 */
static pin_pxk_t
pin_xexpr_kind (const pin_xexpr_t *xexp)
{
    return xexp ? xexp->px_kind : PXK_COMPLEX;
}

/* Return a PXK_DOWN record's steps as "a/b", to be freed, or NULL */
static char *
pin_xexpr_down_path (const pin_xexpr_t *xexp)
{
    size_t len = 1;

    for (int i = 0; i < xexp->px_step_count; i++)
        len += strlen(xexp->px_steps[i]) + 1;

    char *path = xo_realloc(NULL, len);
    if (path == NULL)
        return NULL;

    char *cp = path;
    for (int i = 0; i < xexp->px_step_count; i++) {
        if (i > 0)
            *cp++ = '/';
        size_t slen = strlen(xexp->px_steps[i]);
        memcpy(cp, xexp->px_steps[i], slen);
        cp += slen;
    }
    *cp = '\0';

    return path;
}

static void
pin_misc_rec_fe (pin_rulebook_t *rb, nus_body_instr_id_t bid);

/*
 * Allocate one body instruction, chain it onto the linked list via *nextp,
 * and advance *nextp to point at the new instruction's nbi_next field.
 * Returns a pointer to the new (zeroed) instruction, or NULL on failure.
 */
static nus_body_instr_t *
pin_body_instr_new (pin_rulebook_t *rb, nus_body_instr_id_t **nextp,
		      nus_body_instr_id_t *bidp)
{
    nus_body_instr_id_t bid;
    nus_body_instr_t *bip = pin_body_instr_alloc(rb, &bid);
    if (bip == NULL)
	return NULL;
    bzero(bip, sizeof(*bip));
    **nextp = bid;
    *nextp = &bip->nbi_next;
    if (bidp)
	*bidp = bid;
    return bip;
}

/*
 * Compile one xsl:sort key.  Running the program gives the key's
 * string value: the first node of a node-set, or "true" or "false"
 * for a boolean.  A number key is number() of that string, done when
 * the key is used.  The key runs with each item as its context node,
 * so its reach is measured from the item.  Returns the program's index
 * + 1, or 0 (after reporting, when report is set) if it can't be used.
 */
static uint32_t
pin_compile_sort_key (pin_rulebook_t *rb, xmlNodePtr sp, const char *expr,
		      const nus_ns_map_t *ns, uint32_t ns_count,
		      xo_eval_reach_t *reachp, bool report)
{
    xo_filter_t *xfp = pin_rulebook_get_eval_filter(rb);
    if (xfp == NULL)
	return 0;

    pin_xexpr_t *xexp = pin_xexpr_get(rb, expr);
    ssize_t root = xexp ? xexp->px_root : -1;
    if (root < 0) {
	if (report)
	    pin_error(rb, sp, "xsl:sort: unable to parse select \"%s\"",
		      expr);
	return 0;
    }

    struct xo_xparse_data_s *xdp = xo_filter_xparse_data(NULL, xfp);
    const char *why = NULL;

    /* The reach hook resolves a function's prefix with these */
    pin_filter_set_compile_ns(xfp, ns, ns_count);
    xo_eval_reach_t reach = xo_eval_reach(xdp, root, TRUE, &why, NULL, NULL);
    if (reach & XO_REACH_OTHER) {
	/* A trial compile gives up; the real one buffers the input */
	if (!report)
	    return 0;
	pin_warn(rb, sp, "xsl:sort: select \"%s\" reaches outside the item's "
		 "subtree and ancestors (%s); the whole input will be "
		 "buffered", expr, why ? why : "unknown");
	rb->prb_retain_all = true;
    }
    if (reachp)
	*reachp |= reach;

    xo_filter_data_t *dp = xo_filter_get_data_ptr(xfp);
    xo_filter_data_ops_t *ops = xo_filter_get_data_ops(xfp);
    pin_filter_set_compile_ns(xfp, ns, ns_count);
    pin_filter_clear_compile_error();
    xo_eval_prog_t *prog = xo_eval_compile(xdp, root, dp, ops);
    if (prog == NULL) {
	if (report)
	    pin_error(rb, sp, "xsl:sort: unable to compile select \"%s\"",
		      expr);
	return 0;
    }

    uint32_t idx = pin_rulebook_eval_prog_add(rb, prog, ns, ns_count);
    if (idx == UINT32_MAX) {
	xo_eval_prog_destroy(prog);
	return 0;
    }
    nus_srcloc_t loc = pin_src_attr(rb, sp, "select");
    pin_eval_set_src(rb, idx, &loc, expr);

    return idx + 1;
}

/*
 * If "node" declares namespaces, return a copy of the "*countp"
 * bindings in "ns" with them added at the end (innermost), updating
 * *countp.  Returns NULL, with *countp unchanged, if it declares none
 * or memory runs out.  The caller frees the copy.
 */
static nus_ns_map_t *
pin_ns_map_add_decls (pin_rulebook_t *rb, xmlNodePtr node,
		      const nus_ns_map_t *ns, uint32_t *countp)
{
    nus_workspace_t *pwp = rb->prb_workspace;
    uint32_t extra = 0;

    for (xmlNsPtr xns = node->nsDef; xns; xns = xns->next) {
	if (xns->href)
	    extra += 1;
    }
    if (extra == 0)
	return NULL;

    nus_ns_map_t *np = xo_realloc(NULL, (*countp + extra) * sizeof(*np));
    if (np == NULL)
	return NULL;

    if (*countp)
	memcpy(np, ns, *countp * sizeof(*np));

    uint32_t count = *countp;
    for (xmlNsPtr xns = node->nsDef; xns; xns = xns->next) {
	if (xns->href == NULL)
	    continue;

	np[count].nnm_prefix = xns->prefix
	    ? nus_namepool_atom(pwp, (const char *) xns->prefix, TRUE)
	    : nus_name_id_null_atom();
	np[count].nnm_uri = nus_namepool_atom(pwp, (const char *) xns->href,
					      TRUE);
	count += 1;
    }

    *countp = count;
    return np;
}

/*
 * Build the multi-key sort spec for an xsl:for-each from its xsl:sort
 * children, for both the BIA_ and op-dispatch compilers.  Keys are
 * newline-separated; each is optional flags, '-' (order="descending")
 * then '#' (data-type="number"), followed by the decimal index of the
 * key's program (see pin_compile_sort_key()).  case-order is accepted
 * and ignored: libxslt compares text keys as bytes whatever it says,
 * and so does pin.  A key or data-type that can't be used is a compile
 * error when report is set.  Returns false if any key can't be used.
 */
static bool
pin_compile_sort_spec (pin_rulebook_t *rb, xmlNodePtr for_each,
		       xo_buffer_t *specp, bool report,
		       const nus_ns_map_t *ns, uint32_t ns_count,
		       xo_eval_reach_t *reachp)
{
    bool ok = true;

    for (xmlNodePtr sp = for_each->children; sp; sp = sp->next) {
	if (!pin_is_xsl(sp, "sort"))
	    continue;

	xmlChar *order = xmlGetProp(sp, (const xmlChar *) "order");
	xmlChar *dtype = xmlGetProp(sp, (const xmlChar *) "data-type");
	xmlChar *kexpr = xmlGetProp(sp, (const xmlChar *) "select");

	/* Text keys compare as bytes, so there's nothing for lang to do */
	if (!rb->prb_sort_lang_warned && rb->prb_quiet == 0
		&& xmlHasProp(sp, (const xmlChar *) "lang")) {
	    pin_warn(rb, sp,
		     "xsl:sort: lang is ignored; text keys sort as bytes");
	    rb->prb_sort_lang_warned = true;
	}

	/* The key sees the sort's own namespaces, after the rest */
	uint32_t key_count = ns_count;
	nus_ns_map_t *key_ns = pin_ns_map_add_decls(rb, sp, ns, &key_count);

	const char *kstr = kexpr ? (const char *) kexpr : ".";
	uint32_t prog = pin_compile_sort_key(rb, sp, kstr,
					     key_ns ? key_ns : ns, key_count,
					     reachp, report);
	xo_free(key_ns);
	if (prog == 0)
	    ok = false;

	bool desc = order && strcmp((char *) order, "descending") == 0;
	bool number = false;
	if (dtype) {
	    if (strcmp((char *) dtype, "number") == 0)
		number = true;
	    else if (strcmp((char *) dtype, "text") != 0) {
		if (report)
		    pin_error(rb, sp, "xsl:sort: unsupported data-type '%s'",
			      (char *) dtype);
		ok = false;
	    }
	}

	char line[16];
	snprintf(line, sizeof(line), "%s%s%u", desc ? "-" : "",
		 number ? "#" : "", prog ? prog - 1 : 0);
	if (!xo_buf_is_empty(specp))
	    xo_buf_append(specp, "\n", 1);
	xo_buf_append_str(specp, line);

	if (order)
	    xmlFree(order);
	if (dtype)
	    xmlFree(dtype);
	if (kexpr)
	    xmlFree(kexpr);
    }

    return ok;
}

/*
 * Return true if the namespace "ns" is named by the prefix-list
 * attribute "attr" (such as extension-element-prefixes) on node or an
 * enclosing element: unqualified on an xsl: element, xsl:-qualified
 * elsewhere.  With "by_prefix", a listed prefix must be ns's own;
 * otherwise each is resolved where the attribute is, and its URI
 * must be ns's.
 */
static bool
pin_ns_listed (xmlNodePtr node, const char *attr, xmlNsPtr ns,
	       bool by_prefix)
{
    for (xmlNodePtr np = node; np && np->type == XML_ELEMENT_NODE;
	    np = np->parent) {
	xmlChar *list = pin_is_xsl(np, NULL)
	    ? xmlGetNoNsProp(np, (const xmlChar *) attr)
	    : xmlGetNsProp(np, (const xmlChar *) attr,
			   (const xmlChar *) PIN_XSL_URI);
	if (list == NULL)
	    continue;

	bool found = false;
	char *save = NULL;
	for (char *tok = strtok_r((char *) list, " \t\n", &save); tok;
		tok = strtok_r(NULL, " \t\n", &save)) {
	    const xmlChar *prefix = strcmp(tok, "#default") == 0
		? NULL : (const xmlChar *) tok;
	    if (by_prefix) {
		found = xmlStrEqual(prefix, ns->prefix);
	    } else {
		xmlNsPtr lns = xmlSearchNs(np->doc, np, prefix);
		found = lns && lns->href && xmlStrEqual(lns->href, ns->href);
	    }
	    if (found)
		break;
	}
	xmlFree(list);
	if (found)
	    return true;
    }

    return false;
}

/*
 * Return true if node is an extension element: its namespace is named
 * by an extension-element-prefixes attribute on an enclosing element,
 * like slax:trace.  It is an instruction, not a literal result element.
 */
static bool
pin_is_extension_element (xmlNodePtr node)
{
    if (node->ns == NULL || node->ns->href == NULL)
	return false;

    return pin_ns_listed(node, "extension-element-prefixes", node->ns, false);
}

/*
 * Return true if a literal result element "node" leaves the namespace
 * "ns" off its copy: the XSLT namespace, and any whose URI is named
 * by an exclude-result-prefixes in scope.  With "ext", also any whose
 * prefix is named by an extension-element-prefixes.  That is what
 * xsltproc does: it drops extension prefixes from the inherited
 * namespaces, but not from the element's own declarations, and
 * matches them by prefix, not URI.
 */
static bool
pin_ns_excluded (xmlNodePtr node, xmlNsPtr ns, bool ext)
{
    if (ns->href == NULL
	    || xmlStrEqual(ns->href, (const xmlChar *) PIN_XSL_URI))
	return true;

    return pin_ns_listed(node, "exclude-result-prefixes", ns, false)
	|| (ext && pin_ns_listed(node, "extension-element-prefixes", ns, true));
}

/*
 * Return true if "ap" is an attribute in the XSLT namespace, such as
 * xsl:exclude-result-prefixes, which a literal result element's copy
 * doesn't get.
 */
static bool
pin_is_xsl_attrib (xmlAttrPtr ap)
{
    return ap->ns && ap->ns->href
	&& xmlStrEqual(ap->ns->href, (const xmlChar *) PIN_XSL_URI);
}

#define PIN_LRE_NS_MAX 64	/* Declarations tracked per element */

/*
 * Return true if an xsl:namespace-alias names the URI of "ns", with
 * the URI a literal result element writes for it (NULL for no
 * namespace) in "hrefp".
 */
static bool
pin_ns_alias (pin_rulebook_t *rb, xmlNsPtr ns, const char **hrefp)
{
    if (ns == NULL || ns->href == NULL)
	return false;

    for (uint32_t i = 0; i < rb->prb_ns_alias_count; i++) {
	pin_ns_alias_t *nap = &rb->prb_ns_aliases[i];
	if (strcmp(nap->pna_from, (const char *) ns->href) == 0) {
	    *hrefp = nap->pna_to;
	    return true;
	}
    }

    return false;
}

/*
 * Return the prefix a literal result element writes for "ns": its
 * own, or none if an alias makes it no namespace.
 */
static const char *
pin_ns_alias_prefix (pin_rulebook_t *rb, xmlNsPtr ns)
{
    const char *href;

    if (ns == NULL || ns->prefix == NULL)
	return NULL;
    if (pin_ns_alias(rb, ns, &href) && href == NULL)
	return NULL;

    return (const char *) ns->prefix;
}

/*
 * Record the xsl:namespace-alias "node", at import precedence
 * "prec".  One of higher precedence for the same URI wins; at equal
 * precedence, the later one, as XSLT's recovery for that error.
 */
static int
pin_compile_ns_alias (xmlNodePtr node, pin_rulebook_t *rb, int16_t prec)
{
    xmlChar *sp = xmlGetProp(node, (const xmlChar *) "stylesheet-prefix");
    xmlChar *rp = xmlGetProp(node, (const xmlChar *) "result-prefix");
    xmlNsPtr sns = NULL, rns = NULL;

    if (sp == NULL || rp == NULL) {
	pin_error(rb, node, "xsl:namespace-alias: missing "
		  "stylesheet-prefix or result-prefix attribute");
	goto done;
    }

    bool sdef = xmlStrEqual(sp, (const xmlChar *) "#default");
    bool rdef = xmlStrEqual(rp, (const xmlChar *) "#default");
    sns = xmlSearchNs(node->doc, node, sdef ? NULL : sp);
    rns = xmlSearchNs(node->doc, node, rdef ? NULL : rp);

    if ((sns == NULL && !sdef) || (rns == NULL && !rdef)) {
	pin_error(rb, node, "xsl:namespace-alias: undeclared prefix '%s'",
		  (const char *) ((sns == NULL && !sdef) ? sp : rp));
	goto done;
    }

    if (sns == NULL || sns->href == NULL) {
	pin_warn(rb, node, "xsl:namespace-alias: the default namespace "
		 "is undeclared; alias ignored");
	goto done;
    }

    const char *from = (const char *) sns->href;
    const char *to = (rns && rns->href && rns->href[0])
	? (const char *) rns->href : NULL;
    pin_ns_alias_t *nap = NULL;

    for (uint32_t i = 0; i < rb->prb_ns_alias_count; i++) {
	if (strcmp(rb->prb_ns_aliases[i].pna_from, from) == 0) {
	    nap = &rb->prb_ns_aliases[i];
	    break;
	}
    }

    if (nap == NULL) {
	pin_ns_alias_t *list = xo_realloc(rb->prb_ns_aliases,
		(rb->prb_ns_alias_count + 1) * sizeof(*list));
	if (list == NULL)
	    goto done;
	rb->prb_ns_aliases = list;
	nap = &list[rb->prb_ns_alias_count];
	rb->prb_ns_alias_count += 1;
	nap->pna_from = pin_strdup(from);
	nap->pna_to = NULL;
    } else if (nap->pna_prec > prec) {
	goto done;
    }

    xo_free(nap->pna_to);
    nap->pna_to = to ? pin_strdup(to) : NULL;
    nap->pna_prec = prec;

 done:
    if (sp)
	xmlFree(sp);
    if (rp)
	xmlFree(rp);
    return 0;
}

/*
 * Add "ns" to the declarations in "xbp" unless its prefix is already
 * among the "count" in "seen".  An alias changes the URI written, or
 * drops the declaration if it makes it no namespace.  Returns the
 * new count.
 */
static unsigned
pin_compile_lre_ns_add (pin_rulebook_t *rb, xo_buffer_t *xbp,
			xmlNsPtr *seen, unsigned count, xmlNsPtr ns)
{
    if (ns == NULL || ns->href == NULL)
	return count;

    for (unsigned i = 0; i < count; i++)
	if (xmlStrEqual(seen[i]->prefix, ns->prefix))
	    return count;

    const char *href = (const char *) ns->href;
    if (pin_ns_alias(rb, ns, &href) && href == NULL)
	return count;

    if (ns->prefix == NULL)
	nus_output_append_attrib(xbp, "xmlns", href);
    else {
	char *name = NULL;
	if (asprintf(&name, "xmlns:%s", ns->prefix) < 0 || name == NULL)
	    return count;
	nus_output_append_attrib(xbp, name, href);
	free(name);
    }

    if (count < PIN_LRE_NS_MAX)
	seen[count++] = ns;

    return count;
}

/*
 * Return true if "a" and "b" are the same namespace: the same prefix
 * and URI.
 */
static bool
pin_ns_same (xmlNsPtr a, xmlNsPtr b)
{
    return a && b && xmlStrEqual(a->prefix, b->prefix)
	&& xmlStrEqual(a->href, b->href);
}

/*
 * Return true if the XPath expression from "cp" to "ep" uses the
 * prefix of "ns", resolved at "np" to ns's URI.  String literals are
 * skipped, as is an axis name ("child::").
 */
static bool
pin_xpath_uses_ns (const char *cp, const char *ep, xmlNodePtr np,
		   xmlNsPtr ns)
{
    size_t plen = strlen((const char *) ns->prefix);

    while (cp < ep) {
	if (*cp == '"' || *cp == '\'') {
	    const char *close = memchr(cp + 1, *cp, ep - cp - 1);
	    if (close == NULL)
		return false;
	    cp = close + 1;
	    continue;
	}

	if (!isalpha((unsigned char) *cp) && *cp != '_') {
	    cp += 1;
	    continue;
	}

	const char *start = cp;
	while (cp < ep && (isalnum((unsigned char) *cp) || *cp == '_'
			   || *cp == '-' || *cp == '.'))
	    cp += 1;

	if (cp + 1 >= ep || cp[0] != ':' || cp[1] == ':')
	    continue;
	if ((size_t) (cp - start) != plen
		|| strncmp(start, (const char *) ns->prefix, plen) != 0)
	    continue;

	xmlNsPtr lns = xmlSearchNs(np->doc, np, ns->prefix);
	if (lns && xmlStrEqual(lns->href, ns->href))
	    return true;
    }

    return false;
}

/*
 * Return true if the attribute value template "value" uses the prefix
 * of "ns" in one of its "{...}" expressions.
 */
static bool
pin_avt_uses_ns (const char *value, xmlNodePtr np, xmlNsPtr ns)
{
    const char *cp = value;

    while ((cp = strchr(cp, '{')) != NULL) {
	if (cp[1] == '{') {
	    cp += 2;
	    continue;
	}

	/* Find the closing brace, outside any string literal */
	const char *ep = cp + 1;
	char quote = '\0';
	for (; *ep; ep++) {
	    if (quote) {
		if (*ep == quote)
		    quote = '\0';
	    } else if (*ep == '"' || *ep == '\'') {
		quote = *ep;
	    } else if (*ep == '}') {
		break;
	    }
	}

	if (pin_xpath_uses_ns(cp + 1, ep, np, ns))
	    return true;
	if (*ep == '\0')
	    break;
	cp = ep + 1;
    }

    return false;
}

/*
 * Return true if "name" is an xsl: instruction's attribute holding an
 * XPath expression; the others are attribute value templates or
 * QNames.
 */
static bool
pin_is_xpath_attrib (const char *name)
{
    static const char *names[] = {
	"select", "test", "match", "use", "value", "count", "from", NULL
    };

    for (const char **np = names; *np; np++)
	if (strcmp(name, *np) == 0)
	    return true;

    return false;
}

/*
 * Return true if anything in the subtree at "node" needs the
 * namespace "ns": a literal element's or attribute's name, or a
 * prefix in an XPath expression.  A name built at run time (a
 * computed xsl:element, xsl:attribute, or copy-of content) doesn't
 * count, since the writer adds a missing declaration where the name
 * is written.
 */
static bool
pin_lre_ns_used (xmlNodePtr node, xmlNsPtr ns)
{
    if (node->type != XML_ELEMENT_NODE)
	return false;

    bool xsl = pin_is_xsl(node, NULL);
    if (!xsl && !pin_is_extension_element(node) && pin_ns_same(node->ns, ns))
	return true;

    for (xmlAttrPtr ap = node->properties; ap; ap = ap->next) {
	if (pin_is_xsl_attrib(ap))
	    continue;
	if (!xsl && pin_ns_same(ap->ns, ns))
	    return true;
	if (ns->prefix == NULL)
	    continue;	/* XPath never uses the default namespace */

	xmlChar *value = xmlNodeListGetString(node->doc, ap->children, 1);
	if (value == NULL)
	    continue;

	const char *vp = (const char *) value;
	bool used = (xsl && pin_is_xpath_attrib((const char *) ap->name))
	    ? pin_xpath_uses_ns(vp, vp + strlen(vp), node, ns)
	    : pin_avt_uses_ns(vp, node, ns);
	xmlFree(value);
	if (used)
	    return true;
    }

    for (xmlNodePtr child = node->children; child; child = child->next)
	if (pin_lre_ns_used(child, ns))
	    return true;

    return false;
}

/*
 * Add to "xbp" the namespace declarations that the literal result
 * element "node" puts on its copy, in xsltproc's order: its own, less
 * the excluded ones (pin_ns_excluded) and, with "remove_unused", those
 * nothing in its subtree uses (pin_lre_ns_used); then the one its name
 * uses, which can't be left out; then for one directly in an
 * xsl:template, those in scope there, less the same ones; then any its
 * attributes' names use.  The output drops one already in scope there.
 */
static void
pin_compile_lre_ns (pin_rulebook_t *rb, xmlNodePtr node, xo_buffer_t *xbp)
{
    bool remove_unused = pin_rulebook_get_remove_unused(rb);
    xmlNsPtr seen[PIN_LRE_NS_MAX];
    unsigned count = 0;

    for (xmlNsPtr ns = node->nsDef; ns; ns = ns->next)
	if (!pin_ns_excluded(node, ns, false)
		&& (!remove_unused || pin_lre_ns_used(node, ns)))
	    count = pin_compile_lre_ns_add(rb, xbp, seen, count, ns);

    count = pin_compile_lre_ns_add(rb, xbp, seen, count, node->ns);

    if (pin_is_xsl(node->parent, "template")) {
	xmlNsPtr *list = xmlGetNsList(node->doc, node->parent);
	for (unsigned i = 0; list && list[i]; i++)
	    if (!pin_ns_excluded(node, list[i], true)
		    && (!remove_unused || pin_lre_ns_used(node, list[i])))
		count = pin_compile_lre_ns_add(rb, xbp, seen, count, list[i]);
	xmlFree(list);
    }

    for (xmlAttrPtr ap = node->properties; ap; ap = ap->next)
	if (ap->ns && ap->ns->prefix && !pin_is_xsl_attrib(ap))
	    count = pin_compile_lre_ns_add(rb, xbp, seen, count, ap->ns);
}

/*
 * Return the name of "ap", a literal result element's attribute, as
 * written: "prefix:local" for one in a namespace.  Returns an atom.
 */
static nus_name_id_t
pin_compile_attrib_name (pin_rulebook_t *rb, xmlAttrPtr ap)
{
    const char *name = (const char *) ap->name;
    const char *prefix = pin_ns_alias_prefix(rb, ap->ns);
    if (prefix == NULL)
	return nus_namepool_atom(rb->prb_workspace, name, TRUE);

    char *qname = NULL;
    if (asprintf(&qname, "%s:%s", prefix, name) < 0 || qname == NULL)
	return nus_name_id_null_atom();

    nus_name_id_t id = nus_namepool_atom(rb->prb_workspace, qname, TRUE);
    free(qname);
    return id;
}

/*
 * Return the prefix of a literal result element "node", as an atom,
 * or the null atom for none.
 */
static nus_name_id_t
pin_compile_lre_prefix (pin_rulebook_t *rb, xmlNodePtr node)
{
    const char *prefix = pin_ns_alias_prefix(rb, node->ns);

    if (prefix == NULL)
	return nus_name_id_null_atom();

    return nus_namepool_atom(rb->prb_workspace, prefix, TRUE);
}

/*
 * Make the filter for a BIA_IF's test: "*[test]", so it fires on any
 * element the rule fires on.  Returns its index in the rulebook, or
 * UINT32_MAX if the test won't parse or memory runs out.
 */
static uint32_t
pin_compile_cond_filter (pin_rulebook_t *rb, const char *test)
{
    size_t tlen = strlen(test);
    char *xpath = xo_realloc(NULL, tlen + 4);
    if (xpath == NULL)
	return UINT32_MAX;

    snprintf(xpath, tlen + 4, "*[%s]", test);
    pin_xexpr_t *xexp = pin_xexpr_get(rb, xpath);
    xo_free(xpath);
    if (xexp == NULL || xexp->px_root < 0)
	return UINT32_MAX;

    xo_filter_t *xfp = pin_rulebook_get_eval_filter(rb);
    struct xo_xparse_data_s *xdp = xo_filter_xparse_data(NULL, xfp);

    xo_filter_t *cond_filter = xo_filter_create_standalone();
    if (cond_filter == NULL)
	return UINT32_MAX;

    if (xo_filter_add_parsed(NULL, cond_filter, xdp, xexp->px_root,
			     0, 0.0, 0) < 0) {
	xo_filter_destroy_standalone(cond_filter);
	return UINT32_MAX;
    }

    uint32_t fidx = pin_rulebook_if_filter_add(rb, cond_filter);
    if (fidx == UINT32_MAX)
	xo_filter_destroy_standalone(cond_filter);

    return fidx;
}

static int pin_copy_child_step(pin_rulebook_t *rb, const pin_xexpr_t *xexp,
			       char *buf, size_t size);

#define PIN_STREAM_SELECT_MAX 1024 /* Longest streaming for-each select */

static bool pin_stream_select_text(pin_rulebook_t *rb,
				   const pin_xexpr_t *xexp,
				   char *buf, size_t size);

static int
pin_compile_body_avt (pin_rulebook_t *rb, xmlNodePtr node,
		      const nus_srcloc_t *locp, const char *avt,
		      xo_buffer_t *out);

/*
 * Compile the children of body_node into a linked list of body instructions.
 * *nextp is a pointer-to-pointer cursor that always points at the id field
 * where the next instruction's id should be written; recursive calls share
 * the same cursor so instructions are appended in source order.
 */
static void
pin_compile_body_r (xmlNodePtr body_node, pin_rulebook_t *rb,
		      nus_body_instr_id_t **nextp)
{
    for (xmlNodePtr child = body_node->children; child; child = child->next) {
	if (child->type == XML_TEXT_NODE) {
	    /* Skip whitespace-only text (XSLT template formatting, not output) */
	    if (child->content && child->content[0] && !xmlIsBlankNode(child)) {
		nus_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
		if (bip == NULL)
		    return;
		bip->nbi_type = BIA_EMIT_TEXT;
		bip->nbi_text = nus_namepool_atom(rb->prb_workspace,
						 (const char *) child->content, TRUE);
	    }
	    continue;
	}
	if (child->type != XML_ELEMENT_NODE)
	    continue;

	/*
	 * xsl:value-of -> BIA_VALUE_OF of "@name", BIA_EMIT_TEXT of a
	 * literal, or BIA_VALUE_OF of the AVT "{select}" for any other
	 * expression pin_subtree_attrs_only() allows.
	 */
	if (pin_is_xsl(child, "value-of")) {
	    if (child == rb->prb_stream_self) {
		/* The template's streaming value-of "." */
		nus_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
		if (bip != NULL)
		    bip->nbi_type = BIA_VALUE_SELF;
		continue;
	    }

	    xmlChar *sel = xmlGetProp(child, (const xmlChar *) "select");
	    pin_xexpr_t *xexp = pin_xexpr_get(rb, sel ? (const char *) sel : "");

	    pin_pxk_t kind = pin_xexpr_kind(xexp);
	    if (kind != PXK_ATTR && kind != PXK_LITERAL && sel) {
		/* Any other expression runs as the AVT "{select}" */
		nus_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
		if (bip != NULL) {
		    xo_buffer_t abuf, vbuf;
		    xo_buf_init(&abuf);
		    xo_buf_init(&vbuf);
		    xo_buf_append_str(&abuf, "{");
		    xo_buf_append_str(&abuf, (const char *) sel);
		    xo_buf_append_str(&abuf, "}");
		    xo_buf_force_nul(&abuf);

		    nus_srcloc_t loc = pin_src_attr(rb, child, "select");
		    (void) pin_compile_body_avt(rb, child, &loc,
						xo_buf_data(&abuf, 0), &vbuf);
		    bip->nbi_type = BIA_VALUE_OF;
		    bip->nbi_text = nus_namepool_atom(rb->prb_workspace,
						     xo_buf_data(&vbuf, 0),
						     TRUE);
		    xo_buf_cleanup(&abuf);
		    xo_buf_cleanup(&vbuf);
		}
	    }
	    if (sel)
		xmlFree(sel);

	    if (kind == PXK_ATTR) {
		/* The attribute's value is emitted as the rule fires */
		nus_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
		if (bip != NULL) {
		    bip->nbi_type = BIA_VALUE_OF;
		    bip->nbi_select = nus_namepool_atom(rb->prb_workspace,
						       xexp->px_name, TRUE);
		}

	    } else if (kind == PXK_LITERAL) {
		nus_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
		if (bip != NULL) {
		    bip->nbi_type = BIA_EMIT_TEXT;
		    bip->nbi_text = nus_namepool_atom(rb->prb_workspace,
						     xexp->px_name, TRUE);
		}
	    }
	    continue;
	}

	/*
	 * xsl:if -> BIA_IF + BIA_JUMP join point.
	 *
	 * Compiled layout in the instruction list:
	 *   [BIA_IF] nbi_next->[true-body...] nbi_else->[BIA_JUMP]
	 *   [true-body instructions, last nbi_next->BIA_JUMP]
	 *   [BIA_JUMP] nbi_next->[first after-if instruction]
	 *   [after-if instructions...]
	 *
	 * BIA_JUMP is a stable join point whose ID is known at compile time,
	 * avoiding the need for forward-reference backpatching.
	 */
	if (pin_is_xsl(child, "if")) {
	    xmlChar *test = xmlGetProp(child, (const xmlChar *) "test");
	    if (test == NULL || test[0] == '\0') {
		pin_error(rb, child, "xsl:if: missing or empty test attribute");
		if (test)
		    xmlFree(test);
		continue;
	    }

	    uint32_t fidx = pin_compile_cond_filter(rb, (const char *) test);
	    xmlFree(test);
	    if (fidx == UINT32_MAX)
		return;

	    nus_body_instr_id_t bid_if;
	    nus_body_instr_t *bip_if = pin_body_instr_new(rb, nextp, &bid_if);
	    if (bip_if == NULL)
		return;
	    bip_if->nbi_type = BIA_IF;
	    bip_if->nbi_filter_idx = fidx;

	    /* Compile the true-body; nbi_next of bip_if is filled in here */
	    pin_compile_body_r(child, rb, nextp);

	    /* Create BIA_JUMP join point after the true-body */
	    nus_body_instr_id_t bid_jump;
	    nus_body_instr_t *bip_jump =
		pin_body_instr_new(rb, nextp, &bid_jump);
	    if (bip_jump == NULL)
		return;
	    bip_jump->nbi_type = BIA_JUMP;

	    /* Wire the false branch: BIA_IF.nbi_else -> BIA_JUMP */
	    bip_if->nbi_else = bid_jump;
	    continue;
	}

	/*
	 * xsl:choose -> chain of BIA_IF (one per xsl:when) + optional
	 * BIA_JUMP else-entry + BIA_JUMP join point.
	 *
	 * Each xsl:when produces:
	 *   BIA_IF(cond) -> when_body -> BIA_GOTO(->join)
	 * The last BIA_IF's nbi_else points to the else-entry BIA_JUMP (if
	 * there is an xsl:otherwise) or directly to the join BIA_JUMP.
	 * All BIA_GOTOs are backpatched with bid_join once it is known.
	 */
	if (pin_is_xsl(child, "choose")) {
	    nus_body_instr_id_t *bid_gotos = NULL;
	    int n_gotos = 0, gotos_size = 0;
	    nus_body_instr_id_t bid_last_if = nus_body_instr_id_null_atom();
	    xmlNodePtr otherwise_node = NULL;

	    for (xmlNodePtr wc = child->children; wc; wc = wc->next) {
		if (wc->type != XML_ELEMENT_NODE)
		    continue;
		if (pin_is_xsl(wc, "otherwise")) {
		    otherwise_node = wc;
		    continue;
		}
		if (!pin_is_xsl(wc, "when"))
		    continue;

		xmlChar *test = xmlGetProp(wc, (const xmlChar *) "test");
		if (test == NULL || test[0] == '\0') {
		    pin_error(rb, wc, "xsl:when: missing or empty test attribute");
		    if (test)
			xmlFree(test);
		    continue;
		}
		uint32_t fidx = pin_compile_cond_filter(rb,
							 (const char *) test);
		xmlFree(test);
		if (fidx == UINT32_MAX)
		    return;

		nus_body_instr_id_t bid_if;
		nus_body_instr_t *bip_if =
		    pin_body_instr_new(rb, nextp, &bid_if);
		if (bip_if == NULL)
		    return;
		bip_if->nbi_type = BIA_IF;
		bip_if->nbi_filter_idx = fidx;

		/* Backpatch previous BIA_IF's nbi_else to chain to this one */
		if (!nus_body_instr_id_is_null(bid_last_if)) {
		    nus_body_instr_t *prev_if =
			pin_body_instr_addr(rb, bid_last_if);
		    if (prev_if)
			prev_if->nbi_else = bid_if;
		}
		bid_last_if = bid_if;

		pin_compile_body_r(wc, rb, nextp);

		if (n_gotos >= gotos_size) {
		    int newsize = gotos_size ? gotos_size * 2 : 4;
		    nus_body_instr_id_t *ng = xo_realloc(bid_gotos,
					     newsize * sizeof(*bid_gotos));
		    if (ng == NULL) {
			xo_free(bid_gotos);
			return;
		    }
		    bid_gotos = ng;
		    gotos_size = newsize;
		}
		nus_body_instr_id_t bid_goto;
		nus_body_instr_t *bip_goto =
		    pin_body_instr_new(rb, nextp, &bid_goto);
		if (bip_goto == NULL) {
		    xo_free(bid_gotos);
		    return;
		}
		bip_goto->nbi_type = BIA_GOTO;
		bid_gotos[n_gotos++] = bid_goto;
	    }

	    if (otherwise_node != NULL) {
		nus_body_instr_id_t bid_oth;
		nus_body_instr_t *bip_oth =
		    pin_body_instr_new(rb, nextp, &bid_oth);
		if (bip_oth == NULL)
		    return;
		bip_oth->nbi_type = BIA_JUMP;
		if (!nus_body_instr_id_is_null(bid_last_if)) {
		    nus_body_instr_t *last_if =
			pin_body_instr_addr(rb, bid_last_if);
		    if (last_if)
			last_if->nbi_else = bid_oth;
		}
		pin_compile_body_r(otherwise_node, rb, nextp);
	    }

	    nus_body_instr_id_t bid_join;
	    nus_body_instr_t *bip_join =
		pin_body_instr_new(rb, nextp, &bid_join);
	    if (bip_join == NULL) {
		xo_free(bid_gotos);
		return;
	    }
	    bip_join->nbi_type = BIA_JUMP;

	    if (otherwise_node == NULL && !nus_body_instr_id_is_null(bid_last_if)) {
		nus_body_instr_t *last_if =
		    pin_body_instr_addr(rb, bid_last_if);
		if (last_if)
		    last_if->nbi_else = bid_join;
	    }
	    for (int i = 0; i < n_gotos; i++) {
		nus_body_instr_t *bip_g = pin_body_instr_addr(rb, bid_gotos[i]);
		if (bip_g)
		    bip_g->nbi_else = bid_join;
	    }
	    xo_free(bid_gotos);
	    continue;
	}

	/*
	 * xsl:for-each -> BIA_FOR_EACH: the template's one reader,
	 * streaming as items arrive.  Its body runs as ops (compiled by
	 * the caller), so there's no BIA_ sub-list to build;
	 * pin_subtree_attrs_only() keeps any other for-each out.
	 *
	 * nbi_select     = select path, a path of child steps
	 * nbi_filter_idx = the per-item ops (prb_stream_ops)
	 * nbi_eval_idx   = the keep-set (prb_stream_keep)
	 * nbi_next       = first instruction after the for-each
	 */
	if (pin_is_xsl(child, "for-each")) {
	    if (child != rb->prb_stream_fe)
		continue;

	    xmlChar *fsel = xmlGetProp(child, (const xmlChar *) "select");
	    if (fsel == NULL)
		continue;

	    /* pin_template_stream_foreach checked that it fits */
	    char path[PIN_STREAM_SELECT_MAX];
	    pin_xexpr_t *fxexp = pin_xexpr_get(rb, (const char *) fsel);
	    xmlFree(fsel);
	    if (!pin_stream_select_text(rb, fxexp, path, sizeof(path)))
		continue;

	    nus_body_instr_id_t bid;
	    nus_body_instr_t *bip_fe = pin_body_instr_new(rb, nextp, &bid);
	    if (bip_fe == NULL)
		return;

	    /* pin_compile_misc sets nbi_misc */
	    pin_misc_rec_fe(rb, bid);
	    bip_fe->nbi_misc = PIN_MISC_ALL;
	    bip_fe->nbi_type = BIA_FOR_EACH;
	    bip_fe->nbi_select = nus_namepool_atom(rb->prb_workspace, path,
						   TRUE);
	    bip_fe->nbi_filter_idx
		= pa_fixed_atom_of(nus_op_id_atom_of(rb->prb_stream_ops));
	    bip_fe->nbi_eval_idx = rb->prb_stream_keep;
	    continue;
	}

	/*
	 * xsl:apply-templates -> BIA_APPLY: the template's one reader,
	 * dispatching the children as they arrive (see
	 * pin_template_stream_apply()).
	 */
	if (pin_is_xsl(child, "apply-templates")) {
	    if (child != rb->prb_stream_apply)
		continue;

	    nus_body_instr_t *bip_ap = pin_body_instr_new(rb, nextp, NULL);
	    if (bip_ap == NULL)
		return;
	    bip_ap->nbi_type = BIA_APPLY;
	    continue;
	}

	/*
	 * xsl:copy-of -> BIA_COPY_OF: the template's one reader, copying
	 * as the content arrives (see pin_template_stream_self()).
	 *
	 * nbi_select     = null for ".", else the step ("*", "name",
	 *                  "*:name")
	 * nbi_filter_idx = PIN_COPY_NODES for "node()"
	 */
	if (pin_is_xsl(child, "copy-of")) {
	    if (child != rb->prb_stream_self)
		continue;

	    xmlChar *csel = xmlGetProp(child, (const xmlChar *) "select");
	    pin_xexpr_t *cxexp = csel
		? pin_xexpr_get(rb, (const char *) csel) : NULL;
	    if (csel)
		xmlFree(csel);

	    char step[256];
	    int ntest = (cxexp && pin_xexpr_kind(cxexp) == PXK_SELF) ? 0
		: pin_copy_child_step(rb, cxexp, step, sizeof(step));

	    nus_body_instr_t *bip_co = pin_body_instr_new(rb, nextp, NULL);
	    if (bip_co == NULL)
		return;
	    bip_co->nbi_type = BIA_COPY_OF;
	    if (ntest == XO_NTEST_NODE)
		bip_co->nbi_filter_idx = PIN_COPY_NODES;
	    else if (ntest != 0)
		bip_co->nbi_select = nus_namepool_atom(rb->prb_workspace,
						       step, TRUE);
	    continue;
	}

	/* xsl:element -> BIA_ELEMENT_OPEN + children + BIA_ELEMENT_CLOSE */
	if (pin_is_xsl(child, "element")) {
	    xmlChar *ename = xmlGetProp(child, (const xmlChar *) "name");
	    if (ename == NULL) {
		pin_warn(rb, child, "xsl:element: missing name attribute");
		continue;
	    }
	    nus_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
	    if (bip == NULL) {
		xmlFree(ename);
		return;
	    }
	    bip->nbi_type = BIA_ELEMENT_OPEN;

	    xo_buffer_t nbuf;
	    xo_buf_init(&nbuf);
	    nus_srcloc_t loc = pin_src_attr(rb, child, "name");
	    (void) pin_compile_body_avt(rb, child, &loc, (const char *) ename,
					&nbuf);
	    bip->nbi_select = nus_namepool_atom(rb->prb_workspace,
						xo_buf_data(&nbuf, 0), TRUE);
	    xo_buf_cleanup(&nbuf);
	    xmlFree(ename);
	    pin_compile_body_r(child, rb, nextp);
	    nus_body_instr_t *cbip = pin_body_instr_new(rb, nextp, NULL);
	    if (cbip == NULL)
		return;
	    cbip->nbi_type = BIA_ELEMENT_CLOSE;
	    continue;
	}

	/* xsl:attribute -> BIA_ATTRIB: nbi_tag=name, nbi_text=value-AVT */
	if (pin_is_xsl(child, "attribute")) {
	    xmlChar *aname = xmlGetProp(child, (const xmlChar *) "name");
	    if (aname == NULL) {
		pin_warn(rb, child, "xsl:attribute: missing name attribute");
		continue;
	    }
	    /* Build value AVT from child nodes; braces in text are literal */
	    xo_buffer_t vbuf;
	    xo_buf_init(&vbuf);
	    for (xmlNodePtr vc = child->children; vc; vc = vc->next) {
		if (vc->type == XML_TEXT_NODE && vc->content && vc->content[0]) {
		    for (const char *tp = (const char *) vc->content; *tp;
			    tp++) {
			xo_buf_append(&vbuf, tp, 1);
			if (*tp == '{' || *tp == '}')
			    xo_buf_append(&vbuf, tp, 1);
		    }
		} else if (pin_is_xsl(vc, "value-of")) {
		    xmlChar *sel = xmlGetProp(vc, (const xmlChar *) "select");
		    if (sel) {
			xo_buf_append(&vbuf, "{", 1);
			xo_buf_append_str(&vbuf, (const char *) sel);
			xo_buf_append(&vbuf, "}", 1);
			xmlFree(sel);
		    }
		}
	    }
	    nus_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
	    if (bip == NULL) {
		xmlFree(aname);
		xo_buf_cleanup(&vbuf);
		return;
	    }
	    bip->nbi_type = BIA_ATTRIB;

	    xo_buffer_t abuf;
	    xo_buf_init(&abuf);
	    nus_srcloc_t loc = pin_src_attr(rb, child, "name");
	    (void) pin_compile_body_avt(rb, child, &loc, (const char *) aname,
					&abuf);
	    bip->nbi_tag = nus_namepool_atom(rb->prb_workspace,
					     xo_buf_data(&abuf, 0), TRUE);
	    if (!xo_buf_is_empty(&vbuf)) {
		xo_buf_force_nul(&vbuf);
		xo_buf_reset(&abuf);
		loc = pin_src_node(rb, child);
		(void) pin_compile_body_avt(rb, child, &loc,
					    xo_buf_data(&vbuf, 0), &abuf);
		bip->nbi_text = nus_namepool_atom(rb->prb_workspace,
						  xo_buf_data(&abuf, 0), TRUE);
	    }
	    xo_buf_cleanup(&abuf);
	    xo_buf_cleanup(&vbuf);
	    xmlFree(aname);
	    continue;
	}

	/* xsl:text -> BIA_EMIT_TEXT (preserves whitespace; no xsl:text child elements) */
	if (pin_is_xsl(child, "text")) {
	    xo_buffer_t tbuf;
	    xo_buf_init(&tbuf);
	    for (xmlNodePtr tc = child->children; tc; tc = tc->next) {
		if (tc->type == XML_TEXT_NODE && tc->content)
		    xo_buf_append_str(&tbuf, (const char *) tc->content);
	    }
	    if (!xo_buf_is_empty(&tbuf)) {
		xo_buf_force_nul(&tbuf);
		nus_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
		if (bip != NULL) {
		    bip->nbi_type = BIA_EMIT_TEXT;
		    bip->nbi_text = nus_namepool_atom(rb->prb_workspace,
						     xo_buf_data(&tbuf, 0), TRUE);
		}
	    }
	    xo_buf_cleanup(&tbuf);
	    continue;
	}

	/* xsl:message -> BIA_MESSAGE_OPEN + children + BIA_MESSAGE_CLOSE */
	if (pin_is_xsl(child, "message")) {
	    xmlChar *term = xmlGetProp(child, (const xmlChar *) "terminate");
	    nus_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
	    if (bip != NULL)
		bip->nbi_type = BIA_MESSAGE_OPEN;
	    pin_compile_body_r(child, rb, nextp);
	    nus_body_instr_t *cbip = pin_body_instr_new(rb, nextp, NULL);
	    if (cbip != NULL) {
		cbip->nbi_type = BIA_MESSAGE_CLOSE;
		if (term && xmlStrcmp(term, (const xmlChar *) "yes") == 0)
		    cbip->nbi_tag = nus_namepool_atom(rb->prb_workspace, "yes", TRUE);
	    }
	    if (term)
		xmlFree(term);
	    continue;
	}

	/* xsl:comment -> BIA_COMMENT_OPEN + children + BIA_COMMENT_CLOSE */
	if (pin_is_xsl(child, "comment")) {
	    nus_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
	    if (bip != NULL)
		bip->nbi_type = BIA_COMMENT_OPEN;
	    pin_compile_body_r(child, rb, nextp);
	    nus_body_instr_t *cbip = pin_body_instr_new(rb, nextp, NULL);
	    if (cbip != NULL)
		cbip->nbi_type = BIA_COMMENT_CLOSE;
	    continue;
	}

	/* xsl:fallback does nothing outside an extension element */
	if (pin_is_xsl(child, "fallback"))
	    continue;

	/* Other xsl:* instructions not yet handled */
	if (pin_is_xsl(child, NULL)) {
	    pin_warn(rb, child, "xsl:%s: element not supported", child->name);
	    continue;
	}

	/* Literal element: open, recurse into children, close */
	nus_name_id_t tag_id = nus_namepool_atom(rb->prb_workspace,
						 (const char *) child->name, TRUE);
	{
	    nus_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
	    if (bip == NULL)
		return;
	    bip->nbi_type = BIA_EMIT_OPEN;
	    bip->nbi_tag = tag_id;
	    bip->nbi_prefix = pin_compile_lre_prefix(rb, child);

	    /*
	     * Capture attributes from the literal element, after its
	     * namespace declarations.  Static-only attributes go in
	     * nbi_select (existing path).  If any attribute has an AVT
	     * ({expr}), the full attribute set is stored in nbi_text for
	     * runtime expansion; nbi_select is left null in that case so
	     * the executor uses nbi_text instead.
	     */
	    {
		xo_buffer_t abuf, avtbuf;
		xo_buf_init(&abuf);
		xo_buf_init(&avtbuf);
		bool has_avt = false;

		pin_compile_lre_ns(rb, child, &abuf);
		if (!xo_buf_is_empty(&abuf))
		    xo_buf_append_buf(&avtbuf, &abuf);

		for (xmlAttrPtr ap = child->properties; ap; ap = ap->next) {
		    if (pin_is_xsl_attrib(ap))
			continue;

		    const char *aname = nus_namepool_string(rb->prb_workspace,
				pin_compile_attrib_name(rb, ap));
		    const char *aval = (ap->children && ap->children->content)
				       ? (const char *) ap->children->content : "";

		    if (!strchr(aval, '{')) {
			/* Pure-static attributes go in both buffers */
			nus_output_append_attrib(&avtbuf, aname, aval);
			nus_output_append_attrib(&abuf, aname, aval);
			continue;
		    }

		    has_avt = true;
		    xo_buffer_t vbuf;
		    xo_buf_init(&vbuf);
		    nus_srcloc_t loc = pin_src_attrp(rb, child, ap);
		    (void) pin_compile_body_avt(rb, child, &loc, aval, &vbuf);
		    nus_output_append_attrib(&avtbuf, aname,
					     xo_buf_data(&vbuf, 0));
		    xo_buf_cleanup(&vbuf);
		}

		if (has_avt && !xo_buf_is_empty(&avtbuf)) {
		    xo_buf_force_nul(&avtbuf);
		    bip->nbi_text = nus_namepool_atom(rb->prb_workspace,
						     xo_buf_data(&avtbuf, 0), TRUE);
		} else if (!xo_buf_is_empty(&abuf)) {
		    xo_buf_force_nul(&abuf);
		    bip->nbi_select = nus_namepool_atom(rb->prb_workspace,
						       xo_buf_data(&abuf, 0), TRUE);
		}
		xo_buf_cleanup(&abuf);
		xo_buf_cleanup(&avtbuf);
	    }
	}
	pin_compile_body_r(child, rb, nextp);
	{
	    nus_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
	    if (bip == NULL)
		return;
	    bip->nbi_type = BIA_EMIT_CLOSE;
	    bip->nbi_tag = tag_id;
	}
    }
}

/*
 * Compile the template body rooted at body_node into a body instruction
 * list stored in the rulebook.  Returns the id of the first instruction,
 * or the null id for an empty body.
 */
static nus_body_instr_id_t
pin_compile_body (xmlNodePtr body_node, pin_rulebook_t *rb)
{
    nus_body_instr_id_t head = nus_body_instr_id_null_atom();
    nus_body_instr_id_t *nextp = &head;
    pin_compile_body_r(body_node, rb, &nextp);
    return head;
}

/*
 * Return true if node's body holds an xsl:call-template or an
 * xsl:apply-imports outside any xsl:for-each.  Either needs the whole
 * context element, so the template must buffer and run as ops at the
 * element's close.
 */
static bool
pin_has_toplevel_call (xmlNodePtr node)
{
    for (xmlNodePtr child = node->children; child; child = child->next) {
	if (child->type != XML_ELEMENT_NODE)
	    continue;
	if (pin_is_xsl(child, "for-each"))
	    continue;
	if (pin_is_xsl(child, "call-template")
		|| pin_is_xsl(child, "apply-imports"))
	    return true;
	if (pin_has_toplevel_call(child))
	    return true;
    }

    return false;
}

/*
 * Count the instructions in node's body that read the context
 * element's children: xsl:for-each and xsl:apply-templates, outside
 * any for-each (a nested one runs per item of its outer loop).  One
 * reader can stream; two or more need the whole element, so the
 * template buffers and runs as ops at the element's close.
 */
static int
pin_count_readers (xmlNodePtr node)
{
    int count = 0;

    for (xmlNodePtr child = node->children; child; child = child->next) {
	if (child->type != XML_ELEMENT_NODE)
	    continue;
	if (pin_is_xsl(child, "for-each")
	        || pin_is_xsl(child, "apply-templates"))
	    count += 1;
	else
	    count += pin_count_readers(child);
    }

    return count;
}

/*
 * A check of one expression, given its text and length, for the
 * pin_*_ok scans.
 */
typedef bool (*pin_expr_check_func_t)(pin_rulebook_t *, const char *,
				      size_t);

/*
 * Return the record for the len bytes at s, or NULL if there's no
 * memory.
 */
static pin_xexpr_t *
pin_xexpr_get_len (pin_rulebook_t *rb, const char *s, size_t len)
{
    char *text = pin_strndup(s, len);
    if (text == NULL)
	return NULL;

    pin_xexpr_t *xexp = pin_xexpr_get(rb, text);
    xo_free(text);
    return xexp;
}

/*
 * Return true if the XPath expression s (len bytes) reads nothing but
 * attributes of the context node, variables and literals: no child
 * paths, ".", or functions that could read one.  Used for the parts
 * of a template body outside a streaming for-each, where the context
 * element's children are not retained.
 */
static bool
pin_expr_attrs_only (pin_rulebook_t *rb, const char *s, size_t len)
{
    pin_xexpr_t *xexp = pin_xexpr_get_len(rb, s, len);

    return (xexp && xexp->px_root >= 0
	    && !(xexp->px_flags & (PXF_STEPS | PXF_CALLS | PXF_QVAR)));
}

/*
 * Return true if the expressions in node's AVT attribute values (the
 * "{...}" parts) all satisfy check.  A "{{" is a literal brace.
 */
static bool
pin_avts_ok (pin_rulebook_t *rb, xmlNodePtr node, pin_expr_check_func_t check)
{
    for (xmlAttrPtr attr = node->properties; attr; attr = attr->next) {
	xmlChar *val = xmlNodeGetContent(xmlAttrAsNode(attr));
	if (val == NULL)
	    continue;

	bool ok = true;
	for (const char *cp = (const char *) val; ok && *cp; cp++) {
	    if (*cp != '{')
		continue;
	    if (cp[1] == '{') {
		cp += 1;
		continue;
	    }
	    const char *ep = strchr(cp, '}');
	    if (ep == NULL)
		break;
	    ok = check(rb, cp + 1, (size_t) (ep - cp - 1));
	    cp = ep;
	}
	xmlFree(val);
	if (!ok)
	    return false;
    }

    return true;
}

/*
 * Return true if node's expression attributes (select, test) and AVTs
 * all satisfy check.  For xsl:* elements other than xsl:element and
 * xsl:attribute, only select and test hold expressions; the rest are
 * plain names (mode, name, ...).
 */
static bool
pin_node_exprs_ok (pin_rulebook_t *rb, xmlNodePtr node,
		   pin_expr_check_func_t check)
{
    if (pin_is_xsl(node, NULL)) {
	static const char *expr_attrs[] = { "select", "test", NULL };
	for (int a = 0; expr_attrs[a]; a++) {
	    xmlChar *val = xmlGetProp(node, (const xmlChar *) expr_attrs[a]);
	    if (val == NULL)
		continue;
	    bool ok = check(rb, (const char *) val,
			    strlen((const char *) val));
	    xmlFree(val);
	    if (!ok)
		return false;
	}
	if (!pin_is_xsl(node, "element") && !pin_is_xsl(node, "attribute"))
	    return true;
    }

    return pin_avts_ok(rb, node, check);
}

/*
 * Return true if the XPath expression s (len bytes) can run against one
 * streamed for-each item: nothing that looks outside the item's own
 * subtree (parents, siblings, the document, keys) or needs the whole
 * node-set (last()).
 */
static bool
pin_expr_item_only (pin_rulebook_t *rb, const char *s, size_t len)
{
    pin_xexpr_t *xexp = pin_xexpr_get_len(rb, s, len);

    return (xexp && xexp->px_root >= 0
	    && !(xexp->px_flags & (PXF_LAST | PXF_DOCUMENT | PXF_ABSOLUTE)));
}

/*
 * Return the xsl:template named 'name' in doc's stylesheet, or NULL
 * if it isn't there (it may be in an imported file).
 */
static xmlNodePtr
pin_find_named_template (xmlDocPtr doc, const xmlChar *name)
{
    xmlNodePtr root = doc ? xmlDocGetRootElement(doc) : NULL;
    if (root == NULL || name == NULL)
	return NULL;

    for (xmlNodePtr np = root->children; np; np = np->next) {
	if (np->type != XML_ELEMENT_NODE || !pin_is_xsl(np, "template"))
	    continue;

	xmlChar *tname = xmlGetProp(np, (const xmlChar *) "name");
	bool found = (tname && xmlStrEqual(tname, name));
	if (tname)
	    xmlFree(tname);
	if (found)
	    return np;
    }

    return NULL;
}

/* Named templates already scanned by pin_subtree_item_only() */
#define PIN_SCAN_CALLS_MAX 32

typedef struct pin_scan_calls_s {
    xmlNodePtr psc_tmpl[PIN_SCAN_CALLS_MAX];
    int psc_count;
} pin_scan_calls_t;

static bool
pin_subtree_item_only_r (pin_rulebook_t *rb, xmlNodePtr node, bool top,
			 pin_scan_calls_t *pscp);

/*
 * A call-template keeps the item as its context, so the callee is
 * held to the loop body's rules.  One that can't be found, or a call
 * graph past PIN_SCAN_CALLS_MAX templates, disqualifies the loop.
 */
static bool
pin_call_item_only (pin_rulebook_t *rb, xmlNodePtr call,
		    pin_scan_calls_t *pscp)
{
    xmlChar *tname = xmlGetProp(call, (const xmlChar *) "name");
    xmlNodePtr tmpl = pin_find_named_template(call->doc, tname);
    if (tname)
	xmlFree(tname);
    if (tmpl == NULL)
	return false;

    for (int i = 0; i < pscp->psc_count; i++)
	if (pscp->psc_tmpl[i] == tmpl)
	    return true;	/* Recursion: already being scanned */

    if (pscp->psc_count >= PIN_SCAN_CALLS_MAX)
	return false;
    pscp->psc_tmpl[pscp->psc_count] = tmpl;
    pscp->psc_count += 1;

    return pin_subtree_item_only_r(rb, tmpl, false, pscp);
}

/*
 * Return true if xsl:number "node" can run against one streamed
 * for-each item: it has a value= that can.  Without one, it counts
 * nodes outside the item.
 */
static bool
pin_number_value_ok (pin_rulebook_t *rb, xmlNodePtr node)
{
    xmlChar *val = xmlGetProp(node, (const xmlChar *) "value");
    if (val == NULL)
	return false;

    bool ok = pin_expr_item_only(rb, (const char *) val,
				 strlen((const char *) val));
    xmlFree(val);
    return ok;
}

/*
 * Return true if every node in node's subtree can run against one
 * streamed for-each item: see pin_expr_item_only().  apply-templates
 * or apply-imports, whose templates may look anywhere, or xsl:number
 * without a value (which counts other nodes) needs more than the item,
 * so it disqualifies the loop, as does a sort of the streamed items
 * themselves.  A nested
 * for-each or a call is fine; where their paths go is checked by
 * their reach, once compiled.
 */
static bool
pin_subtree_item_only_r (pin_rulebook_t *rb, xmlNodePtr node, bool top,
			 pin_scan_calls_t *pscp)
{
    for (xmlNodePtr child = node->children; child; child = child->next) {
	if (child->type != XML_ELEMENT_NODE)
	    continue;
	if (pin_is_xsl(child, "apply-templates")
		|| pin_is_xsl(child, "apply-imports")
		|| (top && pin_is_xsl(child, "sort")))
	    return false;
	if (pin_is_xsl(child, "number") && !pin_number_value_ok(rb, child))
	    return false;
	if (pin_is_xsl(child, "call-template")
		&& !pin_call_item_only(rb, child, pscp))
	    return false;
	if (!pin_node_exprs_ok(rb, child, pin_expr_item_only))
	    return false;
	if (!pin_subtree_item_only_r(rb, child, false, pscp))
	    return false;
    }

    return true;
}

static bool
pin_subtree_item_only (pin_rulebook_t *rb, xmlNodePtr node)
{
    pin_scan_calls_t calls = { .psc_count = 0 };

    return pin_subtree_item_only_r(rb, node, true, &calls);
}

/*
 * Return true if s (len bytes) is exactly "@name" or "$name": the AVT
 * forms BIA_ and PIN_OP_PUSH_AVT expand by name, with no XPath
 * program.
 */
static bool
pin_expr_attr_or_var (pin_rulebook_t *rb, const char *s, size_t len)
{
    pin_xexpr_t *xexp = pin_xexpr_get_len(rb, s, len);
    pin_pxk_t kind = pin_xexpr_kind(xexp);

    return (kind == PXK_ATTR
	    || (kind == PXK_VAR && !(xexp->px_flags & PXF_QVAR)));
}

/* Return true if node has disable-output-escaping="yes" */
static bool
pin_value_of_doe (xmlNodePtr node)
{
    xmlChar *doe = xmlGetProp(node,
			      (const xmlChar *) "disable-output-escaping");
    bool yes = (doe && xmlStrcmp(doe, (const xmlChar *) "yes") == 0);

    if (doe)
	xmlFree(doe);
    return yes;
}

/*
 * Return true if the AVT expression s (len bytes) reads nothing but
 * the context node's attributes, variables (and paths from them) and
 * literals, through string functions.  BIA_ runs one against the
 * matched element's attributes alone (see pin_compile_body_avt()).
 */
static bool
pin_expr_body_avt (pin_rulebook_t *rb, const char *s, size_t len)
{
    pin_xexpr_t *xexp = pin_xexpr_get_len(rb, s, len);

    return (xexp && xexp->px_root >= 0
	    && !(xexp->px_flags & (PXF_LSTEPS | PXF_CALLS | PXF_QVAR)));
}

/*
 * Return the "}" that ends the AVT expression starting at cp (just
 * past its "{"), or NULL if there is none.  A brace inside a quoted
 * string doesn't end the expression.
 */
static const char *
pin_avt_expr_end (const char *cp)
{
    char inq = '\0';

    for ( ; *cp; cp++) {
	if (inq) {
	    if (*cp == inq)
		inq = '\0';
	} else if (*cp == '\'' || *cp == '"') {
	    inq = *cp;
	} else if (*cp == '}') {
	    return cp;
	}
    }

    return NULL;
}

static uint32_t
pin_compile_ns_count (xmlNodePtr node);

static void
pin_compile_ns_fill (pin_rulebook_t *rb, xmlNodePtr node,
		     nus_ns_map_t *ns_map, uint32_t ns_count);

/*
 * Append the AVT "avt", from "node" at "locp", to "out" for
 * pin_body_avt_expand(), making each "{expr}" other than a plain
 * "{@name}" or "{$name}" into "{#N}", where N is the index of its
 * eval program, compiled here with node's namespace bindings.  The
 * body runs it against a copy of the matched element's attributes.
 * Returns 0, or -1 if an expression won't compile (reported).
 */
static int
pin_compile_body_avt (pin_rulebook_t *rb, xmlNodePtr node,
		      const nus_srcloc_t *locp, const char *avt, xo_buffer_t *out)
{
    xo_filter_t *xfp = pin_rulebook_get_eval_filter(rb);
    uint32_t ns_count = pin_compile_ns_count(node);
    nus_ns_map_t ns_map[ns_count ?: 1];
    int rc = 0;

    pin_compile_ns_fill(rb, node, ns_map, ns_count);

    for (const char *cp = avt; *cp; ) {
	if ((cp[0] == '{' || cp[0] == '}') && cp[1] == cp[0]) {
	    xo_buf_append(out, cp, 2);
	    cp += 2;
	    continue;
	}

	const char *ep = (cp[0] == '{') ? pin_avt_expr_end(cp + 1) : NULL;
	if (ep == NULL) {
	    xo_buf_append(out, cp, 1);
	    cp += 1;
	    continue;
	}

	size_t elen = (size_t) (ep - (cp + 1));
	if (elen == 0 || pin_expr_attr_or_var(rb, cp + 1, elen)) {
	    xo_buf_append(out, cp, (ssize_t) (elen + 2));
	    cp = ep + 1;
	    continue;
	}

	char *expr = pin_strndup(cp + 1, elen);
	pin_xexpr_t *xexp = expr ? pin_xexpr_get(rb, expr) : NULL;
	cp = ep + 1;

	xo_eval_prog_t *prog = NULL;
	if (xfp && xexp && xexp->px_root >= 0) {
	    struct xo_xparse_data_s *xdp = xo_filter_xparse_data(NULL, xfp);
	    xo_filter_data_t *dp = xo_filter_get_data_ptr(xfp);
	    xo_filter_data_ops_t *ops = xo_filter_get_data_ops(xfp);

	    pin_filter_set_compile_ns(xfp, ns_map, ns_count);
	    pin_filter_clear_compile_error();
	    prog = xo_eval_compile(xdp, xexp->px_root, dp, ops);
	}

	uint32_t idx = prog
	    ? pin_rulebook_eval_prog_add(rb, prog, ns_map, ns_count)
	    : UINT32_MAX;
	if (idx == UINT32_MAX) {
	    if (prog)
		xo_eval_prog_destroy(prog);
	    const char *why = pin_filter_last_compile_error();
	    pin_error(rb, node, "unable to compile attribute value template "
		      "expression \"%s\"%s%s", expr ? expr : "",
		      why ? ": " : "", why ? why : "");
	    xo_free(expr);
	    rc = -1;
	    continue;
	}

	pin_eval_set_src(rb, idx, locp, expr);
	xo_free(expr);

	char nbuf[16];
	int nlen = snprintf(nbuf, sizeof(nbuf), "{#%u}", idx);
	xo_buf_append(out, nbuf, nlen);
    }

    xo_buf_force_nul(out);
    return rc;
}

/*
 * Return true if every node in node's subtree, skipping the subtree of
 * skip, is one BIA_ runs without the context element's children, which
 * a streaming for-each doesn't retain: literal elements and text,
 * xsl:text, xsl:value-of, xsl:if/choose on attributes, and the output
 * instructions around them.  AVTs and value-of selects must pass
 * pin_expr_body_avt().  Anything else (xsl:variable, copy-of, child
 * paths, disable-output-escaping, which BIA_ text doesn't carry)
 * returns false, and the template keeps buffering.
 */
static bool
pin_subtree_attrs_only (pin_rulebook_t *rb, xmlNodePtr node, xmlNodePtr skip)
{
    for (xmlNodePtr child = node->children; child; child = child->next) {
	if (child->type != XML_ELEMENT_NODE || child == skip)
	    continue;

	if (!pin_is_xsl(child, NULL)) {
	    if (pin_is_extension_element(child)
		    || !pin_avts_ok(rb, child, pin_expr_body_avt))
		return false;

	} else if (pin_value_of_doe(child)) {
	    return false;

	} else if (pin_is_xsl(child, "value-of")) {
	    /* "@name" or a literal, or any expression an AVT may hold */
	    xmlChar *sel = xmlGetProp(child, (const xmlChar *) "select");
	    pin_xexpr_t *xexp = pin_xexpr_get(rb, sel ? (const char *) sel : "");
	    pin_pxk_t kind = pin_xexpr_kind(xexp);
	    bool ok = (kind == PXK_ATTR || kind == PXK_LITERAL);
	    if (!ok && sel)
		ok = pin_expr_body_avt(rb, (const char *) sel,
				       strlen((const char *) sel));
	    if (sel)
		xmlFree(sel);
	    if (!ok)
		return false;

	} else if (pin_is_xsl(child, "if") || pin_is_xsl(child, "when")) {
	    /* BIA_IF's filter can't read variables */
	    xmlChar *test = xmlGetProp(child, (const xmlChar *) "test");
	    pin_xexpr_t *xexp = test
		? pin_xexpr_get(rb, (const char *) test) : NULL;
	    bool var = (xexp && (xexp->px_flags & PXF_VARS));
	    if (test)
		xmlFree(test);
	    if (var || !pin_node_exprs_ok(rb, child, pin_expr_attrs_only))
		return false;

	} else if (pin_is_xsl(child, "element")
		   || pin_is_xsl(child, "attribute")) {
	    if (!pin_avts_ok(rb, child, pin_expr_body_avt))
		return false;

	} else if (!pin_is_xsl(child, "text")
		   && !pin_is_xsl(child, "choose")
		   && !pin_is_xsl(child, "otherwise")
		   && !pin_is_xsl(child, "comment")
		   && !pin_is_xsl(child, "message")) {
	    return false;
	}

	if (!pin_subtree_attrs_only(rb, child, skip))
	    return false;
    }

    return true;
}

/*
 * Return the xsl:for-each node at depth >= 1 in node's subtree, outside
 * any other for-each, or NULL.  Used once pin_count_readers() has said
 * there's exactly one reader.
 */
static xmlNodePtr
pin_find_reader (xmlNodePtr node)
{
    for (xmlNodePtr child = node->children; child; child = child->next) {
	if (child->type != XML_ELEMENT_NODE)
	    continue;
	if (pin_is_xsl(child, "for-each"))
	    return child;
	if (pin_is_xsl(child, "apply-templates"))
	    continue;
	xmlNodePtr found = pin_find_reader(child);
	if (found)
	    return found;
    }

    return NULL;
}

/* Alternatives looked at in a match pattern */
#define PIN_XEXPR_ALTS_MAX 64

/*
 * Return true if any "|" alternative of the pattern xexp is an
 * absolute path, or if there are too many to look at.
 */
static bool
pin_xexpr_anchored (pin_rulebook_t *rb, const pin_xexpr_t *xexp)
{
    xo_filter_t *xfp = pin_rulebook_get_eval_filter(rb);
    struct xo_xparse_data_s *xdp = xo_filter_xparse_data(NULL, xfp);
    ssize_t alts[PIN_XEXPR_ALTS_MAX];
    ssize_t count = xo_eval_union_alts(xdp, xexp->px_root, alts,
                                       PIN_XEXPR_ALTS_MAX);

    if (count <= 0 || count > PIN_XEXPR_ALTS_MAX)
        return true;

    for (ssize_t i = 0; i < count; i++) {
        xo_eval_step_t steps[PIN_XEXPR_STEPS_MAX];
        int abs = FALSE;

        (void) xo_eval_path_steps(xdp, alts[i], steps, PIN_XEXPR_STEPS_MAX,
                                  &abs);
        if (abs)
            return true;
    }

    return false;
}

/*
 * R5 "stream where we can": if the match template tmpl's only reader
 * of the context element's children is an unsorted xsl:for-each over
 * a path of child steps, return that for-each.  It can then run as
 * each selected element arrives (PBMODE_FOR_EACH_STREAM), keeping one
 * item at a time rather than the whole element.  This needs:
 *
 *   - no top-level call-template and exactly one reader;
 *   - select is a path of child steps, each a name, "*:name" or "*"
 *     (PXF_CHILD_STEPS), with no xsl:sort;
 *   - the loop body, and any template it calls, looks only inside the
 *     item (no absolute paths, last(), or apply-templates), which the
 *     rule's compile confirms from the body's reach;
 *   - the rest of the template reads only the context element's
 *     attributes, since its children are not retained.
 *
 * Return NULL otherwise (the template buffers, as before).
 */
static xmlNodePtr
pin_template_stream_foreach (pin_rulebook_t *rb, xmlNodePtr tmpl)
{
    if (tmpl == NULL || !pin_is_xsl(tmpl, "template"))
	return NULL;

    xmlChar *match = xmlGetProp(tmpl, (const xmlChar *) "match");
    if (match == NULL)
	return NULL;
    /*
     * "/" and "/name" are root rules (prb_root_rule), whose context
     * isn't handled by the streaming path; a union or path could match
     * anywhere, which is fine, but keep anything anchored out.
     */
    pin_xexpr_t *xexp = pin_xexpr_get(rb, (const char *) match);
    xmlFree(match);
    if (xexp == NULL || xexp->px_root < 0 || pin_xexpr_anchored(rb, xexp))
	return NULL;

    if (pin_has_toplevel_call(tmpl) || pin_count_readers(tmpl) != 1)
	return NULL;

    xmlNodePtr fe = pin_find_reader(tmpl);
    if (fe == NULL)
	return NULL;

    xmlChar *sel = xmlGetProp(fe, (const xmlChar *) "select");
    if (sel == NULL)
	return NULL;
    xexp = pin_xexpr_get(rb, (const char *) sel);
    xmlFree(sel);
    if (xexp == NULL || !(xexp->px_flags & PXF_CHILD_STEPS))
	return NULL;

    char path[PIN_STREAM_SELECT_MAX];
    if (!pin_stream_select_text(rb, xexp, path, sizeof(path)))
	return NULL;

    if (!pin_subtree_item_only(rb, fe))
	return NULL;
    if (!pin_subtree_attrs_only(rb, tmpl, fe))
	return NULL;

    return fe;
}

/*
 * Return the xsl:apply-templates in node's body, outside any for-each,
 * or NULL.
 */
static xmlNodePtr
pin_find_apply (xmlNodePtr node)
{
    for (xmlNodePtr child = node->children; child; child = child->next) {
	if (child->type != XML_ELEMENT_NODE || pin_is_xsl(child, "for-each"))
	    continue;
	if (pin_is_xsl(child, "apply-templates"))
	    return child;

	xmlNodePtr found = pin_find_apply(child);
	if (found)
	    return found;
    }

    return NULL;
}

/*
 * A7 "stream where we can": if the match template tmpl's only reader
 * of the context element's children is a plain xsl:apply-templates,
 * return it.  The children can then be dispatched as they arrive
 * (BIA_APPLY), with the rest of the template run by BIA_ around them.
 * This needs:
 *
 *   - the default mode, no top-level call-template, and one reader;
 *   - an apply-templates with no select, mode, sort or with-param;
 *   - the rest of the template reads only the context element's
 *     attributes (pin_subtree_attrs_only);
 *   - a pattern that is "/", "/name", or not anchored.
 *
 * Whether the live dispatch gives what apply-templates gives depends
 * on the whole stylesheet, so pin_compile() makes the final call
 * (prb_apply_stream).  Return NULL if the template can't stream.
 */
static xmlNodePtr
pin_template_stream_apply (pin_rulebook_t *rb, xmlNodePtr tmpl,
			   pin_xexpr_t *xexp, int root_depth)
{
    if (xmlHasProp(tmpl, (const xmlChar *) "mode"))
	return NULL;
    if (root_depth < 0 && pin_xexpr_anchored(rb, xexp))
	return NULL;
    if (pin_has_toplevel_call(tmpl) || pin_count_readers(tmpl) != 1)
	return NULL;

    xmlNodePtr apply = pin_find_apply(tmpl);
    if (apply == NULL)
	return NULL;
    if (xmlHasProp(apply, (const xmlChar *) "select")
	    || xmlHasProp(apply, (const xmlChar *) "mode"))
	return NULL;

    for (xmlNodePtr child = apply->children; child; child = child->next) {
	if (child->type == XML_ELEMENT_NODE)
	    return NULL;		/* xsl:sort or xsl:with-param */
    }

    if (!pin_subtree_attrs_only(rb, tmpl, apply))
	return NULL;

    return apply;
}

/*
 * If "xesp" is a child step with no predicate ("node()", "*", "name"
 * or "*:name"), return its node test (XO_NTEST_*) and, for a name,
 * the step as pin_body_stream_step takes it ("name", "*:name") in
 * "buf".  Return 0 otherwise.
 */
static int
pin_child_step_text (const xo_eval_step_t *xesp, char *buf, size_t size)
{
    if (xesp->xes_axis != XO_AXIS_CHILD || xesp->xes_prefix
	    || xesp->xes_pred_count || (xesp->xes_flags & XESF_DESCENDANT))
	return 0;

    int len = 0;
    switch (xesp->xes_ntest) {
    case XO_NTEST_NODE:
	return XO_NTEST_NODE;
    case XO_NTEST_STAR:
	len = snprintf(buf, size, "*");
	break;
    case XO_NTEST_NAME:
	if (xesp->xes_name == NULL || strchr(xesp->xes_name, ':'))
	    return 0;
	len = snprintf(buf, size, "%s", xesp->xes_name);
	break;
    case XO_NTEST_NAME_ANY_NS:
	if (xesp->xes_name == NULL)
	    return 0;
	len = snprintf(buf, size, "*:%s", xesp->xes_name);
	break;
    default:
	return 0;
    }

    if (len <= 0 || len >= (int) size)
	return 0;

    return xesp->xes_ntest;
}

/*
 * Get the steps of xexp's path into "steps", returning their count,
 * or 0 if it isn't a relative path.
 */
static ssize_t
pin_xexpr_steps (pin_rulebook_t *rb, const pin_xexpr_t *xexp,
		 xo_eval_step_t *steps)
{
    if (xexp == NULL || xexp->px_root < 0)
	return 0;

    xo_filter_t *xfp = pin_rulebook_get_eval_filter(rb);
    struct xo_xparse_data_s *xdp = xo_filter_xparse_data(NULL, xfp);
    int abs = FALSE;
    ssize_t count = xo_eval_path_steps(xdp, xexp->px_root, steps,
				       PIN_XEXPR_STEPS_MAX, &abs);

    if (count <= 0 || count > PIN_XEXPR_STEPS_MAX || abs)
	return 0;
    return count;
}

/*
 * If the select of an xsl:copy-of is one child step with no predicate,
 * return its node test and step text, as pin_child_step_text() does.
 * Return 0 otherwise.
 */
static int
pin_copy_child_step (pin_rulebook_t *rb, const pin_xexpr_t *xexp,
		     char *buf, size_t size)
{
    xo_eval_step_t steps[PIN_XEXPR_STEPS_MAX];

    if (pin_xexpr_steps(rb, xexp, steps) != 1)
	return 0;
    return pin_child_step_text(&steps[0], buf, size);
}

/*
 * Write the select of a streaming for-each (PXF_CHILD_STEPS) into
 * "buf" as pin_body_stream_step takes it: its steps joined by "/",
 * each "name", "*" or "*:name", whatever the select's own spelling
 * ("child::a", " a").  Returns false if it doesn't fit.
 */
static bool
pin_stream_select_text (pin_rulebook_t *rb, const pin_xexpr_t *xexp,
			char *buf, size_t size)
{
    xo_eval_step_t steps[PIN_XEXPR_STEPS_MAX];
    ssize_t count = pin_xexpr_steps(rb, xexp, steps);
    size_t len = 0;

    if (count == 0)
	return false;

    for (ssize_t i = 0; i < count; i++) {
	if (i > 0) {
	    if (len + 1 >= size)
		return false;
	    buf[len] = '/';
	    len += 1;
	}

	int ntest = pin_child_step_text(&steps[i], buf + len, size - len);
	if (ntest == 0 || ntest == XO_NTEST_NODE)
	    return false;
	len += strlen(buf + len);
    }

    return true;
}

/*
 * Return true if "node", an xsl:copy-of or xsl:value-of, reads its
 * context element in a way that can stream: a value-of or copy-of
 * of ".", or a copy-of of one child step (pin_copy_child_step).  A
 * value-of with disable-output-escaping="yes" doesn't.
 */
static bool
pin_self_reader_ok (pin_rulebook_t *rb, xmlNodePtr node)
{
    xmlChar *sel = xmlGetProp(node, (const xmlChar *) "select");
    if (sel == NULL)
	return false;

    pin_xexpr_t *xexp = pin_xexpr_get(rb, (const char *) sel);
    xmlFree(sel);
    if (xexp == NULL)
	return false;

    if (pin_is_xsl(node, "value-of"))
	return (!pin_value_of_doe(node) && pin_xexpr_kind(xexp) == PXK_SELF);

    char buf[256];
    return (pin_xexpr_kind(xexp) == PXK_SELF
	    || pin_copy_child_step(rb, xexp, buf, sizeof(buf)) != 0);
}

/*
 * Return the first xsl:copy-of or xsl:value-of in node's body that
 * pin_self_reader_ok() takes, reached only through literal elements,
 * xsl:element, xsl:if, xsl:choose, xsl:when and xsl:otherwise, or
 * NULL.  pin_subtree_attrs_only() then rejects any other reader.
 */
static xmlNodePtr
pin_find_self_reader (pin_rulebook_t *rb, xmlNodePtr node)
{
    for (xmlNodePtr child = node->children; child; child = child->next) {
	if (child->type != XML_ELEMENT_NODE)
	    continue;

	if (pin_is_xsl(child, "copy-of") || pin_is_xsl(child, "value-of")) {
	    if (pin_self_reader_ok(rb, child))
		return child;
	    continue;
	}

	if (pin_is_xsl(child, NULL)) {
	    if (!pin_is_xsl(child, "element") && !pin_is_xsl(child, "if")
		    && !pin_is_xsl(child, "choose")
		    && !pin_is_xsl(child, "when")
		    && !pin_is_xsl(child, "otherwise"))
		continue;
	} else if (pin_is_extension_element(child))
	    continue;

	xmlNodePtr found = pin_find_self_reader(rb, child);
	if (found)
	    return found;
    }

    return NULL;
}

/*
 * P3 "stream where we can": if the match template tmpl's only reader
 * of the context element's content is an xsl:copy-of or xsl:value-of
 * of "." (or a copy-of of one child step), return it.  The content
 * can then go to the output as it arrives (BIA_COPY_OF,
 * BIA_VALUE_SELF), with the rest of the template run by BIA_ around
 * it.  This needs:
 *
 *   - no for-each or apply-templates, and no top-level call-template;
 *   - a body that doesn't read the element's siblings ("depth" 0);
 *   - the rest of the template reads only the context element's
 *     attributes (pin_subtree_attrs_only);
 *   - a pattern that is "/", "/name", or not anchored.
 *
 * Nothing is dispatched below the reader, so a template mode is fine.
 * pin_compile() makes the final call (prb_self_stream).  Return NULL
 * if the template can't stream.
 */
static xmlNodePtr
pin_template_stream_self (pin_rulebook_t *rb, xmlNodePtr tmpl,
			  pin_xexpr_t *xexp, int root_depth, int depth)
{
    if (depth != 0)
	return NULL;
    if (root_depth < 0 && pin_xexpr_anchored(rb, xexp))
	return NULL;
    if (pin_has_toplevel_call(tmpl) || pin_count_readers(tmpl) != 0)
	return NULL;

    xmlNodePtr reader = pin_find_self_reader(rb, tmpl);
    if (reader == NULL)
	return NULL;

    if (!pin_subtree_attrs_only(rb, tmpl, reader))
	return NULL;

    return reader;
}

/*
 * A keep-set as a trial compile builds it: the descendants of a
 * streamed item that its body reads (see pin_keep_t).  Node 0 is the
 * item.  Names are copies, so a cursor can point at them while the
 * node array grows.
 *
 * A builder also gathers a misc set: the comments and PIs read, in
 * pkn_misc.  A template's op compile has a builder for that alone
 * (pkb_misc_only), rooted at its context node.  What its
 * apply-templates and call-template read is known only once every
 * template has compiled, so those are noted as grafts, and
 * pin_compile_misc adds them.  pkb_vars says where each variable's
 * nodes are, so a read through one lands at their node.
 */
typedef struct pin_keep_bnode_s {
    char *pkn_name;
    uint32_t pkn_parent;
    uint32_t pkn_child;		/* First child, or 0 */
    uint32_t pkn_next;		/* Next sibling, or 0 */
    uint8_t pkn_level;		/* Levels below the item */
    uint8_t pkn_all;		/* Whole subtree */
    uint8_t pkn_misc;		/* PIN_KMISC_* */
} pin_keep_bnode_t;

/*
 * Where a select's nodes lie, in a builder.  A global's nodes lie in
 * the late globals' input set, not in the builder, so a misc read
 * there is noted by the global's name (see pin_misc_global_read).
 */
typedef struct pin_mplace_s {
    uint8_t pmp_how;		/* PIN_MPLACE_* */
    uint32_t pmp_idx;		/* EXACT or BELOW: the builder node */
    nus_name_id_t pmp_global;	/* GLOBAL: the variable's name */
} pin_mplace_t;

#define PIN_MPLACE_NONE		0 /* Not input nodes, or none */
#define PIN_MPLACE_EXACT	1 /* At node pmp_idx */
#define PIN_MPLACE_BELOW	2 /* At or below node pmp_idx */
#define PIN_MPLACE_FAR		3 /* Anywhere */
#define PIN_MPLACE_GLOBAL	4 /* In global pmp_global's value */

/* A variable whose nodes lie at pmv_place */
typedef struct pin_misc_var_s {
    char *pmv_name;		/* Name, without the "$" */
    pin_mplace_t pmv_place;
} pin_misc_var_t;

/*
 * An apply-templates or call-template, whose templates' misc reads
 * are taken at the place of its nodes or its context
 */
typedef struct pin_misc_graft_s {
    uint8_t pmg_type;		/* PIN_GRAFT_* */
    pin_mplace_t pmg_place;
    nus_name_id_t pmg_name;	/* APPLY: the mode; CALL: the template */
} pin_misc_graft_t;

#define PIN_GRAFT_APPLY	1	/* apply-templates or apply-imports */
#define PIN_GRAFT_CALL	2	/* call-template */
#define PIN_GRAFT_ANY	3	/* apply-imports in a named template: any mode */

typedef struct pin_keep_build_s {
    pin_keep_bnode_t *pkb_nodes;
    uint32_t pkb_count;
    uint32_t pkb_size;
    bool pkb_failed;		/* Out of memory: keep everything */
    bool pkb_misc_only;		/* Only the misc set is used, so no
				   node is kept whole */
    bool pkb_far;		/* Reads misc that may lie anywhere */
    bool pkb_star;		/* A "*" step is a node named "*" */
    bool pkb_first_mixed;	/* First-only globals use more than one
				   path (pin_late_first_path) */
    char *pkb_first_path;	/* The first-only globals' path */
    int pkb_first_steps;	/* Its number of steps */
    pin_misc_var_t *pkb_vars;
    uint32_t pkb_vars_count;
    uint32_t pkb_vars_max;
    pin_misc_graft_t *pkb_grafts;
    uint32_t pkb_grafts_count;
    uint32_t pkb_grafts_max;
} pin_keep_build_t;

static void
pin_keep_build_init (pin_keep_build_t *kbp)
{
    bzero(kbp, sizeof(*kbp));
    kbp->pkb_nodes = pin_calloc(1, sizeof(*kbp->pkb_nodes));
    if (kbp->pkb_nodes == NULL) {
	kbp->pkb_failed = true;
	return;
    }
    kbp->pkb_count = 1;
    kbp->pkb_size = 1;
}

static void
pin_keep_build_clean (pin_keep_build_t *kbp)
{
    for (uint32_t i = 0; i < kbp->pkb_count; i++)
	xo_free(kbp->pkb_nodes[i].pkn_name);
    xo_free(kbp->pkb_nodes);
    for (uint32_t i = 0; i < kbp->pkb_vars_count; i++)
	xo_free(kbp->pkb_vars[i].pmv_name);
    xo_free(kbp->pkb_vars);
    xo_free(kbp->pkb_grafts);
    xo_free(kbp->pkb_first_path);
    bzero(kbp, sizeof(*kbp));
}

/* Find or add node 'parent''s child 'name'; returns 0 on failure */
static uint32_t
pin_keep_child (pin_keep_build_t *kbp, uint32_t parent, const char *name)
{
    uint32_t idx;

    for (idx = kbp->pkb_nodes[parent].pkn_child; idx;
	 idx = kbp->pkb_nodes[idx].pkn_next) {
	if (strcmp(kbp->pkb_nodes[idx].pkn_name, name) == 0)
	    return idx;
    }

    if (kbp->pkb_count >= kbp->pkb_size) {
	uint32_t size = kbp->pkb_size * 2;
	pin_keep_bnode_t *nodes = xo_realloc(kbp->pkb_nodes,
					  size * sizeof(*nodes));
	if (nodes == NULL)
	    return 0;
	kbp->pkb_nodes = nodes;
	kbp->pkb_size = size;
    }

    char *copy = pin_strdup(name);
    if (copy == NULL)
	return 0;

    idx = kbp->pkb_count;
    kbp->pkb_count += 1;

    pin_keep_bnode_t *pknp = &kbp->pkb_nodes[idx];
    bzero(pknp, sizeof(*pknp));
    pknp->pkn_name = copy;
    pknp->pkn_parent = parent;
    pknp->pkn_level = kbp->pkb_nodes[parent].pkn_level + 1;
    pknp->pkn_next = kbp->pkb_nodes[parent].pkn_child;
    kbp->pkb_nodes[parent].pkn_child = idx;

    return idx;
}

/*
 * Note a read of the element at names[0 .. count - 1] below the item,
 * or of its whole subtree if 'all' is set, and return its node.  Below
 * a subtree that's kept whole, that subtree's node is returned.  A
 * prefixed name is matched by namespace, which the keep-set doesn't
 * know, so its parent is kept whole.
 */
static uint32_t
pin_keep_add (pin_keep_build_t *kbp, const char **names, int count, bool all)
{
    if (kbp->pkb_failed)
	return 0;

    uint32_t idx = 0;
    for (int i = 0; i < count; i++) {
	if (kbp->pkb_nodes[idx].pkn_all)
	    return idx;

	if (strchr(names[i], ':')) {
	    all = true;
	    break;
	}

	uint32_t child = pin_keep_child(kbp, idx, names[i]);
	if (child == 0) {
	    kbp->pkb_failed = true;
	    return 0;
	}
	idx = child;
    }

    if (all && !kbp->pkb_misc_only)
	kbp->pkb_nodes[idx].pkn_all = true;

    return idx;
}

/* Fill 'names' with node 'idx''s path from the item; returns its level */
static int
pin_keep_names (pin_keep_build_t *kbp, uint32_t idx, const char **names)
{
    int level = kbp->pkb_nodes[idx].pkn_level;

    for (int i = level; i > 0; i--) {
	names[i - 1] = kbp->pkb_nodes[idx].pkn_name;
	idx = kbp->pkb_nodes[idx].pkn_parent;
    }

    return level;
}

/*
 * Copy builder node 'idx', and below it, into the rulebook's
 * prb_keeps[], returning its index there, or 0 on failure.
 */
static uint32_t
pin_keep_flatten_node (pin_rulebook_t *rb, pin_keep_build_t *kbp,
		       uint32_t idx)
{
    if (rb->prb_keep_count >= rb->prb_keep_size) {
	uint32_t size = rb->prb_keep_size ? rb->prb_keep_size * 2 : 16;
	pin_keep_t *keeps = xo_realloc(rb->prb_keeps, size * sizeof(*keeps));
	if (keeps == NULL)
	    return 0;
	rb->prb_keeps = keeps;
	rb->prb_keep_size = size;
    }

    /* Index 0 isn't a node */
    if (rb->prb_keep_count == 0)
	rb->prb_keep_count = 1;

    uint32_t out = rb->prb_keep_count;
    rb->prb_keep_count += 1;

    pin_keep_bnode_t *pknp = &kbp->pkb_nodes[idx];
    pin_keep_t *pkp = &rb->prb_keeps[out];
    bzero(pkp, sizeof(*pkp));
    pkp->pk_all = pknp->pkn_all;
    if (idx != 0) {
	pkp->pk_name = nus_namepool_atom(rb->prb_workspace, pknp->pkn_name,
					 TRUE);
	pkp->pk_wild = (kbp->pkb_star && strcmp(pknp->pkn_name, "*") == 0);
    }
    if (pknp->pkn_all)
	return out;

    uint32_t prev = 0;
    for (uint32_t child = pknp->pkn_child; child;
	 child = kbp->pkb_nodes[child].pkn_next) {
	uint32_t cidx = pin_keep_flatten_node(rb, kbp, child);
	if (cidx == 0)
	    return 0;

	/* prb_keeps may have moved */
	if (prev)
	    rb->prb_keeps[prev].pk_next = cidx;
	else
	    rb->prb_keeps[out].pk_child = cidx;
	prev = cidx;
    }

    return out;
}

/*
 * Merge node 'src' of builder 'skbp', and below it, into node 'dst'
 * of builder 'dkbp', which may be the same: 'dst' then reads all that
 * either does.  'src' stays where it is.
 */
static void
pin_keep_merge (pin_keep_build_t *dkbp, uint32_t dst,
		pin_keep_build_t *skbp, uint32_t src)
{
    if (skbp->pkb_nodes[src].pkn_all)
	dkbp->pkb_nodes[dst].pkn_all = true;
    dkbp->pkb_nodes[dst].pkn_misc |= skbp->pkb_nodes[src].pkn_misc;

    for (uint32_t child = skbp->pkb_nodes[src].pkn_child; child;
	    child = skbp->pkb_nodes[child].pkn_next) {
	uint32_t into = pin_keep_child(dkbp, dst,
				       skbp->pkb_nodes[child].pkn_name);
	if (into == 0) {
	    dkbp->pkb_failed = true;
	    return;
	}

	pin_keep_merge(dkbp, into, skbp, child);
    }
}

/*
 * Under node 'idx' and below, merge each child named beside a "*"
 * child into the "*" one and drop it from the list, so an element
 * matches one node (pk_wild).  The "*" node reads more than it did,
 * which is safe.
 */
static void
pin_keep_wild_merge (pin_keep_build_t *kbp, uint32_t idx)
{
    uint32_t wild = 0;
    for (uint32_t child = kbp->pkb_nodes[idx].pkn_child; child;
	    child = kbp->pkb_nodes[child].pkn_next) {
	if (strcmp(kbp->pkb_nodes[child].pkn_name, "*") == 0)
	    wild = child;
    }

    if (wild) {
	uint32_t child = kbp->pkb_nodes[idx].pkn_child;
	while (child) {
	    uint32_t next = kbp->pkb_nodes[child].pkn_next;
	    if (child != wild)
		pin_keep_merge(kbp, wild, kbp, child);
	    child = next;
	}

	kbp->pkb_nodes[wild].pkn_next = 0;
	kbp->pkb_nodes[idx].pkn_child = wild;
    }

    for (uint32_t child = kbp->pkb_nodes[idx].pkn_child;
	    child && !kbp->pkb_failed;
	    child = kbp->pkb_nodes[child].pkn_next)
	pin_keep_wild_merge(kbp, child);
}

/*
 * Copy a keep-set into the rulebook, returning the item's node, or
 * PIN_KEEP_ALL if the item is kept whole.
 */
static uint32_t
pin_keep_flatten (pin_rulebook_t *rb, pin_keep_build_t *kbp)
{
    if (kbp->pkb_failed || kbp->pkb_nodes[0].pkn_all)
	return PIN_KEEP_ALL;

    uint32_t idx = pin_keep_flatten_node(rb, kbp, 0);
    return idx ? idx : PIN_KEEP_ALL;
}

/*
 * Note a read of misc at the element at names[0 .. count - 1], with
 * PIN_KMISC_* 'bits', and return its node.  Misc sets don't use
 * pkn_all, so the walk goes on below a node kept whole.  As in
 * pin_keep_add, a prefixed name reads all at its parent.
 */
static uint32_t
pin_misc_add (pin_keep_build_t *kbp, const char **names, int count,
	      uint8_t bits)
{
    if (kbp->pkb_failed)
	return 0;

    uint32_t idx = 0;
    for (int i = 0; i < count; i++) {
	if (kbp->pkb_nodes[idx].pkn_misc & PIN_KMISC_ALL)
	    return idx;

	if (strchr(names[i], ':')) {
	    bits = PIN_KMISC_ALL;
	    break;
	}

	uint32_t child = pin_keep_child(kbp, idx, names[i]);
	if (child == 0) {
	    kbp->pkb_failed = true;
	    return 0;
	}
	idx = child;
    }

    kbp->pkb_nodes[idx].pkn_misc |= bits;
    return idx;
}

/* Note a read of all misc below node 'idx' */
static void
pin_misc_set_all (pin_keep_build_t *kbp, uint32_t idx)
{
    if (!kbp->pkb_failed)
	kbp->pkb_nodes[idx].pkn_misc |= PIN_KMISC_ALL;
}

/* Note a read of all misc where 'place' lies */
static void
pin_misc_place_read (pin_keep_build_t *kbp, pin_mplace_t place)
{
    switch (place.pmp_how) {
    case PIN_MPLACE_EXACT:
    case PIN_MPLACE_BELOW:
	pin_misc_set_all(kbp, place.pmp_idx);
	break;

    case PIN_MPLACE_FAR:
	kbp->pkb_far = true;
	break;
    }
}

/* Return the nearest node at or above both 'a' and 'b' */
static uint32_t
pin_misc_common (pin_keep_build_t *kbp, uint32_t a, uint32_t b)
{
    if (kbp->pkb_failed)
	return 0;

    while (a != b) {
	if (kbp->pkb_nodes[a].pkn_level >= kbp->pkb_nodes[b].pkn_level)
	    a = kbp->pkb_nodes[a].pkn_parent;
	else
	    b = kbp->pkb_nodes[b].pkn_parent;
    }

    return a;
}

/* Return a place that covers both 'a' and 'b' */
static pin_mplace_t
pin_misc_place_merge (pin_keep_build_t *kbp, pin_mplace_t a, pin_mplace_t b)
{
    if (a.pmp_how == PIN_MPLACE_NONE)
	return b;
    if (b.pmp_how == PIN_MPLACE_NONE)
	return a;
    if (a.pmp_how == PIN_MPLACE_GLOBAL && b.pmp_how == PIN_MPLACE_GLOBAL
	    && nus_name_id_equal(a.pmp_global, b.pmp_global))
	return a;
    if (a.pmp_how == PIN_MPLACE_FAR || b.pmp_how == PIN_MPLACE_FAR
	    || a.pmp_how == PIN_MPLACE_GLOBAL
	    || b.pmp_how == PIN_MPLACE_GLOBAL)
	return (pin_mplace_t) { .pmp_how = PIN_MPLACE_FAR };
    if (a.pmp_how == b.pmp_how && a.pmp_idx == b.pmp_idx)
	return a;

    return (pin_mplace_t) {
	.pmp_how = PIN_MPLACE_BELOW,
	.pmp_idx = pin_misc_common(kbp, a.pmp_idx, b.pmp_idx),
    };
}

/* Return where variable 'name''s nodes lie; NONE if it isn't known */
static pin_mplace_t
pin_misc_var_find (pin_keep_build_t *kbp, const char *name)
{
    if (name[0] == '$')
	name += 1;

    /* The latest binding wins */
    for (uint32_t i = kbp->pkb_vars_count; i > 0; i--) {
	if (strcmp(kbp->pkb_vars[i - 1].pmv_name, name) == 0)
	    return kbp->pkb_vars[i - 1].pmv_place;
    }

    return (pin_mplace_t) { .pmp_how = PIN_MPLACE_NONE };
}

/* Is variable 'name' bound in the builder (a local, not a global)? */
static bool
pin_misc_var_bound (pin_keep_build_t *kbp, const char *name)
{
    if (kbp == NULL)
	return false;
    if (name[0] == '$')
	name += 1;

    for (uint32_t i = 0; i < kbp->pkb_vars_count; i++) {
	if (strcmp(kbp->pkb_vars[i].pmv_name, name) == 0)
	    return true;
    }

    return false;
}

/* Note that variable 'name''s nodes lie at 'place' */
static void
pin_misc_var_add (pin_keep_build_t *kbp, const char *name,
		  pin_mplace_t place)
{
    if (kbp->pkb_vars_count >= kbp->pkb_vars_max) {
	uint32_t max = kbp->pkb_vars_max ? kbp->pkb_vars_max * 2 : 8;
	pin_misc_var_t *vars = xo_realloc(kbp->pkb_vars,
					  max * sizeof(*vars));
	if (vars == NULL) {
	    kbp->pkb_failed = true;
	    return;
	}
	kbp->pkb_vars = vars;
	kbp->pkb_vars_max = max;
    }

    char *copy = pin_strdup(name);
    if (copy == NULL) {
	kbp->pkb_failed = true;
	return;
    }

    pin_misc_var_t *pmvp = &kbp->pkb_vars[kbp->pkb_vars_count];
    kbp->pkb_vars_count += 1;
    pmvp->pmv_name = copy;
    pmvp->pmv_place = place;
}

/* Note a graft (see pin_misc_graft_t) */
static void
pin_misc_graft_add (pin_keep_build_t *kbp, uint8_t type, pin_mplace_t place,
		    nus_name_id_t name)
{
    if (place.pmp_how == PIN_MPLACE_NONE)
	return;

    if (kbp->pkb_grafts_count >= kbp->pkb_grafts_max) {
	uint32_t max = kbp->pkb_grafts_max ? kbp->pkb_grafts_max * 2 : 8;
	pin_misc_graft_t *grafts = xo_realloc(kbp->pkb_grafts,
					      max * sizeof(*grafts));
	if (grafts == NULL) {
	    kbp->pkb_failed = true;
	    return;
	}
	kbp->pkb_grafts = grafts;
	kbp->pkb_grafts_max = max;
    }

    pin_misc_graft_t *pmgp = &kbp->pkb_grafts[kbp->pkb_grafts_count];
    kbp->pkb_grafts_count += 1;
    pmgp->pmg_type = type;
    pmgp->pmg_place = place;
    pmgp->pmg_name = name;
}

/* Return true if node 'idx' or one below it reads misc */
static bool
pin_misc_has (pin_keep_build_t *kbp, uint32_t idx)
{
    if (kbp->pkb_nodes[idx].pkn_misc)
	return true;

    for (uint32_t child = kbp->pkb_nodes[idx].pkn_child; child;
	    child = kbp->pkb_nodes[child].pkn_next) {
	if (pin_misc_has(kbp, child))
	    return true;
    }

    return false;
}

/*
 * Add the misc that 'src''s node 'sidx' and below it read to 'dst',
 * at its node 'didx'
 */
static void
pin_misc_merge (pin_keep_build_t *dst, uint32_t didx, pin_keep_build_t *src,
		uint32_t sidx)
{
    if (dst->pkb_failed)
	return;

    dst->pkb_nodes[didx].pkn_misc |= src->pkb_nodes[sidx].pkn_misc;
    if (dst->pkb_nodes[didx].pkn_misc & PIN_KMISC_ALL)
	return;

    for (uint32_t child = src->pkb_nodes[sidx].pkn_child; child;
	    child = src->pkb_nodes[child].pkn_next) {
	if (!pin_misc_has(src, child))
	    continue;

	uint32_t didx_child = pin_keep_child(dst, didx,
					     src->pkb_nodes[child].pkn_name);
	if (didx_child == 0) {
	    dst->pkb_failed = true;
	    return;
	}
	pin_misc_merge(dst, didx_child, src, child);
    }
}

/*
 * Copy builder node 'idx' of a misc set, and the nodes below it that
 * read misc, into prb_keeps[], returning its index there, or 0 on
 * failure
 */
static uint32_t
pin_misc_flatten_node (pin_rulebook_t *rb, pin_keep_build_t *kbp,
		       uint32_t idx)
{
    if (rb->prb_keep_count >= rb->prb_keep_size) {
	uint32_t size = rb->prb_keep_size ? rb->prb_keep_size * 2 : 16;
	pin_keep_t *keeps = xo_realloc(rb->prb_keeps, size * sizeof(*keeps));
	if (keeps == NULL)
	    return 0;
	rb->prb_keeps = keeps;
	rb->prb_keep_size = size;
    }

    /* Index 0 isn't a node */
    if (rb->prb_keep_count == 0)
	rb->prb_keep_count = 1;

    uint32_t out = rb->prb_keep_count;
    rb->prb_keep_count += 1;

    pin_keep_bnode_t *pknp = &kbp->pkb_nodes[idx];
    pin_keep_t *pkp = &rb->prb_keeps[out];
    bzero(pkp, sizeof(*pkp));
    pkp->pk_misc = pknp->pkn_misc;
    if (idx != 0)
	pkp->pk_name = nus_namepool_atom(rb->prb_workspace, pknp->pkn_name,
					 TRUE);
    if (pknp->pkn_misc & PIN_KMISC_ALL)
	return out;

    uint32_t prev = 0;
    for (uint32_t child = pknp->pkn_child; child;
	    child = kbp->pkb_nodes[child].pkn_next) {
	if (!pin_misc_has(kbp, child))
	    continue;

	uint32_t cidx = pin_misc_flatten_node(rb, kbp, child);
	if (cidx == 0)
	    return 0;

	/* prb_keeps may have moved */
	if (prev)
	    rb->prb_keeps[prev].pk_next = cidx;
	else
	    rb->prb_keeps[out].pk_child = cidx;
	prev = cidx;
    }

    return out;
}

/*
 * Copy a builder's misc set into the rulebook, returning its root's
 * node, PIN_MISC_NONE or PIN_MISC_ALL
 */
static uint32_t
pin_misc_flatten (pin_rulebook_t *rb, pin_keep_build_t *kbp)
{
    if (kbp->pkb_failed || (kbp->pkb_nodes[0].pkn_misc & PIN_KMISC_ALL))
	return PIN_MISC_ALL;
    if (!pin_misc_has(kbp, 0))
	return PIN_MISC_NONE;

    uint32_t idx = pin_misc_flatten_node(rb, kbp, 0);
    return idx ? idx : PIN_MISC_ALL;
}

/*
 * The misc set of one compiled body, kept until pin_compile_misc adds
 * its grafts.  Its builder is rooted at the body's context, or for a
 * body measured from its parent (pmr_sib), at the parent.
 */
typedef struct pin_misc_rec_s {
    pin_keep_build_t pmr_keep;
    nus_rule_id_t pmr_rid;	/* Rule whose nr_close_ops this is */
    nus_op_id_t pmr_ops;	/* The ops it was compiled for */
    nus_name_id_t pmr_mode;	/* Mode of a template (pmr_member) */
    nus_name_id_t pmr_name;	/* Name, for call-template (pmr_named) */
    nus_body_instr_id_t pmr_bid; /* A streamed for-each (pmr_fe) */
    bool pmr_rule;		/* pmr_rid is set */
    bool pmr_member;		/* Runs for apply-templates in pmr_mode */
    bool pmr_named;		/* Runs for call-template of pmr_name */
    bool pmr_sib;		/* Measured from the context's parent */
    bool pmr_fe;		/* pmr_bid is set */
    bool pmr_reads;		/* Reads misc, with its grafts */
    bool pmr_busy;		/* Its grafts are being added */
    bool pmr_done;		/* Its grafts are added */
} pin_misc_rec_t;

/*
 * Return a new misc record, with a misc-only builder, or NULL on
 * failure, when every misc node is kept
 */
static pin_misc_rec_t *
pin_misc_rec_new (pin_rulebook_t *rb)
{
    if (rb->prb_misc_rec_count >= rb->prb_misc_rec_max) {
	uint32_t max = rb->prb_misc_rec_max ? rb->prb_misc_rec_max * 2 : 16;
	void **recs = xo_realloc(rb->prb_misc_recs, max * sizeof(*recs));
	if (recs == NULL) {
	    rb->prb_misc_all = true;
	    return NULL;
	}
	rb->prb_misc_recs = recs;
	rb->prb_misc_rec_max = max;
    }

    pin_misc_rec_t *pmrp = pin_calloc(1, sizeof(*pmrp));
    if (pmrp == NULL) {
	rb->prb_misc_all = true;
	return NULL;
    }

    pin_keep_build_init(&pmrp->pmr_keep);
    pmrp->pmr_keep.pkb_misc_only = true;
    rb->prb_misc_recs[rb->prb_misc_rec_count] = pmrp;
    rb->prb_misc_rec_count += 1;
    return pmrp;
}

/* Note that a template in mode 'mode' can match misc */
static void
pin_misc_mode_add (pin_rulebook_t *rb, nus_name_id_t mode)
{
    if (pin_rulebook_mode_misc_find(rb, mode))
	return;

    if (rb->prb_mode_misc_count >= rb->prb_mode_misc_max) {
	uint32_t max = rb->prb_mode_misc_max ? rb->prb_mode_misc_max * 2 : 8;
	nus_name_id_t *modes = xo_realloc(rb->prb_mode_misc,
					  max * sizeof(*modes));
	if (modes == NULL) {
	    rb->prb_misc_all = true;
	    return;
	}
	rb->prb_mode_misc = modes;
	rb->prb_mode_misc_max = max;
    }

    rb->prb_mode_misc[rb->prb_mode_misc_count] = mode;
    rb->prb_mode_misc_count += 1;
}

/*
 * Note that a template in mode 'mode' can match text.  Without the
 * set, the live dispatch can't run its rule, so keep the whole input,
 * where apply-templates does.
 */
static void
pin_text_mode_add (pin_rulebook_t *rb, nus_name_id_t mode)
{
    if (pin_rulebook_mode_text_find(rb, mode))
	return;

    if (rb->prb_mode_text_count >= rb->prb_mode_text_max) {
	uint32_t max = rb->prb_mode_text_max ? rb->prb_mode_text_max * 2 : 8;
	nus_name_id_t *modes = xo_realloc(rb->prb_mode_text,
					  max * sizeof(*modes));
	if (modes == NULL) {
	    rb->prb_retain_all = true;
	    return;
	}
	rb->prb_mode_text = modes;
	rb->prb_mode_text_max = max;
    }

    rb->prb_mode_text[rb->prb_mode_text_count] = mode;
    rb->prb_mode_text_count += 1;
}

/* Return true if XPath 'expr' names a misc node test */
static bool
pin_misc_expr_tests (const char *expr)
{
    return strstr(expr, "comment(") || strstr(expr, "node(")
	|| strstr(expr, "processing-instruction(");
}

/*
 * Return true if a pattern's predicate may read misc.  The predicate
 * may run on the retained element at its close, so its misc can't be
 * placed.
 */
static bool
pin_misc_pattern_reads (const char *pattern)
{
    return strchr(pattern, '[') && pin_misc_expr_tests(pattern);
}

/* Note that the streamed for-each's record is for instruction 'bid' */
static void
pin_misc_rec_fe (pin_rulebook_t *rb, nus_body_instr_id_t bid)
{
    pin_misc_rec_t *pmrp = rb->prb_stream_mrec;

    if (pmrp) {
	pmrp->pmr_fe = true;
	pmrp->pmr_bid = bid;
    }
}

/* Return the misc record's builder, or NULL for no record */
static pin_keep_build_t *
pin_misc_rec_keep (pin_misc_rec_t *pmrp)
{
    return pmrp ? &pmrp->pmr_keep : NULL;
}

/*
 * Walking cursor for the op-sequence compiler.  poc_nextp always points to
 * the nus_op_id_t field where the next allocated op's id should be written;
 * recursive calls share the same cursor so ops are chained in source order.
 */
typedef struct pin_op_cursor_s {
    nus_op_id_t    *poc_nextp;    /* field to fill with next op's id */
    pin_rulebook_t *poc_rb;       /* rulebook receiving the new ops */
    nus_srcloc_t    poc_src;      /* where the ops being made come from */
    uint64_t        poc_complexity;  /* bitmask: bit (1<<type) set for each complex op present */
    xo_eval_reach_t poc_reach;    /* XO_REACH_* mask of the expressions compiled */
    xmlNodePtr      poc_node;     /* current source node (for error messages) */
    int             poc_report;   /* report a sort key that won't compile */
    int             poc_global;   /* compiling a global's value */
    int             poc_loop;     /* in a for-each body, where there's no
				     current template rule */
    const char     *poc_what;     /* names generated XPath in warnings */
    int             poc_nodes_only; /* pushed nodes are compared, not
				     read, so their string values aren't kept */

    /*
     * Levels the context node lies below the template's (a for-each
     * body's item), so reach is measured from the template's context.
     * poc_level is the least level of the nodes from the last XPath
     * compiled, or -1 if unknown.
     */
    int             poc_depth;
    int             poc_level;

    /*
     * The template's context's depth in the document, or -1 if
     * unknown.  A match="/" template's context is the document node,
     * so an absolute path there reads its subtree.
     */
    int             poc_doc_depth;

    /* A trial compile's callees, measured for reach (see pin_call_reach) */
    struct pin_call_seen_s *poc_calls;

    /*
     * A streaming trial compile's keep-set, or NULL.  poc_kidx is the
     * context's node; when its level is less than poc_depth, the
     * context's names past it aren't known.  poc_klast is the node of
     * the last XPath compiled.
     */
    pin_keep_build_t *poc_keep;
    uint32_t poc_kidx;
    uint32_t poc_klast;

    /*
     * For the misc set: poc_copy says the nodes of the XPath being
     * compiled are copied.  In a for-each body, poc_misc_none says the
     * items aren't input (misc reads are dropped), poc_misc_far that
     * they may be anywhere, poc_misc_lost that they lie somewhere
     * below poc_kidx, and poc_misc_global that they are in that
     * global's value.  poc_mplace is where the last select's nodes lie.
     */
    bool poc_copy;
    bool poc_misc_none;
    bool poc_misc_far;
    bool poc_misc_lost;
    nus_name_id_t poc_misc_global;
    pin_mplace_t poc_mplace;

    /*
     * Compile-time namespace-binding stack, mirroring the real PIN_OP_NS_PUSH
     * / PIN_OP_NS_POP ops emitted into the op sequence, but kept separately
     * here so that xpath expression compilation (pin_op_push_eval) can
     * resolve a prefix to a URI immediately, without replaying ops.
     */
    nus_ns_map_t   *poc_ns_stack;
    uint32_t        poc_ns_cur;
    uint32_t        poc_ns_max;
} pin_op_cursor_t;

/*
 * Set the location given to the ops made next to the value of
 * attribute 'name' of 'nodep', so a run-time error points at the
 * expression it came from.
 */
static void
pin_compile_src_attr (pin_op_cursor_t *cur, xmlNodePtr nodep,
		      const char *name)
{
    cur->poc_src = pin_src_attr(cur->poc_rb, nodep, name);
}

/*
 * Allocate one op node, chain it at *poc_nextp, advance the cursor,
 * zero-fill the new node, and record source location.
 * If oidp is non-NULL, *oidp receives the new op's id (used for backpatching).
 */
static nus_op_t *
pin_op_new (pin_op_cursor_t *cur, nus_op_id_t *oidp)
{
    nus_op_id_t oid;
    nus_op_t *opp = pin_op_alloc(cur->poc_rb, &oid);
    if (opp == NULL)
	return NULL;

    bzero(opp, sizeof(*opp));
    if (oidp)
	*oidp = oid;

    *cur->poc_nextp = oid;
    cur->poc_nextp = &opp->nop_next;

    opp->nop_src = cur->poc_src;
    return opp;
}

/*
 * Make the rulebook's built-in template for elements, once: a single
 * PIN_OP_APPLY over the context node's children, in the mode of the
 * apply-templates loop that reached the element.
 */
static void
pin_compile_apply_builtin (pin_rulebook_t *rb)
{
    if (!nus_op_id_is_null(rb->prb_apply_builtin))
	return;

    nus_op_id_t oid;
    nus_op_t *opp = pin_op_alloc(rb, &oid);
    if (opp == NULL)
	return;

    bzero(opp, sizeof(*opp));
    opp->nop_type = PIN_OP_APPLY;
    opp->nop_count = PIN_APPLY_BUILTIN;
    rb->prb_apply_builtin = oid;
}

/*
 * Make the rulebook's apply-to-self op, once.  When the live filter
 * can't decide an element's match until its close (a predicate that
 * reads its content), the element is retained and this op runs at
 * the close, so the retained-tree matcher picks its template, or the
 * built-in one, with the whole element in hand.
 */
static void
pin_compile_apply_self (pin_rulebook_t *rb)
{
    if (!nus_op_id_is_null(rb->prb_apply_self))
        return;

    nus_op_id_t oid;
    nus_op_t *opp = pin_op_alloc(rb, &oid);
    if (opp == NULL)
        return;

    bzero(opp, sizeof(*opp));
    opp->nop_type = PIN_OP_APPLY;
    opp->nop_count = PIN_APPLY_SELF;
    rb->prb_apply_self = oid;

    pin_compile_apply_builtin(rb);
}

/*
 * Push one prefix/uri binding: emit a real PIN_OP_NS_PUSH op (so the
 * runtime pes_ns stack stays in sync for future output-side namespace
 * work) and record the same binding on cur's compile-time stack (used by
 * pin_op_push_eval for immediate prefix resolution). 'prefix' may be the
 * null atom, meaning the default (unprefixed) namespace.
 * Returns 0 on success, -1 on failure (OOM); the caller should simply
 * skip counting this binding as pending-to-pop on failure.
 */
static int
pin_compile_ns_push (pin_op_cursor_t *cur, nus_name_id_t prefix, nus_name_id_t uri)
{
    if (cur->poc_ns_cur >= cur->poc_ns_max) {
	uint32_t newsize = cur->poc_ns_max ? cur->poc_ns_max * 2 : 8;
	nus_ns_map_t *np = xo_realloc(cur->poc_ns_stack, newsize * sizeof(*np));
	if (np == NULL)
	    return -1;
	cur->poc_ns_stack = np;
	cur->poc_ns_max = newsize;
    }

    nus_op_t *opp = pin_op_new(cur, NULL);
    if (opp == NULL)
	return -1;
    opp->nop_type = PIN_OP_NS_PUSH;
    opp->nop_name = prefix;
    opp->nop_name2 = uri;

    cur->poc_ns_stack[cur->poc_ns_cur].nnm_prefix = prefix;
    cur->poc_ns_stack[cur->poc_ns_cur].nnm_uri = uri;
    cur->poc_ns_cur += 1;
    return 0;
}

/*
 * Emit a PIN_OP_NS_POP for 'count' bindings previously pushed by
 * pin_compile_ns_push on this same cursor, and pop them off the
 * compile-time stack. 'count' is clamped to the current depth so a
 * mismatched call cannot underflow.
 */
static void
pin_compile_ns_pop (pin_op_cursor_t *cur, uint32_t count)
{
    if (count > cur->poc_ns_cur)
	count = cur->poc_ns_cur;
    if (count == 0)
	return;

    nus_op_t *opp = pin_op_new(cur, NULL);
    if (opp != NULL) {
	opp->nop_type = PIN_OP_NS_POP;
	opp->nop_count = count;
    }

    cur->poc_ns_cur -= count;
}

/*
 * Push the namespaces that "node" declares, with pin_compile_ns_push.
 * Returns how many were pushed, for the caller's pin_compile_ns_pop.
 */
static uint32_t
pin_compile_ns_decls (pin_op_cursor_t *cur, xmlNodePtr node)
{
    nus_workspace_t *pwp = cur->poc_rb->prb_workspace;
    uint32_t count = 0;

    for (xmlNsPtr ns = node->nsDef; ns; ns = ns->next) {
	if (ns->href == NULL)
	    continue;

	nus_name_id_t prefix_id = ns->prefix
	    ? nus_namepool_atom(pwp, (const char *) ns->prefix, TRUE)
	    : nus_name_id_null_atom();
	nus_name_id_t uri_id = nus_namepool_atom(pwp,
						 (const char *) ns->href, TRUE);

	if (pin_compile_ns_push(cur, prefix_id, uri_id) == 0)
	    count += 1;
    }

    return count;
}

/*
 * Copy src's current compile-time namespace bindings into dst, as a
 * snapshot (not shared storage). Used when forking an independent
 * sub-cursor (e.g. for xsl:for-each's body), which needs to resolve
 * prefixes against everything already in scope but must not alias cur's
 * growable array, since the sub-cursor's own pushes/pops must not affect
 * cur after the fork returns. The caller frees dst->poc_ns_stack when done;
 * no PIN_OP_NS_POP is emitted for this copy, since the real ops for these
 * inherited bindings already live in src's own sequence.
 */
static void
pin_compile_ns_clone (pin_op_cursor_t *dst, const pin_op_cursor_t *src)
{
    dst->poc_ns_stack = NULL;
    dst->poc_ns_cur = 0;
    dst->poc_ns_max = 0;

    if (src->poc_ns_cur == 0)
	return;

    nus_ns_map_t *np = xo_realloc(NULL, src->poc_ns_cur * sizeof(*np));
    if (np == NULL)
	return;

    memcpy(np, src->poc_ns_stack, src->poc_ns_cur * sizeof(*np));
    dst->poc_ns_stack = np;
    dst->poc_ns_cur = src->poc_ns_cur;
    dst->poc_ns_max = src->poc_ns_cur;
}

/*
 * Walk body_node up through its ancestors to the document root, pushing
 * every xmlns declaration found along the way onto cur's namespace stack,
 * outermost first, so the innermost (closest) declaration ends up on top --
 * matching ordinary XML prefix-shadowing. Call once before compiling a
 * template body: the per-child nsDef walk in pin_compile_ops_r only sees
 * declarations on body_node's own children, so this seeds anything
 * declared on body_node itself (the xsl:template element) or higher
 * (e.g. xmlns:slax on the enclosing xsl:stylesheet), which is the common
 * real-world case. Returns the number of bindings pushed, for the
 * matching pin_compile_ns_pop() once the body has been compiled.
 */
static uint32_t
pin_compile_ns_seed (xmlNodePtr body_node, pin_op_cursor_t *cur)
{
    enum { PIN_NS_SEED_MAX_ANCESTORS = 128 };
    xmlNodePtr ancestors[PIN_NS_SEED_MAX_ANCESTORS];
    uint32_t count = 0;

    for (xmlNodePtr np = body_node; np && count < PIN_NS_SEED_MAX_ANCESTORS;
	 np = np->parent)
	ancestors[count++] = np;

    nus_workspace_t *pwp = cur->poc_rb->prb_workspace;
    uint32_t pushed = 0;

    for (uint32_t i = count; i > 0; i--) {
	xmlNodePtr np = ancestors[i - 1];
	for (xmlNsPtr ns = np->nsDef; ns; ns = ns->next) {
	    if (ns->href == NULL)
		continue;

	    nus_name_id_t prefix_id = ns->prefix
		? nus_namepool_atom(pwp, (const char *) ns->prefix, TRUE)
		: nus_name_id_null_atom();
	    nus_name_id_t uri_id = nus_namepool_atom(pwp,
			(const char *) ns->href, TRUE);

	    if (pin_compile_ns_push(cur, prefix_id, uri_id) == 0)
		pushed += 1;
	}
    }

    return pushed;
}

/*
 * Fill 'names' with the context's names in a keep-set, returning how
 * many are known.
 */
static int
pin_keep_context (pin_op_cursor_t *cur, const char **names)
{
    return pin_keep_names(cur->poc_keep, cur->poc_kidx, names);
}

/*
 * Note what a select that's compiled without an XPath program reads:
 * "." or a downward path is read whole, since its value may be used.
 * Attributes and variables need nothing more.
 */
static void
pin_keep_note (pin_op_cursor_t *cur, const pin_xexpr_t *xexp)
{
    if (cur->poc_keep == NULL)
	return;

    pin_pxk_t kind = pin_xexpr_kind(xexp);
    if (kind != PXK_EMPTY && kind != PXK_SELF && kind != PXK_DOWN)
	return;

    const char *names[XO_REACH_NAMES_MAX];
    int known = pin_keep_context(cur, names);

    if (kind == PXK_DOWN && known == cur->poc_depth) {
	for (int i = 0; i < xexp->px_step_count; i++) {
	    if (known >= XO_REACH_NAMES_MAX)
		break;
	    names[known] = xexp->px_steps[i];
	    known += 1;
	}
    }

    pin_keep_add(cur->poc_keep, names, known, true);
}

/* xo_eval_reach_depth's report of a read */
static void
pin_keep_reach_fn (void *opaque, const char **names, int count, int all)
{
    pin_op_cursor_t *cur = opaque;

    pin_keep_add(cur->poc_keep, names, count, all);
}

/*
 * Return the node for a read at names[0 .. count - 1] in a body whose
 * items lie somewhere below poc_kidx (poc_misc_lost).  The names past
 * the context's are a guess, so it's the deepest node on the
 * context's path that the read's names agree with.
 */
static uint32_t
pin_misc_lost_node (pin_op_cursor_t *cur, const char **names, int count)
{
    pin_keep_build_t *kbp = cur->poc_keep;
    const char *knames[XO_REACH_NAMES_MAX];
    int klevel = pin_keep_names(kbp, cur->poc_kidx, knames);
    int same = 0;

    while (same < count && same < klevel
	       && strcmp(names[same], knames[same]) == 0)
	same += 1;

    uint32_t idx = cur->poc_kidx;
    for (int level = klevel; level > same; level--)
	idx = kbp->pkb_nodes[idx].pkn_parent;

    return idx;
}

/*
 * Return where variable 'name''s nodes lie.  A name not bound in the
 * builder is a global, whose nodes lie in its value (GLOBAL).
 */
static pin_mplace_t
pin_misc_var_place (pin_op_cursor_t *cur, const char *name)
{
    if (pin_misc_var_bound(cur->poc_keep, name))
	return pin_misc_var_find(cur->poc_keep, name);

    if (name[0] == '$')
	name += 1;

    return (pin_mplace_t) {
	.pmp_how = PIN_MPLACE_GLOBAL,
	.pmp_global = nus_namepool_atom(cur->poc_rb->prb_workspace, name,
					TRUE),
    };
}

/*
 * Note a read of misc in global 'nid''s value (prb_misc_reads).  Its
 * nodes are in the late globals' input set, which keeps them (see
 * pin_late_mark).
 */
static void
pin_misc_global_read (pin_op_cursor_t *cur, nus_name_id_t nid)
{
    pin_reads_var_add_id(&cur->poc_rb->prb_misc_reads, nid);
}

/* Note a read of all misc where 'place' lies, which may be a global */
static void
pin_misc_place_read_cur (pin_op_cursor_t *cur, pin_mplace_t place)
{
    if (place.pmp_how == PIN_MPLACE_GLOBAL)
	pin_misc_global_read(cur, place.pmp_global);
    else if (cur->poc_keep)
	pin_misc_place_read(cur->poc_keep, place);
}

/*
 * xo_eval_reach_depth's report of a misc read (xrn_misc_fn): the misc
 * children of the element at names[0 .. count - 1], or with 'all',
 * all misc in its subtree.  A count of -1 is a read through variable
 * 'var', or with a NULL 'var', one that may be anywhere.  A global's
 * nodes are the same wherever the read is, so it's noted first.
 */
static void
pin_keep_misc_fn (void *opaque, const char **names, int count, int all,
		  const char *var)
{
    pin_op_cursor_t *cur = opaque;
    pin_keep_build_t *kbp = cur->poc_keep;

    if (count < 0 && var && !pin_misc_var_bound(kbp, var)) {
	pin_misc_place_read_cur(cur, pin_misc_var_place(cur, var));
	return;
    }

    if (kbp == NULL || cur->poc_misc_none)
	return;

    /* In a for-each over a global's nodes, a read below them is in it */
    if (!nus_name_id_is_null(cur->poc_misc_global) && count >= 0) {
	pin_misc_global_read(cur, cur->poc_misc_global);
	return;
    }

    if (cur->poc_misc_far) {
	kbp->pkb_far = true;
	return;
    }

    if (count < 0) {
	if (var == NULL)
	    kbp->pkb_far = true;
	else
	    pin_misc_place_read_cur(cur, pin_misc_var_place(cur, var));
	return;
    }

    if (cur->poc_misc_lost) {
	pin_misc_set_all(kbp, pin_misc_lost_node(cur, names, count));
	return;
    }

    pin_misc_add(kbp, names, count, all ? PIN_KMISC_ALL : PIN_KMISC_HERE);
}

/* Return where the context node lies */
static pin_mplace_t
pin_misc_place_self (pin_op_cursor_t *cur)
{
    pin_keep_build_t *kbp = cur->poc_keep;
    pin_mplace_t place = { .pmp_how = PIN_MPLACE_NONE };

    if (kbp == NULL || kbp->pkb_failed || cur->poc_misc_none)
	return place;

    if (!nus_name_id_is_null(cur->poc_misc_global)) {
	place.pmp_how = PIN_MPLACE_GLOBAL;
	place.pmp_global = cur->poc_misc_global;
	return place;
    }

    if (cur->poc_misc_far) {
	place.pmp_how = PIN_MPLACE_FAR;
	return place;
    }

    place.pmp_idx = cur->poc_kidx;
    place.pmp_how = (!cur->poc_misc_lost
		     && kbp->pkb_nodes[cur->poc_kidx].pkn_level
		     == cur->poc_depth)
	? PIN_MPLACE_EXACT : PIN_MPLACE_BELOW;
    return place;
}

/* Return where a downward path's ("a/b") nodes lie */
static pin_mplace_t
pin_misc_place_down (pin_op_cursor_t *cur, const pin_xexpr_t *xexp)
{
    pin_mplace_t place = pin_misc_place_self(cur);

    if (place.pmp_how != PIN_MPLACE_EXACT)
	return place;

    const char *names[XO_REACH_NAMES_MAX];
    int known = pin_keep_context(cur, names);
    int want = known + xexp->px_step_count;

    for (int i = 0; i < xexp->px_step_count; i++) {
	if (known >= XO_REACH_NAMES_MAX)
	    break;
	names[known] = xexp->px_steps[i];
	known += 1;
    }

    pin_keep_build_t *kbp = cur->poc_keep;
    place.pmp_idx = pin_keep_add(kbp, names, known, false);
    if (kbp->pkb_failed || kbp->pkb_nodes[place.pmp_idx].pkn_level != want)
	place.pmp_how = PIN_MPLACE_BELOW;
    return place;
}

/*
 * Return where the nodes of a select that isn't compiled as XPath lie
 * (pin_op_push_eval works out the rest)
 */
static pin_mplace_t
pin_misc_place_select (pin_op_cursor_t *cur, const pin_xexpr_t *xexp)
{
    pin_mplace_t place = { .pmp_how = PIN_MPLACE_NONE };

    if (cur->poc_keep == NULL)
	return place;

    switch (pin_xexpr_kind(xexp)) {
    case PXK_SELF:
	place = pin_misc_place_self(cur);
	break;

    case PXK_DOWN:
	place = pin_misc_place_down(cur, xexp);
	break;

    case PXK_VAR:
    case PXK_NODE_SET:
	place = pin_misc_var_place(cur, xexp->px_name);
	break;

    default:
	break;
    }

    return place;
}

/*
 * Return where the nodes of an XPath expression lie, from its reach and
 * the names and variable xo_eval_reach_depth gave for its result
 */
static pin_mplace_t
pin_misc_place_eval (pin_op_cursor_t *cur, const pin_xexpr_t *xexp,
		     xo_eval_reach_t reach, const char **names, int known,
		     const char *var)
{
    pin_keep_build_t *kbp = cur->poc_keep;
    pin_mplace_t place = { .pmp_how = PIN_MPLACE_NONE };

    if (kbp == NULL || cur->poc_misc_none)
	return place;

    if (!nus_name_id_is_null(cur->poc_misc_global)
	    && !(reach & XO_REACH_OTHER) && known >= 0)
	return pin_misc_place_self(cur);

    if (cur->poc_misc_far || (reach & XO_REACH_OTHER) || kbp->pkb_failed) {
	place.pmp_how = PIN_MPLACE_FAR;
	return place;
    }

    if (known >= 0 && cur->poc_level >= 0) {
	if (cur->poc_misc_lost) {
	    place.pmp_how = PIN_MPLACE_BELOW;
	    place.pmp_idx = pin_misc_lost_node(cur, names, known);
	} else {
	    place.pmp_idx = cur->poc_klast;
	    place.pmp_how = (known == cur->poc_level
			     && kbp->pkb_nodes[place.pmp_idx].pkn_level
			     == known)
		? PIN_MPLACE_EXACT : PIN_MPLACE_BELOW;
	}
	return place;
    }

    if (var)
	return pin_misc_var_place(cur, var);

    /* A union or a call: its nodes, if any, are in the subtree */
    if (!(xexp->px_flags & PXF_SCALAR) && (reach & XO_REACH_SUBTREE)) {
	place = pin_misc_place_self(cur);
	if (place.pmp_how == PIN_MPLACE_EXACT)
	    place.pmp_how = PIN_MPLACE_BELOW;
    }

    return place;
}

/*
 * Note what copy-of reads of misc for a select that isn't compiled as
 * XPath: all of it in the nodes copied
 */
static void
pin_misc_note (pin_op_cursor_t *cur, const pin_xexpr_t *xexp)
{
    if (cur->poc_keep == NULL)
	return;

    pin_pxk_t kind = pin_xexpr_kind(xexp);
    if (kind == PXK_SELF || kind == PXK_DOWN || kind == PXK_VAR)
	pin_misc_place_read_cur(cur, pin_misc_place_select(cur, xexp));
}

/* Note a graft (see pin_misc_graft_t) */
static void
pin_misc_graft (pin_op_cursor_t *cur, uint8_t type, pin_mplace_t place,
		nus_name_id_t name)
{
    /*
     * The late globals' input set is placed before grafts are
     * resolved, so a graft into a global's value is taken to read
     * misc (simplification).
     */
    if (place.pmp_how == PIN_MPLACE_GLOBAL)
	pin_misc_global_read(cur, place.pmp_global);
    else if (cur->poc_keep)
	pin_misc_graft_add(cur->poc_keep, type, place, name);
}

static bool
pin_select_misc_only (pin_rulebook_t *rb, const pin_xexpr_t *xexp);

/* Note variable 'name''s place, from the select just compiled */
static void
pin_misc_bind (pin_op_cursor_t *cur, const char *name, pin_mplace_t place)
{
    if (cur->poc_keep)
	pin_misc_var_add(cur->poc_keep, name, place);
}

/*
 * Report a failed xo_eval_compile() (from pin_op_push_eval, below) as a
 * clang-style diagnostic: the detailed message xo_eval_compile_fail()
 * built (now retained, since pin's xfdo_error is wired up -- see
 * pin_filter_data_error() in pin_filter.c), the real line/column of the
 * offending token, the echoed source line, and -- for an arity mismatch
 * on a dynamically-resolved function (e.g. bit:and) -- a "consider"
 * hint built from its recorded description/argument-hint.
 *
 * Location mapping: 'expr' was compiled wrapped as "*[expr]" (see the
 * caller's doc comment), which adds no newline, so the failing node's
 * internal line number maps 1:1 onto a line of 'expr' itself, and only
 * the column needs adjusting -- by 2, to remove the "*[" prefix's
 * width -- and only on line 1.  The *file* line is approximated as the
 * XML node's own line number plus however many newlines precede the
 * failure inside 'expr' (0 for the overwhelmingly common single-line
 * expression); libxml2 only annotates nodes with a line, not a column,
 * so there's no way to recover the attribute value's exact byte offset
 * on that line directly from the node.
 *
 * To still show the *complete* source line (e.g. "var $x =
 * slax:value(...);", not just the "slax:value(...)" fragment that was
 * actually compiled) and the right column within it, re-read that line
 * from 'fn' on disk and locate the compiled fragment inside it via a
 * verbatim substring search; 'expr' is lexed straight out of the
 * original source text, so it reliably reappears unchanged in the real
 * line for the common case.  Falls back to echoing 'expr' itself (the
 * prior, narrower behavior) if the file can't be read or the fragment
 * isn't found verbatim (e.g. it was rewritten during compilation).
 */
static void
pin_report_eval_fail (pin_op_cursor_t *cur, const char *expr)
{
    if (cur->poc_rb && cur->poc_rb->prb_quiet > 0)
	return;

    xmlNodePtr nodep = cur->poc_node;
    const char *fn = (nodep && nodep->doc && nodep->doc->URL)
        ? (const char *) nodep->doc->URL : NULL;
    int node_line = nodep ? (int) xmlGetLineNo(nodep) : 0;

    unsigned eline = 0, ecol = 0;
    xo_eval_compile_fail_location(&eline, &ecol);

    const char *msg = pin_filter_last_compile_error();

    const char *fname = NULL, *fdesc = NULL, *farghelp = NULL;
    pin_filter_last_function_help(&fname, &fdesc, &farghelp);
    if (fname != NULL && (fdesc != NULL || farghelp != NULL))
	psu_complain_consider("invoke as %s%s%s%s%s", fname,
			       farghelp ? farghelp : "",
			       fdesc ? " -- " : "", fdesc ? fdesc : "", "");

    if (msg != NULL)
	pin_report_expr(fn, node_line, expr, eline, ecol,
			PSU_COMPLAIN_ERROR, "%s", msg);
    else
	pin_report_expr(fn, node_line, expr, eline, ecol, PSU_COMPLAIN_ERROR,
			"unable to compile XPath expression: %s", expr);

    if (cur->poc_rb)
        cur->poc_rb->prb_errors += 1;
}

/*
 * Report that variable 'var', an operand of "|" at 'posp' in 'expr',
 * holds a result tree fragment, with a caret under it.
 */
static void
pin_report_rtf_union (pin_op_cursor_t *cur, const char *expr,
		      const char *var, const pin_expr_pos_t *posp)
{
    if (cur->poc_rb && cur->poc_rb->prb_quiet > 0)
	return;

    xmlNodePtr nodep = cur->poc_node;
    const char *fn = (nodep && nodep->doc && nodep->doc->URL)
        ? (const char *) nodep->doc->URL : NULL;
    int node_line = nodep ? (int) xmlGetLineNo(nodep) : 0;

    psu_complain_note("use ext:node-set($%s) or an mvar", var);
    pin_report_expr(fn, node_line, expr, posp->pep_line, posp->pep_col,
		    PSU_COMPLAIN_ERROR, "variable '$%s' holds a result tree "
		    "fragment, which can't be an operand of '|'", var);

    if (cur->poc_rb)
        cur->poc_rb->prb_errors += 1;
}

/*
 * If cp is an xsl:variable or xsl:param named name, set *rtfp to
 * whether its value is a result tree fragment (a variable with a body
 * and no select; an mvar's is a node set) and return non-zero.
 */
static int
pin_var_decl_match (xmlNodePtr cp, const char *name, size_t nlen, int *rtfp)
{
    if (!pin_is_xsl(cp, "variable") && !pin_is_xsl(cp, "param"))
	return 0;

    xmlChar *vname = xmlGetProp(cp, (const xmlChar *) "name");
    int match = vname && strlen((const char *) vname) == nlen
	&& strncmp((const char *) vname, name, nlen) == 0;
    if (vname)
	xmlFree(vname);
    if (!match)
	return 0;

    *rtfp = pin_is_xsl(cp, "variable")
	&& !xmlHasProp(cp, (const xmlChar *) "select")
	&& !xmlHasProp(cp, (const xmlChar *) "mutable");
    return 1;
}

/*
 * Return non-zero if the binding of name visible at nodep holds a
 * result tree fragment.  XSLT scope is the following siblings of the
 * declaration and their descendants, so look at the preceding siblings
 * of nodep and of each ancestor; a top-level binding is visible
 * everywhere.
 */
static int
pin_var_is_rtf (xmlNodePtr nodep, const char *name, size_t nlen)
{
    int rtf = 0;

    for (; nodep && nodep->parent; nodep = nodep->parent) {
	xmlNodePtr parent = nodep->parent;

	if (pin_is_xsl(parent, "stylesheet") || pin_is_xsl(parent, "transform")) {
	    for (xmlNodePtr cp = parent->children; cp; cp = cp->next) {
		if (pin_var_decl_match(cp, name, nlen, &rtf))
		    return rtf;
	    }
	    return 0;
	}

	for (xmlNodePtr cp = nodep->prev; cp; cp = cp->prev) {
	    if (pin_var_decl_match(cp, name, nlen, &rtf))
		return rtf;
	}
    }

    return 0;
}

/*
 * Return true if expr is "/null", the SLAX idiom for an empty node-set.
 */
static bool
pin_expr_is_null (const char *expr)
{
    while (isspace((unsigned char) *expr))
	expr += 1;
    if (strncmp(expr, "/null", 5) != 0)
	return false;
    for (expr += 5; isspace((unsigned char) *expr); expr++)
	continue;
    return (*expr == '\0');
}

/*
 * Compile expr as a full XPath expression via libxo's XPath parser and
 * xo_eval compiler, store the resulting program on the rulebook, and turn
 * *push (already allocated by the caller) into a PIN_OP_EVAL referencing
 * it.  nop_name holds a plain array index into prb_eval_progs[] (see
 * pin_rulebook_eval_prog_add), not a namepool atom.  Returns 0 on success,
 * -1 on a parse/compile failure (reported via pin_error against the node
 * currently being compiled).
 *
 * xo_filter_parse_expr() parses a full XPath expression (rather than
 * libxo's usual union of location paths) and returns its root, which
 * is what xo_eval_compile() wants for 'root'.
 *
 * By default a variable with a body is a node-set (a pin fragment
 * is one at run time), so a path may step into it.  In "rtfs" mode
 * (pin_rulebook_get_rtfs) it is a result tree fragment, and we refuse
 * a step or predicate applied to it, or a union with it, as libxslt
 * does.  node-set() of
 * one is fine; pin_filter.c makes it a function that hands back its
 * argument.
 */
static int
pin_op_push_eval (pin_op_cursor_t *cur, nus_op_t *push, const char *expr)
{
    pin_rulebook_t *rb = cur->poc_rb;
    pin_xexpr_t *xexp = pin_xexpr_get(rb, expr);
    if (xexp == NULL || xexp->px_root < 0) {
	pin_error(cur->poc_rb, cur->poc_node,
		  "unable to parse XPath expression: %s", expr);
	return -1;
    }

    for (int i = 0; pin_rulebook_get_rtfs(rb)
	     && i < xexp->px_path_var_count; i++) {
	const char *var = xexp->px_path_vars[i];

	if (pin_var_is_rtf(cur->poc_node, var, strlen(var))) {
	    pin_error(cur->poc_rb, cur->poc_node,
		      "variable '$%s' holds a result tree fragment, which "
		      "a path can't step into; use ext:node-set($%s) or an "
		      "mvar: %s", var, var, expr);
	    return -1;
	}
    }

    for (int i = 0; pin_rulebook_get_rtfs(rb)
	     && i < xexp->px_union_var_count; i++) {
	const char *var = xexp->px_union_vars[i];

	if (pin_var_is_rtf(cur->poc_node, var, strlen(var))) {
	    pin_report_rtf_union(cur, expr, var, &xexp->px_union_pos[i]);
	    return -1;
	}
    }

    xo_filter_t *xfp = pin_rulebook_get_eval_filter(rb);
    struct xo_xparse_data_s *xdp = xo_filter_xparse_data(NULL, xfp);
    ssize_t root = xexp->px_root;

    /*
     * A streaming parse keeps the context node's subtree and its
     * ancestors' names and attributes, so anything past that can't be
     * answered.
     */
    /*
     * A global is built before any input is read, so nothing limits
     * what it may read, and it finds no input.
     */
    const char *why = NULL;
    const char *names[XO_REACH_NAMES_MAX];

    /* The reach hook resolves a function's prefix with these */
    pin_filter_set_compile_ns(xfp, cur->poc_ns_stack, cur->poc_ns_cur);

    xo_eval_reach_names_t xrn = {
	.xrn_fn = pin_keep_reach_fn,
	.xrn_opaque = cur,
	.xrn_names = names,
	.xrn_known = cur->poc_keep ? pin_keep_context(cur, names) : -1,
	.xrn_misc_fn = pin_keep_misc_fn,
	.xrn_star = (cur->poc_keep && cur->poc_keep->pkb_star),
    };
    int value = cur->poc_copy ? XO_REACH_VALUE_COPY : !cur->poc_nodes_only;
    xo_eval_reach_t reach = xo_eval_reach_depth(xdp, root, value,
						cur->poc_depth,
						cur->poc_doc_depth,
						&cur->poc_level,
						cur->poc_keep ? &xrn : NULL,
						&why, NULL, NULL);

    /*
     * SLAX scripts write "/null" for an empty node-set (a param
     * default, say).  Where the context's depth is unknown, it would
     * buffer the whole input, so take it at its word: an empty set,
     * unless the input's top element is named "null".
     */
    bool is_null = false;
    if ((reach & XO_REACH_OTHER) && !cur->poc_global
	    && pin_expr_is_null(expr)) {
	pin_xexpr_t *exexp = pin_xexpr_get(rb, "@*[false()]");
	if (exexp && exexp->px_root >= 0) {
	    root = exexp->px_root;
	    why = NULL;
	    reach = xo_eval_reach_depth(xdp, root, TRUE, cur->poc_depth,
					cur->poc_doc_depth, &cur->poc_level,
					NULL, &why, NULL, NULL);
	    is_null = true;
	}
    }

    /* A for-each's items are known by the names of the select's path */
    if (cur->poc_keep) {
	cur->poc_klast = (xrn.xrn_known > 0)
	    ? pin_keep_add(cur->poc_keep, names, xrn.xrn_known, false) : 0;
	cur->poc_mplace = is_null ? (pin_mplace_t) { 0 }
	    : pin_misc_place_eval(cur, xexp, reach, names, xrn.xrn_known,
				  xrn.xrn_var);
    }
    if ((reach & XO_REACH_OTHER) && !cur->poc_global) {
	/* A trial compile gives up quietly; the real one reports */
	if (!cur->poc_report) {
	    cur->poc_complexity |= (1ULL << PIN_OP_COMPLEX_EXPR);
	    return -1;
	}
	/* The whole input is kept, so the read can be answered */
	if (cur->poc_what)
	    pin_warn(rb, cur->poc_node,
		     "%s reaches outside the context node's subtree and "
		     "ancestors (%s); the whole input will be buffered",
		     cur->poc_what, why ? why : "unknown");
	else
	    pin_warn(rb, cur->poc_node,
		     "XPath expression reaches outside the context node's "
		     "subtree and ancestors (%s); the whole input will be "
		     "buffered: %s", why ? why : "unknown", expr);
	rb->prb_retain_all = true;
    }
    cur->poc_reach |= reach;

    xo_filter_data_t *dp = xo_filter_get_data_ptr(xfp);
    xo_filter_data_ops_t *ops = xo_filter_get_data_ops(xfp);
    pin_filter_set_compile_ns(xfp, cur->poc_ns_stack, cur->poc_ns_cur);
    pin_filter_clear_compile_error();
    xo_eval_prog_t *prog = xo_eval_compile(xdp, root, dp, ops);
    if (prog == NULL) {
	pin_report_eval_fail(cur, expr);
	return -1;
    }

    uint32_t idx = pin_rulebook_eval_prog_add(rb, prog, cur->poc_ns_stack,
					       cur->poc_ns_cur);
    if (idx == UINT32_MAX) {
	xo_eval_prog_destroy(prog);
	pin_error(cur->poc_rb, cur->poc_node,
		  "out of memory compiling XPath expression: %s", expr);
	return -1;
    }
    pin_eval_set_src(rb, idx, &cur->poc_src, expr);
    pin_eval_rtf_vars(rb, idx, xexp);

    push->nop_type = PIN_OP_EVAL;
    push->nop_name = nus_name_id(idx);
    return 0;
}

/*
 * Rewrite the AVT "avt" as one XPath expression in "out": literal text
 * becomes a quoted string, and each "{expr}" becomes "string(expr)",
 * all joined with concat().  Returns false, leaving the AVT to
 * PIN_OP_PUSH_AVT, when every expression is a plain "@name" or "$name"
 * (which that op handles without an XPath program), or when a literal
 * holds both quote characters (XPath 1.0 has no escapes).
 */
static bool
pin_avt_to_xpath (pin_rulebook_t *rb, const char *avt, xo_buffer_t *out)
{
    xo_buffer_t lit;
    bool complex = false;
    int parts = 0;

    xo_buf_init(&lit);
    xo_buf_append_str(out, "concat(");

    for (const char *cp = avt; ; ) {
	if (*cp == '\0' || (cp[0] == '{' && cp[1] != '{')) {
	    if (!xo_buf_is_empty(&lit)) {
		xo_buf_force_nul(&lit);
		const char *str = xo_buf_data(&lit, 0);
		char quote = strchr(str, '\'') ? '"' : '\'';
		if (strchr(str, quote)) {
		    xo_buf_cleanup(&lit);
		    return false;
		}

		if (parts > 0)
		    xo_buf_append(out, ", ", 2);
		xo_buf_append(out, &quote, 1);
		xo_buf_append_str(out, str);
		xo_buf_append(out, &quote, 1);
		parts += 1;
		xo_buf_reset(&lit);
	    }
	    if (*cp == '\0')
		break;

	    const char *ep = pin_avt_expr_end(cp + 1);
	    if (ep == NULL) {
		xo_buf_cleanup(&lit);
		return false;
	    }

	    size_t elen = (size_t) (ep - (cp + 1));
	    if (!pin_expr_attr_or_var(rb, cp + 1, elen))
		complex = true;
	    if (parts > 0)
		xo_buf_append(out, ", ", 2);
	    xo_buf_append_str(out, "string(");
	    xo_buf_append(out, cp + 1, (ssize_t) elen);
	    xo_buf_append(out, ")", 1);
	    parts += 1;
	    cp = ep + 1;

	} else if ((cp[0] == '{' || cp[0] == '}') && cp[1] == cp[0]) {
	    xo_buf_append(&lit, cp, 1);
	    cp += 2;

	} else {
	    xo_buf_append(&lit, cp, 1);
	    cp += 1;
	}
    }
    xo_buf_cleanup(&lit);

    /* concat() needs two arguments */
    if (parts < 2)
	xo_buf_append_str(out, ", ''");
    xo_buf_append(out, ")", 1);
    xo_buf_force_nul(out);

    return complex;
}

/*
 * Make "push" push the value of the AVT "avt": a plain string, an
 * XPath program from pin_avt_to_xpath(), or PIN_OP_PUSH_AVT.  Returns
 * 0, or -1 if the expression won't compile (reported).
 */
static int
pin_op_push_avt_value (pin_op_cursor_t *cur, nus_op_t *push, const char *avt)
{
    nus_workspace_t *pwp = cur->poc_rb->prb_workspace;
    nus_name_id_t avt_id = nus_namepool_atom(pwp, avt, TRUE);

    if (strchr(avt, '{') == NULL) {
	push->nop_type = PIN_OP_PUSH_STRING;
	push->nop_name = avt_id;
	return 0;
    }

    xo_buffer_t xbuf;
    xo_buf_init(&xbuf);
    int rc = 0;

    if (pin_avt_to_xpath(cur->poc_rb, avt, &xbuf)) {
	rc = pin_op_push_eval(cur, push, xo_buf_data(&xbuf, 0));
    } else {
	push->nop_type = PIN_OP_PUSH_AVT;
	push->nop_name2 = avt_id;
    }

    xo_buf_cleanup(&xbuf);
    return rc;
}

/*
 * Push the namespace= of xsl:element or xsl:attribute "node", if it
 * has one.  Returns PIN_NS_PUSHED, 0 for none, or -1 on failure.
 */
static int
pin_compile_push_ns (xmlNodePtr node, pin_op_cursor_t *cur)
{
    xmlChar *ns = xmlGetProp(node, (const xmlChar *) "namespace");
    if (ns == NULL)
	return 0;

    pin_compile_src_attr(cur, node, "namespace");
    nus_op_t *push = pin_op_new(cur, NULL);
    int rc = (push == NULL
	      || pin_op_push_avt_value(cur, push, (const char *) ns) < 0)
	? -1 : PIN_NS_PUSHED;
    xmlFree(ns);
    return rc;
}

/*
 * Make "push" push the number literal "s".  The atom is its XPath
 * string value ("-2.50" is "-2.5").  A value that C would write with
 * an exponent is left to the evaluator, which writes it out in full.
 * Returns 0 or -1.
 */
static int
pin_op_set_number (pin_op_cursor_t *cur, nus_op_t *push, const char *s)
{
    double num = strtod(s, NULL);
    char buf[32];

    for (int prec = 1; prec <= 17; prec++) {
	snprintf(buf, sizeof(buf), "%.*g", prec, num);
	if (strtod(buf, NULL) == num)
	    break;
    }

    if (strchr(buf, 'e'))
	return pin_op_push_eval(cur, push, s);

    push->nop_type = PIN_OP_PUSH_NUMBER;
    push->nop_name = nus_namepool_atom(cur->poc_rb->prb_workspace,
				      num == 0 ? "0" : buf, TRUE);
    return 0;
}

/*
 * Emit the op that pushes the expression "expr", leaving the result
 * on the value stack.
 *
 * Supported atomic forms get a dedicated PUSH_* op (@attr, ., $var,
 * simple-name, number); anything else -- binary comparisons, arithmetic,
 * function calls, predicates -- is compiled once via xo_eval and replayed
 * at runtime by a single PIN_OP_EVAL.  For a test ("is_test"), "@attr"
 * and "." push whether the node is there, and PIN_OP_EVAL becomes
 * PIN_OP_EVAL_TEST, so a node-set or number is tested as XPath does.
 */
static nus_op_t *
pin_op_push_expr (pin_op_cursor_t *cur, const char *expr, bool is_test)
{
    nus_workspace_t *pwp = cur->poc_rb->prb_workspace;

    nus_op_t *push = pin_op_new(cur, NULL);
    if (push == NULL)
	return NULL;

    pin_xexpr_t *xexp = pin_xexpr_get(cur->poc_rb, expr);
    pin_keep_note(cur, xexp);

    switch (pin_xexpr_kind(xexp)) {
    case PXK_ATTR:
	push->nop_type = PIN_OP_PUSH_ATTR;
	push->nop_name = nus_namepool_atom(pwp, xexp->px_name, TRUE);
	if (is_test)
	    push->nop_count = PIN_ATTR_TEST;
	break;

    case PXK_SELF:
	if (is_test) {
	    /* The context node is always there */
	    push->nop_type = PIN_OP_PUSH_NUMBER;
	    push->nop_name = nus_namepool_atom(pwp, "1", TRUE);
	    break;
	}

	push->nop_type = PIN_OP_PUSH_TEXT;
	push->nop_name = nus_namepool_atom(pwp, ".", TRUE);
	break;

    case PXK_VAR:
	push->nop_type = PIN_OP_LOAD_VAR;
	push->nop_name = nus_namepool_atom(pwp, xexp->px_name, TRUE);
	break;

    case PXK_DOWN:;
	char *path = pin_xexpr_down_path(xexp);
	if (path == NULL)
	    return NULL;

	push->nop_type = PIN_OP_PUSH_NODES;
	push->nop_name = nus_namepool_atom(pwp, path, TRUE);
	xo_free(path);
	break;

    case PXK_NUMBER:
	if (pin_op_set_number(cur, push, expr) < 0)
	    return NULL;
	break;

    default:
	if (pin_op_push_eval(cur, push, expr) < 0)
	    return NULL;
	break;
    }

    if (is_test && push->nop_type == PIN_OP_EVAL)
	push->nop_type = PIN_OP_EVAL_TEST;
    return push;
}

/*
 * Emit the op that pushes an xsl:if / xsl:when / while test, for a
 * following PUSH_BOOL + IF to consume.
 */
static nus_op_t *
pin_op_push_for_test (pin_op_cursor_t *cur, const char *test)
{
    return pin_op_push_expr(cur, test, true);
}

/*
 * Emit the op that pushes the value of a select expression.  This is
 * the test form, plus string literals and node-set() of a variable:
 * our fragments are already node-sets, so that's just the variable.
 */
static nus_op_t *
pin_op_push_for_select (pin_op_cursor_t *cur, const char *sel)
{
    pin_rulebook_t *rb = cur->poc_rb;
    pin_xexpr_t *xexp = pin_xexpr_get(rb, sel);
    pin_pxk_t kind = pin_xexpr_kind(xexp);

    if (kind == PXK_NODE_SET
	    && pin_filter_is_node_set(pin_rulebook_get_eval_filter(rb),
				      cur->poc_ns_stack, cur->poc_ns_cur,
				      xexp->px_func)) {
	nus_op_t *push = pin_op_new(cur, NULL);
	if (push == NULL)
	    return NULL;

	push->nop_type = PIN_OP_LOAD_VAR;
	push->nop_name = nus_namepool_atom(rb->prb_workspace, xexp->px_name,
					  TRUE);
	return push;
    }

    if (kind == PXK_LITERAL) {
	nus_op_t *push = pin_op_new(cur, NULL);
	if (push == NULL)
	    return NULL;

	push->nop_type = PIN_OP_PUSH_STRING;
	push->nop_name = nus_namepool_atom(rb->prb_workspace, xexp->px_name,
					  TRUE);
	return push;
    }

    /* The value is kept, so a node-set must stay one */
    nus_op_t *push = pin_op_push_expr(cur, sel, false);
    if (push && push->nop_type == PIN_OP_EVAL)
	push->nop_type = PIN_OP_EVAL_VALUE;
    return push;
}

static void
pin_compile_ops_r (xmlNodePtr body_node, pin_op_cursor_t *cur);

/*
 * Compile body_node's children as content built for a value: the ops
 * that make it run between BUILD_OPEN and BUILD_CLOSE, which leaves
 * the fragment on the value stack.  If "rtf", under "rtfs" the value
 * is marked as a result tree fragment (PVF_RTF), for the run-time
 * check of a path that steps from it.  Returns 0 or -1.
 */
static int
pin_compile_build_as (xmlNodePtr body_node, pin_op_cursor_t *cur, bool rtf)
{
    nus_op_t *open = pin_op_new(cur, NULL);
    if (open == NULL)
	return -1;
    open->nop_type = PIN_OP_BUILD_OPEN;

    pin_compile_ops_r(body_node, cur);

    nus_op_t *close = pin_op_new(cur, NULL);
    if (close == NULL)
	return -1;
    close->nop_type = PIN_OP_BUILD_CLOSE;
    close->nop_count = (rtf && pin_rulebook_get_rtfs(cur->poc_rb)) ? 1 : 0;

    return 0;
}

/* As pin_compile_build_as, for a value that's never a fragment */
static int
pin_compile_build (xmlNodePtr body_node, pin_op_cursor_t *cur)
{
    return pin_compile_build_as(body_node, cur, false);
}

/*
 * Push the string value of a body with no element children: its first
 * non-blank text, or the empty string when it has none.  Returns 0 or
 * -1.
 */
static int
pin_compile_push_text (xmlNodePtr body_node, pin_op_cursor_t *cur)
{
    const char *text = NULL;

    for (xmlNodePtr cp = body_node->children; cp; cp = cp->next) {
	if (cp->type == XML_TEXT_NODE && cp->content && !xmlIsBlankNode(cp)) {
	    text = (const char *) cp->content;
	    break;
	}
    }

    nus_op_t *push = pin_op_new(cur, NULL);
    if (push == NULL)
	return -1;

    push->nop_type = PIN_OP_PUSH_STRING;
    push->nop_name = nus_namepool_atom(cur->poc_rb->prb_workspace,
				      text ? text : "", TRUE);
    return 0;
}

/*
 * Emit "type" (STORE_VAR to declare, SET_VAR to assign) for "name",
 * with PIN_STORE_* "flags".  Returns 0 or -1.
 */
static int
pin_compile_store_var (pin_op_cursor_t *cur, const char *name,
		       nus_op_type_t type, uint32_t flags)
{
    nus_op_t *store = pin_op_new(cur, NULL);
    if (store == NULL)
	return -1;

    store->nop_type = type;
    store->nop_name = nus_namepool_atom(cur->poc_rb->prb_workspace, name, TRUE);
    store->nop_count = flags;
    return 0;
}

/*
 * Return PIN_STORE_OWN when the declaration "decl" is an mvar whose
 * body is built into a fragment for it alone, which an append may
 * then grow in place
 */
static uint32_t
pin_compile_own_flag (xmlNodePtr decl)
{
    xmlChar *mutable = xmlGetProp(decl, (const xmlChar *) "mutable");
    int yes = mutable && strcmp((const char *) mutable, "yes") == 0;
    if (mutable)
        xmlFree(mutable);

    return yes && pin_has_element_child(decl) ? PIN_STORE_OWN : 0;
}

/*
 * Return the xsl:variable named "name" that an append or set at
 * "inst" changes, or NULL.  This is libslax's search
 * (slaxFindVariable): the xsl:variable children of inst and of each
 * of its ancestors, nearest first, in document order.  It ignores
 * scope (a later sibling counts) and params; a prefixed name never
 * matches.
 */
static xmlNodePtr
pin_compile_find_variable (xmlNodePtr inst, const char *name)
{
    for (xmlNodePtr parent = inst; parent; parent = parent->parent) {
        for (xmlNodePtr cp = parent->children; cp; cp = cp->next) {
            if (!pin_is_xsl(cp, "variable"))
                continue;

            xmlChar *vname = xmlGetProp(cp, (const xmlChar *) "name");
            int match = vname && strchr((const char *) vname, ':') == NULL
                && strcmp((const char *) vname, name) == 0;
            if (vname)
                xmlFree(vname);
            if (match)
                return cp;
        }
    }

    return NULL;
}

/*
 * Compile slax:append-to-variable or slax:set-variable, which SLAX
 * makes for "append $x += ..." and "set $x = ...".  The value is the
 * select, or else the body, built as content.  As in libslax, the
 * variable must be declared mutable="yes"; one that isn't found isn't
 * checked.  Returns 0 or -1.
 */
static int
pin_compile_mvar_update (xmlNodePtr child, pin_op_cursor_t *cur,
			 int append)
{
    xmlChar *vname = xmlGetProp(child, (const xmlChar *) "name");
    if (vname == NULL || vname[0] == '\0') {
	pin_error(cur->poc_rb, child, "%s: missing or empty name attribute",
		  (const char *) child->name);
	if (vname)
	    xmlFree(vname);
	return 0;
    }

    xmlNodePtr decl = pin_compile_find_variable(child, (const char *) vname);
    if (decl) {
        xmlChar *mutable = xmlGetProp(decl, (const xmlChar *) "mutable");
        if (mutable == NULL)
            pin_error(cur->poc_rb, child,
                      "immutable variable cannot be changed (var): '%s'.",
                      (const char *) vname);
        else if (strcmp((const char *) mutable, "yes") != 0)
            pin_error(cur->poc_rb, child,
                      "immutable variable cannot be changed: '%s'.",
                      (const char *) vname);
        if (mutable)
            xmlFree(mutable);
    }

    xmlChar *sel = xmlGetProp(child, (const xmlChar *) "select");
    int rc = -1;

    /* The value's ops point at select, and the store at name */
    if (sel)
	pin_compile_src_attr(cur, child, "select");

    /* A body builds a fragment, which isn't input */
    pin_mplace_t old_place = { .pmp_how = PIN_MPLACE_NONE };
    if (cur->poc_keep)
	old_place = pin_misc_var_find(cur->poc_keep, (const char *) vname);
    cur->poc_mplace = sel
	? pin_misc_place_select(cur, pin_xexpr_get(cur->poc_rb,
						   (const char *) sel))
	: (pin_mplace_t) { .pmp_how = PIN_MPLACE_NONE };

    if (!append) {
	if (sel)
	    rc = pin_op_push_for_select(cur, (const char *) sel) ? 0 : -1;
	else
	    rc = pin_compile_build(child, cur);

	pin_compile_src_attr(cur, child, "name");
	if (rc == 0)
	    rc = pin_compile_store_var(cur, (const char *) vname,
				       PIN_OP_SET_VAR, sel ? 0 : PIN_STORE_OWN);
	goto out;
    }

    nus_name_id_t name_id = nus_namepool_atom(cur->poc_rb->prb_workspace,
					      (const char *) vname, TRUE);
    if (sel) {
	if (pin_op_push_for_select(cur, (const char *) sel) == NULL)
	    goto out;

	pin_compile_src_attr(cur, child, "name");
	nus_op_t *value = pin_op_new(cur, NULL);
	if (value == NULL)
	    goto out;
	value->nop_type = PIN_OP_APPEND_VALUE;
	value->nop_name = name_id;
	rc = 0;
	goto out;
    }

    pin_compile_src_attr(cur, child, "name");
    nus_op_t *open = pin_op_new(cur, NULL);
    if (open == NULL)
	goto out;
    open->nop_type = PIN_OP_APPEND_OPEN;
    open->nop_name = name_id;

    pin_compile_ops_r(child, cur);

    pin_compile_src_attr(cur, child, "name");
    nus_op_t *close = pin_op_new(cur, NULL);
    if (close == NULL)
	goto out;
    close->nop_type = PIN_OP_APPEND_CLOSE;
    rc = 0;

 out:
    if (rc == 0 && cur->poc_keep) {
	/* A set may be conditional, so the old nodes may still be read */
	pin_mplace_t place = sel ? cur->poc_mplace
	    : (pin_mplace_t) { .pmp_how = PIN_MPLACE_NONE };
	place = pin_misc_place_merge(cur->poc_keep, old_place, place);
	pin_misc_bind(cur, (const char *) vname, place);
    }

    if (sel)
	xmlFree(sel);
    xmlFree(vname);
    return rc;
}

/*
 * Compile the xsl:with-param children of call-template or
 * apply-templates 'node': each value is pushed, then a WITH_PARAM
 * stages it for the template.  The count goes in *countp.  Returns
 * -1 if an op can't be made.
 */
static int
pin_compile_with_params (xmlNodePtr node, pin_op_cursor_t *cur,
			 uint16_t *countp)
{
    nus_workspace_t *pwp = cur->poc_rb->prb_workspace;

    *countp = 0;
    for (xmlNodePtr wpc = node->children; wpc; wpc = wpc->next) {
	if (!pin_is_xsl(wpc, "with-param"))
	    continue;

	xmlChar *wpname = xmlGetProp(wpc, (const xmlChar *) "name");
	if (wpname == NULL || wpname[0] == '\0') {
	    pin_error(cur->poc_rb, wpc,
		      "xsl:with-param: missing or empty name attribute");
	    if (wpname)
		xmlFree(wpname);
	    continue;
	}

	/*
	 * The value is the select, or else the body: built as content,
	 * or a string when it has only text.  An empty with-param is the
	 * empty string (XSLT 1.0 11.2).
	 */
	xmlChar *wpsel = xmlGetProp(wpc, (const xmlChar *) "select");
	int rc;

	pin_compile_src_attr(cur, wpc, wpsel ? "select" : "name");
	uint32_t wp_ns = pin_compile_ns_decls(cur, wpc);
	if (wpsel)
	    rc = pin_op_push_for_select(cur, (const char *) wpsel) ? 0 : -1;
	else if (pin_has_element_child(wpc))
	    rc = pin_compile_build_as(wpc, cur, true);
	else
	    rc = pin_compile_push_text(wpc, cur);
	pin_compile_ns_pop(cur, wp_ns);
	if (wpsel)
	    xmlFree(wpsel);

	if (rc == 0)
	    pin_compile_src_attr(cur, wpc, "name");
	nus_op_t *wp = rc < 0 ? NULL : pin_op_new(cur, NULL);
	if (wp == NULL) {
	    xmlFree(wpname);
	    return -1;
	}

	wp->nop_type = PIN_OP_WITH_PARAM;
	wp->nop_name = nus_namepool_atom(pwp, (const char *) wpname, TRUE);
	*countp += 1;
	xmlFree(wpname);
    }

    return 0;
}

/*
 * Recursively compile the children of body_node into PIN_OP_* sequences,
 * appended at the cursor position.  The layout mirrors the BIA_ compiler
 * above but uses nus_op_t nodes for the op-dispatch engine.
 */
/*
 * The callees a trial compile has measured, each with the least depth
 * it was measured at.  A callee's context is its caller's, so its
 * reach only depends on that depth, and a deeper context can only
 * reach less.  Collecting a keep-set, what it reads also depends on
 * the context's keep-set node, so that's part of the key.
 */
typedef struct pin_call_seen_s {
    nus_name_id_t *pcs_name;
    uint32_t *pcs_kidx;
    int *pcs_depth;
    int pcs_count;
    int pcs_max;
} pin_call_seen_t;

/*
 * Return true if 'name' still needs measuring at 'depth' and 'kidx',
 * and note that it is being measured there.
 */
static bool
pin_call_seen_add (pin_call_seen_t *pcsp, nus_name_id_t name, int depth,
		   uint32_t kidx)
{
    for (int i = 0; i < pcsp->pcs_count; i++) {
	if (!nus_name_id_equal(pcsp->pcs_name[i], name)
		|| pcsp->pcs_kidx[i] != kidx)
	    continue;
	if (pcsp->pcs_depth[i] <= depth)
	    return false;
	pcsp->pcs_depth[i] = depth;
	return true;
    }

    if (pcsp->pcs_count >= pcsp->pcs_max) {
	int max = pcsp->pcs_max ? pcsp->pcs_max * 2 : 8;
	nus_name_id_t *names = xo_realloc(pcsp->pcs_name, max * sizeof(*names));
	if (names == NULL)
	    return false;
	pcsp->pcs_name = names;
	uint32_t *kidxs = xo_realloc(pcsp->pcs_kidx, max * sizeof(*kidxs));
	if (kidxs == NULL)
	    return false;
	pcsp->pcs_kidx = kidxs;
	int *depths = xo_realloc(pcsp->pcs_depth, max * sizeof(*depths));
	if (depths == NULL)
	    return false;
	pcsp->pcs_depth = depths;
	pcsp->pcs_max = max;
    }

    pcsp->pcs_name[pcsp->pcs_count] = name;
    pcsp->pcs_kidx[pcsp->pcs_count] = kidx;
    pcsp->pcs_depth[pcsp->pcs_count] = depth;
    pcsp->pcs_count += 1;
    return true;
}

/*
 * In a trial compile, add the reach (and complexity) of the template
 * that 'call' names, measured from the caller's context, by compiling
 * its body into a sequence that is thrown away.  Recursion stops at a
 * callee already measured at this depth or above, which leaves the
 * union of the call graph's reaches: their fixed point.  A callee
 * that can't be found counts as complex, so the loop isn't streamed.
 */
static void
pin_call_reach (pin_op_cursor_t *cur, xmlNodePtr call, nus_name_id_t name,
		const xmlChar *tname)
{
    if (!pin_call_seen_add(cur->poc_calls, name, cur->poc_depth,
			   cur->poc_kidx))
	return;

    xmlNodePtr tmpl = pin_find_named_template(call->doc, tname);
    if (tmpl == NULL) {
	cur->poc_complexity |= (1ULL << PIN_OP_COMPLEX_EXPR);
	return;
    }

    /* Its xsl:apply-imports takes the call's current rule */
    pin_rulebook_t *rb = cur->poc_rb;
    bool ai_caller = rb->prb_ai_caller;
    rb->prb_ai_caller = true;

    nus_op_id_t head = nus_op_id_null_atom();
    pin_op_cursor_t sub = {
	.poc_nextp = &head,
	.poc_rb = cur->poc_rb,
	.poc_src = { .nsl_file = cur->poc_src.nsl_file },
	.poc_node = tmpl,
	.poc_report = 0,
	.poc_depth = cur->poc_depth,
	.poc_doc_depth = cur->poc_doc_depth,
	.poc_calls = cur->poc_calls,
	.poc_keep = cur->poc_keep,
	.poc_kidx = cur->poc_kidx,
	.poc_misc_none = cur->poc_misc_none,
	.poc_misc_far = cur->poc_misc_far,
	.poc_misc_lost = cur->poc_misc_lost,
	.poc_misc_global = cur->poc_misc_global,
    };

    uint32_t seeded = pin_compile_ns_seed(tmpl, &sub);
    pin_compile_ops_r(tmpl, &sub);
    if (seeded)
	pin_compile_ns_pop(&sub, seeded);
    xo_free(sub.poc_ns_stack);
    rb->prb_ai_caller = ai_caller;

    cur->poc_reach |= sub.poc_reach;
    cur->poc_complexity |= sub.poc_complexity;
}

/*
 * xsl:number without value= numbers the context node by its place in
 * the input.  The counting is done by pin_op_number(), over node-sets
 * built here as XPath, so their reach decides what's buffered.  A
 * count= or from= pattern must be one step (a name or a node test,
 * with predicates) or a union of them, so it can end a path.
 */

/*
 * Return the first character of cp that's in "stops" and not inside
 * brackets, parens or quotes, or the trailing NUL.
 */
static const char *
pin_number_scan (const char *cp, const char *stops)
{
    int depth = 0;
    char quote = 0;

    for (; *cp; cp++) {
	if (quote) {
	    if (*cp == quote)
		quote = 0;
	    continue;
	}

	if (*cp == '\'' || *cp == '"')
	    quote = *cp;
	else if (*cp == '[' || *cp == '(')
	    depth += 1;
	else if (*cp == ']' || *cp == ')')
	    depth -= 1;
	else if (depth == 0 && strchr(stops, *cp))
	    return cp;
    }

    return cp;
}

/*
 * Find the next alternative of pattern cp: set *startp and *lenp to it,
 * without its whitespace or a "child::", and return where the one
 * after it starts, or NULL when there are no more.
 */
static const char *
pin_number_alt (const char *cp, const char **startp, size_t *lenp)
{
    if (cp == NULL || *cp == '\0')
	return NULL;

    const char *ep = pin_number_scan(cp, "|");
    const char *next = (*ep == '|') ? ep + 1 : ep;

    while (cp < ep && isspace((unsigned char) *cp))
	cp += 1;
    while (ep > cp && isspace((unsigned char) ep[-1]))
	ep -= 1;
    if (ep - cp > 7 && strncmp(cp, "child::", 7) == 0)
	cp += 7;

    *startp = cp;
    *lenp = ep - cp;
    return next;
}

/*
 * Return why pattern "pat" can't be used by xsl:number, or NULL if it
 * can: each alternative must be a single step on the child axis.
 */
static const char *
pin_number_pattern_bad (const char *pat)
{
    static const char *tests[] = { "node(", "text(", "comment(",
				   "processing-instruction(", NULL };
    const char *alt;
    size_t len;
    int count = 0;

    for (const char *cp = pin_number_alt(pat, &alt, &len); cp;
	    cp = pin_number_alt(cp, &alt, &len)) {
	count += 1;
	if (len == 0)
	    return "has an empty alternative";
	if (*alt == '@')
	    return "matches attributes";

	char *copy = alloca(len + 1);
	memcpy(copy, alt, len);
	copy[len] = '\0';

	if (*pin_number_scan(copy, "/") != '\0')
	    return "has more than one step";

	/* The node test is what comes before the first predicate */
	size_t tlen = pin_number_scan(copy, "[") - copy;
	char *paren = memchr(copy, '(', tlen);
	if (memmem(copy, tlen, "::", 2) != NULL)
	    return "uses an axis other than child";

	if (paren) {
	    int i;
	    for (i = 0; tests[i]; i++)
		if (strncmp(copy, tests[i], strlen(tests[i])) == 0)
		    break;
	    if (tests[i] == NULL)
		return "isn't a name or a node test";
	}
    }

    return count ? NULL : "is empty";
}

/*
 * Append to xbp, after a " | " if it isn't empty, the union of "axis"
 * (a path ending in an axis and "::") followed by each alternative of
 * pattern "pat".
 */
static void
pin_number_union (xo_buffer_t *xbp, const char *axis, const char *pat)
{
    const char *alt;
    size_t len;

    for (const char *cp = pin_number_alt(pat, &alt, &len); cp;
	    cp = pin_number_alt(cp, &alt, &len)) {
	if (!xo_buf_is_empty(xbp))
	    xo_buf_append_str(xbp, " | ");
	xo_buf_append_str(xbp, axis);
	xo_buf_append(xbp, alt, len);
    }
}

/*
 * Put in xbp the name of the nodes that xsl:number "node" runs on, if
 * the enclosing for-each's select or template's match ends in a plain
 * name step.  Returns false if it doesn't.
 */
static bool
pin_number_context_name (xmlNodePtr node, xo_buffer_t *xbp)
{
    xmlChar *expr = NULL;

    for (xmlNodePtr np = node->parent; np; np = np->parent) {
	if (np->type != XML_ELEMENT_NODE)
	    continue;

	if (pin_is_xsl(np, "for-each")) {
	    expr = xmlGetProp(np, (const xmlChar *) "select");
	    break;
	}

	if (pin_is_xsl(np, "template")) {
	    expr = xmlGetProp(np, (const xmlChar *) "match");
	    break;
	}
    }

    if (expr == NULL)
	return false;

    /* The last step, less its predicates; a union has no one name */
    bool found = false;
    const char *cp = (const char *) expr;
    if (*pin_number_scan(cp, "|") == '\0') {
	for (const char *sp = pin_number_scan(cp, "/"); *sp;
		sp = pin_number_scan(cp, "/"))
	    cp = sp + 1;

	while (isspace((unsigned char) *cp))
	    cp += 1;
	if (strncmp(cp, "child::", 7) == 0)
	    cp += 7;

	const char *ep = pin_number_scan(cp, "[");
	while (ep > cp && isspace((unsigned char) ep[-1]))
	    ep -= 1;

	found = (ep > cp && (isalpha((unsigned char) *cp) || *cp == '_'));
	for (const char *sp = cp; found && sp < ep; sp++)
	    if (!isalnum((unsigned char) *sp) && strchr("_-.:", *sp) == NULL)
		found = false;

	if (found) {
	    xo_buf_reset(xbp);
	    xo_buf_append(xbp, cp, ep - cp);
	    xo_buf_force_nul(xbp);
	}
    }

    xmlFree(expr);
    return found;
}

/*
 * Push the node-set XPath "expr" builds, for xsl:number.  Returns 0,
 * or -1 if it won't compile (reported).
 */
static int
pin_number_push (pin_op_cursor_t *cur, xo_buffer_t *xbp)
{
    xo_buf_force_nul(xbp);
    nus_op_t *push = pin_op_push_for_select(cur, xo_buf_data(xbp, 0));
    xo_buf_reset(xbp);

    return push ? 0 : -1;
}

/*
 * Compile xsl:number "node": push what PIN_OP_NUMBER pops (see
 * PIN_NUM_*), then the op.  For level="single" with the default count,
 * the counted node is the context node itself, so only its preceding
 * siblings are read, which siblings.rst's hold can stream.  The other
 * cases read other nodes' siblings (and level="any" reads everything
 * before the context node), so the whole input is kept.  Returns 0,
 * or -1 on failure (reported).
 */
static int
pin_compile_number (xmlNodePtr node, pin_op_cursor_t *cur)
{
    static const char *props[] = { "format", "grouping-separator",
				   "grouping-size" };
    pin_rulebook_t *rb = cur->poc_rb;
    nus_workspace_t *pwp = rb->prb_workspace;
    xmlChar *val = xmlGetProp(node, (const xmlChar *) "value");
    xmlChar *level = xmlGetProp(node, (const xmlChar *) "level");
    xmlChar *count = xmlGetProp(node, (const xmlChar *) "count");
    xmlChar *from = xmlGetProp(node, (const xmlChar *) "from");
    uint16_t flags = PIN_NUM_VALUE;
    xo_buffer_t xb, name;
    int rc = -1;

    xo_buf_init(&xb);
    xo_buf_init(&name);

    if (val) {
	pin_compile_src_attr(cur, node, "value");
	if (pin_op_push_for_select(cur, (const char *) val) == NULL)
	    goto done;

    } else {
	if (level == NULL || strcmp((const char *) level, "single") == 0)
	    flags = PIN_NUM_SINGLE;
	else if (strcmp((const char *) level, "multiple") == 0)
	    flags = PIN_NUM_MULTIPLE;
	else if (strcmp((const char *) level, "any") == 0)
	    flags = PIN_NUM_ANY;
	else {
	    pin_error(rb, node, "xsl:number: unknown level '%s'",
		      (const char *) level);
	    goto done;
	}

	static const char *pnames[] = { "count", "from" };
	xmlChar *pats[] = { count, from };
	for (int i = 0; i < 2; i++) {
	    const char *why = pats[i]
		? pin_number_pattern_bad((const char *) pats[i]) : NULL;
	    if (why) {
		pin_error(rb, node, "xsl:number: %s pattern '%s' %s; only "
			  "a single step, or a union of them, is supported",
			  pnames[i], (const char *) pats[i], why);
		goto done;
	    }

	    /* The nodes counted may lie anywhere before this one */
	    if (pats[i] && pin_misc_expr_tests((const char *) pats[i]))
		rb->prb_misc_all = true;
	}

	/*
	 * The default count is nodes like the context node; the op
	 * checks that, and a known name lets the paths name them.
	 * "same" means the counted node is the context node.
	 */
	bool known = pin_number_context_name(node, &name);
	const char *cpat = (const char *) count;
	bool same = false;
	if (cpat == NULL) {
	    flags |= PIN_NUM_DEFAULT;
	    cpat = known ? xo_buf_data(&name, 0) : "node()";
	    same = true;
	} else if (known) {
	    const char *alt;
	    size_t len;
	    const char *next = pin_number_alt(cpat, &alt, &len);
	    same = (next && *next == '\0' && len == strlen(xo_buf_data(&name, 0))
		    && strncmp(alt, xo_buf_data(&name, 0), len) == 0);
	}

	static const char before[]
	    = "ancestor-or-self::node()/preceding-sibling::node()"
	      "/descendant-or-self::";
	int lvl = flags & PIN_NUM_LEVEL_MASK;
	cur->poc_what = "xsl:number";
	cur->poc_nodes_only = TRUE;
	pin_compile_src_attr(cur, node, count ? "count" : "level");

	if (lvl == PIN_NUM_ANY) {
	    pin_number_union(&xb, before, cpat);
	    pin_number_union(&xb, "ancestor-or-self::", cpat);
	    if (pin_number_push(cur, &xb) < 0)
		goto done;

	} else if (lvl == PIN_NUM_SINGLE && same) {
	    /*
	     * The context matches, so it's the one numbered, and only
	     * its own siblings count.  A sibling step that names the
	     * element streams (see the siblings hold).
	     */
	    pin_number_union(&xb, "ancestor-or-self::", cpat);
	    if (pin_number_push(cur, &xb) < 0)
		goto done;
	    pin_number_union(&xb, "preceding-sibling::", cpat);
	    if (pin_number_push(cur, &xb) < 0)
		goto done;

	} else {
	    pin_number_union(&xb, "ancestor-or-self::", cpat);
	    if (pin_number_push(cur, &xb) < 0)
		goto done;
	    pin_number_union(&xb,
			     "ancestor-or-self::node()/preceding-sibling::",
			     cpat);
	    if (pin_number_push(cur, &xb) < 0)
		goto done;
	}

	if (from) {
	    flags |= PIN_NUM_FROM;
	    pin_compile_src_attr(cur, node, "from");
	    if (lvl == PIN_NUM_ANY)
		pin_number_union(&xb, before, (const char *) from);
	    pin_number_union(&xb, "ancestor-or-self::", (const char *) from);
	    if (pin_number_push(cur, &xb) < 0)
		goto done;
	}

	cur->poc_what = NULL;
	cur->poc_nodes_only = FALSE;
    }

    /*
     * The format, grouping-separator and grouping-size, split by
     * newlines.  They're AVTs, so if one has an expression, the whole
     * spec is pushed as one.  lang and letter-value are ignored, as
     * libxslt does.
     */
    bool avt = false;
    for (int i = 0; i < 3; i++) {
	xmlChar *pval = xmlGetProp(node, (const xmlChar *) props[i]);
	if (i > 0)
	    xo_buf_append(&xb, "\n", 1);
	if (pval) {
	    if (strchr((const char *) pval, '{'))
		avt = true;
	    xo_buf_append_str(&xb, (const char *) pval);
	    xmlFree(pval);
	}
    }
    xo_buf_force_nul(&xb);

    if (avt) {
	pin_compile_src_attr(cur, node, "format");
	nus_op_t *push = pin_op_new(cur, NULL);
	if (push == NULL
		|| pin_op_push_avt_value(cur, push, xo_buf_data(&xb, 0)) < 0)
	    goto done;
	flags |= PIN_NUM_SPEC;
    }

    nus_op_t *op = pin_op_new(cur, NULL);
    if (op == NULL)
	goto done;

    op->nop_type = PIN_OP_NUMBER;
    op->nop_count = flags;
    if (!avt)
	op->nop_name2 = nus_namepool_atom(pwp, xo_buf_data(&xb, 0), TRUE);
    rc = 0;

 done:
    cur->poc_what = NULL;
    cur->poc_nodes_only = FALSE;
    xo_buf_cleanup(&xb);
    xo_buf_cleanup(&name);
    if (val)
	xmlFree(val);
    if (level)
	xmlFree(level);
    if (count)
	xmlFree(count);
    if (from)
	xmlFree(from);
    return rc;
}

/*
 * Compile slax:while: a WHILE op whose pass (its nop_alt) is the test,
 * a WHILE_TEST that ends the loop when the test is false, and the
 * body.  The pass runs in a loop frame, as a for-each body does, so
 * each pass has its own scope.
 */
static void
pin_compile_while (xmlNodePtr child, pin_op_cursor_t *cur)
{
    xmlChar *test = xmlGetProp(child, (const xmlChar *) "test");
    pin_compile_src_attr(cur, child, "test");
    if (test == NULL || test[0] == '\0') {
        pin_error(cur->poc_rb, child,
                  "slax:while: missing or empty test attribute");
        if (test)
            xmlFree(test);
        return;
    }

    nus_op_t *wp = pin_op_new(cur, NULL);
    if (wp == NULL) {
        xmlFree(test);
        return;
    }
    wp->nop_type = PIN_OP_WHILE;

    pin_op_cursor_t sub = {
        .poc_nextp    = &wp->nop_alt,
        .poc_rb       = cur->poc_rb,
        .poc_src      = cur->poc_src,
        .poc_node     = child,
        .poc_report   = cur->poc_report,
        .poc_global   = cur->poc_global,
        .poc_loop     = 1,
        .poc_depth    = cur->poc_depth,
        .poc_level    = cur->poc_level,
        .poc_doc_depth = cur->poc_doc_depth,
        .poc_calls    = cur->poc_calls,
        .poc_keep     = cur->poc_keep,
        .poc_kidx     = cur->poc_kidx,
        .poc_klast    = cur->poc_klast,
        .poc_misc_none = cur->poc_misc_none,
        .poc_misc_far = cur->poc_misc_far,
        .poc_misc_lost = cur->poc_misc_lost,
        .poc_misc_global = cur->poc_misc_global,
    };
    pin_compile_ns_clone(&sub, cur);

    nus_op_t *op = pin_op_push_for_test(&sub, (const char *) test);
    xmlFree(test);
    if (op == NULL) {
        xo_free(sub.poc_ns_stack);
        return;
    }

    op = pin_op_new(&sub, NULL);
    if (op)
        op->nop_type = PIN_OP_PUSH_BOOL;
    op = op ? pin_op_new(&sub, NULL) : NULL;
    if (op == NULL) {
        xo_free(sub.poc_ns_stack);
        return;
    }
    op->nop_type = PIN_OP_WHILE_TEST;

    pin_compile_ops_r(child, &sub);
    xo_free(sub.poc_ns_stack);

    cur->poc_reach |= sub.poc_reach;
    if (sub.poc_complexity) {
        cur->poc_complexity |= sub.poc_complexity;
        wp->nop_type = PIN_OP_NONE;
    }
}

/*
 * Return TRUE if "value" (an attribute's, which may be NULL) is one of
 * the truth words "yes" or "true".
 */
static int
pin_compile_is_yes (const xmlChar *value)
{
    return value && (xmlStrEqual(value, (const xmlChar *) "yes")
                     || xmlStrEqual(value, (const xmlChar *) "true"));
}

/*
 * Compile a redirect (redirect:write, exsl:document, saxon:output) as
 * REDIRECT_OPEN, the body, and REDIRECT_CLOSE.  The file comes from
 * redirect:write's select (an expression), else a file attribute (an
 * AVT; not exsl:document's), else href (an AVT).  The element's own
 * method, indent, omit-xml-declaration and append attributes set its
 * output, as libxslt does; the stylesheet's xsl:output doesn't.
 * Returns 1 if "child" is a redirect the provider runs (compiled), or
 * 0 if it's something else.
 */
static int
pin_compile_redirect (xmlNodePtr child, pin_op_cursor_t *cur)
{
    const char *uri = (const char *) child->ns->href;
    const char *name = (const char *) child->name;
    int kind = pin_filter_redirect_kind(name, uri);

    if (kind == PIN_REDIRECT_KIND_NONE || !pin_filter_has_element(name, uri))
        return 0;

    int is_xalan = (kind == PIN_REDIRECT_KIND_XALAN);
    int is_exsl = (kind == PIN_REDIRECT_KIND_EXSLT);

    nus_workspace_t *pwp = cur->poc_rb->prb_workspace;
    xmlChar *sel = is_xalan
        ? xmlGetProp(child, (const xmlChar *) "select") : NULL;
    xmlChar *avt = NULL;
    nus_op_t *op;

    if (sel) {
        pin_compile_src_attr(cur, child, "select");
        op = pin_op_push_for_select(cur, (const char *) sel);
        xmlFree(sel);
        if (op == NULL)
            return 1;

    } else {
        const char *attr = "href";
        if (!is_exsl) {
            avt = xmlGetProp(child, (const xmlChar *) "file");
            if (avt)
                attr = "file";
        }
        if (avt == NULL)
            avt = xmlGetProp(child, (const xmlChar *) "href");
        if (avt == NULL) {
            pin_error(cur->poc_rb, child, "%s:%s: no file name",
                      child->ns->prefix ? (const char *) child->ns->prefix
                      : "", name);
            return 1;
        }

        pin_compile_src_attr(cur, child, attr);
        op = pin_op_new(cur, NULL);
        int rc = op ? pin_op_push_avt_value(cur, op, (const char *) avt) : -1;
        xmlFree(avt);
        if (rc < 0)
            return 1;
    }

    xmlChar *method = xmlGetProp(child, (const xmlChar *) "method");
    xmlChar *indent = xmlGetProp(child, (const xmlChar *) "indent");
    xmlChar *omit = xmlGetProp(child, (const xmlChar *) "omit-xml-declaration");
    xmlChar *append = xmlGetProp(child, (const xmlChar *) "append");
    unsigned flags = 0;

    if (pin_compile_is_yes(append))
        flags |= PIN_REDIRECT_APPEND;
    else if (!pin_compile_is_yes(omit))
        flags |= PIN_REDIRECT_DECL;
    if (pin_compile_is_yes(indent))
        flags |= PIN_REDIRECT_INDENT;

    op = pin_op_new(cur, NULL);
    if (op) {
        op->nop_type = PIN_OP_REDIRECT_OPEN;
        op->nop_count = flags;
        if (method && method[0])
            op->nop_name = nus_namepool_atom(pwp, (const char *) method, TRUE);
    }

    if (method)
        xmlFree(method);
    if (indent)
        xmlFree(indent);
    if (omit)
        xmlFree(omit);
    if (append)
        xmlFree(append);
    if (op == NULL)
        return 1;

    pin_compile_ops_r(child, cur);

    op = pin_op_new(cur, NULL);
    if (op)
        op->nop_type = PIN_OP_REDIRECT_CLOSE;
    return 1;
}

/*
 * Compile slax:trace: TRACE_TEST, which skips to the closing JUMP when
 * tracing is off, then the value (the select, else the body as a
 * fragment), and TRACE, which writes it.  An element with neither
 * writes nothing, as in libslax.
 */
static void
pin_compile_trace (xmlNodePtr child, pin_op_cursor_t *cur)
{
    xmlChar *sel = xmlGetProp(child, (const xmlChar *) "select");
    if (sel == NULL && child->children == NULL)
        return;

    nus_op_t *test = pin_op_new(cur, NULL);
    if (test == NULL)
        goto done;
    test->nop_type = PIN_OP_TRACE_TEST;

    if (sel) {
        pin_compile_src_attr(cur, child, "select");
        nus_op_t *push = pin_op_new(cur, NULL);
        if (push == NULL || pin_op_push_eval(cur, push, (const char *) sel) < 0)
            goto done;
        push->nop_type = PIN_OP_EVAL_VALUE;

    } else if (pin_compile_build(child, cur) < 0)
        goto done;

    nus_op_t *op = pin_op_new(cur, NULL);
    if (op == NULL)
        goto done;
    op->nop_type = PIN_OP_TRACE;

    nus_op_id_t jump_id;
    nus_op_t *jump = pin_op_new(cur, &jump_id);
    if (jump == NULL)
        goto done;
    jump->nop_type = PIN_OP_JUMP;
    test->nop_alt = jump_id;

 done:
    if (sel)
        xmlFree(sel);
}

/*
 * Compile "node", an extension element pin doesn't run.  It's an
 * instruction, not a literal result element, so it runs its
 * xsl:fallback children in order, as XSLT says.  With none, one a
 * module provides is a compile error, since pin can't run it (a
 * trial compile only notes it, and the real compile reports it).
 * One nothing provides fails if it runs, as libxslt does.
 */
static void
pin_compile_ext_unknown (xmlNodePtr node, pin_op_cursor_t *cur)
{
    nus_workspace_t *pwp = cur->poc_rb->prb_workspace;
    const char *prefix = node->ns->prefix
	? (const char *) node->ns->prefix : "";
    const char *colon = node->ns->prefix ? ":" : "";
    bool found = false;

    for (xmlNodePtr fb = node->children; fb; fb = fb->next) {
	if (!pin_is_xsl(fb, "fallback"))
	    continue;

	found = true;
	cur->poc_node = fb;
	uint32_t pop = pin_compile_ns_decls(cur, fb);
	pin_compile_ops_r(fb, cur);
	if (pop)
	    pin_compile_ns_pop(cur, pop);
    }

    if (found)
	return;

    if (pin_filter_has_element((const char *) node->name,
			       (const char *) node->ns->href)) {
	if (cur->poc_report)
	    pin_error(cur->poc_rb, node,
		      "%s%s%s: extension element not supported",
		      prefix, colon, (const char *) node->name);
	else
	    cur->poc_complexity |= (1ULL << PIN_OP_COMPLEX_EXPR);
	return;
    }

    char msg[512];
    snprintf(msg, sizeof(msg), "%s%s%s: extension element not found",
	     prefix, colon, (const char *) node->name);

    cur->poc_src = pin_src_node(cur->poc_rb, node);
    nus_op_t *fail = pin_op_new(cur, NULL);
    if (fail != NULL) {
	fail->nop_type = PIN_OP_FAIL;
	fail->nop_name = nus_namepool_atom(pwp, msg, TRUE);
    }
}

static void
pin_compile_ops_r (xmlNodePtr body_node, pin_op_cursor_t *cur)
{
    nus_workspace_t *pwp = cur->poc_rb->prb_workspace;
    uint32_t pending_ns_pop = 0;

    for (xmlNodePtr child = body_node->children; child; child = child->next) {
	if (pending_ns_pop) {
	    pin_compile_ns_pop(cur, pending_ns_pop);
	    pending_ns_pop = 0;
	}

	cur->poc_src = pin_src_node(cur->poc_rb, child);
	cur->poc_node = child;

	if (child->type == XML_ELEMENT_NODE)
	    pending_ns_pop = pin_compile_ns_decls(cur, child);

	if (child->type == XML_TEXT_NODE) {
	    if (!child->content || xmlIsBlankNode(child))
		continue;

	    nus_op_t *push = pin_op_new(cur, NULL);
	    if (push == NULL)
		return;
	    push->nop_type = PIN_OP_PUSH_STRING;
	    push->nop_name = nus_namepool_atom(pwp,
		    (const char *) child->content, TRUE);

	    nus_op_t *emit = pin_op_new(cur, NULL);
	    if (emit == NULL)
		return;
	    emit->nop_type = PIN_OP_EMIT;
	    emit->nop_count = PIN_EMIT_LITERAL;

	    /* A literal element's type rides on its first text child */
	    if (body_node->children == child)
		emit->nop_count |= xmlNodeGetDataType(body_node)
		    & PIN_EMIT_DATA_TYPE_MASK;
	    continue;
	}

	if (child->type != XML_ELEMENT_NODE)
	    continue;

	if (pin_is_slax(child, "trace")) {
	    pin_compile_trace(child, cur);
	    continue;
	}

	if (pin_is_slax(child, "while")) {
	    pin_compile_while(child, cur);
	    continue;
	}

	if (pin_is_func(child, "result")) {
	    xmlChar *sel = xmlGetProp(child, (const xmlChar *) "select");
	    pin_compile_src_attr(cur, child, "select");
	    int rc;

	    if (sel)
		rc = pin_op_push_for_select(cur, (const char *) sel) ? 0 : -1;
	    else
		rc = pin_compile_build(child, cur);
	    if (sel)
		xmlFree(sel);
	    if (rc < 0)
		return;

	    nus_op_t *result = pin_op_new(cur, NULL);
	    if (result == NULL)
		return;
	    result->nop_type = PIN_OP_RESULT;
	    continue;
	}

	if (pin_is_func(child, NULL)) {
	    pin_error(cur->poc_rb, child, "func:%s is not supported here",
		      (const char *) child->name);
	    continue;
	}

	/*
         * xsl:sort is processed by the enclosing xsl:for-each compiler;
	 * silently skip it here when encountered during body compilation.
         */
	if (pin_is_xsl(child, "sort"))
	    continue;

	if (pin_is_xsl(child, "copy-of")) {
	    xmlChar *sel = xmlGetProp(child, (const xmlChar *) "select");
	    pin_compile_src_attr(cur, child, "select");
	    const char *s = sel ? (const char *) sel : ".";
	    pin_xexpr_t *xexp = pin_xexpr_get(cur->poc_rb, s);
	    pin_pxk_t kind = pin_xexpr_kind(xexp);
	    pin_keep_note(cur, xexp);
	    pin_misc_note(cur, xexp);

	    if (kind == PXK_EMPTY) {
		pin_error(cur->poc_rb, child,
			  "xsl:copy-of: empty select attribute");
		xmlFree(sel);
		continue;
	    }

	    /*
	     * Per XSLT 1.0, copy-of of a non-node-set value inserts its
	     * string value as a text node, so a literal or number needs
	     * no node-set evaluation: compile it exactly as value-of does.
	     */
	    if (kind == PXK_LITERAL || kind == PXK_NUMBER) {
		nus_op_t *push = pin_op_new(cur, NULL);
		if (push == NULL) {
		    xmlFree(sel);
		    return;
		}
		if (kind == PXK_LITERAL) {
		    push->nop_type = PIN_OP_PUSH_STRING;
		    push->nop_name = nus_namepool_atom(pwp, xexp->px_name, TRUE);
		} else if (pin_op_set_number(cur, push, s) < 0) {
		    xmlFree(sel);
		    return;
		}
		xmlFree(sel);

		nus_op_t *emit = pin_op_new(cur, NULL);
		if (emit == NULL)
		    return;
		emit->nop_type = PIN_OP_EMIT;
		continue;
	    }

	    if (kind == PXK_COMPLEX && (xexp->px_flags & PXF_SCALAR)) {
		nus_op_t *push = pin_op_new(cur, NULL);
		if (push == NULL || pin_op_push_eval(cur, push, s) < 0) {
		    xmlFree(sel);
		    return;
		}
		xmlFree(sel);

		nus_op_t *emit = pin_op_new(cur, NULL);
		if (emit == NULL)
		    return;
		emit->nop_type = PIN_OP_EMIT;
		continue;
	    }

	    /*
	     * Anything else is an XPath expression, copied from the stack.
	     * So is an attribute: COPY_OF's own path walk finds only
	     * child elements.
	     */
	    if (kind != PXK_SELF && kind != PXK_VAR && kind != PXK_DOWN) {
		nus_op_t *push = pin_op_new(cur, NULL);
		cur->poc_copy = true;
		int rc = push ? pin_op_push_eval(cur, push, s) : -1;
		cur->poc_copy = false;
		if (rc < 0) {
		    xmlFree(sel);
		    return;
		}
		push->nop_type = PIN_OP_EVAL_VALUE;
		xmlFree(sel);

		nus_op_t *copy = pin_op_new(cur, NULL);
		if (copy == NULL)
		    return;
		copy->nop_type = PIN_OP_COPY_OF;
		copy->nop_count = 1;
		continue;
	    }

	    nus_op_t *op = pin_op_new(cur, NULL);
	    if (op == NULL) {
		if (sel)
		    xmlFree(sel);
		return;
	    }
	    op->nop_type = PIN_OP_COPY_OF;

	    /* A null name is the context node; a variable's has its "$" */
	    char *path = NULL;
	    if (kind == PXK_SELF) {
		op->nop_name = nus_name_id_null_atom();
	    } else if (kind == PXK_VAR) {
		path = xo_realloc(NULL, strlen(xexp->px_name) + 2);
		if (path) {
		    path[0] = '$';
		    strcpy(path + 1, xexp->px_name);
		}
	    } else {
		path = pin_xexpr_down_path(xexp);
	    }

	    if (kind != PXK_SELF) {
		if (path == NULL) {
		    xmlFree(sel);
		    return;
		}
		op->nop_name = nus_namepool_atom(pwp, path, TRUE);
		xo_free(path);
	    }

	    if (sel)
		xmlFree(sel);
	    continue;
	}

	if (pin_is_xsl(child, "value-of")) {
	    xmlChar *sel = xmlGetProp(child, (const xmlChar *) "select");
	    pin_compile_src_attr(cur, child, "select");
	    const char *s = sel ? (const char *) sel : ".";

	    nus_op_t *push = pin_op_new(cur, NULL);
	    if (push == NULL) {
		if (sel)
		    xmlFree(sel);
		return;
	    }

	    pin_xexpr_t *xexp = pin_xexpr_get(cur->poc_rb, s);
	    pin_keep_note(cur, xexp);

	    switch (pin_xexpr_kind(xexp)) {
	    case PXK_EMPTY:
	    case PXK_SELF:
		push->nop_type = PIN_OP_PUSH_TEXT;
		push->nop_name = nus_namepool_atom(pwp, ".", TRUE);
		break;

	    case PXK_ATTR:
		push->nop_type = PIN_OP_PUSH_ATTR;
		push->nop_name = nus_namepool_atom(pwp, xexp->px_name, TRUE);
		break;

	    case PXK_VAR:
		push->nop_type = PIN_OP_LOAD_VAR;
		push->nop_name = nus_namepool_atom(pwp, xexp->px_name, TRUE);
		break;

	    case PXK_DOWN:;
		char *path = pin_xexpr_down_path(xexp);
		if (path == NULL) {
		    xmlFree(sel);
		    return;
		}
		push->nop_type = PIN_OP_PUSH_TEXT;
		push->nop_name = nus_namepool_atom(pwp, path, TRUE);
		xo_free(path);
		break;

	    case PXK_LITERAL:
		push->nop_type = PIN_OP_PUSH_STRING;
		push->nop_name = nus_namepool_atom(pwp, xexp->px_name, TRUE);
		break;

	    case PXK_NUMBER:
		if (pin_op_set_number(cur, push, s) < 0) {
		    xmlFree(sel);
		    return;
		}
		break;

	    default:
		if (pin_op_push_eval(cur, push, s) < 0) {
		    if (sel)
			xmlFree(sel);
		    return;
		}
		break;
	    }
	    if (sel)
		xmlFree(sel);

	    nus_op_t *emit = pin_op_new(cur, NULL);
	    if (emit == NULL)
		return;
	    emit->nop_type = PIN_OP_EMIT;
	    if (pin_value_of_doe(child))
		emit->nop_count = PIN_EMIT_NOESC;
	    continue;
	}

	/*
	 * xsl:apply-templates: a select= is pushed as a node-set, as
	 * for-each does, and PIN_OP_APPLY pops it; without one, the
	 * op takes the context node's children.  xsl:sort children
	 * become the spec in nop_name2.
	 */
	if (pin_is_xsl(child, "apply-templates")) {
	    xo_buffer_t spec;
	    xo_buf_init(&spec);
	    bool sort_ok = pin_compile_sort_spec(cur->poc_rb, child, &spec,
						 cur->poc_report,
						 cur->poc_ns_stack,
						 cur->poc_ns_cur,
						 &cur->poc_reach);
	    if (!sort_ok) {
		cur->poc_complexity |= (1ULL << PIN_OP_COMPLEX_EXPR);
		xo_buf_cleanup(&spec);
		continue;
	    }

	    /* The params are staged first, since APPLY pops the select */
	    uint16_t nparam;
	    if (pin_compile_with_params(child, cur, &nparam) < 0) {
		xo_buf_cleanup(&spec);
		return;
	    }

	    xmlChar *sel = xmlGetProp(child, (const xmlChar *) "select");
	    pin_compile_src_attr(cur, child, "select");

	    /*
	     * The templates applied may read misc at or below the
	     * nodes (a graft), unless the nodes are themselves misc,
	     * which have no children
	     */
	    pin_mplace_t place = pin_misc_place_self(cur);
	    if (sel) {
		const char *s = (const char *) sel;
		nus_op_t *push = pin_op_new(cur, NULL);
		if (push == NULL) {
		    xo_buf_cleanup(&spec);
		    xmlFree(sel);
		    return;
		}

		pin_xexpr_t *xexp = pin_xexpr_get(cur->poc_rb, s);
		pin_keep_note(cur, xexp);

		char *path = (pin_xexpr_kind(xexp) == PXK_DOWN)
		    ? pin_xexpr_down_path(xexp) : NULL;
		if (path) {
		    push->nop_type = PIN_OP_PUSH_NODES;
		    push->nop_name = nus_namepool_atom(pwp, path, TRUE);
		    xo_free(path);
		    place = pin_misc_place_down(cur, xexp);
		} else if (pin_op_push_eval(cur, push, s) < 0) {
		    xo_buf_cleanup(&spec);
		    xmlFree(sel);
		    return;
		} else {
		    push->nop_type = PIN_OP_EVAL_VALUE;
		    place = cur->poc_mplace;
		}

		if (pin_select_misc_only(cur->poc_rb, xexp))
		    place.pmp_how = PIN_MPLACE_NONE;
	    }

	    nus_op_t *apply = pin_op_new(cur, NULL);
	    if (apply == NULL) {
		xo_buf_cleanup(&spec);
		if (sel)
		    xmlFree(sel);
		return;
	    }
	    apply->nop_type = PIN_OP_APPLY;
	    apply->nop_count = (sel ? PIN_APPLY_POP : PIN_APPLY_CHILDREN)
		| (nparam << PIN_APPLY_PARAM_SHIFT);
	    if (sel)
		xmlFree(sel);

	    xmlChar *mode = xmlGetProp(child, (const xmlChar *) "mode");
	    if (mode) {
		apply->nop_name = nus_namepool_atom(pwp, (const char *) mode, TRUE);
		xmlFree(mode);
	    }
	    pin_misc_graft(cur, PIN_GRAFT_APPLY, place, apply->nop_name);
	    pin_reads_call_note(cur->poc_rb, PCE_MODE, apply->nop_name);
	    if (!xo_buf_is_empty(&spec)) {
		xo_buf_force_nul(&spec);
		apply->nop_name2 = nus_namepool_atom(pwp, xo_buf_data(&spec, 0),
						    TRUE);
	    }
	    xo_buf_cleanup(&spec);

	    pin_compile_apply_builtin(cur->poc_rb);
	    continue;
	}

	/*
	 * xsl:apply-imports: run the context node's best rule below the
	 * current template's import precedence, in its mode (nop_name;
	 * nop_count holds the precedence).  As in libxslt, that's any
	 * lower precedence, not just the template's own imports.  The
	 * rule may read the node's subtree, so the template keeps it.
	 * In a template that has a name, the current template rule is
	 * the call's, found at run time (PIN_AI_CALLER), so its mode
	 * could be any.  Where there's never a current template rule
	 * (a for-each, a global, a function), xsltproc fails at run
	 * time; here it's a compile error.
	 */
	if (pin_is_xsl(child, "apply-imports")) {
	    pin_rulebook_t *rb = cur->poc_rb;
	    bool caller = rb->prb_ai_caller;

	    if ((!rb->prb_ai_ok && !caller) || cur->poc_loop
		    || cur->poc_global) {
		if (cur->poc_report)
		    pin_error(rb, child, "xsl:apply-imports: there's no "
			      "current template rule here");
		continue;
	    }

	    bool bad_child = false;
	    for (xmlNodePtr gc = child->children; gc; gc = gc->next) {
		if (gc->type == XML_ELEMENT_NODE) {
		    if (cur->poc_report)
			pin_error(rb, gc, "xsl:apply-imports: element %s "
				  "isn't allowed here", (const char *) gc->name);
		    bad_child = true;
		}
	    }
	    if (bad_child)
		continue;

	    nus_op_t *ai = pin_op_new(cur, NULL);
	    if (ai == NULL)
		return;
	    ai->nop_type = PIN_OP_APPLY_IMPORTS;
	    cur->poc_reach |= XO_REACH_SUBTREE;
	    if (caller) {
		ai->nop_count = PIN_AI_CALLER;
		pin_misc_graft(cur, PIN_GRAFT_ANY, pin_misc_place_self(cur),
			       nus_name_id_null_atom());
		pin_reads_call_note(rb, PCE_ANY_MODE, nus_name_id_null_atom());
	    } else {
		ai->nop_name = rb->prb_ai_mode;
		ai->nop_count = (uint16_t) rb->prb_ai_prec;
		pin_misc_graft(cur, PIN_GRAFT_APPLY, pin_misc_place_self(cur),
			       rb->prb_ai_mode);
		pin_reads_call_note(rb, PCE_MODE, rb->prb_ai_mode);
	    }

	    pin_compile_apply_builtin(rb);
	    continue;
	}

	/*
	 * xsl:if -> PUSH_* + PUSH_BOOL + IF + body + JUMP (join point).
	 *
	 *   IF  nop_next -> [first body op]   nop_alt -> JUMP
	 *   [body ops]  last nop_next -> JUMP
	 *   JUMP nop_next -> [continuation]
	 *
	 * The JUMP is allocated after the body so the cursor naturally
	 * chains the last body op to it.  IF.nop_alt is backpatched here.
	 */
	if (pin_is_xsl(child, "if")) {
	    xmlChar *test = xmlGetProp(child, (const xmlChar *) "test");
	    pin_compile_src_attr(cur, child, "test");
	    if (test == NULL || test[0] == '\0') {
		pin_error(cur->poc_rb, child, "xsl:if: missing or empty test attribute");
		if (test)
		    xmlFree(test);
		continue;
	    }

	    if (pin_op_push_for_test(cur, (const char *) test) == NULL) {
		xmlFree(test);
		return;
	    }
	    xmlFree(test);

	    nus_op_t *push_bool = pin_op_new(cur, NULL);
	    if (push_bool == NULL)
		return;
	    push_bool->nop_type = PIN_OP_PUSH_BOOL;

	    nus_op_id_t bid_if;
	    nus_op_t *bip_if = pin_op_new(cur, &bid_if);
	    if (bip_if == NULL)
		return;
	    bip_if->nop_type = PIN_OP_IF;

	    pin_compile_ops_r(child, cur);

	    nus_op_id_t bid_jump;
	    nus_op_t *bip_jump = pin_op_new(cur, &bid_jump);
	    if (bip_jump == NULL)
		return;
	    bip_jump->nop_type = PIN_OP_JUMP;

	    bip_if->nop_alt = bid_jump;
	    continue;
	}

	/*
	 * xsl:choose -> chain of (PUSH_* + PUSH_BOOL + IF + when-body + GOTO),
	 * optional JUMP + otherwise-body, and a final JUMP join point.
	 *
	 * Each IF.nop_alt is backpatched to the next IF (false chain).
	 * The last IF.nop_alt points to the otherwise entry or the join JUMP.
	 * All GOTO.nop_alt fields are backpatched to the join JUMP.
	 */
	if (pin_is_xsl(child, "choose")) {
	    nus_op_id_t *gotos = NULL;
	    int n_gotos = 0, gotos_size = 0;
	    nus_op_id_t bid_last_if = nus_op_id_null_atom();
	    xmlNodePtr otherwise_node = NULL;

	    for (xmlNodePtr wc = child->children; wc; wc = wc->next) {
		if (wc->type != XML_ELEMENT_NODE)
		    continue;
		if (pin_is_xsl(wc, "otherwise")) {
		    otherwise_node = wc;
		    continue;
		}
		if (!pin_is_xsl(wc, "when"))
		    continue;

		xmlChar *test = xmlGetProp(wc, (const xmlChar *) "test");
		if (test == NULL || test[0] == '\0') {
		    pin_error(cur->poc_rb, wc, "xsl:when: missing or empty test attribute");
		    if (test)
			xmlFree(test);
		    continue;
		}

		cur->poc_src = pin_src_attr(cur->poc_rb, wc, "test");
		/* Save nextp so we can recover the id of the first push op below */
		nus_op_id_t *saved_nextp = cur->poc_nextp;

		/* The when's own namespaces are in scope for its test */
		uint32_t when_ns = pin_compile_ns_decls(cur, wc);
		if (pin_op_push_for_test(cur, (const char *) test) == NULL) {
		    xmlFree(test);
		    return;
		}
		xmlFree(test);
		nus_op_id_t bid_when_start = *saved_nextp; /* id of the push op */

		nus_op_t *push_bool = pin_op_new(cur, NULL);
		if (push_bool == NULL)
		    return;
		push_bool->nop_type = PIN_OP_PUSH_BOOL;

		nus_op_id_t bid_if;
		nus_op_t *bip_if = pin_op_new(cur, &bid_if);
		if (bip_if == NULL)
		    return;
		bip_if->nop_type = PIN_OP_IF;

		/*
		 * Backpatch previous IF's false chain to the START of this
		 * when-branch evaluation (the push op), not to the IF itself.
		 * Jumping directly to the IF would skip the push and leave a
		 * stale value on the stack.
		 */
		if (!nus_op_id_is_null(bid_last_if)) {
		    nus_op_t *prev_if = pin_op_addr(cur->poc_rb, bid_last_if);
		    if (prev_if)
			prev_if->nop_alt = bid_when_start;
		}
		bid_last_if = bid_if;

		pin_compile_ops_r(wc, cur);
		pin_compile_ns_pop(cur, when_ns);

		if (n_gotos >= gotos_size) {
		    int newsize = gotos_size ? gotos_size * 2 : 4;
		    nus_op_id_t *ng = xo_realloc(gotos, newsize * sizeof(*gotos));
		    if (ng == NULL) {
			xo_free(gotos);
			return;
		    }
		    gotos = ng;
		    gotos_size = newsize;
		}
		nus_op_id_t bid_goto;
		nus_op_t *bip_goto = pin_op_new(cur, &bid_goto);
		if (bip_goto == NULL) {
		    xo_free(gotos);
		    return;
		}
		bip_goto->nop_type = PIN_OP_GOTO;
		gotos[n_gotos] = bid_goto;
		n_gotos += 1;

		/*
		 * A false test skips the pop above, so it goes to one of
		 * its own, which falls through to what follows.
		 */
		if (when_ns) {
		    nus_op_id_t bid_pop;
		    nus_op_t *pop = pin_op_new(cur, &bid_pop);
		    if (pop == NULL) {
			xo_free(gotos);
			return;
		    }
		    pop->nop_type = PIN_OP_NS_POP;
		    pop->nop_count = when_ns;

		    nus_op_t *when_if = pin_op_addr(cur->poc_rb, bid_if);
		    if (when_if)
			when_if->nop_alt = bid_pop;
		    bid_last_if = nus_op_id_null_atom();
		}
	    }

	    if (otherwise_node != NULL) {
		cur->poc_src = pin_src_node(cur->poc_rb, otherwise_node);
		nus_op_id_t bid_oth;
		nus_op_t *bip_oth = pin_op_new(cur, &bid_oth);
		if (bip_oth == NULL)
		    return;
		bip_oth->nop_type = PIN_OP_JUMP;

		if (!nus_op_id_is_null(bid_last_if)) {
		    nus_op_t *last_if = pin_op_addr(cur->poc_rb, bid_last_if);
		    if (last_if)
			last_if->nop_alt = bid_oth;
		}
		uint32_t oth_ns = pin_compile_ns_decls(cur, otherwise_node);
		pin_compile_ops_r(otherwise_node, cur);
		pin_compile_ns_pop(cur, oth_ns);
	    }

	    nus_op_id_t bid_join;
	    nus_op_t *bip_join = pin_op_new(cur, &bid_join);
	    if (bip_join == NULL) {
		xo_free(gotos);
		return;
	    }
	    bip_join->nop_type = PIN_OP_JUMP;

	    if (otherwise_node == NULL && !nus_op_id_is_null(bid_last_if)) {
		nus_op_t *last_if = pin_op_addr(cur->poc_rb, bid_last_if);
		if (last_if)
		    last_if->nop_alt = bid_join;
	    }
	    for (int i = 0; i < n_gotos; i++) {
		nus_op_t *bip_g = pin_op_addr(cur->poc_rb, gotos[i]);
		if (bip_g)
		    bip_g->nop_alt = bid_join;
	    }
	    xo_free(gotos);
	    continue;
	}

	if (pin_is_xsl(child, "for-each")) {
	    xmlChar *sel = xmlGetProp(child, (const xmlChar *) "select");
	    pin_compile_src_attr(cur, child, "select");
	    if (sel == NULL) {
		pin_error(cur->poc_rb, child, "xsl:for-each: missing select attribute");
		continue;
	    }
	    const char *s = (const char *) sel;

	    /*
	     * A downward element path ("a", "a/b/c") is walked by
	     * pin_op_for_each itself, over the retained subtree.  A loop
	     * that can stream never gets here: the template is taken by
	     * pin_template_stream_foreach() first.  Any other select is an
	     * XPath expression, run by PIN_OP_EVAL_VALUE, whose node-set the
	     * for-each takes from the value stack.
	     */
	    pin_xexpr_t *xexp = pin_xexpr_get(cur->poc_rb, s);
	    char *walk = (pin_xexpr_kind(xexp) == PXK_DOWN)
		? pin_xexpr_down_path(xexp) : NULL;

	    /* Collect xsl:sort children into a newline-separated spec string */
	    xo_buffer_t spec;
	    xo_buf_init(&spec);
	    bool sort_ok = pin_compile_sort_spec(cur->poc_rb, child, &spec,
						 cur->poc_report,
						 cur->poc_ns_stack,
						 cur->poc_ns_cur,
						 &cur->poc_reach);

	    if (!sort_ok) {
		cur->poc_complexity |= (1ULL << PIN_OP_COMPLEX_EXPR);
		xo_buf_cleanup(&spec);
		xo_free(walk);
		xmlFree(sel);
		continue;
	    }

	    /*
	     * The items' level below the template's context: a walked
	     * path's named steps, or what the reach walk found.  An
	     * unknown level is taken as the template's context's own.
	     */
	    int item_depth = cur->poc_depth;
	    uint32_t item_kidx = cur->poc_kidx;
	    pin_mplace_t place = { .pmp_how = PIN_MPLACE_NONE };
	    if (walk) {
		place = pin_misc_place_down(cur, xexp);
		item_depth += xexp->px_step_count;
		if (cur->poc_keep) {
		    /* Note the path, as pin_keep_note would, but not whole */
		    const char *names[XO_REACH_NAMES_MAX];
		    int known = pin_keep_context(cur, names);
		    bool whole = (known != cur->poc_depth);

		    for (int i = 0; !whole && i < xexp->px_step_count; i++) {
			if (known >= XO_REACH_NAMES_MAX)
			    break;
			names[known] = xexp->px_steps[i];
			known += 1;
		    }
		    item_kidx = pin_keep_add(cur->poc_keep, names, known,
					     whole);
		}
	    } else {
		nus_op_t *push = pin_op_new(cur, NULL);
		if (push == NULL || pin_op_push_eval(cur, push, s) < 0) {
		    xo_buf_cleanup(&spec);
		    xmlFree(sel);
		    return;
		}
		push->nop_type = PIN_OP_EVAL_VALUE;
		item_depth = (cur->poc_level > 0) ? cur->poc_level : 0;
		item_kidx = cur->poc_klast;
		place = cur->poc_mplace;
	    }

	    /* A sort key is measured from the template, so keep the items */
	    if (cur->poc_keep && !cur->poc_keep->pkb_misc_only
		    && !xo_buf_is_empty(&spec))
		cur->poc_keep->pkb_nodes[item_kidx].pkn_all = true;

	    /*
	     * Where the items lie decides where the body's misc reads
	     * land.  A streamed for-each's keep-set needs item_kidx as
	     * it is, so items it can't place are taken to be anywhere.
	     */
	    bool misc_none = cur->poc_misc_none;
	    bool misc_far = cur->poc_misc_far;
	    bool misc_lost = cur->poc_misc_lost;
	    nus_name_id_t misc_global = cur->poc_misc_global;
	    if (cur->poc_keep) {
		if (place.pmp_how == PIN_MPLACE_NONE)
		    misc_none = true;
		else if (place.pmp_how == PIN_MPLACE_FAR)
		    misc_far = true;
		else if (place.pmp_how == PIN_MPLACE_GLOBAL)
		    misc_global = place.pmp_global;
		else if (place.pmp_how == PIN_MPLACE_BELOW) {
		    if (cur->poc_keep->pkb_misc_only) {
			misc_lost = true;
			item_kidx = place.pmp_idx;
		    } else
			misc_far = true;
		}
	    }

	    nus_op_t *fe = pin_op_new(cur, NULL);
	    if (fe == NULL) {
		xo_buf_cleanup(&spec);
		xo_free(walk);
		xmlFree(sel);
		continue;
	    }
	    fe->nop_type = PIN_OP_FOR_EACH;
	    if (walk)
		fe->nop_name = nus_namepool_atom(pwp, walk, TRUE);
	    else
		fe->nop_count = 1;
	    xo_free(walk);
	    if (!xo_buf_is_empty(&spec)) {
		xo_buf_force_nul(&spec);
		fe->nop_name2 = nus_namepool_atom(pwp, xo_buf_data(&spec, 0), TRUE);
	    }
	    xo_buf_cleanup(&spec);
	    xmlFree(sel);

	    /* Compile body into independent sub-sequence at fe->nop_alt */
	    pin_op_cursor_t sub = {
		.poc_nextp    = &fe->nop_alt,
		.poc_rb       = cur->poc_rb,
		.poc_src      = cur->poc_src,
		.poc_complexity = 0,
		.poc_report   = cur->poc_report,
		.poc_global   = cur->poc_global,
		.poc_loop     = 1,
		.poc_depth    = item_depth,
		.poc_doc_depth = cur->poc_doc_depth,
		.poc_calls    = cur->poc_calls,
		.poc_keep     = cur->poc_keep,
		.poc_kidx     = item_kidx,
		.poc_misc_none = misc_none,
		.poc_misc_far = misc_far,
		.poc_misc_lost = misc_lost,
		.poc_misc_global = misc_global,
	    };
	    pin_compile_ns_clone(&sub, cur);
	    pin_compile_ops_r(child, &sub);
	    xo_free(sub.poc_ns_stack);

	    /* The body's reach is measured from the template's context */
	    cur->poc_reach |= sub.poc_reach;
	    if (sub.poc_complexity) {
		cur->poc_complexity |= sub.poc_complexity;
		fe->nop_type = PIN_OP_NONE;
	    }
	    continue;
	}

	/*
	 * xsl:variable name="x" select="expr"  -- compile expr, emit STORE_VAR.
	 * xsl:variable name="x">text body</xsl:variable> -- push literal text.
	 * xsl:variable name="x">content</xsl:variable> -- build a fragment.
	 */
	if (pin_is_xsl(child, "variable")) {
	    xmlChar *vname = xmlGetProp(child, (const xmlChar *) "name");
	    if (vname == NULL || vname[0] == '\0') {
		pin_error(cur->poc_rb, child,
			  "xsl:variable: missing or empty name attribute");
		if (vname)
		    xmlFree(vname);
		continue;
	    }

	    xmlChar *sel = xmlGetProp(child, (const xmlChar *) "select");
	    const char *expr = (const char *) sel;
	    int rc = 0;

	    pin_compile_src_attr(cur, child, sel ? "select" : "name");
	    pin_xexpr_t *xexp = expr ? pin_xexpr_get(cur->poc_rb, expr) : NULL;
	    cur->poc_mplace = pin_misc_place_select(cur, xexp);
	    if (pin_xexpr_kind(xexp) == PXK_SELF) {
		/* The context node itself, so "$x/@a" can step from it */
		pin_keep_note(cur, xexp);
		nus_op_t *push = pin_op_new(cur, NULL);
		if (push == NULL)
		    rc = -1;
		else
		    push->nop_type = PIN_OP_PUSH_NODE;
	    } else if (expr) {
		if (pin_op_push_for_select(cur, expr) == NULL)
		    rc = -1;
	    } else if (pin_has_element_child(child)) {
		rc = pin_compile_build_as(child, cur,
				!xmlHasProp(child, (const xmlChar *) "mutable"));
	    } else {
		/*
		 * An mvar with no initial value is an empty string, as
		 * libslax makes it.
		 */
		rc = pin_compile_push_text(child, cur);
	    }

	    /* A body builds a fragment, which isn't input */
	    pin_misc_bind(cur, (const char *) vname, expr ? cur->poc_mplace
			  : (pin_mplace_t) { .pmp_how = PIN_MPLACE_NONE });

	    uint32_t flags = expr ? 0 : pin_compile_own_flag(child);
	    if (rc == 0)
		rc = pin_compile_store_var(cur, (const char *) vname,
					   PIN_OP_STORE_VAR, flags);

	    if (sel)
		xmlFree(sel);
	    xmlFree(vname);
	    if (rc < 0)
		return;
	    continue;
	}

	if (pin_is_slax(child, "append-to-variable")
		|| pin_is_slax(child, "set-variable")) {
	    if (pin_compile_mvar_update(child, cur,
			pin_is_slax(child, "append-to-variable")) < 0)
		return;
	    continue;
	}

	/*
	 * xsl:param name="x" [select="expr"]
	 *
	 * LOAD_PARAM("x") pushes [value, bool]; IF branches on bool.
	 * If param was passed: STORE_VAR("x") binds value, GOTO skips default.
	 * If not passed: DISCARD null, evaluate default expr, STORE_VAR("x").
	 * JUMP is the join point reached by both paths.  With no
	 * select, the default is the body, as for a variable.
	 */
	if (pin_is_xsl(child, "param")) {
	    xmlChar *pname = xmlGetProp(child, (const xmlChar *) "name");
	    if (pname == NULL || pname[0] == '\0') {
		pin_error(cur->poc_rb, child, "xsl:param: missing or empty name attribute");
		if (pname)
		    xmlFree(pname);
		continue;
	    }
	    nus_name_id_t pnid = nus_namepool_atom(pwp, (const char *) pname, TRUE);
	    xmlChar *psel = xmlGetProp(child, (const xmlChar *) "select");
	    pin_compile_src_attr(cur, child, psel ? "select" : "name");

	    nus_op_t *load = pin_op_new(cur, NULL);
	    if (load == NULL) {
		xmlFree(pname);
		if (psel)
		    xmlFree(psel);
		return;
	    }
	    load->nop_type = PIN_OP_LOAD_PARAM;
	    load->nop_name = pnid;

	    /* IF + true-branch + GOTO + false-branch + JUMP */
	    nus_op_t *bip_bool = pin_op_new(cur, NULL);
	    if (bip_bool == NULL) {
		xmlFree(pname);
		xmlFree(psel);
		return;
	    }
	    bip_bool->nop_type = PIN_OP_PUSH_BOOL;

	    nus_op_id_t bid_if;
	    nus_op_t *bip_if = pin_op_new(cur, &bid_if);
	    if (bip_if == NULL) {
		xmlFree(pname);
		xmlFree(psel);
		return;
	    }
	    bip_if->nop_type = PIN_OP_IF;

	    /* True branch: param was provided, value is top of stack */
	    nus_op_t *store_true = pin_op_new(cur, NULL);
	    if (store_true == NULL) {
		xmlFree(pname);
		xmlFree(psel);
		return;
	    }
	    store_true->nop_type = PIN_OP_STORE_VAR;
	    store_true->nop_name = pnid;

	    nus_op_id_t bid_goto;
	    nus_op_t *bip_goto = pin_op_new(cur, &bid_goto);
	    if (bip_goto == NULL) {
		xmlFree(pname);
		xmlFree(psel);
		return;
	    }
	    bip_goto->nop_type = PIN_OP_GOTO;

	    /* False branch: discard null, evaluate default, bind */
	    nus_op_t *discard = pin_op_new(cur, NULL);
	    if (discard == NULL) {
		xmlFree(pname);
		xmlFree(psel);
		return;
	    }
	    discard->nop_type = PIN_OP_DISCARD;

	    /* The default is the select, else the body (maybe empty) */
	    if (psel == NULL || psel[0] == '\0') {
		int rc = pin_has_element_child(child)
		    ? pin_compile_build_as(child, cur, true)
		    : pin_compile_push_text(child, cur);
		if (rc < 0) {
		    xmlFree(pname);
		    if (psel)
			xmlFree(psel);
		    return;
		}
	    } else {
		const char *s = (const char *) psel;

		nus_op_t *push_def = pin_op_new(cur, NULL);
		if (push_def == NULL) {
		    xmlFree(pname);
		    xmlFree(psel);
		    return;
		}
		pin_xexpr_t *xexp = pin_xexpr_get(cur->poc_rb, s);
		pin_keep_note(cur, xexp);

		switch (pin_xexpr_kind(xexp)) {
		case PXK_LITERAL:
		    push_def->nop_type = PIN_OP_PUSH_STRING;
		    push_def->nop_name = nus_namepool_atom(pwp, xexp->px_name,
							  TRUE);
		    break;

		case PXK_ATTR:
		    push_def->nop_type = PIN_OP_PUSH_ATTR;
		    push_def->nop_name = nus_namepool_atom(pwp, xexp->px_name,
							  TRUE);
		    break;

		case PXK_VAR:
		    push_def->nop_type = PIN_OP_LOAD_VAR;
		    push_def->nop_name = nus_namepool_atom(pwp, xexp->px_name,
							  TRUE);
		    break;

		case PXK_SELF:
		    push_def->nop_type = PIN_OP_PUSH_TEXT;
		    push_def->nop_name = nus_namepool_atom(pwp, ".", TRUE);
		    break;

		case PXK_DOWN:;
		    char *path = pin_xexpr_down_path(xexp);
		    if (path == NULL) {
			xmlFree(pname);
			xmlFree(psel);
			return;
		    }
		    push_def->nop_type = PIN_OP_PUSH_NODES;
		    push_def->nop_name = nus_namepool_atom(pwp, path, TRUE);
		    xo_free(path);
		    break;

		case PXK_NUMBER:
		    if (pin_op_set_number(cur, push_def, s) < 0) {
			xmlFree(pname);
			xmlFree(psel);
			return;
		    }
		    break;
		default:
		    if (pin_op_push_eval(cur, push_def, s) < 0) {
			xmlFree(pname);
			xmlFree(psel);
			return;
		    }
		    break;
		}
	    }

	    nus_op_t *store_def = pin_op_new(cur, NULL);
	    if (store_def == NULL) {
		xmlFree(pname);
		xmlFree(psel);
		return;
	    }
	    store_def->nop_type = PIN_OP_STORE_VAR;
	    store_def->nop_name = pnid;

	    /* A value passed in may be any nodes */
	    pin_misc_bind(cur, (const char *) pname,
			  (pin_mplace_t) { .pmp_how = PIN_MPLACE_FAR });

	    nus_op_id_t bid_join;
	    nus_op_t *bip_join = pin_op_new(cur, &bid_join);
	    if (bip_join == NULL) {
		xmlFree(pname);
		xmlFree(psel);
		return;
	    }
	    bip_join->nop_type = PIN_OP_JUMP;

	    /*
	     * Backpatch branches:
	     *   IF.nop_alt   -> DISCARD (false branch: param not provided)
	     *   GOTO.nop_alt -> JUMP (join after true branch)
	     * bip_goto->nop_next was set when DISCARD was allocated above.
	     */
	    (void) bid_if;
	    bip_if->nop_alt   = bip_goto->nop_next;
	    bip_goto->nop_alt = bid_join;

	    xmlFree(pname);
	    if (psel)
		xmlFree(psel);
	    continue;
	}

	/*
	 * xsl:call-template name="x" -- possibly with xsl:with-param children.
	 * Compile each with-param as: [value expr] + WITH_PARAM("name").
	 * Then emit CALL("x") with nop_count = number of with-param children.
	 */
	if (pin_is_xsl(child, "call-template")) {
	    xmlChar *tname = xmlGetProp(child, (const xmlChar *) "name");
	    if (tname == NULL || tname[0] == '\0') {
		pin_error(cur->poc_rb, child,
			  "xsl:call-template: missing or empty name attribute");
		if (tname)
		    xmlFree(tname);
		continue;
	    }

	    uint16_t nparam;
	    if (pin_compile_with_params(child, cur, &nparam) < 0) {
		xmlFree(tname);
		return;
	    }

	    nus_op_t *call_op = pin_op_new(cur, NULL);
	    if (call_op == NULL) {
		xmlFree(tname);
		return;
	    }
	    call_op->nop_type  = PIN_OP_CALL;
	    call_op->nop_name  = nus_namepool_atom(pwp, (const char *) tname, TRUE);
	    call_op->nop_count = nparam;
	    pin_rulebook_pending_call_add(cur->poc_rb, call_op->nop_name,
					 &cur->poc_src);
	    pin_reads_call_note(cur->poc_rb, PCE_NAMED, call_op->nop_name);
	    if (cur->poc_calls)
		pin_call_reach(cur, child, call_op->nop_name, tname);
	    else
		pin_misc_graft(cur, PIN_GRAFT_CALL, pin_misc_place_self(cur),
			       call_op->nop_name);
	    xmlFree(tname);
	    continue;
	}

	/* xsl:element -> [optional push] + ELEMENT_OPEN + body + ELEMENT_CLOSE */
	if (pin_is_xsl(child, "element")) {
	    xmlChar *ename = xmlGetProp(child, (const xmlChar *) "name");
	    if (ename == NULL) {
		pin_warn(cur->poc_rb, child, "xsl:element: missing name attribute");
		continue;
	    }
	    pin_compile_src_attr(cur, child, "name");
	    const char *estr = (const char *) ename;
	    nus_name_id_t tag_id = nus_name_id_null_atom();
	    if (strchr(estr, '{') == NULL) {
		/* Literal name: store directly in ELEMENT_OPEN, no push needed */
		tag_id = nus_namepool_atom(pwp, estr, TRUE);
	    } else {
		/* AVT name: push it; ELEMENT_OPEN (null tag_id) pops it */
		nus_op_t *ps = pin_op_new(cur, NULL);
		if (ps == NULL || pin_op_push_avt_value(cur, ps, estr) < 0) {
		    xmlFree(ename);
		    return;
		}
	    }
	    int ns = pin_compile_push_ns(child, cur);
	    nus_op_t *open_op = (ns < 0) ? NULL : pin_op_new(cur, NULL);
	    if (open_op == NULL) {
		xmlFree(ename);
		return;
	    }
	    open_op->nop_type = PIN_OP_ELEMENT_OPEN;
	    open_op->nop_name = tag_id;
	    open_op->nop_count = ns;
	    pin_compile_ops_r(child, cur);
	    nus_op_t *close_op = pin_op_new(cur, NULL);
	    if (close_op == NULL) {
		xmlFree(ename);
		return;
	    }
	    close_op->nop_type = PIN_OP_ELEMENT_CLOSE;
	    xmlFree(ename);
	    continue;
	}

	/* xsl:attribute -> value expr on stack + EMIT_ATTRIB(name) */
	if (pin_is_xsl(child, "attribute")) {
	    xmlChar *aname = xmlGetProp(child, (const xmlChar *) "name");
	    if (aname == NULL) {
		pin_warn(cur->poc_rb, child, "xsl:attribute: missing name attribute");
		continue;
	    }
	    pin_compile_src_attr(cur, child, "name");
	    /* A computed name (an AVT) is pushed under the value */
	    bool avt_name = (strchr((const char *) aname, '{') != NULL);
	    if (avt_name) {
		nus_op_t *np = pin_op_new(cur, NULL);
		if (np == NULL
			|| pin_op_push_avt_value(cur, np,
						 (const char *) aname) < 0) {
		    xmlFree(aname);
		    return;
		}
	    }

	    int ns = pin_compile_push_ns(child, cur);

	    /*
	     * The value is the string value of the body: text alone is
	     * pushed as it is, anything else is built as a fragment.
	     */
	    int rc = (ns < 0) ? -1 : pin_has_element_child(child)
		    ? pin_compile_build(child, cur)
		    : pin_compile_push_text(child, cur);
	    if (rc < 0) {
		xmlFree(aname);
		return;
	    }

	    nus_op_t *ea_op = pin_op_new(cur, NULL);
	    if (ea_op == NULL) {
		xmlFree(aname);
		return;
	    }
	    ea_op->nop_type = PIN_OP_EMIT_ATTRIB;
	    ea_op->nop_count = ns;
	    ea_op->nop_name = avt_name ? nus_name_id_null_atom()
		: nus_namepool_atom(pwp, (const char *) aname, TRUE);
	    xmlFree(aname);
	    continue;
	}

	/* xsl:text -> PUSH_STRING + EMIT */
	if (pin_is_xsl(child, "text")) {
	    xo_buffer_t tbuf;
	    xo_buf_init(&tbuf);
	    for (xmlNodePtr tc = child->children; tc; tc = tc->next) {
		if (tc->type == XML_TEXT_NODE && tc->content)
		    xo_buf_append_str(&tbuf, (const char *) tc->content);
	    }
	    if (!xo_buf_is_empty(&tbuf)) {
		xo_buf_force_nul(&tbuf);
		nus_op_t *push = pin_op_new(cur, NULL);
		if (push == NULL) {
		    xo_buf_cleanup(&tbuf);
		    return;
		}
		push->nop_type = PIN_OP_PUSH_STRING;
		push->nop_name = nus_namepool_atom(pwp, xo_buf_data(&tbuf, 0), TRUE);

		nus_op_t *emit = pin_op_new(cur, NULL);
		if (emit == NULL) {
		    xo_buf_cleanup(&tbuf);
		    return;
		}
		emit->nop_type = PIN_OP_EMIT;
		emit->nop_count = PIN_EMIT_LITERAL;
		if (pin_value_of_doe(child))
		    emit->nop_count |= PIN_EMIT_NOESC;
	    }
	    xo_buf_cleanup(&tbuf);
	    continue;
	}

	/* xsl:copy -> PIN_OP_COPY_OPEN + children + PIN_OP_COPY_CLOSE */
	if (pin_is_xsl(child, "copy")) {
	    nus_op_id_t bid_open;
	    nus_op_t *op = pin_op_new(cur, &bid_open);
	    if (op == NULL)
		return;
	    op->nop_type = PIN_OP_COPY_OPEN;
	    pin_compile_ops_r(child, cur);
	    nus_op_id_t bid_close;
	    nus_op_t *cop = pin_op_new(cur, &bid_close);
	    if (cop == NULL)
		return;
	    cop->nop_type = PIN_OP_COPY_CLOSE;
	    op = pin_op_addr(cur->poc_rb, bid_open);
	    if (op)
		op->nop_alt = bid_close;
	    continue;
	}

	/* xsl:message -> PIN_OP_MESSAGE_OPEN + children + PIN_OP_MESSAGE_CLOSE */
	if (pin_is_xsl(child, "message")) {
	    xmlChar *term = xmlGetProp(child, (const xmlChar *) "terminate");
	    nus_op_t *op = pin_op_new(cur, NULL);
	    if (op != NULL)
		op->nop_type = PIN_OP_MESSAGE_OPEN;
	    pin_compile_ops_r(child, cur);
	    nus_op_t *cop = pin_op_new(cur, NULL);
	    if (cop != NULL) {
		cop->nop_type = PIN_OP_MESSAGE_CLOSE;
		if (term && xmlStrcmp(term, (const xmlChar *) "yes") == 0)
		    cop->nop_name = nus_namepool_atom(pwp, "yes", TRUE);
	    }
	    if (term)
		xmlFree(term);
	    continue;
	}

	/* xsl:comment -> PIN_OP_COMMENT_OPEN + children + PIN_OP_COMMENT_CLOSE */
	if (pin_is_xsl(child, "comment")) {
	    nus_op_t *op = pin_op_new(cur, NULL);
	    if (op != NULL)
		op->nop_type = PIN_OP_COMMENT_OPEN;
	    pin_compile_ops_r(child, cur);
	    nus_op_t *cop = pin_op_new(cur, NULL);
	    if (cop != NULL)
		cop->nop_type = PIN_OP_COMMENT_CLOSE;
	    continue;
	}

	/* xsl:processing-instruction -> PIN_OP_PI_OPEN + children + PIN_OP_PI_CLOSE */
	if (pin_is_xsl(child, "processing-instruction")) {
	    xmlChar *piname = xmlGetProp(child, (const xmlChar *) "name");
	    pin_compile_src_attr(cur, child, "name");
	    nus_op_t *op = pin_op_new(cur, NULL);
	    if (op != NULL) {
		op->nop_type = PIN_OP_PI_OPEN;
		if (piname && piname[0])
		    op->nop_name = nus_namepool_atom(pwp,
						    (const char *) piname, TRUE);
	    }
	    if (piname)
		xmlFree(piname);
	    pin_compile_ops_r(child, cur);
	    nus_op_t *cop = pin_op_new(cur, NULL);
	    if (cop != NULL)
		cop->nop_type = PIN_OP_PI_CLOSE;
	    continue;
	}

	/* xsl:number: see pin_compile_number() */
	if (pin_is_xsl(child, "number")) {
	    if (pin_compile_number(child, cur) < 0)
		return;
	    continue;
	}

	/*
	 * xsl:fallback runs only for an extension element pin doesn't
	 * run (below); anywhere else it does nothing.
	 */
	if (pin_is_xsl(child, "fallback"))
	    continue;

	/* Other xsl:* instructions not yet handled */
	if (pin_is_xsl(child, NULL)) {
	    pin_warn(cur->poc_rb, child, "xsl:%s: element not supported",
		     child->name);
	    continue;
	}

	if (pin_is_extension_element(child)) {
	    if (pin_compile_redirect(child, cur))
		continue;
	    pin_compile_ext_unknown(child, cur);
	    continue;
	}

	/* Literal element: EMIT_OPEN, recurse into children, EMIT_CLOSE */
	{
	    nus_name_id_t tag_id = nus_namepool_atom(pwp,
		    (const char *) child->name, TRUE);

	    nus_op_t *open_op = pin_op_new(cur, NULL);
	    if (open_op == NULL)
		return;
	    open_op->nop_type = PIN_OP_EMIT_OPEN;
	    open_op->nop_name = tag_id;
	    open_op->nop_prefix = pin_compile_lre_prefix(cur->poc_rb, child);

	    /*
	     * Capture namespace declarations and attributes, keeping
	     * their order.  The declarations and static attrs before the
	     * first AVT go in open_op->nop_name2.  From the first AVT on,
	     * each attr is a push (PUSH_STRING, or the AVT's value) and an
	     * EMIT_ATTRIB after EMIT_OPEN.  nop_count is set to 1 on EMIT_OPEN
	     * when those follow, so that pin_op_emit_open forces
	     * PIA_SAVE_ATTRIB mode.
	     */
	    {
		xo_buffer_t abuf;
		xo_buf_init(&abuf);
		bool has_avt = false;
		xmlAttrPtr first_avt = NULL;

		pin_compile_lre_ns(cur->poc_rb, child, &abuf);

		for (xmlAttrPtr ap = child->properties; ap; ap = ap->next) {
		    if (pin_is_xsl_attrib(ap))
			continue;

		    const char *aval = (ap->children && ap->children->content)
			? (const char *) ap->children->content : "";
		    if (strchr(aval, '{')) {
			has_avt = true;
			first_avt = ap;
			break;
		    }
		    nus_output_append_attrib(&abuf, nus_namepool_string(pwp,
					pin_compile_attrib_name(cur->poc_rb, ap)),
					aval);
		}
		if (!xo_buf_is_empty(&abuf)) {
		    xo_buf_force_nul(&abuf);
		    open_op->nop_name2 = nus_namepool_atom(pwp,
						 xo_buf_data(&abuf, 0), TRUE);
		}
		if (has_avt)
		    open_op->nop_count = 1;
		xo_buf_cleanup(&abuf);

		/* Emit a push and EMIT_ATTRIB for each attr from the first AVT */
		if (has_avt) {
		    for (xmlAttrPtr ap = first_avt; ap; ap = ap->next) {
			if (pin_is_xsl_attrib(ap))
			    continue;

			const char *aval = (ap->children && ap->children->content)
			    ? (const char *) ap->children->content : "";
			nus_name_id_t aname_id = nus_namepool_atom(pwp,
							(const char *) ap->name, TRUE);

			cur->poc_src = pin_src_attrp(cur->poc_rb, child, ap);
			nus_op_t *push_op = pin_op_new(cur, NULL);
			if (push_op == NULL)
			    return;

			if (pin_op_push_avt_value(cur, push_op, aval) < 0)
			    return;

			nus_op_t *attr_op = pin_op_new(cur, NULL);
			if (attr_op == NULL)
			    return;
			attr_op->nop_type = PIN_OP_EMIT_ATTRIB;
			attr_op->nop_name = aname_id;
			const char *aprefix
			    = pin_ns_alias_prefix(cur->poc_rb, ap->ns);
			if (aprefix) {
			    const char *ahref = (const char *) ap->ns->href;
			    (void) pin_ns_alias(cur->poc_rb, ap->ns, &ahref);
			    attr_op->nop_prefix = nus_namepool_atom(pwp,
					aprefix, TRUE);
			    attr_op->nop_name2 = nus_namepool_atom(pwp,
					ahref, TRUE);
			}
		    }
		}
	    }

	    pin_compile_ops_r(child, cur);

	    nus_op_t *close_op = pin_op_new(cur, NULL);
	    if (close_op == NULL)
		return;
	    close_op->nop_type = PIN_OP_EMIT_CLOSE;
	    close_op->nop_name = tag_id;
	}
    }

    if (pending_ns_pop)
	pin_compile_ns_pop(cur, pending_ns_pop);
}

/*
 * Compile the template body rooted at body_node into a PIN_OP_* sequence
 * in the rulebook's prb_ops pool.  'report' is non-zero to report a sort
 * key that won't compile as an error; without it, the key just sets a
 * complexity bit, for a caller trying a compile it can do without.
 * 'doc_depth' is the depth in the document of the node reach is
 * measured from, or -1 if unknown.  'keep', if non-NULL, collects what
 * a loop body reads below its item.  'depth' is how many levels the
 * context lies below the node reach is measured from, and 'kidx' is
 * the context's node in 'keep'.  Returns the id of the first op, or
 * the null id for an empty body.
 */
static nus_op_id_t
pin_compile_ops_depth (xmlNodePtr body_node, pin_rulebook_t *rb,
		       nus_srcfile_id_t src_file_id, uint64_t *complexity_out,
		       xo_eval_reach_t *reach_out, int report, int doc_depth,
		       pin_keep_build_t *keep, int depth, uint32_t kidx)
{
    nus_op_id_t head = nus_op_id_null_atom();

    /*
     * A node with no children at all can never produce a single op, so
     * skip straight to "no ops" rather than seeding namespace bindings
     * that nothing will use: that seeding emits real PIN_OP_NS_PUSH/POP
     * ops of its own, which would otherwise turn an empty body into a
     * non-null (but functionally inert) op sequence.
     */
    if (body_node->children == NULL) {
	if (complexity_out)
	    *complexity_out = 0;
	if (reach_out)
	    *reach_out = XO_REACH_SELF;
	return head;
    }

    /* Only a trial compile measures its callees' reach */
    pin_call_seen_t calls = { .pcs_count = 0 };
    pin_op_cursor_t cur = {
	.poc_nextp = &head,
	.poc_rb = rb,
	.poc_src = { .nsl_file = nus_srcfile_index(src_file_id) },
	.poc_complexity = 0,
	.poc_report = report,
	.poc_depth = depth,
	.poc_doc_depth = doc_depth,
	.poc_calls = report ? NULL : &calls,
	.poc_keep = keep,
	.poc_kidx = kidx,
    };

    uint32_t seeded = pin_compile_ns_seed(body_node, &cur);
    pin_compile_ops_r(body_node, &cur);
    if (seeded)
	pin_compile_ns_pop(&cur, seeded);
    xo_free(cur.poc_ns_stack);
    xo_free(calls.pcs_name);
    xo_free(calls.pcs_kidx);
    xo_free(calls.pcs_depth);

    if (complexity_out)
	*complexity_out = cur.poc_complexity;
    if (reach_out)
	*reach_out = cur.poc_reach;
    return head;
}

/*
 * Compile a body whose context is the node reach is measured from
 */
static nus_op_id_t
pin_compile_ops (xmlNodePtr body_node, pin_rulebook_t *rb,
		 nus_srcfile_id_t src_file_id, uint64_t *complexity_out,
		 xo_eval_reach_t *reach_out, int report, int doc_depth,
		 pin_keep_build_t *keep)
{
    return pin_compile_ops_depth(body_node, rb, src_file_id, complexity_out,
				 reach_out, report, doc_depth, keep, 0, 0);
}

/*
 * Match patterns.  pin_compile_template parses a pattern once, with
 * pin_xexpr_get, and splits it into its "|" alternatives with
 * xo_eval_union_alts.  Each alternative is described by
 * xo_eval_path_steps: its priority, its last node test, whether it's
 * a root pattern, and whether the dispatch can take it by name all
 * come from its steps.
 */

#define PIN_MATCH_ALTS_MAX 64	/* Alternatives in one match pattern */
#define PIN_MATCH_PREDS_MAX 16	/* Predicates looked at on one step */

/* The walk state for pin_match_has_prefix and pin_match_positional */
typedef struct pin_match_walk_s {
    struct xo_xparse_data_s *pmw_xdp; /* Parse data of the pattern */
    bool pmw_prefix;		/* Saw a prefixed name test */
    bool pmw_position;		/* Saw position() or last() */
} pin_match_walk_t;

/*
 * Return the default priority of one match pattern alternative (XSLT
 * 5.5): 0 for a name, -0.25 for "p:*" or "*:name" (as XSLT 2.0 gives
 * it), -0.5 for "*" or a node-type test, and 0.5 for anything with
 * more than one step or a predicate.
 */
static float
pin_match_priority (struct xo_xparse_data_s *xdp, ssize_t alt)
{
    xo_eval_step_t step;
    int abs = FALSE;
    ssize_t count = xo_eval_path_steps(xdp, alt, &step, 1, &abs);

    if (count != 1 || abs || step.xes_pred_count)
	return 0.5f;
    if (step.xes_axis != XO_AXIS_CHILD && step.xes_axis != XO_AXIS_ATTRIBUTE)
	return 0.5f;

    switch (step.xes_ntest) {
    case XO_NTEST_NAME:
	return 0.0f;

    case XO_NTEST_STAR:
	return step.xes_prefix ? -0.25f : -0.5f;

    case XO_NTEST_NAME_ANY_NS:
        return -0.25f;

    case XO_NTEST_PI:		/* processing-instruction('target') */
	return step.xes_name ? 0.0f : -0.5f;

    default:
	return -0.5f;
    }
}

/*
 * Return the node test (XO_NTEST_*) of the last step of one match
 * pattern alternative, or 0 if it has none.
 */
static xo_eval_ntest_t
pin_match_last_ntest (struct xo_xparse_data_s *xdp, ssize_t alt)
{
    xo_eval_step_t steps[PIN_XEXPR_STEPS_MAX];
    int abs = FALSE;
    ssize_t count = xo_eval_path_steps(xdp, alt, steps,
				       PIN_XEXPR_STEPS_MAX, &abs);

    if (count <= 0 || count > PIN_XEXPR_STEPS_MAX)
	return 0;

    return steps[count - 1].xes_ntest;
}

/*
 * Return true if select 'xexp' gives only misc nodes, whose templates
 * have no children to read
 */
static bool
pin_select_misc_only (pin_rulebook_t *rb, const pin_xexpr_t *xexp)
{
    if (xexp == NULL || xexp->px_root < 0)
	return false;

    struct xo_xparse_data_s *xdp
	= xo_filter_xparse_data(NULL, pin_rulebook_get_eval_filter(rb));
    xo_eval_ntest_t ntest = pin_match_last_ntest(xdp, xexp->px_root);

    return ntest == XO_NTEST_COMMENT || ntest == XO_NTEST_PI;
}

/*
 * Return the depth in the document of the node a match pattern
 * alternative's template runs on, when the pattern fixes it: 0 for
 * "/" (the document node), 1 for "/name" (the root element, whose
 * name goes in *namep), and -1 otherwise.
 */
static int
pin_match_root_depth (struct xo_xparse_data_s *xdp, ssize_t alt,
		      const char **namep)
{
    xo_eval_step_t step;
    int abs = FALSE;
    ssize_t count = xo_eval_path_steps(xdp, alt, &step, 1, &abs);

    *namep = NULL;
    if (!abs)
	return -1;
    if (count == 0)
	return 0;

    if (count == 1 && step.xes_axis == XO_AXIS_CHILD
	    && step.xes_ntest == XO_NTEST_NAME && step.xes_prefix == NULL
	    && step.xes_pred_count == 0
	    && !(step.xes_flags & XESF_DESCENDANT)) {
	*namep = step.xes_name;
	return 1;
    }

    return -1;
}

/*
 * Return the name of a pattern alternative's last step when it's a
 * plain child element name ("t", "a/t", "t[1]"), or NULL.  Its
 * element's siblings are then known by name.
 */
static const char *
pin_match_last_name (struct xo_xparse_data_s *xdp, ssize_t alt)
{
    xo_eval_step_t steps[PIN_XEXPR_STEPS_MAX];
    int abs = FALSE;
    ssize_t count = xo_eval_path_steps(xdp, alt, steps,
				       PIN_XEXPR_STEPS_MAX, &abs);

    if (count <= 0 || count > PIN_XEXPR_STEPS_MAX)
	return NULL;

    xo_eval_step_t *stepp = &steps[count - 1];
    if (stepp->xes_axis != XO_AXIS_CHILD || stepp->xes_ntest != XO_NTEST_NAME
	    || stepp->xes_prefix != NULL || stepp->xes_name == NULL)
	return NULL;

    return stepp->xes_name;
}

/*
 * Return TRUE when a pattern alternative's last step is on the
 * attribute axis ("@k", "a/@*").
 */
static int
pin_match_last_attrib (struct xo_xparse_data_s *xdp, ssize_t alt)
{
    xo_eval_step_t steps[PIN_XEXPR_STEPS_MAX];
    int abs = FALSE;
    ssize_t count = xo_eval_path_steps(xdp, alt, steps,
				       PIN_XEXPR_STEPS_MAX, &abs);

    if (count <= 0 || count > PIN_XEXPR_STEPS_MAX)
	return FALSE;

    return (steps[count - 1].xes_axis == XO_AXIS_ATTRIBUTE);
}

/* xo_eval_walk callback: note a location path with a prefixed name */
static int
pin_match_prefix_fn (void *opaque, const xo_eval_walk_t *xewp)
{
    pin_match_walk_t *pmwp = opaque;

    if (xewp->xew_kind != XO_EVAL_WALK_LPATH)
	return 0;

    xo_eval_step_t steps[PIN_XEXPR_STEPS_MAX];
    int abs = FALSE;
    ssize_t count = xo_eval_path_steps(pmwp->pmw_xdp, xewp->xew_node, steps,
				       PIN_XEXPR_STEPS_MAX, &abs);
    if (count > PIN_XEXPR_STEPS_MAX)
	count = PIN_XEXPR_STEPS_MAX;

    for (ssize_t i = 0; i < count; i++) {
	if (steps[i].xes_prefix)
	    pmwp->pmw_prefix = true;
    }

    return 0;
}

/*
 * Does a match pattern alternative hold a prefixed name test ("p:foo",
 * "p:*", "@p:x"), in a step or a predicate's path?  A prefixed
 * function call doesn't count.
 */
static bool
pin_match_has_prefix (struct xo_xparse_data_s *xdp, ssize_t alt)
{
    pin_match_walk_t pmw = {
	.pmw_xdp = xdp,
    };

    (void) xo_eval_walk(xdp, alt, pin_match_prefix_fn, &pmw);
    return pmw.pmw_prefix;
}

/* xo_eval_walk callback: note a call to position() or last() */
static int
pin_match_position_fn (void *opaque, const xo_eval_walk_t *xewp)
{
    pin_match_walk_t *pmwp = opaque;

    if (xewp->xew_kind == XO_EVAL_WALK_CALL
	    && (strcmp(xewp->xew_func, "position") == 0
		|| strcmp(xewp->xew_func, "last") == 0))
	pmwp->pmw_position = true;

    return 0;
}

/*
 * Does a predicate of a match pattern alternative need its step's
 * place among its siblings?  A number ("[2]") does, and so does one
 * that calls position() or last().  The live filter can't count
 * siblings.  The retained matcher (xo_eval_compile_pattern) counts a
 * predicate as positional more often, but it runs in a retained
 * subtree, where the siblings are kept.  With 'early', only the
 * steps before the last are looked at: those are the ancestors.
 */
static bool
pin_match_positional (struct xo_xparse_data_s *xdp, ssize_t alt, bool early)
{
    xo_eval_step_t steps[PIN_XEXPR_STEPS_MAX];
    int abs = FALSE;
    ssize_t count = xo_eval_path_steps(xdp, alt, steps,
				       PIN_XEXPR_STEPS_MAX, &abs);
    if (count > PIN_XEXPR_STEPS_MAX)
	count = PIN_XEXPR_STEPS_MAX;
    if (early && count > 0)
	count -= 1;

    for (ssize_t i = 0; i < count; i++) {
	ssize_t preds[PIN_MATCH_PREDS_MAX];
	ssize_t pred_count = xo_eval_step_preds(xdp, &steps[i], preds,
						PIN_MATCH_PREDS_MAX);
	if (pred_count > PIN_MATCH_PREDS_MAX)
	    pred_count = PIN_MATCH_PREDS_MAX;

	for (ssize_t j = 0; j < pred_count; j++) {
	    xo_eval_expr_info_t xex;
	    if (xo_eval_expr_info(xdp, preds[j], &xex) == 0
		    && xex.xex_kind == XO_EKIND_NUMBER)
		return true;

	    pin_match_walk_t pmw = {
		.pmw_xdp = xdp,
	    };
	    (void) xo_eval_walk(xdp, preds[j], pin_match_position_fn, &pmw);
	    if (pmw.pmw_position)
		return true;
	}
    }

    return false;
}

/*
 * Return what a match pattern alternative's predicates read, as seen
 * from the matched element, with *whyp saying why it's
 * XO_REACH_OTHER.  The last step's predicates run on the element
 * itself.  The steps before it are its parent and ancestors: reading
 * one of them is the spine, and a step down from one is outside the
 * element's subtree.
 */
static xo_eval_reach_t
pin_match_reach (struct xo_xparse_data_s *xdp, ssize_t alt,
		 const char **whyp)
{
    xo_eval_step_t steps[PIN_XEXPR_STEPS_MAX];
    int abs = FALSE;
    ssize_t count = xo_eval_path_steps(xdp, alt, steps,
				       PIN_XEXPR_STEPS_MAX, &abs);
    xo_eval_reach_t reach = 0;

    if (count > PIN_XEXPR_STEPS_MAX)
	count = PIN_XEXPR_STEPS_MAX;

    for (ssize_t i = 0; i < count; i++) {
	ssize_t preds[PIN_MATCH_PREDS_MAX];
	ssize_t pred_count = xo_eval_step_preds(xdp, &steps[i], preds,
						PIN_MATCH_PREDS_MAX);
	if (pred_count > PIN_MATCH_PREDS_MAX)
	    pred_count = PIN_MATCH_PREDS_MAX;

	for (ssize_t j = 0; j < pred_count; j++) {
	    const char *why = NULL;
	    xo_eval_reach_t pred_reach = xo_eval_reach(xdp, preds[j], TRUE,
						       &why, NULL, NULL);

	    if (i != count - 1) {	/* An ancestor's predicate */
		if ((pred_reach & XO_REACH_SUBTREE)
			&& !(pred_reach & XO_REACH_OTHER)) {
		    pred_reach |= XO_REACH_OTHER;
		    why = "a step down from an ancestor";
		}
		pred_reach = (pred_reach & XO_REACH_OTHER) | XO_REACH_SPINE;
	    }

	    if ((pred_reach & XO_REACH_OTHER) && !(reach & XO_REACH_OTHER))
		*whyp = why;
	    reach |= pred_reach;
	}
    }

    return reach;
}

/*
 * The calls in a pattern whose prefix is bound at the template, with
 * the "{uri}local" name each gets.
 */
typedef struct pin_pattern_call_s {
    ssize_t ppc_node;		/* The call's node */
    char *ppc_name;		/* Its "{uri}local" name */
} pin_pattern_call_t;

typedef struct pin_pattern_calls_s {
    xmlNodePtr ppcs_tmpl;	/* The template, for its bindings */
    pin_pattern_call_t *ppcs_calls; /* Calls found */
    uint32_t ppcs_calls_count;	/* Number in use */
    uint32_t ppcs_calls_max;	/* Allocated size */
} pin_pattern_calls_t;

/* Callback for xo_eval_walk: record a call whose prefix is in scope */
static int
pin_compile_pattern_call (void *opaque, const xo_eval_walk_t *xewp)
{
    pin_pattern_calls_t *ppcsp = opaque;

    if (xewp->xew_kind != XO_EVAL_WALK_CALL || xewp->xew_func == NULL)
	return 0;

    const char *func = xewp->xew_func;
    const char *colon = strchr(func, ':');
    if (colon == NULL || colon == func)
	return 0;

    size_t plen = (size_t) (colon - func);
    char *prefix = alloca(plen + 1);
    memcpy(prefix, func, plen);
    prefix[plen] = '\0';

    xmlNsPtr ns = xmlSearchNs(ppcsp->ppcs_tmpl->doc, ppcsp->ppcs_tmpl,
			      (const xmlChar *) prefix);
    if (ns == NULL || ns->href == NULL)	/* Left for pdo_resolve_prefix */
	return 0;

    if (ppcsp->ppcs_calls_count >= ppcsp->ppcs_calls_max) {
	uint32_t new_max = ppcsp->ppcs_calls_max
	    ? ppcsp->ppcs_calls_max * 2 : 4;
	pin_pattern_call_t *np = xo_realloc(ppcsp->ppcs_calls,
					 new_max * sizeof(*np));
	if (np == NULL)
	    return -1;

	ppcsp->ppcs_calls = np;
	ppcsp->ppcs_calls_max = new_max;
    }

    const char *href = (const char *) ns->href;
    size_t len = strlen(href) + strlen(colon + 1) + 3;
    char *name = xo_realloc(NULL, len);
    if (name == NULL)
	return -1;

    snprintf(name, len, "{%s}%s", href, colon + 1);

    pin_pattern_call_t *ppcp = &ppcsp->ppcs_calls[ppcsp->ppcs_calls_count];
    ppcp->ppc_node = xewp->xew_node;
    ppcp->ppc_name = name;
    ppcsp->ppcs_calls_count += 1;
    return 0;
}

/* Free what pin_compile_pattern_call recorded */
static void
pin_compile_pattern_calls_clean (pin_pattern_calls_t *ppcsp)
{
    for (uint32_t i = 0; i < ppcsp->ppcs_calls_count; i++)
	xo_free(ppcsp->ppcs_calls[i].ppc_name);
    xo_free(ppcsp->ppcs_calls);
    ppcsp->ppcs_calls = NULL;
    ppcsp->ppcs_calls_count = ppcsp->ppcs_calls_max = 0;
}

/*
 * Return the alternative 'alt' with each call whose prefix is bound
 * at 'tmpl' named "{uri}local".  libxo compiles a pattern's predicate
 * in its own filter, where only the name reaches pin, so the URI has
 * to travel in the name.  The parse is shared by every template with
 * the same text, so a pattern with such a call gets its own copy.
 * Returns 'alt' itself when nothing needs it, or -1 on failure.
 */
static ssize_t
pin_compile_pattern_calls (struct xo_xparse_data_s *xdp, xmlNodePtr tmpl,
			   ssize_t alt)
{
    pin_pattern_calls_t calls = { .ppcs_tmpl = tmpl };

    if (xo_eval_walk(xdp, alt, pin_compile_pattern_call, &calls) != 0) {
	pin_compile_pattern_calls_clean(&calls);
	return -1;
    }

    if (calls.ppcs_calls_count == 0)
	return alt;

    /* Walk the copy, so the nodes found are the copy's */
    pin_compile_pattern_calls_clean(&calls);

    ssize_t copy = xo_eval_copy_tree(xdp, alt);
    if (copy < 0)
	return -1;

    if (xo_eval_walk(xdp, copy, pin_compile_pattern_call, &calls) != 0) {
	pin_compile_pattern_calls_clean(&calls);
	return -1;
    }

    /* Renaming can move the walk's strings, so it waits until now */
    ssize_t rc = copy;
    for (uint32_t i = 0; i < calls.ppcs_calls_count; i++) {
	pin_pattern_call_t *ppcp = &calls.ppcs_calls[i];
	if (xo_eval_set_func_name(xdp, ppcp->ppc_node, ppcp->ppc_name) < 0)
	    rc = -1;
    }

    pin_compile_pattern_calls_clean(&calls);
    return rc;
}

/* Return the number of namespace bindings in scope at 'node' */
static uint32_t
pin_compile_ns_count (xmlNodePtr node)
{
    uint32_t count = 0;

    for (xmlNodePtr np = node; np; np = np->parent)
	for (xmlNsPtr ns = np->nsDef; ns; ns = ns->next)
	    count += 1;

    return count;
}

/*
 * Fill 'ns_map' (pin_compile_ns_count() entries) with the bindings in
 * scope at 'node', inner ones last, so a search from the end finds
 * the nearest.
 */
static void
pin_compile_ns_fill (pin_rulebook_t *rb, xmlNodePtr node,
		     nus_ns_map_t *ns_map, uint32_t ns_count)
{
    uint32_t ns_cur = ns_count;

    for (xmlNodePtr np = node; np; np = np->parent) {
	uint32_t first = ns_cur;
	for (xmlNsPtr ns = np->nsDef; ns; ns = ns->next)
	    first -= 1;

	uint32_t slot = first;
	for (xmlNsPtr ns = np->nsDef; ns; ns = ns->next) {
	    ns_map[slot].nnm_prefix = ns->prefix
		? nus_namepool_atom(rb->prb_workspace,
				    (const char *) ns->prefix, TRUE)
		: nus_name_id_null_atom();
	    ns_map[slot].nnm_uri = ns->href
		? nus_namepool_atom(rb->prb_workspace,
				    (const char *) ns->href, TRUE)
		: nus_name_id_null_atom();
	    slot += 1;
	}
	ns_cur = first;
    }
}

/*
 * Compile one alternative of a match pattern ('alt' in the eval
 * filter's parse data) into the rulebook's pattern list, so op
 * dispatch's apply-templates can find it.  One that can't be used
 * gets a warning; the filter still streams it.
 */
static void
pin_compile_match_pat (pin_rulebook_t *rb, xmlNodePtr tmpl,
		       pin_xexpr_t *xexp, ssize_t alt, nus_name_id_t mode_id,
		       nus_rule_id_t rid, float priority, int16_t import_prec)
{
    const char *pattern = xexp->px_text;

    /* The bindings in scope at the template, inner ones last */
    uint32_t ns_count = pin_compile_ns_count(tmpl);
    nus_ns_map_t ns_map[ns_count ?: 1];
    pin_compile_ns_fill(rb, tmpl, ns_map, ns_count);

    xo_filter_t *xfp = pin_rulebook_get_eval_filter(rb);
    struct xo_xparse_data_s *xdp = xo_filter_xparse_data(NULL, xfp);
    xo_filter_data_t *dp = xo_filter_get_data_ptr(xfp);
    xo_filter_data_ops_t *ops = xo_filter_get_data_ops(xfp);

    bool positional = pin_match_positional(xdp, alt, false);

    /*
     * A positional predicate on the last step only needs the
     * element's siblings, which are kept until their parent closes
     * (prb_sib_names).
     */
    const char *sib_name = NULL;
    if (positional && !pin_match_positional(xdp, alt, true))
	sib_name = pin_match_last_name(xdp, alt);

    /* Templates aren't applied to attributes, so don't match them */
    int attrib = pin_match_last_attrib(xdp, alt);

    pin_filter_set_compile_ns(xfp, ns_map, ns_count);
    pin_filter_clear_compile_error();
    xo_eval_prog_t *progp = attrib ? NULL
	: xo_eval_compile_pattern(xdp, alt, dp, ops);
    if (progp == NULL) {
	const char *why = attrib ? "templates for attributes aren't supported"
	    : pin_filter_last_compile_error();
	pin_warn(rb, tmpl, "xsl:template match \"%s\": %s; apply-templates in "
		 "a retained subtree won't find it", pattern,
		 why ? why : "a pattern that doesn't compile");
	nus_rule_t *prp = pin_rulebook_rule(rb, rid);
	if (prp)
	    prp->nr_flags |= PRF_TREE_PAT_FAIL;
	return;
    }

    uint32_t idx = pin_rulebook_eval_prog_add(rb, progp, ns_map, ns_count);
    if (idx == UINT32_MAX) {
	xo_eval_prog_destroy(progp);
	return;
    }
    nus_srcloc_t loc = pin_src_attr(rb, tmpl, "match");
    pin_eval_set_src(rb, idx, &loc, pattern);

    const char *reach_why = NULL;
    xo_eval_reach_t reach = pin_match_reach(xdp, alt, &reach_why);

    /* A positional step reads its siblings; said below */
    if ((reach & XO_REACH_OTHER) && !positional) {
	pin_warn(rb, tmpl, "xsl:template match \"%s\": a predicate "
		 "reaches outside the element's subtree and ancestors "
		 "(%s); the whole input will be buffered", pattern,
		 reach_why ? reach_why : "unknown");
	rb->prb_retain_all = true;
    }

    /* The live filter can't count an element's siblings */
    if (positional && sib_name != NULL && !(reach & XO_REACH_OTHER)) {
	if (pin_rulebook_sib_add(rb, nus_namepool_atom(rb->prb_workspace,
						       sib_name, TRUE)) < 0)
	    rb->prb_retain_all = true;
	pin_compile_apply_builtin(rb);

    } else if (positional) {
	pin_warn(rb, tmpl, "xsl:template match \"%s\": a positional predicate "
		 "needs the element's siblings; the whole input will be "
		 "buffered", pattern);
	rb->prb_retain_all = true;
    }

    /* The live filters know only an element's local name */
    if (pin_match_has_prefix(xdp, alt)) {
	pin_warn(rb, tmpl, "xsl:template match \"%s\": a prefixed name test "
		 "needs the node's namespace; the whole input will be "
		 "buffered", pattern);
	rb->prb_retain_all = true;
    }

    pin_rulebook_match_pat_add(rb, mode_id, rid, priority, import_prec, idx);

    switch (pin_match_last_ntest(xdp, alt)) {
    case XO_NTEST_TEXT:
	rb->prb_node_pats = true;
	pin_text_mode_add(rb, mode_id);
	break;

    case XO_NTEST_NODE:
	rb->prb_node_pats = true;
	pin_text_mode_add(rb, mode_id);
	pin_misc_mode_add(rb, mode_id);
	break;

    case XO_NTEST_COMMENT:
    case XO_NTEST_PI:
	rb->prb_node_pats = true;
	pin_misc_mode_add(rb, mode_id);
	break;

    default:
	break;
    }
}

/*
 * Register one alternative of a template's match with the
 * apply-templates dispatch: a bare element name goes in the name
 * table, anything else in the pattern list.
 */
static void
pin_compile_apply_add (pin_rulebook_t *rb, xmlNodePtr tmpl,
		       pin_xexpr_t *xexp, ssize_t alt, nus_name_id_t mode_id,
		       nus_rule_id_t rid, float priority, int16_t import_prec)
{
    struct xo_xparse_data_s *xdp
	= xo_filter_xparse_data(NULL, pin_rulebook_get_eval_filter(rb));
    xo_eval_step_t step;
    int abs = FALSE;
    ssize_t count = xo_eval_path_steps(xdp, alt, &step, 1, &abs);

    if (count == 1 && !abs && step.xes_axis == XO_AXIS_CHILD
	    && step.xes_ntest == XO_NTEST_NAME && step.xes_prefix == NULL
	    && step.xes_pred_count == 0) {
	nus_name_id_t match_id = nus_namepool_atom(rb->prb_workspace,
						   step.xes_name, TRUE);
	if (!nus_name_id_is_null(match_id))
	    pin_rulebook_apply_add(rb, match_id, mode_id, rid, priority,
				  import_prec);
	return;
    }

    pin_compile_match_pat(rb, tmpl, xexp, alt, mode_id, rid, priority,
			  import_prec);
}

/*
 * Do these ops read the context node's content?  For a global, whose
 * context is the document node, that means the input.  Expressions are
 * covered by their reach; this catches the ops that walk nodes without
 * one.  A call is assumed to read, since the template may.
 */
static bool
pin_ops_read_input (pin_rulebook_t *rb, nus_op_id_t head)
{
    for (nus_op_id_t oid = head; !nus_op_id_is_null(oid); ) {
	nus_op_t *opp = pin_op_addr(rb, oid);
	if (opp == NULL)
	    break;

	switch (opp->nop_type) {
	case PIN_OP_APPLY:
	case PIN_OP_APPLY_IMPORTS:
	case PIN_OP_PUSH_NODE:
	case PIN_OP_PUSH_TEXT:
	case PIN_OP_PUSH_NODES:
	case PIN_OP_FOR_EACH:
	case PIN_OP_COPY_OF:
	case PIN_OP_CALL:
	case PIN_OP_NUMBER:
	    return true;

	case PIN_OP_WHILE:
	    if (pin_ops_read_input(rb, opp->nop_alt))
		return true;
	    break;
	}

	oid = opp->nop_next;
    }

    return false;
}

/*
 * Do these ops run a template (call-template or apply-templates)?
 */
static int
pin_ops_call_out (pin_rulebook_t *rb, nus_op_id_t head)
{
    for (nus_op_id_t oid = head; !nus_op_id_is_null(oid); ) {
        nus_op_t *opp = pin_op_addr(rb, oid);
        if (opp == NULL)
            break;

        switch (opp->nop_type) {
        case PIN_OP_APPLY:
        case PIN_OP_APPLY_IMPORTS:
        case PIN_OP_CALL:
            return TRUE;

        case PIN_OP_WHILE:
            if (pin_ops_call_out(rb, opp->nop_alt))
                return TRUE;
            break;
        }

        oid = opp->nop_next;
    }

    return FALSE;
}

/*
 * Return the index + 1 of the declaration of global "nid", or 0.
 */
static uint32_t
pin_gdecl_find (pin_rulebook_t *rb, nus_name_id_t nid)
{
    for (uint32_t i = 0; i < rb->prb_gdecl_count; i++) {
        if (nus_name_id_equal(rb->prb_gdecls[i].pgd_name, nid))
            return i + 1;
    }

    return 0;
}

static void pin_late_build_drop (pin_keep_build_t **kbpp);

/*
 * Claim global "nid" for the declaration "child" at import precedence
 * "prec": return its record's index + 1, emptied for the new
 * declaration, or 0 when one of higher precedence is already kept (or
 * there's no memory).  Imports compile before the module that imports
 * them, but not in precedence order, so the order alone can't decide.
 * Equal precedence keeps the later one.
 */
static uint32_t
pin_gdecl_claim (pin_rulebook_t *rb, nus_name_id_t nid, int16_t prec,
                 xmlNodePtr child)
{
    uint32_t idx = pin_gdecl_find(rb, nid);
    if (idx == 0) {
        if (rb->prb_gdecl_count == rb->prb_gdecl_max) {
            uint32_t newmax = rb->prb_gdecl_max ? rb->prb_gdecl_max * 2 : 8;
            pin_global_decl_t *newp = xo_realloc(rb->prb_gdecls,
                                                 newmax * sizeof(*newp));
            if (newp == NULL)
                return 0;

            rb->prb_gdecls = newp;
            rb->prb_gdecl_max = newmax;
        }

        idx = rb->prb_gdecl_count + 1;
        memset(&rb->prb_gdecls[idx - 1], 0, sizeof(rb->prb_gdecls[0]));
        rb->prb_gdecl_count += 1;

    } else if (rb->prb_gdecls[idx - 1].pgd_prec > prec) {
        return 0;
    }

    pin_global_decl_t *gdp = &rb->prb_gdecls[idx - 1];
    gdp->pgd_name = nid;
    gdp->pgd_prec = prec;
    gdp->pgd_ops = nus_op_id_null_atom();
    gdp->pgd_calls = 0;
    gdp->pgd_first = 0;
    gdp->pgd_input = 0;
    gdp->pgd_unplaced = 0;
    gdp->pgd_reads.prs_var_count = 0;
    gdp->pgd_reads.prs_call_count = 0;
    gdp->pgd_src = pin_src_node(rb, child);
    pin_late_build_drop(&gdp->pgd_build);	/* A hidden declaration's */

    return idx;
}

/*
 * Drop from the reads "rp" the names that "node"'s descendants
 * declare: a variable or param inside a global's, template's or
 * function's body isn't the global of the same name.
 */
static void
pin_reads_drop_locals (pin_rulebook_t *rb, pin_reads_t *rp, xmlNodePtr node)
{
    for (xmlNodePtr np = node->children; np; np = np->next) {
        if (np->type != XML_ELEMENT_NODE)
            continue;

        if (pin_is_xsl(np, "variable") || pin_is_xsl(np, "param")) {
            xmlChar *vname = xmlGetProp(np, (const xmlChar *) "name");
            nus_name_id_t nid = vname
                ? nus_namepool_atom(rb->prb_workspace, (const char *) vname,
                                    FALSE)
                : nus_name_id_null_atom();
            if (vname)
                xmlFree(vname);

            for (uint32_t i = 0; !nus_name_id_is_null(nid)
                     && i < rp->prs_var_count; i++) {
                if (nus_name_id_equal(rp->prs_vars[i], nid)) {
                    rp->prs_var_count -= 1;
                    rp->prs_vars[i] = rp->prs_vars[rp->prs_var_count];
                    break;
                }
            }
        }

        pin_reads_drop_locals(rb, rp, np);
    }
}

/*
 * Start the record of template or func:function "node", which
 * collects what its ops read and run (prb_brec_cur).  One with no way
 * to be run gets none.
 */
static void
pin_brec_begin (pin_rulebook_t *rb, xmlNodePtr node)
{
    nus_workspace_t *pwp = rb->prb_workspace;
    pin_body_rec_t brec;

    bzero(&brec, sizeof(brec));
    rb->prb_brec_cur = 0;

    xmlChar *name = xmlGetProp(node, (const xmlChar *) "name");
    if (pin_is_func(node, "function")) {
        const char *cp = name ? strchr((const char *) name, ':') : NULL;
        if (cp && cp[1] != '\0') {
            brec.pbr_keys[0].pce_type = PCE_FUNC;
            brec.pbr_keys[0].pce_name = nus_namepool_atom(pwp, cp + 1, TRUE);
            brec.pbr_key_count = 1;
        }

    } else {
        if (name && name[0]) {
            brec.pbr_keys[0].pce_type = PCE_NAMED;
            brec.pbr_keys[0].pce_name
                = nus_namepool_atom(pwp, (const char *) name, TRUE);
            brec.pbr_key_count = 1;
        }

        if (xmlHasProp(node, (const xmlChar *) "match")) {
            xmlChar *mode = xmlGetProp(node, (const xmlChar *) "mode");
            pin_callee_t *pcep = &brec.pbr_keys[brec.pbr_key_count];

            pcep->pce_type = PCE_MODE;
            pcep->pce_name = (mode && mode[0])
                ? nus_namepool_atom(pwp, (const char *) mode, TRUE)
                : nus_name_id_null_atom();
            brec.pbr_key_count += 1;
            if (mode)
                xmlFree(mode);
        }
    }
    if (name)
        xmlFree(name);

    if (brec.pbr_key_count == 0)
        return;

    if (rb->prb_brec_count == rb->prb_brec_max) {
        uint32_t newmax = rb->prb_brec_max ? rb->prb_brec_max * 2 : 16;
        pin_body_rec_t *newp = xo_realloc(rb->prb_brecs,
                                          newmax * sizeof(*newp));
        if (newp == NULL)
            return;

        rb->prb_brecs = newp;
        rb->prb_brec_max = newmax;
    }

    rb->prb_brecs[rb->prb_brec_count] = brec;
    rb->prb_brec_count += 1;
    rb->prb_brec_cur = rb->prb_brec_count;
}

/* End the record pin_brec_begin() started for "node" */
static void
pin_brec_end (pin_rulebook_t *rb, xmlNodePtr node)
{
    if (rb->prb_brec_cur != 0)
        pin_reads_drop_locals(rb,
                              &rb->prb_brecs[rb->prb_brec_cur - 1].pbr_reads,
                              node);
    rb->prb_brec_cur = 0;
}

/*
 * Make a builder for what a global reads of the input, from the
 * document node.  Returns NULL if out of memory.
 */
static pin_keep_build_t *
pin_late_build_new (void)
{
    pin_keep_build_t *kbp = pin_calloc(1, sizeof(*kbp));
    if (kbp == NULL)
	return NULL;

    pin_keep_build_init(kbp);
    if (kbp->pkb_failed) {
	xo_free(kbp);
	return NULL;
    }

    /* The run time matches "*" to any name (pk_wild) */
    kbp->pkb_star = true;
    return kbp;
}

/* Free builder "*kbpp", if any */
static void
pin_late_build_drop (pin_keep_build_t **kbpp)
{
    if (*kbpp == NULL)
	return;

    pin_keep_build_clean(*kbpp);
    xo_free(*kbpp);
    *kbpp = NULL;
}

/*
 * Add what one global read of the input ("gkbp", its pgd_build) to
 * the union ("kbp")
 */
static void
pin_late_build_add (pin_keep_build_t *kbp, pin_keep_build_t *gkbp)
{
    if (gkbp->pkb_failed)
	kbp->pkb_failed = true;
    if (gkbp->pkb_far)
	kbp->pkb_far = true;
    if (!kbp->pkb_failed)
	pin_keep_merge(kbp, 0, gkbp, 0);
}

/* Free the late globals' builders: the union and each global's own */
static void
pin_late_build_free (pin_rulebook_t *rb)
{
    pin_late_build_drop(&rb->prb_late_build);
    for (uint32_t i = 0; i < rb->prb_gdecl_count; i++)
	pin_late_build_drop(&rb->prb_gdecls[i].pgd_build);
}

/* One-argument functions that read only their argument's first node */
static const char *const pin_late_first_funcs[] = {
    "string", "number", "boolean", "normalize-space", "string-length",
    "name", "local-name", "namespace-uri", NULL
};

/*
 * If the expression at "node" is an absolute path of two or more
 * child steps, each a name with no prefix or "*", with no predicates,
 * return its text ("/a/b"), to be freed, and its step count in
 * *stepsp.  Otherwise return NULL.
 */
static char *
pin_late_first_steps (struct xo_xparse_data_s *xdp, ssize_t node,
		      int *stepsp)
{
    xo_eval_expr_info_t xex;
    if (xo_eval_expr_info(xdp, node, &xex) < 0
	    || xex.xex_kind != XO_EKIND_PATH)
	return NULL;

    xo_eval_step_t steps[PIN_XEXPR_STEPS_MAX];
    int abs = FALSE;
    ssize_t count = xo_eval_path_steps(xdp, xex.xex_node, steps,
				       PIN_XEXPR_STEPS_MAX, &abs);
    if (!abs || count < 2 || count > PIN_XEXPR_STEPS_MAX)
	return NULL;

    size_t len = 1;
    for (ssize_t i = 0; i < count; i++) {
	xo_eval_step_t *xesp = &steps[i];

	if (xesp->xes_axis != XO_AXIS_CHILD || xesp->xes_prefix
		|| xesp->xes_pred_count
		|| (xesp->xes_flags & XESF_DESCENDANT))
	    return NULL;

	if (xesp->xes_ntest == XO_NTEST_STAR)
	    len += 2;
	else if (xesp->xes_ntest == XO_NTEST_NAME && xesp->xes_name)
	    len += strlen(xesp->xes_name) + 1;
	else
	    return NULL;
    }

    char *path = xo_realloc(NULL, len);
    if (path == NULL)
	return NULL;

    char *cp = path;
    for (ssize_t i = 0; i < count; i++) {
	const char *name = (steps[i].xes_ntest == XO_NTEST_STAR)
	    ? "*" : steps[i].xes_name;
	size_t nlen = strlen(name);

	*cp++ = '/';
	memcpy(cp, name, nlen);
	cp += nlen;
    }
    *cp = '\0';

    *stepsp = (int) count;
    return path;
}

/*
 * If expression "text" reads only the first node, in document order,
 * of an absolute path P, return P's text, to be freed, and its step
 * count in *stepsp; see pin_late_first_steps().  The forms are F(P),
 * for F in pin_late_first_funcs, (P)[1], and, if "bare", P itself.
 * Otherwise return NULL.
 */
static char *
pin_late_first_expr (pin_rulebook_t *rb, const char *text, bool bare,
		     int *stepsp)
{
    pin_xexpr_t *xexp = pin_xexpr_lookup(rb, text);
    xo_filter_t *xfp = pin_rulebook_get_eval_filter(rb);
    if (xexp == NULL || xexp->px_root < 0 || xfp == NULL)
	return NULL;

    struct xo_xparse_data_s *xdp = xo_filter_xparse_data(NULL, xfp);
    ssize_t root = xexp->px_root;
    xo_eval_expr_info_t xex;
    ssize_t base = 0;
    ssize_t ids[2];

    if (xo_eval_filter_parts(xdp, root, &base, ids, 2) == 1) {
	if (xo_eval_expr_info(xdp, ids[0], &xex) < 0
		|| xex.xex_kind != XO_EKIND_NUMBER || xex.xex_name == NULL
		|| strtod(xex.xex_name, NULL) != 1.0)
	    return NULL;

	return pin_late_first_steps(xdp, base, stepsp);
    }

    if (xo_eval_expr_info(xdp, root, &xex) < 0)
	return NULL;

    if (xex.xex_kind == XO_EKIND_PATH)
	return bare ? pin_late_first_steps(xdp, root, stepsp) : NULL;

    if (xex.xex_kind != XO_EKIND_CALL || xex.xex_name == NULL
	    || xex.xex_argc != 1
	    || !pin_xexpr_name_in(xex.xex_name, pin_late_first_funcs)
	    || xo_eval_call_args(xdp, xex.xex_node, ids, 2) != 1)
	return NULL;

    return pin_late_first_steps(xdp, ids[0], stepsp);
}

/*
 * If global "child" (with select "sel", or NULL for a body) reads
 * only the first match of an absolute path P, return P's text, to be
 * freed; see pin_late_first_expr().  A body must be one xsl:value-of,
 * whose select may also be P itself, since its value is P's first
 * node's string.
 */
static char *
pin_late_first_path (pin_rulebook_t *rb, xmlNodePtr child, const char *sel,
		     int *stepsp)
{
    if (sel)
	return pin_late_first_expr(rb, sel, false, stepsp);

    xmlNodePtr only = NULL;
    for (xmlNodePtr cp = child->children; cp; cp = cp->next) {
	if (cp->type == XML_COMMENT_NODE
		|| (cp->type == XML_TEXT_NODE && xmlIsBlankNode(cp)))
	    continue;
	if (only || !pin_is_xsl(cp, "value-of"))
	    return NULL;
	only = cp;
    }

    if (only == NULL)
	return NULL;

    xmlChar *text = xmlGetProp(only, (const xmlChar *) "select");
    if (text == NULL)
	return NULL;

    char *path = pin_late_first_expr(rb, (const char *) text, true, stepsp);
    xmlFree(text);
    return path;
}

/*
 * Note in builder "kbp" that global "gdp" reads only the first match
 * of its path (pin_late_first_path), or, with "path" NULL, that it
 * doesn't.  "path" is freed or kept.
 */
static void
pin_late_first_note (pin_keep_build_t *kbp, pin_global_decl_t *gdp,
		     char *path, int steps)
{
    if (path == NULL)
	return;

    if (kbp == NULL) {
	xo_free(path);
	return;
    }

    gdp->pgd_first = 1;
    if (kbp->pkb_first_path == NULL) {
	kbp->pkb_first_path = path;
	kbp->pkb_first_steps = steps;
	return;
    }

    if (strcmp(kbp->pkb_first_path, path) != 0)
	kbp->pkb_first_mixed = true;
    xo_free(path);
}

/*
 * Compile the ops that build the value of global "name" (from "sel",
 * or else from the content of "child") and bind it, into the record
 * at index "idx" - 1, with the globals they read.  pin_compile() links
 * them into prb_global_ops.  A parameter's binding takes any value
 * given at run time instead.  What it reads of the input goes into
 * its own builder (pgd_build); pin_late_union() adds the builders of
 * the declarations that are kept, so a global that reads the input
 * can be built once that much of it has been read.
 */
static void
pin_compile_global_build (xmlNodePtr child, pin_rulebook_t *rb,
			  uint32_t idx, const char *name, const char *sel)
{
    nus_op_id_t head = nus_op_id_null_atom();
    pin_keep_build_t *gkbp = pin_late_build_new();
    pin_op_cursor_t cur = {
	.poc_nextp = &head,
	.poc_rb = rb,
	.poc_src = rb->prb_gdecls[idx - 1].pgd_src,
	.poc_node = child,
	.poc_global = 1,
	.poc_doc_depth = 0,
	.poc_keep = gkbp,
    };

    rb->prb_gdecl_cur = idx;
    uint32_t seeded = pin_compile_ns_seed(child, &cur);
    int rc;
    if (sel) {
        pin_compile_src_attr(&cur, child, "select");
        rc = pin_op_push_for_select(&cur, sel) ? 0 : -1;
    } else if (pin_has_element_child(child))
        rc = pin_compile_build(child, &cur);
    else
        rc = pin_compile_push_text(child, &cur);
    if (rc == 0) {
	nus_op_t *store = pin_op_new(&cur, NULL);
	if (store) {
	    store->nop_type = PIN_OP_STORE_VAR;
	    store->nop_name = nus_namepool_atom(rb->prb_workspace, name, TRUE);
	    store->nop_count = PIN_STORE_GLOBAL;
	    if (pin_is_xsl(child, "param"))
		store->nop_count |= PIN_STORE_OVERRIDE;
	    if (sel == NULL)
		store->nop_count |= pin_compile_own_flag(child);
	}
    }
    if (seeded)
	pin_compile_ns_pop(&cur, seeded);
    xo_free(cur.poc_ns_stack);
    rb->prb_gdecl_cur = 0;

    pin_global_decl_t *gdp = &rb->prb_gdecls[idx - 1];
    pin_reads_drop_locals(rb, &gdp->pgd_reads, child);

    if (nus_op_id_is_null(head)) {
	pin_late_build_drop(&gkbp);
	return;
    }

    if (cur.poc_reach != XO_REACH_SELF || pin_ops_read_input(rb, head))
	gdp->pgd_input = 1;
    if ((cur.poc_reach & XO_REACH_OTHER) || gkbp == NULL)
	gdp->pgd_unplaced = 1;
    if (pin_ops_call_out(rb, head))
	gdp->pgd_calls = 1;

    if (gdp->pgd_input && !gdp->pgd_unplaced) {
	int steps = 0;
	char *path = pin_late_first_path(rb, child, sel, &steps);
	pin_late_first_note(gkbp, gdp, path, steps);
    }

    gdp->pgd_build = gkbp;
    gdp->pgd_ops = head;
}

/*
 * Compile a top-level xsl:variable or xsl:param at import precedence
 * "prec".  A string literal or text body is a string known now; any
 * other select, or a body with elements, is built at run time by
 * prb_global_ops, which keeps its type.  An mvar is always bound at
 * run time, since a template may set or append to it.  Returns 0
 * (never a fatal error).
 */
static int
pin_compile_global_var (xmlNodePtr child, pin_rulebook_t *rb, int16_t prec)
{
    nus_workspace_t *pwp = rb->prb_workspace;
    xmlChar *vname = xmlGetProp(child, (const xmlChar *) "name");
    if (vname == NULL || vname[0] == '\0') {
	if (vname)
	    xmlFree(vname);
	return 0;
    }

    nus_name_id_t nid = nus_namepool_atom(pwp, (const char *) vname, TRUE);
    uint32_t idx = nus_name_id_is_null(nid) ? 0
	: pin_gdecl_claim(rb, nid, prec, child);
    if (idx == 0) {		/* Hidden by a higher precedence */
	xmlFree(vname);
	return 0;
    }

    /*
     * The empty string stands in for a value built at run time, so
     * the name is known (pin_rulebook_global_defined) from the start.
     */
    nus_name_id_t vid = nus_namepool_atom(pwp, "", TRUE);
    xmlChar *vsel = xmlGetProp(child, (const xmlChar *) "select");
    const char *sel = (const char *) vsel;
    size_t slen = sel ? strlen(sel) : 0;
    pin_xexpr_t *xexp = (slen > 0) ? pin_xexpr_get(rb, sel) : NULL;
    xmlChar *mutable = xmlGetProp(child, (const xmlChar *) "mutable");
    int is_mvar = mutable && strcmp((const char *) mutable, "yes") == 0;

    if (mutable)
        xmlFree(mutable);

    if (is_mvar) {
        pin_compile_global_build(child, rb, idx, (const char *) vname,
                                 slen > 0 ? sel : NULL);

    } else if (xexp && xexp->px_kind == PXK_LITERAL) {
	vid = nus_namepool_atom(pwp, xexp->px_name, TRUE);

    } else if (slen > 0) {
	pin_compile_global_build(child, rb, idx, (const char *) vname, sel);

    } else if (pin_has_element_child(child)) {
	pin_compile_global_build(child, rb, idx, (const char *) vname, NULL);

    } else {
	xmlChar *content = xmlNodeGetContent(child);
	vid = nus_namepool_atom(pwp, content ? (const char *) content : "",
				TRUE);
	if (content)
	    xmlFree(content);
    }

    pin_rulebook_global_add(rb, nid, vid, FALSE);

    if (vsel)
	xmlFree(vsel);
    xmlFree(vname);
    return 0;
}

/*
 * Report the cycle of globals on "stack" from "from" to its top, which
 * reads the global at "from" again.
 */
static void
pin_gdecl_cycle (pin_rulebook_t *rb, const uint32_t *stack, uint32_t from,
                 uint32_t top)
{
    nus_workspace_t *pwp = rb->prb_workspace;
    pin_global_decl_t *gdp = &rb->prb_gdecls[stack[from]];
    xo_buffer_t xb;

    xo_buf_init(&xb);
    for (uint32_t i = from; i < top; i++) {
        xo_buf_append_str(&xb, "$");
        xo_buf_append_str(&xb,
                nus_namepool_string(pwp, rb->prb_gdecls[stack[i]].pgd_name));
        xo_buf_append_str(&xb, " -> ");
    }
    xo_buf_append_str(&xb, "$");
    xo_buf_append_str(&xb, nus_namepool_string(pwp, gdp->pgd_name));
    xo_buf_force_nul(&xb);

    psu_error(nus_srcloc_path(pwp, &gdp->pgd_src), (int) gdp->pgd_src.nsl_line,
              "recursive definition of global variable '%s': %s",
              nus_namepool_string(pwp, gdp->pgd_name), xo_buf_data(&xb, 0));
    rb->prb_errors += 1;

    xo_buf_cleanup(&xb);
}

/*
 * Link the ops of global "idx" into the list at "headp", whose last op
 * is "*tailp", after those of the globals it reads, depth first.
 * "stack" holds the globals being ordered, "top" deep.  Returns -1
 * for a cycle (reported).
 */
static int
pin_gdecl_order (pin_rulebook_t *rb, uint32_t idx, uint32_t *stack,
                 uint32_t top, nus_op_id_t *headp, nus_op_t **tailp)
{
    pin_global_decl_t *gdp = &rb->prb_gdecls[idx];

    if (gdp->pgd_mark == PGDM_DONE)
        return 0;

    if (gdp->pgd_mark == PGDM_BUSY) {
        uint32_t from = 0;
        while (from < top && stack[from] != idx)
            from += 1;
        pin_gdecl_cycle(rb, stack, from, top);
        return -1;
    }

    gdp->pgd_mark = PGDM_BUSY;
    stack[top] = idx;

    for (uint32_t i = 0; i < gdp->pgd_reads.prs_var_count; i++) {
        uint32_t ridx = pin_gdecl_find(rb, gdp->pgd_reads.prs_vars[i]);
        if (ridx == 0)
            continue;

        if (pin_gdecl_order(rb, ridx - 1, stack, top + 1, headp, tailp) < 0)
            return -1;
    }

    gdp->pgd_mark = PGDM_DONE;
    if (nus_op_id_is_null(gdp->pgd_ops))
        return 0;

    if (*tailp == NULL)
        *headp = gdp->pgd_ops;
    else
        (*tailp)->nop_next = gdp->pgd_ops;

    nus_op_t *opp = pin_op_addr(rb, gdp->pgd_ops);
    while (opp && !nus_op_id_is_null(opp->nop_next))
        opp = pin_op_addr(rb, opp->nop_next);
    *tailp = opp;

    return 0;
}

/* Does template or function "pbrp" answer to the callee "pcep"? */
static bool
pin_brec_runs (const pin_body_rec_t *pbrp, const pin_callee_t *pcep)
{
    for (uint32_t i = 0; i < pbrp->pbr_key_count; i++) {
        const pin_callee_t *keyp = &pbrp->pbr_keys[i];

        if (pcep->pce_type == PCE_ANY_MODE && keyp->pce_type == PCE_MODE)
            return true;
        if (keyp->pce_type == pcep->pce_type
                && nus_name_id_equal(keyp->pce_name, pcep->pce_name))
            return true;
    }

    return false;
}

/*
 * Add to the reads "rp" the variables read by every template and
 * function that "from"'s callees run, and by those they run in turn.
 * Those already taken for this global carry "stamp".  Every template
 * in a mode counts, at any import precedence, and every function of
 * the local name.  "rule" says whether "from" runs with a current
 * template rule: without one, a named template's xsl:apply-imports
 * (PCE_ANY_MODE) runs nothing, since it fails.  A record taken with
 * a rule took all a record taken without one would.
 */
static void
pin_reads_follow (pin_rulebook_t *rb, pin_reads_t *rp,
                  const pin_reads_t *from, uint32_t stamp, bool rule)
{
    for (uint32_t i = 0; i < from->prs_call_count; i++) {
        const pin_callee_t *pcep = &from->prs_calls[i];

        if (pcep->pce_type == PCE_ANY_MODE && !rule)
            continue;

        /* A template applied has a current rule; a call keeps the caller's */
        bool sub = rule || pcep->pce_type != PCE_NAMED;

        for (uint32_t j = 0; j < rb->prb_brec_count; j++) {
            pin_body_rec_t *pbrp = &rb->prb_brecs[j];
            if (pbrp->pbr_stamp == stamp || !pin_brec_runs(pbrp, pcep))
                continue;
            if (!sub && pbrp->pbr_stamp_nr == stamp)
                continue;

            if (sub)
                pbrp->pbr_stamp = stamp;
            else
                pbrp->pbr_stamp_nr = stamp;
            for (uint32_t k = 0; k < pbrp->pbr_reads.prs_var_count; k++)
                pin_reads_var_add_id(rp, pbrp->pbr_reads.prs_vars[k]);
            pin_reads_follow(rb, rp, &pbrp->pbr_reads, stamp, sub);
        }
    }
}

/*
 * Decide when the late globals can be built, from what they read of
 * the input (kbp), and return the PIN_GLATE_* kind.  K is found by
 * walking down from the document while there's one child and it isn't
 * a leaf (kept whole, or with no children listed), so every leaf's
 * parent is at or below K.  An element whose misc is read is kept
 * whole (simplification: the run time keeps misc only in a global's
 * value, PIN_LATE_ALL).  If "first", every global that reads the input
 * reads only the first match of kbp's first-only path, so when the set
 * is just that path, K is its last step and the first one to close
 * completes the set.  The set's node is put in *rootp; *splitp is set
 * when the set places as ALL only because K is the root element, or
 * without prb_globals_once, or as CLOSE, where a global's K may be
 * below the set's: groups may do better (pin_late_groups_make).
 */
static uint8_t
pin_late_place (pin_rulebook_t *rb, pin_keep_build_t *kbp, bool first,
		uint32_t *rootp, bool *splitp)
{
    if (kbp == NULL || kbp->pkb_failed || kbp->pkb_far)
	return PIN_GLATE_ALL;

    for (uint32_t i = 0; i < kbp->pkb_count; i++) {
	if (kbp->pkb_nodes[i].pkn_misc) {
	    kbp->pkb_nodes[i].pkn_all = true;
	    first = false;
	}
    }

    pin_keep_wild_merge(kbp, 0);

    uint32_t root = pin_keep_flatten(rb, kbp);
    if (root == PIN_KEEP_ALL)
	return PIN_GLATE_ALL;

    *rootp = root;
    pin_keep_t *keeps = rb->prb_keeps;
    uint32_t kidx = root;
    uint8_t level = 0;
    for (;;) {
	uint32_t child = keeps[kidx].pk_child;
	if (child == 0 || keeps[child].pk_next || keeps[child].pk_all
	        || keeps[child].pk_child == 0)
	    break;
	kidx = child;
	level += 1;
    }

    /* The set is one path, and K's parent is its next to last step */
    uint32_t leaf = keeps[kidx].pk_child;
    if (first && kbp->pkb_first_path && !kbp->pkb_first_mixed
	    && level + 1 == kbp->pkb_first_steps
	    && leaf && keeps[leaf].pk_next == 0
	    && (keeps[leaf].pk_all || keeps[leaf].pk_child == 0)) {
	rb->prb_late_keep = root;
	rb->prb_late_k = leaf;
	rb->prb_late_k_level = level + 1;
	return PIN_GLATE_FIRST;
    }

    /* Only the root element's name and attributes are read */
    if (level == 0) {
	uint32_t child = keeps[root].pk_child;
	if (child == 0 || keeps[child].pk_next || keeps[child].pk_all)
	    return PIN_GLATE_ALL;

	rb->prb_late_keep = root;
	rb->prb_late_k = child;
	rb->prb_late_k_level = 1;
	return PIN_GLATE_OPEN;
    }

    /* K is the root element, which closes at the end anyway */
    if (level == 1 || !rb->prb_globals_once) {
	*splitp = true;
	return PIN_GLATE_ALL;
    }

    *splitp = true;
    rb->prb_late_keep = root;
    rb->prb_late_k = kidx;
    rb->prb_late_k_level = level;
    return PIN_GLATE_CLOSE;
}

/* Where one global's input set is complete (pin_late_place_one) */
typedef struct pin_late_place_s {
    uint8_t plp_level;		/* K's level (the root element is 1) */
    const char *plp_names[XO_REACH_NAMES_MAX]; /* K's path from the
				   root element, in the builder */
} pin_late_place_t;

/*
 * Place one global's input set ("kbp", its pgd_build) as
 * pin_late_place() places the union, but on the builder's tree, and
 * return the PIN_GLATE_* kind, with K's path and level in "plp".
 * "first" says the global reads only the first match of its path.
 */
static uint8_t
pin_late_place_one (pin_rulebook_t *rb, pin_keep_build_t *kbp, bool first,
		    pin_late_place_t *plp)
{
    if (kbp == NULL || kbp->pkb_failed || kbp->pkb_far)
	return PIN_GLATE_ALL;

    for (uint32_t i = 0; i < kbp->pkb_count; i++) {
	if (kbp->pkb_nodes[i].pkn_misc) {
	    kbp->pkb_nodes[i].pkn_all = true;
	    first = false;
	}
    }

    pin_keep_wild_merge(kbp, 0);
    if (kbp->pkb_failed || kbp->pkb_nodes[0].pkn_all)
	return PIN_GLATE_ALL;

    pin_keep_bnode_t *nodes = kbp->pkb_nodes;
    uint32_t idx = 0;
    uint8_t level = 0;
    for (;;) {
	uint32_t child = nodes[idx].pkn_child;
	if (child == 0 || nodes[child].pkn_next || nodes[child].pkn_all
		|| nodes[child].pkn_child == 0)
	    break;
	if (level + 1 >= XO_REACH_NAMES_MAX)
	    return PIN_GLATE_ALL;

	plp->plp_names[level] = nodes[child].pkn_name;
	idx = child;
	level += 1;
    }

    uint32_t leaf = nodes[idx].pkn_child;
    if (first && kbp->pkb_first_path && !kbp->pkb_first_mixed
	    && level + 1 == kbp->pkb_first_steps
	    && leaf && nodes[leaf].pkn_next == 0
	    && (nodes[leaf].pkn_all || nodes[leaf].pkn_child == 0)) {
	plp->plp_names[level] = nodes[leaf].pkn_name;
	plp->plp_level = level + 1;
	return PIN_GLATE_FIRST;
    }

    if (level == 0) {
	if (leaf == 0 || nodes[leaf].pkn_next || nodes[leaf].pkn_all)
	    return PIN_GLATE_ALL;

	plp->plp_names[0] = nodes[leaf].pkn_name;
	plp->plp_level = 1;
	return PIN_GLATE_OPEN;
    }

    if (level == 1 || !rb->prb_globals_once)
	return PIN_GLATE_ALL;

    plp->plp_level = level;
    return PIN_GLATE_CLOSE;
}

/*
 * Return the child of the input set's node "idx" (in prb_keeps) that
 * an element named "name" falls in, or 0
 */
static uint32_t
pin_late_keep_child (pin_rulebook_t *rb, uint32_t idx, const char *name)
{
    pin_keep_t *keeps = rb->prb_keeps;
    nus_name_id_t nid = nus_namepool_atom(rb->prb_workspace, name, TRUE);

    for (uint32_t child = keeps[idx].pk_child; child;
	    child = keeps[child].pk_next) {
	if (keeps[child].pk_wild || nus_name_id_equal(keeps[child].pk_name,
						      nid))
	    return child;
    }

    return 0;
}

/*
 * Add "bit" to the in mask of the input set's node "kidx" and those
 * below it that global builder "kbp"'s node "bidx" and those below it
 * fall in
 */
static void
pin_late_in_mark (pin_rulebook_t *rb, pin_keep_build_t *kbp, uint32_t bidx,
		  uint32_t kidx, uint32_t bit)
{
    rb->prb_late_in[kidx] |= bit;
    if (rb->prb_keeps[kidx].pk_all)
	return;

    for (uint32_t child = kbp->pkb_nodes[bidx].pkn_child; child;
	    child = kbp->pkb_nodes[child].pkn_next) {
	uint32_t kchild = pin_late_keep_child(rb, kidx,
					      kbp->pkb_nodes[child].pkn_name);
	if (kchild)
	    pin_late_in_mark(rb, kbp, child, kchild, bit);
    }
}

/* Make the input set's in and spine masks, empty; false if no memory */
static bool
pin_late_masks_new (pin_rulebook_t *rb)
{
    uint32_t count = rb->prb_keep_count;

    rb->prb_late_in = pin_calloc(count, sizeof(*rb->prb_late_in));
    rb->prb_late_spine = pin_calloc(count, sizeof(*rb->prb_late_spine));
    if (rb->prb_late_in == NULL || rb->prb_late_spine == NULL) {
	xo_free(rb->prb_late_in);
	xo_free(rb->prb_late_spine);
	rb->prb_late_in = NULL;
	rb->prb_late_spine = NULL;
	return false;
    }

    rb->prb_late_mask_count = count;
    return true;
}

/* Free the groups and masks (pin_late_groups_make) */
static void
pin_late_groups_free (pin_rulebook_t *rb)
{
    xo_free(rb->prb_late_groups);
    xo_free(rb->prb_late_in);
    xo_free(rb->prb_late_spine);
    rb->prb_late_groups = NULL;
    rb->prb_late_in = NULL;
    rb->prb_late_spine = NULL;
    rb->prb_late_group_count = 0;
    rb->prb_late_mask_count = 0;

    for (uint32_t i = 0; i < rb->prb_gdecl_count; i++) {
	rb->prb_gdecls[i].pgd_group = 0;
	rb->prb_gdecls[i].pgd_needs = 0;
    }
}

/* Add "bit" to the in mask of every node below "idx" in the input set */
static void
pin_late_in_all (pin_rulebook_t *rb, uint32_t idx, uint32_t bit)
{
    rb->prb_late_in[idx] |= bit;
    if (rb->prb_keeps[idx].pk_all)
	return;

    for (uint32_t child = rb->prb_keeps[idx].pk_child; child;
	    child = rb->prb_keeps[child].pk_next)
	pin_late_in_all(rb, child, bit);
}

/*
 * The late globals are one group, placed by pin_late_place(): make it
 * group 0, holding the whole input set, with K's spine the path down
 * to prb_late_k.  Returns false if out of memory.
 */
static bool
pin_late_group_single (pin_rulebook_t *rb)
{
    uint32_t root = rb->prb_late_keep;

    rb->prb_late_groups = pin_calloc(1, sizeof(*rb->prb_late_groups));
    if (rb->prb_late_groups == NULL || !pin_late_masks_new(rb)) {
	pin_late_groups_free(rb);
	return false;
    }

    pin_late_group_t *plgp = &rb->prb_late_groups[0];
    plgp->plg_kind = rb->prb_late_kind;
    plgp->plg_k = rb->prb_late_k;
    plgp->plg_k_level = rb->prb_late_k_level;
    rb->prb_late_group_count = 1;

    pin_late_in_all(rb, root, 1);
    for (uint32_t idx = root; idx; idx = rb->prb_keeps[idx].pk_child) {
	rb->prb_late_spine[idx] |= 1;
	if (idx == rb->prb_late_k)
	    break;
    }

    for (uint32_t i = 0; i < rb->prb_gdecl_count; i++) {
	pin_global_decl_t *gdp = &rb->prb_gdecls[i];
	if (gdp->pgd_late && !nus_op_id_is_null(gdp->pgd_ops)) {
	    gdp->pgd_group = 1;
	    gdp->pgd_needs = 1;
	}
    }

    return true;
}

/*
 * Find or add the group of "kind" with K "k" and "needs" among
 * "groups", returning its index, or -1 when there's no room
 */
static int
pin_late_group_find (pin_late_group_t *groups, uint32_t *countp,
		     uint8_t kind, uint32_t k, uint8_t level, uint32_t needs)
{
    for (uint32_t g = 0; g < *countp; g++) {
	if (groups[g].plg_kind == kind && groups[g].plg_k == k
		&& groups[g].plg_needs == needs)
	    return (int) g;
    }

    if (*countp >= PIN_LATE_GROUPS_MAX)
	return -1;

    pin_late_group_t *plgp = &groups[*countp];
    bzero(plgp, sizeof(*plgp));
    plgp->plg_kind = kind;
    plgp->plg_k = k;
    plgp->plg_k_level = level;
    plgp->plg_needs = needs;
    *countp += 1;
    return (int) (*countp - 1);
}

/*
 * The union input set (at node "root" of prb_keeps) has no K but the
 * root element.  Place each late global that reads the input on its
 * own (pin_late_place_one), and put those whose K is the same node of
 * the union, with the same kind, in a group.  A join (a late global
 * that reads no input) goes in a group by the groups it needs, joins
 * that need fewer groups first, so a join is built after any join it
 * reads.  Then make the in and spine masks.  Returns false, with no
 * groups, if a global places as ALL, if there's only one group or too
 * many, or if a global that reads the input also reads another
 * group's global (simplification: such a group would wait on another
 * as well as its K).
 */
static bool
pin_late_groups_make (pin_rulebook_t *rb, uint32_t root)
{
    uint32_t count = rb->prb_gdecl_count;
    pin_global_decl_t *gdecls = rb->prb_gdecls;
    pin_late_group_t groups[PIN_LATE_GROUPS_MAX];
    uint32_t ngroups = 0;

    if (!pin_late_masks_new(rb))
	return false;

    for (uint32_t i = 0; i < count; i++) {
	pin_global_decl_t *gdp = &gdecls[i];
	if (!gdp->pgd_late || !gdp->pgd_input
		|| nus_op_id_is_null(gdp->pgd_ops))
	    continue;

	pin_late_place_t place;
	uint8_t kind = pin_late_place_one(rb, gdp->pgd_build,
					  gdp->pgd_first, &place);
	if (kind == PIN_GLATE_ALL)
	    goto fail;

	/* K must be a node of the union, not below one kept whole */
	uint32_t spine[XO_REACH_NAMES_MAX + 1];
	uint32_t k = root;
	spine[0] = root;
	for (uint8_t level = 0; level < place.plp_level; level++) {
	    if (rb->prb_keeps[k].pk_all)
		goto fail;
	    k = pin_late_keep_child(rb, k, place.plp_names[level]);
	    if (k == 0)
		goto fail;
	    spine[level + 1] = k;
	}

	int g = pin_late_group_find(groups, &ngroups, kind, k,
				    place.plp_level, 0);
	if (g < 0)
	    goto fail;

	uint32_t bit = 1u << g;
	gdp->pgd_group = g + 1;
	gdp->pgd_needs = bit;
	for (uint8_t level = 0; level <= place.plp_level; level++)
	    rb->prb_late_spine[spine[level]] |= bit;
	pin_late_in_mark(rb, gdp->pgd_build, 0, root, bit);
    }

    if (ngroups < 2)
	goto fail;

    /* A global needs the groups of the late globals it reads */
    for (bool changed = true; changed; ) {
	changed = false;
	for (uint32_t i = 0; i < count; i++) {
	    pin_global_decl_t *gdp = &gdecls[i];
	    if (!gdp->pgd_late || nus_op_id_is_null(gdp->pgd_ops))
		continue;

	    uint32_t needs = gdp->pgd_needs;
	    for (uint32_t j = 0; j < gdp->pgd_reads.prs_var_count; j++) {
		uint32_t ridx = pin_gdecl_find(rb, gdp->pgd_reads.prs_vars[j]);
		if (ridx && gdecls[ridx - 1].pgd_late)
		    needs |= gdecls[ridx - 1].pgd_needs;
	    }

	    if (needs != gdp->pgd_needs) {
		gdp->pgd_needs = needs;
		changed = true;
	    }
	}
    }

    for (uint32_t i = 0; i < count; i++) {
	pin_global_decl_t *gdp = &gdecls[i];
	if (!gdp->pgd_late || nus_op_id_is_null(gdp->pgd_ops))
	    continue;
	if (gdp->pgd_input ? gdp->pgd_needs != (1u << (gdp->pgd_group - 1))
		: gdp->pgd_needs == 0)
	    goto fail;
    }

    for (int bits = 1; bits <= PIN_LATE_GROUPS_MAX; bits++) {
	for (uint32_t i = 0; i < count; i++) {
	    pin_global_decl_t *gdp = &gdecls[i];
	    if (!gdp->pgd_late || gdp->pgd_input
		    || nus_op_id_is_null(gdp->pgd_ops)
		    || __builtin_popcount(gdp->pgd_needs) != bits)
		continue;

	    int g = pin_late_group_find(groups, &ngroups, PIN_GLATE_NONE, 0,
					0, gdp->pgd_needs);
	    if (g < 0)
		goto fail;
	    gdp->pgd_group = g + 1;
	}
    }

    rb->prb_late_groups = pin_calloc(ngroups, sizeof(*groups));
    if (rb->prb_late_groups == NULL)
	goto fail;

    memcpy(rb->prb_late_groups, groups, ngroups * sizeof(*groups));
    rb->prb_late_group_count = ngroups;
    rb->prb_late_keep = root;
    rb->prb_late_k = 0;
    rb->prb_late_k_level = 0;
    return true;

 fail:
    pin_late_groups_free(rb);
    return false;
}

/* Do the late globals read misc in the input (see pin_late_place)? */
static bool
pin_late_build_misc (pin_keep_build_t *kbp)
{
    if (kbp == NULL)
	return false;
    if (kbp->pkb_failed || kbp->pkb_far)	/* Might, so say so */
	return true;

    for (uint32_t i = 0; i < kbp->pkb_count; i++) {
	if (kbp->pkb_nodes[i].pkn_misc)
	    return true;
    }

    return false;
}

/* Are the late globals built apart from the rest (prb_late_ops)? */
static bool
pin_late_split (pin_rulebook_t *rb)
{
    return (rb->prb_late_kind == PIN_GLATE_OPEN
	    || rb->prb_late_kind == PIN_GLATE_CLOSE
	    || rb->prb_late_kind == PIN_GLATE_FIRST
	    || rb->prb_late_kind == PIN_GLATE_SPLIT);
}

/*
 * Return the late groups whose globals the reads "rp" need: a join's
 * are the groups it reads (pgd_needs)
 */
static uint32_t
pin_late_reads_groups (pin_rulebook_t *rb, const pin_reads_t *rp)
{
    uint32_t mask = 0;

    for (uint32_t i = 0; i < rp->prs_var_count; i++) {
        uint32_t ridx = pin_gdecl_find(rb, rp->prs_vars[i]);
        if (ridx && rb->prb_gdecls[ridx - 1].pgd_late)
            mask |= rb->prb_gdecls[ridx - 1].pgd_needs;
    }

    return mask;
}

/* Do the reads "rp" name a late global? */
static bool
pin_late_reads_any (pin_rulebook_t *rb, const pin_reads_t *rp)
{
    for (uint32_t i = 0; i < rp->prs_var_count; i++) {
        uint32_t ridx = pin_gdecl_find(rb, rp->prs_vars[i]);
        if (ridx && rb->prb_gdecls[ridx - 1].pgd_late)
            return true;
    }

    return false;
}

/*
 * Does the body of record "pbrp" read a late global in its own
 * context: itself, or through the templates and functions it calls?
 * The templates it applies are left out; they run on its children,
 * which wait for the globals (pin_parse_late_defer).  What a callee
 * applies is counted, to be safe.
 */
static bool
pin_late_reads_self (pin_rulebook_t *rb, pin_body_rec_t *pbrp,
                     uint32_t stamp)
{
    if (pin_late_reads_groups(rb, &pbrp->pbr_reads))
        return true;

    pin_reads_t calls;
    pin_reads_t reads;
    bzero(&calls, sizeof(calls));
    bzero(&reads, sizeof(reads));

    for (uint32_t i = 0; i < pbrp->pbr_reads.prs_call_count; i++) {
        pin_callee_t *pcep = &pbrp->pbr_reads.prs_calls[i];
        if (pcep->pce_type != PCE_MODE && pcep->pce_type != PCE_ANY_MODE)
            pin_reads_call_add(&calls, pcep->pce_type, pcep->pce_name);
    }

    pbrp->pbr_stamp = stamp;
    pin_reads_follow(rb, &reads, &calls, stamp, true);
    bool self = (pin_late_reads_groups(rb, &reads) != 0);

    pin_reads_clean(&calls);
    pin_reads_clean(&reads);
    return self;
}

/*
 * Set PRF_LATE_READ on each match template's rule whose body reads a
 * late global, directly or through the templates and functions it
 * runs, with the groups it reads in nr_late_groups (their union is
 * prb_late_read_groups), and PRF_LATE_SELF on those that read one in
 * their own context.
 * Following a record's callees adds their reads to its own, which is
 * fine, since the records go once linking is done; the first pass
 * reads them as compiled.
 */
static void
pin_late_readers (pin_rulebook_t *rb)
{
    uint32_t base = rb->prb_gdecl_count + 1;
    uint32_t self_base = base + rb->prb_brec_count;

    for (uint32_t i = 0; i < rb->prb_brec_count; i++) {
        pin_body_rec_t *pbrp = &rb->prb_brecs[i];
        if (nus_rule_id_is_null(pbrp->pbr_rule)
                || !pin_late_reads_self(rb, pbrp, self_base + i))
            continue;

        nus_rule_t *prp = pin_rulebook_rule(rb, pbrp->pbr_rule);
        if (prp)
            prp->nr_flags |= PRF_LATE_SELF;
    }

    for (uint32_t i = 0; i < rb->prb_brec_count; i++) {
        pin_body_rec_t *pbrp = &rb->prb_brecs[i];
        if (nus_rule_id_is_null(pbrp->pbr_rule))
            continue;

        pbrp->pbr_stamp = base + i;  /* Itself, when it recurses */
        pin_reads_follow(rb, &pbrp->pbr_reads, &pbrp->pbr_reads, base + i,
                         true);
        uint32_t groups = pin_late_reads_groups(rb, &pbrp->pbr_reads);
        if (groups == 0)
            continue;

        nus_rule_t *prp = pin_rulebook_rule(rb, pbrp->pbr_rule);
        if (prp) {
            prp->nr_flags |= PRF_LATE_READ;
            prp->nr_late_groups |= groups;
            rb->prb_late_read = true;
            rb->prb_late_read_groups |= groups;
        }
    }
}

/*
 * Make the union of what the globals read of the input
 * (prb_late_build) from each kept declaration's own builder, so a
 * declaration hidden by a higher precedence adds nothing.  Returns
 * false if out of memory.
 */
static bool
pin_late_union (pin_rulebook_t *rb)
{
    pin_keep_build_t *kbp = pin_late_build_new();
    if (kbp == NULL)
	return false;

    for (uint32_t i = 0; i < rb->prb_gdecl_count; i++) {
	pin_global_decl_t *gdp = &rb->prb_gdecls[i];
	pin_keep_build_t *gkbp = gdp->pgd_build;
	if (gkbp == NULL)
	    continue;

	pin_late_build_add(kbp, gkbp);
	if (gkbp->pkb_first_path)
	    pin_late_first_note(kbp, gdp, pin_strdup(gkbp->pkb_first_path),
				gkbp->pkb_first_steps);
    }

    pin_late_build_drop(&rb->prb_late_build);
    rb->prb_late_build = kbp;
    return true;
}

/*
 * Mark the late globals: those whose ops read the input, and those
 * that read a late global, directly or through the templates and
 * functions they run (pgd_reads, once followed).  Then decide when
 * they're built (prb_late_kind).  A late global whose reads can't be
 * named, or that runs templates or functions whose reads of the input
 * aren't followed, needs the whole input.
 */
static void
pin_late_mark (pin_rulebook_t *rb)
{
    uint32_t count = rb->prb_gdecl_count;
    pin_global_decl_t *gdecls = rb->prb_gdecls;

    for (uint32_t i = 0; i < count; i++)
        gdecls[i].pgd_late = gdecls[i].pgd_input;

    for (bool changed = true; changed; ) {
        changed = false;
        for (uint32_t i = 0; i < count; i++) {
            pin_global_decl_t *gdp = &gdecls[i];
            if (gdp->pgd_late)
                continue;

            for (uint32_t j = 0; j < gdp->pgd_reads.prs_var_count; j++) {
                uint32_t ridx = pin_gdecl_find(rb, gdp->pgd_reads.prs_vars[j]);
                if (ridx && gdecls[ridx - 1].pgd_late) {
                    gdp->pgd_late = 1;
                    changed = true;
                    break;
                }
            }
        }
    }

    bool any = false;
    bool unplaced = !pin_late_union(rb);
    bool first = true;
    for (uint32_t i = 0; i < count; i++) {
        pin_global_decl_t *gdp = &gdecls[i];
        if (!gdp->pgd_late || nus_op_id_is_null(gdp->pgd_ops))
            continue;

        any = true;
        if (gdp->pgd_unplaced || (gdp->pgd_input && gdp->pgd_calls))
            unplaced = true;
        if (gdp->pgd_input && !gdp->pgd_first)
            first = false;
    }

    /* A late global's value, or input it reads, has its misc read */
    rb->prb_late_misc = any
        && (pin_late_reads_any(rb, &rb->prb_misc_reads)
            || pin_late_build_misc(rb->prb_late_build));

    if (!any)
        rb->prb_late_kind = PIN_GLATE_NONE;
    else if (unplaced || rb->prb_retain_all
                 || pin_late_reads_any(rb, &rb->prb_pat_reads))
        rb->prb_late_kind = PIN_GLATE_ALL;
    else {
        uint32_t root = 0;
        bool groups = false;
        rb->prb_late_kind = pin_late_place(rb, rb->prb_late_build, first,
                                           &root, &groups);
        if (groups && pin_late_groups_make(rb, root))
            rb->prb_late_kind = PIN_GLATE_SPLIT;
        else if (rb->prb_late_kind != PIN_GLATE_ALL
                     && !pin_late_group_single(rb))
            rb->prb_late_kind = PIN_GLATE_ALL;
    }

    rb->prb_globals_late = (rb->prb_late_kind == PIN_GLATE_ALL);
    pin_late_build_free(rb);

    if (pin_late_split(rb))
        pin_late_readers(rb);
}

/*
 * Build the late globals at the root's close after all: the whole
 * input is kept for another reason, so there's nothing to gain.  Their
 * ops follow the early ones, which never read them.
 */
static void
pin_late_to_all (pin_rulebook_t *rb)
{
    if (!pin_late_split(rb))
        return;

    nus_op_t *tail = NULL;
    for (nus_op_id_t oid = rb->prb_global_ops; !nus_op_id_is_null(oid); ) {
        tail = pin_op_addr(rb, oid);
        if (tail == NULL)
            break;
        oid = tail->nop_next;
    }

    /* Each group's ops, in order; with one group, prb_late_ops */
    for (uint32_t g = 0; g < rb->prb_late_group_count; g++) {
        nus_op_id_t head = rb->prb_late_groups[g].plg_ops;
        if (nus_op_id_is_null(head))
            continue;

        if (tail)
            tail->nop_next = head;
        else
            rb->prb_global_ops = head;

        for (nus_op_id_t oid = head; !nus_op_id_is_null(oid); ) {
            tail = pin_op_addr(rb, oid);
            if (tail == NULL)
                break;
            oid = tail->nop_next;
        }
    }

    pin_late_groups_free(rb);
    rb->prb_late_ops = nus_op_id_null_atom();
    rb->prb_late_kind = PIN_GLATE_ALL;
    rb->prb_globals_late = true;
}

/*
 * Link the ops of each global into prb_global_ops, each after those
 * of the globals it reads, directly or through the templates and
 * functions it runs, and otherwise in the order compiled, with those
 * that call templates or functions after the rest.  A global that
 * reads itself, directly or through others, is an error.  Late globals
 * built apart from the rest go into prb_late_ops instead; an early
 * global never reads one.  Then free the records, which are only
 * needed while compiling.
 */
static void
pin_compile_globals_link (pin_rulebook_t *rb)
{
    uint32_t count = rb->prb_gdecl_count;

    for (uint32_t i = 0; i < count; i++) {
        pin_reads_t *rp = &rb->prb_gdecls[i].pgd_reads;
        pin_reads_follow(rb, rp, rp, i + 1, false);
    }

    pin_late_mark(rb);
    bool split = pin_late_split(rb);

    if (count > 0) {
        uint32_t *stack = xo_realloc(NULL, count * sizeof(*stack));

        /*
         * Those that call templates or functions go last.  With
         * groups, each late group's go in its own plg_ops, in group
         * order, so a join's needs are linked before it.
         */
        int rc = 0;
        bool groups = (rb->prb_late_kind == PIN_GLATE_SPLIT);
        uint32_t passes = !split ? 1 : groups ? 1 + rb->prb_late_group_count
            : 2;
        for (uint32_t pass = 0; stack && rc == 0 && pass < passes; pass++) {
            nus_op_id_t *headp = pass == 0 ? &rb->prb_global_ops
                : groups ? &rb->prb_late_groups[pass - 1].plg_ops
                : &rb->prb_late_ops;
            nus_op_t *tail = NULL;
            int late = (pass != 0);

            for (int calls = 0; rc == 0 && calls < 2; calls++) {
                for (uint32_t i = 0; rc == 0 && i < count; i++) {
                    pin_global_decl_t *gdp = &rb->prb_gdecls[i];
                    if (gdp->pgd_calls != calls
                            || (split && gdp->pgd_late != late))
                        continue;
                    if (groups && late && gdp->pgd_group != pass)
                        continue;
                    rc = pin_gdecl_order(rb, i, stack, 0, headp, &tail);
                }
            }
        }

        /* One group holds the late globals' ops */
        if (split && !groups && rb->prb_late_group_count == 1)
            rb->prb_late_groups[0].plg_ops = rb->prb_late_ops;

        xo_free(stack);
    }

    for (uint32_t i = 0; i < count; i++)
        pin_reads_clean(&rb->prb_gdecls[i].pgd_reads);
    xo_free(rb->prb_gdecls);
    rb->prb_gdecls = NULL;
    rb->prb_gdecl_count = 0;
    rb->prb_gdecl_max = 0;

    pin_reads_clean(&rb->prb_pat_reads);
    pin_reads_clean(&rb->prb_misc_reads);
    for (uint32_t i = 0; i < rb->prb_brec_count; i++)
        pin_reads_clean(&rb->prb_brecs[i].pbr_reads);
    xo_free(rb->prb_brecs);
    rb->prb_brecs = NULL;
    rb->prb_brec_count = 0;
    rb->prb_brec_max = 0;
}

/*
 * A template whose body reads past its element's subtree may only
 * read its siblings, and their subtrees.  Those are kept until the
 * parent closes, when the template runs (prb_sib_names), so the body
 * can be measured from the parent.  Try that: when the body reads
 * outside its subtree, but not outside its parent's, add the names of
 * the siblings it reads, and its own, to prb_sib_names and return
 * TRUE.  The body is then compiled at depth 1.  'name' is the
 * template's element name.
 */
static bool
pin_template_siblings (pin_rulebook_t *rb, xmlNodePtr tmpl,
		       nus_srcfile_id_t src_file_id, const char *name)
{
    uint64_t complexity = 0;
    rb->prb_quiet += 1;
    (void) pin_compile_ops(tmpl, rb, src_file_id, &complexity, NULL, 0, -1,
			   NULL);
    if (!(complexity & (1ULL << PIN_OP_COMPLEX_EXPR))) {
	rb->prb_quiet -= 1;
	return false;
    }

    pin_keep_build_t keep;
    pin_keep_build_init(&keep);
    uint32_t kidx = pin_keep_add(&keep, &name, 1, false);

    complexity = 0;
    (void) pin_compile_ops_depth(tmpl, rb, src_file_id, &complexity, NULL, 0,
				 -1, &keep, 1, kidx);
    rb->prb_quiet -= 1;

    /* The parent's own content, or a name we can't tell, needs it all */
    bool ok = !(complexity & (1ULL << PIN_OP_COMPLEX_EXPR))
	&& !keep.pkb_failed && kidx != 0 && !keep.pkb_nodes[0].pkn_all;

    for (uint32_t idx = ok ? keep.pkb_nodes[0].pkn_child : 0; idx;
	    idx = keep.pkb_nodes[idx].pkn_next) {
	nus_name_id_t nid = nus_namepool_atom(rb->prb_workspace,
					      keep.pkb_nodes[idx].pkn_name,
					      TRUE);
	if (pin_rulebook_sib_add(rb, nid) < 0)
	    ok = false;
    }

    pin_keep_build_clean(&keep);

    /* A kept child with no template gets the built-in one */
    if (ok)
	pin_compile_apply_builtin(rb);

    return ok;
}

/*
 * Make rule "rid" the root rule (prb_root_rule), unless the one there
 * has higher import precedence.  A "/" rule that isn't the root rule
 * is kept for xsl:apply-imports.  "/name" needs no keeping, since
 * it's a match pattern too.
 */
static void
pin_compile_root_rule (pin_rulebook_t *rb, nus_rule_id_t rid,
		       nus_name_id_t name_id, float priority,
		       int16_t import_prec)
{
    nus_rule_id_t loser = rid;
    nus_name_id_t loser_name = name_id;
    float loser_pri = priority;
    int16_t loser_prec = import_prec;

    if (nus_rule_id_is_null(rb->prb_root_rule)
	    || import_prec >= rb->prb_root_prec) {
	loser = rb->prb_root_rule;
	loser_name = rb->prb_root_name;
	loser_pri = rb->prb_root_pri;
	loser_prec = rb->prb_root_prec;

	rb->prb_root_rule = rid;
	rb->prb_root_name = name_id;
	rb->prb_root_pri = priority;
	rb->prb_root_prec = import_prec;
    }

    if (nus_rule_id_is_null(loser) || !nus_name_id_is_null(loser_name))
	return;

    nus_rule_t *prp = pin_rulebook_rule(rb, loser);
    if (prp == NULL)
	return;

    if (pin_rulebook_shadow_add(rb, prp->nr_mode, nus_name_id_null_atom(),
				loser, loser_pri, loser_prec) < 0)
	pin_error(rb, NULL, "out of memory");
}

/*
 * Register the xsl:template "child" under its name= for
 * xsl:call-template, at import precedence "import_prec".  "ops" is its
 * body compiled as a called template would run it, when the caller has
 * that already, with 'mrec' its misc record; otherwise (have_ops false)
 * it's compiled here.  An empty body has null ops, and is still a
 * template.  A missing or empty name is reported.  Returns 0 on
 * success, -1 on a fatal error.
 */
static int
pin_compile_named (xmlNodePtr child, pin_rulebook_t *rb,
		   nus_srcfile_id_t src_file_id, nus_op_id_t ops, bool have_ops,
		   pin_misc_rec_t *mrec, int16_t import_prec)
{
    xmlChar *tname = xmlGetProp(child, (const xmlChar *) "name");
    if (tname == NULL || tname[0] == '\0') {
	pin_error(rb, child, "xsl:template: missing or empty name attribute");
	if (tname)
	    xmlFree(tname);
	return 0;
    }

    if (!have_ops) {
	mrec = pin_misc_rec_new(rb);
	ops = pin_compile_ops(child, rb, src_file_id, NULL, NULL, 1, -1,
			      pin_misc_rec_keep(mrec));
    }

    nus_name_id_t nid = nus_namepool_atom(rb->prb_workspace,
					  (const char *) tname, TRUE);
    xmlFree(tname);
    if (mrec) {
	mrec->pmr_name = nid;
	mrec->pmr_named = true;
    }

    if (pin_rulebook_named_add(rb, nid, ops, import_prec) < 0) {
	pin_error(rb, child, "out of memory");
	return -1;
    }

    return 0;
}

/*
 * Compile one xsl:template node (either named or match-based).
 * Returns 1 if a rule or named template was registered, 0 if the template
 * was skipped or rejected without error, or -1 on a fatal error.
 */
static int
pin_compile_template (xmlNodePtr child, xmlDocPtr docp UNUSED,
		      xo_filter_t *xfp UNUSED, pin_rulebook_t *rb,
		      nus_action_type_t action, int16_t import_prec)
{
    nus_srcfile_id_t src_file_id = pin_src_file(rb, child);
    xmlChar *match = xmlGetProp(child, (const xmlChar *) "match");

    /* A template with a name may run from xsl:call-template */
    rb->prb_ai_caller = xmlHasProp(child, (const xmlChar *) "name") != NULL;
    if (match == NULL) {
	/* Named template (name= but no match=): compile body as op sequence */
	if (pin_compile_named(child, rb, src_file_id, nus_op_id_null_atom(),
			      false, NULL, import_prec) < 0)
	    return -1;
	return 1;
    }

    /* The pattern is parsed once; each "|" alternative is a node */
    const char *match_str = (const char *) match;
    pin_xexpr_t *xexp = pin_xexpr_get(rb, match_str);
    if (xexp == NULL) {
	xmlFree(match);
	return -1;
    }
    pin_pat_reads_note(rb, xexp);

    if (pin_misc_pattern_reads(match_str))
	rb->prb_misc_all = true;

    /* The pattern filter decides as the input arrives */
    if (xexp->px_flags & PXF_KEY) {
	pin_error(rb, child, "xsl:template match \"%s\": key() in a match "
		  "pattern is not supported", match_str);
	xmlFree(match);
	return 0;
    }

    struct xo_xparse_data_s *xdp
	= xo_filter_xparse_data(NULL, pin_rulebook_get_eval_filter(rb));
    ssize_t alts[PIN_MATCH_ALTS_MAX];
    ssize_t alt_count = 0;
    if (xexp->px_root >= 0)
	alt_count = xo_eval_union_alts(xdp, xexp->px_root, alts,
				       PIN_MATCH_ALTS_MAX);
    if (alt_count <= 0 || alt_count > PIN_MATCH_ALTS_MAX) {
	pin_error(rb, child, "xsl:template: unsupported match pattern: %s",
		  match_str);
	xmlFree(match);
	return 0;
    }

    /* A predicate's prefixed call names its URI, from this template */
    if (xexp->px_flags & PXF_CALLS) {
	for (ssize_t i = 0; i < alt_count; i++) {
	    alts[i] = pin_compile_pattern_calls(xdp, child, alts[i]);
	    if (alts[i] < 0) {
		pin_error(rb, child, "xsl:template match \"%s\": out of memory",
			  match_str);
		xmlFree(match);
		return -1;
	    }
	}
    }

    const char *root_name = NULL;
    int root_depth = -1;
    if (alt_count == 1)
	root_depth = pin_match_root_depth(xdp, alts[0], &root_name);

    /* Intern the mode string as a namepool atom (null = default mode) */
    xmlChar *tmode = xmlGetProp(child, (const xmlChar *) "mode");
    nus_name_id_t mode_id = nus_name_id_null_atom();
    if (tmode && tmode[0])
	mode_id = nus_namepool_atom(rb->prb_workspace,
				   (const char *) tmode, TRUE);
    if (tmode)
	xmlFree(tmode);

    /* The body's xsl:apply-imports needs these; pin_compile_walk clears */
    rb->prb_ai_ok = true;
    rb->prb_ai_prec = import_prec;
    rb->prb_ai_mode = mode_id;

    nus_rule_id_t rid;
    nus_rule_t *prp = pin_rule_alloc(rb, &rid);
    if (prp == NULL) {
	psu_log("pin_compile: pin_rule_alloc failed");
	xmlFree(match);
	return -1;
    }

    bzero(prp, sizeof(*prp));
    prp->nr_mode = mode_id;
    prp->nr_import_prec = import_prec;
    prp->nr_src = pin_src_node(rb, child);
    if (rb->prb_brec_cur != 0)
	rb->prb_brecs[rb->prb_brec_cur - 1].pbr_rule = rid;

    /*
     * Stream where we can, buffer when we must.  Op dispatch runs the
     * body at the element's close with the subtree retained.  A body
     * whose one reader is a for-each that qualifies (see
     * pin_template_stream_foreach()) skips op dispatch, which would
     * buffer, and goes to BIA_, whose BIA_FOR_EACH streams it; the
     * loop body is compiled to ops and runs once per item as each one
     * closes.  That is BIA_'s only use: it keeps memory to one item.
     * The streaming compile doesn't report errors, since a loop that
     * can't stream is compiled again, and reported, as ops.
     *
     * However the live stream dispatches the element, an
     * apply-templates running in a retained subtree can reach it too,
     * and there it runs nr_tree_ops.  That compile uses its own reach,
     * since nr_reach decides what the live dispatch buffers.
     */
    bool stream = false;
    bool call_ops = true;	/* nr_tree_ops suits xsl:call-template */

    xmlNodePtr stream_fe = pin_template_stream_foreach(rb, child);
    if (stream_fe != NULL) {
	uint64_t fe_complexity = 0;
	pin_keep_build_t keep;
	pin_keep_build_init(&keep);
	nus_op_id_t fe_ops = pin_compile_ops(stream_fe, rb, src_file_id,
					     &fe_complexity, &prp->nr_reach,
					     0, -1, &keep);
	/*
	 * An empty body still streams: the items are read and dropped.
	 * BIA_FOR_EACH takes a null op id as "don't stream", so give it
	 * a NOP.
	 */
	if (nus_op_id_is_null(fe_ops) && fe_complexity == 0) {
	    nus_op_t *nop = pin_op_alloc(rb, &fe_ops);
	    if (nop != NULL) {
		bzero(nop, sizeof(*nop));
		nop->nop_type = PIN_OP_NOP;
		nop->nop_src.nsl_file = nus_srcfile_index(src_file_id);
	    }
	}
	/* The body's reach is measured from the item, which is all we keep */
	if (fe_complexity == 0 && !nus_op_id_is_null(fe_ops)
		&& !(prp->nr_reach & (XO_REACH_SPINE | XO_REACH_OTHER))) {
	    rb->prb_stream_fe = stream_fe;
	    rb->prb_stream_ops = fe_ops;
	    rb->prb_stream_keep = pin_keep_flatten(rb, &keep);
	    stream = true;

	    /* The item's misc set waits for its grafts */
	    pin_misc_rec_t *fe_rec = pin_misc_rec_new(rb);
	    if (fe_rec) {
		pin_keep_build_clean(&fe_rec->pmr_keep);
		fe_rec->pmr_keep = keep;
		bzero(&keep, sizeof(keep));
		rb->prb_stream_mrec = fe_rec;
	    }
	}
	pin_keep_build_clean(&keep);
    }

    /*
     * The op compile notes the misc the body reads, relative to its
     * context, in a record (pin_misc_rec_t)
     */
    pin_misc_rec_t *mrec = pin_misc_rec_new(rb);
    if (mrec) {
	mrec->pmr_rid = rid;
	mrec->pmr_rule = true;
	mrec->pmr_mode = mode_id;
	mrec->pmr_member = true;
    }

    if (stream) {
	xo_eval_reach_t tree_reach;
	prp->nr_tree_ops = pin_compile_ops(child, rb, src_file_id, NULL,
					   &tree_reach, 1, -1,
					   pin_misc_rec_keep(mrec));
	if (mrec)
	    mrec->pmr_ops = prp->nr_tree_ops;
	prp->nr_body = pin_compile_body(child, rb);
	rb->prb_stream_fe = NULL;
	rb->prb_stream_mrec = NULL;

    } else {
	/* A body that reads its siblings is measured from its parent */
	const char *sib_name = (alt_count == 1 && root_depth < 0)
	    ? pin_match_last_name(xdp, alts[0]) : NULL;
	int depth = (sib_name != NULL
		     && pin_template_siblings(rb, child, src_file_id, sib_name))
	    ? 1 : 0;

	uint32_t mkidx = 0;
	if (mrec && depth) {
	    mrec->pmr_sib = true;
	    mkidx = pin_keep_add(&mrec->pmr_keep, &sib_name, 1, false);
	}

	prp->nr_close_ops = pin_compile_ops_depth(child, rb, src_file_id,
						  NULL, &prp->nr_reach, 1,
						  root_depth,
						  pin_misc_rec_keep(mrec),
						  depth, mkidx);
	prp->nr_tree_ops = prp->nr_close_ops;
	if (mrec)
	    mrec->pmr_ops = prp->nr_close_ops;
	if (nus_op_id_is_null(prp->nr_close_ops))
	    prp->nr_action = action;
	if (root_depth >= 0 || depth != 0)
	    call_ops = false;

	/*
	 * A template whose one reader is a plain apply-templates also
	 * gets a body that dispatches the children as they arrive.
	 * Which one runs is decided once the whole stylesheet is in
	 * (prb_apply_stream).
	 */
	xmlNodePtr stream_apply = nus_op_id_is_null(prp->nr_close_ops) ? NULL
	    : pin_template_stream_apply(rb, child, xexp, root_depth);
	if (stream_apply != NULL) {
	    rb->prb_stream_apply = stream_apply;
	    prp->nr_body = pin_compile_body(child, rb);
	    rb->prb_stream_apply = NULL;
	    if (!nus_body_instr_id_is_null(prp->nr_body))
		prp->nr_flags |= PRF_STREAM_APPLY;
	}

	/*
	 * Likewise for one whose one reader is a copy-of or value-of
	 * of "." (prb_self_stream).
	 */
	xmlNodePtr stream_self = (nus_op_id_is_null(prp->nr_close_ops)
				  || stream_apply != NULL) ? NULL
	    : pin_template_stream_self(rb, child, xexp, root_depth, depth);
	if (stream_self != NULL) {
	    rb->prb_stream_self = stream_self;
	    prp->nr_body = pin_compile_body(child, rb);
	    rb->prb_stream_self = NULL;
	    if (!nus_body_instr_id_is_null(prp->nr_body))
		prp->nr_flags |= PRF_STREAM_SELF;
	}
    }

    /*
     * A template with both match= and name= is also a named template.
     * Its body is usually compiled already as a call would run it;
     * a root or sibling-reading rule's isn't, so it's compiled again.
     * An xsl:apply-imports in it uses this template's precedence and
     * mode, even when it's called from another rule.
     */
    if (xmlHasProp(child, (const xmlChar *) "name")) {
	if (pin_compile_named(child, rb, src_file_id, prp->nr_tree_ops,
			      call_ops, call_ops ? mrec : NULL,
			      import_prec) < 0) {
	    xmlFree(match);
	    return -1;
	}
    }

    /*
     * Read explicit priority=, which applies to every alternative;
     * without it, each alternative has its own default (XSLT 5.5).
     */
    xmlChar *tpri = xmlGetProp(child, (const xmlChar *) "priority");
    bool explicit_pri = (tpri && tpri[0]);
    float priority = explicit_pri ? (float) atof((const char *) tpri) : NAN;
    if (tpri)
	xmlFree(tpri);

    /*
     * match="/" is special: the document root fires no element event,
     * so store the rule id in prb_root_rule and fire it manually in
     * pin_parse.
     *
     * "/name" can only match the document's root element, so it must
     * never be added to the shared per-element xo_filter alongside
     * unanchored apply-templates patterns (e.g. "author[life-span/born]").
     * That filter reports XO_STATUS_FULL for "the whole matched
     * subtree", and once "/authors" goes FULL at depth 0, that status
     * (and its action id) would persist for every descendant element,
     * masking the per-name/per-predicate dispatch decisions
     * apply-templates needs to make for its children.  So treat it
     * the same as match="/": store it (plus the expected root name) in
     * prb_root_rule/prb_root_name and fire it manually in pin_parse.
     */
    /*
     * A root rule in a mode isn't the root rule: only an
     * apply-templates in its mode runs it.  A "/" rule waits with
     * those kept for xsl:apply-imports (prb_shadows), where
     * apply-templates of the document node finds it; "/name" is a
     * match pattern too.
     */
    if (root_depth == 0) {
	if (nus_name_id_is_null(mode_id))
	    pin_compile_root_rule(rb, rid, nus_name_id_null_atom(),
				  explicit_pri ? priority : -0.5f,
				  import_prec);
	else if (pin_rulebook_shadow_add(rb, mode_id, nus_name_id_null_atom(),
					 rid, explicit_pri ? priority : -0.5f,
					 import_prec) < 0) {
	    pin_error(rb, child, "out of memory");
	    xmlFree(match);
	    return -1;
	}
	xmlFree(match);
	return 1;
    }

    if (root_depth == 1) {
	if (nus_name_id_is_null(mode_id))
	    pin_compile_root_rule(rb, rid,
				  nus_namepool_atom(rb->prb_workspace,
						    root_name, TRUE),
				  explicit_pri ? priority : 0.5f, import_prec);

	/*
	 * When the whole input is kept (prb_retain_all), the root
	 * rule is the document's, and this one is found by the
	 * retained-tree dispatch.
	 */
	pin_compile_match_pat(rb, child, xexp, alts[0], mode_id, rid,
			      explicit_pri ? priority
			      : pin_match_priority(xdp, alts[0]),
			      import_prec);
	xmlFree(match);
	return 1;
    }

    for (ssize_t i = 0; i < alt_count; i++) {
	ssize_t alt = alts[i];
	float pri = explicit_pri ? priority : pin_match_priority(xdp, alt);

	/*
	 * Register the alternative by (mode, priority, import_prec)
	 * for the mode filters, which are built by
	 * pin_compile_build_mode_filters once every template in the
	 * stylesheet (and its includes/imports) is known.  The filters
	 * see only elements, so an alternative ending in text(),
	 * comment() or processing-instruction() is left to
	 * apply-templates.
	 */
	switch (pin_match_last_ntest(xdp, alt)) {
	case XO_NTEST_TEXT:
	case XO_NTEST_COMMENT:
	case XO_NTEST_PI:
	    break;

	default:
	    if (pin_rulebook_mode_register(rb, mode_id, xexp, alt, rid, pri,
					   import_prec) < 0) {
		pin_error(rb, child, "xsl:template: could not register "
			  "match pattern: %s", match_str);
		xmlFree(match);
		return -1;
	    }
	    break;
	}

	/* And with the apply-templates dispatch */
	pin_compile_apply_add(rb, child, xexp, alt, mode_id, rid, pri,
			      import_prec);
    }

    xmlFree(match);
    return 1;
}

/*
 * Walks one stylesheet document's top-level children, compiling templates,
 * variables, includes/imports (recursively), and output-related elements.
 * This is the shared body used both by the public pin_compile entry point
 * and by pin_compile_include/pin_compile_import for nested documents; only
 * the outermost pin_compile call goes on to call
 * pin_compile_build_mode_filters, once every include/import in the whole
 * compilation unit has contributed its match patterns.
 */
static int
pin_compile_walk (xmlDocPtr docp, xo_filter_t *xfp, pin_rulebook_t *rb,
		  nus_action_type_t action, int16_t import_prec);

/*
 * Read the xsl:include or xsl:import module at "url", using the
 * rulebook's module loader if it has one.
 */
static xmlDocPtr
pin_compile_load_module (pin_rulebook_t *rb, const char *url)
{
    int options = XML_PARSE_NOENT | XML_PARSE_NONET;

    if (rb->prb_module_loader)
	return rb->prb_module_loader(url, options,
				     rb->prb_module_loader_opaque);

    return xmlReadFile(url, NULL, options);
}

/*
 * Compile an xsl:include: load the referenced document and compile it at
 * the same import precedence as the including stylesheet.
 */
static int
pin_compile_include (xmlNodePtr child, xmlDocPtr docp, xo_filter_t *xfp,
		     pin_rulebook_t *rb, nus_action_type_t action,
		     int16_t import_prec)
{
    xmlChar *href = xmlGetProp(child, (const xmlChar *) "href");
    if (href == NULL) {
	pin_error(rb, child, "xsl:include: missing href attribute");
	return 0;
    }
    xmlChar *url = xmlBuildURI(href, docp->URL);
    if (url == NULL) {
	pin_error(rb, child, "xsl:include: unable to resolve href '%s'",
		  (const char *) href);
	xmlFree(href);
	return 0;
    }
    xmlFree(href);
    xmlDocPtr inc = pin_compile_load_module(rb, (const char *) url);
    if (inc == NULL) {
	pin_error(rb, child, "xsl:include: unable to load '%s'",
		  (const char *) url);
	xmlFree(url);
	return 0;
    }
    xmlFree(url);
    int count = pin_compile_walk(inc, xfp, rb, action, import_prec);

    /* As for xsl:import, keep the tree for document("") */
    if (pin_rulebook_style_doc_add(rb, inc) < 0)
	xmlFreeDoc(inc);
    return (count > 0) ? count : 0;
}

/*
 * Compile an xsl:import: load the referenced document and compile it
 * at the next import precedence down.  XSLT orders modules by a
 * post-order walk of the import tree, the main stylesheet highest.
 * pin_compile_walk() gives each module's imports in reverse document
 * order, so a pre-order walk handing out numbers downward from the
 * main stylesheet's 0 gives the same order.  An import in an included
 * stylesheet is numbered when the include is reached, below the
 * includer's own imports; XSLT would put it above them.
 */
static int
pin_compile_import (xmlNodePtr child, xmlDocPtr docp, xo_filter_t *xfp,
		    pin_rulebook_t *rb, nus_action_type_t action)
{
    if (rb->prb_prec_low == INT16_MIN) {
	pin_error(rb, child, "xsl:import: too many imports");
	return 0;
    }


    xmlChar *href = xmlGetProp(child, (const xmlChar *) "href");
    if (href == NULL) {
	pin_error(rb, child, "xsl:import: missing href attribute");
	return 0;
    }
    xmlChar *url = xmlBuildURI(href, docp->URL);
    if (url == NULL) {
	pin_error(rb, child, "xsl:import: unable to resolve href '%s'",
		  (const char *) href);
	xmlFree(href);
	return 0;
    }
    xmlFree(href);
    xmlDocPtr imp = pin_compile_load_module(rb, (const char *) url);
    if (imp == NULL) {
	pin_error(rb, child, "xsl:import: unable to load '%s'",
		  (const char *) url);
	xmlFree(url);
	return 0;
    }
    xmlFree(url);
    rb->prb_prec_low -= 1;
    int count = pin_compile_walk(imp, xfp, rb, action, rb->prb_prec_low);

    /* Compiling leaves imp untouched, so keep it for document("") */
    if (pin_rulebook_style_doc_add(rb, imp) < 0)
        xmlFreeDoc(imp);
    return (count > 0) ? count : 0;
}

/*
 * Return TRUE if an xsl:output at import precedence "prec" that gives
 * setting "which" (PIN_OUT_*) should set it, recording that it did.
 * One of higher precedence keeps its value; at equal precedence the
 * later wins, as XSLT's recovery for that error.
 */
static int
pin_compile_output_take (pin_output_settings_t *op, int which, int16_t prec)
{
    if ((op->pos_given & (1<<which)) && op->pos_prec[which] > prec)
	return FALSE;

    op->pos_given |= (1<<which);
    op->pos_prec[which] = prec;
    return TRUE;
}

/*
 * Store attribute "name" (in namespace "uri", or any namespace if
 * "uri" is NULL) in "*idp", as setting "which" at precedence "prec".
 */
static void
pin_compile_output_attribute (pin_rulebook_t *rb, xmlNodePtr child,
			      const char *uri, const char *name,
			      nus_name_id_t *idp, int which, int16_t prec)
{
    xmlChar *value = uri
        ? xmlGetNsProp(child, (const xmlChar *) name, (const xmlChar *) uri)
        : xmlGetProp(child, (const xmlChar *) name);
    if (value == NULL)
	return;

    if (pin_compile_output_take(&rb->prb_output, which, prec))
	*idp = nus_namepool_atom(rb->prb_workspace, (const char *) value,
				 TRUE);
    xmlFree(value);
}

static int
pin_compile_output_yes (xmlNodePtr child, const char *name, int *valuep)
{
    xmlChar *value = xmlGetProp(child, (const xmlChar *) name);
    if (value) {
	*valuep = (strcmp((const char *) value, "yes") == 0) ? 1 : 0;
	xmlFree(value);
	return 1;
    }

    *valuep = 0;		/* Just to be safe */
    return 0;
}

static int
pin_compile_strip_space (xmlNodePtr child, pin_rulebook_t *rb)
{
    int val;
    int shallow = pin_compile_output_yes(child, "shallow", &val) && val;

    xmlChar *elements = xmlGetProp(child, (const xmlChar *) "elements");
    if (elements == NULL)
	return 0;

    if (strcmp((const char *) elements, "*") == 0) {
	if (shallow)
	    rb->prb_shallow_all = 1;
	else
	    rb->prb_strip_all = 1;
    } else {
	const char *p = (const char *) elements;
	while (*p) {
	    while (*p && isspace((unsigned char) *p))
		p += 1;
	    if (*p == '\0')
		break;
	    const char *start = p;
	    while (*p && !isspace((unsigned char) *p))
		p += 1;
	    char *name = strndup(start, (size_t) (p - start));
	    if (name != NULL) {
		nus_name_id_t nid = nus_namepool_atom(rb->prb_workspace, name,
						      TRUE);
		pin_rulebook_strip_name_add(rb, nid, shallow);
		free(name);
	    }
	}
    }
    xmlFree(elements);
    return 0;
}

/*
 * xsl:preserve-space: for now only logs a note; full element-list tracking
 * can be added when needed.
 */
static int
pin_compile_preserve_space (xmlNodePtr child UNUSED, pin_rulebook_t *rb UNUSED)
{
    return 0;
}

/*
 * Compile an xsl:output element at import precedence "import_prec":
 * read its attributes into rb->prb_output.  Imports compile before
 * the importer's own xsl:output, so each setting keeps the precedence
 * it came from (pin_compile_output_take).
 */
static int
pin_compile_output (xmlNodePtr child, pin_rulebook_t *rb, int16_t import_prec)
{
    pin_output_settings_t *op = &rb->prb_output;

    pin_compile_output_attribute(rb, child, NULL, "method", &op->pos_method,
				 PIN_OUT_METHOD, import_prec);
    pin_compile_output_attribute(rb, child, PIN_SLAX_URI, "make",
                                 &op->pos_make, PIN_OUT_MAKE, import_prec);
    pin_compile_output_attribute(rb, child, NULL, "encoding",
                                 &op->pos_encoding, PIN_OUT_ENCODING,
				 import_prec);

    int val;

    if (pin_compile_output_yes(child, "omit-xml-declaration", &val)
	    && pin_compile_output_take(op, PIN_OUT_OMIT_XML_DECL,
				       import_prec)) {
	op->pos_omit_xml_decl = val;
	op->pos_omit_xml_decl_set = 1;
    }

    if (pin_compile_output_yes(child, "indent", &val)
	    && pin_compile_output_take(op, PIN_OUT_INDENT, import_prec)) {
	op->pos_indent = val;
	op->pos_indent_set = 1;
    }

    pin_compile_output_attribute(rb, child, NULL, "doctype-public",
				 &op->pos_doctype_public,
				 PIN_OUT_DOCTYPE_PUBLIC, import_prec);
    pin_compile_output_attribute(rb, child, NULL, "doctype-system",
				 &op->pos_doctype_system,
				 PIN_OUT_DOCTYPE_SYSTEM, import_prec);
    pin_compile_output_attribute(rb, child, NULL, "media-type",
                                 &op->pos_media_type, PIN_OUT_MEDIA_TYPE,
				 import_prec);

    return 0;
}

/*
 * Compile an xsl:key's programs and add them to the key at 'key': the
 * use expression, then each alternative of the match pattern.
 * Returns 1, 0 when one doesn't compile (reported), or -1 when out of
 * memory.
 */
static int
pin_compile_key_progs (pin_rulebook_t *rb, xmlNodePtr knode,
		       const char *name, uint32_t key, pin_xexpr_t *mxexp,
		       pin_xexpr_t *uxexp)
{
    xo_filter_t *xfp = pin_rulebook_get_eval_filter(rb);
    struct xo_xparse_data_s *xdp = xo_filter_xparse_data(NULL, xfp);
    xo_filter_data_t *dp = xo_filter_get_data_ptr(xfp);
    xo_filter_data_ops_t *ops = xo_filter_get_data_ops(xfp);

    ssize_t alts[PIN_MATCH_ALTS_MAX];
    ssize_t alt_count = 0;
    if (mxexp->px_root >= 0)
	alt_count = xo_eval_union_alts(xdp, mxexp->px_root, alts,
				       PIN_MATCH_ALTS_MAX);
    if (alt_count <= 0 || alt_count > PIN_MATCH_ALTS_MAX) {
	pin_error(rb, knode, "xsl:key '%s': unsupported match pattern: %s",
		  name, mxexp->px_text);
	return 0;
    }

    if (uxexp->px_root < 0) {
	pin_error(rb, knode, "xsl:key '%s': unable to parse use \"%s\"",
		  name, uxexp->px_text);
	return 0;
    }

    /* A predicate's prefixed call names its URI, from this element */
    if (mxexp->px_flags & PXF_CALLS) {
	for (ssize_t i = 0; i < alt_count; i++) {
	    alts[i] = pin_compile_pattern_calls(xdp, knode, alts[i]);
	    if (alts[i] < 0)
		return -1;
	}
    }

    uint32_t ns_count = pin_compile_ns_count(knode);
    nus_ns_map_t ns_map[ns_count ?: 1];
    pin_compile_ns_fill(rb, knode, ns_map, ns_count);

    pin_filter_set_compile_ns(xfp, ns_map, ns_count);
    pin_filter_clear_compile_error();
    xo_eval_prog_t *progp = xo_eval_compile(xdp, uxexp->px_root, dp, ops);
    if (progp == NULL) {
	pin_error(rb, knode, "xsl:key '%s': unable to compile use \"%s\"",
		  name, uxexp->px_text);
	return 0;
    }

    uint32_t use = pin_rulebook_eval_prog_add(rb, progp, ns_map, ns_count);
    if (use == UINT32_MAX) {
	xo_eval_prog_destroy(progp);
	return -1;
    }
    nus_srcloc_t loc = pin_src_attr(rb, knode, "use");
    pin_eval_set_src(rb, use, &loc, uxexp->px_text);

    for (ssize_t i = 0; i < alt_count; i++) {
	pin_filter_set_compile_ns(xfp, ns_map, ns_count);
	pin_filter_clear_compile_error();
	progp = xo_eval_compile_pattern(xdp, alts[i], dp, ops);
	if (progp == NULL) {
	    const char *why = pin_filter_last_compile_error();
	    pin_error(rb, knode, "xsl:key '%s': match \"%s\": %s", name,
		      mxexp->px_text,
		      why ? why : "a pattern that doesn't compile");
	    return 0;
	}

	uint32_t match = pin_rulebook_eval_prog_add(rb, progp, ns_map,
						    ns_count);
	if (match == UINT32_MAX) {
	    xo_eval_prog_destroy(progp);
	    return -1;
	}
	loc = pin_src_attr(rb, knode, "match");
	pin_eval_set_src(rb, match, &loc, mxexp->px_text);

	if (pin_rulebook_key_def_add(rb, key, match, use) < 0)
	    return -1;
    }

    return 1;
}

/*
 * Compile a top-level xsl:key into the rulebook's key table.  The
 * xsl:keys with one name make one key.  Returns 1 when it's added, 0
 * when it's rejected (and reported), or -1 when out of memory.
 */
static int
pin_compile_key (xmlNodePtr knode, pin_rulebook_t *rb)
{
    nus_workspace_t *pwp = rb->prb_workspace;
    xmlChar *name = xmlGetProp(knode, (const xmlChar *) "name");
    xmlChar *match = xmlGetProp(knode, (const xmlChar *) "match");
    xmlChar *use = xmlGetProp(knode, (const xmlChar *) "use");
    int rc = 0;

    if (name == NULL || match == NULL || use == NULL) {
	pin_error(rb, knode, "xsl:key: needs name, match and use attributes");
	goto out;
    }

    /* The name's prefix is bound here, at the xsl:key */
    const char *local = (const char *) name;
    const char *colon = strchr(local, ':');
    nus_name_id_t uri = nus_name_id_null_atom();
    if (colon) {
	char *prefix = pin_strndup(local, colon - local);
	xmlNsPtr nsp = prefix
	    ? xmlSearchNs(knode->doc, knode, (const xmlChar *) prefix) : NULL;
	xo_free(prefix);
	if (nsp == NULL || nsp->href == NULL) {
	    pin_error(rb, knode, "xsl:key: unknown prefix in name '%s'",
		      (const char *) name);
	    goto out;
	}

	uri = nus_namepool_atom(pwp, (const char *) nsp->href, TRUE);
	local = colon + 1;
    }

    /* The name is known even if the definition fails, for key() */
    uint32_t key = pin_rulebook_key_add(rb, uri,
					nus_namepool_atom(pwp, local, TRUE));
    pin_xexpr_t *mxexp = pin_xexpr_get(rb, (const char *) match);
    pin_xexpr_t *uxexp = pin_xexpr_get(rb, (const char *) use);
    pin_pat_reads_note(rb, mxexp);
    pin_pat_reads_note(rb, uxexp);
    if (key == UINT32_MAX || mxexp == NULL || uxexp == NULL) {
	rc = -1;
	goto out;
    }

    /* XSLT forbids it, and building the index would recurse */
    if ((mxexp->px_flags | uxexp->px_flags) & PXF_KEY) {
	pin_error(rb, knode, "xsl:key '%s': key() can't be used in an "
		  "xsl:key's match or use", (const char *) name);
	goto out;
    }

    /* A key indexes the whole input, wherever its misc lies */
    if (pin_misc_expr_tests((const char *) match)
	    || pin_misc_expr_tests((const char *) use))
	rb->prb_misc_all = true;

    rc = pin_compile_key_progs(rb, knode, (const char *) name, key,
			       mxexp, uxexp);

 out:
    if (name)
	xmlFree(name);
    if (match)
	xmlFree(match);
    if (use)
	xmlFree(use);
    return rc;
}

/*
 * The function a func:function element defines, found from its
 * name's prefix.  'add' makes the entry when it's not there, and
 * reports a bad name.
 */
static pin_function_t *
pin_compile_function_entry (xmlNodePtr fnode, pin_rulebook_t *rb, int add)
{
    nus_workspace_t *pwp = rb->prb_workspace;
    pin_function_t *pfp = NULL;
    xmlChar *fname = xmlGetProp(fnode, (const xmlChar *) "name");
    const char *cp = fname ? strchr((const char *) fname, ':') : NULL;

    if (cp == NULL || cp[1] == '\0') {
	if (add)
	    pin_error(rb, fnode, "func:function: name '%s' needs a prefix",
		      fname ? (const char *) fname : "");
	goto out;
    }

    char *prefix = pin_strndup((const char *) fname, cp - (const char *) fname);
    xmlNsPtr nsp = prefix
	? xmlSearchNs(fnode->doc, fnode, (const xmlChar *) prefix) : NULL;
    xo_free(prefix);
    if (nsp == NULL || nsp->href == NULL) {
	if (add)
	    pin_error(rb, fnode, "func:function: unknown prefix in '%s'",
		      (const char *) fname);
	goto out;
    }

    nus_name_id_t uri = nus_namepool_atom(pwp, (const char *) nsp->href,
					  TRUE);
    nus_name_id_t local = nus_namepool_atom(pwp, cp + 1, TRUE);
    pfp = add ? pin_rulebook_function_add(rb, uri, local)
	: pin_rulebook_function_find(rb, uri, local);

 out:
    if (fname)
	xmlFree(fname);
    return pfp;
}

/*
 * Record a func:function's name and params, so calls to it compile
 * wherever they are.  Returns 0, or -1 on allocation failure.
 */
static int
pin_compile_function_register (xmlNodePtr fnode, pin_rulebook_t *rb)
{
    pin_function_t *pfp = pin_compile_function_entry(fnode, rb, 1);
    if (pfp == NULL)
	return 0;

    uint32_t count = 0;
    for (xmlNodePtr cp = fnode->children; cp; cp = cp->next)
	if (pin_is_xsl(cp, "param"))
	    count += 1;

    xo_free(pfp->pf_params);
    pfp->pf_params = NULL;
    pfp->pf_param_count = 0;
    if (count == 0)
	return 0;

    pfp->pf_params = pin_calloc(count, sizeof(*pfp->pf_params));
    if (pfp->pf_params == NULL)
	return -1;

    for (xmlNodePtr cp = fnode->children; cp; cp = cp->next) {
	if (!pin_is_xsl(cp, "param"))
	    continue;

	xmlChar *pname = xmlGetProp(cp, (const xmlChar *) "name");
	pfp->pf_params[pfp->pf_param_count]
	    = nus_namepool_atom(rb->prb_workspace,
				pname ? (const char *) pname : "", TRUE);
	pfp->pf_param_count += 1;
	if (pname)
	    xmlFree(pname);
    }

    return 0;
}

/*
 * Compile a func:function's body.  Anything the body writes is built
 * into a fragment and dropped, since only its func:result is used.
 * Returns 1, or 0 when nothing compiled.
 */
static int
pin_compile_function (xmlNodePtr fnode, xmlDocPtr docp UNUSED,
		      pin_rulebook_t *rb)
{
    pin_function_t *pfp = pin_compile_function_entry(fnode, rb, 0);
    if (pfp == NULL)
	return 0;

    nus_op_id_t head = nus_op_id_null_atom();
    pin_op_cursor_t cur = {
	.poc_nextp = &head,
	.poc_rb = rb,
	.poc_src = pin_src_node(rb, fnode),
	.poc_complexity = 0,
	.poc_report = 1,
	.poc_doc_depth = -1,
    };

    /* What the body reads of misc, from its context */
    pin_keep_build_t keep;
    pin_keep_build_init(&keep);
    keep.pkb_misc_only = true;
    cur.poc_keep = &keep;

    pfp->pf_state = PFS_BUSY;

    uint32_t seeded = pin_compile_ns_seed(fnode, &cur);
    int rc = pin_compile_build(fnode, &cur);
    if (rc == 0) {
	nus_op_t *discard = pin_op_new(&cur, NULL);
	if (discard == NULL)
	    rc = -1;
	else
	    discard->nop_type = PIN_OP_DISCARD;
    }
    if (seeded)
	pin_compile_ns_pop(&cur, seeded);
    xo_free(cur.poc_ns_stack);

    /* Expressions give their reach; ops that walk nodes read the subtree */
    xo_eval_reach_t reach = cur.poc_reach;
    if (rc == 0 && pin_ops_read_input(rb, head))
	reach |= XO_REACH_SUBTREE;

    pfp = pin_compile_function_entry(fnode, rb, 0);
    pfp->pf_state = PFS_DONE;
    pfp->pf_reach = reach;

    /*
     * A call's reach then has XO_REACH_MISC, so its caller reads all
     * misc below the call's context.  Templates the body applies
     * might read misc, so they count too.  Misc it can't place, or a
     * template applied to nodes it can't place, keeps it all.
     */
    pfp->pf_misc = keep.pkb_failed || keep.pkb_far
	|| keep.pkb_grafts_count || pin_misc_has(&keep, 0);
    if (keep.pkb_failed || keep.pkb_far)
	rb->prb_misc_all = true;
    for (uint32_t i = 0; i < keep.pkb_grafts_count; i++) {
	if (keep.pkb_grafts[i].pmg_place.pmp_how == PIN_MPLACE_FAR)
	    rb->prb_misc_all = true;
    }
    pin_keep_build_clean(&keep);

    if (rc < 0)
	return 0;

    pfp->pf_ops = head;
    return 1;
}

/*
 * Reach hook: what the body of the func:function a call names reads,
 * from the call's context node.  A body that reads past its subtree
 * and spine has set prb_retain_all already, so that part isn't passed
 * on, to keep the caller from repeating the warning.
 */
static xo_eval_reach_t
pin_compile_function_reach (void *opaque, const char *name,
			    const char **whyp)
{
    pin_rulebook_t *rb = opaque;

    if (strchr(name, ':') == NULL && name[0] != '{')
	return (xo_eval_reach_t) pin_filter_unprefixed_reach(name);

    xo_filter_t *xfp = pin_rulebook_get_eval_filter(rb);
    pin_function_t *pfp = pin_filter_function_lookup(xfp, rb, name);
    if (pfp == NULL)
	return (xo_eval_reach_t) pin_filter_prefixed_reach(xfp, name, whyp);

    switch (pfp->pf_state) {
    case PFS_BUSY:		/* A recursive call reads what the body does */
	return XO_REACH_SELF;

    case PFS_DONE:
	return (pfp->pf_reach & (XO_REACH_SUBTREE | XO_REACH_SPINE))
	    | (pfp->pf_misc ? XO_REACH_MISC : 0);
    }

    return XO_REACH_SUBTREE | XO_REACH_SPINE;
}

static int
pin_compile_walk (xmlDocPtr docp, xo_filter_t *xfp, pin_rulebook_t *rb,
		  nus_action_type_t action, int16_t import_prec)
{
    xmlNodePtr root = xmlDocGetRootElement(docp);
    if (!pin_is_xsl(root, NULL)) {
	psu_error(docp->URL ? (const char *) docp->URL : NULL, 0,
		  "document root is not an xsl:stylesheet element");
	return -1;
    }

    int count = 0;

    /*
     * A module's aliases apply to its imports' literal elements too,
     * so they're recorded before anything compiles
     */
    for (xmlNodePtr child = root->children; child; child = child->next) {
	if (pin_is_xsl(child, "namespace-alias"))
	    pin_compile_ns_alias(child, rb, import_prec);
    }

    /*
     * Imports come first, last to first, so they number as
     * pin_compile_import() says.  Their rules are then in place when
     * this module's templates are registered.
     */
    xmlNodePtr last_import = NULL;
    for (xmlNodePtr child = root->children; child; child = child->next) {
	if (pin_is_xsl(child, "import"))
	    last_import = child;
    }

    for (xmlNodePtr child = last_import; child; child = child->prev) {
	if (!pin_is_xsl(child, "import"))
	    continue;

	int rc = pin_compile_import(child, docp, xfp, rb, action);
	if (rc < 0)
	    return -1;
	count += rc;
    }

    /* Functions can be called before (or from inside) their definitions */
    for (xmlNodePtr child = root->children; child; child = child->next) {
	if (pin_is_func(child, "function")
		&& pin_compile_function_register(child, rb) < 0)
	    return -1;
    }

    /* A call's reach includes the body's, so bodies compile first */
    for (xmlNodePtr child = root->children; child; child = child->next) {
	if (pin_is_func(child, "function")) {
	    pin_brec_begin(rb, child);
	    count += pin_compile_function(child, docp, rb);
	    pin_brec_end(rb, child);
	}
    }

    for (xmlNodePtr child = root->children; child; child = child->next) {
	int rc;
	if (pin_is_xsl(child, "variable") || pin_is_xsl(child, "param"))
	    rc = pin_compile_global_var(child, rb, import_prec);
	else if (pin_is_xsl(child, "template")) {
	    pin_brec_begin(rb, child);
	    rc = pin_compile_template(child, docp, xfp, rb, action, import_prec);
	    pin_brec_end(rb, child);
	    rb->prb_ai_ok = false;
	    rb->prb_ai_caller = false;
	} else if (pin_is_xsl(child, "include"))
	    rc = pin_compile_include(child, docp, xfp, rb, action, import_prec);
	else if (pin_is_xsl(child, "output"))
	    rc = pin_compile_output(child, rb, import_prec);
	else if (pin_is_xsl(child, "key"))
	    rc = pin_compile_key(child, rb);
	else if (pin_is_xsl(child, "strip-space"))
	    rc = pin_compile_strip_space(child, rb);
	else if (pin_is_xsl(child, "preserve-space"))
	    rc = pin_compile_preserve_space(child, rb);
	else
	    continue;
	if (rc < 0)
	    return -1;
	count += rc;
    }

    return count;
}

/*
 * Drains rb->prb_mode_entries (populated by pin_rulebook_mode_register while
 * walking xsl:template match= patterns) into actual xo_filter_t instances:
 * default-mode entries go into the caller-supplied default_xfp, and each
 * distinct named mode gets its own freshly created filter, reused across all
 * entries that share that mode and recorded via pin_rulebook_set_mode_filter
 * so pin_parse can find it later by mode id.
 *
 * xpath syntax validation was deferred until now (pin_rulebook_mode_register
 * itself does not validate); a bad pattern is reported here via pin_error
 * (which increments prb_errors) and compilation continues so that every bad
 * pattern in the stylesheet is reported, not just the first. Allocation
 * failures (out of memory) are fatal and return -1 immediately.
 */
/*
 * Catch a filter's warning in the char[256] at 'data', for a refusal
 * that's reported in pin's own words.  The first one wins.
 */
static void
pin_compile_catch_warn (void *data, const char *fmt, va_list vap)
{
    char *buf = data;
    if (buf[0] == '\0')
	vsnprintf(buf, 256, fmt, vap);
}

/* A call the live filters can't make, and why (pin_compile_live_call_fn) */
typedef struct pin_live_call_s {
    const char *plc_func;	/* The function's name */
    const char *plc_why;	/* What it needs that they lack */
} pin_live_call_t;

/*
 * xo_eval_walk callback: find a call the live filters can't make.
 * They have no node-set ops, so of the functions that read the node
 * they run only name() and local-name() of the element being opened
 * (pin_filter_live_name).  Nor do they have the stylesheet's
 * namespaces, so a QName argument can't have a prefix.  position()
 * and last() are the positional patterns' (pin_parse_sib_defer).
 */
static int
pin_compile_live_call_fn (void *opaque, const xo_eval_walk_t *xewp)
{
    static const char *const needs_node[] = {
	"count", "current", "generate-id", "local-name", "name",
	"namespace-uri", NULL
    };
    static const char *const qname_arg[] = {
	"element-available", "function-available", "key",
	"system-property", NULL
    };
    pin_live_call_t *plcp = opaque;
    const char *fn = xewp->xew_func;

    if (xewp->xew_kind != XO_EVAL_WALK_CALL || fn == NULL)
	return 0;

    if (xewp->xew_args == 0
	    && (strcmp(fn, "name") == 0 || strcmp(fn, "local-name") == 0))
	return 0;

    for (const char *const *np = needs_node; *np; np++) {
	if (strcmp(fn, *np) == 0) {
	    plcp->plc_func = *np;
	    plcp->plc_why = "needs the node";
	    return 1;
	}
    }

    if (xewp->xew_str != NULL && strchr(xewp->xew_str, ':') == NULL)
	return 0;

    for (const char *const *np = qname_arg; *np; np++) {
	if (strcmp(fn, *np) == 0) {
	    plcp->plc_func = *np;
	    plcp->plc_why = "needs the stylesheet's namespaces";
	    return 1;
	}
    }

    return 0;
}

static int
pin_compile_build_mode_filters (pin_rulebook_t *rb, nus_workspace_t *pwp,
				xo_filter_t *default_xfp)
{
    pin_mode_entry_t *ep = NULL;
    struct xo_xparse_data_s *eval_xdp
	= xo_filter_xparse_data(NULL, pin_rulebook_get_eval_filter(rb));

    /* A pattern's predicate may call the stylesheet's func:functions */
    pin_filter_set_rulebook(default_xfp, rb);

    while ((ep = pin_rulebook_mode_next(rb, ep)) != NULL) {
	xo_filter_t *xfp;

	if (nus_name_id_is_null(ep->pme_mode)) {
	    xfp = default_xfp;
	} else {
	    xfp = pin_rulebook_get_mode_filter(rb, ep->pme_mode);
	    if (xfp == NULL) {
		xfp = pin_filter_create(NULL, pwp);
		if (xfp == NULL) {
		    psu_log("pin_compile: pin_filter_create failed for mode '%s'",
			    nus_namepool_string(pwp, ep->pme_mode));
		    return -1;
		}
		if (pin_rulebook_set_mode_filter(rb, ep->pme_mode, xfp) < 0) {
		    xo_filter_destroy_standalone(xfp);
		    return -1;
		}
		pin_filter_set_rulebook(xfp, rb);
	    }
	}

	/*
	 * A pattern the retained-tree dispatch has can fall back to it.
	 * When the whole input is already kept, nothing dispatches live,
	 * so the filter needn't see it.
	 */
	const char *xpath = ep->pme_xexpr->px_text;
	nus_rule_t *prp = pin_rulebook_rule(rb, ep->pme_rule);
	bool fallback = prp && !(prp->nr_flags & PRF_TREE_PAT_FAIL);
	if (fallback && rb->prb_retain_all)
	    continue;

	/* Catch the filter's reason, to report it in pin's own words */
	char why[256] = "";
	pin_live_call_t call = { NULL, NULL };
	int rc;
	if (fallback && xo_eval_walk(eval_xdp, ep->pme_alt,
				     pin_compile_live_call_fn, &call) > 0) {
	    snprintf(why, sizeof(why), "%s() %s", call.plc_func, call.plc_why);
	    rc = -1;
	} else {
	    if (fallback)
		xo_filter_set_warn_func(xfp, pin_compile_catch_warn, why);
	    rc = pin_filter_add_parsed(xfp, eval_xdp, ep->pme_alt,
				       ep->pme_rule,
				       (double) ep->pme_priority,
				       ep->pme_import_prec);
	    if (fallback)
		xo_filter_set_warn_func(xfp, NULL, NULL);
	}

	if (rc < 0 && fallback) {
	    /*
	     * Keep the whole input and run the pattern over the retained
	     * tree.  Say so only when nothing else already keeps it.
	     */
	    if (!rb->prb_retain_all)
		psu_warning(nus_srcloc_path(pwp, &prp->nr_src),
			    (int) prp->nr_src.nsl_line,
			    "xsl:template match \"%s\": the streaming "
			    "filter can't take it (%s); the whole input will "
			    "be buffered", xpath, why[0] ? why : "unknown");
	    rb->prb_retain_all = true;
	} else if (rc < 0) {
	    pin_error(rb, NULL,
		     "xsl:template: unsupported match pattern: %s (%s:%u)",
		     xpath,
		     prp ? nus_srcloc_path(pwp, &prp->nr_src) : "?",
		     prp ? prp->nr_src.nsl_line : 0);
	}
    }

    return 0;
}

/*
 * Checks every recorded xsl:call-template site against the named-template
 * registry, now that the whole compilation unit (all includes/imports) has
 * finished compiling.  A name that still doesn't resolve is a genuine
 * error -- a misspelled name, or a target that was rejected for having an
 * unsupported body -- and the caller needs to see it, not have the call
 * silently do nothing at runtime.  Like pin_compile_build_mode_filters,
 * every bad call is reported, not just the first.
 */
static void
pin_compile_validate_calls (pin_rulebook_t *rb)
{
    nus_workspace_t *pwp = rb->prb_workspace;

    for (uint32_t i = 0; i < rb->prb_pending_call_count; i++) {
	pin_pending_call_t *pcp = &rb->prb_pending_calls[i];
	if (pin_rulebook_named_exists(rb, pcp->pc_name))
	    continue;

	pin_error(rb, NULL,
		 "xsl:call-template: no template named '%s' (%s:%u)",
		 nus_namepool_string(pwp, pcp->pc_name),
		 nus_srcloc_path(pwp, &pcp->pc_src),
		 pcp->pc_src.nsl_line);
    }
}

/* The program being checked by pin_compile_key_name_fn */
typedef struct pin_key_check_s {
    pin_rulebook_t *pkc_rb;	/* Rulebook, with its key table */
    const nus_ns_map_t *pkc_ns;	/* The program's namespace bindings */
    uint32_t pkc_ns_count;	/* Entries in pkc_ns */
    const char *pkc_file;	/* Where the program came from */
    uint32_t pkc_line;		/* Its line */
    const char *pkc_text;	/* Its text */
} pin_key_check_t;

/*
 * xo_eval_walk callback: report a key() call whose literal first
 * argument names no xsl:key.  A prefix is resolved through the
 * program's bindings, nearest last.
 */
static int
pin_compile_key_name_fn (void *opaque, const xo_eval_walk_t *xewp)
{
    pin_key_check_t *pkcp = opaque;
    if (xewp->xew_kind != XO_EVAL_WALK_CALL || xewp->xew_str == NULL
	    || strcmp(xewp->xew_func, "key") != 0)
	return 0;

    pin_rulebook_t *rb = pkcp->pkc_rb;
    nus_workspace_t *pwp = rb->prb_workspace;
    const char *name = xewp->xew_str;
    const char *local = name;
    const char *colon = strchr(name, ':');
    nus_name_id_t uri = nus_name_id_null_atom();
    int bound = TRUE;

    if (colon) {
	size_t plen = (size_t) (colon - name);
	char prefix[plen + 1];
	memcpy(prefix, name, plen);
	prefix[plen] = '\0';

	nus_name_id_t pid = nus_namepool_atom(pwp, prefix, FALSE);
	bound = FALSE;
	for (uint32_t i = pkcp->pkc_ns_count; i > 0; i--) {
	    if (!nus_name_id_is_null(pid)
		    && nus_name_id_equal(pkcp->pkc_ns[i - 1].nnm_prefix, pid)) {
		uri = pkcp->pkc_ns[i - 1].nnm_uri;
		bound = TRUE;
		break;
	    }
	}
	local = colon + 1;
    }

    nus_name_id_t local_id = nus_namepool_atom(pwp, local, FALSE);
    if (bound && !nus_name_id_is_null(local_id)
	    && pin_rulebook_key_find(rb, uri, local_id) != UINT32_MAX)
	return 0;

    psu_error(pkcp->pkc_file, (int) pkcp->pkc_line,
	      "key(): no xsl:key named '%s': %s", name, pkcp->pkc_text);
    rb->prb_errors += 1;
    return 0;
}

/*
 * Check each key() call that names its key with a literal, now that
 * every xsl:key (in includes and imports, too) is known.  An
 * expression compiled more than once is checked once.
 */
static void
pin_compile_validate_keys (pin_rulebook_t *rb)
{
    nus_workspace_t *pwp = rb->prb_workspace;
    struct xo_xparse_data_s *xdp
	= xo_filter_xparse_data(NULL, pin_rulebook_get_eval_filter(rb));

    for (uint32_t i = 0; i < rb->prb_eval_prog_count; i++) {
	nus_name_id_t text = nus_name_id_null_atom();
	nus_srcloc_t loc = pin_rulebook_eval_prog_src(rb, i, &text);
	if (nus_name_id_is_null(text))
	    continue;

	const char *str = nus_namepool_string(pwp, text);
	pin_xexpr_t *xexp = str ? pin_xexpr_get(rb, str) : NULL;
	if (xexp == NULL || xexp->px_root < 0 || !(xexp->px_flags & PXF_KEY))
	    continue;

	int seen = FALSE;
	for (uint32_t j = 0; j < i && !seen; j++) {
	    nus_name_id_t jtext = nus_name_id_null_atom();
	    nus_srcloc_t jloc = pin_rulebook_eval_prog_src(rb, j, &jtext);
	    seen = (jloc.nsl_line == loc.nsl_line
		    && jloc.nsl_file == loc.nsl_file
		    && nus_name_id_equal(jtext, text));
	}
	if (seen)
	    continue;

	pin_key_check_t check = {
	    .pkc_rb = rb,
	    .pkc_file = nus_srcloc_path(pwp, &loc),
	    .pkc_line = loc.nsl_line,
	    .pkc_text = str,
	};
	check.pkc_ns = pin_rulebook_eval_prog_ns(rb, i, &check.pkc_ns_count);
	(void) xo_eval_walk(xdp, xexp->px_root, pin_compile_key_name_fn,
			    &check);
    }
}

/*
 * Keep the whole input (prb_retain_all): globals that read it are
 * built when the root element closes, and an XPath that reads outside
 * its context node's subtree and ancestors is answered from the
 * retained tree.  A root rule retains the root element and runs as
 * ops at its close; every other template then runs over the retained
 * tree.  A match="/" template becomes that rule, run as ops even if
 * it could stream.  Otherwise, including for a match="/name" template
 * (which the retained-tree dispatch finds), add one that applies
 * templates to the document node's children, as XSLT's built-in
 * template does.
 */
static int
pin_compile_retain_all (pin_rulebook_t *rb)
{
    if (!nus_rule_id_is_null(rb->prb_root_rule)
	    && nus_name_id_is_null(rb->prb_root_name)) {
	nus_rule_t *root = pin_rulebook_rule(rb, rb->prb_root_rule);
	if (root && !nus_op_id_is_null(root->nr_tree_ops)) {
	    root->nr_close_ops = root->nr_tree_ops;
	    root->nr_body = nus_body_instr_id_null_atom();
	}
	return 0;
    }

    nus_rule_id_t rid;
    nus_rule_t *prp = pin_rule_alloc(rb, &rid);
    if (prp == NULL)
	return -1;
    bzero(prp, sizeof(*prp));

    nus_op_id_t oid;
    nus_op_t *opp = pin_op_alloc(rb, &oid);
    if (opp == NULL)
	return -1;
    bzero(opp, sizeof(*opp));
    opp->nop_type = PIN_OP_APPLY;
    opp->nop_count = PIN_APPLY_CHILDREN;

    pin_compile_apply_builtin(rb);

    prp->nr_close_ops = oid;
    prp->nr_tree_ops = oid;
    rb->prb_root_rule = rid;
    rb->prb_root_name = nus_name_id_null_atom();
    return 0;
}

/*
 * Return true if the live dispatch of an element's children gives what
 * a plain apply-templates of them would, so PRF_STREAM_APPLY rules can
 * run their bodies.  The live dispatch counts no position() or last()
 * among the children, and copies text without checking text()
 * patterns.  Whole-input retention runs every template over the tree.
 * Any position() or last() in the stylesheet counts, which is more
 * than needed (one in a for-each body is harmless) but simple.
 */
static bool
pin_compile_apply_stream_ok (pin_rulebook_t *rb)
{
    if (rb->prb_retain_all || rb->prb_node_pats)
	return false;
    if (rb->prb_xexprs == NULL)
	return true;

    for (int i = 0; i < PIN_XEXPR_HASH; i++) {
	for (pin_xexpr_t *xexp = rb->prb_xexprs[i]; xexp;
		xexp = xexp->px_next) {
	    if (xexp->px_flags & (PXF_LAST | PXF_POSITION))
		return false;
	}
    }

    return true;
}

/*
 * Misc sets.  Each compiled body left a record of the misc it reads
 * (pin_misc_rec_t), with grafts for its apply-templates and
 * call-template, whose templates are all known now.  An
 * apply-templates in a mode that can read misc reads all misc below
 * its nodes; a call-template adds its callee's set at its context.
 */

/* Return true if a template applied in 'mode' may read misc */
static bool
pin_misc_mode_reads (pin_rulebook_t *rb, nus_name_id_t mode)
{
    if (pin_rulebook_mode_misc_find(rb, mode))
	return true;

    for (uint32_t i = 0; i < rb->prb_misc_rec_count; i++) {
	pin_misc_rec_t *pmrp = rb->prb_misc_recs[i];
	if (pmrp->pmr_member && pmrp->pmr_reads
		&& nus_name_id_equal(pmrp->pmr_mode, mode))
	    return true;
    }

    return false;
}

/* Return true if a match template in any mode may read misc */
static bool
pin_misc_any_mode_reads (pin_rulebook_t *rb)
{
    if (rb->prb_mode_misc_count > 0)
	return true;

    for (uint32_t i = 0; i < rb->prb_misc_rec_count; i++) {
	pin_misc_rec_t *pmrp = rb->prb_misc_recs[i];
	if (pmrp->pmr_member && pmrp->pmr_reads)
	    return true;
    }

    return false;
}

/* Return true if a template called as 'name' may read misc */
static bool
pin_misc_name_reads (pin_rulebook_t *rb, nus_name_id_t name)
{
    for (uint32_t i = 0; i < rb->prb_misc_rec_count; i++) {
	pin_misc_rec_t *pmrp = rb->prb_misc_recs[i];
	if (pmrp->pmr_named && pmrp->pmr_reads
		&& nus_name_id_equal(pmrp->pmr_name, name))
	    return true;
    }

    return false;
}

/* Return true if the templates graft 'pmgp' runs may read misc */
static bool
pin_misc_graft_reads (pin_rulebook_t *rb, const pin_misc_graft_t *pmgp)
{
    switch (pmgp->pmg_type) {
    case PIN_GRAFT_APPLY:
	return pin_misc_mode_reads(rb, pmgp->pmg_name);
    case PIN_GRAFT_ANY:
	return pin_misc_any_mode_reads(rb);
    default:
	return pin_misc_name_reads(rb, pmgp->pmg_name);
    }
}

/* Return true if record 'pmrp' reads misc, with its grafts */
static bool
pin_misc_rec_reads (pin_rulebook_t *rb, pin_misc_rec_t *pmrp)
{
    pin_keep_build_t *kbp = &pmrp->pmr_keep;

    if (kbp->pkb_failed || kbp->pkb_far || pin_misc_has(kbp, 0))
	return true;

    for (uint32_t i = 0; i < kbp->pkb_grafts_count; i++) {
	pin_misc_graft_t *pmgp = &kbp->pkb_grafts[i];
	if (pin_misc_graft_reads(rb, pmgp))
	    return true;
    }

    return false;
}

static void
pin_misc_rec_finish (pin_rulebook_t *rb, pin_misc_rec_t *pmrp);

/*
 * Add the set of every template called as 'name' to 'kbp' at 'place'.
 * A callee whose set is still being made (a cycle) reads all misc
 * there.
 */
static void
pin_misc_call_graft (pin_rulebook_t *rb, pin_keep_build_t *kbp,
		     pin_mplace_t place, nus_name_id_t name)
{
    for (uint32_t i = 0; i < rb->prb_misc_rec_count; i++) {
	pin_misc_rec_t *callee = rb->prb_misc_recs[i];
	if (!callee->pmr_named || !callee->pmr_reads
		|| !nus_name_id_equal(callee->pmr_name, name))
	    continue;

	if (place.pmp_how != PIN_MPLACE_EXACT || callee->pmr_busy) {
	    pin_misc_place_read(kbp, place);
	    continue;
	}

	pin_misc_rec_finish(rb, callee);
	if (callee->pmr_keep.pkb_failed)
	    pin_misc_set_all(kbp, place.pmp_idx);
	else
	    pin_misc_merge(kbp, place.pmp_idx, &callee->pmr_keep, 0);
	if (callee->pmr_keep.pkb_far)
	    kbp->pkb_far = true;
    }
}

/* Add record 'pmrp''s grafts to its set */
static void
pin_misc_rec_finish (pin_rulebook_t *rb, pin_misc_rec_t *pmrp)
{
    if (pmrp->pmr_done)
	return;

    pin_keep_build_t *kbp = &pmrp->pmr_keep;
    pmrp->pmr_busy = true;

    for (uint32_t i = 0; i < kbp->pkb_grafts_count; i++) {
	pin_misc_graft_t pmg = kbp->pkb_grafts[i];

	if (pmg.pmg_type != PIN_GRAFT_CALL) {
	    if (pin_misc_graft_reads(rb, &pmg))
		pin_misc_place_read(kbp, pmg.pmg_place);
	} else
	    pin_misc_call_graft(rb, kbp, pmg.pmg_place, pmg.pmg_name);
    }

    pmrp->pmr_busy = false;
    pmrp->pmr_done = true;

    /* Misc that can't be placed, or is read beside the context */
    if (kbp->pkb_failed || kbp->pkb_far || (pmrp->pmr_sib && pmrp->pmr_reads))
	rb->prb_misc_all = true;
}

/* Free the misc records and modes */
static void
pin_compile_misc_free (pin_rulebook_t *rb)
{
    for (uint32_t i = 0; i < rb->prb_misc_rec_count; i++) {
	pin_misc_rec_t *pmrp = rb->prb_misc_recs[i];
	pin_keep_build_clean(&pmrp->pmr_keep);
	xo_free(pmrp);
    }

    xo_free(rb->prb_misc_recs);
    rb->prb_misc_recs = NULL;
    rb->prb_misc_rec_count = 0;
    rb->prb_misc_rec_max = 0;
    rb->prb_stream_mrec = NULL;
}

/*
 * Give each op-path rule its misc set (nr_misc) and each streamed
 * for-each its items' (nbi_misc), once every template has compiled
 */
static void
pin_compile_misc (pin_rulebook_t *rb)
{
    /* Which records read misc, through any chain of grafts */
    for (bool changed = true; changed; ) {
	changed = false;
	for (uint32_t i = 0; i < rb->prb_misc_rec_count; i++) {
	    pin_misc_rec_t *pmrp = rb->prb_misc_recs[i];
	    if (!pmrp->pmr_reads && pin_misc_rec_reads(rb, pmrp)) {
		pmrp->pmr_reads = true;
		changed = true;
	    }
	}
    }

    bool any = rb->prb_mode_misc_count != 0;
    for (uint32_t i = 0; i < rb->prb_misc_rec_count; i++) {
	pin_misc_rec_t *pmrp = rb->prb_misc_recs[i];
	pin_misc_rec_finish(rb, pmrp);
	if (pmrp->pmr_reads)
	    any = true;
    }

    /* The whole input is kept, and templates run anywhere in it */
    if (rb->prb_retain_all && any)
	rb->prb_misc_all = true;

    /*
     * The late globals are built from the whole input, so their misc
     * reads keep it all (simplification: the input set isn't used)
     */
    if (rb->prb_late_misc && rb->prb_late_kind == PIN_GLATE_ALL)
	rb->prb_misc_all = true;

    for (uint32_t i = 0; i < rb->prb_misc_rec_count && !rb->prb_misc_all;
	    i++) {
	pin_misc_rec_t *pmrp = rb->prb_misc_recs[i];

	if (pmrp->pmr_fe) {
	    nus_body_instr_t *bip = pin_body_instr_addr(rb, pmrp->pmr_bid);
	    if (bip)
		bip->nbi_misc = pin_misc_flatten(rb, &pmrp->pmr_keep);
	}

	if (pmrp->pmr_rule && !pmrp->pmr_sib) {
	    nus_rule_t *prp = pin_rulebook_rule(rb, pmrp->pmr_rid);
	    if (prp && !nus_op_id_is_null(prp->nr_close_ops)
		    && pa_fixed_atom_of(nus_op_id_atom_of(prp->nr_close_ops))
		    == pa_fixed_atom_of(nus_op_id_atom_of(pmrp->pmr_ops)))
		prp->nr_misc = pin_misc_flatten(rb, &pmrp->pmr_keep);
	}
    }

    rb->prb_misc_any = any || rb->prb_misc_all;
    pin_compile_misc_free(rb);
}

int
pin_compile (xmlDocPtr docp, xo_filter_t *xfp, pin_rulebook_t *rb,
		  nus_action_type_t action, int16_t import_prec)
{
    if (docp == NULL || xfp == NULL || rb == NULL)
	return -1;

    /* The hook lives on this stack, so it's removed before returning */
    struct xo_xparse_data_s *eval_xdp
	= xo_filter_xparse_data(NULL, pin_rulebook_get_eval_filter(rb));
    xo_eval_reach_hook_t hook = {
	.xrh_body = pin_compile_function_reach,
	.xrh_opaque = rb,
    };
    xo_eval_reach_set_hook(eval_xdp, &hook);

    /*
     * document('') is the stylesheet, and the caller may free docp,
     * whose source may not be XML (SLAX), so keep a copy.
     */
    if (rb->prb_style_url == NULL && docp->URL) {
	rb->prb_style_url = pin_strdup((const char *) docp->URL);

        xmlDocPtr copyp = xmlCopyDoc(docp, 1);
        if (copyp && pin_rulebook_style_doc_add(rb, copyp) < 0)
            xmlFreeDoc(copyp);
    }

    rb->prb_stylesheet = 1;
    rb->prb_prec_low = import_prec;
    int count = pin_compile_walk(docp, xfp, rb, action, import_prec);
    xo_eval_reach_set_hook(eval_xdp, NULL);
    pin_compile_globals_link(rb);
    if (count < 0) {
	pin_compile_misc_free(rb);
	return -1;
    }

    if (pin_compile_build_mode_filters(rb, rb->prb_workspace, xfp) < 0) {
	pin_compile_misc_free(rb);
	return -1;
    }

    pin_compile_validate_calls(rb);
    pin_compile_validate_keys(rb);
    pin_compile_apply_self(rb);
    rb->prb_builtin = true;

    if (rb->prb_retain_all)
	pin_late_to_all(rb);
    if (rb->prb_globals_late)
	rb->prb_retain_all = true;
    if (rb->prb_retain_all && pin_compile_retain_all(rb) < 0) {
	pin_compile_misc_free(rb);
	return -1;
    }
    pin_compile_misc(rb);
    rb->prb_apply_stream = pin_compile_apply_stream_ok(rb);
    rb->prb_self_stream = !rb->prb_retain_all;

    if (rb->prb_errors)
	return -1;
    return count;
}

int
pin_for_each_mode (xmlDocPtr docp, pin_mode_fn fn, void *opaque)
{
    xmlNodePtr root = xmlDocGetRootElement(docp);
    if (!pin_is_xsl(root, NULL))
	return -1;

    struct seen_mode_s { xmlChar *mode; int count; };
    struct seen_mode_s *seen = NULL;
    int nseen = 0, seen_size = 0;
    int default_count = 0;

    for (xmlNodePtr child = root->children; child; child = child->next) {
	if (!pin_is_xsl(child, "template"))
	    continue;

	xmlChar *match = xmlGetProp(child, (const xmlChar *) "match");
	if (match == NULL)
	    continue;		/* named template, skip */
	xmlFree(match);

	xmlChar *tmode = xmlGetProp(child, (const xmlChar *) "mode");

	if (tmode == NULL || tmode[0] == '\0') {
	    if (tmode)
		xmlFree(tmode);
	    default_count++;
	    continue;
	}

	int found = FALSE;
	for (int i = 0; i < nseen; i++) {
	    if (strcmp((const char *) seen[i].mode, (const char *) tmode) == 0) {
		seen[i].count++;
		found = TRUE;
		break;
	    }
	}

	if (!found) {
	    if (nseen >= seen_size) {
		int newsize = seen_size ? seen_size * 2 : 4;
		struct seen_mode_s *ns = xo_realloc(seen,
					 newsize * sizeof(*seen));
		if (ns == NULL) {
		    xmlFree(tmode);
		    continue;
		}
		seen = ns;
		seen_size = newsize;
	    }
	    seen[nseen].mode = tmode;   /* retained for dedup; freed below */
	    seen[nseen].count = 1;
	    nseen++;
	} else {
	    xmlFree(tmode);
	}
    }

    int total = (default_count > 0 ? 1 : 0) + nseen;

    if (fn) {
	if (default_count > 0)
	    fn(opaque, NULL, default_count);
	for (int i = 0; i < nseen; i++)
	    fn(opaque, (const char *) seen[i].mode, seen[i].count);
    }

    for (int i = 0; i < nseen; i++)
	xmlFree(seen[i].mode);
    xo_free(seen);

    return total;
}
