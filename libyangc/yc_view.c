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
 * The view: a table of vnodes, one per data node the validator knows
 * about.  It holds the caller's nodes, the reference datastore, the
 * defaults and the non-presence containers, so XPath sees the tree the
 * YANG rules define.  Nodes are named by index; the caller's data is
 * never changed here.
 */

#include <stdlib.h>
#include <string.h>

#include "yc_vint.h"

/* Forget the view and start with an empty root */
void
yc_view_reset (yc_valid_t *vh)
{
    yc_vitab_free(vh);
    for (unsigned i = 1; i < vh->yv_node_count; i++)
        free(vh->yv_nodes[i].yvn_value);

    if (vh->yv_node_max < 64) {
        yc_vnode_t *np = realloc(vh->yv_nodes, 64 * sizeof(*np));

        if (np == NULL)
            return;
        vh->yv_nodes = np;
        vh->yv_node_max = 64;
    }

    memset(vh->yv_nodes, 0, 2 * sizeof(*vh->yv_nodes));
    vh->yv_node_count = 2;
    vh->yv_order_dirty = TRUE;
    vh->yv_inst_done = FALSE;
}

/* Add a node as the last child of "parent"; return its index or 0 */
uint32_t
yc_view_add (yc_valid_t *vh, uint32_t parent, uint32_t snode, yc_dnode_t dn,
             uint32_t flags)
{
    if (vh->yv_node_count == vh->yv_node_max) {
        unsigned nmax = vh->yv_node_max * 2;
        yc_vnode_t *np = realloc(vh->yv_nodes, nmax * sizeof(*np));

        if (np == NULL)
            return 0;
        vh->yv_nodes = np;
        vh->yv_node_max = nmax;
    }

    uint32_t index = vh->yv_node_count++;
    yc_vnode_t *vnp = &vh->yv_nodes[index];
    yc_vnode_t *pp = &vh->yv_nodes[parent];

    memset(vnp, 0, sizeof(*vnp));
    vnp->yvn_snode = snode;
    vnp->yvn_parent = parent;
    vnp->yvn_dnode = dn;
    vnp->yvn_flags = flags;

    vnp->yvn_prev = pp->yvn_last;
    if (pp->yvn_last)
        vh->yv_nodes[pp->yvn_last].yvn_next = index;
    else
        pp->yvn_child = index;
    pp->yvn_last = index;

    vh->yv_order_dirty = TRUE;
    return index;
}

/* Remove a node (and what is below it) from its parent */
void
yc_view_pop (yc_valid_t *vh, uint32_t index)
{
    yc_vnode_t *vnp = &vh->yv_nodes[index];
    yc_vnode_t *pp = &vh->yv_nodes[vnp->yvn_parent];

    if (vnp->yvn_prev)
        vh->yv_nodes[vnp->yvn_prev].yvn_next = vnp->yvn_next;
    else
        pp->yvn_child = vnp->yvn_next;
    if (vnp->yvn_next)
        vh->yv_nodes[vnp->yvn_next].yvn_prev = vnp->yvn_prev;
    else
        pp->yvn_last = vnp->yvn_prev;

    vnp->yvn_parent = vnp->yvn_next = vnp->yvn_prev = 0;
    vh->yv_order_dirty = TRUE;
}

void
yc_view_set_value (yc_valid_t *vh, uint32_t index, const char *value)
{
    yc_vnode_t *vnp = &vh->yv_nodes[index];

    free(vnp->yvn_value);
    vnp->yvn_value = value ? strdup(value) : NULL;
}

/*
 * Number the nodes in document order, and mark the runs of siblings
 * that share a schema node so a child step can skip a whole run.
 */
static uint32_t
yc_view_number (yc_valid_t *vh, uint32_t index, uint32_t next)
{
    uint32_t head = 0;

    vh->yv_nodes[index].yvn_order = next++;
    for (uint32_t c = vh->yv_nodes[index].yvn_child; c;
                c = vh->yv_nodes[c].yvn_next) {
        if (head && vh->yv_nodes[head].yvn_snode == vh->yv_nodes[c].yvn_snode)
            vh->yv_nodes[head].yvn_run_end = c;
        else {
            head = c;
            vh->yv_nodes[c].yvn_run_end = c;
        }
        next = yc_view_number(vh, c, next);
    }
    return next;
}

void
yc_view_order (yc_valid_t *vh)
{
    if (!vh->yv_order_dirty)
        return;
    yc_view_number(vh, YC_VN_ROOT, 1);
    vh->yv_order_dirty = FALSE;
}

uint32_t
yc_view_child_by_snode (yc_valid_t *vh, uint32_t parent, uint32_t snode)
{
    for (uint32_t c = vh->yv_nodes[parent].yvn_child; c;
                c = vh->yv_nodes[c].yvn_next)
        if (vh->yv_nodes[c].yvn_snode == snode)
            return c;
    return 0;
}

/* The module of a schema node */
static const yc_vmod_t *
yc_vv_module (yc_valid_t *vh, const yc_snode_rec_t *srp)
{
    return yc_vmod_by_num(vh, yc_module_id_atom_of(srp->ysn_module).pfa_atom);
}

/* An output buffer that grows */
typedef struct yc_vbuf_s {
    char *yvb_buf;
    size_t yvb_len;
    size_t yvb_max;
} yc_vbuf_t;

static void
yc_vb_add (yc_vbuf_t *bp, const char *text)
{
    size_t len = strlen(text);

    if (bp->yvb_len + len + 1 > bp->yvb_max) {
        size_t nmax = (bp->yvb_len + len + 1) * 2;
        char *np = realloc(bp->yvb_buf, nmax);

        if (np == NULL)
            return;
        bp->yvb_buf = np;
        bp->yvb_max = nmax;
    }
    memcpy(bp->yvb_buf + bp->yvb_len, text, len + 1);
    bp->yvb_len += len;
}

/* Add the name of a step, with its prefix if "pfx" says so */
static void
yc_vv_step (yc_valid_t *vh, yc_vbuf_t *bp, const yc_vmod_t *vmp,
            const char *name, int nc, char **nsp)
{
    yc_vb_add(bp, "/");
    if (vmp) {
        const char *pfx = nc && vmp->yvm_prefix ? vmp->yvm_prefix
                                                : vmp->yvm_name;

        yc_vb_add(bp, pfx);
        yc_vb_add(bp, ":");

        if (nc && nsp) {
            char decl[512];

            snprintf(decl, sizeof(decl), "xmlns:%s=\"%s\"", pfx, vmp->yvm_ns);
            if (*nsp == NULL || strstr(*nsp, decl) == NULL) {
                size_t olen = *nsp ? strlen(*nsp) : 0;
                char *np = realloc(*nsp, olen + strlen(decl) + 2);

                if (np) {
                    snprintf(np + olen, strlen(decl) + 2, "%s%s",
                             olen ? " " : "", decl);
                    *nsp = np;
                }
            }
        }
    }
    yc_vb_add(bp, name);
    (void) vh;
}

/* Add a predicate "[name='value']" */
static void
yc_vv_pred (yc_vbuf_t *bp, const char *name, const char *value)
{
    const char *q = strchr(value, '\'') ? "\"" : "'";

    yc_vb_add(bp, "[");
    yc_vb_add(bp, name);
    yc_vb_add(bp, "=");
    yc_vb_add(bp, q);
    yc_vb_add(bp, value);
    yc_vb_add(bp, q);
    yc_vb_add(bp, "]");
}

/*
 * Build the path of a view node, plus an optional extra step that is
 * not in the view.  With "nc", every step carries the module's prefix
 * and *nsp gets the declarations they need; otherwise a step has a
 * module name only where the module changes.
 */
char *
yc_view_path (yc_valid_t *vh, uint32_t vindex, const char *extra_name,
              const char *extra_ns, int nc, char **nsp)
{
    yc_db_t *dbp = vh->yv_db;
    uint32_t chain[256];
    unsigned depth = 0;
    yc_vbuf_t buf = { 0 };
    const yc_vmod_t *last = NULL;

    if (nsp)
        *nsp = NULL;

    for (uint32_t v = vindex; v > YC_VN_ROOT && depth < 256;
                v = vh->yv_nodes[v].yvn_parent)
        chain[depth++] = v;

    yc_vb_add(&buf, "");

    while (depth) {
        uint32_t v = chain[--depth];
        yc_vnode_t *vnp = &vh->yv_nodes[v];
        yc_snode_rec_t *srp = yc_vh_snode(vh, vnp->yvn_snode);
        const yc_vmod_t *vmp;
        const char *name;

        if (srp == NULL)
            continue;

        /* An rpc's input and output are written as the rpc */
        if (srp->ysn_kind == YC_SN_INPUT || srp->ysn_kind == YC_SN_OUTPUT)
            srp = yc_vh_snode(vh, yc_sn_num(srp->ysn_parent));
        if (srp == NULL)
            continue;

        vmp = yc_vv_module(vh, srp);
        name = yc_db_name(dbp, srp->ysn_name);
        yc_vv_step(vh, &buf, (nc || vmp != last) ? vmp : NULL, name, nc, nsp);
        last = vmp;

        if (srp->ysn_kind == YC_SN_LIST) {
            unsigned kcount = yc_list_count(dbp, srp->ysn_keys);
            const uint32_t *kitems = yc_list_items(dbp, srp->ysn_keys);

            for (unsigned k = 0; k < kcount; k++) {
                uint32_t kv = yc_view_child_by_snode(vh, v, kitems[k]);
                yc_snode_rec_t *krp = yc_vh_snode(vh, kitems[k]);

                if (kv && vh->yv_nodes[kv].yvn_value)
                    yc_vv_pred(&buf, yc_db_name(dbp, krp->ysn_name),
                               vh->yv_nodes[kv].yvn_value);
            }
        } else if (srp->ysn_kind == YC_SN_LEAF_LIST && vnp->yvn_value) {
            yc_vv_pred(&buf, ".", vnp->yvn_value);
        }
    }

    if (extra_name) {
        const yc_vmod_t *vmp = extra_ns ? yc_vmod_by_ns(vh, extra_ns) : NULL;

        yc_vv_step(vh, &buf, (nc || vmp != last) ? vmp : NULL, extra_name,
                   nc, nsp);
    }

    return buf.yvb_buf ? buf.yvb_buf : strdup("");
}

/*
 * Return TRUE if the whens of a schema node allow it.  A when's context
 * depends on where it was written: on the node itself, or on the
 * schema node it was inherited from (uses, augment) or the root.
 */
int
yc_view_whens (yc_valid_t *vh, uint32_t snum, uint32_t vindex, uint32_t self)
{
    yc_db_t *dbp = vh->yv_db;
    yc_snode_rec_t *srp = yc_vh_snode(vh, snum);
    unsigned count = srp ? yc_list_count(dbp, srp->ysn_whens) : 0;
    const uint32_t *items = srp ? yc_list_items(dbp, srp->ysn_whens) : NULL;

    for (unsigned i = 0; i < count; i++) {
        yc_expr_t *xp = yc_expr_addr(dbp, yc_expr_id(items[i]));
        const char *canon = yc_db_text(dbp, xp->yx_canon);
        uint32_t ctx = self;
        int res = TRUE;
        const char *why;

        if (xp->yx_bad || canon == NULL)
            continue;

        if (xp->yx_ctx != YC_WC_SELF) {
            uint32_t want = yc_snode_id_is_null(xp->yx_ctx_node) ? 0
                                : yc_sn_num(xp->yx_ctx_node);

            ctx = YC_VN_ROOT;
            for (uint32_t v = vindex; want && v > YC_VN_ROOT;
                        v = vh->yv_nodes[v].yvn_parent)
                if (vh->yv_nodes[v].yvn_snode == want) {
                    ctx = v;
                    break;
                }
        }

        if (yc_xrun_bool(vh, canon, ctx, &res, &why) < 0)
            return TRUE;		/* Cannot tell; the node stays */
        if (!res)
            return FALSE;
    }

    return TRUE;
}

int
yc_view_when_ok (yc_valid_t *vh, uint32_t vindex)
{
    return yc_view_whens(vh, vh->yv_nodes[vindex].yvn_snode, vindex, vindex);
}

/* The rest of this file instantiates defaults and non-presence containers */

static void yc_vi_schema (yc_valid_t *vh, uint32_t vindex, uint32_t sparent);

/* True if a schema node is not part of the data being validated */
int
yc_view_skip (yc_valid_t *vh, const yc_snode_rec_t *srp)
{
    if (srp->ysn_flags & YSNF_DISABLED)
        return TRUE;
    if (vh->yv_walk.yvw_class == YC_VC_CONFIG
            && !(srp->ysn_flags & YSNF_CONFIG))
        return TRUE;
    return FALSE;
}

/* True if a vnode child of "vindex" sits inside the case "casenum" */
int
yc_view_case_active (yc_valid_t *vh, uint32_t vindex, uint32_t casenum)
{
    for (uint32_t c = vh->yv_nodes[vindex].yvn_child; c;
                c = vh->yv_nodes[c].yvn_next) {
        yc_snode_rec_t *srp = yc_vh_snode(vh, vh->yv_nodes[c].yvn_snode);

        while (srp && !yc_snode_id_is_null(srp->ysn_parent)) {
            uint32_t pnum = yc_sn_num(srp->ysn_parent);

            srp = yc_vh_snode(vh, pnum);
            if (srp == NULL || (srp->ysn_kind != YC_SN_CASE
                                && srp->ysn_kind != YC_SN_CHOICE))
                break;
            if (pnum == casenum)
                return TRUE;
        }
    }
    return FALSE;
}

/* Fill in the active case of a choice */
static void
yc_vi_choice (yc_valid_t *vh, uint32_t vindex, yc_snode_rec_t *chp)
{
    yc_db_t *dbp = vh->yv_db;
    const char *dname = yc_db_name(dbp, chp->ysn_default_case);
    uint32_t dcase = 0;

    for (yc_snode_id_t id = chp->ysn_child; !yc_snode_id_is_null(id); ) {
        yc_snode_rec_t *crp = yc_snode_rec_addr(dbp, id);
        uint32_t num = yc_sn_num(id);

        id = crp->ysn_next;
        if (crp->ysn_kind != YC_SN_CASE || (crp->ysn_flags & YSNF_DISABLED))
            continue;

        if (yc_view_case_active(vh, vindex, num)) {
            yc_vi_schema(vh, vindex, num);
            return;
        }
        if (dname && strcmp(yc_db_name(dbp, crp->ysn_name), dname) == 0)
            dcase = num;
    }

    /* A default case whose when is false contributes nothing */
    if (dcase) {
        yc_snode_rec_t *drp = yc_vh_snode(vh, dcase);

        if (drp && (drp->ysn_flags & YSNF_HAS_WHEN)
                && !yc_view_whens(vh, dcase, vindex, vindex))
            return;
        yc_vi_schema(vh, vindex, dcase);
    }
}

/* Add a default leaf; true when kept */
static void
yc_vi_default (yc_valid_t *vh, uint32_t vindex, uint32_t snum,
               yc_snode_rec_t *srp)
{
    yc_db_t *dbp = vh->yv_db;
    unsigned count = yc_list_count(dbp, srp->ysn_defaults);
    const uint32_t *items = yc_list_items(dbp, srp->ysn_defaults);

    if (count == 0 || (srp->ysn_flags & YSNF_MANDATORY))
        return;
    if (yc_view_child_by_snode(vh, vindex, snum))
        return;

    for (unsigned i = 0; i < count; i++) {
        uint32_t nv = yc_view_add(vh, vindex, snum, NULL,
                                  YVN_DEFAULT
                                  | (srp->ysn_kind == YC_SN_LEAF_LIST
                                     ? YVN_ENTRY : 0));

        if (nv == 0)
            return;
        yc_view_set_value(vh, nv,
                          yc_db_text(dbp, pa_arb_atom(items[i])));
        if ((srp->ysn_flags & YSNF_HAS_WHEN) && !yc_view_when_ok(vh, nv))
            yc_view_pop(vh, nv);
    }
}

/* Add what is missing below "vindex" for the children of "sparent" */
static void
yc_vi_schema (yc_valid_t *vh, uint32_t vindex, uint32_t sparent)
{
    yc_db_t *dbp = vh->yv_db;
    yc_snode_rec_t *pp = yc_vh_snode(vh, sparent);
    yc_snode_id_t id = pp ? pp->ysn_child : yc_snode_id_null_atom();

    while (!yc_snode_id_is_null(id)) {
        yc_snode_rec_t *srp = yc_snode_rec_addr(dbp, id);
        uint32_t snum = yc_sn_num(id);

        id = srp->ysn_next;
        if (yc_view_skip(vh, srp))
            continue;

        switch (srp->ysn_kind) {
        case YC_SN_CHOICE:
            /* The context of a when on a choice is its parent data node */
            if ((srp->ysn_flags & YSNF_HAS_WHEN)
                    && !yc_view_whens(vh, snum, vindex, vindex))
                break;
            yc_vi_choice(vh, vindex, srp);
            break;

        case YC_SN_CONTAINER: {
            uint32_t cv = yc_view_child_by_snode(vh, vindex, snum);

            if (cv == 0 && (srp->ysn_flags & YSNF_NP_CONTAINER)) {
                cv = yc_view_add(vh, vindex, snum, NULL,
                                 YVN_NP | YVN_DEFAULT);
                if (cv && (srp->ysn_flags & YSNF_HAS_WHEN)
                        && !yc_view_when_ok(vh, cv)) {
                    yc_view_pop(vh, cv);
                    cv = 0;
                }
            }
            if (cv)
                yc_vi_schema(vh, cv, snum);
            break;
        }

        case YC_SN_LIST:
            for (uint32_t c = vh->yv_nodes[vindex].yvn_child; c;
                        c = vh->yv_nodes[c].yvn_next)
                if (vh->yv_nodes[c].yvn_snode == snum
                        && !(vh->yv_nodes[c].yvn_flags & YVN_PRUNED))
                    yc_vi_schema(vh, c, snum);
            break;

        case YC_SN_LEAF:
        case YC_SN_LEAF_LIST:
            yc_vi_default(vh, vindex, snum, srp);
            break;

        default:
            break;
        }
    }
}

/*
 * Add the defaults and non-presence containers below every node of
 * the view that is a container, list entry or the root.  The schema
 * for the root is the data root, or what "root_schema" says.
 */
int
yc_view_instantiate (yc_valid_t *vh)
{
    uint32_t top = vh->yv_sroot;

    if (vh->yv_inst_done)
        return 0;
    vh->yv_inst_done = TRUE;

    if (YC_VC_IS_TREE(vh->yv_walk.yvw_class))
        yc_vi_schema(vh, YC_VN_ROOT, top);

    /* Operations and notifications hold their own schema */
    for (uint32_t c = vh->yv_nodes[YC_VN_ROOT].yvn_child; c;
                c = vh->yv_nodes[c].yvn_next) {
        yc_snode_rec_t *srp = yc_vh_snode(vh, vh->yv_nodes[c].yvn_snode);

        if (srp && (srp->ysn_kind == YC_SN_INPUT
                    || srp->ysn_kind == YC_SN_OUTPUT
                    || srp->ysn_kind == YC_SN_NOTIFICATION))
            yc_vi_schema(vh, c, vh->yv_nodes[c].yvn_snode);
    }

    return 0;
}

/* True if "vindex" or something below it would add a node to the data */
static int
yc_vm_needed (yc_valid_t *vh, uint32_t vindex)
{
    yc_vnode_t *vnp = &vh->yv_nodes[vindex];

    if (vnp->yvn_dnode == NULL && !(vnp->yvn_flags & YVN_NP)
            && (vnp->yvn_flags & YVN_DEFAULT))
        return TRUE;

    for (uint32_t c = vnp->yvn_child; c; c = vh->yv_nodes[c].yvn_next)
        if (!(vh->yv_nodes[c].yvn_flags & (YVN_REF | YVN_PRUNED))
                && yc_vm_needed(vh, c))
            return TRUE;
    return FALSE;
}

static void
yc_vm_add (yc_valid_t *vh, uint32_t vindex, yc_dnode_t parent)
{
    yc_db_t *dbp = vh->yv_db;

    for (uint32_t c = vh->yv_nodes[vindex].yvn_child; c;
                c = vh->yv_nodes[c].yvn_next) {
        yc_vnode_t *cp = &vh->yv_nodes[c];
        yc_dnode_t dn = cp->yvn_dnode;

        if (cp->yvn_flags & (YVN_REF | YVN_PRUNED))
            continue;

        if (dn == NULL) {
            if (!(cp->yvn_flags & YVN_DEFAULT) || !yc_vm_needed(vh, c))
                continue;

            yc_snode_rec_t *srp = yc_vh_snode(vh, cp->yvn_snode);
            const yc_vmod_t *vmp = yc_vv_module(vh, srp);

            dn = vh->yv_ops->ydo_add_child(vh->yv_octx, parent,
                                           vmp ? vmp->yvm_ns : NULL,
                                           yc_db_name(dbp, srp->ysn_name),
                                           cp->yvn_value);
            if (dn == NULL)
                continue;
            cp->yvn_dnode = dn;
        }
        yc_vm_add(vh, c, dn);
    }
}

/* Add the defaults found to the caller's data, under "top" */
int
yc_view_materialize (yc_valid_t *vh, yc_dnode_t top)
{
    if (vh->yv_ops->ydo_add_child == NULL)
        return -1;
    yc_vm_add(vh, YC_VN_ROOT, top);
    return 0;
}
