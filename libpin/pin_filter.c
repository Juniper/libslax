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
 * libpin data backend for xo_filter's trie/FSM.
 *
 * Defines the real layout of struct xo_filter_data_s for this backend
 * (the filter core only sees the forward declaration).  Names in the
 * compiled trie are stored as pin paistr atoms; matching compares atom
 * integers rather than strings.
 *
 * The trie node array is heap-allocated (realloc/free) in this phase.
 * A future phase can route it through pa_arb for mmap persistence once
 * the node array grow/shrink pattern is clear.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <math.h>
#include <sys/types.h>

#include "slaxconfig.h"
#include <libpsu/psulog.h>
#include <libpsu/psuerror.h>
#include <parrotdb/pacommon.h>
#include <parrotdb/paconfig.h>
#include <parrotdb/pammap.h>
#include <parrotdb/pafixed.h>

#include <libxo/xo.h>
#include <libxo/xo_buf.h>
#include <libxo/xo_filter.h>

#include <libnus/nus_common.h>
#include <libnus/nus_workspace.h>
#include <libpin/pin_exec.h>
#include <libpin/pin_rules.h>
#include <libnus/nus_tree.h>
#include <libnus/nus_nav.h>
#include <libpin/pin_parse.h>
#include <libnus/nus_source.h>
#include <libpin/pin_filter.h>
#include <libpin/pin_filter_int.h>
#include <libpin/pin_dyn.h>
#include <libpin/pin_alloc.h>
#include <libnus/nus_output_store.h>


/*
 * Data vtable implementation
 */

static void *
pin_filter_data_realloc (xo_filter_data_t *dp UNUSED, void *ptr, size_t sz)
{
    return xo_realloc(ptr, sz);
}

static void
pin_filter_data_free (xo_filter_data_t *dp UNUSED, void *ptr)
{
    xo_free(ptr);
}

/*
 * Called once by xo_filter_destroy_standalone/"destroy" when the owning
 * filter is torn down, after the trie and all filter-owned state have
 * already been freed.  We allocated dp (in pin_filter_create), so we're
 * the one who frees it, along with the heap buffers it grew into.
 */
static void
pin_filter_data_destroy (xo_filter_data_t *dp)
{
    if (dp == NULL)
	return;

    for (uint32_t i = 0; i < dp->xfd_sets_count; i++)
	xo_free(dp->xfd_sets[i].pfn_nodes);
    xo_free(dp->xfd_sets);
    pin_xml_free_docs(dp);
    xo_buf_cleanup(&dp->xfd_string_buf);
    xo_buf_cleanup(&dp->xfd_name_buf);
    xo_buf_cleanup(&dp->xfd_result_buf);
    xo_free(dp->xfd_value_buf);
    xo_free(dp->xfd_node_stack);
    xo_buf_cleanup(&dp->xfd_tag_buf);
    xo_free(dp->xfd_tag_off);
    xo_free(dp);
}

static int pin_filter_data_value_buf_grow (xo_filter_data_t *dp, size_t need);

/* Copy str into xfd_value_buf, returning it (NULL on failure) */
static const char *
pin_filter_data_value_copy (xo_filter_data_t *dp, const char *str)
{
    size_t len = strlen(str);
    if (pin_filter_data_value_buf_grow(dp, len + 1) < 0)
	return NULL;

    memcpy(dp->xfd_value_buf, str, len + 1);
    return dp->xfd_value_buf;
}

/*
 * Grow xfd_value_buf (doubling) so it can hold at least 'need' bytes.
 * Returns 0 on success, -1 if realloc fails (buffer left unchanged).
 */
static int
pin_filter_data_value_buf_grow (xo_filter_data_t *dp, size_t need)
{
    if (need <= dp->xfd_value_buf_max)
        return 0;

    size_t newsize = dp->xfd_value_buf_max ? dp->xfd_value_buf_max * 2 : 512;
    while (newsize < need)
        newsize *= 2;

    char *newp = xo_realloc(dp->xfd_value_buf, newsize);
    if (newp == NULL)
        return -1;

    dp->xfd_value_buf = newp;
    dp->xfd_value_buf_max = newsize;
    return 0;
}

/*
 * Grow xfd_node_stack (doubling) so it can hold at least 'need' slots.
 * Newly added slots are zero-filled, which is null_atom (PA_NULL_ATOM is 0),
 * matching the "no node yet" meaning event_open gives a freshly pushed slot.
 * Returns 0 on success, -1 if realloc fails (stack left unchanged).
 */
static int
pin_filter_data_node_stack_grow (xo_filter_data_t *dp, size_t need)
{
    if (need <= dp->xfd_node_stack_max)
        return 0;

    size_t newsize = dp->xfd_node_stack_max ? dp->xfd_node_stack_max * 2 : 64;
    while (newsize < need)
        newsize *= 2;

    nus_node_id_t *newp = xo_realloc(dp->xfd_node_stack,
				     newsize * sizeof(*newp));
    if (newp == NULL)
        return -1;

    memset(newp + dp->xfd_node_stack_max, 0,
           (newsize - dp->xfd_node_stack_max) * sizeof(*newp));
    dp->xfd_node_stack = newp;

    xo_off_t *offp = xo_realloc(dp->xfd_tag_off, newsize * sizeof(*offp));
    if (offp == NULL)
        return -1;

    dp->xfd_tag_off = offp;
    dp->xfd_node_stack_max = newsize;
    return 0;
}

/*
 * Intern a name string into the pin namepool at trie-compile time.
 * Returns the paistr atom wrapped in xo_name_id_t.
 */
static xo_name_id_t
pin_filter_data_name_intern (xo_filter_data_t *dp,
			     const char *name, ssize_t len UNUSED)
{
    xo_name_id_t nid = { .ni_id = PA_NULL_ATOM };

    if (name == NULL)
	return nid;

    nus_name_id_t name_id = nus_namepool_atom(dp->xfd_workspace, name, TRUE);
    nid.ni_id = nus_name_id_atom_of(name_id);
    return nid;
}

/*
 * Compare a stored paistr atom against an incoming NUL-terminated tag.
 *
 * We do a lookup-without-create: if the tag has never been interned,
 * it can't match any compiled pattern step, so we return 0 immediately.
 * If it has been interned, we compare atoms -- an integer equality check.
 *
 * Assumes tag is NUL-terminated (guaranteed for pin_source element tokens).
 */
static int
pin_filter_data_name_eq (xo_filter_data_t *dp, xo_name_id_t id,
			 const char *tag, ssize_t len UNUSED)
{
    if (tag == NULL || id.ni_id == PA_NULL_ATOM)
	return 0;

    nus_name_id_t tag_id = nus_namepool_atom(dp->xfd_workspace, tag, FALSE);
    return (!nus_name_id_is_null(tag_id) && nus_name_id_atom_of(tag_id) == id.ni_id);
}

/*
 * Push/pop a retained-node slot in lock-step with the filter's own frame
 * stack.  The slot starts out null_atom (unknown); pin_filter_set_cur_node
 * fills it in once the caller knows the real node id for this depth.
 */
/*
 * Each open element's tag is kept, by depth, for the live name() and
 * local-name(), which run at open, before the element has a node.
 */
static void
pin_filter_data_event_open (xo_filter_data_t *dp,
			     const char *tag, ssize_t tlen)
{
    if (pin_filter_data_node_stack_grow(dp, (size_t) dp->xfd_node_depth + 2) < 0)
	return;

    dp->xfd_node_depth += 1;
    dp->xfd_node_stack[dp->xfd_node_depth] = nus_node_id_null_atom();

    xo_buffer_t *xbp = &dp->xfd_tag_buf;
    xo_off_t off = xbp->xb_bufp ? xbp->xb_curp - xbp->xb_bufp : 0;

    if (tag == NULL)
	tlen = 0;
    else if (tlen < 0)
	tlen = (ssize_t) strlen(tag);

    if (xo_buf_has_room(xbp, tlen + 1)) {
	if (tlen > 0)
	    xo_buf_append(xbp, tag, tlen);
	*xbp->xb_curp++ = '\0';
    } else {
	off = -1;
    }

    dp->xfd_tag_off[dp->xfd_node_depth] = off;
}

static void
pin_filter_data_event_close (xo_filter_data_t *dp,
			      const char *tag UNUSED, ssize_t tlen UNUSED)
{
    if (dp->xfd_node_depth <= 0)
	return;

    xo_off_t off = dp->xfd_tag_off[dp->xfd_node_depth];
    if (off >= 0)
	dp->xfd_tag_buf.xb_curp = dp->xfd_tag_buf.xb_bufp + off;

    dp->xfd_node_depth -= 1;
}

/*
 * The live filter's tag for the element open at the current depth,
 * as pin_parse_filter_name made it, or NULL if it wasn't kept
 */
static const char *
pin_filter_data_cur_tag (xo_filter_data_t *dp)
{
    if (dp->xfd_node_depth <= 0 || dp->xfd_tag_off == NULL)
	return NULL;

    xo_off_t off = dp->xfd_tag_off[dp->xfd_node_depth];
    if (off < 0)
	return NULL;

    const char *tag = dp->xfd_tag_buf.xb_bufp + off;
    return strcmp(tag, ":") == 0 ? NULL : tag;	/* ":" is too long */
}

/*
 * Return TRUE if name ('len' bytes) is a "*:local" name test.
 */
static int
pin_filter_is_any_ns (const char *name, ssize_t len)
{
    return len > 2 && name[0] == '*' && name[1] == ':';
}

/*
 * Find the name atom of the 'len' bytes at 'name', which needn't be
 * NUL-terminated, without creating one.  Null if it was never interned.
 */
static nus_name_id_t
pin_filter_name_find (nus_workspace_t *pwp, const char *name, size_t len)
{
    char buf[128];
    char *cp = (len < sizeof(buf)) ? buf : xo_realloc(NULL, len + 1);
    if (cp == NULL)
	return nus_name_id_null_atom();

    memcpy(cp, name, len);
    cp[len] = '\0';

    nus_name_id_t id = nus_namepool_atom(pwp, cp, FALSE);
    if (cp != buf)
	xo_free(cp);

    return id;
}

/*
 * Return TRUE if the raw attribute key ('klen' bytes) has the local
 * name 'local' ('llen' bytes), with any prefix or none.  A namespace
 * declaration is not an attribute, so "xmlns" and "xmlns:local" never
 * match.
 */
static int
pin_filter_key_any_ns_eq (const char *key, ssize_t klen,
                          const char *local, ssize_t llen)
{
    if (klen < llen || memcmp(key + klen - llen, local, (size_t) llen) != 0)
        return FALSE;

    if (klen == llen)
        return (llen != 5 || memcmp(key, "xmlns", 5) != 0);

    if (key[klen - llen - 1] != ':')
        return FALSE;

    ssize_t plen = klen - llen - 1;
    return !(plen == 5 && memcmp(key, "xmlns", 5) == 0);
}

/*
 * Resolve a '/'-separated element path from the retained-tree node at the
 * current filter depth, returning its text content copied into
 * xfd_value_buf.  Handles a trailing attribute step (e.g. "b/@x") by
 * resolving the element portion of the path and then looking up the
 * attribute on the resulting node.  Returns NULL if the current depth has
 * no associated node yet, or the path does not resolve.
 */
static const char *
pin_filter_data_value_of_tree (xo_filter_data_t *dp,
				const char *name, ssize_t nlen)
{
    if (dp->xfd_node_depth < 0)
	return NULL;

    nus_node_id_t cur = dp->xfd_node_stack[dp->xfd_node_depth];
    if (nus_node_id_is_null(cur))
	return NULL;

    nus_workspace_t *pwp = dp->xfd_workspace;
    const char *result = NULL;

    /* Trailing attribute step ("a/b/@x" or bare "@x"): split at the '@'. */
    const char *at = memchr(name, '@', (size_t) nlen);
    if (at != NULL) {
	size_t elt_len = (size_t) (at - name);
	if (elt_len > 0 && name[elt_len - 1] == '/')
	    elt_len -= 1;

	nus_node_id_t target = cur;
	if (elt_len > 0)
	    target = nus_nav_node_at_path(pwp, cur, name, elt_len);
	if (nus_node_id_is_null(target))
	    return NULL;

	const char *aloc = at + 1;
	size_t alen = (size_t) nlen - (size_t) (at - name) - 1;

        /*
         * Attributes are found by local name alone, so "@*:x" is
         * just "@x" here.
         */
        if (pin_filter_is_any_ns(aloc, (ssize_t) alen)) {
	    aloc += 2;
	    alen -= 2;
	}

	nus_node_t *tnodep = nus_node_addr(pwp, target);
	if (tnodep == NULL)
	    return NULL;
        nus_name_id_t aname = pin_filter_name_find(pwp, aloc, alen);
	if (nus_name_id_is_null(aname))
	    return NULL;
	result = nus_get_attrib_string(pwp, tnodep, aname);
	if (result == NULL)
	    return NULL;

    } else {
	nus_node_id_t target = nus_nav_node_at_path(pwp, cur, name,
						      (size_t) nlen);
	if (nus_node_id_is_null(target))
	    return NULL;

	xo_buffer_t tbuf;
	xo_buf_init(&tbuf);
	result = nus_nav_node_text(pwp, target, &tbuf);
	const char *copy = result ? pin_filter_data_value_copy(dp, result)
	    : NULL;
	xo_buf_cleanup(&tbuf);
	return copy;
    }

    return pin_filter_data_value_copy(dp, result);
}

/*
 * Look up the value of a named attribute in the current element's raw
 * attribute string (xfd_attribs), set by pin_filter_set_attribs before
 * each xo_filter_walk_open call.
 *
 * The raw string is NUL-terminated and has the form:
 *   name="value" name2='value2' ...
 * Quotes may be double or single.  Values are copied into xfd_value_buf
 * (NUL-terminated) so the caller gets a stable pointer without allocation.
 *
 * A "*:x" name matches a key whose local name is "x", with any prefix
 * or none, but not a namespace declaration ("xmlns:x").
 *
 * 'name' may also be a '/'-separated compound path (e.g. "life-span/born")
 * naming a descendant element (or its attribute, as a trailing "/@x" step)
 * of the current element.  Such paths can never match a raw XML attribute
 * name (attribute names cannot contain '/' or '@'), so they fall straight
 * through to the retained-tree lookup below.
 */
static const char *
pin_filter_data_value_of (xo_filter_data_t *dp, const char *name, ssize_t nlen)
{
    if (name == NULL)
	return NULL;
    if (nlen < 0)
	nlen = (ssize_t) strlen(name);

    /*
     * Callers (e.g. xo_eval_attribute) mark a bare attribute reference with
     * a leading '@', per pin_filter_data_value_of_tree's convention below.
     * dp->xfd_attribs holds bare (un-prefixed) "name=value" keys, so strip
     * the marker before matching against it; the tree fallback still gets
     * the original (possibly '@'-prefixed) name.
     */
    const char *bare = name;
    ssize_t blen = nlen;
    if (blen > 0 && *bare == '@') {
	bare++;
	blen--;
    }
    int any_ns = pin_filter_is_any_ns(bare, blen);

    const char *cp = dp->xfd_attribs;
    while (cp && *cp) {
	/* skip whitespace */
	while (*cp == ' ' || *cp == '\t' || *cp == '\r' || *cp == '\n')
	    cp++;
	if (!*cp)
	    break;

	/* locate '=' */
	const char *eq = strchr(cp, '=');
	if (eq == NULL)
	    break;

	/* key length, trimming trailing whitespace */
	ssize_t klen = eq - cp;
	while (klen > 0 && (cp[klen - 1] == ' ' || cp[klen - 1] == '\t'))
	    klen--;

	/* parse quoted value */
	const char *vp = eq + 1;
	char quote = *vp;
	if (quote != '"' && quote != '\'') {
	    /* malformed; skip to next space-delimited token */
	    cp = strchr(eq, ' ');
	    continue;
	}
	vp++;
	const char *vend = strchr(vp, quote);
	if (vend == NULL)
	    break;

        if (any_ns ? pin_filter_key_any_ns_eq(cp, klen, bare + 2, blen - 2)
                : (klen == blen && strncmp(cp, bare, (size_t) blen) == 0)) {
	    /* copy value to scratch buffer so caller gets NUL-terminated str */
	    size_t vlen = (size_t)(vend - vp);
	    if (pin_filter_data_value_buf_grow(dp, vlen + 1) < 0)
		return NULL;
	    memcpy(dp->xfd_value_buf, vp, vlen);
	    /* The raw string is escaped; values are seen decoded */
	    vlen = nus_source_unescape(NULL, dp->xfd_value_buf, vlen);
	    dp->xfd_value_buf[vlen] = '\0';
	    return dp->xfd_value_buf;
	}

	cp = vend + 1;  /* advance past closing quote */
    }

    /* Not a raw XML attribute of the current element; try the retained tree. */
    return pin_filter_data_value_of_tree(dp, name, nlen);
}

/*
 * Resolve a $name variable reference to its current string value, for use
 * by compiled PIN_OP_EVAL expressions (xo_eval_variable, via xfdo_variable_of).
 * Only the current call frame's local bindings (esp->pes_vars[], set by
 * pin_filter_set_esp before each eval) are consulted; globals are
 * pin_filter_global_of's job.
 *
 * 'name' is not guaranteed to be NUL-terminated.  Returns NULL if the
 * name is unbound, or has never been interned (and so cannot match any
 * binding), or if no exec state has been set.
 */
static pin_var_binding_t *
pin_filter_data_variable_find (xo_filter_data_t *dp, const char *name,
			       ssize_t nlen)
{
    if (name == NULL || dp->xfd_esp == NULL)
	return NULL;

    if (nlen < 0)
	nlen = (ssize_t) strlen(name);

    nus_name_id_t var_name = pin_filter_name_find(dp->xfd_workspace, name,
						  (size_t) nlen);
    if (nus_name_id_is_null(var_name))
	return NULL;

    return pin_exec_var_find(dp->xfd_esp, nus_name_id_atom_of(var_name));
}

/*
 * A node's string value, in storage that lasts until the current scope
 * ends: a text or attribute node's own text, or the collected text
 * copied into a run-time string.  NULL when there is no text.
 */
static const char *
pin_filter_node_text_keep (pin_exec_state_t *esp, nus_workspace_t *pwp,
			   nus_node_id_t nid)
{
    xo_buffer_t buf;
    xo_buf_init(&buf);

    const char *text = nus_nav_node_text(pwp, nid, &buf);
    if (text && xo_buf_offset(&buf) > 0) {
	/* Collected into buf; keep a copy */
	pin_value_t v = pin_exec_str_value(esp, PVT_STRING, text,
					   strlen(text));
	text = pin_exec_value_str(esp, pwp, v);
    }

    xo_buf_cleanup(&buf);
    return text;
}

static const char *
pin_filter_data_variable_of (xo_filter_data_t *dp, const char *name, ssize_t nlen)
{
    pin_var_binding_t *vp = pin_filter_data_variable_find(dp, name, nlen);
    if (vp == NULL)
	return NULL;

    nus_workspace_t *pwp = dp->xfd_workspace;
    pin_exec_state_t *esp = dp->xfd_esp;
    pin_value_t v = vp->pvb_value;
    const char *result = NULL;

    /*
     * Every branch below returns storage that outlives this call (the
     * variable's own string, a text node's text, a run-time string
     * made here, or a static string literal) rather than a
     * buffer shared across calls.  xo_eval's multi-argument functions
     * (e.g. concat()) evaluate all of their arguments -- each a separate
     * call into this function -- before combining the results, so a
     * single shared scratch buffer (as xfd_value_buf is, for the
     * single-value-at-a-time @attr lookups in pin_filter_data_value_of)
     * would have later arguments silently overwrite earlier ones.
     */
    switch (v.pv_type) {
    case PVT_STRING:
    case PVT_NUMBER:
	result = pin_exec_value_str(esp, pwp, v);
	break;

    case PVT_BOOLEAN:
	result = (v.pv_flags & PVF_TRUE) ? "true" : "false";
	break;

    case PVT_NODE:
	result = pin_filter_node_text_keep(esp, pwp, nus_node_id(v.pv_atom));
	break;

    case PVT_NODESET:
	if (v.pv_atom < esp->pes_nodeset_count) {
	    pin_ns_entry_t *ns = &esp->pes_nodesets[v.pv_atom];
	    if (ns->pne_count > 0)
		result = pin_filter_node_text_keep(esp, pwp,
				nus_node_id(ns->pne_nodes[0]));
	}
	break;

    case PVT_NULL:
    default:
	result = NULL;
	break;
    }

    return result;
}

/*
 * Node-set ops for the eval filter.  libxo's evaluator walks the
 * retained tree through these: a node is a pin node atom and a
 * node-set is a slot in dp->xfd_sets.
 */
pin_filter_ns_t *
pin_filter_ns_addr (xo_filter_data_t *dp, xo_eval_ns_t ns)
{
    if (ns == 0 || ns > dp->xfd_sets_count)
	return NULL;

    pin_filter_ns_t *nsp = &dp->xfd_sets[ns - 1];
    return nsp->pfn_refs ? nsp : NULL;
}

xo_eval_ns_t
pin_filter_ns_alloc (xo_filter_data_t *dp)
{
    uint32_t slot;

    for (slot = 0; slot < dp->xfd_sets_count; slot++)
	if (dp->xfd_sets[slot].pfn_refs == 0)
	    break;

    if (slot == dp->xfd_sets_count) {
	if (dp->xfd_sets_count == dp->xfd_sets_max) {
	    uint32_t newmax = dp->xfd_sets_max ? dp->xfd_sets_max * 2 : 8;
	    pin_filter_ns_t *newp = xo_realloc(dp->xfd_sets,
					     newmax * sizeof(*newp));
	    if (newp == NULL)
		return 0;

	    dp->xfd_sets = newp;
	    dp->xfd_sets_max = newmax;
	}

	memset(&dp->xfd_sets[slot], 0, sizeof(dp->xfd_sets[slot]));
	dp->xfd_sets_count += 1;
    }

    dp->xfd_sets[slot].pfn_count = 0;
    dp->xfd_sets[slot].pfn_refs = 1;
    return slot + 1;
}

static void
pin_filter_ns_free (xo_filter_data_t *dp, xo_eval_ns_t ns)
{
    pin_filter_ns_t *nsp = pin_filter_ns_addr(dp, ns);
    if (nsp == NULL)
	return;

    nsp->pfn_refs -= 1;
    if (nsp->pfn_refs == 0)
	nsp->pfn_count = 0;
}

int
pin_filter_ns_append_id (pin_filter_ns_t *nsp, nus_node_id_t id)
{
    if (nsp->pfn_count == nsp->pfn_max) {
	uint32_t newmax = nsp->pfn_max ? nsp->pfn_max * 2 : 8;
	nus_node_id_t *newp = xo_realloc(nsp->pfn_nodes,
					 newmax * sizeof(*newp));
	if (newp == NULL)
	    return -1;

	nsp->pfn_nodes = newp;
	nsp->pfn_max = newmax;
    }

    nsp->pfn_nodes[nsp->pfn_count] = id;
    nsp->pfn_count += 1;
    return 0;
}

static int
pin_filter_ns_append (xo_filter_data_t *dp, xo_eval_ns_t ns,
		      xo_eval_node_t node)
{
    pin_filter_ns_t *nsp = pin_filter_ns_addr(dp, ns);
    if (nsp == NULL || node == 0)
	return -1;

    return pin_filter_ns_append_id(nsp, nus_node_id(node));
}

uint32_t
pin_filter_ns_count (xo_filter_data_t *dp, xo_eval_ns_t ns)
{
    pin_filter_ns_t *nsp = pin_filter_ns_addr(dp, ns);
    return nsp ? nsp->pfn_count : 0;
}

xo_eval_node_t
pin_filter_ns_get (xo_filter_data_t *dp, xo_eval_ns_t ns, uint32_t idx)
{
    pin_filter_ns_t *nsp = pin_filter_ns_addr(dp, ns);
    if (nsp == NULL || idx >= nsp->pfn_count)
	return 0;

    return pin_filter_node_handle(nsp->pfn_nodes[idx]);
}

static xo_eval_ns_t
pin_filter_ns_copy (xo_filter_data_t *dp, xo_eval_ns_t ns)
{
    pin_filter_ns_t *nsp = pin_filter_ns_addr(dp, ns);
    if (nsp == NULL)
	return 0;

    nsp->pfn_refs += 1;
    return ns;
}

uint32_t
pin_filter_ns_take (xo_filter_t *xfp, uint32_t ns)
{
    xo_filter_data_t *dp = xo_filter_get_data_ptr(xfp);
    pin_exec_state_t *esp = dp ? dp->xfd_esp : NULL;
    pin_filter_ns_t *nsp = dp ? pin_filter_ns_addr(dp, ns) : NULL;
    uint32_t idx = UINT32_MAX;

    if (esp && nsp) {
	idx = pin_exec_nodeset_alloc(esp);
	for (uint32_t i = 0; idx != UINT32_MAX && i < nsp->pfn_count; i++) {
	    uint32_t atom = pa_fixed_atom_of(
		    nus_node_id_atom_of(nsp->pfn_nodes[i]));
	    pin_exec_nodeset_append(esp, idx, atom);
	}
    }

    if (dp)
	pin_filter_ns_free(dp, ns);
    return idx;
}

bool
pin_filter_ns_test (xo_filter_t *xfp, uint32_t ns)
{
    xo_filter_data_t *dp = xo_filter_get_data_ptr(xfp);
    pin_filter_ns_t *nsp = dp ? pin_filter_ns_addr(dp, ns) : NULL;
    bool found = nsp && nsp->pfn_count > 0;

    if (dp)
	pin_filter_ns_free(dp, ns);
    return found;
}

#define PIN_XSL_URI "http://www.w3.org/1999/XSL/Transform"
#define PIN_XML_URI "http://www.w3.org/XML/1998/namespace"
#define PIN_SLAX_URI "http://xml.libslax.org/slax"

/*
 * Find the URI bound to "prefix" in the running expression's
 * namespace bindings, nearest first.  Returns FALSE when it's unbound,
 * or when no node can have it (it was never interned).
 */
static bool
pin_filter_prefix_uri (xo_filter_data_t *dp, const char *prefix,
		       nus_name_id_t *urip)
{
    for (size_t i = dp->xfd_compile_ns_count; i > 0; i--) {
	const nus_ns_map_t *nsp = &dp->xfd_compile_ns[i - 1];
	const char *pfx = nus_namepool_string(dp->xfd_workspace,
					      nsp->nnm_prefix);
	if (pfx == NULL || strcmp(pfx, prefix) != 0)
	    continue;

	/* The stylesheet's atom may not be the input's; go by string */
	const char *uri = nus_namepool_string(dp->xfd_workspace,
					      nsp->nnm_uri);
	if (uri == NULL)
	    return FALSE;
	*urip = nus_namepool_atom(dp->xfd_workspace, uri, FALSE);
	return !nus_name_id_is_null(*urip);
    }

    /* "xml" is bound without a declaration */
    if (strcmp(prefix, "xml") == 0) {
	*urip = nus_namepool_atom(dp->xfd_workspace, PIN_XML_URI, FALSE);
	return !nus_name_id_is_null(*urip);
    }

    return FALSE;
}

/* Callback for nus_nav_step: add a node to the filter's node-set */
static int
pin_filter_step_add (void *opaque, nus_node_id_t id)
{
    return pin_filter_ns_append_id(opaque, id);
}

/* The pin_nav node test type for an XO_NTEST_* value */
static nus_nav_test_type_t
pin_filter_test_type (xo_eval_ntest_t ntest)
{
    switch (ntest) {
    case XO_NTEST_NAME:
    case XO_NTEST_NAME_ANY_NS:
        return NUS_NAV_TEST_NAME;

    case XO_NTEST_STAR:
        return NUS_NAV_TEST_STAR;

    case XO_NTEST_TEXT:
        return NUS_NAV_TEST_TEXT;

    case XO_NTEST_NODE:
        return NUS_NAV_TEST_NODE;

    case XO_NTEST_COMMENT:
        return NUS_NAV_TEST_COMMENT;

    case XO_NTEST_PI:
        return NUS_NAV_TEST_PI;
    }

    return NUS_NAV_TEST_NONE;
}

/*
 * The pin_nav axis for an XO_AXIS_* value, or 0 (which nus_nav_step
 * rejects) for one it doesn't know.
 */
static nus_nav_axis_t
pin_filter_axis (xo_eval_axis_t axis)
{
    switch (axis) {
    case XO_AXIS_SELF:
        return NUS_NAV_AXIS_SELF;

    case XO_AXIS_CHILD:
        return NUS_NAV_AXIS_CHILD;

    case XO_AXIS_ATTRIBUTE:
        return NUS_NAV_AXIS_ATTRIBUTE;

    case XO_AXIS_PARENT:
        return NUS_NAV_AXIS_PARENT;

    case XO_AXIS_ANCESTOR:
        return NUS_NAV_AXIS_ANCESTOR;

    case XO_AXIS_ANCESTOR_OR_SELF:
        return NUS_NAV_AXIS_ANCESTOR_OR_SELF;

    case XO_AXIS_DESCENDANT:
        return NUS_NAV_AXIS_DESCENDANT;

    case XO_AXIS_DESCENDANT_OR_SELF:
        return NUS_NAV_AXIS_DESCENDANT_OR_SELF;

    case XO_AXIS_FOLLOWING_SIBLING:
        return NUS_NAV_AXIS_FOLLOWING_SIBLING;

    case XO_AXIS_PRECEDING_SIBLING:
        return NUS_NAV_AXIS_PRECEDING_SIBLING;
    }

    return 0;
}

/*
 * Take one step for the evaluator.  A name test's prefix is resolved
 * here, against the expression's namespace bindings; a "*:name" test
 * (XO_NTEST_NAME_ANY_NS, given just the local name) needs none.  The
 * walk itself is nus_nav_step.
 */
static int
pin_filter_step (xo_filter_data_t *dp, xo_eval_node_t node,
		 xo_eval_axis_t axis, xo_eval_ntest_t ntest,
		 const char *name, ssize_t len, xo_eval_ns_t ns)
{
    nus_workspace_t *pwp = dp->xfd_workspace;
    pin_filter_ns_t *nsp = pin_filter_ns_addr(dp, ns);
    nus_node_t *np = pin_filter_node_addr(dp, node);
    if (nsp == NULL || np == NULL)
	return -1;

    nus_nav_test_t test = {
	.nnvt_type = pin_filter_test_type(ntest),
	.nnvt_principal = (axis == XO_AXIS_ATTRIBUTE)
	    ? NUS_TYPE_ATTRIB : NUS_TYPE_ELT,
	.nnvt_name = nus_name_id_null_atom(),
	.nnvt_uri = nus_name_id_null_atom(),
    };

    if (ntest == XO_NTEST_NAME) {
	if (name == NULL || len < 0 || len >= 1024)
	    return -1;

	char nbuf[len + 1];
	memcpy(nbuf, name, (size_t) len);
	nbuf[len] = '\0';

	/* "p:foo" or "p:*": the prefix is the expression's binding */
	char *local = nbuf;
	char *colon = strchr(nbuf, ':');
	if (colon) {
	    *colon = '\0';
	    local = colon + 1;
	    if (!pin_filter_prefix_uri(dp, nbuf, &test.nnvt_uri))
		return 0;	/* Unbound, or a URI no node has */
	    test.nnvt_ns_star = (strcmp(local, "*") == 0);
	}

	/* A name that was never interned can't match any node */
	if (!test.nnvt_ns_star) {
	    test.nnvt_name = nus_namepool_atom(pwp, local, FALSE);
	    if (nus_name_id_is_null(test.nnvt_name))
		return 0;
	}

    } else if (ntest == XO_NTEST_NAME_ANY_NS) {
        if (name == NULL || len < 0 || len >= 1024)
            return -1;

        char nbuf[len + 1];
        memcpy(nbuf, name, (size_t) len);
        nbuf[len] = '\0';

        test.nnvt_any_ns = TRUE;
        test.nnvt_name = nus_namepool_atom(pwp, nbuf, FALSE);
        if (nus_name_id_is_null(test.nnvt_name))
            return 0;

    } else if (ntest == XO_NTEST_PI && name && len >= 0) {
	test.nnvt_target = name;
	test.nnvt_target_len = (size_t) len;
    }

    return nus_nav_step(pwp, nus_node_id(node), pin_filter_axis(axis), &test,
			pin_filter_step_add, nsp);
}

static const char *
pin_filter_string_value (xo_filter_data_t *dp, xo_eval_node_t node)
{
    nus_node_t *np = pin_filter_node_addr(dp, node);
    if (np == NULL)
	return "";

    return nus_nav_string_value(dp->xfd_workspace, np, &dp->xfd_string_buf);
}

/*
 * The qualified name of a node, for name().  local-name() takes it
 * from here, less the prefix.
 */
static const char *
pin_filter_node_name (xo_filter_data_t *dp, xo_eval_node_t node)
{
    nus_node_t *np = pin_filter_node_addr(dp, node);
    if (np == NULL)
	return "";

    return nus_nav_node_name(dp->xfd_workspace, np, &dp->xfd_name_buf);
}

/*
 * The namespace URI of a node, for namespace-uri(), or "".
 */
static const char *
pin_filter_node_ns_uri (xo_filter_data_t *dp, xo_eval_node_t node)
{
    nus_workspace_t *pwp = dp->xfd_workspace;
    nus_node_t *np = pin_filter_node_addr(dp, node);
    if (np == NULL || (np->nn_type != NUS_TYPE_ELT
		       && np->nn_type != NUS_TYPE_ATTRIB))
	return "";

    const char *uri = nus_namepool_string(pwp, nus_nav_node_uri(pwp, np));
    return uri ? uri : "";
}

static int
pin_filter_doc_compare (xo_filter_data_t *dp, xo_eval_node_t node1,
			xo_eval_node_t node2)
{
    return nus_nav_doc_compare(dp->xfd_workspace, nus_node_id(node1),
			       nus_node_id(node2));
}

/*
 * The value of the global variable "name", or NULL.  A global whose
 * value is a reference to another global ("$other") resolves one
 * level, as PIN_OP_LOAD_VAR does.
 */
static const char *
pin_filter_global_of (xo_filter_data_t *dp, const char *name, ssize_t nlen)
{
    pin_rulebook_t *prbp = dp->xfd_rulebook;
    nus_workspace_t *pwp = dp->xfd_workspace;

    if (prbp == NULL || name == NULL)
	return NULL;
    if (nlen < 0)
	nlen = (ssize_t) strlen(name);

    nus_name_id_t nid = pin_filter_name_find(pwp, name, (size_t) nlen);
    if (nus_name_id_is_null(nid))
	return NULL;

    nus_name_id_t gval = pin_rulebook_global_find(prbp, nid);

    return nus_name_id_is_null(gval) ? NULL : nus_namepool_string(pwp, gval);
}

/*
 * A variable for the eval filter: a node or node-set variable gives
 * libxo a node-set, so paths can start from it ("$dot/@location").
 * Booleans and numbers keep their types; other values go through
 * pin_filter_data_variable_of as strings.  While running, a name with
 * no binding in scope and no global is an error, which stops the run.
 */
static xo_eval_ext_value_t
pin_filter_value_ext (xo_filter_data_t *dp, pin_exec_state_t *esp,
		      pin_value_t v);

static xo_eval_ext_value_t
pin_filter_variable_value (xo_filter_data_t *dp, const char *name,
			   ssize_t nlen)
{
    xo_eval_ext_value_t rv = { .xee_type = XO_EVAL_EXT_MISSING };
    pin_var_binding_t *vp = pin_filter_data_variable_find(dp, name, nlen);
    if (vp == NULL) {
	rv.xee_str = pin_filter_global_of(dp, name, nlen);
	if (rv.xee_str)
	    rv.xee_type = XO_EVAL_EXT_STRING;
	else if (dp->xfd_esp && dp->xfd_rulebook)	/* Running: not bound */
	    rv.xee_type = XO_EVAL_EXT_ERROR;
	return rv;
    }

    pin_value_t v = vp->pvb_value;
    if (v.pv_type != PVT_STRING && v.pv_type != PVT_NULL)
	return pin_filter_value_ext(dp, dp->xfd_esp, v);

    const char *str = pin_filter_data_variable_of(dp, name, nlen);
    if (str != NULL) {
	rv.xee_type = XO_EVAL_EXT_STRING;
	rv.xee_str = str;
    }

    return rv;
}

/*
 * A pin value as libxo's evaluator takes it: nodes become a new
 * node-set, and strings point at the value's own storage.
 */
static xo_eval_ext_value_t
pin_filter_value_ext (xo_filter_data_t *dp, pin_exec_state_t *esp,
		      pin_value_t v)
{
    xo_eval_ext_value_t rv = { .xee_type = XO_EVAL_EXT_MISSING };

    if (v.pv_type == PVT_NODE || v.pv_type == PVT_NODESET) {
	xo_eval_ns_t ns = pin_filter_ns_alloc(dp);
	pin_filter_ns_t *nsp = pin_filter_ns_addr(dp, ns);
	if (nsp == NULL)
	    return rv;

	if (v.pv_type == PVT_NODE) {
	    pin_filter_ns_append_id(nsp, nus_node_id(v.pv_atom));
	} else if (v.pv_atom < esp->pes_nodeset_count) {
	    pin_ns_entry_t *nep = &esp->pes_nodesets[v.pv_atom];
	    for (uint32_t i = 0; i < nep->pne_count; i++)
		pin_filter_ns_append_id(nsp, nus_node_id(nep->pne_nodes[i]));
	}

	rv.xee_type = XO_EVAL_EXT_NODESET;
	rv.xee_ns = ns;
	return rv;
    }

    if (v.pv_type == PVT_BOOLEAN) {
	rv.xee_type = XO_EVAL_EXT_BOOLEAN;
	rv.xee_bool = (v.pv_flags & PVF_TRUE) != 0;
	return rv;
    }

    if (v.pv_type == PVT_NUMBER) {
	const char *num = pin_exec_value_str(esp, dp->xfd_workspace, v);
	rv.xee_type = XO_EVAL_EXT_NUMBER;
	rv.xee_num = *num ? strtod(num, NULL) : NAN;
	return rv;
    }

    if (v.pv_type == PVT_STRING) {
	rv.xee_type = XO_EVAL_EXT_STRING;
	rv.xee_str = pin_exec_value_str(esp, dp->xfd_workspace, v);
    }

    return rv;
}

/*
 * The dynamic-loading provider's callbacks (libslax, via
 * pin_set_dyn_ops(), typically called once from slaxEnable()), or NULL
 * if none has been registered (e.g. libslax was never linked/
 * initialized -- the normal, fully-supported state for a libpin-only
 * application).
 */
static const pin_dyn_ops_t *pin_dyn_ops;

void
pin_set_dyn_ops (const pin_dyn_ops_t *ops)
{
    pin_dyn_ops = ops;
}

bool
pin_filter_has_element (const char *local, const char *uri)
{
    if (pin_dyn_ops == NULL || pin_dyn_ops->pdo_version < 4
	    || pin_dyn_ops->pdo_find_element == NULL)
	return false;

    return pin_dyn_ops->pdo_find_element(local, uri) != 0;
}

#define PIN_XALAN_REDIRECT_URI "org.apache.xalan.xslt.extensions.Redirect"
#define PIN_EXSLT_COMMON_URI "http://exslt.org/common"
#define PIN_SAXON_URI "http://icl.com/saxon"

int
pin_filter_redirect_kind (const char *local, const char *uri)
{
    if (strcmp(uri, PIN_XALAN_REDIRECT_URI) == 0
            && strcmp(local, "write") == 0)
        return PIN_REDIRECT_KIND_XALAN;

    if (strcmp(uri, PIN_EXSLT_COMMON_URI) == 0
            && strcmp(local, "document") == 0)
        return PIN_REDIRECT_KIND_EXSLT;

    if (strcmp(uri, PIN_SAXON_URI) == 0 && strcmp(local, "output") == 0)
        return PIN_REDIRECT_KIND_SAXON;

    return PIN_REDIRECT_KIND_NONE;
}

int
pin_filter_trace_enabled (void)
{
    if (pin_dyn_ops == NULL || pin_dyn_ops->pdo_version < 5
            || pin_dyn_ops->pdo_trace_enabled == NULL
            || pin_dyn_ops->pdo_trace == NULL)
        return FALSE;

    return pin_dyn_ops->pdo_trace_enabled() != 0;
}

/*
 * Write a slax:trace value through the provider, as libslax does: a
 * string as is, a number as "%f", a boolean as "true" or "false", and
 * each node of a node-set as a libxml2 copy (a fragment's root is the
 * copy's doc).
 */
void
pin_filter_trace (xo_filter_t *xfp, pin_exec_state_t *esp, pin_value_t v)
{
    xo_filter_data_t *dp = xo_filter_get_data_ptr(xfp);
    char buf[64];

    if (dp == NULL || !pin_filter_trace_enabled())
        return;

    switch (v.pv_type) {
    case PVT_STRING:
        pin_dyn_ops->pdo_trace(NULL,
                               pin_exec_value_str(esp, dp->xfd_workspace, v));
        break;

    case PVT_NUMBER:;
        const char *num = pin_exec_value_str(esp, dp->xfd_workspace, v);
        snprintf(buf, sizeof(buf), "%f", *num ? strtod(num, NULL) : NAN);
        pin_dyn_ops->pdo_trace(NULL, buf);
        break;

    case PVT_BOOLEAN:
        pin_dyn_ops->pdo_trace(NULL, (v.pv_flags & PVF_TRUE)
                               ? "true" : "false");
        break;

    case PVT_NODE:
    case PVT_NODESET:;
        pin_exec_state_t *saved_esp = dp->xfd_esp;
        dp->xfd_esp = esp;

        xo_eval_ext_value_t arg = pin_filter_value_ext(dp, esp, v);
        xmlNodeSetPtr setp = xmlXPathNodeSetCreate(NULL);
        xmlDocPtr docp = NULL;

        if (arg.xee_type == XO_EVAL_EXT_NODESET && setp != NULL)
            docp = pin_dyn_copy_nodes(dp, 1, &arg, &setp);

        for (int i = 0; docp && i < setp->nodeNr; i++)
            pin_dyn_ops->pdo_trace(setp->nodeTab[i], NULL);

        if (setp)
            xmlXPathFreeNodeSet(setp);
        if (docp)
            pin_dyn_free_doc(dp, docp);
        if (arg.xee_type == XO_EVAL_EXT_NODESET)
            pin_filter_ns_free(dp, arg.xee_ns);

        dp->xfd_esp = saved_esp;
        break;

    default:
        break;
    }
}

/*
 * Only the eval filter makes node-sets, so its ops serve every typed
 * argument.
 */
static xo_filter_data_ops_t pin_filter_eval_ops;

char *
pin_dyn_string (xo_filter_data_t *dp, const xo_eval_ext_value_t *xeep)
{
    return xo_eval_ext_string(dp, &pin_filter_eval_ops, xeep);
}

void
pin_dyn_free (char *str)
{
    xo_free(str);
}

/*
 * Split a possibly-prefixed XPath function name ("slax:printf") into
 * its prefix and local parts. Pure string work -- no namespace lookup.
 * The prefix is copied into 'prefix', which must hold strlen(name)
 * bytes; *localp points into 'name'.  Returns FALSE if 'name' has no
 * ':', meaning it isn't a namespace-prefixed call at all and so isn't
 * ours to resolve, or if either part is empty.
 */
static int
pin_split_qname (const char *name, char *prefix, const char **localp)
{
    const char *colon = strchr(name, ':');
    if (colon == NULL)
	return FALSE;

    size_t plen = (size_t) (colon - name);
    if (plen == 0 || colon[1] == '\0')
	return FALSE;

    memcpy(prefix, name, plen);
    prefix[plen] = '\0';
    *localp = colon + 1;
    return TRUE;
}

/* Replace *strp with a copy of 'str', or NULL for NULL or no memory */
static void
pin_filter_set_string (char **strp, const char *str)
{
    if (*strp != NULL)
	xo_free(*strp);

    *strp = str ? pin_strdup(str) : NULL;
}

/*
 * xfdo_find_function hook: resolve a namespace-prefixed function name
 * (e.g. "slax:printf") that the compiled evaluator's built-in table
 * doesn't recognize. A thin forwarder to the pin_dyn_ops_t provider, if
 * any -- no libxml2-XPath/libxslt/libslax symbol is touched here; see
 * build/plans/slax-funcs.rst, Part 2 point 4.
 *
 * Resolution order: first, search the in-scope prefix/uri bindings
 * recorded via pin_filter_set_compile_ns, searched from the end
 * (innermost/most-recent) backward so the nearest declaration wins,
 * exactly like ordinary XML prefix-shadowing. Only when that misses --
 * no bindings were recorded, or none match 'prefix' -- fall back to the
 * pin_dyn_ops_t provider's pdo_resolve_prefix. This matches Concrete
 * step 5 / Design step 2a in the plan.
 *
 * This hook runs twice per call site: once at compile time (to learn
 * the arity) and again at runtime (xo_eval_func_external re-resolves
 * rather than caching -- see its doc comment in xo_filter.c), both
 * against the shared rulebook-wide eval filter. The bindings in scope
 * therefore can't be the compiler's own transient namespace stack --
 * it's freed once compilation finishes -- so pin_op_push_eval snapshots
 * it into the rulebook (pin_rulebook_eval_prog_add's ns_bindings/
 * ns_count) and pin_op_eval (pin_exec.c) reinstates that program's own
 * snapshot via pin_filter_set_compile_ns before every run.
 *
 * A match pattern's predicate is compiled inside libxo's filter
 * (xo_filter_pred_prog), with no bindings of its own.  So the
 * template compiler rewrites each call whose prefix is in scope as
 * "{uri}local" (pin_compile_pattern_calls), which is taken as is.  A
 * prefix that isn't in scope keeps its name and goes to
 * pdo_resolve_prefix.
 */
/*
 * Name/desc/arghelp of the most recent successful pdo_find_function
 * resolution, stashed here because pin_filter_find_function's own
 * signature is fixed by xo_filter.h's xfdo_find_function vtable member
 * (nargsp/min_argsp only -- no room for a hint).  pin_op_push_eval
 * reads these back, via pin_filter_last_function_help() below, to build
 * a "consider: ..." hint when a compile fails on an arity mismatch for
 * this function.  Only meaningful immediately after a failed compile;
 * a later, unrelated runtime re-resolution (see this function's own
 * doc comment) may silently overwrite it, but by then any diagnostic
 * for the earlier compile failure has already been reported.
 */
static char *pin_filter_last_func_name;
static const char *pin_filter_last_func_desc;
static const char *pin_filter_last_func_arghelp;
static int pin_filter_last_func_set;

void
pin_filter_last_function_help (const char **namep, const char **descp,
				const char **arghelpp)
{
    if (!pin_filter_last_func_set) {
	if (namep)
	    *namep = NULL;
	if (descp)
	    *descp = NULL;
	if (arghelpp)
	    *arghelpp = NULL;
	return;
    }

    if (namep)
	*namep = pin_filter_last_func_name;
    if (descp)
	*descp = pin_filter_last_func_desc;
    if (arghelpp)
	*arghelpp = pin_filter_last_func_arghelp;
}

/*
 * Why the most recent prefixed name failed to resolve, for
 * pin_filter_data_error() to add to libxo's "unknown function"
 * message.  pin_filter_function_uri() records each name it splits,
 * with its URI, or with no URI when the prefix isn't declared.  A
 * lookup that finds the name clears it.
 */
static char *pin_filter_miss_name;
static char *pin_filter_miss_prefix;
static char *pin_filter_miss_uri;	/* NULL when not declared */
static int pin_filter_miss_set;

static void
pin_filter_note_miss (const char *name, const char *prefix, const char *uri)
{
    pin_filter_set_string(&pin_filter_miss_name, name);
    pin_filter_set_string(&pin_filter_miss_prefix, prefix);
    pin_filter_set_string(&pin_filter_miss_uri, uri);
    pin_filter_miss_set = (pin_filter_miss_name != NULL
			   && pin_filter_miss_prefix != NULL
			   && (uri == NULL || pin_filter_miss_uri != NULL));
}

/*
 * Split 'name' and find the URI for its prefix, as described above.
 * 'buf' is scratch space that must hold strlen(name) + 1 bytes; see
 * PIN_QNAME_BUF.  *localp points into 'name'.  *urip points into
 * 'buf', the namepool, or the provider's buffer, so it's good until
 * the next call.  Returns FALSE when the name isn't ours or the
 * prefix is unknown.
 */
#define PIN_QNAME_BUF(_name) ((char *) alloca(strlen(_name) + 1))

static int
pin_filter_function_uri (xo_filter_data_t *dp, const char *name,
			 char *buf, const char **localp, const char **urip)
{
    /* A pattern's call already names its URI (pin_compile_pattern_calls) */
    if (name[0] == '{') {
	const char *ep = strchr(name, '}');
	if (ep == NULL)
	    return FALSE;

	size_t ulen = (size_t) (ep - name - 1);
	if (ulen == 0 || ep[1] == '\0')
	    return FALSE;

	memcpy(buf, name + 1, ulen);
	buf[ulen] = '\0';
	*urip = buf;
	*localp = ep + 1;
	return TRUE;
    }

    char *prefix = buf;
    if (!pin_split_qname(name, prefix, localp))
	return FALSE;			/* no colon; not ours */

    const char *found = NULL;

    if (dp != NULL && dp->xfd_compile_ns != NULL) {
	for (size_t i = dp->xfd_compile_ns_count; i > 0; i--) {
	    const nus_ns_map_t *nsp = &dp->xfd_compile_ns[i - 1];
	    const char *pfx = nus_namepool_string(dp->xfd_workspace,
						   nsp->nnm_prefix);
	    if (pfx != NULL && strcmp(pfx, prefix) == 0) {
		found = nus_namepool_string(dp->xfd_workspace, nsp->nnm_uri);
		break;
	    }
	}
    }

    if (found == NULL) {
	if (pin_dyn_ops == NULL || pin_dyn_ops->pdo_resolve_prefix == NULL)
	    return FALSE;		/* no provider registered */

	found = pin_dyn_ops->pdo_resolve_prefix(prefix);
	if (found == NULL) {
	    pin_filter_note_miss(name, prefix, NULL);
	    return FALSE;		/* unknown prefix */
	}
    }

    pin_filter_note_miss(name, prefix, found);
    *urip = found;
    return TRUE;
}

/* Record the outcome of a lookup for pin_filter_last_function_help() */
static void
pin_filter_note_function (const char *name, int found, const char *desc,
			  const char *arghelp)
{
    if (!found) {
	pin_filter_last_func_set = 0;
	return;
    }

    pin_filter_miss_set = 0;

    pin_filter_set_string(&pin_filter_last_func_name, name);
    pin_filter_last_func_desc = desc;
    pin_filter_last_func_arghelp = arghelp;
    pin_filter_last_func_set = (pin_filter_last_func_name != NULL);
}

/*
 * An argument from libxo as a pin value.  libxo owns the argument, so
 * a node-set is copied.
 */
static pin_value_t
pin_filter_value_pin (xo_filter_data_t *dp, pin_exec_state_t *esp,
		      const xo_eval_ext_value_t *xeep)
{
    pin_value_t v;

    switch (xeep->xee_type) {
    case XO_EVAL_EXT_STRING:
	return pin_exec_str_value(esp, PVT_STRING, xeep->xee_str ?: "",
				  xeep->xee_str ? strlen(xeep->xee_str) : 0);

    case XO_EVAL_EXT_NUMBER:;
	char *num = xo_eval_number_string(xeep->xee_num);
	const char *nstr = num ?: "NaN";
	v = pin_exec_str_value(esp, PVT_NUMBER, nstr, strlen(nstr));
	xo_free(num);
	return v;

    case XO_EVAL_EXT_BOOLEAN:
	return pin_value_bool(xeep->xee_bool);

    case XO_EVAL_EXT_NODESET:;
	pin_filter_ns_t *nsp = pin_filter_ns_addr(dp, xeep->xee_ns);
	uint32_t idx = pin_exec_nodeset_alloc(esp);
	if (idx == UINT32_MAX)
	    break;

	for (uint32_t i = 0; nsp && i < nsp->pfn_count; i++)
	    pin_exec_nodeset_append(esp, idx, pa_fixed_atom_of(
		    nus_node_id_atom_of(nsp->pfn_nodes[i])));
	return pin_value_nodeset(idx);

    default:
	break;
    }

    return pin_value_null();
}

/*
 * Call the func:function that the lookup just before this call found.
 * libxo looks a function up by name each time it calls it, so
 * xfd_func is always this call's.  The body runs in the parser's own
 * exec state, inside whatever evaluation is calling it, so the eval
 * filter's per-run state is put back afterwards.
 */
static xo_eval_ext_value_t
pin_filter_function_call (xo_filter_data_t *dp, int argc,
			  const xo_eval_ext_value_t *argv)
{
    xo_eval_ext_value_t rv = { .xee_type = XO_EVAL_EXT_STRING, .xee_str = "" };
    pin_function_t *pfp = dp->xfd_func;
    pin_parse_t *parsep = dp->xfd_parse;

    if (pfp == NULL || parsep == NULL || nus_op_id_is_null(pfp->pf_ops))
	return rv;

    pin_exec_state_t *esp = &parsep->pp_exec;
    pin_exec_state_t *saved_esp = dp->xfd_esp;
    const nus_ns_map_t *saved_ns = dp->xfd_compile_ns;
    size_t saved_ns_count = dp->xfd_compile_ns_count;

    const xo_eval_ctx_t *ctxp = xo_filter_eval_context(dp->xfd_filter);
    nus_node_id_t ctx = (ctxp && ctxp->xec_node)
	? nus_node_id(ctxp->xec_node) : pin_exec_context(esp);

    pin_exec_marks_t marks;
    pin_exec_marks_save(esp, &marks);

    uint32_t nparams = 0;
    for (int i = 0; i < argc && (uint32_t) i < pfp->pf_param_count; i++) {
	pin_value_t v = pin_filter_value_pin(dp, esp, &argv[i]);
	pin_exec_stage_pending_param(esp,
		nus_name_id_atom_of(pfp->pf_params[i]), v);
	nparams += 1;
    }

    pin_value_t result;
    pin_exec_run_function(esp, parsep, pfp->pf_ops, ctx, nparams, &result);

    dp->xfd_esp = saved_esp;
    dp->xfd_compile_ns = saved_ns;
    dp->xfd_compile_ns_count = saved_ns_count;

    if (result.pv_type != PVT_NULL)
	rv = pin_filter_value_ext(dp, esp, result);

    /* The marks_restore below may free the result's string */
    if (rv.xee_type == XO_EVAL_EXT_STRING && rv.xee_str != NULL) {
	xo_buffer_t *xbp = &dp->xfd_result_buf;
	xo_buf_reset(xbp);
	xo_buf_append(xbp, rv.xee_str, (ssize_t) strlen(rv.xee_str) + 1);
	rv.xee_str = xo_buf_data(xbp, 0);
    }

    pin_exec_marks_restore(esp, parsep, &marks);
    return rv;
}

/*
 * A func:function in the rulebook answers before any extension
 * library.  It's kept in xfd_func for pin_filter_function_call.
 */
static pin_function_t *
pin_filter_find_stylesheet_function (xo_filter_data_t *dp, const char *local,
				     const char *uri, int *nargsp,
				     int *min_argsp)
{
    if (dp == NULL || dp->xfd_rulebook == NULL)
	return NULL;

    nus_workspace_t *pwp = dp->xfd_workspace;
    nus_name_id_t uri_id = nus_namepool_atom(pwp, uri, FALSE);
    nus_name_id_t local_id = nus_namepool_atom(pwp, local, FALSE);
    if (nus_name_id_is_null(uri_id) || nus_name_id_is_null(local_id))
	return NULL;

    pin_function_t *pfp = pin_rulebook_function_find(dp->xfd_rulebook,
						      uri_id, local_id);
    if (pfp == NULL)
	return NULL;

    /*
     * A missing argument takes its param's default, and an extra one
     * is ignored, as libxslt does.
     */
    *nargsp = -1;
    *min_argsp = 0;
    dp->xfd_func = pfp;
    return pfp;
}

/*
 * Namespaces whose node-set() turns a result tree fragment into a
 * node-set: libxslt's own and EXSLT's common.  The first is also
 * slax-ext's, which holds no-rtf().
 */
static const char *const pin_filter_node_set_uris[] = {
    "http://xmlsoft.org/XSLT/namespace",
    "http://exslt.org/common",
    NULL
};

/*
 * node-set(): our fragments are already node-sets, so the argument is
 * the value.  A node-set result is handed to libxo, so it gets its own
 * reference.
 */
static xo_eval_ext_value_t
pin_filter_node_set_call (xo_filter_data_t *dp, int argc,
			  const xo_eval_ext_value_t *argv)
{
    xo_eval_ext_value_t rv = { .xee_type = XO_EVAL_EXT_STRING, .xee_str = "" };

    if (argc != 1)
	return rv;

    rv = argv[0];
    if (rv.xee_type == XO_EVAL_EXT_NODESET)
	rv.xee_ns = pin_filter_ns_copy(dp, rv.xee_ns);

    return rv;
}

/*
 * Return the node-set() function if local and uri name it.
 * slax-ext:no-rtf() gets the same identity function: it only retypes
 * a fragment, and ours are already node-sets.
 */
static xo_eval_ext_fn2_t
pin_filter_find_node_set (const char *local, const char *uri, int *nargsp,
			  int *min_argsp)
{
    if (strcmp(local, "no-rtf") == 0) {
	if (strcmp(uri, pin_filter_node_set_uris[0]) != 0)
	    return NULL;

    } else if (strcmp(local, "node-set") == 0) {
	int i;

	for (i = 0; pin_filter_node_set_uris[i]; i++) {
	    if (strcmp(uri, pin_filter_node_set_uris[i]) == 0)
		break;
	}

	if (pin_filter_node_set_uris[i] == NULL)
	    return NULL;

    } else
	return NULL;

    *nargsp = 1;
    *min_argsp = 1;
    return pin_filter_node_set_call;
}

int
pin_filter_is_node_set (xo_filter_t *xfp, const nus_ns_map_t *bindings,
			size_t count, const char *name)
{
    const char *local, *uri;
    int nargs, min_args;

    pin_filter_set_compile_ns(xfp, bindings, count);

    xo_filter_data_t *dp = xo_filter_get_data_ptr(xfp);
    if (!pin_filter_function_uri(dp, name, PIN_QNAME_BUF(name),
				 &local, &uri))
	return FALSE;

    return (pin_filter_find_node_set(local, uri, &nargs, &min_args) != NULL);
}

pin_function_t *
pin_filter_function_lookup (xo_filter_t *xfp, pin_rulebook_t *rb,
			    const char *name)
{
    const char *local, *uri;

    xo_filter_data_t *dp = xo_filter_get_data_ptr(xfp);
    if (!pin_filter_function_uri(dp, name, PIN_QNAME_BUF(name),
				 &local, &uri))
	return NULL;

    nus_workspace_t *pwp = rb->prb_workspace;
    nus_name_id_t uri_id = nus_namepool_atom(pwp, uri, FALSE);
    nus_name_id_t local_id = nus_namepool_atom(pwp, local, FALSE);
    if (nus_name_id_is_null(uri_id) || nus_name_id_is_null(local_id))
	return NULL;

    return pin_rulebook_function_find(rb, uri_id, local_id);
}

static xo_eval_ext_fn_t
pin_filter_find_function (xo_filter_data_t *dp, const char *name,
			   int *nargsp, int *min_argsp)
{
    const char *local, *uri;

    if (!pin_filter_function_uri(dp, name, PIN_QNAME_BUF(name),
				 &local, &uri))
	return NULL;

    if (pin_dyn_ops == NULL || pin_dyn_ops->pdo_find_function == NULL)
	return NULL;

    const char *desc = NULL, *arghelp = NULL;
    xo_eval_ext_fn_t fn = pin_dyn_ops->pdo_find_function(local, uri, nargsp,
							  min_argsp, &desc,
							  &arghelp);
    pin_filter_note_function(name, fn != NULL, desc, arghelp);
    return fn;
}

/*
 * XSLT's own unprefixed functions that libxo leaves to the backend.
 * Each argument comes as a string (pin_dyn_string), and a qname
 * argument resolves its prefix through the call site's bindings
 * (pin_filter_set_compile_ns), as a function name does.
 */

/* Return a string result, kept in xfd_result_buf until the next one */
static xo_eval_ext_value_t
pin_filter_result_string (xo_filter_data_t *dp, const char *str)
{
    xo_buffer_t *xbp = &dp->xfd_result_buf;

    xo_buf_reset(xbp);
    xo_buf_append(xbp, str, (ssize_t) strlen(str) + 1);

    return (xo_eval_ext_value_t) {
	.xee_type = XO_EVAL_EXT_STRING,
	.xee_str = xo_buf_data(xbp, 0),
    };
}

static xo_eval_ext_value_t
pin_filter_result_bool (int val)
{
    return (xo_eval_ext_value_t) {
	.xee_type = XO_EVAL_EXT_BOOLEAN,
	.xee_bool = val ? TRUE : FALSE,
    };
}

/*
 * Split a qname argument into its local part and URI.  An unprefixed
 * name has the URI "".  Returns FALSE when the prefix isn't bound.
 * 'buf' must hold strlen(qname) + 1 bytes (PIN_QNAME_BUF).
 */
static int
pin_filter_qname_arg (xo_filter_data_t *dp, const char *qname, char *buf,
		      const char **localp, const char **urip)
{
    if (strchr(qname, ':') == NULL) {
	*localp = qname;
	*urip = "";
	return TRUE;
    }

    return pin_filter_function_uri(dp, qname, buf, localp, urip);
}

/*
 * system-property(qname): libxslt's strings, so output matches
 * slaxproc without pin.
 */
static xo_eval_ext_value_t
pin_filter_system_property (xo_filter_data_t *dp, int argc UNUSED,
			    const xo_eval_ext_value_t *argv)
{
    char *qname = pin_dyn_string(dp, &argv[0]);
    const char *local, *uri;
    const char *val = "";

    if (qname && pin_filter_qname_arg(dp, qname, PIN_QNAME_BUF(qname),
				      &local, &uri)
	    && strcmp(uri, PIN_XSL_URI) == 0) {
	if (strcmp(local, "version") == 0)
	    val = "1.0";
	else if (strcmp(local, "vendor") == 0)
	    val = "libxslt";
	else if (strcmp(local, "vendor-url") == 0)
	    val = "http://xmlsoft.org/XSLT/";
    }

    pin_dyn_free(qname);
    return pin_filter_result_string(dp, val);
}

/*
 * The XSLT instructions pin compiles, for element-available().
 * Top-level elements aren't instructions, so they aren't here.
 */
static const char *const pin_filter_xsl_instructions[] = {
    "apply-imports", "apply-templates", "attribute", "call-template",
    "choose", "comment", "copy", "copy-of", "element", "for-each", "if",
    "message", "number", "processing-instruction", "text", "value-of",
    "variable", NULL
};

/*
 * Return TRUE if pin runs the element local@uri: an XSLT instruction
 * pin compiles, slax:while, slax:trace, or a redirect element the
 * provider has.  Any other extension element is one pin can't run.
 */
static int
pin_filter_element_known (const char *local, const char *uri)
{
    if (strcmp(uri, PIN_XSL_URI) == 0) {
        for (int i = 0; pin_filter_xsl_instructions[i]; i++)
            if (strcmp(local, pin_filter_xsl_instructions[i]) == 0)
                return TRUE;
        return FALSE;
    }

    if (strcmp(uri, PIN_SLAX_URI) == 0)
        return strcmp(local, "while") == 0 || strcmp(local, "trace") == 0;

    if (pin_filter_redirect_kind(local, uri) != PIN_REDIRECT_KIND_NONE)
        return pin_filter_has_element(local, uri);

    return FALSE;
}

/*
 * element-available(qname): whether pin runs the element qname names.
 */
static xo_eval_ext_value_t
pin_filter_element_available (xo_filter_data_t *dp, int argc UNUSED,
			      const xo_eval_ext_value_t *argv)
{
    char *qname = pin_dyn_string(dp, &argv[0]);
    const char *local, *uri;
    int found = FALSE;

    if (qname && pin_filter_qname_arg(dp, qname, PIN_QNAME_BUF(qname),
                                      &local, &uri))
        found = pin_filter_element_known(local, uri);

    pin_dyn_free(qname);
    return pin_filter_result_bool(found);
}

static int
pin_filter_unprefixed_known (const char *name);

/*
 * function-available(qname): a libxo built-in, one of the functions
 * in this table, a func:function in the stylesheet, a node-set()
 * function, or one the provider has.  The lookups here leave
 * xfd_func alone, since a call that's running may be using it.
 */
static xo_eval_ext_value_t
pin_filter_function_available (xo_filter_data_t *dp, int argc UNUSED,
			       const xo_eval_ext_value_t *argv)
{
    char *qname = pin_dyn_string(dp, &argv[0]);
    const char *local, *uri;
    int nargs, min_args;
    int found = FALSE;

    if (qname == NULL)
	return pin_filter_result_bool(FALSE);

    if (strchr(qname, ':') == NULL) {
	found = xo_eval_func_is_builtin(&pin_filter_eval_ops, qname)
	    || pin_filter_unprefixed_known(qname);

    } else if (pin_filter_function_uri(dp, qname, PIN_QNAME_BUF(qname),
				       &local, &uri)) {
	nus_workspace_t *pwp = dp->xfd_workspace;
	nus_name_id_t uri_id = nus_namepool_atom(pwp, uri, FALSE);
	nus_name_id_t local_id = nus_namepool_atom(pwp, local, FALSE);

	if (dp->xfd_rulebook && !nus_name_id_is_null(uri_id)
		&& !nus_name_id_is_null(local_id)
		&& pin_rulebook_function_find(dp->xfd_rulebook, uri_id,
					      local_id) != NULL)
	    found = TRUE;
	else if (pin_filter_find_node_set(local, uri, &nargs,
					  &min_args) != NULL)
	    found = TRUE;
	else if (pin_dyn_ops != NULL) {
	    if (pin_dyn_ops->pdo_version >= 3
		    && pin_dyn_ops->pdo_find_function2 != NULL
		    && pin_dyn_ops->pdo_find_function2(local, uri, &nargs,
						       &min_args, NULL,
						       NULL) != NULL)
		found = TRUE;
	    else if (pin_dyn_ops->pdo_find_function != NULL
		    && pin_dyn_ops->pdo_find_function(local, uri, &nargs,
						      &min_args, NULL,
						      NULL) != NULL)
		found = TRUE;
	}
    }

    pin_dyn_free(qname);
    return pin_filter_result_bool(found);
}

/* unparsed-entity-uri(name): "", since the input keeps no DTD */
static xo_eval_ext_value_t
pin_filter_unparsed_entity_uri (xo_filter_data_t *dp, int argc UNUSED,
				const xo_eval_ext_value_t *argv UNUSED)
{
    return pin_filter_result_string(dp, "");
}

/*
 * Return TRUE if the xml:lang value 'val' is the language 'lang' or
 * a sublanguage of it ("en" matches "en" and "en-US"), ignoring case.
 */
static int
pin_filter_lang_match (const char *val, const char *lang)
{
    size_t len = strlen(lang);

    if (strncasecmp(val, lang, len) != 0)
	return FALSE;

    return (val[len] == '\0' || val[len] == '-');
}

/* The value of the element's xml:lang attribute, or NULL */
static const char *
pin_filter_lang_attrib (xo_filter_data_t *dp, nus_node_t *np)
{
    nus_workspace_t *pwp = dp->xfd_workspace;

    for (nus_node_id_t cid = nus_node_child(np); !nus_node_id_is_null(cid);
	    cid = nus_node_addr(pwp, cid)->nn_next) {
	nus_node_t *child = nus_node_addr(pwp, cid);
	if (child == NULL || child->nn_depth <= np->nn_depth)
	    break;

	if (child->nn_type != NUS_TYPE_ATTRIB)
	    continue;

	const char *name = nus_namepool_string(pwp, child->nn_name);
	if (name == NULL || strcmp(name, "lang") != 0)
	    continue;

	const char *prefix, *uri;
	nus_nav_node_ns(pwp, child, &prefix, &uri);
	if ((uri && strcmp(uri, PIN_XML_URI) == 0)
		|| (prefix && strcmp(prefix, "xml") == 0))
	    return nus_nav_string_value(pwp, child, &dp->xfd_string_buf);
    }

    return NULL;
}

/*
 * lang(str): the xml:lang of the context node or its nearest
 * ancestor that has one.  Ancestors are kept while their subtree
 * streams (the spine), so this doesn't need the whole input.
 */
static xo_eval_ext_value_t
pin_filter_lang (xo_filter_data_t *dp, int argc UNUSED,
		 const xo_eval_ext_value_t *argv)
{
    const xo_eval_ctx_t *ctxp = xo_filter_eval_context(dp->xfd_filter);
    if (ctxp == NULL || ctxp->xec_node == 0)
	return pin_filter_result_bool(FALSE);

    char *lang = pin_dyn_string(dp, &argv[0]);
    if (lang == NULL)
	return pin_filter_result_bool(FALSE);

    nus_workspace_t *pwp = dp->xfd_workspace;
    nus_node_id_t id = nus_node_id(ctxp->xec_node);
    int found = FALSE;

    while (!nus_node_id_is_null(id)) {
	nus_node_t *np = nus_node_addr(pwp, id);
	if (np == NULL)
	    break;

	if (np->nn_type == NUS_TYPE_ELT) {
	    const char *val = pin_filter_lang_attrib(dp, np);
	    if (val != NULL) {
		found = pin_filter_lang_match(val, lang);
		break;
	    }
	}

	id = np->nn_parent;
    }

    pin_dyn_free(lang);
    return pin_filter_result_bool(found);
}

/*
 * name() and local-name() for the live filter, which has no node-set
 * ops: the element being opened, from its tag.  A tag is "prefix:local",
 * or ":local" in a default namespace.  Without a tag, the answer
 * waits for the retained tree.
 */
static xo_eval_ext_value_t
pin_filter_live_name_common (xo_filter_data_t *dp, int local)
{
    const char *tag = pin_filter_data_cur_tag(dp);
    if (tag == NULL)
	return (xo_eval_ext_value_t) { .xee_type = XO_EVAL_EXT_MISSING };

    const char *cp = local ? strrchr(tag, ':') : (*tag == ':' ? tag : NULL);

    return (xo_eval_ext_value_t) {
	.xee_type = XO_EVAL_EXT_STRING,
	.xee_str = cp ? cp + 1 : tag,
    };
}

static xo_eval_ext_value_t
pin_filter_live_name (xo_filter_data_t *dp, int argc UNUSED,
		      const xo_eval_ext_value_t *argv UNUSED)
{
    return pin_filter_live_name_common(dp, FALSE);
}

static xo_eval_ext_value_t
pin_filter_live_local_name (xo_filter_data_t *dp, int argc UNUSED,
			    const xo_eval_ext_value_t *argv UNUSED)
{
    return pin_filter_live_name_common(dp, TRUE);
}

/*
 * Add an entry to a key index, or to a list of hits when 'value' is
 * NULL.  Returns -1 when out of memory.
 */
static int
pin_filter_key_entry_add (pin_key_index_t *pkip, const char *value,
			  nus_node_id_t node, uint32_t seq)
{
    if (pkip->pki_entry_count >= pkip->pki_entry_max) {
	uint32_t newmax = pkip->pki_entry_max ? pkip->pki_entry_max * 2 : 16;
	pin_key_entry_t *newp = xo_realloc(pkip->pki_entries,
					   newmax * sizeof(*newp));
	if (newp == NULL)
	    return -1;
	pkip->pki_entries = newp;
	pkip->pki_entry_max = newmax;
    }

    char *copy = NULL;
    if (value) {
	copy = pin_strdup(value);
	if (copy == NULL)
	    return -1;
    }

    pin_key_entry_t *pkep = &pkip->pki_entries[pkip->pki_entry_count];
    pkep->pke_value = copy;
    pkep->pke_node = node;
    pkep->pke_seq = seq;
    pkip->pki_entry_count += 1;
    return 0;
}

/* qsort() order for an index: by value, then document order */
static int
pin_filter_key_value_cmp (const void *one, const void *two)
{
    const pin_key_entry_t *pkep1 = one;
    const pin_key_entry_t *pkep2 = two;
    int rc = strcmp(pkep1->pke_value, pkep2->pke_value);
    if (rc != 0)
	return rc;

    return (pkep1->pke_seq > pkep2->pke_seq)
	- (pkep1->pke_seq < pkep2->pke_seq);
}

/* qsort() order for a key() result: document order */
static int
pin_filter_key_seq_cmp (const void *one, const void *two)
{
    const pin_key_entry_t *pkep1 = one;
    const pin_key_entry_t *pkep2 = two;

    return (pkep1->pke_seq > pkep2->pke_seq)
	- (pkep1->pke_seq < pkep2->pke_seq);
}

/*
 * Add the entries 'node' gets from key definition 'pkdp': none unless
 * its match matches, then one for each value its use gives (each
 * node's string value, for a node-set).  Returns -1 when out of
 * memory.
 */
static int
pin_filter_key_node (pin_rulebook_t *rb, const pin_key_def_t *pkdp,
		     nus_node_id_t node, uint32_t seq, pin_key_index_t *pkip)
{
    xo_filter_t *xfp = rb->prb_eval_xfp;
    struct xo_xparse_data_s *xdp = xo_filter_xparse_data(NULL, xfp);
    xo_filter_data_t *edp = xo_filter_get_data_ptr(xfp);
    xo_eval_ctx_t ctx = {
	.xec_node = pin_filter_eval_node(node),
	.xec_position = 1,
	.xec_size = 1,
    };

    uint32_t ns_count = 0;
    const nus_ns_map_t *ns = pin_rulebook_eval_prog_ns(rb, pkdp->pkd_match,
						       &ns_count);
    pin_filter_set_compile_ns(xfp, ns, ns_count);
    pin_filter_clear_compile_error();

    int is_boolean = 0, bool_value = 0, is_missing = 0;
    char *str = xo_eval_prog_run_ctx(NULL, xfp, xdp,
				     rb->prb_eval_progs[pkdp->pkd_match],
				     &ctx, &is_boolean, &bool_value,
				     &is_missing);
    pin_exec_eval_check(rb, pkdp->pkd_match);
    int matched = is_boolean ? (bool_value != 0)
	: (str != NULL && strcmp(str, "true") == 0);
    xo_free(str);
    if (!matched)
	return 0;

    ns = pin_rulebook_eval_prog_ns(rb, pkdp->pkd_use, &ns_count);
    pin_filter_set_compile_ns(xfp, ns, ns_count);
    pin_filter_clear_compile_error();
    xo_eval_ext_value_t rv = xo_eval_prog_run_value(NULL, xfp, xdp,
				rb->prb_eval_progs[pkdp->pkd_use], &ctx, &str);
    pin_exec_eval_check(rb, pkdp->pkd_use);

    int rc = 0;
    switch (rv.xee_type) {
    case XO_EVAL_EXT_NODESET:;
	nus_workspace_t *pwp = edp->xfd_workspace;
	pin_filter_ns_t *nsp = pin_filter_ns_addr(edp, rv.xee_ns);
	for (uint32_t i = 0; nsp && rc == 0 && i < nsp->pfn_count; i++) {
	    nus_node_t *np = nus_node_addr(pwp, nsp->pfn_nodes[i]);
	    const char *val = np
		? nus_nav_string_value(pwp, np, &edp->xfd_string_buf) : NULL;
	    if (val)
		rc = pin_filter_key_entry_add(pkip, val, node, seq);
	}
	pin_filter_ns_free(edp, rv.xee_ns);
	break;

    case XO_EVAL_EXT_BOOLEAN:
	rc = pin_filter_key_entry_add(pkip, rv.xee_bool ? "true" : "false",
				      node, seq);
	break;

    case XO_EVAL_EXT_STRING:
    case XO_EVAL_EXT_NUMBER:
	if (str)
	    rc = pin_filter_key_entry_add(pkip, str, node, seq);
	break;

    default:
	break;
    }

    xo_free(str);
    return rc;
}

/*
 * Build key 'key''s index over the tree whose top is 'top'.  The walk
 * is in document order (an element, then its attributes, then its
 * children), and a node's place in it is its pke_seq.
 */
static int
pin_filter_key_build (nus_workspace_t *pwp, pin_rulebook_t *rb, uint32_t key,
		      nus_node_id_t top, pin_key_index_t *pkip)
{
    pin_filter_ns_t tree = { 0 };
    pin_filter_ns_t nodes = { 0 };
    nus_nav_test_t test = {
	.nnvt_type = NUS_NAV_TEST_NODE,
	.nnvt_principal = NUS_TYPE_ELT,
	.nnvt_name = nus_name_id_null_atom(),
	.nnvt_uri = nus_name_id_null_atom(),
    };

    int rc = nus_nav_step(pwp, top, NUS_NAV_AXIS_DESCENDANT_OR_SELF, &test,
			  pin_filter_step_add, &tree);

    test.nnvt_principal = NUS_TYPE_ATTRIB;
    for (uint32_t i = 0; rc >= 0 && i < tree.pfn_count; i++) {
	nus_node_id_t id = tree.pfn_nodes[i];
	rc = pin_filter_ns_append_id(&nodes, id);

	nus_node_t *np = nus_node_addr(pwp, id);
	if (rc >= 0 && np && np->nn_type == NUS_TYPE_ELT)
	    rc = nus_nav_step(pwp, id, NUS_NAV_AXIS_ATTRIBUTE, &test,
			      pin_filter_step_add, &nodes);
    }

    pin_key_t *pkp = &rb->prb_keys[key];
    for (uint32_t i = 0; rc >= 0 && i < nodes.pfn_count; i++)
	for (uint32_t j = 0; rc >= 0 && j < pkp->pk_def_count; j++)
	    rc = pin_filter_key_node(rb, &pkp->pk_defs[j],
				     nodes.pfn_nodes[i], i, pkip);

    xo_free(tree.pfn_nodes);
    xo_free(nodes.pfn_nodes);
    if (rc < 0)
	return -1;

    if (pkip->pki_entry_count > 1)
	qsort(pkip->pki_entries, pkip->pki_entry_count,
	      sizeof(*pkip->pki_entries), pin_filter_key_value_cmp);
    return 0;
}

/*
 * Return key 'key''s index over the tree whose top is 'top', building
 * it the first time.  The index belongs to the exec state.  Returns
 * NULL when out of memory.
 */
static pin_key_index_t *
pin_filter_key_index (xo_filter_data_t *dp, pin_exec_state_t *esp,
		      pin_rulebook_t *rb, uint32_t key, nus_node_id_t top)
{
    for (uint32_t i = 0; i < esp->pes_key_index_count; i++) {
	pin_key_index_t *pkip = &esp->pes_key_indexes[i];
	if (pkip->pki_key == key && nus_node_id_equal(pkip->pki_top, top))
	    return pkip;
    }

    if (esp->pes_key_index_count >= esp->pes_key_index_max) {
	uint32_t newmax = esp->pes_key_index_max
	    ? esp->pes_key_index_max * 2 : 4;
	pin_key_index_t *newp = xo_realloc(esp->pes_key_indexes,
					   newmax * sizeof(*newp));
	if (newp == NULL)
	    return NULL;
	esp->pes_key_indexes = newp;
	esp->pes_key_index_max = newmax;
    }

    /* The match and use programs run in the eval filter */
    xo_filter_t *xfp = rb->prb_eval_xfp;
    xo_filter_data_t *edp = xo_filter_get_data_ptr(xfp);
    pin_exec_state_t *saved_esp = edp->xfd_esp;
    const nus_ns_map_t *saved_ns = edp->xfd_compile_ns;
    size_t saved_ns_count = edp->xfd_compile_ns_count;

    pin_key_index_t index = { .pki_key = key, .pki_top = top };
    pin_filter_set_esp(xfp, esp);
    int rc = pin_filter_key_build(dp->xfd_workspace, rb, key, top, &index);

    edp->xfd_esp = saved_esp;
    edp->xfd_compile_ns = saved_ns;
    edp->xfd_compile_ns_count = saved_ns_count;

    if (rc < 0) {
	for (uint32_t i = 0; i < index.pki_entry_count; i++)
	    xo_free(index.pki_entries[i].pke_value);
	xo_free(index.pki_entries);
	return NULL;
    }

    pin_key_index_t *pkip = &esp->pes_key_indexes[esp->pes_key_index_count];
    *pkip = index;
    esp->pes_key_index_count += 1;
    return pkip;
}

/* Add the nodes the index gives 'value' to 'hits' */
static int
pin_filter_key_hits (const pin_key_index_t *pkip, const char *value,
		     pin_key_index_t *hits)
{
    uint32_t lo = 0, hi = pkip->pki_entry_count;

    while (lo < hi) {
	uint32_t mid = lo + (hi - lo) / 2;
	if (strcmp(pkip->pki_entries[mid].pke_value, value) < 0)
	    lo = mid + 1;
	else
	    hi = mid;
    }

    for (uint32_t i = lo; i < pkip->pki_entry_count; i++) {
	const pin_key_entry_t *pkep = &pkip->pki_entries[i];
	if (strcmp(pkep->pke_value, value) != 0)
	    break;
	if (pin_filter_key_entry_add(hits, NULL, pkep->pke_node,
				     pkep->pke_seq) < 0)
	    return -1;
    }

    return 0;
}

/*
 * key(name, value): the nodes in the context node's tree that key
 * 'name' gives 'value'.  A node-set value gives the union over its
 * nodes' string values.  The result is in document order, without
 * duplicates.  A name no xsl:key has gives an empty node-set; a
 * literal one was refused at compile time.
 */
static xo_eval_ext_value_t
pin_filter_key (xo_filter_data_t *dp, int argc UNUSED,
		const xo_eval_ext_value_t *argv)
{
    xo_eval_ext_value_t rv = {
	.xee_type = XO_EVAL_EXT_NODESET,
	.xee_ns = pin_filter_ns_alloc(dp),
    };
    if (rv.xee_ns == 0)
	return pin_filter_result_string(dp, "");

    pin_rulebook_t *rb = dp->xfd_rulebook;
    pin_exec_state_t *esp = dp->xfd_esp;
    const xo_eval_ctx_t *ctxp = xo_filter_eval_context(dp->xfd_filter);
    if (rb == NULL || esp == NULL || ctxp == NULL || ctxp->xec_node == 0)
	return rv;

    nus_workspace_t *pwp = dp->xfd_workspace;
    char *qname = pin_dyn_string(dp, &argv[0]);
    const char *local, *uri;
    uint32_t key = UINT32_MAX;

    if (qname && pin_filter_qname_arg(dp, qname, PIN_QNAME_BUF(qname),
				      &local, &uri)) {
	nus_name_id_t uri_id = uri[0]
	    ? nus_namepool_atom(pwp, uri, FALSE) : nus_name_id_null_atom();
	nus_name_id_t local_id = nus_namepool_atom(pwp, local, FALSE);
	if (!nus_name_id_is_null(local_id)
		&& (uri[0] == '\0' || !nus_name_id_is_null(uri_id)))
	    key = pin_rulebook_key_find(rb, uri_id, local_id);
    }
    pin_dyn_free(qname);
    if (key == UINT32_MAX)
	return rv;

    /* The key covers the tree the context node is in */
    nus_node_id_t top = nus_node_id(ctxp->xec_node);
    for (nus_node_id_t up = nus_nav_node_parent(pwp, top);
	    !nus_node_id_is_null(up); up = nus_nav_node_parent(pwp, up))
	top = up;

    pin_key_index_t *pkip = pin_filter_key_index(dp, esp, rb, key, top);
    if (pkip == NULL)
	return rv;

    pin_key_index_t hits = { 0 };
    int rc = 0;

    if (argv[1].xee_type == XO_EVAL_EXT_NODESET) {
	pin_filter_ns_t *nsp = pin_filter_ns_addr(dp, argv[1].xee_ns);
	for (uint32_t i = 0; nsp && rc == 0 && i < nsp->pfn_count; i++) {
	    nus_node_t *np = nus_node_addr(pwp, nsp->pfn_nodes[i]);
	    const char *val = np
		? nus_nav_string_value(pwp, np, &dp->xfd_string_buf) : NULL;
	    if (val)
		rc = pin_filter_key_hits(pkip, val, &hits);
	}

    } else {
	char *val = pin_dyn_string(dp, &argv[1]);
	if (val)
	    rc = pin_filter_key_hits(pkip, val, &hits);
	pin_dyn_free(val);
    }

    if (hits.pki_entry_count > 1)
	qsort(hits.pki_entries, hits.pki_entry_count,
	      sizeof(*hits.pki_entries), pin_filter_key_seq_cmp);

    pin_filter_ns_t *rnsp = pin_filter_ns_addr(dp, rv.xee_ns);
    for (uint32_t i = 0; rc == 0 && rnsp && i < hits.pki_entry_count; i++) {
	pin_key_entry_t *pkep = &hits.pki_entries[i];
	if (i > 0 && pkep->pke_seq == pkep[-1].pke_seq)
	    continue;		/* The same node, from another value */
	rc = pin_filter_ns_append_id(rnsp, pkep->pke_node);
    }

    xo_free(hits.pki_entries);
    return rv;
}

static unsigned
pin_dyn_hash (const char *text)
{
    unsigned hash = 2166136261u;

    for (const unsigned char *cp = (const unsigned char *) text; *cp; cp++)
	hash = (hash ^ *cp) * 16777619u;

    return hash % PIN_XEXPR_HASH;
}

/*
 * Return the program for 'text', compiled with the bindings 'ns' into
 * filter 'level' of prb_dyn_xfps, compiling it the first time.  libxo
 * reads a program's names and literals from its filter's parse data,
 * so the program runs in that filter too.  It's not the eval filter,
 * and each nesting level has its own, because a parse may move the
 * parse nodes that a running program is reading.  Returns UINT32_MAX
 * on failure, with the reason in pin_filter_last_compile_error() or
 * '*errp'.
 */
static uint32_t
pin_dyn_compile (pin_rulebook_t *rb, uint32_t level, const char *text,
		 const nus_ns_map_t *ns, uint32_t ns_count, const char **errp)
{
    if (rb->prb_dyn_exprs == NULL) {
	rb->prb_dyn_exprs = pin_calloc(PIN_XEXPR_HASH,
				       sizeof(*rb->prb_dyn_exprs));
	if (rb->prb_dyn_exprs == NULL)
	    return UINT32_MAX;
    }

    unsigned hash = pin_dyn_hash(text);
    for (pin_dyn_expr_t *pdep = rb->prb_dyn_exprs[hash]; pdep;
	    pdep = pdep->pde_next) {
	if (pdep->pde_level != level || strcmp(pdep->pde_text, text) != 0)
	    continue;

	uint32_t count = 0;
	const nus_ns_map_t *pns = pin_rulebook_eval_prog_ns(rb, pdep->pde_prog,
							    &count);
	if (count == ns_count
		&& (count == 0 || memcmp(pns, ns, count * sizeof(*ns)) == 0))
	    return pdep->pde_prog;
    }

    xo_filter_t *xfp = rb->prb_dyn_xfps[level];
    struct xo_xparse_data_s *xdp = xo_filter_xparse_data(NULL, xfp);
    ssize_t root = xo_filter_parse_expr(NULL, xfp, text);
    if (root < 0) {
	*errp = "syntax error";
	return UINT32_MAX;
    }

    xo_filter_data_t *dp = xo_filter_get_data_ptr(xfp);
    xo_filter_data_ops_t *ops = xo_filter_get_data_ops(xfp);
    xo_eval_prog_t *prog = xo_eval_compile(xdp, root, dp, ops);
    if (prog == NULL)
	return UINT32_MAX;

    pin_dyn_expr_t *pdep = pin_calloc(1, sizeof(*pdep));
    char *copy = pin_strdup(text);
    uint32_t idx = (pdep && copy)
	? pin_rulebook_eval_prog_add(rb, prog, ns, ns_count) : UINT32_MAX;
    if (idx == UINT32_MAX) {
	xo_free(copy);
	xo_free(pdep);
	xo_eval_prog_destroy(prog);
	return UINT32_MAX;
    }

    pdep->pde_text = copy;
    pdep->pde_prog = idx;
    pdep->pde_level = level;
    pdep->pde_next = rb->prb_dyn_exprs[hash];
    rb->prb_dyn_exprs[hash] = pdep;
    return idx;
}

/*
 * Run 'xpath' in the dyn filter for this nesting level, with the
 * caller's exec state, bindings and context.  The result's node-set
 * belongs to that filter, which is returned in '*xfpp'; '*strp' is
 * freed by the caller.
 */
static xo_eval_ext_value_t
pin_dyn_run (xo_filter_data_t *dp, pin_rulebook_t *rb, const char *xpath,
	     xo_filter_t **xfpp, char **strp, const char **errp)
{
    xo_eval_ext_value_t rv = { .xee_type = XO_EVAL_EXT_MISSING };
    uint32_t level = rb->prb_dyn_depth;
    const char *err = NULL;

    if (level >= PIN_DYN_DEPTH_MAX) {
	*errp = "slax:evaluate is nested too deeply";
	return rv;
    }

    if (rb->prb_dyn_xfps[level] == NULL) {
	rb->prb_dyn_xfps[level] = pin_filter_create_eval(NULL,
							 dp->xfd_workspace);
	if (rb->prb_dyn_xfps[level] == NULL) {
	    *errp = "out of memory";
	    return rv;
	}
	pin_filter_set_rulebook(rb->prb_dyn_xfps[level], rb);
    }

    xo_filter_t *xfp = rb->prb_dyn_xfps[level];
    xo_filter_data_t *ddp = xo_filter_get_data_ptr(xfp);
    const xo_eval_ctx_t *ctxp = xo_filter_eval_context(dp->xfd_filter);
    xo_eval_ctx_t ctx = ctxp ? *ctxp : (xo_eval_ctx_t) { 0, 0, 0 };
    const nus_ns_map_t *ns = dp->xfd_compile_ns;
    uint32_t ns_count = (uint32_t) dp->xfd_compile_ns_count;

    *xfpp = xfp;
    ddp->xfd_esp = dp->xfd_esp;
    ddp->xfd_parse = dp->xfd_parse;
    pin_filter_set_compile_ns(xfp, ns, ns_count);

    uint32_t idx = pin_dyn_compile(rb, level, xpath, ns, ns_count, &err);
    if (idx == UINT32_MAX) {
	const char *msg = pin_filter_last_compile_error();
	*errp = err ? err : msg ? msg : "unable to compile";
	return rv;
    }

    struct xo_xparse_data_s *xdp = xo_filter_xparse_data(NULL, xfp);

    rb->prb_dyn_depth += 1;
    rv = xo_eval_prog_run_value(NULL, xfp, xdp, rb->prb_eval_progs[idx],
				&ctx, strp);
    rb->prb_dyn_depth -= 1;

    *errp = pin_filter_last_compile_error();
    return rv;
}

/*
 * Evaluate 'xpath', an expression made at run time, as the function
 * call that 'dp' is running would: with its context node, position
 * and size, its namespace bindings, and the variables in scope.  The
 * result is pin's own value, so a node-set is the input's nodes.  A
 * NULL 'xpath' gives an empty node-set.  On failure, '*errp' (when
 * 'errp' isn't NULL) gets the reason and the result is an empty
 * node-set.
 */
xo_eval_ext_value_t
pin_dyn_evaluate (xo_filter_data_t *dp, const char *xpath, const char **errp)
{
    xo_eval_ext_value_t rv = {
	.xee_type = XO_EVAL_EXT_NODESET,
	.xee_ns = pin_filter_ns_alloc(dp),
    };
    const char *err = NULL;
    char *str = NULL;

    if (errp)
	*errp = NULL;

    pin_rulebook_t *rb = dp->xfd_rulebook;
    if (xpath == NULL || rb == NULL)
	return rv;

    /* The call's own failure is checked by its caller; keep ours apart */
    pin_filter_clear_compile_error();

    xo_filter_t *xfp = NULL;
    xo_eval_ext_value_t val = pin_dyn_run(dp, rb, xpath, &xfp, &str, &err);
    xo_filter_data_t *ddp = xfp ? xo_filter_get_data_ptr(xfp) : NULL;

    if (err != NULL) {
	if (errp)
	    *errp = err;
	pin_filter_clear_compile_error();
	if (val.xee_type == XO_EVAL_EXT_NODESET)
	    pin_filter_ns_free(ddp, val.xee_ns);
	xo_free(str);
	return rv;
    }

    switch (val.xee_type) {
    case XO_EVAL_EXT_NODESET:;
	/* Copy the nodes into the caller's pool */
	pin_filter_ns_t *rnsp = pin_filter_ns_addr(dp, rv.xee_ns);
	pin_filter_ns_t *vnsp = pin_filter_ns_addr(ddp, val.xee_ns);
	for (uint32_t i = 0; rnsp && vnsp && i < vnsp->pfn_count; i++) {
	    if (pin_filter_ns_append_id(rnsp, vnsp->pfn_nodes[i]) < 0)
		break;
	}
	pin_filter_ns_free(ddp, val.xee_ns);
	break;

    case XO_EVAL_EXT_STRING:
	pin_filter_ns_free(dp, rv.xee_ns);
	rv = pin_filter_result_string(dp, str ? str : "");
	break;

    case XO_EVAL_EXT_NUMBER:
    case XO_EVAL_EXT_BOOLEAN:
	pin_filter_ns_free(dp, rv.xee_ns);
	rv = val;
	break;

    default:			/* Missing: an empty node-set */
	break;
    }

    xo_free(str);
    return rv;
}

/*
 * The eval program running in dp, found by its bindings, or
 * UINT32_MAX.  A program with no bindings can't be told apart.
 */
static uint32_t
pin_filter_running_prog (xo_filter_data_t *dp)
{
    pin_rulebook_t *rb = dp->xfd_rulebook;
    if (rb == NULL || dp->xfd_compile_ns == NULL)
	return UINT32_MAX;

    for (uint32_t i = 0; i < rb->prb_eval_prog_count; i++)
	if (rb->prb_eval_ns[i].pen_bindings == dp->xfd_compile_ns)
	    return i;

    return UINT32_MAX;
}

/* The running program's module, as document()'s base for a string */
static const char *
pin_filter_doc_module (xo_filter_data_t *dp)
{
    pin_rulebook_t *rb = dp->xfd_rulebook;
    uint32_t idx = pin_filter_running_prog(dp);
    if (rb == NULL)
	return NULL;

    if (idx != UINT32_MAX) {
	nus_name_id_t text;
	nus_srcloc_t loc = pin_rulebook_eval_prog_src(rb, idx, &text);
	const char *fn = nus_srcloc_path(rb->prb_workspace, &loc);
	if (fn)
	    return fn;
    }

    return rb->prb_style_url;
}

/*
 * The URI of the document node 'id' is in, as document()'s base: a
 * loaded document's own, the stylesheet's for a fragment, else the
 * input's.
 */
static const char *
pin_filter_doc_of_node (xo_filter_data_t *dp, nus_node_id_t id)
{
    nus_workspace_t *pwp = dp->xfd_workspace;
    pin_exec_state_t *esp = dp->xfd_esp;
    pin_rulebook_t *rb = dp->xfd_rulebook;

    for (nus_node_id_t up = nus_nav_node_parent(pwp, id);
	    !nus_node_id_is_null(up); up = nus_nav_node_parent(pwp, up))
	id = up;

    for (uint32_t i = 0; i < esp->pes_doc_count; i++)
	if (nus_node_id_equal(esp->pes_docs[i].ped_root, id))
	    return esp->pes_docs[i].ped_url;

    for (uint32_t i = 0; i < esp->pes_frag_count; i++)
	if (nus_node_id_equal(esp->pes_frags[i], id))
	    return rb ? rb->prb_style_url : NULL;

    if (dp->xfd_parse && dp->xfd_parse->pp_input_url)
	return dp->xfd_parse->pp_input_url;
    return rb ? rb->prb_style_url : NULL;
}

/*
 * Warn about the running expression.  The caret goes at its first
 * document() call, since a run doesn't know which call it's in.
 */
static void
pin_filter_doc_warn (xo_filter_data_t *dp, const char *fmt, ...)
{
    pin_rulebook_t *rb = dp->xfd_rulebook;
    uint32_t idx = pin_filter_running_prog(dp);
    uint32_t line = 0;
    const char *fn = NULL, *expr = NULL;

    if (rb && idx != UINT32_MAX) {
	nus_name_id_t text;
	nus_srcloc_t loc = pin_rulebook_eval_prog_src(rb, idx, &text);
	line = loc.nsl_line;
	fn = nus_srcloc_path(rb->prb_workspace, &loc);
	if (!nus_name_id_is_null(text))
	    expr = nus_namepool_string(rb->prb_workspace, text);
    }

    const char *hit = expr ? strstr(expr, "document") : NULL;
    if (hit == NULL) {
	va_list vap;
	va_start(vap, fmt);
	if (fn)
	    pin_report_nodev(fn, (int) line, NULL, PSU_COMPLAIN_WARNING,
			     fmt, vap);
	else
	    psu_complainv(NULL, 0, 0, PSU_COMPLAIN_WARNING, NULL, fmt, vap);
	va_end(vap);
	return;
    }

    /* The call's line and column in the expression, 1-based */
    unsigned eline = 1, ecol = 1;
    for (const char *cp = expr; cp < hit; cp++) {
	if (*cp == '\n') {
	    eline += 1;
	    ecol = 1;
	} else {
	    ecol += 1;
	}
    }

    char msg[BUFSIZ];
    va_list vap;
    va_start(vap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, vap);
    va_end(vap);

    pin_report_expr(fn, (int) line, expr, eline, ecol, PSU_COMPLAIN_WARNING,
		    "%s", msg);
}

/*
 * The store root of document 'uri' resolved against 'base'.  A file
 * is stat'd at each call: while it's unchanged, the copy read last is
 * returned; once it changes, a new copy is read and becomes the one
 * returned, while older ones stay for nodes already handed out.  A
 * load that failed is remembered with the file's state, so it warns
 * once per state.  Returns the null atom when it can't be had.
 */
static nus_node_id_t
pin_filter_doc_get (xo_filter_data_t *dp, const char *uri, const char *base)
{
    pin_exec_state_t *esp = dp->xfd_esp;
    pin_rulebook_t *rb = dp->xfd_rulebook;
    char *url = pin_xml_resolve_uri(uri, base);
    if (url == NULL)
	return nus_node_id_null_atom();

    /* The newest copy is the last one in the map */
    for (uint32_t i = esp->pes_doc_count; i > 0; i--) {
	pin_exec_doc_t *pedp = &esp->pes_docs[i - 1];
	if (strcmp(pedp->ped_url, url) != 0)
	    continue;

	if (pedp->ped_stamp.pfs_kind != PSU_FILE_STAMP_NONE) {
	    psu_file_stamp_t now;
	    pin_xml_doc_stamp(url, &now);
	    if (!psu_file_stamp_equal(&now, &pedp->ped_stamp))
		break;		/* Changed; read it again */
	}

	xo_free(url);
	return pedp->ped_root;
    }

    if (esp->pes_doc_count >= esp->pes_doc_max) {
	uint32_t newmax = esp->pes_doc_max ? esp->pes_doc_max * 2 : 4;
	pin_exec_doc_t *newp = xo_realloc(esp->pes_docs,
					  newmax * sizeof(*newp));
	if (newp == NULL) {
	    xo_free(url);
	    return nus_node_id_null_atom();
	}
	esp->pes_docs = newp;
	esp->pes_doc_max = newmax;
    }

    /* A stylesheet module may not be XML (SLAX): use its kept tree */
    struct _xmlDoc *docp = rb ? pin_rulebook_style_doc_find(rb, url) : NULL;

    psu_file_stamp_t stamp;
    nus_node_id_t root = pin_xml_store_document(dp->xfd_workspace, url,
						docp, &stamp);
    if (nus_node_id_is_null(root))
	pin_filter_doc_warn(dp, "document(): failed to load '%s'", url);

    pin_exec_doc_t *pedp = &esp->pes_docs[esp->pes_doc_count];
    pedp->ped_url = url;
    pedp->ped_root = root;
    pedp->ped_stamp = stamp;
    esp->pes_doc_count += 1;
    return root;
}

/* Add 'root' to 'nsp', unless it's null or already there */
static int
pin_filter_doc_add (pin_filter_ns_t *nsp, nus_node_id_t root)
{
    if (nus_node_id_is_null(root))
	return 0;

    for (uint32_t i = 0; i < nsp->pfn_count; i++)
	if (nus_node_id_equal(nsp->pfn_nodes[i], root))
	    return 0;

    return pin_filter_ns_append_id(nsp, root);
}

/*
 * document(obj, base?): the document node of each URI.  A node-set
 * 'obj' gives one URI per node, its string value, resolved against
 * the node's own document; anything else is one URI, resolved against
 * the stylesheet module.  A node-set 'base' gives the base from its
 * first node instead.  Each document is loaded once per run, and
 * kept for the run.  One that can't be loaded is a warning and adds
 * nothing.  Documents are in the order they were first loaded.
 */
static xo_eval_ext_value_t
pin_filter_document (xo_filter_data_t *dp, int argc,
		     const xo_eval_ext_value_t *argv)
{
    xo_eval_ext_value_t rv = {
	.xee_type = XO_EVAL_EXT_NODESET,
	.xee_ns = pin_filter_ns_alloc(dp),
    };
    if (rv.xee_ns == 0)
	return pin_filter_result_string(dp, "");
    if (dp->xfd_esp == NULL)
	return rv;

    nus_workspace_t *pwp = dp->xfd_workspace;
    const char *base = NULL;
    bool have_base = false;

    if (argc > 1 && argv[1].xee_type == XO_EVAL_EXT_NODESET) {
	pin_filter_ns_t *bnsp = pin_filter_ns_addr(dp, argv[1].xee_ns);
	/* An empty base node-set is dropped, same as no base arg at all */
	if (bnsp != NULL && bnsp->pfn_count > 0) {
	    base = pin_filter_doc_of_node(dp, bnsp->pfn_nodes[0]);
	    have_base = true;
	}
    }

    int rc = 0;
    if (argv[0].xee_type == XO_EVAL_EXT_NODESET) {
	pin_filter_ns_t *nsp = pin_filter_ns_addr(dp, argv[0].xee_ns);
	uint32_t count = nsp ? nsp->pfn_count : 0;

	for (uint32_t i = 0; rc >= 0 && i < count; i++) {
	    /* Loading can grow the sets, so look the set up again */
	    nsp = pin_filter_ns_addr(dp, argv[0].xee_ns);
	    if (nsp == NULL)
		break;

	    nus_node_id_t id = nsp->pfn_nodes[i];
	    nus_node_t *np = nus_node_addr(pwp, id);
	    const char *val = np
		? nus_nav_string_value(pwp, np, &dp->xfd_string_buf) : NULL;
	    char *uri = val ? pin_strdup(val) : NULL;
	    if (uri == NULL)
		continue;

	    const char *nbase = have_base ? base
		: pin_filter_doc_of_node(dp, id);
	    nus_node_id_t root = pin_filter_doc_get(dp, uri, nbase);
	    xo_free(uri);

	    pin_filter_ns_t *rnsp = pin_filter_ns_addr(dp, rv.xee_ns);
	    if (rnsp)
		rc = pin_filter_doc_add(rnsp, root);
	}

    } else {
	char *uri = pin_dyn_string(dp, &argv[0]);
	if (uri) {
	    nus_node_id_t root = pin_filter_doc_get(dp, uri, have_base
						    ? base
						    : pin_filter_doc_module(dp));
	    pin_filter_ns_t *rnsp = pin_filter_ns_addr(dp, rv.xee_ns);
	    if (rnsp)
		pin_filter_doc_add(rnsp, root);
	}
	pin_dyn_free(uri);
    }

    return rv;
}

/*
 * The functions above, by name.  'reach' is what a call reads beyond
 * its arguments, for pin_compile_function_reach().
 */
typedef struct pin_filter_func_s {
    const char *pff_name;		/* Name, unprefixed */
    xo_eval_ext_fn2_t pff_fn;		/* The function */
    int pff_nargs;			/* Most arguments (-1: any) */
    int pff_min_args;			/* Fewest arguments */
    xo_eval_reach_t pff_reach;		/* Reach of the call itself */
} pin_filter_func_t;

static const pin_filter_func_t pin_filter_unprefixed[] = {
    { "system-property", pin_filter_system_property, 1, 1, XO_REACH_SELF },
    { "element-available", pin_filter_element_available, 1, 1,
      XO_REACH_SELF },
    { "function-available", pin_filter_function_available, 1, 1,
      XO_REACH_SELF },
    { "unparsed-entity-uri", pin_filter_unparsed_entity_uri, 1, 1,
      XO_REACH_SELF },
    { "lang", pin_filter_lang, 1, 1, XO_REACH_SPINE },
    { "key", pin_filter_key, 2, 2, XO_REACH_OTHER },
    { "document", pin_filter_document, -1, 1, XO_REACH_SELF },
    { "name", pin_filter_live_name, 0, 0, XO_REACH_SELF },	/* Live only */
    { "local-name", pin_filter_live_local_name, 0, 0, XO_REACH_SELF },
    { NULL, NULL, 0, 0, 0 }
};

static const pin_filter_func_t *
pin_filter_unprefixed_find (const char *name)
{
    for (const pin_filter_func_t *pffp = pin_filter_unprefixed;
	    pffp->pff_name; pffp++) {
	if (strcmp(pffp->pff_name, name) == 0)
	    return pffp;
    }

    return NULL;
}

static int
pin_filter_unprefixed_known (const char *name)
{
    return (pin_filter_unprefixed_find(name) != NULL);
}

unsigned
pin_filter_unprefixed_reach (const char *name)
{
    const pin_filter_func_t *pffp = pin_filter_unprefixed_find(name);

    return pffp ? pffp->pff_reach : XO_REACH_SELF;
}

/*
 * Provider functions whose call reads past its arguments.
 * slax:evaluate runs an expression made at run time, which may read
 * anything.
 */
static const struct pin_filter_reach_s {
    const char *pfr_uri;		/* Namespace URI */
    const char *pfr_local;		/* Local name */
    const char *pfr_why;		/* For the "whole input" warning */
    xo_eval_reach_t pfr_reach;		/* Reach of the call itself */
} pin_filter_prefixed[] = {
    { PIN_SLAX_URI, "evaluate", "slax:evaluate", XO_REACH_OTHER },
    { NULL, NULL, NULL, 0 }
};

unsigned
pin_filter_prefixed_reach (xo_filter_t *xfp, const char *name,
			   const char **whyp)
{
    const char *local, *uri;

    xo_filter_data_t *dp = xo_filter_get_data_ptr(xfp);
    if (dp == NULL || !pin_filter_function_uri(dp, name, PIN_QNAME_BUF(name),
					       &local, &uri))
	return XO_REACH_SELF;

    for (const struct pin_filter_reach_s *pfrp = pin_filter_prefixed;
	    pfrp->pfr_uri; pfrp++) {
	if (strcmp(pfrp->pfr_uri, uri) == 0
		&& strcmp(pfrp->pfr_local, local) == 0) {
	    if (whyp)
		*whyp = pfrp->pfr_why;
	    return pfrp->pfr_reach;
	}
    }

    return XO_REACH_SELF;
}

/*
 * xfdo_find_function2 hook: the same lookup, for a provider's typed
 * functions.  libxo tries this one first.
 */
static xo_eval_ext_fn2_t
pin_filter_find_function2 (xo_filter_data_t *dp, const char *name,
			   int *nargsp, int *min_argsp)
{
    const char *local, *uri;

    if (strchr(name, ':') == NULL && name[0] != '{') {
	const pin_filter_func_t *pffp = pin_filter_unprefixed_find(name);
	if (pffp == NULL)
	    return NULL;

	*nargsp = pffp->pff_nargs;
	*min_argsp = pffp->pff_min_args;
	return pffp->pff_fn;
    }

    if (!pin_filter_function_uri(dp, name, PIN_QNAME_BUF(name),
				 &local, &uri))
	return NULL;

    if (pin_filter_find_stylesheet_function(dp, local, uri, nargsp,
					    min_argsp) != NULL) {
	pin_filter_note_function(name, TRUE, NULL, NULL);
	return pin_filter_function_call;
    }

    xo_eval_ext_fn2_t nsfn = pin_filter_find_node_set(local, uri, nargsp,
						       min_argsp);
    if (nsfn != NULL) {
	pin_filter_note_function(name, TRUE, NULL, NULL);
	return nsfn;
    }

    if (pin_dyn_ops == NULL || pin_dyn_ops->pdo_version < 3
	    || pin_dyn_ops->pdo_find_function2 == NULL)
	return NULL;

    const char *desc = NULL, *arghelp = NULL;
    xo_eval_ext_fn2_t fn = pin_dyn_ops->pdo_find_function2(local, uri,
							    nargsp, min_argsp,
							    &desc, &arghelp);
    pin_filter_note_function(name, fn != NULL, desc, arghelp);
    return fn;
}

/*
 * Formatted message from the most recent xo_eval_compile()/evaluation
 * failure reported through this backend, stashed here because this is
 * the wiring that finally gives pin's xo_filter_data_ops_t an
 * xfdo_error -- without it, xo_filter_data_verror() finds ops->
 * xfdo_error NULL and drops the message (see xo_filter.c). Cleared by
 * pin_filter_clear_compile_error(); callers should clear before a
 * compile and check pin_filter_last_compile_error() immediately after
 * a failure, since any later compile or evaluation overwrites it.
 */
static char pin_filter_last_error[2048];
static int pin_filter_last_error_set;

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
 * Find what to show for a failure at line 'eline', column 'ecol'
 * (1-based, relative to 'expr') of an expression whose element starts
 * on 'node_line' of 'fn'.  Sets the file line, the display line and
 * the caret column; the display line is the real source line when the
 * expression's line appears in it (or in the next few lines, for a
 * start tag that spans lines), else the expression's own line.  Free
 * '*freep' with free() and '*xfreep' with xo_free().
 */
static void
pin_report_locate (const char *fn, int node_line, const char *expr,
		   unsigned eline, unsigned ecol, int *linep,
		   const char **displayp, int *colp, char **freep,
		   char **xfreep)
{
    int line = node_line + (eline > 1 ? (int) eline - 1 : 0);
    char *source_line = expr ? pin_nth_line(expr, eline ? eline : 1) : NULL;

    *linep = line;
    *displayp = source_line;
    *colp = (int) ecol;
    *freep = NULL;
    *xfreep = source_line;

    if (source_line == NULL || *source_line == '\0' || line <= 0)
	return;

    for (int i = 0; i < 4; i++) {
	char *real_line = pin_read_source_line(fn, (unsigned) (line + i));
	if (real_line == NULL)
	    return;

	char *match = strstr(real_line, source_line);
	if (match != NULL) {
	    *linep = line + i;
	    *displayp = real_line;
	    *colp = (int) (match - real_line) + (int) ecol;
	    *freep = real_line;
	    return;
	}
	free(real_line);
    }
}

void
pin_report_expr (const char *fn, int node_line, const char *expr,
		 unsigned eline, unsigned ecol, int severity,
		 const char *fmt, ...)
{
    int line, col;
    const char *display;
    char *real_line, *source_line;

    pin_report_locate(fn, node_line, expr, eline, ecol, &line, &display,
		      &col, &real_line, &source_line);

    va_list vap;
    va_start(vap, fmt);
    psu_complainv(fn, line, col, severity, display, fmt, vap);
    va_end(vap);

    if (source_line != NULL)
	xo_free(source_line);
    if (real_line != NULL)
	free(real_line);
}

/*
 * Report a diagnostic clang-style at an element on 'line' of 'fn':
 * echo the source line with a caret under the element's start tag
 * ("<qname"), or under the line's first non-blank character if the
 * tag isn't on that line (e.g. SLAX source).  Without a readable
 * source line, just the location and message are reported.
 */
void
pin_report_nodev (const char *fn, int line, const char *qname,
		  int severity, const char *fmt, va_list vap)
{
    char *real_line = pin_read_source_line(fn, (unsigned) line);
    int col = 0;

    if (real_line != NULL) {
	const char *hit = NULL;
	size_t qlen = qname ? strlen(qname) : 0;

	if (qlen > 0) {
	    for (hit = strchr(real_line, '<'); hit;
		 hit = strchr(hit + 1, '<')) {
		const char *ep = hit + 1 + qlen;
		if (strncmp(hit + 1, qname, qlen) == 0
		    && (*ep == '\0' || *ep == '/' || *ep == '>'
			|| isspace((unsigned char) *ep)))
		    break;
	    }
	}

	if (hit == NULL) {
	    hit = real_line;
	    while (*hit == ' ' || *hit == '\t')
		hit += 1;
	}

	col = (*hit != '\0') ? (int) (hit - real_line) + 1 : 0;
    }

    psu_complainv(fn, line, col, severity, col ? real_line : NULL, fmt, vap);

    if (real_line != NULL)
	free(real_line);
}

void
pin_report_src (nus_workspace_t *pwp, const nus_srcloc_t *locp,
		int severity, const char *fmt, ...)
{
    va_list vap;

    va_start(vap, fmt);
    pin_report_srcv(pwp, locp, severity, fmt, vap);
    va_end(vap);
}

void
pin_report_srcv (nus_workspace_t *pwp, const nus_srcloc_t *locp,
		 int severity, const char *fmt, va_list vap)
{
    const char *fn = nus_srcloc_path(pwp, locp);
    char *real_line = NULL;
    int col = 0;

    /* Name the file by its base name, as xsltReportFatalError() does */
    const char *base = fn ? strrchr(fn, '/') : NULL;
    base = base ? base + 1 : fn;

    if (locp->nsl_col != 0) {
	real_line = pin_read_source_line(fn, locp->nsl_line);
	if (real_line && strlen(real_line) >= locp->nsl_col)
	    col = locp->nsl_col;
    }

    psu_complainv(base, (int) locp->nsl_line, col, severity,
		  col ? real_line : NULL, fmt, vap);

    if (real_line != NULL)
	free(real_line);
}

/*
 * The qname at 'col' (1-based) of 'line', copied into 'buf'; NULL if
 * there is none.
 */
static const char *
pin_report_qname (const char *line, int col, char *buf, size_t bufsiz)
{
    if (line == NULL || col <= 0 || (size_t) col > strlen(line))
	return NULL;

    const char *cp = line + col - 1;
    size_t len = 0;
    while (cp[len] != '\0' && (isalnum((unsigned char) cp[len])
			       || strchr("_.:-", cp[len]) != NULL))
	len += 1;

    if (len == 0 || len >= bufsiz)
	return NULL;

    memcpy(buf, cp, len);
    buf[len] = '\0';
    return buf;
}

void
pin_report_run_fail (const char *fn, int node_line, const char *expr,
		     const char *msg)
{
    unsigned eline = 0, ecol = 0;
    const char *head = NULL, *note = NULL;
    xo_eval_run_fail_info(&eline, &ecol, &head, &note);

    fflush(stdout);

    if (head == NULL || ecol == 0) {
	psu_complain(fn, node_line, 0, PSU_COMPLAIN_FATAL, NULL, "%s",
		     msg ? msg : "XPath evaluation failed");
	return;
    }

    int line, col;
    const char *display;
    char *real_line, *source_line;

    pin_report_locate(fn, node_line, expr, eline, ecol, &line, &display,
		      &col, &real_line, &source_line);

    /*
     * The head names a function by its expanded "{uri}local" name;
     * show the qname the script wrote instead.
     */
    char qbuf[256], *hbuf = NULL;
    const char *lb = strstr(head, "'{");
    const char *rb = lb ? strchr(lb, '}') : NULL;
    const char *rq = rb ? strchr(rb, '\'') : NULL;
    const char *qname = rq ? pin_report_qname(display, col, qbuf,
					      sizeof(qbuf)) : NULL;
    if (qname != NULL) {
	size_t len = strlen(head) + strlen(qname) + 1;
	hbuf = xo_realloc(NULL, len);
	if (hbuf != NULL) {
	    snprintf(hbuf, len, "%.*s'%s%s", (int) (lb - head), head, qname,
		     rq);
	    head = hbuf;
	}
    }

    if (note != NULL)
	psu_complain_note("%s", note);
    psu_complain(fn, line, col, PSU_COMPLAIN_FATAL, display, "%s", head);

    if (hbuf != NULL)
	xo_free(hbuf);
    if (source_line != NULL)
	xo_free(source_line);
    if (real_line != NULL)
	free(real_line);
}

/*
 * An error from a streamed match pattern's predicate (e.g. a failed
 * extension call) is fatal, as it is for a pin eval program
 * (pin_exec_eval_check).  libxo runs those predicates inside the
 * filter walk, which no caller checks, so report it here, at the
 * template's line, and stop.
 */
static void
pin_filter_pred_fail (xo_filter_data_t *dp)
{
    pin_rulebook_t *rb = dp->xfd_rulebook;
    uint32_t action = xo_filter_pred_action(dp->xfd_filter);
    if (rb == NULL || action == PA_NULL_ATOM)
	return;

    nus_rule_t *rulep = pin_rulebook_rule(rb, nus_rule_id(action));
    if (rulep == NULL)
	return;

    const char *fn = nus_srcloc_path(rb->prb_workspace, &rulep->nr_src);

    /* The rule's match pattern locates the caret */
    const char *pattern = NULL;
    pin_mode_entry_t *ep = NULL;
    while ((ep = pin_rulebook_mode_next(rb, ep)) != NULL) {
	if (pa_fixed_atom_of(nus_rule_id_atom_of(ep->pme_rule)) == action
		&& ep->pme_xexpr != NULL) {
	    pattern = ep->pme_xexpr->px_text;
	    break;
	}
    }

    pin_report_run_fail(fn, (int) rulep->nr_src.nsl_line, pattern,
			pin_filter_last_error);
    exit(1);
}

static void
pin_filter_data_error (xo_filter_data_t *dp, const char *fmt, va_list vap)
{
    vsnprintf(pin_filter_last_error, sizeof(pin_filter_last_error), fmt, vap);
    pin_filter_last_error_set = 1;

    pin_filter_pred_fail(dp);

    if (!pin_filter_miss_set)
	return;

    /* Say why a prefixed name didn't resolve */
    static const char head[] = "unknown function '";
    size_t hlen = sizeof(head) - 1;
    size_t nlen = strlen(pin_filter_miss_name);
    const char *ep = pin_filter_last_error + hlen;

    if (strncmp(pin_filter_last_error, head, hlen) != 0
	    || strncmp(ep, pin_filter_miss_name, nlen) != 0
	    || strcmp(ep + nlen, "'") != 0)
	return;

    size_t len = strlen(pin_filter_last_error);
    char *cp = pin_filter_last_error + len;
    size_t left = sizeof(pin_filter_last_error) - len;

    if (pin_filter_miss_uri == NULL)
	snprintf(cp, left, ": namespace prefix '%s' is not declared",
		 pin_filter_miss_prefix);
    else
	snprintf(cp, left, " in namespace '%s'", pin_filter_miss_uri);
}

const char *
pin_filter_last_compile_error (void)
{
    return pin_filter_last_error_set ? pin_filter_last_error : NULL;
}

void
pin_filter_clear_compile_error (void)
{
    pin_filter_last_error_set = 0;
}

static xo_filter_data_ops_t pin_filter_data_ops = {
    .xfdo_version      = XO_FILTER_DATA_OPS_VERSION,
    .xfdo_realloc      = pin_filter_data_realloc,
    .xfdo_free         = pin_filter_data_free,
    .xfdo_name_intern  = pin_filter_data_name_intern,
    .xfdo_name_eq      = pin_filter_data_name_eq,
    .xfdo_value_of     = pin_filter_data_value_of,
    .xfdo_variable_of  = pin_filter_data_variable_of,
    .xfdo_event_open   = pin_filter_data_event_open,
    .xfdo_event_close  = pin_filter_data_event_close,
    .xfdo_destroy      = pin_filter_data_destroy,
    .xfdo_find_function = pin_filter_find_function,
    .xfdo_error        = pin_filter_data_error,
    .xfdo_find_function2 = pin_filter_find_function2,
};

/*
 * The eval filter's ops add node-sets.  Match, mode and if filters
 * run their predicates without a context node, so they keep the
 * plain ops and its value_of lookups.
 */
static xo_filter_data_ops_t pin_filter_eval_ops = {
    .xfdo_version      = XO_FILTER_DATA_OPS_VERSION,
    .xfdo_realloc      = pin_filter_data_realloc,
    .xfdo_free         = pin_filter_data_free,
    .xfdo_name_intern  = pin_filter_data_name_intern,
    .xfdo_name_eq      = pin_filter_data_name_eq,
    .xfdo_value_of     = pin_filter_data_value_of,
    .xfdo_variable_of  = pin_filter_data_variable_of,
    .xfdo_event_open   = pin_filter_data_event_open,
    .xfdo_event_close  = pin_filter_data_event_close,
    .xfdo_destroy      = pin_filter_data_destroy,
    .xfdo_find_function = pin_filter_find_function,
    .xfdo_error        = pin_filter_data_error,
    .xfdo_find_function2 = pin_filter_find_function2,
    .xfdo_ns_alloc     = pin_filter_ns_alloc,
    .xfdo_ns_free      = pin_filter_ns_free,
    .xfdo_ns_append    = pin_filter_ns_append,
    .xfdo_ns_count     = pin_filter_ns_count,
    .xfdo_ns_get       = pin_filter_ns_get,
    .xfdo_ns_copy      = pin_filter_ns_copy,
    .xfdo_step         = pin_filter_step,
    .xfdo_string_value = pin_filter_string_value,
    .xfdo_node_name    = pin_filter_node_name,
    .xfdo_node_ns_uri  = pin_filter_node_ns_uri,
    .xfdo_doc_compare  = pin_filter_doc_compare,
    .xfdo_variable_value = pin_filter_variable_value,
};

/*
 * Public API
 */

int
pin_filter_add_parsed (xo_filter_t *xfp, struct xo_xparse_data_s *src_xdp,
		       ssize_t alt, nus_rule_id_t rid, double priority,
		       int16_t import_prec)
{
    uint32_t action = pa_fixed_atom_of(nus_rule_id_atom_of(rid));
    return xo_filter_add_parsed(NULL, xfp, src_xdp, alt, action, priority,
				import_prec);
}

static xo_filter_t *
pin_filter_create_ops (xo_handle_t *xop, nus_workspace_t *pwp,
		       xo_filter_data_ops_t *ops)
{
    xo_filter_data_t *dp = pin_calloc(1, sizeof(*dp));
    if (dp == NULL)
	return NULL;

    dp->xfd_workspace = pwp;
    xo_buf_init(&dp->xfd_string_buf);
    xo_buf_init(&dp->xfd_name_buf);
    xo_buf_init(&dp->xfd_result_buf);

    if (pin_filter_data_node_stack_grow(dp, 1) < 0) {
	pin_filter_data_destroy(dp);
	return NULL;
    }

    xo_filter_t *xfp = xo_filter_create_with_data(xop, dp, ops);
    if (xfp == NULL) {
	pin_filter_data_destroy(dp);
	return NULL;
    }

    dp->xfd_filter = xfp;
    return xfp;
}

/*
 * pin keeps the input's ancestors and the matched element's subtree,
 * so a match pattern's predicate may use ".." and "text()".  libxo
 * still refuses them as steps of the pattern itself, and decides, by
 * the predicate's reach, whether it runs at open or at close.
 */
static const int pin_filter_allowed_features[] = {
    XO_XPF_DOTDOT,
    XO_XPF_TEXT,
    0
};

xo_filter_t *
pin_filter_create (xo_handle_t *xop, nus_workspace_t *pwp)
{
    xo_filter_t *xfp = pin_filter_create_ops(xop, pwp, &pin_filter_data_ops);
    if (xfp == NULL)
	return NULL;

    if (xo_filter_allow_features(xfp, pin_filter_allowed_features) < 0) {
	pin_filter_destroy(xfp);
	return NULL;
    }

    return xfp;
}

xo_filter_t *
pin_filter_create_eval (xo_handle_t *xop, nus_workspace_t *pwp)
{
    return pin_filter_create_ops(xop, pwp, &pin_filter_eval_ops);
}

void
pin_filter_destroy (xo_filter_t *xfp)
{
    xo_filter_destroy_standalone(xfp);
}

/*
 * The node id libxo's evaluator uses for a retained-tree node
 */
uint32_t
pin_filter_eval_node (nus_node_id_t id)
{
    return pin_filter_node_handle(id);
}

/*
 * Set the raw attribute string for the element about to be opened.
 * Call this immediately before xo_filter_walk_open so that predicate
 * evaluation via xfdo_value_of can resolve attribute values.
 * 'attribs' may be NULL when the element has no attributes.
 */
void
pin_filter_set_attribs (xo_filter_t *xfp, const char *attribs)
{
    xo_filter_data_t *dp = xo_filter_get_data_ptr(xfp);
    if (dp)
	dp->xfd_attribs = attribs;
}

/*
 * Record the retained-tree node id for the element currently open at the
 * filter's current depth, so that multi-element predicate paths (e.g.
 * "life-span/born") can be resolved against the mmap tree via
 * pin_filter_data_value_of.  Call this once pin_parse has created (or
 * reused) the node for the element most recently passed to
 * xo_filter_walk_open/pin_filter_walk_open; there is no requirement to
 * call it before that open, since xfdo_event_open already reserves the
 * slot with a null node id (yielding "not found" predicate lookups until
 * this is called).
 */
void
pin_filter_set_cur_node (xo_filter_t *xfp, nus_node_id_t node)
{
    xo_filter_data_t *dp = xo_filter_get_data_ptr(xfp);
    if (dp == NULL || dp->xfd_node_depth < 0)
	return;

    if ((size_t) dp->xfd_node_depth < dp->xfd_node_stack_max)
	dp->xfd_node_stack[dp->xfd_node_depth] = node;
}

/*
 * Set the rulebook whose global variables back $name references that
 * no local binding answers.
 */
void
pin_filter_set_rulebook (xo_filter_t *xfp, struct pin_rulebook_s *prbp)
{
    xo_filter_data_t *dp = xo_filter_get_data_ptr(xfp);
    if (dp)
	dp->xfd_rulebook = prbp;
}

/*
 * Set the exec state that xfdo_variable_of resolves $name references
 * against.  Call this before each PIN_OP_EVAL run (pin_op_eval); 'esp'
 * may be NULL, which makes every $name reference evaluate as missing.
 */
void
pin_filter_set_parse (xo_filter_t *xfp, struct pin_parse_s *parsep)
{
    xo_filter_data_t *dp = xo_filter_get_data_ptr(xfp);
    if (dp)
	dp->xfd_parse = parsep;
}

void
pin_filter_set_esp (xo_filter_t *xfp, pin_exec_state_t *esp)
{
    xo_filter_data_t *dp = xo_filter_get_data_ptr(xfp);
    if (dp)
	dp->xfd_esp = esp;
}

/*
 * Record the in-scope prefix/uri bindings an XPath expression is being
 * compiled "at" (see pin_filter.h for the full doc comment and
 * pin_filter_find_function for how it's used).
 */
void
pin_filter_set_compile_ns (xo_filter_t *xfp, const nus_ns_map_t *bindings,
			    size_t count)
{
    xo_filter_data_t *dp = xo_filter_get_data_ptr(xfp);
    if (dp) {
	dp->xfd_compile_ns = bindings;
	dp->xfd_compile_ns_count = count;
    }
}
