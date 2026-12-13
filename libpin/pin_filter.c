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
#include <math.h>
#include <sys/types.h>

#include "slaxconfig.h"
#include <libpsu/psulog.h>
#include <parrotdb/pacommon.h>
#include <parrotdb/paconfig.h>
#include <parrotdb/pammap.h>
#include <parrotdb/pafixed.h>

#include <libxo/xo.h>
#include <libxo/xo_buf.h>
#include <libxo/xo_filter.h>

#include <libpin/pin_common.h>
#include <libpin/pin_workspace.h>
#include <libpin/pin_exec.h>
#include <libpin/pin_rules.h>
#include <libpin/pin_tree.h>
#include <libpin/pin_parse.h>
#include <libpin/pin_source.h>
#include <libpin/pin_filter.h>
#include <libpin/pin_dyn.h>
#include <libpin/pin_output_store.h>

#include <libxml/xpathInternals.h>
#include <libxml/parserInternals.h>

/*
 * Real definition of xo_filter_data_t for the pin backend.
 * Only this translation unit sees the layout; the filter core in
 * xo_filter.so sees only the forward declaration from xo_filter.h.
 *
 * xfd_node_stack / xfd_node_depth track, for each depth of the live
 * xo_filter frame stack, the retained-tree node (if any) that corresponds
 * to the element currently open at that depth.  xfdo_event_open/close
 * push/pop a slot in lock-step with the filter's own frame stack;
 * pin_filter_set_cur_node fills in the real node id once pin_parse has
 * created (or reused) it, which happens slightly after the filter's own
 * open event fires.  Every input element has a node, discarded or not;
 * a slot left null_atom (an element opened only in the output) simply
 * yields "not found" lookups.
 */
struct xo_filter_data_s {
    pin_workspace_t *xfd_workspace; /* namepool and mmap backing */
    const char *xfd_attribs;        /* raw attr string for current token */
    char *xfd_value_buf;            /* scratch space for xfdo_value_of result */
    size_t xfd_value_buf_max;       /* allocated size of xfd_value_buf */
    pin_node_id_t *xfd_node_stack;  /* retained node per depth */
    size_t xfd_node_stack_max;      /* allocated slot count of xfd_node_stack */
    int xfd_node_depth;             /* index of the current (top) slot */
    pin_exec_state_t *xfd_esp;      /* current exec state, for xfdo_variable_of */
    const pin_ns_map_t *xfd_compile_ns; /* in-scope prefix/uri bindings at compile site */
    size_t xfd_compile_ns_count;    /* number of entries in xfd_compile_ns */
    struct pin_filter_ns_s *xfd_sets; /* node-sets handed to libxo */
    uint32_t xfd_sets_count;        /* slots in use or freed */
    uint32_t xfd_sets_max;          /* allocated slot count of xfd_sets */
    xo_buffer_t xfd_string_buf;     /* xfdo_string_value result */
    xo_buffer_t xfd_name_buf;       /* xfdo_node_name's "prefix:local" */
    xo_buffer_t xfd_result_buf;     /* A func:function's string result */
    struct pin_rulebook_s *xfd_rulebook; /* global variables, for $name */
    struct pin_filter_doc_s *xfd_docs; /* Live pin_dyn_copy_nodes docs */
    uint32_t xfd_docs_count;        /* Entries in use in xfd_docs */
    uint32_t xfd_docs_max;          /* Allocated size of xfd_docs */
    xo_filter_t *xfd_filter;        /* The filter this data belongs to */
    struct pin_parse_s *xfd_parse;  /* Parser whose exec state runs functions */
    pin_function_t *xfd_func;       /* func:function found by the last lookup */
};

/*
 * A node-set for libxo's evaluator.  The handle is the slot index + 1.
 * libxo never changes a set after it's built, so a copy shares the
 * slot and counts a reference; a slot with no references is free.
 */
typedef struct pin_filter_ns_s {
    pin_node_id_t *pfn_nodes;	/* Nodes, in the order appended */
    uint32_t pfn_count;		/* Nodes in use */
    uint32_t pfn_max;		/* Allocated size of pfn_nodes */
    uint32_t pfn_refs;		/* References; 0 means the slot is free */
} pin_filter_ns_t;

/*
 * A libxml2 doc that pin_dyn_copy_nodes made.  Each node copied from
 * the store keeps its store node's handle in _private, so a function
 * that returns an argument's node gives back the store node itself;
 * the doc node stands for the root it was copied from, if any.  A
 * call whose arguments hold several roots gets a doc for each, since
 * each is a separate tree (two RTFs must not merge); the extra docs
 * are owned by the call's first doc and freed with it.
 */
typedef struct pin_filter_doc_s {
    xmlDocPtr pfd_doc;		/* The doc */
    xo_eval_node_t pfd_root;	/* The root the doc stands for, or 0 */
    xmlDocPtr pfd_owner;	/* The doc this one is freed with, or NULL */
} pin_filter_doc_t;

/*
 * Data vtable implementation
 */

static void *
pin_filter_data_realloc (xo_filter_data_t *dp UNUSED, void *ptr, size_t sz)
{
    return realloc(ptr, sz);
}

static void
pin_filter_data_free (xo_filter_data_t *dp UNUSED, void *ptr)
{
    free(ptr);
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
	free(dp->xfd_sets[i].pfn_nodes);
    free(dp->xfd_sets);
    for (uint32_t i = 0; i < dp->xfd_docs_count; i++)
	xmlFreeDoc(dp->xfd_docs[i].pfd_doc);
    free(dp->xfd_docs);
    xo_buf_cleanup(&dp->xfd_string_buf);
    xo_buf_cleanup(&dp->xfd_name_buf);
    xo_buf_cleanup(&dp->xfd_result_buf);
    free(dp->xfd_value_buf);
    free(dp->xfd_node_stack);
    free(dp);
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

    char *newp = realloc(dp->xfd_value_buf, newsize);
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

    pin_node_id_t *newp = realloc(dp->xfd_node_stack, newsize * sizeof(*newp));
    if (newp == NULL)
        return -1;

    memset(newp + dp->xfd_node_stack_max, 0,
           (newsize - dp->xfd_node_stack_max) * sizeof(*newp));
    dp->xfd_node_stack = newp;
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

    pin_name_id_t name_id = pin_namepool_atom(dp->xfd_workspace, name, TRUE);
    nid.ni_id = pin_name_id_atom_of(name_id);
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

    pin_name_id_t tag_id = pin_namepool_atom(dp->xfd_workspace, tag, FALSE);
    return (!pin_name_id_is_null(tag_id) && pin_name_id_atom_of(tag_id) == id.ni_id);
}

/*
 * Push/pop a retained-node slot in lock-step with the filter's own frame
 * stack.  The slot starts out null_atom (unknown); pin_filter_set_cur_node
 * fills it in once the caller knows the real node id for this depth.
 */
static void
pin_filter_data_event_open (xo_filter_data_t *dp,
			     const char *tag UNUSED, ssize_t tlen UNUSED)
{
    if (pin_filter_data_node_stack_grow(dp, (size_t) dp->xfd_node_depth + 2) < 0)
	return;

    dp->xfd_node_depth += 1;
    dp->xfd_node_stack[dp->xfd_node_depth] = pin_node_id_null_atom();
}

static void
pin_filter_data_event_close (xo_filter_data_t *dp,
			      const char *tag UNUSED, ssize_t tlen UNUSED)
{
    if (dp->xfd_node_depth > 0)
	dp->xfd_node_depth -= 1;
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

    pin_node_id_t cur = dp->xfd_node_stack[dp->xfd_node_depth];
    if (pin_node_id_is_null(cur))
	return NULL;

    pin_workspace_t *pwp = dp->xfd_workspace;
    const char *result = NULL;

    /* Trailing attribute step ("a/b/@x" or bare "@x"): split at the '@'. */
    const char *at = memchr(name, '@', (size_t) nlen);
    if (at != NULL) {
	size_t elt_len = (size_t) (at - name);
	if (elt_len > 0 && name[elt_len - 1] == '/')
	    elt_len -= 1;

	pin_node_id_t target = cur;
	if (elt_len > 0)
	    target = pin_exec_node_at_path(pwp, cur, name, elt_len);
	if (pin_node_id_is_null(target))
	    return NULL;

	size_t alen = (size_t) nlen - (size_t) (at - name) - 1;
	char abuf[128];
	if (alen >= sizeof(abuf))
	    return NULL;
	memcpy(abuf, at + 1, alen);
	abuf[alen] = '\0';

	pin_node_t *tnodep = pin_node_addr(pwp, target);
	if (tnodep == NULL)
	    return NULL;
	pin_name_id_t aname = pin_namepool_atom(pwp, abuf, FALSE);
	if (pin_name_id_is_null(aname))
	    return NULL;
	result = pin_get_attrib_string(pwp, tnodep, aname);
	if (result == NULL)
	    return NULL;

    } else {
	pin_node_id_t target = pin_exec_node_at_path(pwp, cur, name,
						      (size_t) nlen);
	if (pin_node_id_is_null(target))
	    return NULL;

	xo_buffer_t tbuf;
	xo_buf_init(&tbuf);
	result = pin_exec_node_text(pwp, target, &tbuf);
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

	if (klen == blen && strncmp(cp, bare, (size_t) blen) == 0) {
	    /* copy value to scratch buffer so caller gets NUL-terminated str */
	    size_t vlen = (size_t)(vend - vp);
	    if (pin_filter_data_value_buf_grow(dp, vlen + 1) < 0)
		return NULL;
	    memcpy(dp->xfd_value_buf, vp, vlen);
	    /* The raw string is escaped; values are seen decoded */
	    vlen = pin_source_unescape(NULL, dp->xfd_value_buf, vlen);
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
 * 'name' is not guaranteed to be NUL-terminated, so it is copied into a
 * bounded stack buffer before interning.  Returns NULL if the name is too
 * long, unbound, or has never been interned (and so cannot match any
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

    char buf[128];
    if (nlen < 0 || (size_t) nlen >= sizeof(buf))
	return NULL;
    memcpy(buf, name, (size_t) nlen);
    buf[nlen] = '\0';

    pin_name_id_t var_name = pin_namepool_atom(dp->xfd_workspace, buf, FALSE);
    if (pin_name_id_is_null(var_name))
	return NULL;

    return pin_exec_var_find(dp->xfd_esp, pin_name_id_atom_of(var_name));
}

/*
 * A node's string value, in storage that lasts until the current scope
 * ends: a text or attribute node's own text, or the collected text
 * copied into a run-time string.  NULL when there is no text.
 */
static const char *
pin_filter_node_text_keep (pin_exec_state_t *esp, pin_workspace_t *pwp,
			   pin_node_id_t nid)
{
    xo_buffer_t buf;
    xo_buf_init(&buf);

    const char *text = pin_exec_node_text(pwp, nid, &buf);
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

    pin_workspace_t *pwp = dp->xfd_workspace;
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
	result = pin_filter_node_text_keep(esp, pwp, pin_node_id(v.pv_atom));
	break;

    case PVT_NODESET:
	if (v.pv_atom < esp->pes_nodeset_count) {
	    pin_ns_entry_t *ns = &esp->pes_nodesets[v.pv_atom];
	    if (ns->pne_count > 0)
		result = pin_filter_node_text_keep(esp, pwp,
				pin_node_id(ns->pne_nodes[0]));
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
static inline xo_eval_node_t
pin_filter_node_handle (pin_node_id_t id)
{
    return pa_fixed_atom_of(pin_node_id_atom_of(id));
}

static inline pin_node_t *
pin_filter_node_addr (xo_filter_data_t *dp, xo_eval_node_t node)
{
    if (node == 0)
	return NULL;

    return pin_node_addr(dp->xfd_workspace, pin_node_id(node));
}

static pin_filter_ns_t *
pin_filter_ns_addr (xo_filter_data_t *dp, xo_eval_ns_t ns)
{
    if (ns == 0 || ns > dp->xfd_sets_count)
	return NULL;

    pin_filter_ns_t *nsp = &dp->xfd_sets[ns - 1];
    return nsp->pfn_refs ? nsp : NULL;
}

static xo_eval_ns_t
pin_filter_ns_alloc (xo_filter_data_t *dp)
{
    uint32_t slot;

    for (slot = 0; slot < dp->xfd_sets_count; slot++)
	if (dp->xfd_sets[slot].pfn_refs == 0)
	    break;

    if (slot == dp->xfd_sets_count) {
	if (dp->xfd_sets_count == dp->xfd_sets_max) {
	    uint32_t newmax = dp->xfd_sets_max ? dp->xfd_sets_max * 2 : 8;
	    pin_filter_ns_t *newp = realloc(dp->xfd_sets,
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

static int
pin_filter_ns_append_id (pin_filter_ns_t *nsp, pin_node_id_t id)
{
    if (nsp->pfn_count == nsp->pfn_max) {
	uint32_t newmax = nsp->pfn_max ? nsp->pfn_max * 2 : 8;
	pin_node_id_t *newp = realloc(nsp->pfn_nodes, newmax * sizeof(*newp));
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

    return pin_filter_ns_append_id(nsp, pin_node_id(node));
}

static uint32_t
pin_filter_ns_count (xo_filter_data_t *dp, xo_eval_ns_t ns)
{
    pin_filter_ns_t *nsp = pin_filter_ns_addr(dp, ns);
    return nsp ? nsp->pfn_count : 0;
}

static xo_eval_node_t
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
		    pin_node_id_atom_of(nsp->pfn_nodes[i]));
	    pin_exec_nodeset_append(esp, idx, atom);
	}
    }

    if (dp)
	pin_filter_ns_free(dp, ns);
    return idx;
}

/*
 * The node test for one step.  The principal node type is attribute
 * on the attribute axis and element everywhere else, so "*" and a
 * name only match that type.  A name test also needs the namespace
 * URI to match: null for an unprefixed name, which matches only a
 * node in no namespace.  "p:*" (pft_ns_star) needs only the URI.
 */
typedef struct pin_filter_test_s {
    xo_eval_ntest_t pft_ntest;	/* XO_NTEST_* */
    pin_node_type_t pft_principal; /* PIN_TYPE_ELT or PIN_TYPE_ATTRIB */
    pin_name_id_t pft_name;	/* XO_NTEST_NAME: the local name */
    pin_name_id_t pft_uri;	/* XO_NTEST_NAME: namespace URI, or null */
    bool pft_ns_star;		/* XO_NTEST_NAME: "p:*" (any local name) */
    pin_workspace_t *pft_workspace; /* For the node's namespace map */
} pin_filter_test_t;

/*
 * The namespace URI of a node, or null when it has none.
 */
static pin_name_id_t
pin_filter_node_uri (pin_workspace_t *pwp, pin_node_t *np)
{
    if (np->pn_ns_map == PA_NULL_ATOM)
	return pin_name_id_null_atom();

    pin_ns_map_t *mp = pin_ns_map_addr(pwp, pin_ns_map_id(np->pn_ns_map));
    return mp ? mp->pnm_uri : pin_name_id_null_atom();
}

static int
pin_filter_test_node (const pin_filter_test_t *ptp, pin_node_t *np)
{
    switch (ptp->pft_ntest) {
    case XO_NTEST_NODE:
	return 1;

    case XO_NTEST_TEXT:
	return np->pn_type == PIN_TYPE_TEXT || np->pn_type == PIN_TYPE_UNESC;

    case XO_NTEST_COMMENT:
	return np->pn_type == PIN_TYPE_COMMENT;

    case XO_NTEST_STAR:
	return np->pn_type == ptp->pft_principal;

    case XO_NTEST_NAME:
	if (np->pn_type != ptp->pft_principal)
	    return 0;
	if (!ptp->pft_ns_star && !pin_name_id_equal(np->pn_name, ptp->pft_name))
	    return 0;
	return pin_name_id_equal(pin_filter_node_uri(ptp->pft_workspace, np),
				 ptp->pft_uri);
    }

    return 0;
}

/*
 * Attributes and namespace nodes are children in the store, but they
 * aren't on the child or descendant axes.
 */
static inline int
pin_filter_is_child_type (pin_node_type_t type)
{
    return type != PIN_TYPE_ATTRIB && type != PIN_TYPE_NS
	&& type != PIN_TYPE_ATSTR && type != PIN_TYPE_NSPREF;
}

static int
pin_filter_step_add (pin_filter_ns_t *nsp, const pin_filter_test_t *ptp,
		     pin_node_id_t id, pin_node_t *np)
{
    if (!pin_filter_test_node(ptp, np))
	return 0;

    return pin_filter_ns_append_id(nsp, id);
}

static int
pin_filter_step_descend (pin_workspace_t *pwp, pin_filter_ns_t *nsp,
			 const pin_filter_test_t *ptp, pin_node_t *np)
{
    pin_node_id_t cid = pin_node_child(np);

    while (!pin_node_id_is_null(cid)) {
	pin_node_t *child = pin_node_addr(pwp, cid);
	if (child == NULL || child->pn_depth <= np->pn_depth)
	    break;

	if (pin_filter_is_child_type(child->pn_type)) {
	    if (pin_filter_step_add(nsp, ptp, cid, child) < 0)
		return -1;
	    if (pin_filter_step_descend(pwp, nsp, ptp, child) < 0)
		return -1;
	}

	cid = child->pn_next;
    }

    return 0;
}

/*
 * The following-sibling or preceding-sibling axis, in axis order:
 * the preceding ones nearest first.  An attribute has no siblings.
 */
static int
pin_filter_step_sibling (pin_workspace_t *pwp, pin_filter_ns_t *nsp,
			 const pin_filter_test_t *ptp, pin_node_id_t id,
			 pin_node_t *np, bool preceding)
{
    if (!pin_filter_is_child_type(np->pn_type)
	    || pin_node_id_is_null(np->pn_parent))
	return 0;

    pin_node_t *pnp = pin_node_addr(pwp, np->pn_parent);
    if (pnp == NULL)
	return 0;

    if (!preceding) {
	for (pin_node_id_t cid = np->pn_next; !pin_node_id_is_null(cid); ) {
	    pin_node_t *child = pin_node_addr(pwp, cid);
	    if (child == NULL || child->pn_depth <= pnp->pn_depth)
		break;
	    if (pin_filter_is_child_type(child->pn_type)
		    && pin_filter_step_add(nsp, ptp, cid, child) < 0)
		return -1;
	    cid = child->pn_next;
	}
	return 0;
    }

    /* Collect the ones before 'id', then add them nearest first */
    uint32_t count = 0, max = 0;
    pin_node_id_t *ids = NULL;
    int rc = 0;

    for (pin_node_id_t cid = pin_node_child(pnp);
	     !pin_node_id_is_null(cid) && !pin_node_id_equal(cid, id); ) {
	pin_node_t *child = pin_node_addr(pwp, cid);
	if (child == NULL || child->pn_depth <= pnp->pn_depth)
	    break;
	if (pin_filter_is_child_type(child->pn_type)) {
	    if (count == max) {
		max = max ? max * 2 : 16;
		pin_node_id_t *newp = realloc(ids, max * sizeof(*ids));
		if (newp == NULL) {
		    free(ids);
		    return -1;
		}
		ids = newp;
	    }
	    ids[count] = cid;
	    count += 1;
	}
	cid = child->pn_next;
    }

    for (uint32_t i = count; i > 0 && rc == 0; i--)
	rc = pin_filter_step_add(nsp, ptp, ids[i - 1],
				 pin_node_addr(pwp, ids[i - 1]));

    free(ids);
    return rc;
}

/*
 * Find the URI bound to "prefix" in the running expression's
 * namespace bindings, nearest first.  Returns FALSE when it's unbound,
 * or when no node can have it (it was never interned).
 */
static bool
pin_filter_prefix_uri (xo_filter_data_t *dp, const char *prefix,
		       pin_name_id_t *urip)
{
    for (size_t i = dp->xfd_compile_ns_count; i > 0; i--) {
	const pin_ns_map_t *nsp = &dp->xfd_compile_ns[i - 1];
	const char *pfx = pin_namepool_string(dp->xfd_workspace,
					      nsp->pnm_prefix);
	if (pfx == NULL || strcmp(pfx, prefix) != 0)
	    continue;

	/* The stylesheet's atom may not be the input's; go by string */
	const char *uri = pin_namepool_string(dp->xfd_workspace,
					      nsp->pnm_uri);
	if (uri == NULL)
	    return FALSE;
	*urip = pin_namepool_atom(dp->xfd_workspace, uri, FALSE);
	return !pin_name_id_is_null(*urip);
    }

    return FALSE;
}

static int
pin_filter_step (xo_filter_data_t *dp, xo_eval_node_t node,
		 xo_eval_axis_t axis, xo_eval_ntest_t ntest,
		 const char *name, ssize_t len, xo_eval_ns_t ns)
{
    pin_workspace_t *pwp = dp->xfd_workspace;
    pin_filter_ns_t *nsp = pin_filter_ns_addr(dp, ns);
    pin_node_t *np = pin_filter_node_addr(dp, node);
    if (nsp == NULL || np == NULL)
	return -1;

    pin_node_id_t id = pin_node_id(node);
    pin_filter_test_t test = {
	.pft_ntest = ntest,
	.pft_principal = (axis == XO_AXIS_ATTRIBUTE)
	    ? PIN_TYPE_ATTRIB : PIN_TYPE_ELT,
	.pft_name = pin_name_id_null_atom(),
	.pft_uri = pin_name_id_null_atom(),
	.pft_workspace = pwp,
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
	    if (!pin_filter_prefix_uri(dp, nbuf, &test.pft_uri))
		return 0;	/* Unbound, or a URI no node has */
	    test.pft_ns_star = (strcmp(local, "*") == 0);
	}

	/* A name that was never interned can't match any node */
	if (!test.pft_ns_star) {
	    test.pft_name = pin_namepool_atom(pwp, local, FALSE);
	    if (pin_name_id_is_null(test.pft_name))
		return 0;
	}
    }

    switch (axis) {
    case XO_AXIS_SELF:
	return pin_filter_step_add(nsp, &test, id, np);

    case XO_AXIS_CHILD:
    case XO_AXIS_ATTRIBUTE:;
	pin_boolean_t want_attr = (axis == XO_AXIS_ATTRIBUTE);
	pin_node_id_t cid = pin_node_child(np);

	while (!pin_node_id_is_null(cid)) {
	    pin_node_t *child = pin_node_addr(pwp, cid);
	    if (child == NULL || child->pn_depth <= np->pn_depth)
		break;

	    if (want_attr ? child->pn_type == PIN_TYPE_ATTRIB
		    : pin_filter_is_child_type(child->pn_type)) {
		if (pin_filter_step_add(nsp, &test, cid, child) < 0)
		    return -1;
	    }

	    cid = child->pn_next;
	}
	return 0;

    case XO_AXIS_PARENT:
	if (pin_node_id_is_null(np->pn_parent))
	    return 0;

	return pin_filter_step_add(nsp, &test, np->pn_parent,
				   pin_node_addr(pwp, np->pn_parent));

    case XO_AXIS_ANCESTOR:
    case XO_AXIS_ANCESTOR_OR_SELF:
	if (axis == XO_AXIS_ANCESTOR_OR_SELF
		&& pin_filter_step_add(nsp, &test, id, np) < 0)
	    return -1;

	for (pin_node_id_t pid = np->pn_parent; !pin_node_id_is_null(pid); ) {
	    pin_node_t *pnp = pin_node_addr(pwp, pid);
	    if (pnp == NULL)
		break;
	    if (pin_filter_step_add(nsp, &test, pid, pnp) < 0)
		return -1;
	    pid = pnp->pn_parent;
	}
	return 0;

    case XO_AXIS_DESCENDANT:
    case XO_AXIS_DESCENDANT_OR_SELF:
	if (axis == XO_AXIS_DESCENDANT_OR_SELF
		&& pin_filter_step_add(nsp, &test, id, np) < 0)
	    return -1;

	return pin_filter_step_descend(pwp, nsp, &test, np);

    case XO_AXIS_FOLLOWING_SIBLING:
    case XO_AXIS_PRECEDING_SIBLING:
	return pin_filter_step_sibling(pwp, nsp, &test, id, np,
				       axis == XO_AXIS_PRECEDING_SIBLING);
    }

    return -1;
}

/*
 * The string value: an element or root gives the text of all its
 * descendants, in document order; text and attributes give their own.
 */
static void
pin_filter_text_collect (pin_workspace_t *pwp, pin_node_t *np,
			 xo_buffer_t *xbp)
{
    pin_node_id_t cid = pin_node_child(np);

    while (!pin_node_id_is_null(cid)) {
	pin_node_t *child = pin_node_addr(pwp, cid);
	if (child == NULL || child->pn_depth <= np->pn_depth)
	    break;

	if (child->pn_type == PIN_TYPE_TEXT
		|| child->pn_type == PIN_TYPE_UNESC) {
	    const char *text = pin_textpool_string(pwp,
				    pa_arb_atom_of(pin_node_text(child)));
	    if (text)
		xo_buf_append(xbp, text, (ssize_t) strlen(text));
	} else if (child->pn_type == PIN_TYPE_ELT) {
	    pin_filter_text_collect(pwp, child, xbp);
	}

	cid = child->pn_next;
    }
}

static const char *
pin_filter_string_value (xo_filter_data_t *dp, xo_eval_node_t node)
{
    pin_workspace_t *pwp = dp->xfd_workspace;
    pin_node_t *np = pin_filter_node_addr(dp, node);
    if (np == NULL)
	return "";

    switch (np->pn_type) {
    case PIN_TYPE_TEXT:
    case PIN_TYPE_UNESC:
    case PIN_TYPE_ATTRIB:;
	const char *text = pin_textpool_string(pwp,
				pa_arb_atom_of(pin_node_text(np)));
	return text ? text : "";

    case PIN_TYPE_ELT:
    case PIN_TYPE_ROOT:;
	xo_buffer_t *xbp = &dp->xfd_string_buf;
	xo_buf_reset(xbp);
	pin_filter_text_collect(pwp, np, xbp);
	xo_buf_append(xbp, "", 1);
	return xo_buf_data(xbp, 0);
    }

    return "";
}

/*
 * The qualified name of a node, for name(): "prefix:local" for an
 * element or attribute whose namespace has a prefix, else the local
 * name.  local-name() takes it from here, less the prefix.
 */
static const char *
pin_filter_node_name (xo_filter_data_t *dp, xo_eval_node_t node)
{
    pin_workspace_t *pwp = dp->xfd_workspace;
    pin_node_t *np = pin_filter_node_addr(dp, node);
    if (np == NULL || pin_name_id_is_null(np->pn_name))
	return "";

    if (np->pn_type != PIN_TYPE_ELT && np->pn_type != PIN_TYPE_ATTRIB
	    && np->pn_type != PIN_TYPE_PI)
	return "";

    const char *name = pin_namepool_string(pwp, np->pn_name);
    if (name == NULL)
	return "";

    if (np->pn_type == PIN_TYPE_PI || np->pn_ns_map == PA_NULL_ATOM)
	return name;

    pin_ns_map_t *mp = pin_ns_map_addr(pwp, pin_ns_map_id(np->pn_ns_map));
    const char *prefix = mp ? pin_namepool_string(pwp, mp->pnm_prefix) : NULL;
    if (prefix == NULL || *prefix == '\0')
	return name;

    xo_buffer_t *xbp = &dp->xfd_name_buf;
    xo_buf_reset(xbp);
    xo_buf_append_str(xbp, prefix);
    xo_buf_append(xbp, ":", 1);
    xo_buf_append_str(xbp, name);
    xo_buf_append(xbp, "", 1);
    return xo_buf_data(xbp, 0);
}

/*
 * The namespace URI of a node, for namespace-uri(), or "".
 */
static const char *
pin_filter_node_ns_uri (xo_filter_data_t *dp, xo_eval_node_t node)
{
    pin_workspace_t *pwp = dp->xfd_workspace;
    pin_node_t *np = pin_filter_node_addr(dp, node);
    if (np == NULL || (np->pn_type != PIN_TYPE_ELT
		       && np->pn_type != PIN_TYPE_ATTRIB))
	return "";

    const char *uri = pin_namepool_string(pwp, pin_filter_node_uri(pwp, np));
    return uri ? uri : "";
}

static uint32_t
pin_filter_node_height (pin_workspace_t *pwp, pin_node_id_t id)
{
    uint32_t height = 0;

    for (;;) {
	pin_node_t *np = pin_node_addr(pwp, id);
	if (np == NULL || pin_node_id_is_null(np->pn_parent))
	    break;
	id = np->pn_parent;
	height += 1;
    }

    return height;
}

static inline pin_node_id_t
pin_filter_node_parent (pin_workspace_t *pwp, pin_node_id_t id)
{
    pin_node_t *np = pin_node_addr(pwp, id);
    return np ? np->pn_parent : pin_node_id_null_atom();
}

/*
 * Document order: lift the deeper node to the other's height, then
 * both together until they share a parent, and see which of those two
 * siblings comes first.  An ancestor comes before its descendants.
 * Attributes are the first children in the store, so they come before
 * the element's other children, as XPath wants.  Nodes in different
 * trees are ordered by their roots.
 */
static int
pin_filter_doc_compare (xo_filter_data_t *dp, xo_eval_node_t node1,
			xo_eval_node_t node2)
{
    pin_workspace_t *pwp = dp->xfd_workspace;
    pin_node_id_t id1 = pin_node_id(node1);
    pin_node_id_t id2 = pin_node_id(node2);

    if (node1 == node2)
	return 0;

    uint32_t height1 = pin_filter_node_height(pwp, id1);
    uint32_t height2 = pin_filter_node_height(pwp, id2);

    for ( ; height1 > height2; height1--)
	id1 = pin_filter_node_parent(pwp, id1);
    for ( ; height2 > height1; height2--)
	id2 = pin_filter_node_parent(pwp, id2);

    if (pin_node_id_equal(id1, id2))
	return (node1 == pin_filter_node_handle(id1)) ? -1 : 1;

    for (;;) {
	pin_node_id_t parent1 = pin_filter_node_parent(pwp, id1);
	pin_node_id_t parent2 = pin_filter_node_parent(pwp, id2);
	if (pin_node_id_equal(parent1, parent2))
	    break;
	id1 = parent1;
	id2 = parent2;
    }

    pin_node_t *pnp = pin_node_addr(pwp, pin_filter_node_parent(pwp, id1));
    if (pnp == NULL) {
	xo_eval_node_t root1 = pin_filter_node_handle(id1);
	xo_eval_node_t root2 = pin_filter_node_handle(id2);
	return (root1 < root2) ? -1 : 1;
    }

    pin_node_id_t cid = pin_node_child(pnp);
    while (!pin_node_id_is_null(cid)) {
	if (pin_node_id_equal(cid, id1))
	    return -1;
	if (pin_node_id_equal(cid, id2))
	    return 1;

	pin_node_t *child = pin_node_addr(pwp, cid);
	if (child == NULL || child->pn_depth <= pnp->pn_depth)
	    break;
	cid = child->pn_next;
    }

    return 0;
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
    pin_workspace_t *pwp = dp->xfd_workspace;

    if (prbp == NULL || name == NULL)
	return NULL;
    if (nlen < 0)
	nlen = (ssize_t) strlen(name);

    char buf[128];
    if ((size_t) nlen >= sizeof(buf))
	return NULL;
    memcpy(buf, name, (size_t) nlen);
    buf[nlen] = '\0';

    pin_name_id_t nid = pin_namepool_atom(pwp, buf, FALSE);
    if (pin_name_id_is_null(nid))
	return NULL;

    pin_name_id_t gval = pin_rulebook_global_find(prbp, nid);

    return pin_name_id_is_null(gval) ? NULL : pin_namepool_string(pwp, gval);
}

/*
 * A variable for the eval filter: a node or node-set variable gives
 * libxo a node-set, so paths can start from it ("$dot/@location").
 * Booleans and numbers keep their types; other values go through
 * pin_filter_data_variable_of as strings.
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
	    pin_filter_ns_append_id(nsp, pin_node_id(v.pv_atom));
	} else if (v.pv_atom < esp->pes_nodeset_count) {
	    pin_ns_entry_t *nep = &esp->pes_nodesets[v.pv_atom];
	    for (uint32_t i = 0; i < nep->pne_count; i++)
		pin_filter_ns_append_id(nsp, pin_node_id(nep->pne_nodes[i]));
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
 * Link a node as the last child of 'parent'.  xmlAddChild() would
 * merge adjacent text nodes, freeing one that a node-set may hold.
 */
static void
pin_filter_xml_link (xmlNodePtr parent, xmlNodePtr nodep)
{
    nodep->parent = parent;
    nodep->doc = parent->doc;

    if (parent->last == NULL) {
	parent->children = nodep;
    } else {
	parent->last->next = nodep;
	nodep->prev = parent->last;
    }

    parent->last = nodep;
}

/*
 * Copying a call's node-set arguments into one libxml2 doc.  The map
 * pairs each copied store node with its copy, so an argument's nodes
 * can be found among the copies, wherever they landed.
 */
typedef struct pin_filter_map_s {
    xo_eval_node_t pfm_node;	/* The store node */
    xmlNodePtr pfm_copy;	/* Its copy */
} pin_filter_map_t;

typedef struct pin_filter_copy_s {
    pin_workspace_t *pfc_workspace; /* Where the store nodes are */
    pin_filter_map_t *pfc_map;	/* Copies made */
    uint32_t pfc_count;		/* Entries in use in pfc_map */
    uint32_t pfc_max;		/* Allocated size of pfc_map */
} pin_filter_copy_t;

/*
 * Record a copy: the map entry, plus the store node's handle in
 * _private, for pin_filter_xml_origin().
 */
static void
pin_filter_copy_record (pin_filter_copy_t *pfcp, pin_node_id_t id,
			xmlNodePtr nodep)
{
    xo_eval_node_t node = pin_filter_node_handle(id);

    if (nodep != (xmlNodePtr) nodep->doc)
	nodep->_private = (void *) (uintptr_t) node;

    if (pfcp->pfc_count == pfcp->pfc_max) {
	uint32_t newmax = pfcp->pfc_max ? pfcp->pfc_max * 2 : 32;
	pin_filter_map_t *newp = realloc(pfcp->pfc_map,
					 newmax * sizeof(*newp));
	if (newp == NULL)
	    return;

	pfcp->pfc_map = newp;
	pfcp->pfc_max = newmax;
    }

    pfcp->pfc_map[pfcp->pfc_count].pfm_node = node;
    pfcp->pfc_map[pfcp->pfc_count].pfm_copy = nodep;
    pfcp->pfc_count += 1;
}

static xmlNodePtr
pin_filter_xml_copy (pin_filter_copy_t *pfcp, pin_node_id_t id,
		     xmlNodePtr parent);

/*
 * Copy the children of an element or root.  Namespace nodes aren't
 * copied; an element keeps its name, prefix and all, as one string.
 */
static void
pin_filter_xml_copy_children (pin_filter_copy_t *pfcp, pin_node_t *np,
			      xmlNodePtr parent)
{
    pin_workspace_t *pwp = pfcp->pfc_workspace;
    pin_node_id_t cid = pin_node_child(np);

    while (!pin_node_id_is_null(cid)) {
	pin_node_t *child = pin_node_addr(pwp, cid);
	if (child == NULL || child->pn_depth <= np->pn_depth)
	    break;

	pin_filter_xml_copy(pfcp, cid, parent);
	cid = child->pn_next;
    }
}

/*
 * The store holds a PI as "target\ncontent"
 */
static xmlNodePtr
pin_filter_xml_pi (pin_workspace_t *pwp, pin_node_t *np, xmlDocPtr docp)
{
    const char *text = pin_textpool_string(pwp, np->pn_contents) ?: "";
    const char *nl = strchr(text, '\n');
    size_t tlen = nl ? (size_t) (nl - text) : strlen(text);
    char target[tlen + 1];

    memcpy(target, text, tlen);
    target[tlen] = '\0';

    return xmlNewDocPI(docp, (const xmlChar *) target,
		       (const xmlChar *) (nl ? nl + 1 : NULL));
}

static xmlNodePtr
pin_filter_xml_copy (pin_filter_copy_t *pfcp, pin_node_id_t id,
		     xmlNodePtr parent)
{
    pin_workspace_t *pwp = pfcp->pfc_workspace;
    pin_node_t *np = pin_node_addr(pwp, id);
    xmlDocPtr docp = parent->doc;
    xmlNodePtr nodep = NULL;
    const char *name;
    const char *text;

    if (np == NULL)
	return NULL;

    switch (np->pn_type) {
    case PIN_TYPE_ELT:
	name = pin_namepool_string(pwp, np->pn_name);
	nodep = xmlNewDocNode(docp, NULL, (const xmlChar *) (name ?: ""),
			      NULL);
	if (nodep == NULL)
	    return NULL;

	pin_filter_copy_record(pfcp, id, nodep);
	pin_filter_xml_link(parent, nodep);
	pin_filter_xml_copy_children(pfcp, np, nodep);
	return nodep;

    case PIN_TYPE_ATTRIB:
	name = pin_namepool_string(pwp, np->pn_name);
	text = pin_textpool_string(pwp, pa_arb_atom_of(pin_node_text(np)));
	nodep = (xmlNodePtr) xmlNewProp(parent,
					(const xmlChar *) (name ?: ""),
					(const xmlChar *) (text ?: ""));
	if (nodep != NULL)
	    pin_filter_copy_record(pfcp, id, nodep);
	return nodep;

    case PIN_TYPE_TEXT:
    case PIN_TYPE_UNESC:
	text = pin_textpool_string(pwp, pa_arb_atom_of(pin_node_text(np)));
	nodep = xmlNewDocText(docp, (const xmlChar *) (text ?: ""));
	break;

    case PIN_TYPE_COMMENT:
	text = pin_textpool_string(pwp, np->pn_contents);
	nodep = xmlNewDocComment(docp, (const xmlChar *) (text ?: ""));
	break;

    case PIN_TYPE_PI:
	nodep = pin_filter_xml_pi(pwp, np, docp);
	break;

    default:
	return NULL;
    }

    if (nodep != NULL) {
	pin_filter_copy_record(pfcp, id, nodep);
	pin_filter_xml_link(parent, nodep);
    }

    return nodep;
}

/* Add a doc to the list of live copies; returns its entry */
static pin_filter_doc_t *
pin_filter_doc_add (xo_filter_data_t *dp, xmlDocPtr docp)
{
    if (dp->xfd_docs_count == dp->xfd_docs_max) {
	uint32_t newmax = dp->xfd_docs_max ? dp->xfd_docs_max * 2 : 4;
	pin_filter_doc_t *newp = realloc(dp->xfd_docs,
					 newmax * sizeof(*newp));
	if (newp == NULL)
	    return NULL;

	dp->xfd_docs = newp;
	dp->xfd_docs_max = newmax;
    }

    pin_filter_doc_t *pfdp = &dp->xfd_docs[dp->xfd_docs_count];
    pfdp->pfd_doc = docp;
    pfdp->pfd_root = 0;
    pfdp->pfd_owner = NULL;
    dp->xfd_docs_count += 1;

    return pfdp;
}

static pin_filter_doc_t *
pin_filter_doc_find (xo_filter_data_t *dp, xmlDocPtr docp)
{
    for (uint32_t i = 0; docp != NULL && i < dp->xfd_docs_count; i++)
	if (dp->xfd_docs[i].pfd_doc == docp)
	    return &dp->xfd_docs[i];

    return NULL;
}

void
pin_dyn_free_doc (xo_filter_data_t *dp, xmlDocPtr docp)
{
    /* Walk down, so the swapped-in last entry was already seen */
    for (uint32_t i = dp->xfd_docs_count; i > 0; i--) {
	pin_filter_doc_t *ownedp = &dp->xfd_docs[i - 1];

	if (ownedp->pfd_owner != docp)
	    continue;

	xmlFreeDoc(ownedp->pfd_doc);
	dp->xfd_docs_count -= 1;
	*ownedp = dp->xfd_docs[dp->xfd_docs_count];
    }

    pin_filter_doc_t *pfdp = pin_filter_doc_find(dp, docp);

    if (pfdp != NULL) {
	dp->xfd_docs_count -= 1;
	*pfdp = dp->xfd_docs[dp->xfd_docs_count];
    }

    xmlFreeDoc(docp);
}

/*
 * The doc that stands for 'root' in a call whose first doc is 'docp':
 * the first doc if it has no root yet, else a new doc owned by it.
 */
static xmlDocPtr
pin_filter_root_doc (xo_filter_data_t *dp, xmlDocPtr docp,
		     xo_eval_node_t root)
{
    pin_filter_doc_t *pfdp = pin_filter_doc_find(dp, docp);

    if (pfdp == NULL)
	return NULL;

    if (pfdp->pfd_root == 0 || pfdp->pfd_root == root) {
	pfdp->pfd_root = root;
	return docp;
    }

    xmlDocPtr newp = xmlNewDoc((const xmlChar *) "1.0");
    if (newp == NULL)
	return NULL;

    pfdp = pin_filter_doc_add(dp, newp);
    if (pfdp == NULL) {
	xmlFreeDoc(newp);
	return NULL;
    }

    pfdp->pfd_root = root;
    pfdp->pfd_owner = docp;
    return newp;
}

static int
pin_filter_node_cmp (const void *one, const void *two)
{
    xo_eval_node_t node1 = *(const xo_eval_node_t *) one;
    xo_eval_node_t node2 = *(const xo_eval_node_t *) two;

    return (node1 < node2) ? -1 : (node1 > node2);
}

static int
pin_filter_map_cmp (const void *one, const void *two)
{
    return pin_filter_node_cmp(&((const pin_filter_map_t *) one)->pfm_node,
			       &((const pin_filter_map_t *) two)->pfm_node);
}

/* Is a proper ancestor of 'id' in the sorted list 'nodes'? */
static int
pin_filter_has_ancestor (pin_workspace_t *pwp, pin_node_id_t id,
			 const xo_eval_node_t *nodes, uint32_t count)
{
    for (id = pin_filter_node_parent(pwp, id); !pin_node_id_is_null(id);
	     id = pin_filter_node_parent(pwp, id)) {
	xo_eval_node_t node = pin_filter_node_handle(id);
	if (bsearch(&node, nodes, count, sizeof(node), pin_filter_node_cmp))
	    return TRUE;
    }

    return FALSE;
}

/*
 * Sort nodes into document order: a merge sort, since qsort() can't
 * pass the filter data along to the compare function.
 */
static void
pin_filter_doc_sort (xo_filter_data_t *dp, xo_eval_node_t *nodes,
		     xo_eval_node_t *tmp, uint32_t count)
{
    if (count < 2)
	return;

    uint32_t half = count / 2;
    pin_filter_doc_sort(dp, nodes, tmp, half);
    pin_filter_doc_sort(dp, nodes + half, tmp, count - half);

    uint32_t i = 0, j = half, k = 0;
    while (i < half && j < count) {
	if (pin_filter_doc_compare(dp, nodes[i], nodes[j]) <= 0)
	    tmp[k++] = nodes[i++];
	else
	    tmp[k++] = nodes[j++];
    }
    while (i < half)
	tmp[k++] = nodes[i++];
    while (j < count)
	tmp[k++] = nodes[j++];

    memcpy(nodes, tmp, count * sizeof(*nodes));
}

/*
 * The nodes to copy: every argument's nodes, sorted by handle with
 * duplicates dropped.  Returns the count, or -1 if memory runs out.
 */
static ssize_t
pin_filter_arg_nodes (xo_filter_data_t *dp, int argc,
		      const xo_eval_ext_value_t *argv, xo_eval_node_t **nodesp)
{
    uint32_t total = 0;

    for (int i = 0; i < argc; i++)
	if (argv[i].xee_type == XO_EVAL_EXT_NODESET)
	    total += pin_filter_ns_count(dp, argv[i].xee_ns);

    xo_eval_node_t *nodes = malloc((total + 1) * sizeof(*nodes));
    if (nodes == NULL)
	return -1;

    uint32_t count = 0;
    for (int i = 0; i < argc; i++) {
	if (argv[i].xee_type != XO_EVAL_EXT_NODESET)
	    continue;

	uint32_t nsc = pin_filter_ns_count(dp, argv[i].xee_ns);
	for (uint32_t j = 0; j < nsc; j++)
	    nodes[count++] = pin_filter_ns_get(dp, argv[i].xee_ns, j);
    }

    qsort(nodes, count, sizeof(*nodes), pin_filter_node_cmp);

    uint32_t keep = 0;
    for (uint32_t i = 0; i < count; i++)
	if (nodes[i] != 0 && (keep == 0 || nodes[keep - 1] != nodes[i]))
	    nodes[keep++] = nodes[i];

    *nodesp = nodes;
    return keep;
}

/*
 * Copy the outermost nodes, those with no ancestor among 'nodes', in
 * document order; their subtrees carry the rest.
 */
static int
pin_filter_copy_tops (xo_filter_data_t *dp, pin_filter_copy_t *pfcp,
		      pin_filter_doc_t *pfdp, xo_eval_node_t *nodes,
		      uint32_t count)
{
    pin_workspace_t *pwp = dp->xfd_workspace;
    xmlDocPtr docp = pfdp->pfd_doc;
    xo_eval_node_t *tops = malloc(2 * (count + 1) * sizeof(*tops));
    uint32_t ntops = 0;

    if (tops == NULL)
	return -1;

    for (uint32_t i = 0; i < count; i++)
	if (!pin_filter_has_ancestor(pwp, pin_node_id(nodes[i]),
				     nodes, count))
	    tops[ntops++] = nodes[i];

    pin_filter_doc_sort(dp, tops, tops + count + 1, ntops);

    for (uint32_t i = 0; i < ntops; i++) {
	pin_node_id_t id = pin_node_id(tops[i]);
	pin_node_t *np = pin_node_addr(pwp, id);

	if (np == NULL)
	    continue;

	switch (np->pn_type) {
	case PIN_TYPE_ROOT:;
	    xmlDocPtr rootp = pin_filter_root_doc(dp, docp, tops[i]);
	    if (rootp == NULL)
		break;

	    pin_filter_xml_copy_children(pfcp, np, (xmlNodePtr) rootp);
	    pin_filter_copy_record(pfcp, id, (xmlNodePtr) rootp);

	    /*
	     * libxslt names an RTF's doc with a leading space
	     * (XSLT_IS_RES_TREE_FRAG), and functions given one look
	     * at its contents rather than at the doc.
	     */
	    if ((np->pn_flags & PNF_FRAGMENT) && rootp->name == NULL)
		rootp->name = (char *) xmlStrdup((const xmlChar *)
						 " fake node libxslt");
	    break;

	case PIN_TYPE_ATTRIB:;
	    xmlNodePtr holder = xmlNewDocNode(docp, NULL,
					      (const xmlChar *) "attribute",
					      NULL);
	    if (holder == NULL)
		break;

	    pin_filter_xml_link((xmlNodePtr) docp, holder);
	    pin_filter_xml_copy(pfcp, id, holder);
	    break;

	default:
	    pin_filter_xml_copy(pfcp, id, (xmlNodePtr) docp);
	    break;
	}
    }

    free(tops);
    return 0;
}

xmlDocPtr
pin_dyn_copy_nodes (xo_filter_data_t *dp, int argc,
		    const xo_eval_ext_value_t *argv, xmlNodeSetPtr *sets)
{
    pin_filter_copy_t copy = { .pfc_workspace = dp->xfd_workspace };
    xo_eval_node_t *nodes = NULL;
    pin_filter_doc_t *pfdp = NULL;
    xmlDocPtr docp = NULL;
    int nodesets = 0;

    for (int i = 0; i < argc; i++)
	if (argv[i].xee_type == XO_EVAL_EXT_NODESET && sets[i] != NULL)
	    nodesets += 1;

    if (nodesets == 0)
	return NULL;

    ssize_t count = pin_filter_arg_nodes(dp, argc, argv, &nodes);
    if (count < 0)
	return NULL;

    docp = xmlNewDoc((const xmlChar *) "1.0");
    if (docp == NULL)
	goto done;

    pfdp = pin_filter_doc_add(dp, docp);
    if (pfdp == NULL) {
	xmlFreeDoc(docp);
	docp = NULL;
	goto done;
    }

    if (pin_filter_copy_tops(dp, &copy, pfdp, nodes, count) < 0)
	goto done;

    qsort(copy.pfc_map, copy.pfc_count, sizeof(*copy.pfc_map),
	  pin_filter_map_cmp);

    /* A node with no copy (a namespace) is left out of its set */
    for (int i = 0; i < argc; i++) {
	if (argv[i].xee_type != XO_EVAL_EXT_NODESET || sets[i] == NULL)
	    continue;

	uint32_t nsc = pin_filter_ns_count(dp, argv[i].xee_ns);
	for (uint32_t j = 0; j < nsc; j++) {
	    pin_filter_map_t key = {
		.pfm_node = pin_filter_ns_get(dp, argv[i].xee_ns, j),
	    };
	    pin_filter_map_t *mp = bsearch(&key, copy.pfc_map, copy.pfc_count,
					   sizeof(key), pin_filter_map_cmp);
	    if (mp != NULL)
		xmlXPathNodeSetAdd(sets[i], mp->pfm_copy);
	}
    }

 done:
    free(copy.pfc_map);
    free(nodes);
    return docp;
}

/*
 * The store node a libxml2 node was copied from, or 0 if it wasn't
 * (it's new, or the holder of an attribute).  Only nodes in our own
 * docs are asked, since _private belongs to whoever made the doc.
 */
static xo_eval_node_t
pin_filter_xml_origin (xo_filter_data_t *dp, xmlNodePtr nodep)
{
    pin_filter_doc_t *pfdp = pin_filter_doc_find(dp, nodep->doc);
    if (pfdp == NULL)
	return 0;

    if (nodep == (xmlNodePtr) nodep->doc)
	return pfdp->pfd_root;

    return (xo_eval_node_t) (uintptr_t) nodep->_private;
}

/* The qualified name of a libxml2 element or attribute; free with xmlFree */
static xmlChar *
pin_filter_xml_qname (xmlNodePtr nodep)
{
    const xmlChar *prefix = nodep->ns ? nodep->ns->prefix : NULL;

    return xmlBuildQName(nodep->name, prefix, NULL, 0);
}

static int
pin_filter_store_attrib (pin_output_t *sinkp, xmlAttrPtr attrp)
{
    xmlChar *qname = pin_filter_xml_qname((xmlNodePtr) attrp);
    xmlChar *value = xmlNodeListGetString(attrp->doc, attrp->children, 1);
    const char *prefix = attrp->ns ? (const char *) attrp->ns->prefix : NULL;
    const char *uri = attrp->ns ? (const char *) attrp->ns->href : NULL;
    int rc = -1;

    if (qname != NULL)
	rc = sinkp->po_funcs->pof_attrib(sinkp->po_opaque, prefix, uri,
					 (const char *) qname,
					 value ? (const char *) value : "");

    if (qname != attrp->name)
	xmlFree(qname);
    xmlFree(value);
    return rc;
}

/*
 * Copy a libxml2 node into the store through a store sink.  Namespace
 * declarations and DTD nodes have no store form and are left out.
 */
static int
pin_filter_store_copy (pin_output_t *sinkp, xmlNodePtr nodep)
{
    const pin_output_funcs_t *funcs = sinkp->po_funcs;
    void *opaque = sinkp->po_opaque;
    const char *content = (const char *) nodep->content;
    int rc = 0;

    switch (nodep->type) {
    case XML_DOCUMENT_NODE:
    case XML_HTML_DOCUMENT_NODE:
    case XML_DOCUMENT_FRAG_NODE:
	for (xmlNodePtr cp = nodep->children; cp && rc == 0; cp = cp->next)
	    rc = pin_filter_store_copy(sinkp, cp);
	break;

    case XML_ELEMENT_NODE:;
	xmlChar *qname = pin_filter_xml_qname(nodep);
	if (qname == NULL)
	    return -1;

	const char *prefix = nodep->ns ? (const char *) nodep->ns->prefix
	    : NULL;
	const char *uri = nodep->ns ? (const char *) nodep->ns->href : NULL;
	rc = funcs->pof_open(opaque, prefix, uri, (const char *) qname);
	if (qname != nodep->name)
	    xmlFree(qname);

	for (xmlAttrPtr ap = nodep->properties; ap && rc == 0; ap = ap->next)
	    rc = pin_filter_store_attrib(sinkp, ap);

	for (xmlNodePtr cp = nodep->children; cp && rc == 0; cp = cp->next)
	    rc = pin_filter_store_copy(sinkp, cp);

	if (rc == 0)
	    rc = funcs->pof_close(opaque, NULL, NULL, NULL);
	break;

    case XML_ATTRIBUTE_NODE:
	rc = pin_filter_store_attrib(sinkp, (xmlAttrPtr) nodep);
	break;

    case XML_TEXT_NODE:
    case XML_CDATA_SECTION_NODE:
	if (content != NULL)
	    rc = funcs->pof_text(opaque, content, strlen(content),
				 nodep->name == xmlStringTextNoenc
				 ? PIN_OUTPUT_TEXT_UNESC : 0);
	break;

    case XML_COMMENT_NODE:
	rc = funcs->pof_comment(opaque, content ?: "");
	break;

    case XML_PI_NODE:
	rc = funcs->pof_pi(opaque, (const char *) nodep->name, content);
	break;

    default:
	break;
    }

    return rc;
}

/* The last child of 'root', starting the walk from 'last' if set */
static pin_node_id_t
pin_filter_store_last (pin_workspace_t *pwp, pin_node_id_t root,
		       pin_node_id_t last)
{
    pin_node_t *rootp = pin_node_addr(pwp, root);
    pin_node_t *np = pin_node_id_is_null(last) ? rootp
	: pin_node_addr(pwp, last);
    if (rootp == NULL || np == NULL)
	return last;

    pin_node_id_t id = pin_node_id_is_null(last) ? pin_node_child(np)
	: np->pn_next;

    /* A last child's pn_next leads back up, to a shallower node */
    while (!pin_node_id_is_null(id)) {
	np = pin_node_addr(pwp, id);
	if (np == NULL || np->pn_depth <= rootp->pn_depth)
	    break;

	last = id;
	id = np->pn_next;
    }

    return last;
}

/*
 * Make a store fragment for a function's result and start a store
 * sink on it.  The exec state owns the fragment, freeing it when the
 * scope that made it ends.
 */
static pin_node_id_t
pin_filter_store_frag (xo_filter_data_t *dp, pin_output_t *sinkp)
{
    pin_workspace_t *pwp = dp->xfd_workspace;
    pin_node_id_t root = pin_output_store_root(pwp);

    if (pin_node_id_is_null(root))
	return root;

    pin_exec_frag_add(dp->xfd_esp, root);
    if (pin_output_store_init(sinkp, pwp, root) < 0)
	return pin_node_id_null_atom();

    return root;
}

xo_eval_ext_value_t
pin_dyn_store_nodes (xo_filter_data_t *dp, xmlNodeSetPtr setp)
{
    xo_eval_ext_value_t rv = { .xee_type = XO_EVAL_EXT_MISSING };
    pin_workspace_t *pwp = dp->xfd_workspace;
    pin_output_t sink = { .po_funcs = NULL };
    pin_node_id_t root = pin_node_id_null_atom();
    pin_node_id_t last = pin_node_id_null_atom();
    int count = setp ? setp->nodeNr : 0;

    /* With no exec state, nothing could free a fragment */
    if (dp->xfd_esp == NULL)
	return rv;

    xo_eval_ns_t ns = pin_filter_ns_alloc(dp);
    pin_filter_ns_t *nsp = pin_filter_ns_addr(dp, ns);
    if (nsp == NULL)
	return rv;

    for (int i = 0; i < count; i++) {
	xmlNodePtr nodep = setp->nodeTab[i];
	xo_eval_node_t node = pin_filter_xml_origin(dp, nodep);

	if (node != 0) {
	    pin_filter_ns_append_id(nsp, pin_node_id(node));
	    continue;
	}

	if (nodep->type == XML_NAMESPACE_DECL)
	    continue;

	/* A doc (an RTF) becomes a fragment of its own */
	if (nodep->type == XML_DOCUMENT_NODE
		|| nodep->type == XML_HTML_DOCUMENT_NODE) {
	    pin_output_t dsink = { .po_funcs = NULL };
	    pin_node_id_t droot = pin_filter_store_frag(dp, &dsink);
	    if (pin_node_id_is_null(droot))
		continue;

	    pin_filter_store_copy(&dsink, nodep);
	    pin_output_free(&dsink);
	    pin_filter_ns_append_id(nsp, droot);
	    continue;
	}

	/* Other new nodes share one fragment, each a child of its root */
	if (pin_node_id_is_null(root)) {
	    root = pin_filter_store_frag(dp, &sink);
	    if (pin_node_id_is_null(root))
		continue;
	}

	/* A failed copy can leave part of a node; it's still a node */
	pin_filter_store_copy(&sink, nodep);
	pin_node_id_t newlast = pin_filter_store_last(pwp, root, last);
	if (!pin_node_id_equal(newlast, last))
	    pin_filter_ns_append_id(nsp, newlast);
	last = newlast;
    }

    if (!pin_node_id_is_null(root))
	pin_output_free(&sink);

    rv.xee_type = XO_EVAL_EXT_NODESET;
    rv.xee_ns = ns;
    return rv;
}

/*
 * Split a possibly-prefixed XPath function name ("slax:printf") into
 * its prefix and local parts. Pure string work -- no namespace lookup.
 * Returns FALSE if 'name' has no ':', meaning it isn't a namespace-
 * prefixed call at all and so isn't ours to resolve, or if either part
 * doesn't fit in the caller's buffer.
 */
static int
pin_split_qname (const char *name, char *prefix, size_t prefix_max,
		  char *local, size_t local_max)
{
    const char *colon = strchr(name, ':');
    if (colon == NULL)
	return FALSE;

    size_t plen = (size_t) (colon - name);
    size_t llen = strlen(colon + 1);
    if (plen == 0 || plen >= prefix_max || llen == 0 || llen >= local_max)
	return FALSE;

    memcpy(prefix, name, plen);
    prefix[plen] = '\0';
    memcpy(local, colon + 1, llen);
    local[llen] = '\0';
    return TRUE;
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
 * Note: this in-scope lookup only runs for call sites that record
 * bindings (currently pin_op_push_eval, for "real" XPath expressions
 * -- select=/test=/etc.). The match-pattern predicate compile path
 * (xo_filter_pred_prog, lazily compiling predicates found in
 * xsl:template match= patterns) does not yet thread a namespace stack
 * through to its compile call, so prefixed function calls inside
 * pattern predicates always fall straight through to
 * pdo_resolve_prefix -- a known, flagged gap, not an oversight.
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
static char pin_filter_last_func_name[128];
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
 * Split 'name' and find the URI for its prefix, as described above.
 * Returns FALSE when the name isn't ours or the prefix is unknown.
 */
static int
pin_filter_function_uri (xo_filter_data_t *dp, const char *name,
			 char *local, size_t local_max,
			 char *uri, size_t uri_max)
{
    char prefix[64];

    if (!pin_split_qname(name, prefix, sizeof(prefix), local, local_max))
	return FALSE;			/* no colon; not ours */

    const char *found = NULL;

    if (dp != NULL && dp->xfd_compile_ns != NULL) {
	for (size_t i = dp->xfd_compile_ns_count; i > 0; i--) {
	    const pin_ns_map_t *nsp = &dp->xfd_compile_ns[i - 1];
	    const char *pfx = pin_namepool_string(dp->xfd_workspace,
						   nsp->pnm_prefix);
	    if (pfx != NULL && strcmp(pfx, prefix) == 0) {
		found = pin_namepool_string(dp->xfd_workspace, nsp->pnm_uri);
		break;
	    }
	}
    }

    if (found == NULL) {
	if (pin_dyn_ops == NULL || pin_dyn_ops->pdo_resolve_prefix == NULL)
	    return FALSE;		/* no provider registered */

	found = pin_dyn_ops->pdo_resolve_prefix(prefix);
	if (found == NULL)
	    return FALSE;		/* unknown prefix */
    }

    size_t ulen = strlen(found);
    if (ulen >= uri_max)
	return FALSE;

    memcpy(uri, found, ulen + 1);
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

    snprintf(pin_filter_last_func_name, sizeof(pin_filter_last_func_name),
	     "%s", name);
    pin_filter_last_func_desc = desc;
    pin_filter_last_func_arghelp = arghelp;
    pin_filter_last_func_set = 1;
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
		    pin_node_id_atom_of(nsp->pfn_nodes[i])));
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

    if (pfp == NULL || parsep == NULL || pin_op_id_is_null(pfp->pf_ops))
	return rv;

    pin_exec_state_t *esp = &parsep->pp_exec;
    pin_exec_state_t *saved_esp = dp->xfd_esp;
    const pin_ns_map_t *saved_ns = dp->xfd_compile_ns;
    size_t saved_ns_count = dp->xfd_compile_ns_count;

    const xo_eval_ctx_t *ctxp = xo_filter_eval_context(dp->xfd_filter);
    pin_node_id_t ctx = (ctxp && ctxp->xec_node)
	? pin_node_id(ctxp->xec_node) : pin_exec_context(esp);

    pin_exec_marks_t marks;
    pin_exec_marks_save(esp, &marks);

    uint32_t nparams = 0;
    for (int i = 0; i < argc && (uint32_t) i < pfp->pf_param_count; i++) {
	pin_value_t v = pin_filter_value_pin(dp, esp, &argv[i]);
	pin_exec_stage_pending_param(esp,
		pin_name_id_atom_of(pfp->pf_params[i]), v);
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

    pin_exec_marks_restore(esp, &marks);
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

    pin_workspace_t *pwp = dp->xfd_workspace;
    pin_name_id_t uri_id = pin_namepool_atom(pwp, uri, FALSE);
    pin_name_id_t local_id = pin_namepool_atom(pwp, local, FALSE);
    if (pin_name_id_is_null(uri_id) || pin_name_id_is_null(local_id))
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
pin_filter_is_node_set (xo_filter_t *xfp, const pin_ns_map_t *bindings,
			size_t count, const char *name)
{
    char local[64], uri[256];
    int nargs, min_args;

    pin_filter_set_compile_ns(xfp, bindings, count);

    xo_filter_data_t *dp = xo_filter_get_data_ptr(xfp);
    if (!pin_filter_function_uri(dp, name, local, sizeof(local),
				 uri, sizeof(uri)))
	return FALSE;

    return (pin_filter_find_node_set(local, uri, &nargs, &min_args) != NULL);
}

pin_function_t *
pin_filter_function_lookup (xo_filter_t *xfp, pin_rulebook_t *rb,
			    const char *name)
{
    char local[64], uri[256];

    xo_filter_data_t *dp = xo_filter_get_data_ptr(xfp);
    if (!pin_filter_function_uri(dp, name, local, sizeof(local),
				 uri, sizeof(uri)))
	return NULL;

    pin_workspace_t *pwp = rb->prb_workspace;
    pin_name_id_t uri_id = pin_namepool_atom(pwp, uri, FALSE);
    pin_name_id_t local_id = pin_namepool_atom(pwp, local, FALSE);
    if (pin_name_id_is_null(uri_id) || pin_name_id_is_null(local_id))
	return NULL;

    return pin_rulebook_function_find(rb, uri_id, local_id);
}

static xo_eval_ext_fn_t
pin_filter_find_function (xo_filter_data_t *dp, const char *name,
			   int *nargsp, int *min_argsp)
{
    char local[64], uri[256];

    if (!pin_filter_function_uri(dp, name, local, sizeof(local),
				 uri, sizeof(uri)))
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
 * xfdo_find_function2 hook: the same lookup, for a provider's typed
 * functions.  libxo tries this one first.
 */
static xo_eval_ext_fn2_t
pin_filter_find_function2 (xo_filter_data_t *dp, const char *name,
			   int *nargsp, int *min_argsp)
{
    char local[64], uri[256];

    if (!pin_filter_function_uri(dp, name, local, sizeof(local),
				 uri, sizeof(uri)))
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

static void
pin_filter_data_error (xo_filter_data_t *dp UNUSED, const char *fmt,
			va_list vap)
{
    vsnprintf(pin_filter_last_error, sizeof(pin_filter_last_error), fmt, vap);
    pin_filter_last_error_set = 1;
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
		       ssize_t alt, pin_rule_id_t rid, double priority,
		       int16_t import_prec)
{
    uint32_t action = pa_fixed_atom_of(pin_rule_id_atom_of(rid));
    return xo_filter_add_parsed(NULL, xfp, src_xdp, alt, action, priority,
				import_prec);
}

static xo_filter_t *
pin_filter_create_ops (xo_handle_t *xop, pin_workspace_t *pwp,
		       xo_filter_data_ops_t *ops)
{
    xo_filter_data_t *dp = calloc(1, sizeof(*dp));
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
pin_filter_create (xo_handle_t *xop, pin_workspace_t *pwp)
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
pin_filter_create_eval (xo_handle_t *xop, pin_workspace_t *pwp)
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
pin_filter_eval_node (pin_node_id_t id)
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
pin_filter_set_cur_node (xo_filter_t *xfp, pin_node_id_t node)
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
pin_filter_set_compile_ns (xo_filter_t *xfp, const pin_ns_map_t *bindings,
			    size_t count)
{
    xo_filter_data_t *dp = xo_filter_get_data_ptr(xfp);
    if (dp) {
	dp->xfd_compile_ns = bindings;
	dp->xfd_compile_ns_count = count;
    }
}
