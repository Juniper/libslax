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
 * For each one, allocates a pin_rule_t in the provided rulebook (with
 * pr_mode set to the template's mode= as a namepool atom) and registers
 * the match pattern with the filter via pin_filter_add_with_action.
 * All modes are compiled in one pass; the parser's execution context
 * selects which rules fire at runtime based on the current mode.
 *
 * What is NOT handled here (deferred to later items):
 *   - variables and parameters (item 14)
 *   - template body expression language (item 17)
 *   - apply-templates body / frame stack (item 16)
 *
 * named templates / call-template (item 15) are handled by both compilers:
 * pin_compile_template()'s named branch, xsl:call-template/xsl:with-param
 * handling in pin_compile_ops_r() (op-dispatch), and the BIA_WITH_PARAM/
 * BIA_CALL branch in pin_compile_body_r() (body-FSM; for-each sub-bodies
 * only -- see build/plans/call-template-real.rst).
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

#include <libpin/pin_common.h>
#include <libpin/pin_workspace.h>
#include <libpin/pin_rules.h>
#include <libpin/pin_filter.h>
#include <libpin/pin_compile.h>
#include <libpin/pin_output.h>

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

/*
 * Return non-zero if nodep is the element "name" in the SLAX
 * namespace, which is how SLAX statements with no XSLT equivalent
 * (mvar append and set) reach us.
 */
static int
pin_is_slax (xmlNodePtr nodep, const char *name)
{
    if (nodep == NULL || nodep->type != XML_ELEMENT_NODE)
	return 0;

    return nodep->ns && nodep->ns->href
	&& strcmp((const char *) nodep->name, name) == 0
	&& strcmp((const char *) nodep->ns->href, PIN_SLAX_URI) == 0;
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
    va_list vap;
    va_start(vap, fmt);
    psu_errorv(fn, line, fmt, vap);
    va_end(vap);
    if (rb && rb->prb_workspace)
        rb->prb_workspace->pw_errors += 1;
}

static void PSU_PRINTFLIKE(2, 3)
pin_warn (xmlNodePtr nodep, const char *fmt, ...)
{
    const char *fn = (nodep && nodep->doc && nodep->doc->URL)
        ? (const char *) nodep->doc->URL : NULL;
    int line = nodep ? (int) xmlGetLineNo(nodep) : 0;
    va_list vap;
    va_start(vap, fmt);
    psu_warningv(fn, line, fmt, vap);
    va_end(vap);
}

/*
 * Allocate one body instruction, chain it onto the linked list via *nextp,
 * and advance *nextp to point at the new instruction's bi_next field.
 * Returns a pointer to the new (zeroed) instruction, or NULL on failure.
 */
static pin_body_instr_t *
pin_body_instr_new (pin_rulebook_t *rb, pin_body_instr_id_t **nextp,
		      pin_body_instr_id_t *bidp)
{
    pin_body_instr_id_t bid;
    pin_body_instr_t *bip = pin_body_instr_alloc(rb, &bid);
    if (bip == NULL)
	return NULL;
    bzero(bip, sizeof(*bip));
    **nextp = bid;
    *nextp = &bip->bi_next;
    if (bidp)
	*bidp = bid;
    return bip;
}

/*
 * Try to parse test as a position()-based comparison.
 * Recognises: position() OP N  where OP is <, <=, =, !=, >, >= and N >= 0,
 * as the whole test.
 * Returns 1 and fills op_out/n_out on success; 0 on no match.
 */
static int
pin_parse_position_test (const char *test, uint32_t *op_out, uint32_t *n_out)
{
    while (isspace((unsigned char) *test))
	test += 1;

    if (strncmp(test, "position()", 10) != 0)
	return 0;
    test += 10;

    while (isspace((unsigned char) *test))
	test += 1;

    uint32_t op;
    if (test[0] == '<' && test[1] == '=') {
	op = PCMP_LE;
	test += 2;
    } else if (test[0] == '>' && test[1] == '=') {
	op = PCMP_GE;
	test += 2;
    } else if (test[0] == '!' && test[1] == '=') {
	op = PCMP_NE;
	test += 2;
    } else if (test[0] == '<') {
	op = PCMP_LT;
	test += 1;
    } else if (test[0] == '>') {
	op = PCMP_GT;
	test += 1;
    } else if (test[0] == '=') {
	op = PCMP_EQ;
	test += 1;
    } else
	return 0;

    while (isspace((unsigned char) *test))
	test += 1;

    if (!isdigit((unsigned char) *test))
	return 0;

    char *endp = NULL;
    unsigned long n = strtoul(test, &endp, 10);
    if (endp == test)
	return 0;

    while (isspace((unsigned char) *endp))
	endp += 1;
    if (*endp != '\0')
	return 0;			/* more follows, as in "... and x" */

    *op_out = op;
    *n_out = (uint32_t) n;
    return 1;
}

/*
 * Compile one xsl:sort key as "string(expr)", so the program gives the
 * key's string value: the first node of a node-set, "true" or "false"
 * for a boolean.  A number key is number() of that string, done when
 * the key is used.  The key runs with each item as its context node,
 * so its reach is measured from the item.  Returns the program's index
 * + 1, or 0 (after reporting, when report is set) if it can't be used.
 */
static uint32_t
pin_compile_sort_key (pin_rulebook_t *rb, xmlNodePtr sp, const char *expr,
		      const pin_ns_map_t *ns, uint32_t ns_count,
		      xo_eval_reach_t *reachp, bool report)
{
    xo_filter_t *xfp = pin_rulebook_get_eval_filter(rb);
    if (xfp == NULL)
	return 0;

    size_t len = strlen(expr) + sizeof("string()");
    char wrapped[len];
    snprintf(wrapped, len, "string(%s)", expr);

    ssize_t root = xo_filter_parse_expr(NULL, xfp, wrapped);
    if (root < 0) {
	if (report)
	    pin_error(rb, sp, "xsl:sort: unable to parse select \"%s\"",
		      expr);
	return 0;
    }

    struct xo_xparse_data_s *xdp = xo_filter_xparse_data(NULL, xfp);
    const char *why = NULL;
    xo_eval_reach_t reach = xo_eval_reach(xdp, root, TRUE, &why, NULL, NULL);
    if (reach & XO_REACH_OTHER) {
	/* A trial compile gives up; the real one buffers the input */
	if (!report)
	    return 0;
	pin_warn(sp, "xsl:sort: select \"%s\" reaches outside the item's "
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

    return idx + 1;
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
		       const pin_ns_map_t *ns, uint32_t ns_count,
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
	if (!rb->prb_sort_lang_warned
		&& xmlHasProp(sp, (const xmlChar *) "lang")) {
	    pin_warn(sp, "xsl:sort: lang is ignored; text keys sort as bytes");
	    rb->prb_sort_lang_warned = true;
	}

	const char *kstr = kexpr ? (const char *) kexpr : ".";
	uint32_t prog = pin_compile_sort_key(rb, sp, kstr, ns, ns_count,
					     reachp, report);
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
 * Compile an xsl:if or xsl:when test in a for-each body as a full XPath
 * program.  The body runs against a retained item, so the test can read
 * its children, which the test's xo_filter (name and attributes only)
 * can't.  Returns the program's index + 1, or 0 if the test doesn't
 * compile, leaving the filter to decide.
 */
static uint32_t
pin_compile_body_test (pin_rulebook_t *rb, const char *test)
{
    xo_filter_t *xfp = pin_rulebook_get_eval_filter(rb);
    if (xfp == NULL)
	return 0;

    ssize_t root = xo_filter_parse_expr(NULL, xfp, test);
    if (root < 0)
	return 0;

    struct xo_xparse_data_s *xdp = xo_filter_xparse_data(NULL, xfp);
    xo_filter_data_t *dp = xo_filter_get_data_ptr(xfp);
    xo_filter_data_ops_t *ops = xo_filter_get_data_ops(xfp);
    pin_filter_set_compile_ns(xfp, NULL, 0);
    pin_filter_clear_compile_error();
    xo_eval_prog_t *prog = xo_eval_compile(xdp, root, dp, ops);
    if (prog == NULL)
	return 0;

    uint32_t idx = pin_rulebook_eval_prog_add(rb, prog, NULL, 0);
    if (idx == UINT32_MAX) {
	xo_eval_prog_destroy(prog);
	return 0;
    }

    return idx + 1;
}

/*
 * If sel's last step ends in one predicate, as in "a/b[c > 1]", compile
 * the predicate with pin_compile_body_test(), cut it from sel, and return
 * the program's index + 1.  A plain number ("b[2]") is left in sel for
 * pin_body_collect_path(), and 0 is returned.  Any other predicate whose
 * value is a number ("b[last()]", "b[last() - 1]") means "position() =",
 * which we know only by its text: it starts with a digit, "(" or
 * "last()" and has no comparison.
 */
static uint32_t
pin_compile_select_pred (pin_rulebook_t *rb, char *sel)
{
    size_t len = strlen(sel);
    if (len < 3 || sel[len - 1] != ']')
	return 0;

    char *open = strchr(sel, '[');
    if (open == NULL || open == sel || strchr(open, '/') != NULL
	    || strchr(open + 1, '[') != NULL)
	return 0;

    char *pred = open + 1;
    sel[len - 1] = '\0';

    const char *cp = pred;
    while (isdigit((unsigned char) *cp))
	cp += 1;

    uint32_t idx = 0;
    if (cp == pred || *cp != '\0') {
	bool numeric = (isdigit((unsigned char) *pred) || *pred == '('
			|| strncmp(pred, "last()", 6) == 0)
	    && strpbrk(pred, "=<>") == NULL && strstr(pred, " and ") == NULL
	    && strstr(pred, " or ") == NULL;

	if (numeric) {
	    size_t plen = strlen(pred) + sizeof("position() = ()");
	    char buf[plen];
	    snprintf(buf, plen, "position() = (%s)", pred);
	    idx = pin_compile_body_test(rb, buf);
	} else {
	    idx = pin_compile_body_test(rb, pred);
	}
    }

    if (idx != 0)
	*open = '\0';
    else
	sel[len - 1] = ']';

    return idx;
}

/*
 * Append name="value" to the attribute string in xbp, as
 * pin_insert_open() parses it.  The value is escaped (see
 * pin_output_escape_char); pin_insert_open() decodes it.
 */
static void
pin_compile_append_attrib (xo_buffer_t *xbp, const char *name,
			   const char *value)
{
    if (!xo_buf_is_empty(xbp))
	xo_buf_append(xbp, " ", 1);
    xo_buf_append_str(xbp, name);
    xo_buf_append(xbp, "=\"", 2);

    const char *run = value;
    const char *cp;

    for (cp = value; *cp; cp++) {
	const char *esc = pin_output_escape_char((unsigned char) *cp, 1);
	if (esc == NULL)
	    continue;

	xo_buf_append(xbp, run, cp - run);
	xo_buf_append_str(xbp, esc);
	run = cp + 1;
    }
    xo_buf_append(xbp, run, cp - run);

    xo_buf_append(xbp, "\"", 1);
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
 * Add "ns" to the declarations in "xbp" unless its prefix is already
 * among the "count" in "seen".  Returns the new count.
 */
static unsigned
pin_compile_lre_ns_add (xo_buffer_t *xbp, xmlNsPtr *seen, unsigned count,
			xmlNsPtr ns)
{
    if (ns == NULL || ns->href == NULL)
	return count;

    for (unsigned i = 0; i < count; i++)
	if (xmlStrEqual(seen[i]->prefix, ns->prefix))
	    return count;

    char name[256];
    if (ns->prefix == NULL)
	snprintf(name, sizeof(name), "xmlns");
    else if (snprintf(name, sizeof(name), "xmlns:%s", ns->prefix)
	     >= (int) sizeof(name))
	return count;

    pin_compile_append_attrib(xbp, name, (const char *) ns->href);

    if (count < PIN_LRE_NS_MAX)
	seen[count++] = ns;

    return count;
}

/*
 * Add to "xbp" the namespace declarations that the literal result
 * element "node" puts on its copy, as xsltproc does: its own, then for
 * one directly in an xsl:template, those in scope there, each less the
 * excluded ones (pin_ns_excluded); then any its name or its
 * attributes' names use, which can't be left out.  The output drops
 * one already in scope there.
 */
static void
pin_compile_lre_ns (xmlNodePtr node, xo_buffer_t *xbp)
{
    xmlNsPtr seen[PIN_LRE_NS_MAX];
    unsigned count = 0;

    for (xmlNsPtr ns = node->nsDef; ns; ns = ns->next)
	if (!pin_ns_excluded(node, ns, false))
	    count = pin_compile_lre_ns_add(xbp, seen, count, ns);

    if (pin_is_xsl(node->parent, "template")) {
	xmlNsPtr *list = xmlGetNsList(node->doc, node->parent);
	for (unsigned i = 0; list && list[i]; i++)
	    if (!pin_ns_excluded(node, list[i], true))
		count = pin_compile_lre_ns_add(xbp, seen, count, list[i]);
	xmlFree(list);
    }

    count = pin_compile_lre_ns_add(xbp, seen, count, node->ns);
    for (xmlAttrPtr ap = node->properties; ap; ap = ap->next)
	if (ap->ns && ap->ns->prefix && !pin_is_xsl_attrib(ap))
	    count = pin_compile_lre_ns_add(xbp, seen, count, ap->ns);
}

/*
 * Return the name of "ap", a literal result element's attribute, as
 * written: "prefix:local" for one in a namespace.  Returns an atom.
 */
static pin_name_id_t
pin_compile_attrib_name (pin_workspace_t *pwp, xmlAttrPtr ap)
{
    const char *name = (const char *) ap->name;
    char qname[512];

    if (ap->ns && ap->ns->prefix
	    && snprintf(qname, sizeof(qname), "%s:%s", ap->ns->prefix, name)
	    < (int) sizeof(qname))
	name = qname;

    return pin_namepool_atom(pwp, name, TRUE);
}

/*
 * Return the prefix of a literal result element "node", as an atom,
 * or the null atom for none.
 */
static pin_name_id_t
pin_compile_lre_prefix (pin_workspace_t *pwp, xmlNodePtr node)
{
    if (node->ns == NULL || node->ns->prefix == NULL)
	return pin_name_id_null_atom();

    return pin_namepool_atom(pwp, (const char *) node->ns->prefix, TRUE);
}

/*
 * Compile the children of body_node into a linked list of body instructions.
 * *nextp is a pointer-to-pointer cursor that always points at the id field
 * where the next instruction's id should be written; recursive calls share
 * the same cursor so instructions are appended in source order.
 */
static void
pin_compile_body_r (xmlNodePtr body_node, pin_rulebook_t *rb,
		      pin_body_instr_id_t **nextp, int in_foreach)
{
    for (xmlNodePtr child = body_node->children; child; child = child->next) {
	if (child->type == XML_TEXT_NODE) {
	    /* Skip whitespace-only text (XSLT template formatting, not output) */
	    if (child->content && child->content[0] && !xmlIsBlankNode(child)) {
		pin_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
		if (bip == NULL)
		    return;
		bip->bi_type = BIA_EMIT_TEXT;
		bip->bi_text = pin_namepool_atom(rb->prb_workspace,
						 (const char *) child->content, TRUE);
	    }
	    continue;
	}
	if (child->type != XML_ELEMENT_NODE)
	    continue;

	/* pin has no trace file, so slax:trace does nothing */
	if (pin_is_slax(child, "trace"))
	    continue;

	/* xsl:copy-of -> BIA_COPY (streaming copy of matched input element) */
	if (pin_is_xsl(child, "copy-of")) {
	    pin_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
	    if (bip == NULL)
		return;
	    bip->bi_type = BIA_COPY;
	    continue;
	}

	/* xsl:value-of -> BIA_VALUE_OF (emit text content or attribute value) */
	if (pin_is_xsl(child, "value-of")) {
	    xmlChar *sel = xmlGetProp(child, (const xmlChar *) "select");
	    const char *sstr = sel ? (const char *) sel : NULL;
	    if (sstr == NULL || sstr[0] == '\0' || strcmp(sstr, ".") == 0) {
		/* select="." -- pause and collect text children */
		pin_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
		if (bip != NULL)
		    bip->bi_type = BIA_VALUE_OF;
	    } else if (sstr[0] == '@' && sstr[1] != '\0'
		       && strpbrk(sstr + 1, "/@[]()*:") == NULL) {
		/* select="@attr" -- emit attribute value synchronously */
		pin_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
		if (bip != NULL) {
		    bip->bi_type = BIA_VALUE_OF;
		    bip->bi_select = pin_namepool_atom(rb->prb_workspace,
						       sstr + 1, TRUE);
		}
	    } else if (sstr[0] == '\'' || sstr[0] == '"') {
		/* select="'literal'" or select='"literal"' -- static text */
		char q = sstr[0];
		size_t slen = strlen(sstr);
		if (slen >= 2 && sel[slen - 1] == q) {
		    sel[slen - 1] = '\0'; /* strip trailing quote in-place; sel freed below */
		    pin_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
		    if (bip != NULL) {
			bip->bi_type = BIA_EMIT_TEXT;
			bip->bi_text = pin_namepool_atom(rb->prb_workspace, sstr + 1, TRUE);
		    }
		}
	    } else {
		/* General path or expression: evaluate against context node */
		pin_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
		if (bip != NULL) {
		    bip->bi_type = BIA_VALUE_OF;
		    bip->bi_text = pin_namepool_atom(rb->prb_workspace, sstr, TRUE);
		}
	    }
	    if (sel)
		xmlFree(sel);
	    continue;
	}

	/*
	 * xsl:if -> BIA_IF + BIA_JUMP join point.
	 *
	 * Compiled layout in the instruction list:
	 *   [BIA_IF] bi_next->[true-body...] bi_else->[BIA_JUMP]
	 *   [true-body instructions, last bi_next->BIA_JUMP]
	 *   [BIA_JUMP] bi_next->[first after-if instruction]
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

	    pin_body_instr_id_t bid_if;
	    pin_body_instr_t *bip_if;

	    uint32_t pcmp_op = 0, pcmp_n = 0;
	    if (pin_parse_position_test((const char *) test, &pcmp_op, &pcmp_n)) {
		/* position()-based test: emit BIA_IF_POSITION */
		xmlFree(test);
		bip_if = pin_body_instr_new(rb, nextp, &bid_if);
		if (bip_if == NULL)
		    return;
		bip_if->bi_type = BIA_IF_POSITION;
		bip_if->bi_tag = pin_name_id(pcmp_op); /* operator in tag atom */
		bip_if->bi_filter_idx = pcmp_n;         /* comparison value N */
	    } else {
		/*
		 * General test: build a standalone xo_filter.  The pattern
		 * is `*[condition]` -- wildcard so the filter fires regardless
		 * of which element name fires the rule.
		 */
		char xpath_buf[1024];
		snprintf(xpath_buf, sizeof(xpath_buf),
			 "*[%s]", (const char *) test);
		uint32_t eval_idx = in_foreach
		    ? pin_compile_body_test(rb, (const char *) test) : 0;
		xmlFree(test);

		uint32_t fidx = 0;
		if (eval_idx == 0) {
		    xo_filter_t *cond_filter = xo_filter_create_standalone();
		    if (cond_filter == NULL)
			return;
		    if (xo_filter_walk_add(NULL, cond_filter, xpath_buf) < 0) {
			xo_filter_destroy_standalone(cond_filter);
			return;
		    }
		    fidx = pin_rulebook_if_filter_add(rb, cond_filter);
		    if (fidx == UINT32_MAX) {
			xo_filter_destroy_standalone(cond_filter);
			return;
		    }
		}
		bip_if = pin_body_instr_new(rb, nextp, &bid_if);
		if (bip_if == NULL)
		    return;
		bip_if->bi_type = BIA_IF;
		bip_if->bi_filter_idx = fidx;
		bip_if->bi_eval_idx = eval_idx;
	    }

	    /* Compile the true-body; bi_next of bip_if is filled in here */
	    pin_compile_body_r(child, rb, nextp, in_foreach);

	    /* Create BIA_JUMP join point after the true-body */
	    pin_body_instr_id_t bid_jump;
	    pin_body_instr_t *bip_jump =
		pin_body_instr_new(rb, nextp, &bid_jump);
	    if (bip_jump == NULL)
		return;
	    bip_jump->bi_type = BIA_JUMP;

	    /* Wire the false branch: BIA_IF.bi_else -> BIA_JUMP */
	    bip_if->bi_else = bid_jump;
	    continue;
	}

	/* xsl:apply-templates -> BIA_APPLY (dispatch children through rules) */
	if (pin_is_xsl(child, "apply-templates")) {
	    pin_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
	    if (bip == NULL)
		return;
	    bip->bi_type = BIA_APPLY;
	    xmlChar *sel = xmlGetProp(child, (const xmlChar *) "select");
	    if (sel) {
		bip->bi_select = pin_namepool_atom(rb->prb_workspace,
						   (const char *) sel, TRUE);
		xmlFree(sel);
	    }
	    xmlChar *mode = xmlGetProp(child, (const xmlChar *) "mode");
	    if (mode) {
		bip->bi_mode = pin_namepool_atom(rb->prb_workspace,
						 (const char *) mode, TRUE);
		xmlFree(mode);
	    }
	    continue;
	}

	/*
	 * xsl:choose -> chain of BIA_IF (one per xsl:when) + optional
	 * BIA_JUMP else-entry + BIA_JUMP join point.
	 *
	 * Each xsl:when produces:
	 *   BIA_IF(cond) -> when_body -> BIA_GOTO(->join)
	 * The last BIA_IF's bi_else points to the else-entry BIA_JUMP (if
	 * there is an xsl:otherwise) or directly to the join BIA_JUMP.
	 * All BIA_GOTOs are backpatched with bid_join once it is known.
	 */
	if (pin_is_xsl(child, "choose")) {
	    pin_body_instr_id_t *bid_gotos = NULL;
	    int n_gotos = 0, gotos_size = 0;
	    pin_body_instr_id_t bid_last_if = pin_body_instr_id_null_atom();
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
		size_t tlen = strlen((const char *) test);
		char *xpath_buf = xo_realloc(NULL, tlen + 4); /* "*[" + test + "]" + NUL */
		if (xpath_buf == NULL) {
		    xmlFree(test);
		    return;
		}
		snprintf(xpath_buf, tlen + 4, "*[%s]", (const char *) test);
		uint32_t eval_idx = in_foreach
		    ? pin_compile_body_test(rb, (const char *) test) : 0;
		xmlFree(test);

		uint32_t fidx = 0;
		if (eval_idx == 0) {
		    xo_filter_t *cond_filter = xo_filter_create_standalone();
		    if (cond_filter == NULL) {
			xo_free(xpath_buf);
			return;
		    }
		    if (xo_filter_walk_add(NULL, cond_filter, xpath_buf) < 0) {
			xo_filter_destroy_standalone(cond_filter);
			xo_free(xpath_buf);
			return;
		    }
		    fidx = pin_rulebook_if_filter_add(rb, cond_filter);
		    if (fidx == UINT32_MAX) {
			xo_filter_destroy_standalone(cond_filter);
			xo_free(xpath_buf);
			return;
		    }
		}
		xo_free(xpath_buf);

		pin_body_instr_id_t bid_if;
		pin_body_instr_t *bip_if =
		    pin_body_instr_new(rb, nextp, &bid_if);
		if (bip_if == NULL)
		    return;
		bip_if->bi_type = BIA_IF;
		bip_if->bi_filter_idx = fidx;
		bip_if->bi_eval_idx = eval_idx;

		/* Backpatch previous BIA_IF's bi_else to chain to this one */
		if (!pin_body_instr_id_is_null(bid_last_if)) {
		    pin_body_instr_t *prev_if =
			pin_body_instr_addr(rb, bid_last_if);
		    if (prev_if)
			prev_if->bi_else = bid_if;
		}
		bid_last_if = bid_if;

		pin_compile_body_r(wc, rb, nextp, in_foreach);

		if (n_gotos >= gotos_size) {
		    int newsize = gotos_size ? gotos_size * 2 : 4;
		    pin_body_instr_id_t *ng = xo_realloc(bid_gotos,
					     newsize * sizeof(*bid_gotos));
		    if (ng == NULL) {
			xo_free(bid_gotos);
			return;
		    }
		    bid_gotos = ng;
		    gotos_size = newsize;
		}
		pin_body_instr_id_t bid_goto;
		pin_body_instr_t *bip_goto =
		    pin_body_instr_new(rb, nextp, &bid_goto);
		if (bip_goto == NULL) {
		    xo_free(bid_gotos);
		    return;
		}
		bip_goto->bi_type = BIA_GOTO;
		bid_gotos[n_gotos++] = bid_goto;
	    }

	    if (otherwise_node != NULL) {
		pin_body_instr_id_t bid_oth;
		pin_body_instr_t *bip_oth =
		    pin_body_instr_new(rb, nextp, &bid_oth);
		if (bip_oth == NULL)
		    return;
		bip_oth->bi_type = BIA_JUMP;
		if (!pin_body_instr_id_is_null(bid_last_if)) {
		    pin_body_instr_t *last_if =
			pin_body_instr_addr(rb, bid_last_if);
		    if (last_if)
			last_if->bi_else = bid_oth;
		}
		pin_compile_body_r(otherwise_node, rb, nextp, in_foreach);
	    }

	    pin_body_instr_id_t bid_join;
	    pin_body_instr_t *bip_join =
		pin_body_instr_new(rb, nextp, &bid_join);
	    if (bip_join == NULL) {
		xo_free(bid_gotos);
		return;
	    }
	    bip_join->bi_type = BIA_JUMP;

	    if (otherwise_node == NULL && !pin_body_instr_id_is_null(bid_last_if)) {
		pin_body_instr_t *last_if =
		    pin_body_instr_addr(rb, bid_last_if);
		if (last_if)
		    last_if->bi_else = bid_join;
	    }
	    for (int i = 0; i < n_gotos; i++) {
		pin_body_instr_t *bip_g = pin_body_instr_addr(rb, bid_gotos[i]);
		if (bip_g)
		    bip_g->bi_else = bid_join;
	    }
	    xo_free(bid_gotos);
	    continue;
	}

	/* xsl:sort is processed by the enclosing xsl:for-each compiler;
	 * silently skip it here when encountered during body compilation. */
	if (pin_is_xsl(child, "sort")) {
	    continue;
	}

	/* xsl:variable -> BIA_VARIABLE */
	if (pin_is_xsl(child, "variable")) {
	    xmlChar *vname = xmlGetProp(child, (const xmlChar *) "name");
	    if (vname == NULL || vname[0] == '\0') {
		pin_error(rb, child, "xsl:variable: missing or empty name attribute");
		if (vname)
		    xmlFree(vname);
		continue;
	    }
	    xmlChar *vsel = xmlGetProp(child, (const xmlChar *) "select");
	    pin_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
	    if (bip) {
		bip->bi_type = BIA_VARIABLE;
		bip->bi_tag = pin_namepool_atom(rb->prb_workspace,
					        (const char *) vname, TRUE);
		if (vsel && vsel[0] != '\0')
		    bip->bi_select = pin_namepool_atom(rb->prb_workspace,
						       (const char *) vsel, TRUE);
	    }
	    xmlFree(vname);
	    if (vsel)
		xmlFree(vsel);
	    continue;
	}

	/*
	 * xsl:for-each -> BIA_FOR_EACH.
	 *
	 * bi_select = select path (may be absolute "/a/b" or relative "a/b")
	 * bi_text   = multi-key sort spec (see pin_compile_sort_spec())
	 * bi_else   = head of the for-each body sub-list (compiled separately)
	 * bi_next   = first instruction after the for-each
	 */
	if (pin_is_xsl(child, "for-each")) {
	    xmlChar *fsel = xmlGetProp(child, (const xmlChar *) "select");
	    if (fsel == NULL || fsel[0] == '\0') {
		pin_error(rb, child, "xsl:for-each: missing or empty select attribute");
		if (fsel)
		    xmlFree(fsel);
		continue;
	    }

	    /* Build multi-key sort spec from xsl:sort children */
	    xo_buffer_t sortbuf;
	    xo_buf_init(&sortbuf);
	    pin_compile_sort_spec(rb, child, &sortbuf, true, NULL, 0, NULL);

	    pin_body_instr_id_t bid_fe;
	    pin_body_instr_t *bip_fe = pin_body_instr_new(rb, nextp, &bid_fe);
	    if (bip_fe == NULL) {
		xmlFree(fsel);
		xo_buf_cleanup(&sortbuf);
		return;
	    }
	    bip_fe->bi_type = BIA_FOR_EACH;
	    bip_fe->bi_select = pin_namepool_atom(rb->prb_workspace,
						   (const char *) fsel, TRUE);

	    /*
	     * A predicate on the last step becomes a test that each
	     * collected item must pass, leaving a plain path to collect.
	     */
	    if (child != rb->prb_stream_fe) {
		uint32_t pred_idx = pin_compile_select_pred(rb, (char *) fsel);
		if (pred_idx != 0) {
		    bip_fe->bi_select = pin_namepool_atom(rb->prb_workspace,
							   (const char *) fsel,
							   TRUE);
		    bip_fe->bi_eval_idx = pred_idx;
		}
	    }

	    /*
	     * The template's one reader, streaming as items arrive: its
	     * body runs as ops (compiled by the caller), so there's no
	     * BIA_ sub-list to build.
	     */
	    if (child == rb->prb_stream_fe) {
		bip_fe->bi_filter_idx
		    = pa_fixed_atom_of(pin_op_id_atom_of(rb->prb_stream_ops));
		bip_fe->bi_eval_idx = rb->prb_stream_keep;
		xo_buf_cleanup(&sortbuf);
		xmlFree(fsel);
		continue;
	    }
	    if (!xo_buf_is_empty(&sortbuf)) {
		xo_buf_force_nul(&sortbuf);
		bip_fe->bi_text = pin_namepool_atom(rb->prb_workspace,
						     xo_buf_data(&sortbuf, 0), TRUE);
	    }
	    xo_buf_cleanup(&sortbuf);
	    xmlFree(fsel);

	    /* Compile for-each body as an independent sub-list via bi_else */
	    pin_body_instr_id_t body_head = pin_body_instr_id_null_atom();
	    pin_body_instr_id_t *body_nextp = &body_head;
	    pin_compile_body_r(child, rb, &body_nextp, 1);
	    bip_fe->bi_else = body_head;
	    continue;
	}

	/* xsl:element -> BIA_ELEMENT_OPEN + children + BIA_ELEMENT_CLOSE */
	if (pin_is_xsl(child, "element")) {
	    xmlChar *ename = xmlGetProp(child, (const xmlChar *) "name");
	    if (ename == NULL) {
		pin_warn(child, "xsl:element: missing name attribute");
		continue;
	    }
	    pin_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
	    if (bip == NULL) {
		xmlFree(ename);
		return;
	    }
	    bip->bi_type = BIA_ELEMENT_OPEN;
	    bip->bi_select = pin_namepool_atom(rb->prb_workspace,
					      (const char *) ename, TRUE);
	    xmlFree(ename);
	    pin_compile_body_r(child, rb, nextp, in_foreach);
	    pin_body_instr_t *cbip = pin_body_instr_new(rb, nextp, NULL);
	    if (cbip == NULL)
		return;
	    cbip->bi_type = BIA_ELEMENT_CLOSE;
	    continue;
	}

	/* xsl:attribute -> BIA_ATTRIB: bi_tag=name, bi_text=value-AVT */
	if (pin_is_xsl(child, "attribute")) {
	    xmlChar *aname = xmlGetProp(child, (const xmlChar *) "name");
	    if (aname == NULL) {
		pin_warn(child, "xsl:attribute: missing name attribute");
		continue;
	    }
	    /* Build value AVT from child nodes */
	    xo_buffer_t vbuf;
	    xo_buf_init(&vbuf);
	    for (xmlNodePtr vc = child->children; vc; vc = vc->next) {
		if (vc->type == XML_TEXT_NODE && vc->content && vc->content[0]) {
		    xo_buf_append_str(&vbuf, (const char *) vc->content);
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
	    pin_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
	    if (bip == NULL) {
		xmlFree(aname);
		xo_buf_cleanup(&vbuf);
		return;
	    }
	    bip->bi_type = BIA_ATTRIB;
	    bip->bi_tag = pin_namepool_atom(rb->prb_workspace,
					   (const char *) aname, TRUE);
	    if (!xo_buf_is_empty(&vbuf)) {
		xo_buf_force_nul(&vbuf);
		bip->bi_text = pin_namepool_atom(rb->prb_workspace,
						 xo_buf_data(&vbuf, 0), TRUE);
	    }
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
		pin_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
		if (bip != NULL) {
		    bip->bi_type = BIA_EMIT_TEXT;
		    bip->bi_text = pin_namepool_atom(rb->prb_workspace,
						     xo_buf_data(&tbuf, 0), TRUE);
		}
	    }
	    xo_buf_cleanup(&tbuf);
	    continue;
	}

	/* xsl:copy -> BIA_COPY_OPEN + children + BIA_ELEMENT_CLOSE */
	if (pin_is_xsl(child, "copy")) {
	    pin_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
	    if (bip == NULL)
		continue;
	    bip->bi_type = BIA_COPY_OPEN;
	    pin_compile_body_r(child, rb, nextp, in_foreach);
	    pin_body_instr_t *cbip = pin_body_instr_new(rb, nextp, NULL);
	    if (cbip == NULL)
		continue;
	    cbip->bi_type = BIA_ELEMENT_CLOSE;
	    continue;
	}

	/* xsl:message -> BIA_MESSAGE_OPEN + children + BIA_MESSAGE_CLOSE */
	if (pin_is_xsl(child, "message")) {
	    xmlChar *term = xmlGetProp(child, (const xmlChar *) "terminate");
	    pin_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
	    if (bip != NULL)
		bip->bi_type = BIA_MESSAGE_OPEN;
	    pin_compile_body_r(child, rb, nextp, in_foreach);
	    pin_body_instr_t *cbip = pin_body_instr_new(rb, nextp, NULL);
	    if (cbip != NULL) {
		cbip->bi_type = BIA_MESSAGE_CLOSE;
		if (term && xmlStrcmp(term, (const xmlChar *) "yes") == 0)
		    cbip->bi_tag = pin_namepool_atom(rb->prb_workspace, "yes", TRUE);
	    }
	    if (term)
		xmlFree(term);
	    continue;
	}

	/* xsl:comment -> BIA_COMMENT_OPEN + children + BIA_COMMENT_CLOSE */
	if (pin_is_xsl(child, "comment")) {
	    pin_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
	    if (bip != NULL)
		bip->bi_type = BIA_COMMENT_OPEN;
	    pin_compile_body_r(child, rb, nextp, in_foreach);
	    pin_body_instr_t *cbip = pin_body_instr_new(rb, nextp, NULL);
	    if (cbip != NULL)
		cbip->bi_type = BIA_COMMENT_CLOSE;
	    continue;
	}

	/* xsl:processing-instruction -> BIA_PI_OPEN + children + BIA_PI_CLOSE */
	if (pin_is_xsl(child, "processing-instruction")) {
	    xmlChar *piname = xmlGetProp(child, (const xmlChar *) "name");
	    pin_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
	    if (bip != NULL) {
		bip->bi_type = BIA_PI_OPEN;
		if (piname && piname[0])
		    bip->bi_tag = pin_namepool_atom(rb->prb_workspace,
						    (const char *) piname, TRUE);
	    }
	    if (piname)
		xmlFree(piname);
	    pin_compile_body_r(child, rb, nextp, in_foreach);
	    pin_body_instr_t *cbip = pin_body_instr_new(rb, nextp, NULL);
	    if (cbip != NULL)
		cbip->bi_type = BIA_PI_CLOSE;
	    continue;
	}

	/* xsl:number -> BIA_NUMBER */
	if (pin_is_xsl(child, "number")) {
	    xmlChar *val = xmlGetProp(child, (const xmlChar *) "value");
	    xmlChar *fmt = xmlGetProp(child, (const xmlChar *) "format");
	    if (val && val[0]) {
		pin_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
		if (bip != NULL) {
		    bip->bi_type = BIA_NUMBER;
		    bip->bi_select = pin_namepool_atom(rb->prb_workspace,
						       (const char *) val, TRUE);
		    if (fmt && fmt[0])
			bip->bi_text = pin_namepool_atom(rb->prb_workspace,
							 (const char *) fmt, TRUE);
		}
	    }
	    if (val)
		xmlFree(val);
	    if (fmt)
		xmlFree(fmt);
	    continue;
	}

	/*
	 * xsl:call-template name="x" -- possibly with xsl:with-param children.
	 * Compile each with-param as BIA_WITH_PARAM(name, raw value-expr text),
	 * then BIA_CALL(name, with-param count); bi_select holds the raw
	 * expression text (evaluated at runtime via pin_exec_eval_expr_string)
	 * rather than classifying it at compile time, per Open Question 3 in
	 * build/plans/call-template-real.rst.
	 *
	 * Only supported inside a for-each sub-body (in_foreach): there
	 * pin_body_foreach_body() always supplies a fully-closed, retained
	 * context node for the callee's PUSH_ATTR/PUSH_TEXT/PUSH_NODES ops to
	 * walk (see pin_exec_run_call()).  Outside a for-each, the main body
	 * FSM's "current node" can be a still-open element with an incomplete
	 * retained subtree (Open Question 1), so warn and skip rather than
	 * risk silent wrong output.
	 */
	if (pin_is_xsl(child, "call-template")) {
	    xmlChar *tname = xmlGetProp(child, (const xmlChar *) "name");
	    if (tname == NULL || tname[0] == '\0') {
		pin_error(rb, child,
			  "xsl:call-template: missing or empty name attribute");
		if (tname)
		    xmlFree(tname);
		continue;
	    }

	    if (!in_foreach) {
		pin_warn(child, "xsl:call-template name=\"%s\": not supported "
			 "here; only supported inside xsl:for-each in the "
			 "streaming compiler", (const char *) tname);
		xmlFree(tname);
		continue;
	    }

	    uint32_t nparam = 0;
	    for (xmlNodePtr wpc = child->children; wpc; wpc = wpc->next) {
		if (!pin_is_xsl(wpc, "with-param"))
		    continue;
		xmlChar *wpname = xmlGetProp(wpc, (const xmlChar *) "name");
		xmlChar *wpsel  = xmlGetProp(wpc, (const xmlChar *) "select");
		if (wpname == NULL || wpname[0] == '\0') {
		    pin_error(rb, wpc,
			      "xsl:with-param: missing or empty name attribute");
		    if (wpname)
			xmlFree(wpname);
		    if (wpsel)
			xmlFree(wpsel);
		    continue;
		}

		pin_body_instr_t *wbip = pin_body_instr_new(rb, nextp, NULL);
		if (wbip == NULL) {
		    xmlFree(wpname);
		    if (wpsel)
			xmlFree(wpsel);
		    xmlFree(tname);
		    return;
		}
		wbip->bi_type = BIA_WITH_PARAM;
		wbip->bi_tag = pin_namepool_atom(rb->prb_workspace,
						 (const char *) wpname, TRUE);
		const char *s = wpsel ? (const char *) wpsel : "''";
		wbip->bi_select = pin_namepool_atom(rb->prb_workspace, s, TRUE);
		nparam += 1;

		xmlFree(wpname);
		if (wpsel)
		    xmlFree(wpsel);
	    }

	    pin_body_instr_t *cbip = pin_body_instr_new(rb, nextp, NULL);
	    if (cbip == NULL) {
		xmlFree(tname);
		return;
	    }
	    cbip->bi_type = BIA_CALL;
	    cbip->bi_select = pin_namepool_atom(rb->prb_workspace,
						(const char *) tname, TRUE);
	    cbip->bi_filter_idx = nparam;

	    const char *url = (child->doc && child->doc->URL)
			      ? (const char *) child->doc->URL : "(unknown)";
	    pin_name_id_t src_file = pin_namepool_atom(rb->prb_workspace,
						       url, TRUE);
	    pin_rulebook_pending_call_add(rb, cbip->bi_select, src_file,
					  (uint32_t) xmlGetLineNo(child));

	    xmlFree(tname);
	    continue;
	}

	/* Other xsl:* instructions not yet handled */
	if (pin_is_xsl(child, NULL)) {
	    pin_warn(child, "xsl:%s: element not supported", child->name);
	    continue;
	}

	/* Literal element: open, recurse into children, close */
	pin_name_id_t tag_id = pin_namepool_atom(rb->prb_workspace,
						 (const char *) child->name, TRUE);
	{
	    pin_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
	    if (bip == NULL)
		return;
	    bip->bi_type = BIA_EMIT_OPEN;
	    bip->bi_tag = tag_id;
	    bip->bi_prefix = pin_compile_lre_prefix(rb->prb_workspace, child);

	    /*
	     * Capture attributes from the literal element, after its
	     * namespace declarations.  Static-only attributes go in
	     * bi_select (existing path).  If any attribute has an AVT
	     * ({expr}), the full attribute set is stored in bi_text for
	     * runtime expansion; bi_select is left null in that case so
	     * the executor uses bi_text instead.
	     */
	    {
		xo_buffer_t abuf, avtbuf;
		xo_buf_init(&abuf);
		xo_buf_init(&avtbuf);
		bool has_avt = false;

		pin_compile_lre_ns(child, &abuf);
		if (!xo_buf_is_empty(&abuf))
		    xo_buf_append_buf(&avtbuf, &abuf);

		for (xmlAttrPtr ap = child->properties; ap; ap = ap->next) {
		    if (pin_is_xsl_attrib(ap))
			continue;

		    const char *aname = pin_namepool_string(rb->prb_workspace,
				pin_compile_attrib_name(rb->prb_workspace, ap));
		    const char *aval = (ap->children && ap->children->content)
				       ? (const char *) ap->children->content : "";

		    if (strchr(aval, '{'))
			has_avt = true;

		    /* Always add to AVT buffer */
		    pin_compile_append_attrib(&avtbuf, aname, aval);

		    /* Only add pure-static attributes to static buffer */
		    if (!strchr(aval, '{'))
			pin_compile_append_attrib(&abuf, aname, aval);
		}

		if (has_avt && !xo_buf_is_empty(&avtbuf)) {
		    xo_buf_force_nul(&avtbuf);
		    bip->bi_text = pin_namepool_atom(rb->prb_workspace,
						     xo_buf_data(&avtbuf, 0), TRUE);
		} else if (!xo_buf_is_empty(&abuf)) {
		    xo_buf_force_nul(&abuf);
		    bip->bi_select = pin_namepool_atom(rb->prb_workspace,
						       xo_buf_data(&abuf, 0), TRUE);
		}
		xo_buf_cleanup(&abuf);
		xo_buf_cleanup(&avtbuf);
	    }
	}
	pin_compile_body_r(child, rb, nextp, in_foreach);
	{
	    pin_body_instr_t *bip = pin_body_instr_new(rb, nextp, NULL);
	    if (bip == NULL)
		return;
	    bip->bi_type = BIA_EMIT_CLOSE;
	    bip->bi_tag = tag_id;
	}
    }
}

/*
 * Compile the template body rooted at body_node into a body instruction
 * list stored in the rulebook.  Returns the id of the first instruction,
 * or the null id for an empty body.
 */
static pin_body_instr_id_t
pin_compile_body (xmlNodePtr body_node, pin_rulebook_t *rb, int in_foreach)
{
    pin_body_instr_id_t head = pin_body_instr_id_null_atom();
    pin_body_instr_id_t *nextp = &head;
    pin_compile_body_r(body_node, rb, &nextp, in_foreach);
    return head;
}

/*
 * Scan a compiled body instruction list and determine how much of the
 * matched input element must be retained in memory.
 */
static pin_body_retain_t
pin_body_retain (pin_body_instr_id_t head, pin_rulebook_t *rb)
{
    pin_body_retain_t retain = BRETAIN_DISCARD;
    for (pin_body_instr_id_t cur = head; !pin_body_instr_id_is_null(cur); ) {
	pin_body_instr_t *bip = pin_body_instr_addr(rb, cur);
	if (bip == NULL)
	    break;

	pin_body_retain_t level = BRETAIN_DISCARD;
	if (bip->bi_type == BIA_COPY || bip->bi_type == BIA_COPY_SELECT
		|| bip->bi_type == BIA_APPLY || bip->bi_type == BIA_VALUE_OF)
	    level = BRETAIN_NONE;
	if (bip->bi_type == BIA_FOR_EACH)
	    level = BRETAIN_DOCUMENT;
	/*
	 * BIA_CALL hands the matched element to pin_exec_run_call(), whose
	 * ops (PUSH_ATTR/PUSH_TEXT/PUSH_NODES) require a fully-closed
	 * retained subtree; a single BIA_COPY-style stream isn't enough.
	 */
	if (bip->bi_type == BIA_CALL && level < BRETAIN_ELEMENT)
	    level = BRETAIN_ELEMENT;
	if (level > retain)
	    retain = level;

	cur = bip->bi_next;
    }
    return retain;
}

/*
 * Return true if node's body holds an xsl:call-template outside any
 * xsl:for-each (whose sub-body BIA_ can already run a call from).
 * Such a call needs the whole context element, and BIA_ can't wait
 * for it at the top level, so the template must buffer and run as
 * ops at the element's close.
 */
static bool
pin_has_toplevel_call (xmlNodePtr node)
{
    for (xmlNodePtr child = node->children; child; child = child->next) {
	if (child->type != XML_ELEMENT_NODE)
	    continue;
	if (pin_is_xsl(child, "for-each"))
	    continue;
	if (pin_is_xsl(child, "call-template"))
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
 * Return true if the XPath expression s (len bytes) reads nothing but
 * attributes of the context node, variables and literals: no child
 * paths, ".", or functions that could read one.  Used for the parts
 * of a template body outside a streaming for-each, where the context
 * element's children are not retained.
 */
static bool
pin_expr_attrs_only (const char *s, size_t len)
{
    static const char *ok_words[] = {
	"and", "or", "div", "mod", "not", "true", "false", "concat",
	"contains", "starts-with", "translate", "substring",
	"substring-before", "substring-after", NULL
    };
    size_t i = 0;

    while (i < len) {
	char c = s[i];

	if (c == '\'' || c == '"') {
	    const char *q = memchr(s + i + 1, c, len - i - 1);
	    if (q == NULL)
		return false;
	    i = (size_t) (q - s) + 1;
	    continue;
	}

	if (c == '@' || c == '$') {
	    i += 1;
	    while (i < len && (isalnum((unsigned char) s[i])
				|| s[i] == '_' || s[i] == '-' || s[i] == '.'))
		i += 1;
	    if (i < len && s[i] == ':')
		return false;
	    continue;
	}

	if (isalpha((unsigned char) c) || c == '_') {
	    size_t start = i;
	    while (i < len && (isalnum((unsigned char) s[i])
				|| s[i] == '_' || s[i] == '-'))
		i += 1;
	    bool known = false;
	    for (int w = 0; ok_words[w]; w++) {
		if (strlen(ok_words[w]) == i - start
			&& strncmp(ok_words[w], s + start, i - start) == 0) {
		    known = true;
		    break;
		}
	    }
	    if (!known)
		return false;
	    continue;
	}

	if (c == '.' && !(i + 1 < len && isdigit((unsigned char) s[i + 1])))
	    return false;
	if (c == '/' || c == '*' || c == '[' || c == '|' || c == ':')
	    return false;
	i += 1;
    }

    return true;
}

/*
 * Return true if the expressions in node's AVT attribute values (the
 * "{...}" parts) all satisfy check.  A "{{" is a literal brace.
 */
static bool
pin_avts_ok (xmlNodePtr node, bool (*check)(const char *, size_t))
{
    for (xmlAttrPtr attr = node->properties; attr; attr = attr->next) {
	xmlChar *val = xmlNodeGetContent((xmlNodePtr) attr);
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
	    ok = check(cp + 1, (size_t) (ep - cp - 1));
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
pin_node_exprs_ok (xmlNodePtr node, bool (*check)(const char *, size_t))
{
    if (pin_is_xsl(node, NULL)) {
	static const char *expr_attrs[] = { "select", "test", NULL };
	for (int a = 0; expr_attrs[a]; a++) {
	    xmlChar *val = xmlGetProp(node, (const xmlChar *) expr_attrs[a]);
	    if (val == NULL)
		continue;
	    bool ok = check((const char *) val, strlen((const char *) val));
	    xmlFree(val);
	    if (!ok)
		return false;
	}
	if (!pin_is_xsl(node, "element") && !pin_is_xsl(node, "attribute"))
	    return true;
    }

    return pin_avts_ok(node, check);
}

/*
 * Return true if the XPath expression s (len bytes) can run against one
 * streamed for-each item: nothing that looks outside the item's own
 * subtree (parents, siblings, the document, keys) or needs the whole
 * node-set (last()).
 */
static bool
pin_expr_item_only (const char *s, size_t len)
{
    /*
     * A relative "//" (as in "a//b" or ".//b") stays below its step,
     * like the descendant axis; a leading one is caught as an
     * absolute path below.
     */
    static const char *bad[] = {
	"last(", "key(", "document(", "id(", NULL
    };
    char prev = ' ';

    for (size_t i = 0; i < len; i++) {
	char c = s[i];

	if (c == '\'' || c == '"') {
	    const char *q = memchr(s + i + 1, c, len - i - 1);
	    if (q == NULL)
		return false;
	    i = (size_t) (q - s);
	    prev = c;
	    continue;
	}

	for (int b = 0; bad[b]; b++) {
	    size_t blen = strlen(bad[b]);
	    if (i + blen <= len && strncmp(s + i, bad[b], blen) == 0)
		return false;
	}

	/* An absolute path: '/' that doesn't follow a step */
	if (c == '/' && strchr(" \t\n(,[=<>|+-!", prev) != NULL)
	    return false;

	prev = c;
    }

    return true;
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
pin_subtree_item_only_r (xmlNodePtr node, bool top, pin_scan_calls_t *pscp);

/*
 * A call-template keeps the item as its context, so the callee is
 * held to the loop body's rules.  One that can't be found, or a call
 * graph past PIN_SCAN_CALLS_MAX templates, disqualifies the loop.
 */
static bool
pin_call_item_only (xmlNodePtr call, pin_scan_calls_t *pscp)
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

    return pin_subtree_item_only_r(tmpl, false, pscp);
}

/*
 * Return true if every node in node's subtree can run against one
 * streamed for-each item: see pin_expr_item_only().  apply-templates,
 * whose templates may look anywhere, or xsl:number (which counts
 * preceding siblings) needs more than the item, so it disqualifies the
 * loop, as does a sort of the streamed items themselves.  A nested
 * for-each or a call is fine; where their paths go is checked by
 * their reach, once compiled.
 */
static bool
pin_subtree_item_only_r (xmlNodePtr node, bool top, pin_scan_calls_t *pscp)
{
    for (xmlNodePtr child = node->children; child; child = child->next) {
	if (child->type != XML_ELEMENT_NODE)
	    continue;
	if (pin_is_xsl(child, "apply-templates")
		|| pin_is_xsl(child, "number")
		|| (top && pin_is_xsl(child, "sort")))
	    return false;
	if (pin_is_xsl(child, "call-template")
		&& !pin_call_item_only(child, pscp))
	    return false;
	if (!pin_node_exprs_ok(child, pin_expr_item_only))
	    return false;
	if (!pin_subtree_item_only_r(child, false, pscp))
	    return false;
    }

    return true;
}

static bool
pin_subtree_item_only (xmlNodePtr node)
{
    pin_scan_calls_t calls = { .psc_count = 0 };

    return pin_subtree_item_only_r(node, true, &calls);
}

/*
 * Return true if s (len bytes) is exactly "@name" or "$name": the AVT
 * forms BIA_ can expand outside a for-each, where there is no context
 * node, only the matched element's attribute string.
 */
static bool
pin_expr_attr_or_var (const char *s, size_t len)
{
    if (len < 2 || (s[0] != '@' && s[0] != '$'))
	return false;
    for (size_t i = 1; i < len; i++) {
	if (!isalnum((unsigned char) s[i]) && s[i] != '_' && s[i] != '-'
		&& s[i] != '.')
	    return false;
    }

    return true;
}

/*
 * Return true if every node in node's subtree, skipping the subtree of
 * skip, is one BIA_ runs without the context element's children, which
 * a streaming for-each doesn't retain: literal elements and text,
 * xsl:text, xsl:value-of of an attribute or literal, xsl:if/choose on
 * attributes, and the output instructions around them.  AVTs must be
 * "{@name}" or "{$name}".  Anything else (variables, copy-of, general
 * expressions) returns false, and the template keeps buffering.
 */
static bool
pin_subtree_attrs_only (xmlNodePtr node, xmlNodePtr skip)
{
    for (xmlNodePtr child = node->children; child; child = child->next) {
	if (child->type != XML_ELEMENT_NODE || child == skip)
	    continue;

	if (!pin_is_xsl(child, NULL)) {
	    if (pin_is_extension_element(child)
		    || !pin_avts_ok(child, pin_expr_attr_or_var))
		return false;
	} else if (pin_is_xsl(child, "value-of")) {
	    xmlChar *sel = xmlGetProp(child, (const xmlChar *) "select");
	    const char *ss = sel ? (const char *) sel : "";
	    size_t slen = strlen(ss);
	    bool ok = (ss[0] == '@' && pin_expr_attr_or_var(ss, slen))
		|| (slen >= 2 && (ss[0] == '\'' || ss[0] == '"')
		    && ss[slen - 1] == ss[0]
		    && memchr(ss + 1, ss[0], slen - 2) == NULL);
	    if (sel)
		xmlFree(sel);
	    if (!ok)
		return false;
	} else if (pin_is_xsl(child, "if") || pin_is_xsl(child, "when")) {
	    /* BIA_IF's filter can't read variables */
	    xmlChar *test = xmlGetProp(child, (const xmlChar *) "test");
	    bool var = (test && strchr((const char *) test, '$') != NULL);
	    if (test)
		xmlFree(test);
	    if (var || !pin_node_exprs_ok(child, pin_expr_attrs_only))
		return false;
	} else if (pin_is_xsl(child, "element")
		   || pin_is_xsl(child, "attribute")) {
	    if (!pin_avts_ok(child, pin_expr_attr_or_var))
		return false;
	} else if (!pin_is_xsl(child, "text")
		   && !pin_is_xsl(child, "choose")
		   && !pin_is_xsl(child, "otherwise")
		   && !pin_is_xsl(child, "comment")
		   && !pin_is_xsl(child, "message")) {
	    return false;
	}

	if (!pin_subtree_attrs_only(child, skip))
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

/*
 * Return true if sel is a path of child steps, each an element name
 * or "*", such as "a", "a/b" or "a/b/c".  A streaming for-each can follow
 * such a path down from the matched element as the input arrives.
 */
static bool
pin_select_is_child_steps (const char *sel)
{
    const char *cp = sel;

    for (;;) {
	if (*cp == '*') {
	    cp += 1;
	} else {
	    if (!isalpha((unsigned char) *cp) && *cp != '_')
		return false;
	    while (isalnum((unsigned char) *cp) || *cp == '_'
		    || *cp == '-' || *cp == '.')
		cp += 1;
	}

	if (*cp == '\0')
	    return true;
	if (*cp != '/')
	    return false;
	cp += 1;
    }
}

/*
 * R5 "stream where we can": if the match template tmpl's only reader
 * of the context element's children is an unsorted xsl:for-each over
 * a path of child steps, return that for-each.  It can then run as
 * each selected element arrives (PBMODE_FOR_EACH_STREAM), keeping one
 * item at a time rather than the whole element.  This needs:
 *
 *   - no top-level call-template and exactly one reader;
 *   - select is a path of child steps (pin_select_is_child_steps()),
 *     with no xsl:sort;
 *   - the loop body, and any template it calls, looks only inside the
 *     item (no absolute paths, last(), or apply-templates), which the
 *     rule's compile confirms from the body's reach;
 *   - the rest of the template reads only the context element's
 *     attributes, since its children are not retained.
 *
 * Return NULL otherwise (the template buffers, as before).
 */
static xmlNodePtr
pin_template_stream_foreach (xmlNodePtr tmpl)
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
    bool root = (match[0] == '/');
    xmlFree(match);
    if (root)
	return NULL;

    if (pin_has_toplevel_call(tmpl) || pin_count_readers(tmpl) != 1)
	return NULL;

    xmlNodePtr fe = pin_find_reader(tmpl);
    if (fe == NULL)
	return NULL;

    xmlChar *sel = xmlGetProp(fe, (const xmlChar *) "select");
    if (sel == NULL)
	return NULL;
    bool steps_ok = pin_select_is_child_steps((const char *) sel);
    xmlFree(sel);
    if (!steps_ok)
	return NULL;

    if (!pin_subtree_item_only(fe))
	return NULL;
    if (!pin_subtree_attrs_only(tmpl, fe))
	return NULL;

    return fe;
}

/*
 * A keep-set as a trial compile builds it: the descendants of a
 * streamed item that its body reads (see pin_keep_t).  Node 0 is the
 * item.  Names are copies, so a cursor can point at them while the
 * node array grows.
 */
typedef struct pin_keep_bnode_s {
    char *pkn_name;
    uint32_t pkn_parent;
    uint32_t pkn_child;		/* First child, or 0 */
    uint32_t pkn_next;		/* Next sibling, or 0 */
    uint8_t pkn_level;		/* Levels below the item */
    uint8_t pkn_all;		/* Whole subtree */
} pin_keep_bnode_t;

typedef struct pin_keep_build_s {
    pin_keep_bnode_t *pkb_nodes;
    uint32_t pkb_count;
    uint32_t pkb_size;
    bool pkb_failed;		/* Out of memory: keep everything */
} pin_keep_build_t;

static void
pin_keep_build_init (pin_keep_build_t *kbp)
{
    bzero(kbp, sizeof(*kbp));
    kbp->pkb_nodes = calloc(1, sizeof(*kbp->pkb_nodes));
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
	free(kbp->pkb_nodes[i].pkn_name);
    free(kbp->pkb_nodes);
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
	pin_keep_bnode_t *nodes = realloc(kbp->pkb_nodes,
					  size * sizeof(*nodes));
	if (nodes == NULL)
	    return 0;
	kbp->pkb_nodes = nodes;
	kbp->pkb_size = size;
    }

    char *copy = strdup(name);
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

    if (all)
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

/* xo_eval_reach_depth's report of a read */
static void
pin_keep_reach_fn (void *opaque, const char **names, int count, int all)
{
    pin_keep_add(opaque, names, count, all);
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
	pin_keep_t *keeps = realloc(rb->prb_keeps, size * sizeof(*keeps));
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
    if (idx != 0)
	pkp->pk_name = pin_namepool_atom(rb->prb_workspace, pknp->pkn_name,
					 TRUE);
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
 * Walking cursor for the op-sequence compiler.  poc_nextp always points to
 * the pin_op_id_t field where the next allocated op's id should be written;
 * recursive calls share the same cursor so ops are chained in source order.
 */
typedef struct pin_op_cursor_s {
    pin_op_id_t    *poc_nextp;    /* field to fill with next op's id */
    pin_rulebook_t *poc_rb;       /* rulebook receiving the new ops */
    pin_name_id_t   poc_src_file; /* namepool atom for the source filename */
    uint32_t        poc_src_line; /* line number of the node being compiled */
    uint64_t        poc_complexity;  /* bitmask: bit (1<<type) set for each complex op present */
    xo_eval_reach_t poc_reach;    /* XO_REACH_* mask of the expressions compiled */
    xmlNodePtr      poc_node;     /* current source node (for error messages) */
    int             poc_report;   /* report a sort key that won't compile */
    int             poc_global;   /* compiling a global's value */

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
     * Compile-time namespace-binding stack, mirroring the real PIN_OP_NS_PUSH
     * / PIN_OP_NS_POP ops emitted into the op sequence, but kept separately
     * here so that xpath expression compilation (pin_op_push_eval) can
     * resolve a prefix to a URI immediately, without replaying ops.
     */
    pin_ns_map_t   *poc_ns_stack;
    uint32_t        poc_ns_cur;
    uint32_t        poc_ns_max;
} pin_op_cursor_t;

/*
 * Allocate one op node, chain it at *poc_nextp, advance the cursor,
 * zero-fill the new node, and record source location.
 * If oidp is non-NULL, *oidp receives the new op's id (used for backpatching).
 */
static pin_op_t *
pin_op_new (pin_op_cursor_t *cur, pin_op_id_t *oidp)
{
    pin_op_id_t oid;
    pin_op_t *opp = pin_op_alloc(cur->poc_rb, &oid);
    if (opp == NULL)
	return NULL;

    bzero(opp, sizeof(*opp));
    if (oidp)
	*oidp = oid;

    *cur->poc_nextp = oid;
    cur->poc_nextp = &opp->po_next;

    opp->po_src_file = cur->poc_src_file;
    opp->po_src_line = cur->poc_src_line;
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
    if (!pin_op_id_is_null(rb->prb_apply_builtin))
	return;

    pin_op_id_t oid;
    pin_op_t *opp = pin_op_alloc(rb, &oid);
    if (opp == NULL)
	return;

    bzero(opp, sizeof(*opp));
    opp->po_type = PIN_OP_APPLY;
    opp->po_count = PIN_APPLY_BUILTIN;
    rb->prb_apply_builtin = oid;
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
pin_compile_ns_push (pin_op_cursor_t *cur, pin_name_id_t prefix, pin_name_id_t uri)
{
    if (cur->poc_ns_cur >= cur->poc_ns_max) {
	uint32_t newsize = cur->poc_ns_max ? cur->poc_ns_max * 2 : 8;
	pin_ns_map_t *np = realloc(cur->poc_ns_stack, newsize * sizeof(*np));
	if (np == NULL)
	    return -1;
	cur->poc_ns_stack = np;
	cur->poc_ns_max = newsize;
    }

    pin_op_t *opp = pin_op_new(cur, NULL);
    if (opp == NULL)
	return -1;
    opp->po_type = PIN_OP_NS_PUSH;
    opp->po_name = prefix;
    opp->po_name2 = uri;

    cur->poc_ns_stack[cur->poc_ns_cur].pnm_prefix = prefix;
    cur->poc_ns_stack[cur->poc_ns_cur].pnm_uri = uri;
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

    pin_op_t *opp = pin_op_new(cur, NULL);
    if (opp != NULL) {
	opp->po_type = PIN_OP_NS_POP;
	opp->po_count = count;
    }

    cur->poc_ns_cur -= count;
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

    pin_ns_map_t *np = malloc(src->poc_ns_cur * sizeof(*np));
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

    pin_workspace_t *pwp = cur->poc_rb->prb_workspace;
    uint32_t pushed = 0;

    for (uint32_t i = count; i > 0; i--) {
	xmlNodePtr np = ancestors[i - 1];
	for (xmlNsPtr ns = np->nsDef; ns; ns = ns->next) {
	    if (ns->href == NULL)
		continue;

	    pin_name_id_t prefix_id = ns->prefix
		? pin_namepool_atom(pwp, (const char *) ns->prefix, TRUE)
		: pin_name_id_null_atom();
	    pin_name_id_t uri_id = pin_namepool_atom(pwp,
			(const char *) ns->href, TRUE);

	    if (pin_compile_ns_push(cur, prefix_id, uri_id) == 0)
		pushed += 1;
	}
    }

    return pushed;
}

/*
 * Classify a select/test expression at compile time.
 *
 * SELK_DOWN covers "a", "a/b", "a/b/c" -- all steps descend from context.
 * Everything that does not fit a simpler category and is not a clean
 * downward path is SELK_COMPLEX and causes a BIA_ complexity fallback.
 */
typedef enum {
    SELK_EMPTY,     /* null or empty string */
    SELK_SELF,      /* "." */
    SELK_ATTR,      /* "@name" */
    SELK_LITERAL,   /* "'string'" */
    SELK_NUMBER,    /* "123", "3.14", "-2" */
    SELK_VAR,       /* "$name" */
    SELK_DOWN,      /* "a", "a/b/c" -- descending element path */
    SELK_COMPLEX,   /* "..", "/abs", "//", predicates, functions, etc. */
} pin_sel_kind_t;

/*
 * A bare numeric literal has no quotes to mark it, so it must be
 * distinguished from an element name (SELK_DOWN) by shape: an optional
 * leading sign, digits, and at most one decimal point.
 */
static int
pin_is_numeric_literal (const char *s)
{
    if (*s == '-')
        s += 1;

    if (*s == '\0')
        return 0;

    int seen_dot = 0;

    for ( ; *s != '\0'; s++) {
        if (*s == '.' && !seen_dot) {
            seen_dot = 1;
            continue;
        }
        if (!isdigit((unsigned char) *s))
            return 0;
    }

    return 1;
}

/*
 * True if "s" is one call to an XPath function whose value is always
 * a string, number or boolean, so copy-of of it is the same as
 * value-of.  SLAX makes these for a ternary ("a ? concat(b, c) : d").
 */
static int
pin_select_is_scalar_call (const char *s)
{
    static const char *const names[] = {
	"boolean", "ceiling", "concat", "contains", "count", "false",
	"floor", "local-name", "name", "namespace-uri", "normalize-space",
	"not", "number", "round", "starts-with", "string",
	"string-length", "substring", "substring-after",
	"substring-before", "sum", "translate", "true", NULL
    };

    while (*s == ' ')
	s += 1;

    const char *paren = strchr(s, '(');
    if (paren == NULL)
	return 0;

    size_t nlen = paren - s;
    int found = 0;
    for (int i = 0; names[i]; i++) {
	if (strlen(names[i]) == nlen && strncmp(s, names[i], nlen) == 0) {
	    found = 1;
	    break;
	}
    }
    if (!found)
	return 0;

    /* The call's close paren must end the expression */
    int depth = 0;
    char quote = '\0';
    const char *cp;
    for (cp = paren; *cp; cp++) {
	if (quote) {
	    if (*cp == quote)
		quote = '\0';
	} else if (*cp == '\'' || *cp == '"') {
	    quote = *cp;
	} else if (*cp == '(') {
	    depth += 1;
	} else if (*cp == ')') {
	    depth -= 1;
	    if (depth == 0)
		break;
	}
    }
    if (*cp != ')')
	return 0;

    for (cp += 1; *cp == ' '; cp++)
	continue;

    return (*cp == '\0');
}

static pin_sel_kind_t
pin_classify_select (const char *s)
{
    if (s == NULL || s[0] == '\0')
	return SELK_EMPTY;
    if (strcmp(s, ".") == 0)
	return SELK_SELF;
    /* A prefixed name ("p:foo", "@p:x") needs the evaluator */
    if (s[0] == '@')
	return (s[1] != '\0' && strpbrk(s + 1, " \t=<>'\"/@[]()*:") == NULL)
	    ? SELK_ATTR : SELK_COMPLEX;
    if (s[0] == '\'')
	return (strlen(s) >= 2 && s[strlen(s) - 1] == '\'')
	    ? SELK_LITERAL : SELK_COMPLEX;
    if (s[0] == '$')
	return (s[1] != '\0' && strpbrk(s + 1, " \t=<>'\"/@[]()*") == NULL)
	    ? SELK_VAR : SELK_COMPLEX;
    if (pin_is_numeric_literal(s))
        return SELK_NUMBER;
    /*
     * Downward: no absolute prefix, no upward steps, no explicit axes,
     * no predicates or functions
     */
    if (s[0] != '/' && strstr(s, "..") == NULL
	    && strpbrk(s, " \t=<>'\"@[]()*:") == NULL)
	return SELK_DOWN;
    return SELK_COMPLEX;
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
pin_keep_note (pin_op_cursor_t *cur, const char *sel)
{
    if (cur->poc_keep == NULL)
	return;

    pin_sel_kind_t kind = pin_classify_select(sel);
    if (kind != SELK_EMPTY && kind != SELK_SELF && kind != SELK_DOWN)
	return;

    const char *names[XO_REACH_NAMES_MAX];
    int known = pin_keep_context(cur, names);
    char *copy = NULL;

    if (kind == SELK_DOWN && known == cur->poc_depth) {
	copy = strdup(sel);
	char *rest = copy;
	char *cp;

	while (rest && (cp = strsep(&rest, "/")) != NULL) {
	    if (*cp == '\0')
		continue;
	    if (known >= XO_REACH_NAMES_MAX)
		break;
	    names[known] = cp;
	    known += 1;
	}
    }

    pin_keep_add(cur->poc_keep, names, known, true);
    free(copy);
}

/*
 * Return a malloc'd copy of the 'lineno'-th (1-based) line of 'text'
 * (no trailing newline), or NULL if 'text' has fewer lines than that.
 * Used to echo the offending source line in a clang-style diagnostic.
 */
static char *
pin_nth_line (const char *text, unsigned lineno)
{
    if (lineno == 0)
	lineno = 1;

    const char *start = text;
    for (unsigned n = 1; n < lineno; n++) {
	start = strchr(start, '\n');
	if (start == NULL)
	    return NULL;
	start += 1;
    }

    const char *end = strchr(start, '\n');
    size_t len = end ? (size_t) (end - start) : strlen(start);

    char *copy = xo_realloc(NULL, len + 1);
    if (copy == NULL)
	return NULL;

    memcpy(copy, start, len);
    copy[len] = '\0';
    return copy;
}

/*
 * Return a malloc'd copy of the 'lineno'-th (1-based) line of the file
 * named 'filename' (no trailing newline/CR), or NULL if the file can't
 * be opened or has fewer lines than that.  Used to echo the *real*
 * source line -- the whole statement, not just the XPath fragment
 * being compiled -- in a clang-style diagnostic.  Freed with free(),
 * not xo_free(), since it comes from getline().
 */
static char *
pin_read_source_line (const char *filename, unsigned lineno)
{
    if (filename == NULL || lineno == 0)
	return NULL;

    FILE *fp = fopen(filename, "r");
    if (fp == NULL)
	return NULL;

    char *line = NULL;
    size_t cap = 0;
    ssize_t len = -1;

    for (unsigned n = 0; n < lineno; n++) {
	len = getline(&line, &cap, fp);
	if (len < 0)
	    break;
    }

    fclose(fp);

    if (len < 0) {
	free(line);
	return NULL;
    }

    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
	line[--len] = '\0';

    return line;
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
    xmlNodePtr nodep = cur->poc_node;
    const char *fn = (nodep && nodep->doc && nodep->doc->URL)
        ? (const char *) nodep->doc->URL : NULL;
    int node_line = nodep ? (int) xmlGetLineNo(nodep) : 0;

    unsigned eline = 0, ecol = 0;
    xo_eval_compile_fail_location(&eline, &ecol);

    int line = node_line + (eline > 1 ? (int) eline - 1 : 0);
    int col = (int) ecol;

    char *source_line = pin_nth_line(expr, eline ? eline : 1);
    char *real_line = (line > 0) ? pin_read_source_line(fn, (unsigned) line)
	: NULL;

    const char *display_line = source_line;
    int disp_col = col;

    if (real_line != NULL) {
	char *match = (source_line != NULL)
	    ? strstr(real_line, source_line) : NULL;
	if (match != NULL) {
	    display_line = real_line;
	    disp_col = (int) (match - real_line) + col;
	}
    }

    const char *msg = pin_filter_last_compile_error();

    const char *fname = NULL, *fdesc = NULL, *farghelp = NULL;
    pin_filter_last_function_help(&fname, &fdesc, &farghelp);
    if (fname != NULL && (fdesc != NULL || farghelp != NULL))
	psu_complain_consider("invoke as %s%s%s%s%s", fname,
			       farghelp ? farghelp : "",
			       fdesc ? " -- " : "", fdesc ? fdesc : "", "");

    if (msg != NULL)
	psu_complain(fn, line, disp_col, 0, display_line, "%s", msg);
    else
	psu_complain(fn, line, disp_col, 0, display_line,
		     "unable to compile XPath expression: %s", expr);

    if (source_line != NULL)
	xo_free(source_line);
    if (real_line != NULL)
	free(real_line);

    if (cur->poc_rb && cur->poc_rb->prb_workspace)
        cur->poc_rb->prb_workspace->pw_errors += 1;
}

/* Return non-zero if ch can appear in an XPath QName */
static int
pin_qname_char (int ch)
{
    return isalnum(ch) || ch == '_' || ch == '.' || ch == '-' || ch == ':';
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
	&& !xmlHasProp(cp, (const xmlChar *) "mvarname");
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
 * libxslt refuses a step or predicate applied to a result tree
 * fragment, so we do too, rather than quietly reading the fragment as
 * a node set.  Return the name of the first "$name/" or "$name[" in
 * expr whose binding holds one, setting *nlenp, or NULL if none does.
 * A variable reached through parentheses isn't seen.
 */
static const char *
pin_rtf_path (xmlNodePtr nodep, const char *expr, size_t *nlenp)
{
    char quote = 0;

    for (const char *cp = expr; *cp; cp++) {
	if (quote) {
	    if (*cp == quote)
		quote = 0;
	    continue;
	}
	if (*cp == '"' || *cp == '\'') {
	    quote = *cp;
	    continue;
	}
	if (*cp != '$')
	    continue;

	const char *name = cp + 1;
	const char *ep = name;
	while (pin_qname_char((unsigned char) *ep))
	    ep += 1;

	const char *np = ep;
	while (isspace((unsigned char) *np))
	    np += 1;

	if ((*np == '/' || *np == '[')
		&& pin_var_is_rtf(nodep, name, ep - name)) {
	    *nlenp = ep - name;
	    return name;
	}
	cp = ep - 1;
    }

    return NULL;
}

/*
 * Our fragments are already node sets, so "ext:node-set($v)" is just
 * "$v".  Return a copy of expr with each such call on a bare variable
 * replaced by the variable, or NULL if there is none.  The variable is
 * padded with spaces (keeping newlines) to the call's length, so an
 * error's line and column still point into expr.
 */
static char *
pin_strip_node_set (const char *expr)
{
    static const char fname[] = ":node-set";
    const size_t flen = sizeof(fname) - 1;
    char *out = NULL, *op = NULL;
    char quote = 0;

    if (strstr(expr, fname) == NULL)
	return NULL;

    out = malloc(strlen(expr) + 1);
    if (out == NULL)
	return NULL;
    op = out;

    for (const char *cp = expr; *cp; ) {
	if (quote || *cp == '"' || *cp == '\'') {
	    if (quote == 0)
		quote = *cp;
	    else if (*cp == quote)
		quote = 0;
	    *op++ = *cp++;
	    continue;
	}

	if (!isalpha((unsigned char) *cp) && *cp != '_') {
	    *op++ = *cp++;
	    continue;
	}

	const char *ep = cp;
	while (pin_qname_char((unsigned char) *ep))
	    ep += 1;

	if ((size_t) (ep - cp) > flen
		&& strncmp(ep - flen, fname, flen) == 0) {
	    const char *ap = ep;
	    while (isspace((unsigned char) *ap))
		ap += 1;

	    if (*ap == '(') {
		ap += 1;
		while (isspace((unsigned char) *ap))
		    ap += 1;

		const char *vp = ap;
		if (*ap == '$') {
		    ap += 1;
		    while (pin_qname_char((unsigned char) *ap))
			ap += 1;
		}
		const char *vep = ap;
		while (isspace((unsigned char) *ap))
		    ap += 1;

		if (vep - vp > 1 && *ap == ')') {
		    memcpy(op, vp, vep - vp);
		    op += vep - vp;
		    for (cp += vep - vp; cp <= ap; cp++)
			*op++ = (*cp == '\n') ? '\n' : ' ';
		    continue;
		}
	    }
	}

	memcpy(op, cp, ep - cp);
	op += ep - cp;
	cp = ep;
    }

    *op = '\0';
    return out;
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
 * it.  po_name holds a plain array index into prb_eval_progs[] (see
 * pin_rulebook_eval_prog_add), not a namepool atom.  Returns 0 on success,
 * -1 on a parse/compile failure (reported via pin_error against the node
 * currently being compiled).
 *
 * xo_filter_parse_expr() parses a full XPath expression (rather than
 * libxo's usual union of location paths) and returns its root, which
 * is what xo_eval_compile() wants for 'root'.
 *
 * text is what gets compiled; expr, the same length, is what the
 * source says, and is what messages show.
 */
static int
pin_op_push_eval_text (pin_op_cursor_t *cur, pin_op_t *push, const char *expr,
		       const char *text)
{
    pin_rulebook_t *rb = cur->poc_rb;
    xo_filter_t *xfp = pin_rulebook_get_eval_filter(rb);
    struct xo_xparse_data_s *xdp = xo_filter_xparse_data(NULL, xfp);

    ssize_t root = xo_filter_parse_expr(NULL, xfp, text);
    if (root < 0) {
	pin_error(cur->poc_rb, cur->poc_node,
		  "unable to parse XPath expression: %s", expr);
	return -1;
    }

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
    xo_eval_reach_names_t xrn = {
	.xrn_fn = pin_keep_reach_fn,
	.xrn_opaque = cur->poc_keep,
	.xrn_names = names,
	.xrn_known = cur->poc_keep ? pin_keep_context(cur, names) : -1,
    };
    xo_eval_reach_t reach = xo_eval_reach_depth(xdp, root, TRUE,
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
    if ((reach & XO_REACH_OTHER) && !cur->poc_global
	    && pin_expr_is_null(expr)) {
	ssize_t eroot = xo_filter_parse_expr(NULL, xfp, "@*[false()]");
	if (eroot >= 0) {
	    root = eroot;
	    why = NULL;
	    reach = xo_eval_reach_depth(xdp, root, TRUE, cur->poc_depth,
					cur->poc_doc_depth, &cur->poc_level,
					NULL, &why, NULL, NULL);
	}
    }

    /* A for-each's items are known by the names of the select's path */
    if (cur->poc_keep)
	cur->poc_klast = (xrn.xrn_known > 0)
	    ? pin_keep_add(cur->poc_keep, names, xrn.xrn_known, false) : 0;
    if ((reach & XO_REACH_OTHER) && !cur->poc_global) {
	/* A trial compile gives up quietly; the real one reports */
	if (!cur->poc_report) {
	    cur->poc_complexity |= (1ULL << PIN_OP_COMPLEX_EXPR);
	    return -1;
	}
	/* The whole input is kept, so the read can be answered */
	pin_warn(cur->poc_node,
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

    push->po_type = PIN_OP_EVAL;
    push->po_name = pin_name_id(idx);
    return 0;
}

/*
 * Check expr for a path below a result tree fragment and rewrite its
 * node-set() calls, then compile it as pin_op_push_eval_text does.
 */
static int
pin_op_push_eval (pin_op_cursor_t *cur, pin_op_t *push, const char *expr)
{
    size_t nlen = 0;
    const char *rtf = pin_rtf_path(cur->poc_node, expr, &nlen);
    if (rtf) {
	pin_error(cur->poc_rb, cur->poc_node,
		  "variable '$%.*s' holds a result tree fragment, which "
		  "a path can't step into; use ext:node-set($%.*s) or an "
		  "mvar: %s", (int) nlen, rtf, (int) nlen, rtf, expr);
	return -1;
    }

    char *stripped = pin_strip_node_set(expr);
    int rc = pin_op_push_eval_text(cur, push, expr,
				   stripped ? stripped : expr);
    free(stripped);
    return rc;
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
pin_avt_to_xpath (const char *avt, xo_buffer_t *out)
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

	    /* A brace inside a quoted string doesn't end the expression */
	    const char *ep = cp + 1;
	    char inq = '\0';
	    for ( ; *ep; ep++) {
		if (inq) {
		    if (*ep == inq)
			inq = '\0';
		} else if (*ep == '\'' || *ep == '"') {
		    inq = *ep;
		} else if (*ep == '}') {
		    break;
		}
	    }
	    if (*ep != '}') {
		xo_buf_cleanup(&lit);
		return false;
	    }

	    size_t elen = (size_t) (ep - (cp + 1));
	    if (!pin_expr_attr_or_var(cp + 1, elen))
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
pin_op_push_avt_value (pin_op_cursor_t *cur, pin_op_t *push, const char *avt)
{
    pin_workspace_t *pwp = cur->poc_rb->prb_workspace;
    pin_name_id_t avt_id = pin_namepool_atom(pwp, avt, TRUE);

    if (strchr(avt, '{') == NULL) {
	push->po_type = PIN_OP_PUSH_STRING;
	push->po_name = avt_id;
	return 0;
    }

    xo_buffer_t xbuf;
    xo_buf_init(&xbuf);
    int rc = 0;

    if (pin_avt_to_xpath(avt, &xbuf)) {
	rc = pin_op_push_eval(cur, push, xo_buf_data(&xbuf, 0));
    } else {
	push->po_type = PIN_OP_PUSH_AVT;
	push->po_name2 = avt_id;
    }

    xo_buf_cleanup(&xbuf);
    return rc;
}

/*
 * Make "push" push the number literal "s".  The atom is its XPath
 * string value ("-2.50" is "-2.5").  A value that C would write with
 * an exponent is left to the evaluator, which writes it out in full.
 * Returns 0 or -1.
 */
static int
pin_op_set_number (pin_op_cursor_t *cur, pin_op_t *push, const char *s)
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

    push->po_type = PIN_OP_PUSH_NUMBER;
    push->po_name = pin_namepool_atom(cur->poc_rb->prb_workspace,
				      num == 0 ? "0" : buf, TRUE);
    return 0;
}

/*
 * Emit the op that best represents an xsl:if / xsl:when test expression,
 * leaving the result on the value stack for a following PUSH_BOOL + IF
 * to consume.
 *
 * Supported atomic forms get a dedicated PUSH_* op (@attr, ., $var,
 * simple-name, number); anything else -- binary comparisons, arithmetic,
 * function calls, predicates -- is compiled once via xo_eval and replayed
 * at runtime by a single PIN_OP_EVAL.
 */
static pin_op_t *
pin_op_push_for_test (pin_op_cursor_t *cur, const char *test)
{
    pin_workspace_t *pwp = cur->poc_rb->prb_workspace;

    pin_op_t *push = pin_op_new(cur, NULL);
    if (push == NULL)
	return NULL;

    pin_keep_note(cur, test);

    switch (pin_classify_select(test)) {
    case SELK_ATTR:
	push->po_type = PIN_OP_PUSH_ATTR;
	push->po_name = pin_namepool_atom(pwp, test + 1, TRUE);
	break;
    case SELK_SELF:
	push->po_type = PIN_OP_PUSH_TEXT;
	push->po_name = pin_namepool_atom(pwp, ".", TRUE);
	break;
    case SELK_VAR:
	push->po_type = PIN_OP_LOAD_VAR;
	push->po_name = pin_namepool_atom(pwp, test + 1, TRUE);
	break;
    case SELK_DOWN:
	push->po_type = PIN_OP_PUSH_NODES;
	push->po_name = pin_namepool_atom(pwp, test, TRUE);
	break;
    case SELK_NUMBER:
	if (pin_op_set_number(cur, push, test) < 0)
	    return NULL;
	break;
    default:
	if (pin_op_push_eval(cur, push, test) < 0)
	    return NULL;
	break;
    }
    return push;
}

/*
 * Emit the op that pushes the value of a select expression.  This is
 * the test form, plus string literals.
 */
static pin_op_t *
pin_op_push_for_select (pin_op_cursor_t *cur, const char *sel)
{
    size_t slen = strlen(sel);

    /*
     * SLAX passes a body-built argument as "ext:node-set($tmp)".  Our
     * fragments are already node sets, so that's just "$tmp".
     */
    const char *cp = strstr(sel, ":node-set(");
    if (cp && sel[slen - 1] == ')') {
	const char *vp = cp + sizeof(":node-set(") - 1;
	size_t vlen = (sel + slen - 1) - vp;
	char *var = strndup(vp, vlen);
	pin_op_t *push = NULL;

	if (var && pin_classify_select(var) == SELK_VAR)
	    push = pin_op_push_for_select(cur, var);
	free(var);
	if (push)
	    return push;
    }

    if (pin_classify_select(sel) == SELK_LITERAL && slen >= 2
	    && sel[slen - 1] == sel[0]) {
	pin_workspace_t *pwp = cur->poc_rb->prb_workspace;
	pin_op_t *push = pin_op_new(cur, NULL);
	if (push == NULL)
	    return NULL;

	char *str = strndup(sel + 1, slen - 2);
	if (str == NULL)
	    return NULL;

	push->po_type = PIN_OP_PUSH_STRING;
	push->po_name = pin_namepool_atom(pwp, str, TRUE);
	free(str);
	return push;
    }

    /* The value is kept, so a node-set must stay one */
    pin_op_t *push = pin_op_push_for_test(cur, sel);
    if (push && push->po_type == PIN_OP_EVAL)
	push->po_type = PIN_OP_EVAL_VALUE;
    return push;
}

/*
 * An mvar's initial value is the fourth argument of the
 * slax:mvar-init() call in its select.  Returns that argument (to be
 * freed), or NULL if there isn't one, meaning the mvar starts empty.
 */
static char *
pin_compile_mvar_init_arg (const char *sel)
{
    static const char prefix[] = "slax:mvar-init(";
    const char *cp = sel + sizeof(prefix) - 1;
    const char *arg = NULL;
    unsigned nargs = 1, depth = 0;
    char quote = 0;

    for (; *cp; cp++) {
	if (quote) {
	    if (*cp == quote)
		quote = 0;
	    continue;
	}

	if (*cp == '"' || *cp == '\'') {
	    quote = *cp;
	} else if (*cp == '(' || *cp == '[') {
	    depth += 1;
	} else if (*cp == ')' || *cp == ']') {
	    if (depth == 0)
		break;
	    depth -= 1;
	} else if (*cp == ',' && depth == 0) {
	    nargs += 1;
	    if (nargs == 4)
		arg = cp + 1;
	    else if (nargs == 5)
		break;
	}
    }

    if (arg == NULL)
	return NULL;

    while (*arg == ' ' || *arg == '\t' || *arg == '\n')
	arg += 1;

    const char *ep = cp;
    while (ep > arg && (ep[-1] == ' ' || ep[-1] == '\t' || ep[-1] == '\n'))
	ep -= 1;

    return (ep > arg) ? strndup(arg, ep - arg) : NULL;
}

/*
 * The initial value of the mvar "child", whose select is the
 * slax:mvar-init() call "sel", as an expression (to be freed), or NULL
 * if it starts empty.  A body-built value is in the variable named by
 * "ivarname".
 */
static char *
pin_compile_mvar_init (xmlNodePtr child, const char *sel)
{
    xmlChar *ivar = xmlGetProp(child, (const xmlChar *) "ivarname");
    if (ivar == NULL)
	return pin_compile_mvar_init_arg(sel);

    size_t len = strlen((const char *) ivar) + 2;
    char *init = malloc(len);
    if (init)
	snprintf(init, len, "$%s", (const char *) ivar);
    xmlFree(ivar);
    return init;
}

static void
pin_compile_ops_r (xmlNodePtr body_node, pin_op_cursor_t *cur);

/*
 * Compile body_node's children as content built for a value: the ops
 * that make it run between BUILD_OPEN and BUILD_CLOSE, which leaves
 * the fragment on the value stack.  Returns 0 or -1.
 */
static int
pin_compile_build (xmlNodePtr body_node, pin_op_cursor_t *cur)
{
    pin_op_t *open = pin_op_new(cur, NULL);
    if (open == NULL)
	return -1;
    open->po_type = PIN_OP_BUILD_OPEN;

    pin_compile_ops_r(body_node, cur);

    pin_op_t *close = pin_op_new(cur, NULL);
    if (close == NULL)
	return -1;
    close->po_type = PIN_OP_BUILD_CLOSE;

    return 0;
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

    pin_op_t *push = pin_op_new(cur, NULL);
    if (push == NULL)
	return -1;

    push->po_type = PIN_OP_PUSH_STRING;
    push->po_name = pin_namepool_atom(cur->poc_rb->prb_workspace,
				      text ? text : "", TRUE);
    return 0;
}

/*
 * Emit "type" (STORE_VAR to declare, SET_VAR to assign) for "name".
 * Returns 0 or -1.
 */
static int
pin_compile_store_var (pin_op_cursor_t *cur, const char *name,
		       pin_op_type_t type)
{
    pin_op_t *store = pin_op_new(cur, NULL);
    if (store == NULL)
	return -1;

    store->po_type = type;
    store->po_name = pin_namepool_atom(cur->poc_rb->prb_workspace, name, TRUE);
    return 0;
}

/*
 * Compile slax:append-to-variable or slax:set-variable, which SLAX
 * makes for "append $x += ..." and "set $x = ...".  The value is the
 * select, or else the body, built as content.  Returns 0 or -1.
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

    xmlChar *sel = xmlGetProp(child, (const xmlChar *) "select");
    int rc = -1;

    if (!append) {
	if (sel)
	    rc = pin_op_push_for_select(cur, (const char *) sel) ? 0 : -1;
	else
	    rc = pin_compile_build(child, cur);

	if (rc == 0)
	    rc = pin_compile_store_var(cur, (const char *) vname,
				       PIN_OP_SET_VAR);
	goto out;
    }

    pin_name_id_t name_id = pin_namepool_atom(cur->poc_rb->prb_workspace,
					      (const char *) vname, TRUE);
    if (sel) {
	if (pin_op_push_for_select(cur, (const char *) sel) == NULL)
	    goto out;

	pin_op_t *value = pin_op_new(cur, NULL);
	if (value == NULL)
	    goto out;
	value->po_type = PIN_OP_APPEND_VALUE;
	value->po_name = name_id;
	rc = 0;
	goto out;
    }

    pin_op_t *open = pin_op_new(cur, NULL);
    if (open == NULL)
	goto out;
    open->po_type = PIN_OP_APPEND_OPEN;
    open->po_name = name_id;

    pin_compile_ops_r(child, cur);

    pin_op_t *close = pin_op_new(cur, NULL);
    if (close == NULL)
	goto out;
    close->po_type = PIN_OP_APPEND_CLOSE;
    rc = 0;

 out:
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
    pin_workspace_t *pwp = cur->poc_rb->prb_workspace;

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
	if (wpsel)
	    rc = pin_op_push_for_select(cur, (const char *) wpsel) ? 0 : -1;
	else if (pin_has_element_child(wpc))
	    rc = pin_compile_build(wpc, cur);
	else
	    rc = pin_compile_push_text(wpc, cur);
	if (wpsel)
	    xmlFree(wpsel);

	pin_op_t *wp = rc < 0 ? NULL : pin_op_new(cur, NULL);
	if (wp == NULL) {
	    xmlFree(wpname);
	    return -1;
	}

	wp->po_type = PIN_OP_WITH_PARAM;
	wp->po_name = pin_namepool_atom(pwp, (const char *) wpname, TRUE);
	*countp += 1;
	xmlFree(wpname);
    }

    return 0;
}

/*
 * Recursively compile the children of body_node into PIN_OP_* sequences,
 * appended at the cursor position.  The layout mirrors the BIA_ compiler
 * above but uses pin_op_t nodes for the op-dispatch engine.
 */
/*
 * The callees a trial compile has measured, each with the least depth
 * it was measured at.  A callee's context is its caller's, so its
 * reach only depends on that depth, and a deeper context can only
 * reach less.  Collecting a keep-set, what it reads also depends on
 * the context's keep-set node, so that's part of the key.
 */
typedef struct pin_call_seen_s {
    pin_name_id_t *pcs_name;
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
pin_call_seen_add (pin_call_seen_t *pcsp, pin_name_id_t name, int depth,
		   uint32_t kidx)
{
    for (int i = 0; i < pcsp->pcs_count; i++) {
	if (!pin_name_id_equal(pcsp->pcs_name[i], name)
		|| pcsp->pcs_kidx[i] != kidx)
	    continue;
	if (pcsp->pcs_depth[i] <= depth)
	    return false;
	pcsp->pcs_depth[i] = depth;
	return true;
    }

    if (pcsp->pcs_count >= pcsp->pcs_max) {
	int max = pcsp->pcs_max ? pcsp->pcs_max * 2 : 8;
	pin_name_id_t *names = realloc(pcsp->pcs_name, max * sizeof(*names));
	if (names == NULL)
	    return false;
	pcsp->pcs_name = names;
	uint32_t *kidxs = realloc(pcsp->pcs_kidx, max * sizeof(*kidxs));
	if (kidxs == NULL)
	    return false;
	pcsp->pcs_kidx = kidxs;
	int *depths = realloc(pcsp->pcs_depth, max * sizeof(*depths));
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
pin_call_reach (pin_op_cursor_t *cur, xmlNodePtr call, pin_name_id_t name,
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

    pin_op_id_t head = pin_op_id_null_atom();
    pin_op_cursor_t sub = {
	.poc_nextp = &head,
	.poc_rb = cur->poc_rb,
	.poc_src_file = cur->poc_src_file,
	.poc_node = tmpl,
	.poc_report = 0,
	.poc_depth = cur->poc_depth,
	.poc_doc_depth = cur->poc_doc_depth,
	.poc_calls = cur->poc_calls,
	.poc_keep = cur->poc_keep,
	.poc_kidx = cur->poc_kidx,
    };

    uint32_t seeded = pin_compile_ns_seed(tmpl, &sub);
    pin_compile_ops_r(tmpl, &sub);
    if (seeded)
	pin_compile_ns_pop(&sub, seeded);
    free(sub.poc_ns_stack);

    cur->poc_reach |= sub.poc_reach;
    cur->poc_complexity |= sub.poc_complexity;
}

static void
pin_compile_ops_r (xmlNodePtr body_node, pin_op_cursor_t *cur)
{
    pin_workspace_t *pwp = cur->poc_rb->prb_workspace;
    uint32_t pending_ns_pop = 0;

    for (xmlNodePtr child = body_node->children; child; child = child->next) {
	if (pending_ns_pop) {
	    pin_compile_ns_pop(cur, pending_ns_pop);
	    pending_ns_pop = 0;
	}

	cur->poc_src_line = (uint32_t) xmlGetLineNo(child);
	cur->poc_node = child;

	if (child->type == XML_ELEMENT_NODE) {
	    for (xmlNsPtr ns = child->nsDef; ns; ns = ns->next) {
		if (ns->href == NULL)
		    continue;

		pin_name_id_t prefix_id = ns->prefix
		    ? pin_namepool_atom(pwp, (const char *) ns->prefix, TRUE)
		    : pin_name_id_null_atom();
		pin_name_id_t uri_id = pin_namepool_atom(pwp,
			    (const char *) ns->href, TRUE);

		if (pin_compile_ns_push(cur, prefix_id, uri_id) == 0)
		    pending_ns_pop += 1;
	    }
	}

	if (child->type == XML_TEXT_NODE) {
	    if (!child->content || xmlIsBlankNode(child))
		continue;

	    pin_op_t *push = pin_op_new(cur, NULL);
	    if (push == NULL)
		return;
	    push->po_type = PIN_OP_PUSH_STRING;
	    push->po_name = pin_namepool_atom(pwp,
		    (const char *) child->content, TRUE);

	    pin_op_t *emit = pin_op_new(cur, NULL);
	    if (emit == NULL)
		return;
	    emit->po_type = PIN_OP_EMIT;
	    continue;
	}

	if (child->type != XML_ELEMENT_NODE)
	    continue;

	/* pin has no trace file, so slax:trace does nothing */
	if (pin_is_slax(child, "trace"))
	    continue;

	if (pin_is_func(child, "result")) {
	    xmlChar *sel = xmlGetProp(child, (const xmlChar *) "select");
	    int rc;

	    if (sel)
		rc = pin_op_push_for_select(cur, (const char *) sel) ? 0 : -1;
	    else
		rc = pin_compile_build(child, cur);
	    if (sel)
		xmlFree(sel);
	    if (rc < 0)
		return;

	    pin_op_t *result = pin_op_new(cur, NULL);
	    if (result == NULL)
		return;
	    result->po_type = PIN_OP_RESULT;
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
	    const char *s = sel ? (const char *) sel : ".";
	    pin_sel_kind_t kind = pin_classify_select(s);
	    pin_keep_note(cur, s);

	    if (kind == SELK_EMPTY) {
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
	    if (kind == SELK_LITERAL || kind == SELK_NUMBER) {
		pin_op_t *push = pin_op_new(cur, NULL);
		if (push == NULL) {
		    xmlFree(sel);
		    return;
		}
		if (kind == SELK_LITERAL) {
		    /* Strip the enclosing quotes in-place; sel is freed below */
		    sel[strlen(s) - 1] = '\0';
		    push->po_type = PIN_OP_PUSH_STRING;
		    push->po_name = pin_namepool_atom(pwp, s + 1, TRUE);
		} else if (pin_op_set_number(cur, push, s) < 0) {
		    xmlFree(sel);
		    return;
		}
		xmlFree(sel);

		pin_op_t *emit = pin_op_new(cur, NULL);
		if (emit == NULL)
		    return;
		emit->po_type = PIN_OP_EMIT;
		continue;
	    }

	    if (kind == SELK_COMPLEX && pin_select_is_scalar_call(s)) {
		pin_op_t *push = pin_op_new(cur, NULL);
		if (push == NULL || pin_op_push_eval(cur, push, s) < 0) {
		    xmlFree(sel);
		    return;
		}
		xmlFree(sel);

		pin_op_t *emit = pin_op_new(cur, NULL);
		if (emit == NULL)
		    return;
		emit->po_type = PIN_OP_EMIT;
		continue;
	    }

	    /*
	     * Anything else is an XPath expression, copied from the stack.
	     * So is an attribute: COPY_OF's own path walk finds only
	     * child elements.
	     */
	    if (kind == SELK_COMPLEX || kind == SELK_ATTR) {
		pin_op_t *push = pin_op_new(cur, NULL);
		if (push == NULL || pin_op_push_eval(cur, push, s) < 0) {
		    xmlFree(sel);
		    return;
		}
		push->po_type = PIN_OP_EVAL_VALUE;
		xmlFree(sel);

		pin_op_t *copy = pin_op_new(cur, NULL);
		if (copy == NULL)
		    return;
		copy->po_type = PIN_OP_COPY_OF;
		copy->po_count = 1;
		continue;
	    }

	    pin_op_t *op = pin_op_new(cur, NULL);
	    if (op == NULL) {
		if (sel)
		    xmlFree(sel);
		return;
	    }
	    op->po_type = PIN_OP_COPY_OF;

	    if (kind == SELK_SELF) {
		op->po_name = pin_name_id_null_atom();   /* null = context node */
	    } else if (kind == SELK_VAR) {
		op->po_name = pin_namepool_atom(pwp, s, TRUE);  /* "$varname" */
	    } else {  /* SELK_DOWN */
		op->po_name = pin_namepool_atom(pwp, s, TRUE);
	    }

	    if (sel)
		xmlFree(sel);
	    continue;
	}

	if (pin_is_xsl(child, "value-of")) {
	    xmlChar *sel = xmlGetProp(child, (const xmlChar *) "select");
	    const char *s = sel ? (const char *) sel : ".";

	    pin_op_t *push = pin_op_new(cur, NULL);
	    if (push == NULL) {
		if (sel)
		    xmlFree(sel);
		return;
	    }

	    pin_keep_note(cur, s);
	    switch (pin_classify_select(s)) {
	    case SELK_EMPTY:
	    case SELK_SELF:
		push->po_type = PIN_OP_PUSH_TEXT;
		push->po_name = pin_namepool_atom(pwp, ".", TRUE);
		break;
	    case SELK_ATTR:
		push->po_type = PIN_OP_PUSH_ATTR;
		push->po_name = pin_namepool_atom(pwp, s + 1, TRUE);
		break;
	    case SELK_VAR:
		push->po_type = PIN_OP_LOAD_VAR;
		push->po_name = pin_namepool_atom(pwp, s + 1, TRUE);
		break;
	    case SELK_DOWN:
		push->po_type = PIN_OP_PUSH_TEXT;
		push->po_name = pin_namepool_atom(pwp, s, TRUE);
		break;
	    case SELK_LITERAL: {
		/* Strip the enclosing quotes in-place; sel is freed below */
		char q = s[0];
		size_t slen = strlen(s);
		if (slen >= 2 && sel[slen - 1] == q) {
		    sel[slen - 1] = '\0';
		    push->po_type = PIN_OP_PUSH_STRING;
		    push->po_name = pin_namepool_atom(pwp, s + 1, TRUE);
		}
		break;
	    }
	    case SELK_NUMBER:
		if (pin_op_set_number(cur, push, s) < 0) {
		    xmlFree(sel);
		    return;
		}
		break;
	    default:  /* SELK_COMPLEX */
		if (pin_op_push_eval(cur, push, s) < 0) {
		    if (sel)
			xmlFree(sel);
		    return;
		}
		break;
	    }
	    if (sel)
		xmlFree(sel);

	    pin_op_t *emit = pin_op_new(cur, NULL);
	    if (emit == NULL)
		return;
	    emit->po_type = PIN_OP_EMIT;
	    continue;
	}

	/*
	 * xsl:apply-templates: a select= is pushed as a node-set, as
	 * for-each does, and PIN_OP_APPLY pops it; without one, the
	 * op takes the context node's children.  xsl:sort children
	 * become the spec in po_name2.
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
	    if (sel) {
		const char *s = (const char *) sel;
		pin_op_t *push = pin_op_new(cur, NULL);
		if (push == NULL) {
		    xo_buf_cleanup(&spec);
		    xmlFree(sel);
		    return;
		}

		pin_keep_note(cur, s);
		if (pin_classify_select(s) == SELK_DOWN
			&& strpbrk(s, ".:") == NULL) {
		    push->po_type = PIN_OP_PUSH_NODES;
		    push->po_name = pin_namepool_atom(pwp, s, TRUE);
		} else if (pin_op_push_eval(cur, push, s) < 0) {
		    xo_buf_cleanup(&spec);
		    xmlFree(sel);
		    return;
		} else {
		    push->po_type = PIN_OP_EVAL_VALUE;
		}
	    }

	    pin_op_t *apply = pin_op_new(cur, NULL);
	    if (apply == NULL) {
		xo_buf_cleanup(&spec);
		if (sel)
		    xmlFree(sel);
		return;
	    }
	    apply->po_type = PIN_OP_APPLY;
	    apply->po_count = (sel ? PIN_APPLY_POP : PIN_APPLY_CHILDREN)
		| (nparam << PIN_APPLY_PARAM_SHIFT);
	    if (sel)
		xmlFree(sel);

	    xmlChar *mode = xmlGetProp(child, (const xmlChar *) "mode");
	    if (mode) {
		apply->po_name = pin_namepool_atom(pwp, (const char *) mode, TRUE);
		xmlFree(mode);
	    }
	    if (!xo_buf_is_empty(&spec)) {
		xo_buf_force_nul(&spec);
		apply->po_name2 = pin_namepool_atom(pwp, xo_buf_data(&spec, 0),
						    TRUE);
	    }
	    xo_buf_cleanup(&spec);

	    pin_compile_apply_builtin(cur->poc_rb);
	    continue;
	}

	/*
	 * xsl:if -> PUSH_* + PUSH_BOOL + IF + body + JUMP (join point).
	 *
	 *   IF  po_next -> [first body op]   po_alt -> JUMP
	 *   [body ops]  last po_next -> JUMP
	 *   JUMP po_next -> [continuation]
	 *
	 * The JUMP is allocated after the body so the cursor naturally
	 * chains the last body op to it.  IF.po_alt is backpatched here.
	 */
	if (pin_is_xsl(child, "if")) {
	    xmlChar *test = xmlGetProp(child, (const xmlChar *) "test");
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

	    pin_op_t *push_bool = pin_op_new(cur, NULL);
	    if (push_bool == NULL)
		return;
	    push_bool->po_type = PIN_OP_PUSH_BOOL;

	    pin_op_id_t bid_if;
	    pin_op_t *bip_if = pin_op_new(cur, &bid_if);
	    if (bip_if == NULL)
		return;
	    bip_if->po_type = PIN_OP_IF;

	    pin_compile_ops_r(child, cur);

	    pin_op_id_t bid_jump;
	    pin_op_t *bip_jump = pin_op_new(cur, &bid_jump);
	    if (bip_jump == NULL)
		return;
	    bip_jump->po_type = PIN_OP_JUMP;

	    bip_if->po_alt = bid_jump;
	    continue;
	}

	/*
	 * xsl:choose -> chain of (PUSH_* + PUSH_BOOL + IF + when-body + GOTO),
	 * optional JUMP + otherwise-body, and a final JUMP join point.
	 *
	 * Each IF.po_alt is backpatched to the next IF (false chain).
	 * The last IF.po_alt points to the otherwise entry or the join JUMP.
	 * All GOTO.po_alt fields are backpatched to the join JUMP.
	 */
	if (pin_is_xsl(child, "choose")) {
	    pin_op_id_t *gotos = NULL;
	    int n_gotos = 0, gotos_size = 0;
	    pin_op_id_t bid_last_if = pin_op_id_null_atom();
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

		cur->poc_src_line = (uint32_t) xmlGetLineNo(wc);
		/* Save nextp so we can recover the id of the first push op below */
		pin_op_id_t *saved_nextp = cur->poc_nextp;
		if (pin_op_push_for_test(cur, (const char *) test) == NULL) {
		    xmlFree(test);
		    return;
		}
		xmlFree(test);
		pin_op_id_t bid_when_start = *saved_nextp; /* id of the push op */

		pin_op_t *push_bool = pin_op_new(cur, NULL);
		if (push_bool == NULL)
		    return;
		push_bool->po_type = PIN_OP_PUSH_BOOL;

		pin_op_id_t bid_if;
		pin_op_t *bip_if = pin_op_new(cur, &bid_if);
		if (bip_if == NULL)
		    return;
		bip_if->po_type = PIN_OP_IF;

		/*
		 * Backpatch previous IF's false chain to the START of this
		 * when-branch evaluation (the push op), not to the IF itself.
		 * Jumping directly to the IF would skip the push and leave a
		 * stale value on the stack.
		 */
		if (!pin_op_id_is_null(bid_last_if)) {
		    pin_op_t *prev_if = pin_op_addr(cur->poc_rb, bid_last_if);
		    if (prev_if)
			prev_if->po_alt = bid_when_start;
		}
		bid_last_if = bid_if;

		pin_compile_ops_r(wc, cur);

		if (n_gotos >= gotos_size) {
		    int newsize = gotos_size ? gotos_size * 2 : 4;
		    pin_op_id_t *ng = xo_realloc(gotos, newsize * sizeof(*gotos));
		    if (ng == NULL) {
			xo_free(gotos);
			return;
		    }
		    gotos = ng;
		    gotos_size = newsize;
		}
		pin_op_id_t bid_goto;
		pin_op_t *bip_goto = pin_op_new(cur, &bid_goto);
		if (bip_goto == NULL) {
		    xo_free(gotos);
		    return;
		}
		bip_goto->po_type = PIN_OP_GOTO;
		gotos[n_gotos] = bid_goto;
		n_gotos += 1;
	    }

	    if (otherwise_node != NULL) {
		cur->poc_src_line = (uint32_t) xmlGetLineNo(otherwise_node);
		pin_op_id_t bid_oth;
		pin_op_t *bip_oth = pin_op_new(cur, &bid_oth);
		if (bip_oth == NULL)
		    return;
		bip_oth->po_type = PIN_OP_JUMP;

		if (!pin_op_id_is_null(bid_last_if)) {
		    pin_op_t *last_if = pin_op_addr(cur->poc_rb, bid_last_if);
		    if (last_if)
			last_if->po_alt = bid_oth;
		}
		pin_compile_ops_r(otherwise_node, cur);
	    }

	    pin_op_id_t bid_join;
	    pin_op_t *bip_join = pin_op_new(cur, &bid_join);
	    if (bip_join == NULL) {
		xo_free(gotos);
		return;
	    }
	    bip_join->po_type = PIN_OP_JUMP;

	    if (otherwise_node == NULL && !pin_op_id_is_null(bid_last_if)) {
		pin_op_t *last_if = pin_op_addr(cur->poc_rb, bid_last_if);
		if (last_if)
		    last_if->po_alt = bid_join;
	    }
	    for (int i = 0; i < n_gotos; i++) {
		pin_op_t *bip_g = pin_op_addr(cur->poc_rb, gotos[i]);
		if (bip_g)
		    bip_g->po_alt = bid_join;
	    }
	    xo_free(gotos);
	    continue;
	}

	if (pin_is_xsl(child, "for-each")) {
	    xmlChar *sel = xmlGetProp(child, (const xmlChar *) "select");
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
	    bool walk = (pin_classify_select(s) == SELK_DOWN
			 && strpbrk(s, ".:") == NULL);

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
	    if (walk) {
		for (const char *cp = s; *cp; cp++)
		    if (*cp != '/' && (cp == s || cp[-1] == '/'))
			item_depth += 1;
		if (cur->poc_keep) {
		    /* Note the path, as pin_keep_note would, but not whole */
		    const char *names[XO_REACH_NAMES_MAX];
		    int known = pin_keep_context(cur, names);
		    char *copy = (known == cur->poc_depth) ? strdup(s) : NULL;
		    char *rest = copy;
		    char *cp;

		    while (rest && (cp = strsep(&rest, "/")) != NULL) {
			if (*cp == '\0')
			    continue;
			if (known >= XO_REACH_NAMES_MAX)
			    break;
			names[known] = cp;
			known += 1;
		    }
		    item_kidx = pin_keep_add(cur->poc_keep, names, known,
					     copy == NULL);
		    free(copy);
		}
	    } else {
		pin_op_t *push = pin_op_new(cur, NULL);
		if (push == NULL || pin_op_push_eval(cur, push, s) < 0) {
		    xo_buf_cleanup(&spec);
		    xmlFree(sel);
		    return;
		}
		push->po_type = PIN_OP_EVAL_VALUE;
		item_depth = (cur->poc_level > 0) ? cur->poc_level : 0;
		item_kidx = cur->poc_klast;
	    }

	    /* A sort key is measured from the template, so keep the items */
	    if (cur->poc_keep && !xo_buf_is_empty(&spec))
		cur->poc_keep->pkb_nodes[item_kidx].pkn_all = true;

	    pin_op_t *fe = pin_op_new(cur, NULL);
	    if (fe == NULL) {
		xo_buf_cleanup(&spec);
		xmlFree(sel);
		continue;
	    }
	    fe->po_type = PIN_OP_FOR_EACH;
	    if (walk)
		fe->po_name = pin_namepool_atom(pwp, s, TRUE);
	    else
		fe->po_count = 1;
	    if (!xo_buf_is_empty(&spec)) {
		xo_buf_force_nul(&spec);
		fe->po_name2 = pin_namepool_atom(pwp, xo_buf_data(&spec, 0), TRUE);
	    }
	    xo_buf_cleanup(&spec);
	    xmlFree(sel);

	    /* Compile body into independent sub-sequence at fe->po_alt */
	    pin_op_cursor_t sub = {
		.poc_nextp    = &fe->po_alt,
		.poc_rb       = cur->poc_rb,
		.poc_src_file = cur->poc_src_file,
		.poc_src_line = cur->poc_src_line,
		.poc_complexity = 0,
		.poc_report   = cur->poc_report,
		.poc_global   = cur->poc_global,
		.poc_depth    = item_depth,
		.poc_doc_depth = cur->poc_doc_depth,
		.poc_calls    = cur->poc_calls,
		.poc_keep     = cur->poc_keep,
		.poc_kidx     = item_kidx,
	    };
	    pin_compile_ns_clone(&sub, cur);
	    pin_compile_ops_r(child, &sub);
	    free(sub.poc_ns_stack);

	    /* The body's reach is measured from the template's context */
	    cur->poc_reach |= sub.poc_reach;
	    if (sub.poc_complexity) {
		cur->poc_complexity |= sub.poc_complexity;
		fe->po_type = PIN_OP_NONE;
	    }
	    continue;
	}

	/*
	 * xsl:variable name="x" select="expr"  -- compile expr, emit STORE_VAR.
	 * xsl:variable name="x">text body</xsl:variable> -- push literal text.
	 * xsl:variable name="x">content</xsl:variable> -- build a fragment.
	 *
	 * An mvar's select is a slax:mvar-init() call; its initial value
	 * is the call's fourth argument.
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
	    xmlChar *mvar = xmlGetProp(child, (const xmlChar *) "mvarname");

	    /* An mvar's shadow ("slax-x") variable isn't needed here */
	    if (mvar && sel == NULL && child->children == NULL) {
		xmlFree(mvar);
		xmlFree(vname);
		continue;
	    }
	    if (mvar)
		xmlFree(mvar);

	    /* An mvar starts with its initial value, or else empty */
	    const char *expr = (const char *) sel;
	    char *init = NULL;
	    if (sel && strncmp(expr, "slax:mvar-init(", 15) == 0) {
		init = pin_compile_mvar_init(child, expr);
		expr = init;
	    }

	    int rc = 0;
	    if (expr && pin_classify_select(expr) == SELK_SELF) {
		/* The context node itself, so "$x/@a" can step from it */
		pin_keep_note(cur, expr);
		pin_op_t *push = pin_op_new(cur, NULL);
		if (push == NULL)
		    rc = -1;
		else
		    push->po_type = PIN_OP_PUSH_NODE;
	    } else if (expr) {
		if (pin_op_push_for_select(cur, expr) == NULL)
		    rc = -1;
	    } else if (pin_has_element_child(child)) {
		rc = pin_compile_build(child, cur);
	    } else {
		/*
		 * An mvar with no initial value is an empty string, as
		 * libslax makes it.
		 */
		rc = pin_compile_push_text(child, cur);
	    }

	    if (rc == 0)
		rc = pin_compile_store_var(cur, (const char *) vname,
					   PIN_OP_STORE_VAR);

	    free(init);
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
	    pin_name_id_t pnid = pin_namepool_atom(pwp, (const char *) pname, TRUE);
	    xmlChar *psel = xmlGetProp(child, (const xmlChar *) "select");

	    pin_op_t *load = pin_op_new(cur, NULL);
	    if (load == NULL) {
		xmlFree(pname);
		if (psel)
		    xmlFree(psel);
		return;
	    }
	    load->po_type = PIN_OP_LOAD_PARAM;
	    load->po_name = pnid;

	    /* IF + true-branch + GOTO + false-branch + JUMP */
	    pin_op_t *bip_bool = pin_op_new(cur, NULL);
	    if (bip_bool == NULL) {
		xmlFree(pname);
		xmlFree(psel);
		return;
	    }
	    bip_bool->po_type = PIN_OP_PUSH_BOOL;

	    pin_op_id_t bid_if;
	    pin_op_t *bip_if = pin_op_new(cur, &bid_if);
	    if (bip_if == NULL) {
		xmlFree(pname);
		xmlFree(psel);
		return;
	    }
	    bip_if->po_type = PIN_OP_IF;

	    /* True branch: param was provided, value is top of stack */
	    pin_op_t *store_true = pin_op_new(cur, NULL);
	    if (store_true == NULL) {
		xmlFree(pname);
		xmlFree(psel);
		return;
	    }
	    store_true->po_type = PIN_OP_STORE_VAR;
	    store_true->po_name = pnid;

	    pin_op_id_t bid_goto;
	    pin_op_t *bip_goto = pin_op_new(cur, &bid_goto);
	    if (bip_goto == NULL) {
		xmlFree(pname);
		xmlFree(psel);
		return;
	    }
	    bip_goto->po_type = PIN_OP_GOTO;

	    /* False branch: discard null, evaluate default, bind */
	    pin_op_t *discard = pin_op_new(cur, NULL);
	    if (discard == NULL) {
		xmlFree(pname);
		xmlFree(psel);
		return;
	    }
	    discard->po_type = PIN_OP_DISCARD;

	    /* The default is the select, else the body (maybe empty) */
	    if (psel == NULL || psel[0] == '\0') {
		int rc = pin_has_element_child(child)
		    ? pin_compile_build(child, cur)
		    : pin_compile_push_text(child, cur);
		if (rc < 0) {
		    xmlFree(pname);
		    if (psel)
			xmlFree(psel);
		    return;
		}
	    } else {
		const char *s = (const char *) psel;

		pin_op_t *push_def = pin_op_new(cur, NULL);
		if (push_def == NULL) {
		    xmlFree(pname);
		    xmlFree(psel);
		    return;
		}
		pin_keep_note(cur, s);
		switch (pin_classify_select(s)) {
		case SELK_LITERAL: {
		    /* Strip enclosing quotes in-place; psel is freed below */
		    char q = s[0];
		    size_t slen = strlen(s);
		    if (slen >= 2 && psel[slen - 1] == q) {
			psel[slen - 1] = '\0';
			push_def->po_type = PIN_OP_PUSH_STRING;
			push_def->po_name = pin_namepool_atom(pwp, s + 1, TRUE);
		    }
		    break;
		}
		case SELK_ATTR:
		    push_def->po_type = PIN_OP_PUSH_ATTR;
		    push_def->po_name = pin_namepool_atom(pwp, s + 1, TRUE);
		    break;
		case SELK_VAR:
		    push_def->po_type = PIN_OP_LOAD_VAR;
		    push_def->po_name = pin_namepool_atom(pwp, s + 1, TRUE);
		    break;
		case SELK_SELF:
		    push_def->po_type = PIN_OP_PUSH_TEXT;
		    push_def->po_name = pin_namepool_atom(pwp, ".", TRUE);
		    break;
		case SELK_DOWN:
		    push_def->po_type = PIN_OP_PUSH_NODES;
		    push_def->po_name = pin_namepool_atom(pwp, s, TRUE);
		    break;
		case SELK_NUMBER:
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

	    pin_op_t *store_def = pin_op_new(cur, NULL);
	    if (store_def == NULL) {
		xmlFree(pname);
		xmlFree(psel);
		return;
	    }
	    store_def->po_type = PIN_OP_STORE_VAR;
	    store_def->po_name = pnid;

	    pin_op_id_t bid_join;
	    pin_op_t *bip_join = pin_op_new(cur, &bid_join);
	    if (bip_join == NULL) {
		xmlFree(pname);
		xmlFree(psel);
		return;
	    }
	    bip_join->po_type = PIN_OP_JUMP;

	    /*
	     * Backpatch branches:
	     *   IF.po_alt   -> DISCARD (false branch: param not provided)
	     *   GOTO.po_alt -> JUMP (join after true branch)
	     * bip_goto->po_next was set when DISCARD was allocated above.
	     */
	    (void) bid_if;
	    bip_if->po_alt   = bip_goto->po_next;
	    bip_goto->po_alt = bid_join;

	    xmlFree(pname);
	    if (psel)
		xmlFree(psel);
	    continue;
	}

	/*
	 * xsl:call-template name="x" -- possibly with xsl:with-param children.
	 * Compile each with-param as: [value expr] + WITH_PARAM("name").
	 * Then emit CALL("x") with po_count = number of with-param children.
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

	    pin_op_t *call_op = pin_op_new(cur, NULL);
	    if (call_op == NULL) {
		xmlFree(tname);
		return;
	    }
	    call_op->po_type  = PIN_OP_CALL;
	    call_op->po_name  = pin_namepool_atom(pwp, (const char *) tname, TRUE);
	    call_op->po_count = nparam;
	    pin_rulebook_pending_call_add(cur->poc_rb, call_op->po_name,
					 cur->poc_src_file, cur->poc_src_line);
	    if (cur->poc_calls)
		pin_call_reach(cur, child, call_op->po_name, tname);
	    xmlFree(tname);
	    continue;
	}

	/* xsl:element -> [optional push] + ELEMENT_OPEN + body + ELEMENT_CLOSE */
	if (pin_is_xsl(child, "element")) {
	    xmlChar *ename = xmlGetProp(child, (const xmlChar *) "name");
	    if (ename == NULL) {
		pin_warn(child, "xsl:element: missing name attribute");
		continue;
	    }
	    const char *estr = (const char *) ename;
	    pin_name_id_t tag_id = pin_name_id_null_atom();
	    if (strchr(estr, '{') == NULL) {
		/* Literal name: store directly in ELEMENT_OPEN, no push needed */
		tag_id = pin_namepool_atom(pwp, estr, TRUE);
	    } else {
		/* AVT name: push it; ELEMENT_OPEN (null tag_id) pops it */
		pin_op_t *ps = pin_op_new(cur, NULL);
		if (ps == NULL || pin_op_push_avt_value(cur, ps, estr) < 0) {
		    xmlFree(ename);
		    return;
		}
	    }
	    pin_op_t *open_op = pin_op_new(cur, NULL);
	    if (open_op == NULL) {
		xmlFree(ename);
		return;
	    }
	    open_op->po_type = PIN_OP_ELEMENT_OPEN;
	    open_op->po_name = tag_id;
	    pin_compile_ops_r(child, cur);
	    pin_op_t *close_op = pin_op_new(cur, NULL);
	    if (close_op == NULL) {
		xmlFree(ename);
		return;
	    }
	    close_op->po_type = PIN_OP_ELEMENT_CLOSE;
	    xmlFree(ename);
	    continue;
	}

	/* xsl:attribute -> value expr on stack + EMIT_ATTRIB(name) */
	if (pin_is_xsl(child, "attribute")) {
	    xmlChar *aname = xmlGetProp(child, (const xmlChar *) "name");
	    if (aname == NULL) {
		pin_warn(child, "xsl:attribute: missing name attribute");
		continue;
	    }
	    /* A computed name (an AVT) is pushed under the value */
	    bool avt_name = (strchr((const char *) aname, '{') != NULL);
	    if (avt_name) {
		pin_op_t *np = pin_op_new(cur, NULL);
		if (np == NULL
			|| pin_op_push_avt_value(cur, np,
						 (const char *) aname) < 0) {
		    xmlFree(aname);
		    return;
		}
	    }

	    /*
	     * The value is the string value of the body: text alone is
	     * pushed as it is, anything else is built as a fragment.
	     */
	    int rc = pin_has_element_child(child)
		    ? pin_compile_build(child, cur)
		    : pin_compile_push_text(child, cur);
	    if (rc < 0) {
		xmlFree(aname);
		return;
	    }

	    pin_op_t *ea_op = pin_op_new(cur, NULL);
	    if (ea_op == NULL) {
		xmlFree(aname);
		return;
	    }
	    ea_op->po_type = PIN_OP_EMIT_ATTRIB;
	    ea_op->po_name = avt_name ? pin_name_id_null_atom()
		: pin_namepool_atom(pwp, (const char *) aname, TRUE);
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
		pin_op_t *push = pin_op_new(cur, NULL);
		if (push == NULL) {
		    xo_buf_cleanup(&tbuf);
		    return;
		}
		push->po_type = PIN_OP_PUSH_STRING;
		push->po_name = pin_namepool_atom(pwp, xo_buf_data(&tbuf, 0), TRUE);

		pin_op_t *emit = pin_op_new(cur, NULL);
		if (emit == NULL) {
		    xo_buf_cleanup(&tbuf);
		    return;
		}
		emit->po_type = PIN_OP_EMIT;
	    }
	    xo_buf_cleanup(&tbuf);
	    continue;
	}

	/* xsl:copy -> PIN_OP_COPY_OPEN + children + PIN_OP_ELEMENT_CLOSE */
	if (pin_is_xsl(child, "copy")) {
	    pin_op_t *op = pin_op_new(cur, NULL);
	    if (op == NULL)
		return;
	    op->po_type = PIN_OP_COPY_OPEN;
	    pin_compile_ops_r(child, cur);
	    pin_op_t *cop = pin_op_new(cur, NULL);
	    if (cop == NULL)
		return;
	    cop->po_type = PIN_OP_ELEMENT_CLOSE;
	    continue;
	}

	/* xsl:message -> PIN_OP_MESSAGE_OPEN + children + PIN_OP_MESSAGE_CLOSE */
	if (pin_is_xsl(child, "message")) {
	    xmlChar *term = xmlGetProp(child, (const xmlChar *) "terminate");
	    pin_op_t *op = pin_op_new(cur, NULL);
	    if (op != NULL)
		op->po_type = PIN_OP_MESSAGE_OPEN;
	    pin_compile_ops_r(child, cur);
	    pin_op_t *cop = pin_op_new(cur, NULL);
	    if (cop != NULL) {
		cop->po_type = PIN_OP_MESSAGE_CLOSE;
		if (term && xmlStrcmp(term, (const xmlChar *) "yes") == 0)
		    cop->po_name = pin_namepool_atom(pwp, "yes", TRUE);
	    }
	    if (term)
		xmlFree(term);
	    continue;
	}

	/* xsl:comment -> PIN_OP_COMMENT_OPEN + children + PIN_OP_COMMENT_CLOSE */
	if (pin_is_xsl(child, "comment")) {
	    pin_op_t *op = pin_op_new(cur, NULL);
	    if (op != NULL)
		op->po_type = PIN_OP_COMMENT_OPEN;
	    pin_compile_ops_r(child, cur);
	    pin_op_t *cop = pin_op_new(cur, NULL);
	    if (cop != NULL)
		cop->po_type = PIN_OP_COMMENT_CLOSE;
	    continue;
	}

	/* xsl:processing-instruction -> PIN_OP_PI_OPEN + children + PIN_OP_PI_CLOSE */
	if (pin_is_xsl(child, "processing-instruction")) {
	    xmlChar *piname = xmlGetProp(child, (const xmlChar *) "name");
	    pin_op_t *op = pin_op_new(cur, NULL);
	    if (op != NULL) {
		op->po_type = PIN_OP_PI_OPEN;
		if (piname && piname[0])
		    op->po_name = pin_namepool_atom(pwp,
						    (const char *) piname, TRUE);
	    }
	    if (piname)
		xmlFree(piname);
	    pin_compile_ops_r(child, cur);
	    pin_op_t *cop = pin_op_new(cur, NULL);
	    if (cop != NULL)
		cop->po_type = PIN_OP_PI_CLOSE;
	    continue;
	}

	/*
	 * xsl:number value="expr" -> [push value] + PIN_OP_NUMBER.  The
	 * format, grouping-separator and grouping-size go in po_name2,
	 * split by newlines.  Numbering by position (no value) isn't
	 * supported.
	 */
	if (pin_is_xsl(child, "number")) {
	    xmlChar *val = xmlGetProp(child, (const xmlChar *) "value");
	    if (val == NULL || val[0] == '\0') {
		pin_warn(child, "xsl:number: only value= is supported");
		if (val)
		    xmlFree(val);
		continue;
	    }

	    pin_op_t *push = pin_op_push_for_select(cur, (const char *) val);
	    xmlFree(val);
	    if (push == NULL)
		return;

	    static const char *props[] = { "format", "grouping-separator",
					   "grouping-size" };
	    xo_buffer_t spec;
	    xo_buf_init(&spec);
	    for (int i = 0; i < 3; i++) {
		xmlChar *pval = xmlGetProp(child, (const xmlChar *) props[i]);
		if (i > 0)
		    xo_buf_append(&spec, "\n", 1);
		if (pval) {
		    xo_buf_append_str(&spec, (const char *) pval);
		    xmlFree(pval);
		}
	    }
	    xo_buf_force_nul(&spec);

	    pin_op_t *op = pin_op_new(cur, NULL);
	    if (op != NULL) {
		op->po_type = PIN_OP_NUMBER;
		op->po_name2 = pin_namepool_atom(pwp, xo_buf_data(&spec, 0),
						 TRUE);
	    }
	    xo_buf_cleanup(&spec);
	    if (op == NULL)
		return;
	    continue;
	}

	/* Other xsl:* instructions not yet handled */
	if (pin_is_xsl(child, NULL)) {
	    pin_warn(child, "xsl:%s: element not supported", child->name);
	    continue;
	}

	/*
	 * An extension element pin doesn't run (redirect:write, say) is
	 * an instruction, so copying it as a literal would be silently
	 * wrong.  One nothing provides is copied, as libxslt does.  A
	 * trial compile only notes it, and the real compile reports it.
	 */
	if (pin_is_extension_element(child)
		&& pin_filter_has_element((const char *) child->name,
					  (const char *) child->ns->href)) {
	    if (cur->poc_report)
		pin_error(cur->poc_rb, child,
			  "%s%s%s: extension element not supported",
			  child->ns->prefix ? (const char *) child->ns->prefix
			  : "", child->ns->prefix ? ":" : "",
			  (const char *) child->name);
	    else
		cur->poc_complexity |= (1ULL << PIN_OP_COMPLEX_EXPR);
	    continue;
	}

	/* Literal element: EMIT_OPEN, recurse into children, EMIT_CLOSE */
	{
	    pin_name_id_t tag_id = pin_namepool_atom(pwp,
		    (const char *) child->name, TRUE);

	    pin_op_t *open_op = pin_op_new(cur, NULL);
	    if (open_op == NULL)
		return;
	    open_op->po_type = PIN_OP_EMIT_OPEN;
	    open_op->po_name = tag_id;
	    open_op->po_prefix = pin_compile_lre_prefix(pwp, child);

	    /*
	     * Capture namespace declarations and attributes, keeping
	     * their order.  The declarations and static attrs before the
	     * first AVT go in open_op->po_name2.  From the first AVT on,
	     * each attr is a push (PUSH_STRING, or the AVT's value) and an
	     * EMIT_ATTRIB after EMIT_OPEN.  po_count is set to 1 on EMIT_OPEN
	     * when those follow, so that pin_op_emit_open forces
	     * PIA_SAVE_ATTRIB mode.
	     */
	    {
		xo_buffer_t abuf;
		xo_buf_init(&abuf);
		bool has_avt = false;
		xmlAttrPtr first_avt = NULL;

		pin_compile_lre_ns(child, &abuf);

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
		    pin_compile_append_attrib(&abuf, pin_namepool_string(pwp,
					pin_compile_attrib_name(pwp, ap)), aval);
		}
		if (!xo_buf_is_empty(&abuf)) {
		    xo_buf_force_nul(&abuf);
		    open_op->po_name2 = pin_namepool_atom(pwp,
						 xo_buf_data(&abuf, 0), TRUE);
		}
		if (has_avt)
		    open_op->po_count = 1;
		xo_buf_cleanup(&abuf);

		/* Emit a push and EMIT_ATTRIB for each attr from the first AVT */
		if (has_avt) {
		    for (xmlAttrPtr ap = first_avt; ap; ap = ap->next) {
			if (pin_is_xsl_attrib(ap))
			    continue;

			const char *aval = (ap->children && ap->children->content)
			    ? (const char *) ap->children->content : "";
			pin_name_id_t aname_id = pin_namepool_atom(pwp,
							(const char *) ap->name, TRUE);

			pin_op_t *push_op = pin_op_new(cur, NULL);
			if (push_op == NULL)
			    return;

			if (pin_op_push_avt_value(cur, push_op, aval) < 0)
			    return;

			pin_op_t *attr_op = pin_op_new(cur, NULL);
			if (attr_op == NULL)
			    return;
			attr_op->po_type = PIN_OP_EMIT_ATTRIB;
			attr_op->po_name = aname_id;
			if (ap->ns && ap->ns->prefix) {
			    attr_op->po_prefix = pin_namepool_atom(pwp,
					(const char *) ap->ns->prefix, TRUE);
			    attr_op->po_name2 = pin_namepool_atom(pwp,
					(const char *) ap->ns->href, TRUE);
			}
		    }
		}
	    }

	    pin_compile_ops_r(child, cur);

	    pin_op_t *close_op = pin_op_new(cur, NULL);
	    if (close_op == NULL)
		return;
	    close_op->po_type = PIN_OP_EMIT_CLOSE;
	    close_op->po_name = tag_id;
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
 * 'doc_depth' is the context's depth in the document, or -1 if unknown.
 * 'keep', if non-NULL, collects what a loop body reads below its item.
 * Returns the id of the first op, or the null id for an empty body.
 */
static pin_op_id_t
pin_compile_ops (xmlNodePtr body_node, pin_rulebook_t *rb,
		      pin_name_id_t src_file_id, uint64_t *complexity_out,
		      xo_eval_reach_t *reach_out, int report, int doc_depth,
		      pin_keep_build_t *keep)
{
    pin_op_id_t head = pin_op_id_null_atom();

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
	.poc_src_file = src_file_id,
	.poc_src_line = 0,
	.poc_complexity = 0,
	.poc_report = report,
	.poc_doc_depth = doc_depth,
	.poc_calls = report ? NULL : &calls,
	.poc_keep = keep,
    };

    uint32_t seeded = pin_compile_ns_seed(body_node, &cur);
    pin_compile_ops_r(body_node, &cur);
    if (seeded)
	pin_compile_ns_pop(&cur, seeded);
    free(cur.poc_ns_stack);
    free(calls.pcs_name);
    free(calls.pcs_kidx);
    free(calls.pcs_depth);

    if (complexity_out)
	*complexity_out = cur.poc_complexity;
    if (reach_out)
	*reach_out = cur.poc_reach;
    return head;
}

/*
 * Compute the default priority for a single (already-split) match pattern.
 * Rules from XSLT spec section 5.5, applied in order:
 *   No special chars         -> QName or NCName -> 0.0
 *   Exactly "*"              -> -0.5
 *   NCName:*                 -> -0.25
 *   text(), comment(), etc.  -> -0.5
 *   Everything else          -> 0.5
 */
static float
pin_default_priority (const char *match_str)
{
    /* Bare QName or NCName: no special characters at all */
    if (strpbrk(match_str, "/@[]*.:|(") == NULL)
	return 0.0f;

    /* Exactly "*" */
    if (strcmp(match_str, "*") == 0)
	return -0.5f;

    /* NCName:* -- one colon, ends with ":*", no other special chars before colon */
    const char *colon = strchr(match_str, ':');
    if (colon && strcmp(colon, ":*") == 0) {
	size_t pre = (size_t)(colon - match_str);
	if (pre > 0 && strpbrk(match_str, "/@[]*.(|") == NULL)
	    return -0.25f;
    }

    /* Node-type tests */
    if (strncmp(match_str, "text(", 5) == 0
	    || strncmp(match_str, "comment(", 8) == 0
	    || strncmp(match_str, "node(", 5) == 0
	    || strncmp(match_str, "processing-instruction(", 23) == 0)
	return -0.5f;

    return 0.5f;
}

/*
 * Does a pattern predicate's text need the element's place among its
 * siblings?  A number, position() or last() does.
 */
static bool
pin_match_pred_positional (const char *pred, size_t len)
{
    while (len > 0 && isspace((unsigned char) *pred)) {
	pred += 1;
	len -= 1;
    }
    while (len > 0 && isspace((unsigned char) pred[len - 1]))
	len -= 1;

    bool number = (len > 0);
    for (size_t i = 0; i < len; i++)
	if (!isdigit((unsigned char) pred[i]) && pred[i] != '.')
	    number = false;
    if (number)
	return true;

    char buf[len + 1];
    memcpy(buf, pred, len);
    buf[len] = '\0';
    return strstr(buf, "position()") != NULL || strstr(buf, "last()") != NULL;
}

/*
 * The node tests a pattern step may use, and what each matches
 */
#define PIN_NT_NONE	0	/* A name test (or not a step) */
#define PIN_NT_NODE	1	/* node(): elements, and text and the rest */
#define PIN_NT_OTHER	2	/* text(), comment(), processing-instruction() */

/*
 * The node test that a pattern step (without "child::") starts with,
 * with *lenp set to the test's length, up to its ")".
 */
static int
pin_match_node_test (const char *step, size_t len, size_t *lenp)
{
    static const struct {
	const char *pnt_name;
	int pnt_kind;
    } tests[] = {
	{ "node", PIN_NT_NODE },
	{ "text", PIN_NT_OTHER },
	{ "comment", PIN_NT_OTHER },
	{ "processing-instruction", PIN_NT_OTHER },
	{ NULL, 0 }
    };

    for (int i = 0; tests[i].pnt_name; i++) {
	size_t nlen = strlen(tests[i].pnt_name);
	if (len <= nlen || strncmp(step, tests[i].pnt_name, nlen) != 0)
	    continue;

	size_t j = nlen;
	while (j < len && isspace((unsigned char) step[j]))
	    j += 1;
	if (j >= len || step[j] != '(')
	    continue;

	/* processing-instruction() may name a target; quotes have no ")" */
	const char *close = memchr(step + j, ')', len - j);
	if (close == NULL)
	    return PIN_NT_NONE;

	*lenp = (size_t) (close - step) + 1;
	return tests[i].pnt_kind;
    }

    return PIN_NT_NONE;
}

/*
 * Find the last step of one pattern alternative: the text after its
 * last "/" outside brackets, parens and quotes.  Returns its offset.
 */
static size_t
pin_match_last_step (const char *alt, size_t len)
{
    size_t last = 0;
    int depth = 0;
    char quote = 0;

    for (size_t i = 0; i < len; i++) {
	char ch = alt[i];
	if (quote) {
	    if (ch == quote)
		quote = 0;
	} else if (ch == '\'' || ch == '"')
	    quote = ch;
	else if (ch == '[' || ch == '(')
	    depth += 1;
	else if ((ch == ']' || ch == ')') && depth > 0)
	    depth -= 1;
	else if (ch == '/' && depth == 0)
	    last = i + 1;
    }

    return last;
}

/*
 * The node test that ends one pattern alternative, as PIN_NT_*.  On
 * PIN_NT_*, *offp and *lenp give the test's place in "alt".
 */
static int
pin_match_alt_node_test (const char *alt, size_t len, size_t *offp,
			 size_t *lenp)
{
    size_t off = pin_match_last_step(alt, len);

    while (off < len && isspace((unsigned char) alt[off]))
	off += 1;
    if (len - off > 7 && strncmp(alt + off, "child::", 7) == 0)
	off += 7;

    *offp = off;
    return pin_match_node_test(alt + off, len - off, lenp);
}

/*
 * Build, in xbp, the part of a match pattern that the live mode filter
 * can take.  The filter sees only elements, so an alternative ending in
 * text() (or comment() or processing-instruction()) is left out, and one
 * ending in node() goes in with "*" in its place.  Returns the number
 * of alternatives put in xbp.
 */
static int
pin_match_filter_pattern (xo_buffer_t *xbp, const char *pattern)
{
    int count = 0;
    int depth = 0;
    char quote = 0;
    const char *start = pattern;

    for (const char *cp = pattern; ; cp++) {
	char ch = *cp;
	if (ch != '\0' && quote) {
	    if (ch == quote)
		quote = 0;
	    continue;
	}

	if (ch == '\'' || ch == '"') {
	    quote = ch;
	    continue;
	}
	if (ch == '[' || ch == '(') {
	    depth += 1;
	    continue;
	}
	if ((ch == ']' || ch == ')') && depth > 0) {
	    depth -= 1;
	    continue;
	}
	if (ch != '\0' && (ch != '|' || depth != 0))
	    continue;

	size_t len = (size_t) (cp - start);
	size_t off = 0, tlen = 0;
	int kind = pin_match_alt_node_test(start, len, &off, &tlen);
	if (kind != PIN_NT_OTHER) {
	    if (count > 0)
		xo_buf_append_str(xbp, " | ");
	    if (kind == PIN_NT_NODE) {
		xo_buf_append(xbp, start, off);
		xo_buf_append_str(xbp, "*");
		xo_buf_append(xbp, start + off + tlen, len - off - tlen);
	    } else {
		xo_buf_append(xbp, start, len);
	    }
	    count += 1;
	}

	if (ch == '\0')
	    break;
	start = cp + 1;
    }

    xo_buf_append(xbp, "", 1);
    return count;
}

/*
 * Register a match pattern with the live mode filter.  The filter sees
 * only elements: a pattern made only of text() (or comment() or
 * processing-instruction()) alternatives is left to apply-templates.
 * node() and "*" have the same default priority, so the rewritten
 * pattern keeps it.  With no priority= (priority is NAN), each "|"
 * alternative is registered on its own with its own default priority,
 * as XSLT says.  Returns -1 on failure.
 */
static int
pin_compile_mode_register (pin_rulebook_t *rb, const char *match_str,
			   pin_name_id_t mode_id, pin_rule_id_t rid,
			   float priority, int16_t import_prec)
{
    xo_buffer_t fxb;
    int rc = 0;

    xo_buf_init(&fxb);

    if (!isnan((double) priority)) {
	if (pin_match_filter_pattern(&fxb, match_str) > 0)
	    rc = pin_rulebook_mode_register(rb, mode_id, fxb.xb_bufp, rid,
					    priority, import_prec);
	xo_buf_cleanup(&fxb);
	return rc;
    }

    char *buf = strdup(match_str);
    if (buf == NULL) {
	xo_buf_cleanup(&fxb);
	return -1;
    }

    /* Split at top-level "|", minding brackets, parens and quotes */
    int depth = 0;
    char quote = '\0';
    char *start = buf;
    for (char *cp = buf; rc >= 0; cp++) {
	char c = *cp;
	if (quote) {
	    if (c == quote)
		quote = '\0';
	    else if (c == '\0')
		break;
	    continue;
	}

	if (c == '\'' || c == '"')
	    quote = c;
	else if (c == '[' || c == '(')
	    depth += 1;
	else if ((c == ']' || c == ')') && depth > 0)
	    depth -= 1;
	else if ((c == '|' && depth == 0) || c == '\0') {
	    *cp = '\0';
	    while (*start == ' ' || *start == '\t')
		start += 1;

	    fxb.xb_curp = fxb.xb_bufp;
	    if (pin_match_filter_pattern(&fxb, start) > 0)
		rc = pin_rulebook_mode_register(rb, mode_id, fxb.xb_bufp, rid,
						pin_default_priority(start),
						import_prec);
	    if (c == '\0')
		break;
	    start = cp + 1;
	}
    }

    free(buf);
    xo_buf_cleanup(&fxb);
    return rc;
}

/*
 * Check one pattern step (a name or node test, and its predicates) and
 * append it to xbp after "axis".  Returns NULL, or why the step can't
 * be used.
 */
static const char *
pin_match_step (xo_buffer_t *xbp, const char *axis, const char *step,
		size_t len, bool *positionalp)
{
    if (strncmp(step, "child::", 7) == 0) {
	step += 7;
	len -= 7;
    }

    size_t name_len = 0;
    bool node_test = (pin_match_node_test(step, len, &name_len)
		      != PIN_NT_NONE);
    if (!node_test) {
	while (name_len < len && step[name_len] != '[')
	    name_len += 1;
    }

    if (name_len == 0)
	return "an empty step";
    if (step[0] == '@' || memmem(step, name_len, "::", 2) != NULL)
	return "an axis other than child";
    if (!node_test && memchr(step, '(', name_len) != NULL)
	return "a node-type test or function";

    /* Each predicate: find its close, minding quotes and nesting */
    bool positional = false;
    for (size_t i = name_len; i < len; ) {
	if (step[i] != '[')
	    return "text after a predicate";

	size_t start = i + 1;
	int depth = 1;
	char quote = 0;
	for (i = start; i < len && depth > 0; i++) {
	    char ch = step[i];
	    if (quote) {
		if (ch == quote)
		    quote = 0;
	    } else if (ch == '\'' || ch == '"')
		quote = ch;
	    else if (ch == '[')
		depth += 1;
	    else if (ch == ']')
		depth -= 1;
	}
	if (depth != 0)
	    return "an unclosed predicate";
	if (pin_match_pred_positional(step + start, i - 1 - start))
	    positional = true;
    }

    xo_buf_append(xbp, axis, strlen(axis));
    if (!positional) {
	xo_buf_append(xbp, step, len);
	return NULL;
    }

    /*
     * A position counts among the parent's children, so the node
     * matches if it's one of the step taken from its parent:
     * "t[2]" becomes "t[count(. | ../t[2]) = count(../t[2])]".
     */
    *positionalp = true;
    xo_buf_append(xbp, step, name_len);
    xo_buf_append_str(xbp, "[count(. | ../");
    xo_buf_append(xbp, step, len);
    xo_buf_append_str(xbp, ") = count(../");
    xo_buf_append(xbp, step, len);
    xo_buf_append_str(xbp, ")]");
    return NULL;
}

/*
 * Rewrite a match pattern as a boolean expression that runs with the
 * candidate element as its context: the last step is tested on self,
 * and each step to its left on the parent ("/") or an ancestor ("//").
 * An absolute pattern's topmost step must be the document element.
 * *positionalp is set if a step has a positional predicate.
 * Returns NULL, or why the pattern can't be used.
 */
static const char *
pin_match_xpath (xo_buffer_t *xbp, const char *pattern, bool *positionalp)
{
    enum { PIN_MATCH_MAX_STEPS = 64 };
    const char *steps[PIN_MATCH_MAX_STEPS];
    size_t lens[PIN_MATCH_MAX_STEPS];
    bool descend[PIN_MATCH_MAX_STEPS]; /* "//" before step i */
    uint32_t count = 0;

    const char *cp = pattern;
    bool absolute = false;
    bool lead_descend = false;
    if (cp[0] == '/') {
	absolute = true;
	cp += 1;
	if (cp[0] == '/') {
	    lead_descend = true;
	    cp += 1;
	}
    }

    bool sep_descend = false;
    while (*cp) {
	if (count >= PIN_MATCH_MAX_STEPS)
	    return "too many steps";

	const char *start = cp;
	int depth = 0;
	char quote = 0;
	for (; *cp; cp++) {
	    if (quote) {
		if (*cp == quote)
		    quote = 0;
	    } else if (*cp == '\'' || *cp == '"')
		quote = *cp;
	    else if (*cp == '[')
		depth += 1;
	    else if (*cp == ']')
		depth -= 1;
	    else if (*cp == '/' && depth == 0)
		break;
	}

	steps[count] = start;
	lens[count] = (size_t) (cp - start);
	descend[count] = sep_descend;
	count += 1;

	sep_descend = false;
	if (*cp == '/') {
	    cp += 1;
	    if (*cp == '/') {
		sep_descend = true;
		cp += 1;
	    }
	    if (*cp == '\0')
		return "a trailing \"/\"";
	}
    }

    if (count == 0)
	return "no steps";

    xo_buf_append_str(xbp, "boolean(");
    for (uint32_t i = count; i > 0; i--) {
	const char *axis = "self::";
	if (i != count)
	    axis = descend[i] ? "/ancestor::" : "/parent::";

	const char *why = pin_match_step(xbp, axis, steps[i - 1],
					 lens[i - 1], positionalp);
	if (why)
	    return why;
    }

    if (absolute && !lead_descend)
	xo_buf_append_str(xbp, "[not(parent::*)]");
    xo_buf_append_str(xbp, ")");
    xo_buf_append(xbp, "", 1);
    return NULL;
}

/*
 * Add the bindings in scope at 'np' to the map the pattern filters use
 * for function calls, outer ones first so inner ones win.
 */
static void
pin_compile_pattern_ns (pin_rulebook_t *rb, xmlNodePtr np)
{
    if (np == NULL || np->type != XML_ELEMENT_NODE)
	return;

    pin_compile_pattern_ns(rb, np->parent);

    for (xmlNsPtr ns = np->nsDef; ns; ns = ns->next) {
	if (ns->prefix == NULL || ns->href == NULL)
	    continue;
	pin_rulebook_pattern_ns_add(rb,
		pin_namepool_atom(rb->prb_workspace,
				  (const char *) ns->prefix, TRUE),
		pin_namepool_atom(rb->prb_workspace,
				  (const char *) ns->href, TRUE));
    }
}

/*
 * Does a pattern hold a prefixed name ("p:foo", "p:*", "@p:x")?  A
 * single colon outside quotes is one; "::" is an axis, and a name
 * followed by "(" is a function call ("my:big(@n)").
 */
static bool
pin_match_has_prefix (const char *pattern)
{
    char quote = '\0';

    for (const char *cp = pattern; *cp; cp++) {
	if (quote) {
	    if (*cp == quote)
		quote = '\0';
	} else if (*cp == '\'' || *cp == '"') {
	    quote = *cp;
	} else if (*cp == ':') {
	    if (cp[1] == ':') {
		cp += 1;
		continue;
	    }

	    const char *ep = cp + 1;
	    while (isalnum((unsigned char) *ep) || *ep == '_' || *ep == '-'
		   || *ep == '.')
		ep += 1;
	    while (*ep == ' ' || *ep == '\t' || *ep == '\n')
		ep += 1;
	    if (*ep != '(')
		return true;
	}
    }

    return false;
}

/*
 * Compile a match pattern that isn't a bare name into the rulebook's
 * pattern list, so op dispatch's apply-templates can find it.  One that
 * can't be used gets a warning; the filter still streams it.
 */
static void
pin_compile_match_pat (pin_rulebook_t *rb, xmlNodePtr tmpl,
		       const char *pattern, pin_name_id_t mode_id,
		       pin_rule_id_t rid, float priority, int16_t import_prec)
{
    xo_buffer_t xb;
    xo_buf_init(&xb);

    bool positional = false;
    const char *why = pin_match_xpath(&xb, pattern, &positional);
    if (why) {
	pin_warn(tmpl, "xsl:template match \"%s\": %s isn't supported "
		 "for apply-templates in a retained subtree", pattern, why);
	pin_rule_t *prp = pin_rulebook_rule(rb, rid);
	if (prp)
	    prp->pr_flags |= PRF_TREE_PAT_FAIL;
	xo_buf_cleanup(&xb);
	return;
    }

    /* The bindings in scope at the template, inner ones last */
    uint32_t ns_count = 0;
    for (xmlNodePtr np = tmpl; np; np = np->parent)
	for (xmlNsPtr ns = np->nsDef; ns; ns = ns->next)
	    ns_count += 1;

    pin_ns_map_t ns_map[ns_count ?: 1];
    uint32_t ns_cur = ns_count;
    for (xmlNodePtr np = tmpl; np; np = np->parent) {
	uint32_t first = ns_cur;
	for (xmlNsPtr ns = np->nsDef; ns; ns = ns->next)
	    first -= 1;

	uint32_t slot = first;
	for (xmlNsPtr ns = np->nsDef; ns; ns = ns->next) {
	    ns_map[slot].pnm_prefix = ns->prefix
		? pin_namepool_atom(rb->prb_workspace,
				    (const char *) ns->prefix, TRUE)
		: pin_name_id_null_atom();
	    ns_map[slot].pnm_uri = ns->href
		? pin_namepool_atom(rb->prb_workspace,
				    (const char *) ns->href, TRUE)
		: pin_name_id_null_atom();
	    slot += 1;
	}
	ns_cur = first;
    }

    uint32_t prog = 0;
    xo_filter_t *xfp = pin_rulebook_get_eval_filter(rb);
    ssize_t root = xfp ? xo_filter_parse_expr(NULL, xfp, xb.xb_bufp) : -1;
    if (root < 0) {
	why = "an expression that doesn't parse";

    } else {
	struct xo_xparse_data_s *xdp = xo_filter_xparse_data(NULL, xfp);
	const char *reach_why = NULL;
	xo_eval_reach_t reach = xo_eval_reach(xdp, root, TRUE, &reach_why,
					      NULL, NULL);
	/* A positional step's rewrite reads its siblings; said below */
	if ((reach & XO_REACH_OTHER) && !positional) {
	    pin_warn(tmpl, "xsl:template match \"%s\": a predicate "
		     "reaches outside the element's subtree and ancestors "
		     "(%s); the whole input will be buffered", pattern,
		     reach_why ? reach_why : "unknown");
	    rb->prb_retain_all = true;
	}

	xo_filter_data_t *dp = xo_filter_get_data_ptr(xfp);
	xo_filter_data_ops_t *ops = xo_filter_get_data_ops(xfp);
	pin_filter_set_compile_ns(xfp, ns_map, ns_count);
	pin_filter_clear_compile_error();
	xo_eval_prog_t *progp = xo_eval_compile(xdp, root, dp, ops);
	if (progp == NULL) {
	    why = "an expression that doesn't compile";

	} else {
	    uint32_t idx = pin_rulebook_eval_prog_add(rb, progp,
						      ns_map, ns_count);
	    if (idx == UINT32_MAX)
		xo_eval_prog_destroy(progp);
	    else
		prog = idx + 1;
	}
    }

    /* The live filter can't count an element's siblings */
    if (positional && why == NULL) {
	pin_warn(tmpl, "xsl:template match \"%s\": a positional predicate "
		 "needs the element's siblings; the whole input will be "
		 "buffered", pattern);
	rb->prb_retain_all = true;
    }

    /* The live filters know only an element's local name */
    if (why == NULL && pin_match_has_prefix(pattern)) {
	pin_warn(tmpl, "xsl:template match \"%s\": a prefixed name test "
		 "needs the node's namespace; the whole input will be "
		 "buffered", pattern);
	rb->prb_retain_all = true;
    }

    if (why) {
	pin_warn(tmpl, "xsl:template match \"%s\": %s; apply-templates in "
		 "a retained subtree won't find it", pattern, why);
	pin_rule_t *prp = pin_rulebook_rule(rb, rid);
	if (prp)
	    prp->pr_flags |= PRF_TREE_PAT_FAIL;
    } else if (prog != 0) {
	pin_rulebook_match_pat_add(rb, mode_id, rid, priority, import_prec,
				   prog - 1);

	size_t off, tlen;
	if (pin_match_alt_node_test(pattern, strlen(pattern), &off, &tlen)
		!= PIN_NT_NONE)
	    rb->prb_node_pats = true;
    }

    xo_buf_cleanup(&xb);
}

/*
 * Register each | alternative of a template's match with the
 * apply-templates dispatch: a bare element name goes in the name
 * table, anything else in the pattern list.
 */
static void
pin_compile_apply_add_split (pin_rulebook_t *rb, xmlNodePtr tmpl,
			     const char *match_str,
			     pin_name_id_t mode_id, pin_rule_id_t rid,
			     float base_priority, int16_t import_prec)
{
    char *buf = strdup(match_str);
    if (buf == NULL)
	return;

    char *tok = buf;
    int depth = 0;
    char *start = tok;

    for (;; tok++) {
	char c = *tok;
	if (c == '[')
	    depth += 1;
	else if (c == ']' && depth > 0)
	    depth -= 1;
	else if ((c == '|' && depth == 0) || c == '\0') {
	    char saved = *tok;
	    *tok = '\0';

	    /* Trim leading whitespace */
	    while (*start == ' ' || *start == '\t')
		start += 1;
	    /* Trim trailing whitespace */
	    char *end = tok - 1;
	    while (end > start && (*end == ' ' || *end == '\t'))
		*end-- = '\0';

	    float pri = base_priority;
	    if (isnan((double) pri))
		pri = pin_default_priority(start);

	    if (*start == '\0') {
		/* An empty alternative: the filter reports it */

	    } else if (strpbrk(start, "/@[]*.:|(") == NULL) {
		pin_name_id_t match_id = pin_namepool_atom(rb->prb_workspace,
							   start, TRUE);
		if (!pin_name_id_is_null(match_id))
		    pin_rulebook_apply_add(rb, match_id, mode_id, rid,
					  pri, import_prec);
	    } else {
		pin_compile_match_pat(rb, tmpl, start, mode_id, rid, pri,
				      import_prec);
	    }

	    if (saved == '\0')
		break;
	    start = tok + 1;
	}
    }

    free(buf);
}

/*
 * Do these ops read the context node's content?  For a global, whose
 * context is the document node, that means the input.  Expressions are
 * covered by their reach; this catches the ops that walk nodes without
 * one.  A call is assumed to read, since the template may.
 */
static bool
pin_ops_read_input (pin_rulebook_t *rb, pin_op_id_t head)
{
    for (pin_op_id_t oid = head; !pin_op_id_is_null(oid); ) {
	pin_op_t *opp = pin_op_addr(rb, oid);
	if (opp == NULL)
	    break;

	switch (opp->po_type) {
	case PIN_OP_APPLY:
	case PIN_OP_PUSH_NODE:
	case PIN_OP_PUSH_TEXT:
	case PIN_OP_PUSH_NODES:
	case PIN_OP_FOR_EACH:
	case PIN_OP_COPY_OF:
	case PIN_OP_CALL:
	case PIN_OP_NUMBER:
	    return true;
	}

	oid = opp->po_next;
    }

    return false;
}

/*
 * Add ops that build the value of global "name" (from "sel", or else
 * from the content of "child") and bind it, to the end of
 * prb_global_ops.  A parameter's binding takes any value given at run
 * time instead.
 */
static void
pin_compile_global_build (xmlNodePtr child, pin_rulebook_t *rb,
			  const char *name, const char *sel)
{
    pin_op_id_t head = pin_op_id_null_atom();
    pin_op_cursor_t cur = {
	.poc_nextp = &head,
	.poc_rb = rb,
	.poc_src_file = pin_name_id_null_atom(),
	.poc_node = child,
	.poc_global = 1,
	.poc_doc_depth = 0,
    };

    uint32_t seeded = pin_compile_ns_seed(child, &cur);
    int rc = sel ? (pin_op_push_for_select(&cur, sel) ? 0 : -1)
	: pin_compile_build(child, &cur);
    if (rc == 0) {
	pin_op_t *store = pin_op_new(&cur, NULL);
	if (store) {
	    store->po_type = PIN_OP_STORE_VAR;
	    store->po_name = pin_namepool_atom(rb->prb_workspace, name, TRUE);
	    store->po_count = pin_is_xsl(child, "param") ? 1 : 0;
	}
    }
    if (seeded)
	pin_compile_ns_pop(&cur, seeded);
    free(cur.poc_ns_stack);

    if (pin_op_id_is_null(head))
	return;

    if (cur.poc_reach != XO_REACH_SELF || pin_ops_read_input(rb, head))
	rb->prb_globals_late = true;

    if (pin_op_id_is_null(rb->prb_global_ops)) {
	rb->prb_global_ops = head;
	return;
    }

    pin_op_t *opp = pin_op_addr(rb, rb->prb_global_ops);
    while (opp && !pin_op_id_is_null(opp->po_next))
	opp = pin_op_addr(rb, opp->po_next);
    if (opp)
	opp->po_next = head;
}

/*
 * Compile a top-level xsl:variable or xsl:param.  A string literal or
 * text body is a string known now; any other select, or a body with
 * elements, is built at run time by prb_global_ops, which keeps its
 * type.  Returns 0 (never a fatal error).
 */
static int
pin_compile_global_var (xmlNodePtr child, pin_rulebook_t *rb)
{
    pin_workspace_t *pwp = rb->prb_workspace;
    xmlChar *vname = xmlGetProp(child, (const xmlChar *) "name");
    if (vname == NULL || vname[0] == '\0') {
	if (vname)
	    xmlFree(vname);
	return 0;
    }

    /*
     * The empty string stands in for a value built at run time, so
     * the name is known (pin_rulebook_global_defined) from the start.
     */
    pin_name_id_t vid = pin_namepool_atom(pwp, "", TRUE);
    xmlChar *vsel = xmlGetProp(child, (const xmlChar *) "select");
    const char *sel = (const char *) vsel;
    char *init = NULL;
    if (sel && strncmp(sel, "slax:mvar-init(", 15) == 0) {
	init = pin_compile_mvar_init(child, sel);
	sel = init;
    }
    size_t slen = sel ? strlen(sel) : 0;

    if (slen >= 2 && (sel[0] == '\'' || sel[0] == '"')
	    && sel[slen - 1] == sel[0]
	    && pin_classify_select(sel) == SELK_LITERAL) {
	char *inner = strndup(sel + 1, slen - 2);
	if (inner) {
	    vid = pin_namepool_atom(pwp, inner, TRUE);
	    free(inner);
	}

    } else if (slen > 0) {
	pin_compile_global_build(child, rb, (const char *) vname, sel);

    } else if (pin_has_element_child(child)) {
	pin_compile_global_build(child, rb, (const char *) vname, NULL);

    } else {
	xmlChar *content = xmlNodeGetContent(child);
	vid = pin_namepool_atom(pwp, content ? (const char *) content : "",
				TRUE);
	if (content)
	    xmlFree(content);
    }

    pin_name_id_t nid = pin_namepool_atom(pwp, (const char *) vname, TRUE);
    if (!pin_name_id_is_null(nid))
	pin_rulebook_global_add(rb, nid, vid, FALSE);

    free(init);
    if (vsel)
	xmlFree(vsel);
    xmlFree(vname);
    return 0;
}

/*
 * The depth in the document of the node a match pattern's template
 * runs on, when the pattern fixes it: 0 for "/" (the document node),
 * 1 for "/name" (the root element), and -1 otherwise.
 */
static int
pin_match_doc_depth (const char *match)
{
    if (match[0] != '/')
	return -1;
    if (match[1] == '\0')
	return 0;

    if (strpbrk(match + 1, "/[]|@*():") != NULL)
	return -1;

    return 1;
}

/*
 * Compile one xsl:template node (either named or match-based).
 * Returns 1 if a rule or named template was registered, 0 if the template
 * was skipped or rejected without error, or -1 on a fatal error.
 */
static int
pin_compile_template (xmlNodePtr child, xmlDocPtr docp, xo_filter_t *xfp UNUSED,
		      pin_rulebook_t *rb, pin_action_type_t action,
		      int16_t import_prec)
{
    const char *url = docp->URL ? (const char *) docp->URL : "(unknown)";
    pin_name_id_t src_file_id = pin_namepool_atom(rb->prb_workspace,
						  url, TRUE);
    xmlChar *match = xmlGetProp(child, (const xmlChar *) "match");
    if (match == NULL) {
	/* Named template (name= but no match=): compile body as op sequence */
	xmlChar *tname = xmlGetProp(child, (const xmlChar *) "name");
	if (tname == NULL || tname[0] == '\0') {
	    pin_error(rb, child,
		      "xsl:template: missing or empty name attribute");
	    if (tname)
		xmlFree(tname);
	    return 0;
	}
	pin_op_id_t ops = pin_compile_ops(child, rb, src_file_id, NULL,
					  NULL, 1, -1, NULL);

	/* An empty body has null ops, and is still a template */
	pin_name_id_t nid = pin_namepool_atom(rb->prb_workspace,
		(const char *) tname, TRUE);
	pin_rulebook_named_add(rb, nid, ops);
	xmlFree(tname);
	return 1;
    }

    /* Intern the mode string as a namepool atom (null = default mode) */
    xmlChar *tmode = xmlGetProp(child, (const xmlChar *) "mode");
    pin_name_id_t mode_id = pin_name_id_null_atom();
    if (tmode && tmode[0])
	mode_id = pin_namepool_atom(rb->prb_workspace,
				   (const char *) tmode, TRUE);
    if (tmode)
	xmlFree(tmode);

    pin_rule_id_t rid;
    pin_rule_t *prp = pin_rule_alloc(rb, &rid);
    if (prp == NULL) {
	psu_log("pin_compile: pin_rule_alloc failed");
	xmlFree(match);
	return -1;
    }

    bzero(prp, sizeof(*prp));
    prp->pr_mode = mode_id;
    prp->pr_src_file = src_file_id;
    prp->pr_src_line = (uint32_t) xmlGetLineNo(child);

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
     * and there it runs pr_tree_ops.  That compile uses its own reach,
     * since pr_reach decides what the live dispatch buffers.
     */
    bool stream = false;

    xmlNodePtr stream_fe = pin_template_stream_foreach(child);
    if (stream_fe != NULL) {
	uint64_t fe_complexity = 0;
	pin_keep_build_t keep;
	pin_keep_build_init(&keep);
	pin_op_id_t fe_ops = pin_compile_ops(stream_fe, rb, src_file_id,
					     &fe_complexity, &prp->pr_reach,
					     0, -1, &keep);
	/*
	 * An empty body still streams: the items are read and dropped.
	 * BIA_FOR_EACH takes a null op id as "don't stream", so give it
	 * a NOP.
	 */
	if (pin_op_id_is_null(fe_ops) && fe_complexity == 0) {
	    pin_op_t *nop = pin_op_alloc(rb, &fe_ops);
	    if (nop != NULL) {
		bzero(nop, sizeof(*nop));
		nop->po_type = PIN_OP_NOP;
		nop->po_src_file = src_file_id;
	    }
	}
	/* The body's reach is measured from the item, which is all we keep */
	if (fe_complexity == 0 && !pin_op_id_is_null(fe_ops)
		&& !(prp->pr_reach & (XO_REACH_SPINE | XO_REACH_OTHER))) {
	    rb->prb_stream_fe = stream_fe;
	    rb->prb_stream_ops = fe_ops;
	    rb->prb_stream_keep = pin_keep_flatten(rb, &keep);
	    stream = true;
	}
	pin_keep_build_clean(&keep);
    }

    if (stream) {
	xo_eval_reach_t tree_reach;
	prp->pr_tree_ops = pin_compile_ops(child, rb, src_file_id, NULL,
					   &tree_reach, 1, -1, NULL);
	prp->pr_body = pin_compile_body(child, rb, 0);
	prp->pr_body_retain = pin_body_retain(prp->pr_body, rb);
	rb->prb_stream_fe = NULL;

    } else {
	prp->pr_close_ops = pin_compile_ops(child, rb, src_file_id, NULL,
					     &prp->pr_reach, 1,
					     pin_match_doc_depth((const char *) match),
					     NULL);
	prp->pr_tree_ops = prp->pr_close_ops;
	if (pin_op_id_is_null(prp->pr_close_ops))
	    prp->pr_action = action;
    }

    /*
     * Read explicit priority= or compute the default from the pattern.
     * For | alternatives, each token gets its own default, but a single
     * explicit priority= applies uniformly to all alternatives.
     * NAN signals "compute per token" in pin_compile_apply_add_split.
     */
    xmlChar *tpri = xmlGetProp(child, (const xmlChar *) "priority");
    float priority;
    const char *match_str = (const char *) match;
    bool explicit_pri = (tpri && tpri[0]);
    if (explicit_pri)
	priority = (float) atof((const char *) tpri);
    else
	priority = pin_default_priority(match_str);
    if (tpri)
	xmlFree(tpri);

    /*
     * Register the rule with the filter.
     * match="/" is special: the document root fires no element event, so
     * store the rule id in prb_root_rule and fire it manually in pin_parse.
     *
     * A simple absolute single-step path (e.g. match="/authors") is an
     * anchored pattern too: it can only ever match the document's single
     * root element, so it must never be added to the shared per-element
     * xo_filter alongside unanchored apply-templates candidate patterns
     * (e.g. "author[life-span/born]").  That filter reports XO_STATUS_FULL
     * for "the whole matched subtree", and once an absolute-path pattern
     * like "/authors" goes FULL at depth 0, that status (and its action id)
     * would incorrectly persist for every descendant element, masking the
     * real per-name/per-predicate dispatch decisions apply-templates needs
     * to make for its children.  So treat it the same as match="/": store
     * it (plus the expected root name) in prb_root_rule/prb_root_name and
     * fire it manually in pin_parse, rather than registering it as a
     * streaming filter pattern.
     */
    if (match_str[0] == '/' && match_str[1] == '\0') {
	rb->prb_root_rule = rid;
	rb->prb_root_name = pin_name_id_null_atom();
	xmlFree(match);
	return 1;
    }

    if (match_str[0] == '/' && match_str[1] != '\0') {
	const char *namep = match_str + 1;
	size_t i;
	psu_boolean_t simple = TRUE;
	for (i = 0; namep[i] != '\0'; i++) {
	    int ch = (unsigned char) namep[i];
	    if (ch == '/' || ch == '[' || ch == ']' || ch == '|'
		    || ch == '@' || ch == '*' || ch == '(' || ch == ')'
		    || ch == ':') {
		simple = FALSE;
		break;
	    }
	}
	if (simple && i > 0) {
	    rb->prb_root_rule = rid;
	    rb->prb_root_name = pin_namepool_atom(rb->prb_workspace, namep, TRUE);

	    /*
	     * When the whole input is kept (prb_retain_all), the root
	     * rule is the document's, and this one is found by the
	     * retained-tree dispatch.
	     */
	    pin_compile_match_pat(rb, child, match_str, mode_id, rid,
				  priority, import_prec);
	    xmlFree(match);
	    return 1;
	}
    }

    if (strchr(match_str, '(') != NULL)
	pin_compile_pattern_ns(rb, child);

    /*
     * Register the pattern by (mode, priority, import_prec) instead of
     * compiling it into a filter directly; actual xpath syntax validation
     * is deferred to pin_compile_build_mode_filters, once every template in
     * the stylesheet (and its includes/imports) has been walked and modes
     * are fully known.
     */
    int rc = pin_compile_mode_register(rb, match_str, mode_id, rid,
				       explicit_pri ? priority : NAN,
				       import_prec);
    if (rc < 0) {
	pin_error(rb, child, "xsl:template: could not register match pattern: %s",
		  match_str);
	xmlFree(match);
	return -1;
    }

    /*
     * Register in the apply-templates dispatch list, splitting | alternatives.
     * Each simple name token is registered separately with its priority.
     */
    pin_compile_apply_add_split(rb, child, match_str, mode_id, rid,
				explicit_pri ? priority : NAN, import_prec);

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
		  pin_action_type_t action, int16_t import_prec);

/*
 * Compile an xsl:include: load the referenced document and compile it at
 * the same import precedence as the including stylesheet.
 */
static int
pin_compile_include (xmlNodePtr child, xmlDocPtr docp, xo_filter_t *xfp,
		     pin_rulebook_t *rb, pin_action_type_t action,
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
    xmlDocPtr inc = xmlReadFile((const char *) url, NULL,
				XML_PARSE_NOENT | XML_PARSE_NONET);
    if (inc == NULL) {
	pin_error(rb, child, "xsl:include: unable to load '%s'",
		  (const char *) url);
	xmlFree(url);
	return 0;
    }
    xmlFree(url);
    int count = pin_compile_walk(inc, xfp, rb, action, import_prec);
    xmlFreeDoc(inc);
    return (count > 0) ? count : 0;
}

/*
 * Compile an xsl:import: load the referenced document and compile it at
 * one lower import precedence than the importing stylesheet.
 */
static int
pin_compile_import (xmlNodePtr child, xmlDocPtr docp, xo_filter_t *xfp,
		    pin_rulebook_t *rb, pin_action_type_t action,
		    int16_t import_prec)
{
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
    xmlDocPtr imp = xmlReadFile((const char *) url, NULL,
				XML_PARSE_NOENT | XML_PARSE_NONET);
    if (imp == NULL) {
	pin_error(rb, child, "xsl:import: unable to load '%s'",
		  (const char *) url);
	xmlFree(url);
	return 0;
    }
    xmlFree(url);
    int count = pin_compile_walk(imp, xfp, rb, action, (int16_t)(import_prec - 1));
    xmlFreeDoc(imp);
    return (count > 0) ? count : 0;
}

static void
pin_compile_output_attribute (pin_workspace_t *pwp, xmlNodePtr child,
			      const char *name, pin_name_id_t *idp)
{
    if (!pin_name_id_is_null(*idp)) /* Already set */
	return;

    xmlChar *value = xmlGetProp(child, (const xmlChar *) name);
    if (value == NULL)
	return;

    *idp = pin_namepool_atom(pwp, (const char *) value, TRUE);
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

/*
 * Compile an xsl:output element: read its attributes and store them
 * in rb->prb_output.  Higher import-precedence sheets' output settings
 * take priority; since pin_compile calls us outermost-first, later
 * calls are from lower-precedence included/imported sheets, so we only
 * overwrite settings that have not been set yet.
 */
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
	    size_t namelen = (size_t) (p - start);
	    char buf[256];
	    if (namelen < sizeof(buf)) {
		memcpy(buf, start, namelen);
		buf[namelen] = '\0';
		pin_name_id_t nid = pin_namepool_atom(rb->prb_workspace, buf, TRUE);
		pin_rulebook_strip_name_add(rb, nid, shallow);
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

static int
pin_compile_output (xmlNodePtr child, pin_rulebook_t *rb)
{
    pin_workspace_t *pwp = rb->prb_workspace;
    pin_output_settings_t *op = &rb->prb_output;

    pin_compile_output_attribute(pwp, child, "method", &op->pos_method);
    pin_compile_output_attribute(pwp, child, "encoding", &op->pos_encoding);

    int val;

    if (!op->pos_omit_xml_decl_set
	    && pin_compile_output_yes(child, "omit-xml-declaration", &val)) {
	op->pos_omit_xml_decl = val;
	op->pos_omit_xml_decl_set = 1;
    }

    if (!op->pos_indent_set
	    && pin_compile_output_yes(child, "indent", &val)) {
	op->pos_indent = val;
	op->pos_indent_set = 1;
    }

    pin_compile_output_attribute(pwp, child, "doctype-public",
				 &op->pos_doctype_public);
    pin_compile_output_attribute(pwp, child, "doctype-system",
				 &op->pos_doctype_system);
    pin_compile_output_attribute(pwp, child, "media-type", &op->pos_media_type);

    return 0;
}

/*
 * The function a func:function element defines, found from its
 * name's prefix.  'add' makes the entry when it's not there, and
 * reports a bad name.
 */
static pin_function_t *
pin_compile_function_entry (xmlNodePtr fnode, pin_rulebook_t *rb, int add)
{
    pin_workspace_t *pwp = rb->prb_workspace;
    pin_function_t *pfp = NULL;
    xmlChar *fname = xmlGetProp(fnode, (const xmlChar *) "name");
    const char *cp = fname ? strchr((const char *) fname, ':') : NULL;

    if (cp == NULL || cp[1] == '\0') {
	if (add)
	    pin_error(rb, fnode, "func:function: name '%s' needs a prefix",
		      fname ? (const char *) fname : "");
	goto out;
    }

    char *prefix = strndup((const char *) fname, cp - (const char *) fname);
    xmlNsPtr nsp = prefix
	? xmlSearchNs(fnode->doc, fnode, (const xmlChar *) prefix) : NULL;
    free(prefix);
    if (nsp == NULL || nsp->href == NULL) {
	if (add)
	    pin_error(rb, fnode, "func:function: unknown prefix in '%s'",
		      (const char *) fname);
	goto out;
    }

    pin_name_id_t uri = pin_namepool_atom(pwp, (const char *) nsp->href,
					  TRUE);
    pin_name_id_t local = pin_namepool_atom(pwp, cp + 1, TRUE);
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

    free(pfp->pf_params);
    pfp->pf_params = NULL;
    pfp->pf_param_count = 0;
    if (count == 0)
	return 0;

    pfp->pf_params = calloc(count, sizeof(*pfp->pf_params));
    if (pfp->pf_params == NULL)
	return -1;

    for (xmlNodePtr cp = fnode->children; cp; cp = cp->next) {
	if (!pin_is_xsl(cp, "param"))
	    continue;

	xmlChar *pname = xmlGetProp(cp, (const xmlChar *) "name");
	pfp->pf_params[pfp->pf_param_count]
	    = pin_namepool_atom(rb->prb_workspace,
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
pin_compile_function (xmlNodePtr fnode, xmlDocPtr docp, pin_rulebook_t *rb)
{
    pin_function_t *pfp = pin_compile_function_entry(fnode, rb, 0);
    if (pfp == NULL)
	return 0;

    const char *url = docp->URL ? (const char *) docp->URL : "(unknown)";
    pin_op_id_t head = pin_op_id_null_atom();
    pin_op_cursor_t cur = {
	.poc_nextp = &head,
	.poc_rb = rb,
	.poc_src_file = pin_namepool_atom(rb->prb_workspace, url, TRUE),
	.poc_src_line = 0,
	.poc_complexity = 0,
	.poc_report = 1,
	.poc_doc_depth = -1,
    };

    uint32_t seeded = pin_compile_ns_seed(fnode, &cur);
    int rc = pin_compile_build(fnode, &cur);
    if (rc == 0) {
	pin_op_t *discard = pin_op_new(&cur, NULL);
	if (discard == NULL)
	    rc = -1;
	else
	    discard->po_type = PIN_OP_DISCARD;
    }
    if (seeded)
	pin_compile_ns_pop(&cur, seeded);
    free(cur.poc_ns_stack);

    if (rc < 0)
	return 0;

    pfp->pf_ops = head;
    return 1;
}

static int
pin_compile_walk (xmlDocPtr docp, xo_filter_t *xfp, pin_rulebook_t *rb,
		  pin_action_type_t action, int16_t import_prec)
{
    xmlNodePtr root = xmlDocGetRootElement(docp);
    if (!pin_is_xsl(root, NULL)) {
	psu_error(docp->URL ? (const char *) docp->URL : NULL, 0,
		  "document root is not an xsl:stylesheet element");
	return -1;
    }

    int count = 0;

    /* Functions can be called before (or from inside) their definitions */
    for (xmlNodePtr child = root->children; child; child = child->next) {
	if (pin_is_func(child, "function")
		&& pin_compile_function_register(child, rb) < 0)
	    return -1;
    }

    for (xmlNodePtr child = root->children; child; child = child->next) {
	int rc;
	if (pin_is_xsl(child, "variable") || pin_is_xsl(child, "param"))
	    rc = pin_compile_global_var(child, rb);
	else if (pin_is_func(child, "function"))
	    rc = pin_compile_function(child, docp, rb);
	else if (pin_is_xsl(child, "template"))
	    rc = pin_compile_template(child, docp, xfp, rb, action, import_prec);
	else if (pin_is_xsl(child, "include"))
	    rc = pin_compile_include(child, docp, xfp, rb, action, import_prec);
	else if (pin_is_xsl(child, "import"))
	    rc = pin_compile_import(child, docp, xfp, rb, action, import_prec);
	else if (pin_is_xsl(child, "output"))
	    rc = pin_compile_output(child, rb);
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
 * (which increments pw_errors) and compilation continues so that every bad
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

static int
pin_compile_build_mode_filters (pin_rulebook_t *rb, pin_workspace_t *pwp,
				xo_filter_t *default_xfp)
{
    pin_mode_entry_t *ep = NULL;

    /*
     * A pattern's predicate may call the stylesheet's func:functions,
     * whose prefixes resolve through the rulebook's pattern map.
     */
    pin_filter_set_rulebook(default_xfp, rb);
    pin_filter_set_compile_ns(default_xfp, rb->prb_pattern_ns,
			      rb->prb_pattern_ns_count);

    /* An earlier compile's filters may hold a map since reallocated */
    for (uint32_t i = 0; i < rb->prb_mode_filters_len; i++)
	pin_filter_set_compile_ns(rb->prb_mode_filters[i].pmf_xfp,
				  rb->prb_pattern_ns,
				  rb->prb_pattern_ns_count);

    while ((ep = pin_rulebook_mode_next(rb, ep)) != NULL) {
	xo_filter_t *xfp;

	if (pin_name_id_is_null(ep->pme_mode)) {
	    xfp = default_xfp;
	} else {
	    xfp = pin_rulebook_get_mode_filter(rb, ep->pme_mode);
	    if (xfp == NULL) {
		xfp = pin_filter_create(NULL, pwp);
		if (xfp == NULL) {
		    psu_log("pin_compile: pin_filter_create failed for mode '%s'",
			    pin_namepool_string(pwp, ep->pme_mode));
		    return -1;
		}
		if (pin_rulebook_set_mode_filter(rb, ep->pme_mode, xfp) < 0) {
		    xo_filter_destroy_standalone(xfp);
		    return -1;
		}
		pin_filter_set_rulebook(xfp, rb);
		pin_filter_set_compile_ns(xfp, rb->prb_pattern_ns,
					  rb->prb_pattern_ns_count);
	    }
	}

	/*
	 * A pattern the retained-tree dispatch has can fall back to it.
	 * When the whole input is already kept, nothing dispatches live,
	 * so the filter needn't see it.
	 */
	const char *xpath = pin_namepool_string(pwp, ep->pme_xpath_id);
	pin_rule_t *prp = pin_rulebook_rule(rb, ep->pme_rule);
	bool fallback = prp && !(prp->pr_flags & PRF_TREE_PAT_FAIL);
	if (fallback && rb->prb_retain_all)
	    continue;

	/* Catch the filter's reason, to report it in pin's own words */
	char why[256] = "";
	if (fallback)
	    xo_filter_set_warn_func(xfp, pin_compile_catch_warn, why);
	int rc = pin_filter_add_with_action(xfp, xpath, ep->pme_rule,
					    (double) ep->pme_priority,
					    ep->pme_import_prec);
	if (fallback)
	    xo_filter_set_warn_func(xfp, NULL, NULL);

	if (rc < 0 && fallback) {
	    /*
	     * Keep the whole input and run the pattern over the retained
	     * tree.  Say so only when nothing else already keeps it.
	     */
	    if (!rb->prb_retain_all)
		psu_warning(pin_namepool_string(pwp, prp->pr_src_file),
			    (int) prp->pr_src_line,
			    "xsl:template match \"%s\": the streaming "
			    "filter can't take it (%s); the whole input will "
			    "be buffered", xpath, why[0] ? why : "unknown");
	    rb->prb_retain_all = true;
	} else if (rc < 0) {
	    pin_error(rb, NULL,
		     "xsl:template: unsupported match pattern: %s (%s:%u)",
		     xpath,
		     prp ? pin_namepool_string(pwp, prp->pr_src_file) : "?",
		     prp ? prp->pr_src_line : 0);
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
    pin_workspace_t *pwp = rb->prb_workspace;

    for (uint32_t i = 0; i < rb->prb_pending_call_count; i++) {
	pin_pending_call_t *pcp = &rb->prb_pending_calls[i];
	if (pin_rulebook_named_exists(rb, pcp->pc_name))
	    continue;

	pin_error(rb, NULL,
		 "xsl:call-template: no template named '%s' (%s:%u)",
		 pin_namepool_string(pwp, pcp->pc_name),
		 pin_namepool_string(pwp, pcp->pc_src_file),
		 pcp->pc_src_line);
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
    if (!pin_rule_id_is_null(rb->prb_root_rule)
	    && pin_name_id_is_null(rb->prb_root_name)) {
	pin_rule_t *root = pin_rulebook_rule(rb, rb->prb_root_rule);
	if (root && !pin_op_id_is_null(root->pr_tree_ops)) {
	    root->pr_close_ops = root->pr_tree_ops;
	    root->pr_body = pin_body_instr_id_null_atom();
	}
	return 0;
    }

    pin_rule_id_t rid;
    pin_rule_t *prp = pin_rule_alloc(rb, &rid);
    if (prp == NULL)
	return -1;
    bzero(prp, sizeof(*prp));

    pin_op_id_t oid;
    pin_op_t *opp = pin_op_alloc(rb, &oid);
    if (opp == NULL)
	return -1;
    bzero(opp, sizeof(*opp));
    opp->po_type = PIN_OP_APPLY;
    opp->po_count = PIN_APPLY_CHILDREN;

    pin_compile_apply_builtin(rb);

    prp->pr_close_ops = oid;
    prp->pr_tree_ops = oid;
    rb->prb_root_rule = rid;
    rb->prb_root_name = pin_name_id_null_atom();
    return 0;
}

int
pin_compile (xmlDocPtr docp, xo_filter_t *xfp, pin_rulebook_t *rb,
		  pin_action_type_t action, int16_t import_prec)
{
    if (docp == NULL || xfp == NULL || rb == NULL)
	return -1;

    int count = pin_compile_walk(docp, xfp, rb, action, import_prec);
    if (count < 0)
	return -1;

    if (pin_compile_build_mode_filters(rb, rb->prb_workspace, xfp) < 0)
	return -1;

    pin_compile_validate_calls(rb);
    rb->prb_builtin = true;

    if (rb->prb_globals_late)
	rb->prb_retain_all = true;
    if (rb->prb_retain_all && pin_compile_retain_all(rb) < 0)
	return -1;

    if (rb->prb_workspace->pw_errors)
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
