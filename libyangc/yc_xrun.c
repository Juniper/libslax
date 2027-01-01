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
 * Running XPath over the view.  This is the data backend libxo's
 * evaluator calls for the node-set operations: a node is a vnode
 * index, a node-set is a handle into a table of index arrays.  The
 * functions of RFC 7950 section 10 are here too; other functions come
 * from libpin's dynamic provider (libslax) when there is one.
 */

#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdarg.h>

#include "yc_vint.h"
#include <libxml/xmlregexp.h>
#include <libxo/xo.h>
#include <libxo/xo_buf.h>
#include <libxo/xo_filter.h>
#include <libpin/pin_dyn.h>

typedef struct yc_xns_s {
    uint32_t *yxn_nodes;
    unsigned yxn_count;
    unsigned yxn_max;
    unsigned yxn_refs;		/* 0: the slot is free */
} yc_xns_t;

typedef struct yc_xcache_s {
    char *ycc_text;
    xo_eval_prog_t *ycc_prog;
    char *ycc_why;		/* Why it did not compile */
} yc_xcache_t;

typedef struct yc_xrun_s {
    yc_valid_t *xr_vh;
    xo_filter_t *xr_xfp;
    struct xo_xparse_data_s *xr_xdp;
    xo_filter_data_t *xr_dp;
    yc_xns_t *xr_ns;		/* Handle n is xr_ns[n - 1] */
    unsigned xr_ns_count;
    unsigned xr_ns_max;
    yc_xcache_t *xr_cache;
    unsigned xr_cache_count;
    unsigned xr_cache_max;
    char xr_msg[512];		/* The last message from libxo */
    char *xr_str;		/* For string values */
    size_t xr_str_len;
    size_t xr_str_max;
    char xr_name[256];
    char xr_why[640];		/* What yc_xrun_* give back */
    uint32_t xr_ctx;		/* The context node, for current() */
} yc_xrun_t;

struct xo_filter_data_s {
    yc_xrun_t *xd_xr;
};

#define XR(_dp) ((_dp)->xd_xr)

static void *
yc_xo_realloc (xo_filter_data_t *dp UNUSED, void *ptr, size_t size)
{
    return realloc(ptr, size);
}

static void
yc_xo_free (xo_filter_data_t *dp UNUSED, void *ptr)
{
    free(ptr);
}

static int
yc_xo_name_eq (xo_filter_data_t *dp UNUSED, xo_name_id_t id UNUSED,
               const char *tag UNUSED, ssize_t len UNUSED)
{
    return 0;
}

static void
yc_xo_error (xo_filter_data_t *dp, const char *fmt, va_list vap)
{
    yc_xrun_t *xr = XR(dp);

    if (xr->xr_msg[0] == '\0')
        vsnprintf(xr->xr_msg, sizeof(xr->xr_msg), fmt, vap);
}

/* Node-sets */

static yc_xns_t *
yc_xo_ns_addr (yc_xrun_t *xr, xo_eval_ns_t ns)
{
    if (ns == 0 || ns > xr->xr_ns_count || xr->xr_ns[ns - 1].yxn_refs == 0)
        return NULL;
    return &xr->xr_ns[ns - 1];
}

static xo_eval_ns_t
yc_xo_ns_alloc (xo_filter_data_t *dp)
{
    yc_xrun_t *xr = XR(dp);
    unsigned i;

    for (i = 0; i < xr->xr_ns_count; i++)
        if (xr->xr_ns[i].yxn_refs == 0)
            break;

    if (i == xr->xr_ns_count) {
        if (xr->xr_ns_count == xr->xr_ns_max) {
            unsigned nmax = xr->xr_ns_max ? xr->xr_ns_max * 2 : 32;
            yc_xns_t *np = realloc(xr->xr_ns, nmax * sizeof(*np));

            if (np == NULL)
                return 0;
            xr->xr_ns = np;
            xr->xr_ns_max = nmax;
        }
        xr->xr_ns_count += 1;
    }

    yc_xns_t *nsp = &xr->xr_ns[i];

    nsp->yxn_count = 0;
    nsp->yxn_refs = 1;
    return i + 1;
}

static void
yc_xo_ns_free (xo_filter_data_t *dp, xo_eval_ns_t ns)
{
    yc_xns_t *nsp = yc_xo_ns_addr(XR(dp), ns);

    if (nsp == NULL)
        return;
    nsp->yxn_refs -= 1;
    if (nsp->yxn_refs == 0)
        nsp->yxn_count = 0;
}

static int
yc_xo_ns_append (xo_filter_data_t *dp, xo_eval_ns_t ns, xo_eval_node_t node)
{
    yc_xns_t *nsp = yc_xo_ns_addr(XR(dp), ns);

    if (nsp == NULL)
        return -1;

    if (nsp->yxn_count == nsp->yxn_max) {
        unsigned nmax = nsp->yxn_max ? nsp->yxn_max * 2 : 8;
        uint32_t *np = realloc(nsp->yxn_nodes, nmax * sizeof(*np));

        if (np == NULL)
            return -1;
        nsp->yxn_nodes = np;
        nsp->yxn_max = nmax;
    }
    nsp->yxn_nodes[nsp->yxn_count++] = node;
    return 0;
}

static uint32_t
yc_xo_ns_count (xo_filter_data_t *dp, xo_eval_ns_t ns)
{
    yc_xns_t *nsp = yc_xo_ns_addr(XR(dp), ns);

    return nsp ? nsp->yxn_count : 0;
}

static xo_eval_node_t
yc_xo_ns_get (xo_filter_data_t *dp, xo_eval_ns_t ns, uint32_t index)
{
    yc_xns_t *nsp = yc_xo_ns_addr(XR(dp), ns);

    return (nsp && index < nsp->yxn_count) ? nsp->yxn_nodes[index] : 0;
}

/* The set is never changed once built, so a copy is the same set */
static xo_eval_ns_t
yc_xo_ns_copy (xo_filter_data_t *dp, xo_eval_ns_t ns)
{
    yc_xns_t *nsp = yc_xo_ns_addr(XR(dp), ns);

    if (nsp == NULL)
        return 0;
    nsp->yxn_refs += 1;
    return ns;
}

/* Steps */

static const yc_vmod_t *
yc_xo_node_module (yc_valid_t *vh, uint32_t vn)
{
    yc_snode_rec_t *srp = yc_vh_snode(vh, vh->yv_nodes[vn].yvn_snode);

    if (srp == NULL)
        return NULL;
    return yc_vmod_by_num(vh, yc_module_id_atom_of(srp->ysn_module).pfa_atom);
}

/* Does a node pass the test?  "mod" is the module name, or NULL */
static int
yc_xo_match (yc_valid_t *vh, uint32_t vn, xo_eval_ntest_t ntest,
             const char *mod, const char *local)
{
    yc_vnode_t *vnp = &vh->yv_nodes[vn];

    if (vnp->yvn_flags & YVN_PRUNED)
        return FALSE;

    switch (ntest) {
    case XO_NTEST_NODE:
        return TRUE;

    case XO_NTEST_STAR:
        return vn != YC_VN_ROOT;

    case XO_NTEST_NAME:
    case XO_NTEST_NAME_ANY_NS: {
        const char *name = vn == YC_VN_ROOT ? NULL
                                : yc_vh_snode_name(vh, vnp->yvn_snode);

        if (name == NULL)
            return FALSE;
        if (local && strcmp(local, "*") != 0 && strcmp(name, local) != 0)
            return FALSE;
        if (mod && ntest == XO_NTEST_NAME) {
            const yc_vmod_t *vmp = yc_xo_node_module(vh, vn);

            if (vmp == NULL || (strcmp(vmp->yvm_name, mod) != 0
                                && strcmp(vmp->yvm_prefix, mod) != 0))
                return FALSE;
        }
        return TRUE;
    }

    default:
        return FALSE;
    }
}

static void
yc_xo_descend (yc_xrun_t *xr, uint32_t vn, xo_eval_ntest_t ntest,
               const char *mod, const char *local, xo_eval_ns_t ns)
{
    yc_valid_t *vh = xr->xr_vh;

    for (uint32_t c = vh->yv_nodes[vn].yvn_child; c;
                c = vh->yv_nodes[c].yvn_next) {
        if (vh->yv_nodes[c].yvn_flags & YVN_PRUNED)
            continue;
        if (yc_xo_match(vh, c, ntest, mod, local))
            yc_xo_ns_append(xr->xr_dp, ns, c);
        yc_xo_descend(xr, c, ntest, mod, local, ns);
    }
}

static int
yc_xo_step (xo_filter_data_t *dp, xo_eval_node_t node, xo_eval_axis_t axis,
            xo_eval_ntest_t ntest, const char *name, ssize_t len,
            xo_eval_ns_t ns)
{
    yc_xrun_t *xr = XR(dp);
    yc_valid_t *vh = xr->xr_vh;
    char *mod = NULL, *local = NULL;
    yc_vnode_t *vnp;

    if (node == 0 || node >= vh->yv_node_count)
        return -1;
    vnp = &vh->yv_nodes[node];

    if ((ntest == XO_NTEST_NAME || ntest == XO_NTEST_NAME_ANY_NS) && name) {
        if (len < 0 || len >= (ssize_t) sizeof(xr->xr_name))
            return -1;
        memcpy(xr->xr_name, name, len);
        xr->xr_name[len] = '\0';
        local = xr->xr_name;

        char *colon = ntest == XO_NTEST_NAME ? strchr(local, ':') : NULL;

        if (colon) {
            *colon = '\0';
            mod = local;
            local = colon + 1;
        }
    }

#define YC_XO_ADD(_v) do { \
        if (yc_xo_match(vh, (_v), ntest, mod, local)) \
            yc_xo_ns_append(dp, ns, (_v)); \
    } while (0)

    switch (axis) {
    case XO_AXIS_SELF:
        YC_XO_ADD(node);
        break;

    case XO_AXIS_CHILD:
        /*
         * Siblings of one schema node match or fail together, so test
         * a run once and skip it whole when it fails.
         */
        yc_view_order(vh);
        for (uint32_t c = vnp->yvn_child; c; ) {
            uint32_t runend = vh->yv_nodes[c].yvn_run_end;
            int tested = FALSE, matched = FALSE;

            for (uint32_t m = c; ; m = vh->yv_nodes[m].yvn_next) {
                if (!(vh->yv_nodes[m].yvn_flags & YVN_PRUNED)) {
                    if (!tested) {
                        matched = yc_xo_match(vh, m, ntest, mod, local);
                        tested = TRUE;
                    }
                    if (!matched)
                        break;
                    yc_xo_ns_append(dp, ns, m);
                }
                if (m == runend)
                    break;
            }
            c = vh->yv_nodes[runend].yvn_next;
        }
        break;

    case XO_AXIS_PARENT:
        if (vnp->yvn_parent)
            YC_XO_ADD(vnp->yvn_parent);
        break;

    case XO_AXIS_ANCESTOR_OR_SELF:
        YC_XO_ADD(node);
        /* FALLTHROUGH */
    case XO_AXIS_ANCESTOR:
        for (uint32_t p = vnp->yvn_parent; p; p = vh->yv_nodes[p].yvn_parent)
            YC_XO_ADD(p);
        break;

    case XO_AXIS_DESCENDANT_OR_SELF:
        YC_XO_ADD(node);
        /* FALLTHROUGH */
    case XO_AXIS_DESCENDANT:
        yc_xo_descend(xr, node, ntest, mod, local, ns);
        break;

    case XO_AXIS_FOLLOWING_SIBLING:
        for (uint32_t s = vnp->yvn_next; s; s = vh->yv_nodes[s].yvn_next)
            YC_XO_ADD(s);
        break;

    case XO_AXIS_PRECEDING_SIBLING:
        for (uint32_t s = vnp->yvn_prev; s; s = vh->yv_nodes[s].yvn_prev)
            YC_XO_ADD(s);
        break;

    default:		/* attribute: the view has none */
        break;
    }
#undef YC_XO_ADD

    return 0;
}

/* Values */

static void
yc_xo_str_add (yc_xrun_t *xr, const char *text)
{
    size_t len = strlen(text);

    if (xr->xr_str_len + len + 1 > xr->xr_str_max) {
        size_t nmax = (xr->xr_str_len + len + 1) * 2;
        char *np = realloc(xr->xr_str, nmax);

        if (np == NULL)
            return;
        xr->xr_str = np;
        xr->xr_str_max = nmax;
    }
    memcpy(xr->xr_str + xr->xr_str_len, text, len + 1);
    xr->xr_str_len += len;
}

static void
yc_xo_collect (yc_xrun_t *xr, uint32_t vn)
{
    yc_valid_t *vh = xr->xr_vh;

    if (vh->yv_nodes[vn].yvn_value)
        yc_xo_str_add(xr, vh->yv_nodes[vn].yvn_value);
    for (uint32_t c = vh->yv_nodes[vn].yvn_child; c;
                c = vh->yv_nodes[c].yvn_next)
        if (!(vh->yv_nodes[c].yvn_flags & YVN_PRUNED))
            yc_xo_collect(xr, c);
}

static const char *
yc_xo_string_value (xo_filter_data_t *dp, xo_eval_node_t node)
{
    yc_xrun_t *xr = XR(dp);

    xr->xr_str_len = 0;
    yc_xo_str_add(xr, "");
    if (node && node < xr->xr_vh->yv_node_count)
        yc_xo_collect(xr, node);
    return xr->xr_str ? xr->xr_str : "";
}

static const char *
yc_xo_node_name (xo_filter_data_t *dp, xo_eval_node_t node)
{
    yc_xrun_t *xr = XR(dp);
    const char *name = NULL;

    if (node && node < xr->xr_vh->yv_node_count && node != YC_VN_ROOT)
        name = yc_vh_snode_name(xr->xr_vh, xr->xr_vh->yv_nodes[node].yvn_snode);
    return name ? name : "";
}

static const char *
yc_xo_node_ns_uri (xo_filter_data_t *dp, xo_eval_node_t node)
{
    yc_xrun_t *xr = XR(dp);
    const yc_vmod_t *vmp = NULL;

    if (node && node < xr->xr_vh->yv_node_count && node != YC_VN_ROOT)
        vmp = yc_xo_node_module(xr->xr_vh, node);
    return vmp ? vmp->yvm_ns : "";
}

static int
yc_xo_doc_compare (xo_filter_data_t *dp, xo_eval_node_t a, xo_eval_node_t b)
{
    yc_valid_t *vh = XR(dp)->xr_vh;

    yc_view_order(vh);
    if (a >= vh->yv_node_count || b >= vh->yv_node_count)
        return 0;
    if (vh->yv_nodes[a].yvn_order == vh->yv_nodes[b].yvn_order)
        return 0;
    return vh->yv_nodes[a].yvn_order < vh->yv_nodes[b].yvn_order ? -1 : 1;
}

static xo_eval_ext_value_t
yc_xo_variable_value (xo_filter_data_t *dp UNUSED, const char *name UNUSED,
                      ssize_t nlen UNUSED)
{
    xo_eval_ext_value_t rv = { .xee_type = XO_EVAL_EXT_ERROR };

    return rv;
}

/* Functions of RFC 7950 section 10 */

static xo_eval_ext_value_t
yc_xf_bool (int val)
{
    xo_eval_ext_value_t rv = { .xee_type = XO_EVAL_EXT_BOOLEAN };

    rv.xee_bool = val;
    return rv;
}

static xo_eval_ext_value_t
yc_xf_fail (const char *msg)
{
    xo_eval_ext_value_t rv = { .xee_type = XO_EVAL_EXT_ERROR };

    rv.xee_str = msg;
    return rv;
}

/* The string value of an argument; "buf" holds the answer if needed */
static const char *
yc_xf_str (xo_filter_data_t *dp, const xo_eval_ext_value_t *vp, char *buf,
           size_t bsize)
{
    switch (vp->xee_type) {
    case XO_EVAL_EXT_STRING:
        return vp->xee_str ? vp->xee_str : "";

    case XO_EVAL_EXT_NUMBER:
        snprintf(buf, bsize, "%g", vp->xee_num);
        return buf;

    case XO_EVAL_EXT_BOOLEAN:
        return vp->xee_bool ? "true" : "false";

    case XO_EVAL_EXT_NODESET: {
        xo_eval_node_t node = yc_xo_ns_get(dp, vp->xee_ns, 0);

        if (node == 0)
            return "";
        snprintf(buf, bsize, "%s", yc_xo_string_value(dp, node));
        return buf;
    }

    default:
        return "";
    }
}

static xo_eval_ext_value_t
yc_xf_current (xo_filter_data_t *dp, int argc UNUSED,
               const xo_eval_ext_value_t *argv UNUSED)
{
    xo_eval_ext_value_t rv = { .xee_type = XO_EVAL_EXT_NODESET };

    rv.xee_ns = yc_xo_ns_alloc(dp);
    yc_xo_ns_append(dp, rv.xee_ns, XR(dp)->xr_ctx);
    return rv;
}

static xo_eval_ext_value_t
yc_xf_re_match (xo_filter_data_t *dp, int argc UNUSED,
                const xo_eval_ext_value_t *argv)
{
    char b1[1024], b2[1024];
    const char *subject = yc_xf_str(dp, &argv[0], b1, sizeof(b1));
    const char *pattern = yc_xf_str(dp, &argv[1], b2, sizeof(b2));
    xmlRegexpPtr re = xmlRegexpCompile((const xmlChar *) pattern);
    int rc;

    if (re == NULL)
        return yc_xf_fail("invalid regular expression");

    rc = xmlRegexpExec(re, (const xmlChar *) subject);
    xmlRegFreeRegexp(re);
    return yc_xf_bool(rc == 1);
}

/* Add the nodes of the view whose snode is "snum" and value "value" */
static void
yc_xf_find (yc_valid_t *vh, uint32_t vn, uint32_t snum, const char *value,
            xo_filter_data_t *dp, xo_eval_ns_t ns)
{
    for (uint32_t c = vh->yv_nodes[vn].yvn_child; c;
                c = vh->yv_nodes[c].yvn_next) {
        yc_vnode_t *cp = &vh->yv_nodes[c];

        if (cp->yvn_flags & YVN_PRUNED)
            continue;
        if (cp->yvn_snode == snum && cp->yvn_value
                && strcmp(cp->yvn_value, value) == 0)
            yc_xo_ns_append(dp, ns, c);
        yc_xf_find(vh, c, snum, value, dp, ns);
    }
}

/* deref(): the leaf or leaf-list a leafref value names */
static xo_eval_ext_value_t
yc_xf_deref (xo_filter_data_t *dp, int argc UNUSED,
             const xo_eval_ext_value_t *argv)
{
    yc_valid_t *vh = XR(dp)->xr_vh;
    xo_eval_ext_value_t rv = { .xee_type = XO_EVAL_EXT_NODESET };
    uint32_t count = argv[0].xee_type == XO_EVAL_EXT_NODESET
        ? yc_xo_ns_count(dp, argv[0].xee_ns) : 0;

    rv.xee_ns = yc_xo_ns_alloc(dp);
    for (uint32_t i = 0; i < count; i++) {
        xo_eval_node_t node = yc_xo_ns_get(dp, argv[0].xee_ns, i);
        yc_vnode_t *vnp = &vh->yv_nodes[node];
        yc_snode_rec_t *srp = yc_vh_snode(vh, vnp->yvn_snode);
        const uint32_t *items;

        if (srp == NULL || vnp->yvn_value == NULL
                || yc_list_count(vh->yv_db, srp->ysn_lrefs) == 0)
            continue;

        items = yc_list_items(vh->yv_db, srp->ysn_lrefs);
        yc_lref_rec_t *lrp = yc_lref_rec_addr(vh->yv_db, yc_lref_id(items[0]));

        yc_xf_find(vh, YC_VN_ROOT, yc_sn_num(lrp->ylr_target),
                   vnp->yvn_value, dp, rv.xee_ns);
    }
    return rv;
}

/* Find an identity from "module:name" (module name or prefix) */
static yc_ident_t *
yc_xf_ident (yc_valid_t *vh, const char *text)
{
    yc_db_t *dbp = vh->yv_db;
    yc_info_t *ip = yc_db_info(dbp);
    const char *colon = strchr(text, ':');
    size_t plen = colon ? (size_t) (colon - text) : 0;
    const char *name = colon ? colon + 1 : text;
    unsigned count = yc_list_count(dbp, ip->yi_idents);
    const uint32_t *items = yc_list_items(dbp, ip->yi_idents);

    for (unsigned i = 0; i < count; i++) {
        yc_ident_t *cp = yc_ident_addr(dbp, yc_ident_id(items[i]));
        const yc_vmod_t *vmp = yc_vmod_by_num(vh,
                    yc_module_id_atom_of(cp->yii_module).pfa_atom);

        if (strcmp(yc_db_name(dbp, cp->yii_name), name) != 0)
            continue;
        if (colon && (vmp == NULL
                      || !((strlen(vmp->yvm_name) == plen
                            && strncmp(vmp->yvm_name, text, plen) == 0)
                           || (strlen(vmp->yvm_prefix) == plen
                               && strncmp(vmp->yvm_prefix, text, plen) == 0))))
            continue;
        return cp;
    }
    return NULL;
}

static xo_eval_ext_value_t
yc_xf_derived (xo_filter_data_t *dp, const xo_eval_ext_value_t *argv,
               int or_self)
{
    yc_valid_t *vh = XR(dp)->xr_vh;
    yc_db_t *dbp = vh->yv_db;
    char buf[512];
    yc_ident_t *base = yc_xf_ident(vh, yc_xf_str(dp, &argv[1], buf,
                                                 sizeof(buf)));
    uint32_t count = argv[0].xee_type == XO_EVAL_EXT_NODESET
        ? yc_xo_ns_count(dp, argv[0].xee_ns) : 0;

    if (base == NULL)
        return yc_xf_bool(FALSE);

    unsigned dcount = yc_list_count(dbp, base->yii_derived);
    const uint32_t *ditems = yc_list_items(dbp, base->yii_derived);

    for (uint32_t i = 0; i < count; i++) {
        xo_eval_node_t node = yc_xo_ns_get(dp, argv[0].xee_ns, i);
        const char *value = vh->yv_nodes[node].yvn_value;
        yc_ident_t *idp = value ? yc_xf_ident(vh, value) : NULL;

        if (idp == NULL)
            continue;
        if (or_self && idp == base)
            return yc_xf_bool(TRUE);
        for (unsigned d = 0; d < dcount; d++)
            if (yc_ident_addr(dbp, yc_ident_id(ditems[d])) == idp)
                return yc_xf_bool(TRUE);
    }
    return yc_xf_bool(FALSE);
}

static xo_eval_ext_value_t
yc_xf_derived_from (xo_filter_data_t *dp, int argc UNUSED,
                    const xo_eval_ext_value_t *argv)
{
    return yc_xf_derived(dp, argv, FALSE);
}

static xo_eval_ext_value_t
yc_xf_derived_from_or_self (xo_filter_data_t *dp, int argc UNUSED,
                            const xo_eval_ext_value_t *argv)
{
    return yc_xf_derived(dp, argv, TRUE);
}

static xo_eval_ext_value_t
yc_xf_enum_value (xo_filter_data_t *dp, int argc UNUSED,
                  const xo_eval_ext_value_t *argv)
{
    yc_valid_t *vh = XR(dp)->xr_vh;
    xo_eval_ext_value_t rv = { .xee_type = XO_EVAL_EXT_NUMBER };
    xo_eval_node_t node = argv[0].xee_type == XO_EVAL_EXT_NODESET
        ? yc_xo_ns_get(dp, argv[0].xee_ns, 0) : 0;

    rv.xee_num = NAN;
    if (node) {
        yc_vnode_t *vnp = &vh->yv_nodes[node];
        yc_snode_rec_t *srp = yc_vh_snode(vh, vnp->yvn_snode);
        yc_type_t *tp = NULL;

        if (srp) {
            yc_type_id_t tid = yc_type_id_is_null(srp->ysn_eff_type)
                ? srp->ysn_type : srp->ysn_eff_type;

            tp = yc_vtype_get(vh, yc_type_id_atom_of(tid).pfa_atom);
        }
        for (unsigned i = 0; tp && vnp->yvn_value && i < tp->yt_enum_count; i++)
            if (strcmp(tp->yt_enums[i].yen_name, vnp->yvn_value) == 0)
                rv.xee_num = (double) tp->yt_enums[i].yen_value;
    }
    return rv;
}

static xo_eval_ext_value_t
yc_xf_bit_is_set (xo_filter_data_t *dp, int argc UNUSED,
                  const xo_eval_ext_value_t *argv)
{
    yc_valid_t *vh = XR(dp)->xr_vh;
    char buf[256];
    const char *bit = yc_xf_str(dp, &argv[1], buf, sizeof(buf));
    size_t blen = strlen(bit);
    xo_eval_node_t node = argv[0].xee_type == XO_EVAL_EXT_NODESET
        ? yc_xo_ns_get(dp, argv[0].xee_ns, 0) : 0;
    const char *value = node ? vh->yv_nodes[node].yvn_value : NULL;

    for ( ; value && *value; ) {
        size_t len = strcspn(value, " \t\r\n");

        if (len == blen && strncmp(value, bit, len) == 0)
            return yc_xf_bool(TRUE);
        value += len;
        value += strspn(value, " \t\r\n");
    }
    return yc_xf_bool(FALSE);
}

typedef struct yc_xfunc_s {
    const char *yxf_name;
    xo_eval_ext_fn2_t yxf_func;
    int yxf_nargs;
} yc_xfunc_t;

static const yc_xfunc_t yc_xfuncs[] = {
    { "current", yc_xf_current, 0 },
    { "re-match", yc_xf_re_match, 2 },
    { "deref", yc_xf_deref, 1 },
    { "derived-from", yc_xf_derived_from, 2 },
    { "derived-from-or-self", yc_xf_derived_from_or_self, 2 },
    { "enum-value", yc_xf_enum_value, 1 },
    { "bit-is-set", yc_xf_bit_is_set, 2 },
    { NULL, NULL, 0 }
};

/*
 * A provider function copies node-set arguments out of pin's store,
 * which yangc's nodes are not in.  Give it each node-set as the string
 * value of its first node, as XPath does for a string parameter.
 */
static xo_eval_ext_fn2_t yc_xf_target;

static xo_eval_ext_value_t
yc_xf_provider (xo_filter_data_t *dp, int argc, const xo_eval_ext_value_t *argv)
{
    xo_eval_ext_value_t *args = calloc(argc ? argc : 1, sizeof(*args));
    char **owned = calloc(argc ? argc : 1, sizeof(*owned));
    xo_eval_ext_value_t rv = { .xee_type = XO_EVAL_EXT_ERROR };

    rv.xee_str = "out of memory";
    if (args == NULL || owned == NULL) {
        free(args);
        free(owned);
        return rv;
    }

    for (int i = 0; i < argc; i++) {
        args[i] = argv[i];
        if (argv[i].xee_type != XO_EVAL_EXT_NODESET)
            continue;

        xo_eval_node_t node = yc_xo_ns_get(dp, argv[i].xee_ns, 0);

        owned[i] = strdup(node ? yc_xo_string_value(dp, node) : "");
        if (owned[i] == NULL) {
            for (int j = 0; j < i; j++)
                free(owned[j]);
            free(args);
            free(owned);
            return rv;
        }
        args[i].xee_type = XO_EVAL_EXT_STRING;
        args[i].xee_str = owned[i];
    }

    rv = yc_xf_target(dp, argc, args);

    for (int i = 0; i < argc; i++)
        free(owned[i]);
    free(args);
    free(owned);
    return rv;
}

/* Prefixed functions come from the provider libslax gave libpin */
static xo_eval_ext_fn2_t
yc_xo_find_function2 (xo_filter_data_t *dp, const char *name, int *nargsp,
                      int *min_argsp)
{
    yc_xrun_t *xr = XR(dp);
    const pin_dyn_ops_t *pdp;
    const char *colon = strchr(name, ':');
    char prefix[128];
    const char *uri;

    if (colon == NULL) {
        for (const yc_xfunc_t *fp = yc_xfuncs; fp->yxf_name; fp++)
            if (strcmp(fp->yxf_name, name) == 0) {
                *nargsp = *min_argsp = fp->yxf_nargs;
                return fp->yxf_func;
            }
        return NULL;
    }

    pdp = pin_get_dyn_ops();
    if (pdp == NULL || pdp->pdo_version < 3 || pdp->pdo_find_function2 == NULL
            || (size_t) (colon - name) >= sizeof(prefix))
        return NULL;

    memcpy(prefix, name, colon - name);
    prefix[colon - name] = '\0';
    uri = pdp->pdo_resolve_prefix ? pdp->pdo_resolve_prefix(prefix) : NULL;
    if (uri == NULL) {
        const yc_vmod_t *vmp = yc_vmod_by_name(xr->xr_vh, prefix);

        uri = vmp ? vmp->yvm_ns : NULL;
    }
    if (uri == NULL)
        return NULL;

    xo_eval_ext_fn2_t fn = pdp->pdo_find_function2(colon + 1, uri, nargsp,
                                                   min_argsp, NULL, NULL);

    if (fn == NULL)
        return NULL;
    yc_xf_target = fn;
    return yc_xf_provider;
}

static xo_filter_data_ops_t yc_xo_ops = {
    .xfdo_version = XO_FILTER_DATA_OPS_VERSION,
    .xfdo_realloc = yc_xo_realloc,
    .xfdo_free = yc_xo_free,
    .xfdo_name_eq = yc_xo_name_eq,
    .xfdo_error = yc_xo_error,
    .xfdo_find_function2 = yc_xo_find_function2,
    .xfdo_ns_alloc = yc_xo_ns_alloc,
    .xfdo_ns_free = yc_xo_ns_free,
    .xfdo_ns_append = yc_xo_ns_append,
    .xfdo_ns_count = yc_xo_ns_count,
    .xfdo_ns_get = yc_xo_ns_get,
    .xfdo_ns_copy = yc_xo_ns_copy,
    .xfdo_step = yc_xo_step,
    .xfdo_string_value = yc_xo_string_value,
    .xfdo_node_name = yc_xo_node_name,
    .xfdo_node_ns_uri = yc_xo_node_ns_uri,
    .xfdo_doc_compare = yc_xo_doc_compare,
    .xfdo_variable_value = yc_xo_variable_value,
};

/* Opening, closing and compiling */

static void
yc_xr_warn (void *data, const char *fmt, va_list vap)
{
    yc_xrun_t *xr = data;

    if (xr->xr_msg[0] == '\0')
        vsnprintf(xr->xr_msg, sizeof(xr->xr_msg), fmt, vap);
}

int
yc_xrun_open (yc_valid_t *vh)
{
    static const int none[] = { 0 };
    yc_xrun_t *xr;
    xo_filter_data_t *dp;

    if (vh->yv_xr)
        return 0;

    xr = calloc(1, sizeof(*xr));
    dp = calloc(1, sizeof(*dp));
    if (xr == NULL || dp == NULL) {
        free(xr);
        free(dp);
        return -1;
    }

    xr->xr_vh = vh;
    xr->xr_dp = dp;
    dp->xd_xr = xr;

    xr->xr_xfp = xo_filter_create_with_data(NULL, dp, &yc_xo_ops);
    if (xr->xr_xfp == NULL) {
        free(xr);
        free(dp);
        return -1;
    }

    xo_filter_set_unsupported_features(xr->xr_xfp, none);
    xo_filter_set_warn_func(xr->xr_xfp, yc_xr_warn, xr);
    xr->xr_xdp = xo_filter_xparse_data(NULL, xr->xr_xfp);

    vh->yv_xr = xr;
    return 0;
}

void
yc_xrun_close (yc_valid_t *vh)
{
    yc_xrun_t *xr = vh->yv_xr;

    if (xr == NULL)
        return;

    for (unsigned i = 0; i < xr->xr_cache_count; i++) {
        if (xr->xr_cache[i].ycc_prog)
            xo_eval_prog_destroy(xr->xr_cache[i].ycc_prog);
        free(xr->xr_cache[i].ycc_text);
        free(xr->xr_cache[i].ycc_why);
    }
    free(xr->xr_cache);

    for (unsigned i = 0; i < xr->xr_ns_count; i++)
        free(xr->xr_ns[i].yxn_nodes);
    free(xr->xr_ns);
    free(xr->xr_str);

    xo_filter_destroy_standalone(xr->xr_xfp);
    free(xr->xr_dp);
    free(xr);
    vh->yv_xr = NULL;
}

/* Find or make the program for an expression */
static yc_xcache_t *
yc_xr_program (yc_valid_t *vh, const char *canon)
{
    yc_xrun_t *xr = vh->yv_xr;
    yc_xcache_t *cp;

    for (unsigned i = 0; i < xr->xr_cache_count; i++)
        if (strcmp(xr->xr_cache[i].ycc_text, canon) == 0)
            return &xr->xr_cache[i];

    if (xr->xr_cache_count == xr->xr_cache_max) {
        unsigned nmax = xr->xr_cache_max ? xr->xr_cache_max * 2 : 32;
        yc_xcache_t *np = realloc(xr->xr_cache, nmax * sizeof(*np));

        if (np == NULL)
            return NULL;
        xr->xr_cache = np;
        xr->xr_cache_max = nmax;
    }

    cp = &xr->xr_cache[xr->xr_cache_count++];
    memset(cp, 0, sizeof(*cp));
    cp->ycc_text = strdup(canon);

    xr->xr_msg[0] = '\0';
    ssize_t root = xo_filter_parse_expr(NULL, xr->xr_xfp, canon);

    if (root >= 0)
        cp->ycc_prog = xo_eval_compile(xr->xr_xdp, root, xr->xr_dp, &yc_xo_ops);
    if (cp->ycc_prog == NULL)
        cp->ycc_why = strdup(xr->xr_msg[0] ? xr->xr_msg
                             : "expression does not compile");
    return cp;
}

/* Leave a message for the caller */
static void
yc_xr_why (yc_valid_t *vh, const char *head, const char **whyp)
{
    yc_xrun_t *xr = vh->yv_xr;

    snprintf(xr->xr_why, sizeof(xr->xr_why), "%s",
             xr->xr_msg[0] ? xr->xr_msg : head);
    if (whyp)
        *whyp = xr->xr_why;
}

int
yc_xrun_bool (yc_valid_t *vh, const char *canon, uint32_t ctx, int *resultp,
              const char **whyp)
{
    yc_xrun_t *xr;
    yc_xcache_t *cp;
    xo_eval_ctx_t ec = { ctx, 1, 1 };
    xo_eval_ext_value_t rv;
    char *str = NULL;

    if (yc_xrun_open(vh) < 0)
        return -1;
    xr = vh->yv_xr;

    cp = yc_xr_program(vh, canon);
    if (cp == NULL || cp->ycc_prog == NULL) {
        xr->xr_msg[0] = '\0';
        yc_xr_why(vh, cp && cp->ycc_why ? cp->ycc_why : "no program", whyp);
        return -1;
    }

    yc_view_order(vh);
    xr->xr_ctx = ctx;
    xr->xr_msg[0] = '\0';
    rv = xo_eval_prog_run_value(NULL, xr->xr_xfp, xr->xr_xdp, cp->ycc_prog,
                                &ec, &str);

    switch (rv.xee_type) {
    case XO_EVAL_EXT_BOOLEAN:
        *resultp = rv.xee_bool != 0;
        break;
    case XO_EVAL_EXT_NODESET:
        *resultp = yc_xo_ns_count(xr->xr_dp, rv.xee_ns) > 0;
        yc_xo_ns_free(xr->xr_dp, rv.xee_ns);
        break;
    case XO_EVAL_EXT_NUMBER:
        *resultp = rv.xee_num != 0 && !isnan(rv.xee_num);
        break;
    case XO_EVAL_EXT_STRING:
        *resultp = str != NULL && str[0] != '\0';
        break;
    default:
        free(str);
        yc_xr_why(vh, "expression failed", whyp);
        return -1;
    }

    free(str);
    return 0;
}

int
yc_xrun_nodes (yc_valid_t *vh, const char *canon, uint32_t ctx,
               uint32_t **nodesp, unsigned *countp, const char **whyp)
{
    yc_xrun_t *xr;
    yc_xcache_t *cp;
    xo_eval_ctx_t ec = { ctx, 1, 1 };
    int notns = 0, missing = 0;
    xo_eval_ns_t ns;
    yc_xns_t *nsp;

    *nodesp = NULL;
    *countp = 0;

    if (yc_xrun_open(vh) < 0)
        return -1;
    xr = vh->yv_xr;

    cp = yc_xr_program(vh, canon);
    if (cp == NULL || cp->ycc_prog == NULL) {
        xr->xr_msg[0] = '\0';
        yc_xr_why(vh, cp && cp->ycc_why ? cp->ycc_why : "no program", whyp);
        return -1;
    }

    yc_view_order(vh);
    xr->xr_ctx = ctx;
    xr->xr_msg[0] = '\0';
    ns = xo_eval_prog_run_nodes(NULL, xr->xr_xfp, xr->xr_xdp, cp->ycc_prog,
                                &ec, &notns, &missing);
    if (ns == 0) {
        if (notns || missing) {
            yc_xr_why(vh, notns ? "not a node-set" : "expression failed",
                      whyp);
            return -1;
        }
        return 0;
    }

    nsp = yc_xo_ns_addr(xr, ns);
    if (nsp && nsp->yxn_count) {
        *nodesp = malloc(nsp->yxn_count * sizeof(**nodesp));
        if (*nodesp) {
            memcpy(*nodesp, nsp->yxn_nodes, nsp->yxn_count * sizeof(**nodesp));
            *countp = nsp->yxn_count;
        }
    }
    yc_xo_ns_free(xr->xr_dp, ns);
    return 0;
}

/* Check that an expression parses, for a filter in a request */
int
yc_xrun_syntax (yc_valid_t *vh, const char *text, const char **whyp)
{
    yc_xcache_t *cp;

    if (yc_xrun_open(vh) < 0)
        return -1;

    cp = yc_xr_program(vh, text);
    if (cp && cp->ycc_prog)
        return 0;

    vh->yv_xr->xr_msg[0] = '\0';
    yc_xr_why(vh, cp && cp->ycc_why ? cp->ycc_why : "no program", whyp);
    return -1;
}
