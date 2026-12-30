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
 * Schema build: walks the body of each implemented module and
 * creates a schema node for each data definition, rpc, action and
 * notification.  A uses statement copies its grouping in place, with
 * its refines and augments applied to the copy.  Afterwards the
 * config flags are settled and the data sibling names are checked.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include "slaxconfig.h"
#include "yc_int.h"
#include "yc_defs.h"
#include "yc_type.h"
#include "yc_build.h"

/* The roots, indexed by the kind minus YC_SN_ROOT_DATA */
#define YC_ROOT_COUNT	3	/* Roots of data, rpcs and notifications */
#define YC_ROOT_ALL	5	/* ... and yang-data and structure */

struct yc_build_s {
    yc_modset_t *ybd_msp;
    yc_db_t *ybd_db;
    yc_defset_t *ybd_defs;
    yc_snode_t *ybd_roots[YC_ROOT_ALL];
    yc_annot_t *ybd_annots;
    unsigned ybd_annot_count;
    unsigned ybd_annot_max;
    yc_snode_t **ybd_all;	/* Every node, in creation order */
    unsigned ybd_count;
    unsigned ybd_max;
    yc_def_t **ybd_stack;	/* Groupings being expanded */
    unsigned ybd_depth;
    unsigned ybd_depth_max;
};

/*
 * The state of one walk over statements.  "module" owns the
 * namespace of the nodes made; "file" holds the statements being
 * read (a grouping's file while it is expanded).  Problems about the
 * nodes made are reported at the "loc" statement, the outermost uses
 * in the module body, so a grouping used twice is reported at both
 * places.
 */
typedef struct yc_bctx_s {
    yc_build_t *ybc_bp;
    yc_modinfo_t *ybc_module;
    yc_modinfo_t *ybc_file;
    yc_modinfo_t *ybc_loc_file;
    yc_stmt_id_t ybc_loc;
    yc_stmt_id_t ybc_use;
    int ybc_quiet;		/* Do not report path problems */
} yc_bctx_t;

static const char *yc_sn_names[YC_SN_MAX] = {
    "none", "container", "leaf", "leaf-list", "list", "choice", "case",
    "anydata", "anyxml", "rpc", "action", "input", "output",
    "notification", "data root", "rpc root", "notification root",
    "yang-data root", "structure root",
};

const char *
yc_sn_name (yc_sn_t kind)
{
    return kind < YC_SN_MAX ? yc_sn_names[kind] : "unknown";
}

static yc_build_t *
yc_build_of (yc_modset_t *msp)
{
    return msp->yms_build;
}

/*
 * Report a problem at a statement.  The same grouping is expanded at
 * every use, so a problem inside it comes up repeatedly; each
 * message is kept once per place.
 */
static void
yc_build_diag (yc_modinfo_t *file, yc_diag_level_t level, yc_db_t *dbp,
               yc_stmt_id_t id, const char *fmt, ...)
{
    va_list vap;
    char *msg = NULL;
    unsigned line = 0, col = 0, i;

    va_start(vap, fmt);
    if (vasprintf(&msg, fmt, vap) < 0)
        msg = NULL;
    va_end(vap);
    if (msg == NULL)
        return;

    if (!yc_stmt_id_is_null(id)) {
        yc_stmt_t *ysp = yc_stmt_addr(dbp, id);

        line = ysp->ys_loc.nsl_line;
        col = ysp->ys_loc.nsl_col;
    }

    for (i = 0; i < file->ymi_diag.ydg_count; i++) {
        yc_diag_item_t *itemp = &file->ymi_diag.ydg_items[i];

        if (itemp->ydi_line == line && itemp->ydi_col == col
                && strcmp(itemp->ydi_msg, msg) == 0) {
            free(msg);
            return;
        }
    }

    yc_load_diag(file, level, dbp, id, "%s", msg);
    free(msg);
}

static yc_stmt_t *
yc_build_stmt (yc_build_t *bp, yc_stmt_id_t id)
{
    return yc_stmt_addr(bp->ybd_db, id);
}

static const char *
yc_build_arg (yc_build_t *bp, yc_stmt_id_t id)
{
    return yc_stmt_arg(bp->ybd_db, yc_stmt_addr(bp->ybd_db, id));
}

static const char *
yc_build_dup_arg (yc_build_t *bp, yc_stmt_id_t id, char **dupp)
{
    const char *arg = yc_build_arg(bp, id);

    free(*dupp);
    *dupp = arg ? strdup(arg) : NULL;
    return arg;
}

/*
 * Nodes
 */
static yc_snode_t *
yc_snode_alloc (yc_build_t *bp, yc_sn_t kind, const char *name)
{
    yc_snode_t *snp = calloc(1, sizeof(*snp));

    if (snp == NULL)
        return NULL;

    if (yc_array_grow((void **) &bp->ybd_all, &bp->ybd_max, bp->ybd_count,
                      sizeof(*bp->ybd_all)) < 0) {
        free(snp);
        return NULL;
    }

    snp->ysn_kind = kind;
    snp->ysn_name = strdup(name);
    snp->ysn_seq = bp->ybd_count;
    bp->ybd_all[bp->ybd_count++] = snp;
    return snp;
}

static void
yc_snode_free (yc_snode_t *snp)
{
    unsigned i;

    for (i = 0; i < snp->ysn_defaults.ysl_count; i++)
        free(snp->ysn_defaults.ysl_items[i]);
    free(snp->ysn_defaults.ysl_items);
    free(snp->ysn_default_case);
    free(snp->ysn_units);
    free(snp->ysn_key);
    free(snp->ysn_uniques);
    yc_finish_snode_free(snp);	/* Reads ysn_musts and ysn_whens */
    free(snp->ysn_musts);
    free(snp->ysn_whens);
    free(snp->ysn_iffs);
    free(snp->ysn_name);
    free(snp);
}

/* Make a node and append it to its parent */
static yc_snode_t *
yc_build_new (yc_bctx_t *cp, yc_snode_t *parent, yc_sn_t kind,
              yc_stmt_id_t id, const char *name)
{
    yc_snode_t *snp = yc_snode_alloc(cp->ybc_bp, kind, name);

    if (snp == NULL)
        return NULL;

    snp->ysn_module = cp->ybc_module;
    snp->ysn_file = cp->ybc_file;
    snp->ysn_stmt = id;
    snp->ysn_use = cp->ybc_use;
    snp->ysn_status = parent->ysn_status;

    if (cp->ybc_loc_file) {
        snp->ysn_loc_file = cp->ybc_loc_file;
        snp->ysn_loc = cp->ybc_loc;
    } else if (!yc_stmt_id_is_null(id)) {
        snp->ysn_loc_file = cp->ybc_file;
        snp->ysn_loc = id;
    } else {
        snp->ysn_loc_file = parent->ysn_loc_file;
        snp->ysn_loc = parent->ysn_loc;
    }

    snp->ysn_parent = parent;
    if (parent->ysn_kind == YC_SN_CHOICE || parent->ysn_kind == YC_SN_CASE)
        snp->ysn_dparent = parent->ysn_dparent;
    else if (parent->ysn_kind < YC_SN_ROOT_DATA)
        snp->ysn_dparent = parent;

    if (parent->ysn_last)
        parent->ysn_last->ysn_next = snp;
    else
        parent->ysn_child = snp;
    parent->ysn_last = snp;

    return snp;
}

static int
yc_build_expr_add (yc_sexpr_t **arrp, unsigned *countp, unsigned *maxp,
                   yc_stmt_id_t id, yc_modinfo_t *file, int ctx)
{
    if (yc_array_grow((void **) arrp, maxp, *countp, sizeof(**arrp)) < 0)
        return -1;

    (*arrp)[*countp].yse_stmt = id;
    (*arrp)[*countp].yse_file = file;
    (*arrp)[*countp].yse_ctx = ctx;
    *countp += 1;
    return 0;
}

static void
yc_build_when_add (yc_snode_t *snp, yc_stmt_id_t id, yc_modinfo_t *file,
                   int ctx)
{
    if (yc_build_expr_add(&snp->ysn_whens, &snp->ysn_when_count,
                          &snp->ysn_when_max, id, file, ctx) == 0)
        snp->ysn_flags |= YSNF_HAS_WHEN;
}

void
yc_build_must_add (yc_snode_t *snp, yc_stmt_id_t id, yc_modinfo_t *file)
{
    if (yc_build_expr_add(&snp->ysn_musts, &snp->ysn_must_count,
                          &snp->ysn_must_max, id, file, 0) == 0)
        snp->ysn_flags |= YSNF_HAS_MUST;
}

/*
 * Note that a statement holds if-features for a node, and mark the
 * node disabled if one of them does not hold.
 */
static void
yc_build_iff_add (yc_build_t *bp, yc_snode_t *snp, yc_stmt_id_t id,
                  yc_modinfo_t *file)
{
    if (yc_stmt_id_is_null(yc_load_child(bp->ybd_db, id, YC_KW_IF_FEATURE)))
        return;

    if (yc_build_expr_add(&snp->ysn_iffs, &snp->ysn_iff_count,
                          &snp->ysn_iff_max, id, file, 0) < 0)
        return;

    if (!yc_defs_stmt_enabled(bp->ybd_defs, id))
        snp->ysn_flags |= YSNF_DISABLED;
}

/*
 * Statement properties
 */
static void
yc_build_set_flag (yc_snode_t *snp, yc_snode_flags_t flag, const char *arg)
{
    if (arg && strcmp(arg, "true") == 0)
        snp->ysn_flags |= flag;
    else
        snp->ysn_flags &= ~flag;
}

static void
yc_build_set_config (yc_bctx_t *cp, yc_snode_t *snp, yc_stmt_id_t cid)
{
    const char *arg = yc_build_arg(cp->ybc_bp, cid);

    if (arg == NULL)
        return;

    snp->ysn_cfg = strcmp(arg, "true") == 0 ? YC_CFG_TRUE : YC_CFG_FALSE;
    snp->ysn_cfg_stmt = cid;
    snp->ysn_cfg_file = cp->ybc_file;
}

static void
yc_build_set_limit (yc_build_t *bp, yc_snode_t *snp, yc_stmt_id_t cid,
                    int is_max)
{
    const char *arg = yc_build_arg(bp, cid);
    uint32_t value;

    if (arg == NULL)
        return;

    value = strcmp(arg, "unbounded") == 0 ? 0 : strtoul(arg, NULL, 10);
    if (is_max)
        snp->ysn_max = value;
    else
        snp->ysn_min = value;
}

void
yc_build_default_add (yc_snode_t *snp, const char *arg)
{
    if (arg)
        yc_strlist_add(&snp->ysn_defaults, arg);
}

void
yc_build_default_clear (yc_snode_t *snp)
{
    unsigned i;

    for (i = 0; i < snp->ysn_defaults.ysl_count; i++)
        free(snp->ysn_defaults.ysl_items[i]);
    snp->ysn_defaults.ysl_count = 0;
}

void
yc_build_unique_add (yc_snode_t *snp, yc_stmt_id_t cid)
{
    if (yc_array_grow((void **) &snp->ysn_uniques, &snp->ysn_unique_max,
                      snp->ysn_unique_count, sizeof(*snp->ysn_uniques)) < 0)
        return;
    snp->ysn_uniques[snp->ysn_unique_count++] = cid;
}

/* Read the substatements that describe a node */
static void
yc_build_props (yc_bctx_t *cp, yc_snode_t *snp, yc_stmt_id_t id)
{
    yc_build_t *bp = cp->ybc_bp;
    yc_db_t *dbp = bp->ybd_db;
    yc_stmt_id_t cid;
    int wctx = (snp->ysn_kind == YC_SN_CHOICE
                || snp->ysn_kind == YC_SN_CASE)
        ? YC_WC_DPARENT : YC_WC_SELF;

    for (cid = yc_stmt_addr(dbp, id)->ys_child; !yc_stmt_id_is_null(cid);
            cid = yc_stmt_addr(dbp, cid)->ys_next) {
        const char *arg = yc_build_arg(bp, cid);

        switch (yc_build_stmt(bp, cid)->ys_kw) {
        case YC_KW_CONFIG:
            yc_build_set_config(cp, snp, cid);
            break;

        case YC_KW_STATUS:
            if (arg && strcmp(arg, "deprecated") == 0)
                snp->ysn_status = YC_STATUS_DEPRECATED;
            else if (arg && strcmp(arg, "obsolete") == 0)
                snp->ysn_status = YC_STATUS_OBSOLETE;
            else
                snp->ysn_status = YC_STATUS_CURRENT;
            break;

        case YC_KW_MANDATORY:
            yc_build_set_flag(snp, YSNF_MANDATORY, arg);
            break;

        case YC_KW_PRESENCE:
            snp->ysn_flags |= YSNF_PRESENCE;
            break;

        case YC_KW_ORDERED_BY:
            if (arg && strcmp(arg, "user") == 0)
                snp->ysn_flags |= YSNF_USER_ORDER;
            break;

        case YC_KW_MIN_ELEMENTS:
            yc_build_set_limit(bp, snp, cid, 0);
            break;

        case YC_KW_MAX_ELEMENTS:
            yc_build_set_limit(bp, snp, cid, 1);
            break;

        case YC_KW_DEFAULT:
            if (snp->ysn_kind == YC_SN_CHOICE)
                (void) yc_build_dup_arg(bp, cid, &snp->ysn_default_case);
            else
                yc_build_default_add(snp, arg);
            break;

        case YC_KW_UNITS:
            (void) yc_build_dup_arg(bp, cid, &snp->ysn_units);
            break;

        case YC_KW_KEY:
            (void) yc_build_dup_arg(bp, cid, &snp->ysn_key);
            break;

        case YC_KW_UNIQUE:
            yc_build_unique_add(snp, cid);
            break;

        case YC_KW_MUST:
            yc_build_must_add(snp, cid, cp->ybc_file);
            break;

        case YC_KW_WHEN:
            yc_build_when_add(snp, cid, cp->ybc_file, wctx);
            break;

        case YC_KW_TYPE:
            snp->ysn_type_stmt = cid;
            snp->ysn_type = yc_types_find(bp->ybd_msp, cid);
            break;

        default:
            break;
        }
    }

    yc_build_iff_add(bp, snp, id, cp->ybc_file);

    if (snp->ysn_kind == YC_SN_CONTAINER) {
        if (!(snp->ysn_flags & YSNF_PRESENCE))
            snp->ysn_flags |= YSNF_NP_CONTAINER;
    }
}

/*
 * Building from statements
 */
static void
yc_build_stmts (yc_bctx_t *cp, yc_snode_t *parent, yc_stmt_id_t id);

/* Return the node that holds a new node of this kind */
static yc_snode_t *
yc_build_holder (yc_build_t *bp, yc_snode_t *parent, yc_sn_t kind)
{
    if (parent->ysn_kind == YC_SN_ROOT_DATA) {
        if (kind == YC_SN_RPC)
            return bp->ybd_roots[YC_SN_ROOT_RPC - YC_SN_ROOT_DATA];
        if (kind == YC_SN_NOTIFICATION)
            return bp->ybd_roots[YC_SN_ROOT_NOTIF - YC_SN_ROOT_DATA];
    }

    return parent;
}

/* Make the input or output node of an rpc or action */
static void
yc_build_io (yc_bctx_t *cp, yc_snode_t *snp, yc_stmt_id_t id, yc_kw_t kw)
{
    yc_build_t *bp = cp->ybc_bp;
    yc_sn_t kind = kw == YC_KW_INPUT ? YC_SN_INPUT : YC_SN_OUTPUT;
    const char *name = kw == YC_KW_INPUT ? "input" : "output";
    yc_stmt_id_t cid = yc_load_child(bp->ybd_db, id, kw);
    yc_snode_t *iop = yc_build_new(cp, snp, kind, cid, name);

    if (iop == NULL)
        return;

    if (yc_stmt_id_is_null(cid)) {
        iop->ysn_flags |= YSNF_IMPLICIT;
        return;
    }

    yc_build_props(cp, iop, cid);
    yc_build_stmts(cp, iop, yc_build_stmt(bp, cid)->ys_child);
}

/* Build one data definition, rpc, action or notification */
static yc_snode_t *
yc_build_data (yc_bctx_t *cp, yc_snode_t *parent, yc_stmt_id_t id,
               yc_sn_t kind)
{
    yc_build_t *bp = cp->ybc_bp;
    const char *name = yc_build_arg(bp, id);
    yc_snode_t *snp;

    if (name == NULL)
        return NULL;

    parent = yc_build_holder(bp, parent, kind);

    /* A data definition directly under a choice gets a case of its name */
    if (parent->ysn_kind == YC_SN_CHOICE && kind != YC_SN_CASE) {
        parent = yc_build_new(cp, parent, YC_SN_CASE, id, name);
        if (parent == NULL)
            return NULL;
        parent->ysn_flags |= YSNF_IMPLICIT;
    }

    snp = yc_build_new(cp, parent, kind, id, name);
    if (snp == NULL)
        return NULL;

    yc_build_props(cp, snp, id);

    if (kind == YC_SN_RPC || kind == YC_SN_ACTION) {
        yc_build_io(cp, snp, id, YC_KW_INPUT);
        yc_build_io(cp, snp, id, YC_KW_OUTPUT);
    } else if (kind != YC_SN_LEAF && kind != YC_SN_LEAF_LIST
               && kind != YC_SN_ANYDATA && kind != YC_SN_ANYXML)
        yc_build_stmts(cp, snp, yc_build_stmt(bp, id)->ys_child);

    return snp;
}

/*
 * Descendant schema node ids (refine, and augment inside uses).  A
 * step matches by name and, if prefixed, by module.  Nodes made from
 * a grouping belong to the using module, so a step also matches the
 * module that defined the node; an unprefixed step falls back to
 * any node of that name.
 */
static yc_snode_t *
yc_build_step (yc_snode_t *first, yc_modinfo_t *target, int strict,
               const char *name)
{
    yc_snode_t *snp, *other = NULL;

    for (snp = first; snp; snp = snp->ysn_next) {
        if (strcmp(snp->ysn_name, name) != 0)
            continue;
        if (snp->ysn_module == target
                || (snp->ysn_file && yc_defs_family(snp->ysn_file) == target))
            return snp;
        if (other == NULL)
            other = snp;
    }

    return strict ? NULL : other;
}

/*
 * Find the node a path names, starting among the siblings from
 * "first".  Problems are reported at "from" (a statement of "file").
 */
static yc_snode_t *
yc_build_path (yc_bctx_t *cp, yc_snode_t *first, const char *path,
               yc_modinfo_t *file, yc_stmt_id_t from, const char *what)
{
    yc_db_t *dbp = cp->ybc_bp->ybd_db;
    char *copy = strdup(path);
    char *cur = copy, *next;
    yc_snode_t *snp = NULL;

    if (copy == NULL)
        return NULL;

    while (cur) {
        char *colon, *name = cur;
        yc_modinfo_t *target = yc_defs_family(file);
        int strict = 0;

        next = strchr(cur, '/');
        if (next)
            *next++ = '\0';

        colon = strchr(name, ':');
        if (colon) {
            yc_modinfo_t *mip;

            *colon = '\0';
            mip = yc_load_prefix_mod(file, name);
            if (mip == NULL) {
                if (!cp->ybc_quiet)
                    yc_build_diag(file, YC_DIAG_ERROR, dbp, from,
                              "unknown prefix '%s' in %s '%s'", name, what,
                              path);
                snp = NULL;
                goto done;
            }

            target = yc_defs_family(mip);
            strict = 1;
            name = colon + 1;
        }

        snp = yc_build_step(first, target, strict, name);
        if (snp == NULL) {
            if (!cp->ybc_quiet)
                yc_build_diag(file, YC_DIAG_ERROR, dbp, from,
                              "%s '%s' not found (no '%s')", what, path,
                              name);
            goto done;
        }

        first = snp->ysn_child;
        cur = next;
        if (cur && first == NULL) {
            if (!cp->ybc_quiet)
                yc_build_diag(file, YC_DIAG_ERROR, dbp, from,
                          "%s '%s' not found ('%s' has no children)",
                          what, path, snp->ysn_name);
            snp = NULL;
            goto done;
        }
    }

done:
    free(copy);
    return snp;
}

/*
 * Apply the substatements of one refine to its target (7950 7.13.2).
 * Each property is legal only for some kinds of node.
 */
static void
yc_build_refine_apply (yc_bctx_t *cp, yc_snode_t *snp, yc_stmt_id_t rid)
{
    yc_build_t *bp = cp->ybc_bp;
    yc_db_t *dbp = bp->ybd_db;
    yc_stmt_id_t cid;
    int cleared = 0;
    int bad;

    for (cid = yc_stmt_addr(dbp, rid)->ys_child; !yc_stmt_id_is_null(cid);
            cid = yc_stmt_addr(dbp, cid)->ys_next) {
        const char *arg = yc_build_arg(bp, cid);
        yc_kw_t kw = yc_build_stmt(bp, cid)->ys_kw;
        unsigned mask = 0;

        switch (kw) {
        case YC_KW_CONFIG:
            mask = YC_SNM_CONFIG;
            break;
        case YC_KW_MANDATORY:
            mask = YC_SNM_MANDATORY;
            break;
        case YC_KW_PRESENCE:
            mask = YC_SNM(YC_SN_CONTAINER);
            break;
        case YC_KW_MIN_ELEMENTS:
        case YC_KW_MAX_ELEMENTS:
            mask = YC_SNM_MINMAX;
            break;
        case YC_KW_MUST:
            mask = YC_SNM_MUST;
            break;
        case YC_KW_DEFAULT:
            mask = YC_SNM_DEFAULT;
            if (cp->ybc_file->ymi_version != YC_VERSION_1_1)
                mask &= ~YC_SNM(YC_SN_LEAF_LIST);
            break;
        default:
            continue;           /* Anything else is always legal */
        }

        bad = !(mask & YC_SNM(snp->ysn_kind));
        if (bad) {
            yc_build_diag(cp->ybc_file, YC_DIAG_ERROR, dbp, cid,
                          "refine of '%s': '%s' is not allowed for a %s",
                          snp->ysn_name, yc_kw_info(kw)->yki_name,
                          yc_sn_name(snp->ysn_kind));
            continue;
        }

        switch (kw) {
        case YC_KW_CONFIG:
            yc_build_set_config(cp, snp, cid);
            break;

        case YC_KW_MANDATORY:
            yc_build_set_flag(snp, YSNF_MANDATORY, arg);
            break;

        case YC_KW_PRESENCE:
            snp->ysn_flags |= YSNF_PRESENCE;
            snp->ysn_flags &= ~YSNF_NP_CONTAINER;
            break;

        case YC_KW_MIN_ELEMENTS:
            yc_build_set_limit(bp, snp, cid, 0);
            break;

        case YC_KW_MAX_ELEMENTS:
            yc_build_set_limit(bp, snp, cid, 1);
            break;

        case YC_KW_MUST:
            yc_build_must_add(snp, cid, cp->ybc_file);
            break;

        case YC_KW_DEFAULT:
            if (snp->ysn_kind == YC_SN_CHOICE) {
                (void) yc_build_dup_arg(bp, cid, &snp->ysn_default_case);
                break;
            }

            /* The first default replaces all of them */
            if (!cleared) {
                yc_build_default_clear(snp);
                cleared = 1;
            }
            yc_build_default_add(snp, arg);
            break;

        default:
            break;
        }
    }

    yc_build_iff_add(bp, snp, rid, cp->ybc_file);
}

/*
 * Give the nodes from "first" on (siblings) the whens and if-features
 * of a uses or augment statement, and note that an augment added them.
 */
static void
yc_build_apply_range (yc_bctx_t *cp, yc_snode_t *first, yc_stmt_id_t id,
                      int wctx, int augmented)
{
    yc_build_t *bp = cp->ybc_bp;
    yc_db_t *dbp = bp->ybd_db;
    yc_snode_t *snp;
    yc_stmt_id_t cid;

    for (snp = first; snp; snp = snp->ysn_next) {
        for (cid = yc_stmt_addr(dbp, id)->ys_child; !yc_stmt_id_is_null(cid);
                cid = yc_stmt_addr(dbp, cid)->ys_next)
            if (yc_build_stmt(bp, cid)->ys_kw == YC_KW_WHEN)
                yc_build_when_add(snp, cid, cp->ybc_file, wctx);

        yc_build_iff_add(bp, snp, id, cp->ybc_file);
        if (augmented)
            snp->ysn_flags |= YSNF_AUGMENTED;
    }
}

/*
 * Add the children of an augment to its target.  The first node added
 * is returned in "firstp" (NULL if none).  Return -1 if the target
 * kind cannot be augmented.
 */
static int
yc_build_augment_body (yc_bctx_t *cp, yc_snode_t *target, yc_stmt_id_t aid,
                       yc_snode_t **firstp)
{
    yc_build_t *bp = cp->ybc_bp;
    yc_snode_t *last, *added;
    yc_stmt_id_t saved_use = cp->ybc_use;

    *firstp = NULL;

    if (!(YC_SNM(target->ysn_kind) & YC_SNM_AUGMENT)) {
        yc_build_diag(cp->ybc_file, YC_DIAG_ERROR, bp->ybd_db, aid,
                      "augment target '%s' is a %s, which cannot be "
                      "augmented", yc_build_arg(bp, aid),
                      yc_sn_name(target->ysn_kind));
        return -1;
    }

    last = target->ysn_last;
    cp->ybc_use = aid;
    yc_build_stmts(cp, target, yc_build_stmt(bp, aid)->ys_child);
    cp->ybc_use = saved_use;

    added = last ? last->ysn_next : target->ysn_child;
    yc_build_apply_range(cp, added, aid, YC_WC_AUGMENT_TARGET, 1);
    *firstp = added;
    return 0;
}

/* Add the children of an augment inside a uses to its target */
static void
yc_build_uses_augment (yc_bctx_t *cp, yc_snode_t *first, yc_stmt_id_t aid)
{
    yc_build_t *bp = cp->ybc_bp;
    const char *path = yc_build_arg(bp, aid);
    yc_snode_t *target, *added;

    if (path == NULL)
        return;

    target = yc_build_path(cp, first, path, cp->ybc_file, aid,
                           "augment target");
    if (target == NULL)
        return;

    (void) yc_build_augment_body(cp, target, aid, &added);
}

/*
 * Find the node named by an absolute schema node id in the argument
 * of statement "aid" (an augment or deviation), which starts in the
 * data, rpc or notification roots.  "what" names the statement for
 * the error message.
 */
yc_snode_t *
yc_build_path_find (yc_modset_t *msp, yc_modinfo_t *file, yc_stmt_id_t aid,
                    int quiet, const char *what)
{
    yc_build_t *bp = yc_build_of(msp);
    const char *path;
    yc_bctx_t ctx;
    unsigned i;

    if (bp == NULL || (path = yc_build_arg(bp, aid)) == NULL)
        return NULL;

    memset(&ctx, 0, sizeof(ctx));
    ctx.ybc_bp = bp;
    ctx.ybc_file = file;
    ctx.ybc_module = file;
    ctx.ybc_quiet = 1;

    if (*path == '/')
        path += 1;

    for (i = 0; i < YC_ROOT_COUNT; i++) {
        yc_snode_t *snp = yc_build_path(&ctx, bp->ybd_roots[i]->ysn_child,
                                        path, file, aid, what);
        if (snp)
            return snp;
    }

    if (!quiet) {
        ctx.ybc_quiet = 0;
        (void) yc_build_path(&ctx, bp->ybd_roots[0]->ysn_child, path, file,
                             aid, what);
    }

    return NULL;
}

/* Find the target of a top-level augment */
yc_snode_t *
yc_build_augment_find (yc_modset_t *msp, yc_modinfo_t *file,
                       yc_stmt_id_t aid, int quiet)
{
    return yc_build_path_find(msp, file, aid, quiet, "augment target");
}

/*
 * Apply a top-level augment of "module", written in "file", to its
 * target.  Return the first node added through "firstp".
 */
int
yc_build_augment_add (yc_modset_t *msp, yc_snode_t *target,
                      yc_modinfo_t *module, yc_modinfo_t *file,
                      yc_stmt_id_t aid, yc_snode_t **firstp)
{
    yc_build_t *bp = yc_build_of(msp);
    yc_bctx_t ctx;

    *firstp = NULL;
    if (bp == NULL)
        return -1;

    memset(&ctx, 0, sizeof(ctx));
    ctx.ybc_bp = bp;
    ctx.ybc_module = module;
    ctx.ybc_file = file;

    return yc_build_augment_body(&ctx, target, aid, firstp);
}

/* Report a warning at a statement (for yc_deviate.c) */
void
yc_build_warn (yc_modset_t *msp, yc_modinfo_t *file, yc_stmt_id_t id,
               const char *msg)
{
    yc_build_t *bp = yc_build_of(msp);

    if (bp)
        yc_build_diag(file, YC_DIAG_WARNING, bp->ybd_db, id, "%s", msg);
}

/*
 * Remove a node and its subtree from the tree.  The nodes stay
 * allocated, owned by the build, until it is freed.
 */
void
yc_build_unlink (yc_snode_t *snp)
{
    yc_snode_t *parent = snp->ysn_parent;
    yc_snode_t *prev = NULL, *cur;

    for (cur = parent->ysn_child; cur; prev = cur, cur = cur->ysn_next) {
        if (cur != snp)
            continue;

        if (prev)
            prev->ysn_next = snp->ysn_next;
        else
            parent->ysn_child = snp->ysn_next;
        if (parent->ysn_last == snp)
            parent->ysn_last = prev;
        break;
    }

    snp->ysn_next = NULL;
    snp->ysn_parent = NULL;
}

/* Report a problem at a statement (for yc_augment.c) */
void
yc_build_report (yc_modset_t *msp, yc_modinfo_t *file, yc_stmt_id_t id,
                 const char *msg)
{
    yc_build_t *bp = yc_build_of(msp);

    if (bp)
        yc_build_diag(file, YC_DIAG_ERROR, bp->ybd_db, id, "%s", msg);
}

/* Return true if a grouping is already being expanded */
static int
yc_build_expanding (yc_build_t *bp, const yc_def_t *grp)
{
    unsigned i;

    for (i = 0; i < bp->ybd_depth; i++)
        if (bp->ybd_stack[i] == grp)
            return 1;

    return 0;
}

/*
 * Expand a uses statement: build the grouping's body under "parent"
 * as part of the using module, then apply the uses' own
 * substatements to the nodes it made.  A grouping that uses itself
 * was reported when the definitions were checked; it is cut off here.
 */
static void
yc_build_uses (yc_bctx_t *cp, yc_snode_t *parent, yc_stmt_id_t id)
{
    yc_build_t *bp = cp->ybc_bp;
    yc_db_t *dbp = bp->ybd_db;
    yc_def_t *grp = yc_defs_resolved(bp->ybd_defs, id);
    yc_modinfo_t *saved_file = cp->ybc_file;
    yc_modinfo_t *saved_loc_file = cp->ybc_loc_file;
    yc_stmt_id_t saved_loc = cp->ybc_loc;
    yc_stmt_id_t saved_use = cp->ybc_use;
    yc_snode_t *last, *first;
    yc_stmt_id_t cid;

    if (grp == NULL || (grp->yd_mod->ymi_flags & YMF_ERROR))
        return;
    if (grp->yd_cycle || yc_build_expanding(bp, grp))
        return;

    if (yc_array_grow((void **) &bp->ybd_stack, &bp->ybd_depth_max,
                      bp->ybd_depth, sizeof(*bp->ybd_stack)) < 0)
        return;
    bp->ybd_stack[bp->ybd_depth++] = grp;

    if (cp->ybc_loc_file == NULL) {
        cp->ybc_loc_file = cp->ybc_file;
        cp->ybc_loc = id;
    }

    last = parent->ysn_last;
    cp->ybc_file = grp->yd_mod;
    cp->ybc_use = id;
    yc_build_stmts(cp, parent, yc_build_stmt(bp, grp->yd_stmt)->ys_child);
    cp->ybc_file = saved_file;

    first = last ? last->ysn_next : parent->ysn_child;
    yc_build_apply_range(cp, first, id, YC_WC_USES_PARENT, 0);

    for (cid = yc_stmt_addr(dbp, id)->ys_child; !yc_stmt_id_is_null(cid);
            cid = yc_stmt_addr(dbp, cid)->ys_next) {
        yc_stmt_t *ysp = yc_build_stmt(bp, cid);
        const char *path = yc_stmt_arg(dbp, ysp);
        yc_snode_t *target;

        if (ysp->ys_kw == YC_KW_REFINE && path) {
            target = yc_build_path(cp, first, path, cp->ybc_file, cid,
                                   "refine target");
            if (target)
                yc_build_refine_apply(cp, target, cid);

        } else if (ysp->ys_kw == YC_KW_AUGMENT)
            yc_build_uses_augment(cp, first, cid);
    }

    bp->ybd_depth -= 1;
    cp->ybc_use = saved_use;
    cp->ybc_loc_file = saved_loc_file;
    cp->ybc_loc = saved_loc;
}

/* Build the schema nodes of a run of statements */
static void
yc_build_stmts (yc_bctx_t *cp, yc_snode_t *parent, yc_stmt_id_t id)
{
    yc_db_t *dbp = cp->ybc_bp->ybd_db;

    for (; !yc_stmt_id_is_null(id); id = yc_stmt_addr(dbp, id)->ys_next) {
        yc_sn_t kind = YC_SN_NONE;

        switch (yc_stmt_addr(dbp, id)->ys_kw) {
        case YC_KW_CONTAINER:
            kind = YC_SN_CONTAINER;
            break;
        case YC_KW_LEAF:
            kind = YC_SN_LEAF;
            break;
        case YC_KW_LEAF_LIST:
            kind = YC_SN_LEAF_LIST;
            break;
        case YC_KW_LIST:
            kind = YC_SN_LIST;
            break;
        case YC_KW_CHOICE:
            kind = YC_SN_CHOICE;
            break;
        case YC_KW_CASE:
            kind = YC_SN_CASE;
            break;
        case YC_KW_ANYDATA:
            kind = YC_SN_ANYDATA;
            break;
        case YC_KW_ANYXML:
            kind = YC_SN_ANYXML;
            break;
        case YC_KW_RPC:
            kind = YC_SN_RPC;
            break;
        case YC_KW_ACTION:
            kind = YC_SN_ACTION;
            break;
        case YC_KW_NOTIFICATION:
            kind = YC_SN_NOTIFICATION;
            break;
        case YC_KW_USES:
            yc_build_uses(cp, parent, id);
            continue;
        default:
            continue;
        }

        (void) yc_build_data(cp, parent, id, kind);
    }
}


/*
 * Extension instances that hold schema (7952, 8040 B, 8791): the
 * structures of rc:yang-data and sx:structure are built under roots of
 * their own, each inside a container named by the argument, and
 * md:annotation is recorded.
 */
static void
yc_build_annot (yc_bctx_t *cp, yc_stmt_id_t id, const char *name)
{
    yc_build_t *bp = cp->ybc_bp;
    yc_stmt_id_t tid = yc_load_child(bp->ybd_db, id, YC_KW_TYPE);
    yc_annot_t *ap;

    if (name == NULL || yc_stmt_id_is_null(tid))
        return;
    if (yc_array_grow((void **) &bp->ybd_annots, &bp->ybd_annot_max,
                      bp->ybd_annot_count, sizeof(*bp->ybd_annots)) < 0)
        return;

    ap = &bp->ybd_annots[bp->ybd_annot_count++];
    ap->yan_name = name;
    ap->yan_module = cp->ybc_module;
    ap->yan_type = yc_types_find(bp->ybd_msp, tid);
    ap->yan_stmt = id;
    ap->yan_file = cp->ybc_file;
}

static void
yc_build_ext (yc_bctx_t *cp, yc_stmt_id_t id)
{
    yc_build_t *bp = cp->ybc_bp;
    yc_db_t *dbp = bp->ybd_db;
    yc_stmt_t *ysp = yc_stmt_addr(dbp, id);
    const char *keyword = yc_stmt_keyword(dbp, ysp);
    const char *arg = yc_stmt_arg(dbp, ysp);
    const char *colon = strchr(keyword, ':');
    char pfx[64];
    const char *mname, *local;
    yc_modinfo_t *mod;
    yc_snode_t *root, *wrap;
    yc_stmt_id_t none;

    memset(&none, 0, sizeof(none));
    if (colon == NULL || (size_t) (colon - keyword) >= sizeof(pfx))
        return;
    memcpy(pfx, keyword, colon - keyword);
    pfx[colon - keyword] = '\0';
    local = colon + 1;

    mod = yc_load_prefix_mod(cp->ybc_file, pfx);
    if (mod == NULL)
        return;
    mname = yc_defs_family(mod)->ymi_name;

    if (strcmp(mname, "ietf-yang-metadata") == 0
            && strcmp(local, "annotation") == 0) {
        yc_build_annot(cp, id, arg);
        return;
    }

    if (arg == NULL)
        return;
    if (strcmp(mname, "ietf-restconf") == 0
            && strcmp(local, "yang-data") == 0)
        root = bp->ybd_roots[YC_SN_ROOT_YANGDATA - YC_SN_ROOT_DATA];
    else if (strcmp(mname, "ietf-yang-structure-ext") == 0
             && strcmp(local, "structure") == 0)
        root = bp->ybd_roots[YC_SN_ROOT_STRUCT - YC_SN_ROOT_DATA];
    else
        return;

    wrap = yc_build_new(cp, root, YC_SN_CONTAINER, none, arg);
    if (wrap == NULL)
        return;
    wrap->ysn_loc_file = cp->ybc_file;
    wrap->ysn_loc = id;
    yc_build_stmts(cp, wrap, ysp->ys_child);
}

/* Build the body of a module or submodule file into the tree */
static void
yc_build_file (yc_build_t *bp, yc_modinfo_t *module, yc_modinfo_t *file)
{
    yc_bctx_t ctx;
    yc_stmt_id_t id;

    memset(&ctx, 0, sizeof(ctx));
    ctx.ybc_bp = bp;
    ctx.ybc_module = module;
    ctx.ybc_file = file;

    yc_build_stmts(&ctx, bp->ybd_roots[0],
                   yc_build_stmt(bp, file->ymi_root)->ys_child);

    for (id = yc_build_stmt(bp, file->ymi_root)->ys_child;
            !yc_stmt_id_is_null(id); id = yc_stmt_addr(bp->ybd_db, id)->ys_next)
        if (yc_stmt_addr(bp->ybd_db, id)->ys_kw == YC_KW_EXT)
            yc_build_ext(&ctx, id);
}

/*
 * Config inheritance (7950 7.21.1).  The nodes in an rpc, action or
 * notification have no config, and any config statement there is
 * ignored.  Elsewhere a node inherits from its parent schema node,
 * and the top defaults to true.
 */
static void
yc_build_config_node (yc_build_t *bp, yc_snode_t *snp)
{
    yc_snode_t *parent = snp->ysn_parent;
    int pconfig, config;
    int noconfig;

    if (parent->ysn_kind == YC_SN_ROOT_DATA) {
        pconfig = 1;
        noconfig = 0;
    } else if (parent->ysn_kind >= YC_SN_ROOT_RPC) {
        pconfig = 0;
        noconfig = 1;
    } else {
        pconfig = (parent->ysn_flags & YSNF_CONFIG) ? 1 : 0;
        noconfig = (parent->ysn_flags & YSNF_NOCONFIG) ? 1 : 0;
    }

    if (snp->ysn_kind == YC_SN_RPC || snp->ysn_kind == YC_SN_ACTION
            || snp->ysn_kind == YC_SN_NOTIFICATION)
        noconfig = 1;

    snp->ysn_flags &= ~(YSNF_CONFIG | YSNF_NOCONFIG);

    if (noconfig)
        snp->ysn_flags |= YSNF_NOCONFIG;
    else {
        config = snp->ysn_cfg == YC_CFG_UNSET ? pconfig
            : snp->ysn_cfg == YC_CFG_TRUE;

        if (config && !pconfig) {
            yc_build_diag(snp->ysn_cfg_file, YC_DIAG_ERROR, bp->ybd_db,
                          snp->ysn_cfg_stmt,
                          "config true is not allowed under config false "
                          "node '%s'", parent->ysn_name);
            config = 0;
        }

        if (config)
            snp->ysn_flags |= YSNF_CONFIG;
    }

    for (snp = snp->ysn_child; snp; snp = snp->ysn_next)
        yc_build_config_node(bp, snp);
}

/* Order nodes by name, then module, then creation order */
static int
yc_build_name_cmp (const void *ap, const void *bp)
{
    const yc_snode_t *a = *(yc_snode_t * const *) ap;
    const yc_snode_t *b = *(yc_snode_t * const *) bp;
    int rc = strcmp(a->ysn_name, b->ysn_name);

    if (rc)
        return rc;
    if (a->ysn_module != b->ysn_module)
        return a->ysn_module < b->ysn_module ? -1 : 1;
    if (a->ysn_seq != b->ysn_seq)
        return a->ysn_seq < b->ysn_seq ? -1 : 1;
    return 0;
}

/* Collect the data children of a node, looking through choice and case */
static void
yc_build_gather (yc_snode_t *parent, yc_snode_t ***arrp, unsigned *countp,
                 unsigned *maxp)
{
    yc_snode_t *snp;

    for (snp = parent->ysn_child; snp; snp = snp->ysn_next) {
        if (snp->ysn_kind != YC_SN_CASE) {
            if (yc_array_grow((void **) arrp, maxp, *countp,
                              sizeof(**arrp)) < 0)
                return;
            (*arrp)[(*countp)++] = snp;
        }

        if (snp->ysn_kind == YC_SN_CHOICE || snp->ysn_kind == YC_SN_CASE)
            yc_build_gather(snp, arrp, countp, maxp);
    }
}

/* Report names that appear more than once in a sorted array */
static void
yc_build_dups (yc_build_t *bp, yc_snode_t **arr, unsigned count,
               const char *what)
{
    unsigned i;

    qsort(arr, count, sizeof(*arr), yc_build_name_cmp);

    for (i = 1; i < count; i++) {
        yc_snode_t *first = arr[i - 1], *dup = arr[i];

        if (first->ysn_module != dup->ysn_module
                || strcmp(first->ysn_name, dup->ysn_name) != 0)
            continue;

        if (first->ysn_loc_file == dup->ysn_loc_file
                && !yc_stmt_id_is_null(first->ysn_loc))
            yc_build_diag(dup->ysn_loc_file, YC_DIAG_ERROR, bp->ybd_db,
                          dup->ysn_loc,
                          "duplicate %s '%s' (first one at line %u)", what,
                          dup->ysn_name,
                          yc_stmt_addr(bp->ybd_db, first->ysn_loc)
                          ->ys_loc.nsl_line);
        else
            yc_build_diag(dup->ysn_loc_file, YC_DIAG_ERROR, bp->ybd_db,
                          dup->ysn_loc, "duplicate %s '%s'", what,
                          dup->ysn_name);

        /* Report each name once; the rest of a run is the same name */
        while (i + 1 < count && arr[i + 1]->ysn_module == dup->ysn_module
               && strcmp(arr[i + 1]->ysn_name, dup->ysn_name) == 0)
            i += 1;
    }
}

/*
 * Check the names of the data children of "dp" (the roots, if it is
 * NULL), and of the cases of any choice directly below it.
 */
static void
yc_build_names_parent (yc_build_t *bp, yc_snode_t *dp)
{
    yc_snode_t **arr = NULL;
    unsigned count = 0, max = 0, i;

    if (dp)
        yc_build_gather(dp, &arr, &count, &max);
    else
        for (i = 0; i < YC_ROOT_ALL; i++)
            yc_build_gather(bp->ybd_roots[i], &arr, &count, &max);

    yc_build_dups(bp, arr, count, "name");
    free(arr);
}

static void
yc_build_names_choice (yc_build_t *bp, yc_snode_t *choice)
{
    yc_snode_t **arr = NULL;
    unsigned count = 0, max = 0;
    yc_snode_t *snp;

    for (snp = choice->ysn_child; snp; snp = snp->ysn_next) {
        if (yc_array_grow((void **) &arr, &max, count, sizeof(*arr)) < 0)
            break;
        arr[count++] = snp;
    }

    yc_build_dups(bp, arr, count, "case");
    free(arr);
}

static void
yc_build_names_node (yc_build_t *bp, yc_snode_t *snp)
{
    yc_snode_t *child;

    switch (snp->ysn_kind) {
    case YC_SN_CONTAINER:
    case YC_SN_LIST:
    case YC_SN_INPUT:
    case YC_SN_OUTPUT:
    case YC_SN_NOTIFICATION:
        yc_build_names_parent(bp, snp);
        break;

    case YC_SN_CHOICE:
        yc_build_names_choice(bp, snp);
        break;

    default:
        break;
    }

    for (child = snp->ysn_child; child; child = child->ysn_next)
        yc_build_names_node(bp, child);
}

void
yc_build_finish (yc_modset_t *msp, yc_snode_t *node)
{
    yc_build_t *bp = yc_build_of(msp);
    unsigned i;

    if (bp == NULL)
        return;

    if (node == NULL) {
        for (i = 0; i < YC_ROOT_ALL; i++) {
            yc_snode_t *snp;

            for (snp = bp->ybd_roots[i]->ysn_child; snp;
                    snp = snp->ysn_next)
                yc_build_config_node(bp, snp);
        }

        yc_build_names_parent(bp, NULL);
        for (i = 0; i < YC_ROOT_ALL; i++) {
            yc_snode_t *snp;

            for (snp = bp->ybd_roots[i]->ysn_child; snp;
                    snp = snp->ysn_next)
                yc_build_names_node(bp, snp);
        }
        return;
    }

    yc_build_config_node(bp, node);
    yc_build_names_parent(bp, node->ysn_kind == YC_SN_CHOICE
                          || node->ysn_kind == YC_SN_CASE
                          ? node->ysn_dparent : node);
    yc_build_names_node(bp, node);
}

yc_snode_t *
yc_build_root (yc_modset_t *msp, yc_sn_t kind)
{
    yc_build_t *bp = yc_build_of(msp);

    if (bp == NULL || kind < YC_SN_ROOT_DATA || kind > YC_SN_ROOT_STRUCT)
        return NULL;
    return bp->ybd_roots[kind - YC_SN_ROOT_DATA];
}

const yc_annot_t *
yc_build_annots (yc_modset_t *msp, unsigned *countp)
{
    yc_build_t *bp = yc_build_of(msp);

    *countp = bp ? bp->ybd_annot_count : 0;
    return bp ? bp->ybd_annots : NULL;
}

yc_snode_t *
yc_snode_data_child (yc_snode_t *parent, const yc_modinfo_t *module,
                     const char *name)
{
    yc_snode_t *snp;

    for (snp = parent->ysn_child; snp; snp = snp->ysn_next) {
        yc_snode_t *found;

        if (snp->ysn_kind != YC_SN_CASE && snp->ysn_module == module
                && strcmp(snp->ysn_name, name) == 0)
            return snp;

        if (snp->ysn_kind == YC_SN_CHOICE || snp->ysn_kind == YC_SN_CASE) {
            found = yc_snode_data_child(snp, module, name);
            if (found)
                return found;
        }
    }

    return NULL;
}

void
yc_build_run (yc_modset_t *msp)
{
    static const char *root_names[YC_ROOT_ALL] = {
        "data", "rpcs", "notifications", "yang-data", "structures",
    };
    yc_build_t *bp = calloc(1, sizeof(*bp));
    unsigned i, j;

    if (bp == NULL)
        return;

    msp->yms_build = bp;
    bp->ybd_msp = msp;
    bp->ybd_db = msp->yms_db;
    bp->ybd_defs = msp->yms_defs;

    for (i = 0; i < YC_ROOT_ALL; i++) {
        bp->ybd_roots[i] = yc_snode_alloc(bp, YC_SN_ROOT_DATA + i,
                                          root_names[i]);
        if (bp->ybd_roots[i] == NULL)
            return;
    }

    for (i = 0; i < msp->yms_count; i++) {
        yc_modinfo_t *mip = msp->yms_mods[i];

        if ((mip->ymi_flags & (YMF_SUBMODULE | YMF_ERROR))
                || !(mip->ymi_flags & YMF_IMPLEMENTED))
            continue;

        yc_build_file(bp, mip, mip);

        for (j = 0; j < msp->yms_count; j++) {
            yc_modinfo_t *sub = msp->yms_mods[j];

            if ((sub->ymi_flags & YMF_SUBMODULE)
                    && !(sub->ymi_flags & YMF_ERROR)
                    && sub->ymi_belongs == mip)
                yc_build_file(bp, mip, sub);
        }
    }

    yc_build_finish(msp, NULL);
    yc_augment_run(msp);
    yc_deviate_run(msp);
    yc_finish_run(msp);
}

void
yc_build_free (yc_modset_t *msp)
{
    yc_build_t *bp = yc_build_of(msp);
    unsigned i;

    if (bp == NULL)
        return;

    for (i = 0; i < bp->ybd_count; i++)
        yc_snode_free(bp->ybd_all[i]);

    free(bp->ybd_all);
    free(bp->ybd_annots);
    free(bp->ybd_stack);
    free(bp);
    msp->yms_build = NULL;
}

/*
 * The tree listing.  It follows the layout of pyang's tree output:
 * "rw" and "ro" for config, "?" on optional leaves, "*" on lists and
 * leaf-lists, "!" on presence containers, (choice) and :(case).
 */
static int
yc_tree_is_key (const yc_snode_t *snp)
{
    const yc_snode_t *list = snp->ysn_parent;
    char *copy, *cp, *save = NULL;
    int found = 0;

    if (list == NULL || list->ysn_kind != YC_SN_LIST || list->ysn_key == NULL)
        return 0;

    copy = strdup(list->ysn_key);
    if (copy == NULL)
        return 0;

    for (cp = strtok_r(copy, " \t\r\n", &save); cp;
            cp = strtok_r(NULL, " \t\r\n", &save))
        if (strcmp(cp, snp->ysn_name) == 0)
            found = 1;

    free(copy);
    return found;
}

static const char *
yc_tree_flags (const yc_snode_t *snp)
{
    switch (snp->ysn_kind) {
    case YC_SN_RPC:
    case YC_SN_ACTION:
        return "-x";
    case YC_SN_INPUT:
        return "-w";
    case YC_SN_OUTPUT:
        return "ro";
    case YC_SN_NOTIFICATION:
        return "-n";
    default:
        return (snp->ysn_flags & YSNF_CONFIG) ? "rw" : "ro";
    }
}

static void
yc_tree_detail (yc_build_t *bp, const yc_snode_t *snp, FILE *fp)
{
    static const char *wctx[] = { "self", "dparent", "uses", "augment" };
    const char *sep = " [";
    unsigned i;

    if (snp->ysn_status == YC_STATUS_DEPRECATED) {
        fprintf(fp, "%sdeprecated", sep);
        sep = ", ";
    } else if (snp->ysn_status == YC_STATUS_OBSOLETE) {
        fprintf(fp, "%sobsolete", sep);
        sep = ", ";
    }

    if (snp->ysn_flags & YSNF_IMPLICIT) {
        fprintf(fp, "%simplicit", sep);
        sep = ", ";
    }

    if (snp->ysn_flags & YSNF_AUGMENTED) {
        fprintf(fp, "%saugmented", sep);
        sep = ", ";
    }

    if (!yc_stmt_id_is_null(snp->ysn_use)) {
        yc_stmt_t *ysp = yc_stmt_addr(bp->ybd_db, snp->ysn_use);

        fprintf(fp, "%s%s %s", sep, ysp->ys_kw == YC_KW_USES
                ? "uses" : "augment", yc_stmt_arg(bp->ybd_db, ysp));
        sep = ", ";
    }

    for (i = 0; i < snp->ysn_when_count; i++) {
        fprintf(fp, "%swhen %s", sep, wctx[snp->ysn_whens[i].yse_ctx]);
        sep = ", ";
    }

    if (snp->ysn_must_count) {
        fprintf(fp, "%smust %u", sep, snp->ysn_must_count);
        sep = ", ";
    }

    for (i = 0; i < snp->ysn_defaults.ysl_count; i++) {
        fprintf(fp, "%sdefault %s", sep, snp->ysn_defaults.ysl_items[i]);
        sep = ", ";
    }

    if (snp->ysn_default_case) {
        fprintf(fp, "%sdefault case %s", sep, snp->ysn_default_case);
        sep = ", ";
    }

    if (snp->ysn_min) {
        fprintf(fp, "%smin %u", sep, snp->ysn_min);
        sep = ", ";
    }

    if (snp->ysn_max) {
        fprintf(fp, "%smax %u", sep, snp->ysn_max);
        sep = ", ";
    }

    if (snp->ysn_units) {
        fprintf(fp, "%sunits %s", sep, snp->ysn_units);
        sep = ", ";
    }

    if (snp->ysn_unique_count) {
        fprintf(fp, "%sunique %u", sep, snp->ysn_unique_count);
        sep = ", ";
    }

    if (snp->ysn_type == NULL && snp->ysn_type_stmt.ysid_atom.pfa_atom) {
        fprintf(fp, "%sno type", sep);
        sep = ", ";
    }

    if (strcmp(sep, ", ") == 0)
        fprintf(fp, "]");
}

static void
yc_tree_line (yc_build_t *bp, const yc_snode_t *snp, const char *pfx,
              int detail, FILE *fp)
{
    const yc_snode_t *parent = snp->ysn_parent;
    const char *qual = "";
    char prefix[128] = "";
    const char *type = NULL;
    unsigned i;

    if (snp->ysn_module && parent && parent->ysn_module
            && snp->ysn_module != parent->ysn_module) {
        snprintf(prefix, sizeof(prefix), "%s:", snp->ysn_module->ymi_prefix);
    }

    if (snp->ysn_type_stmt.ysid_atom.pfa_atom)
        type = yc_build_arg(bp, snp->ysn_type_stmt);

    fprintf(fp, "%s+--", pfx);
    if (snp->ysn_kind == YC_SN_CASE)
        fprintf(fp, ":(%s%s)", prefix, snp->ysn_name);
    else if (snp->ysn_kind == YC_SN_CHOICE)
        fprintf(fp, "%s (%s%s)%s", yc_tree_flags(snp), prefix,
                snp->ysn_name, (snp->ysn_flags & YSNF_MANDATORY) ? "" : "?");
    else {
        switch (snp->ysn_kind) {
        case YC_SN_CONTAINER:
            qual = (snp->ysn_flags & YSNF_PRESENCE) ? "!" : "";
            break;
        case YC_SN_LIST:
        case YC_SN_LEAF_LIST:
            qual = "*";
            break;
        case YC_SN_LEAF:
        case YC_SN_ANYDATA:
        case YC_SN_ANYXML:
            qual = (snp->ysn_flags & YSNF_MANDATORY) || yc_tree_is_key(snp)
                ? "" : "?";
            break;
        default:
            break;
        }

        fprintf(fp, "%s %s%s%s", yc_tree_flags(snp), prefix, snp->ysn_name,
                qual);
    }

    if (snp->ysn_kind == YC_SN_LIST && snp->ysn_key)
        fprintf(fp, " [%s]", snp->ysn_key);
    if (type)
        fprintf(fp, "  %s", type);

    if (snp->ysn_iff_count) {
        const char *sep = " {";
        yc_stmt_id_t cid;

        for (i = 0; i < snp->ysn_iff_count; i++)
            for (cid = yc_stmt_addr(bp->ybd_db, snp->ysn_iffs[i].yse_stmt)
                     ->ys_child; !yc_stmt_id_is_null(cid);
                    cid = yc_stmt_addr(bp->ybd_db, cid)->ys_next)
                if (yc_build_stmt(bp, cid)->ys_kw == YC_KW_IF_FEATURE) {
                    fprintf(fp, "%s%s", sep, yc_build_arg(bp, cid));
                    sep = ",";
                }
        if (sep[0] == ',')
            fprintf(fp, "}");
    }

    if (snp->ysn_flags & YSNF_DISABLED)
        fprintf(fp, " (disabled)");

    if (detail)
        yc_tree_detail(bp, snp, fp);

    fprintf(fp, "\n");
}

static void
yc_tree_children (yc_build_t *bp, const yc_snode_t *first,
                  const yc_modinfo_t *only, const char *pfx, int detail,
                  FILE *fp)
{
    const yc_snode_t *snp, *more;

    for (snp = first; snp; snp = snp->ysn_next) {
        char child_pfx[512];

        if (only && snp->ysn_module != only)
            continue;

        for (more = snp->ysn_next; more; more = more->ysn_next)
            if (only == NULL || more->ysn_module == only)
                break;

        yc_tree_line(bp, snp, pfx, detail, fp);
        snprintf(child_pfx, sizeof(child_pfx), "%s%s", pfx,
                 more ? "|  " : "   ");
        yc_tree_children(bp, snp->ysn_child, NULL, child_pfx, detail, fp);
    }
}

static int
yc_tree_has (const yc_snode_t *root, const yc_modinfo_t *mip)
{
    const yc_snode_t *snp;

    for (snp = root->ysn_child; snp; snp = snp->ysn_next)
        if (snp->ysn_module == mip)
            return 1;

    return 0;
}

void
yc_build_tree (yc_modset_t *msp, FILE *fp, int detail)
{
    yc_build_t *bp = yc_build_of(msp);
    unsigned i;

    if (bp == NULL)
        return;

    for (i = 0; i < msp->yms_count; i++) {
        yc_modinfo_t *mip = msp->yms_mods[i];

        if ((mip->ymi_flags & (YMF_SUBMODULE | YMF_ERROR))
                || !(mip->ymi_flags & YMF_IMPLEMENTED))
            continue;

        fprintf(fp, "module: %s\n", mip->ymi_name);
        yc_tree_children(bp, bp->ybd_roots[0]->ysn_child, mip, "  ",
                         detail, fp);

        if (yc_tree_has(bp->ybd_roots[1], mip)) {
            fprintf(fp, "\n  rpcs:\n");
            yc_tree_children(bp, bp->ybd_roots[1]->ysn_child, mip, "    ",
                             detail, fp);
        }

        if (yc_tree_has(bp->ybd_roots[2], mip)) {
            fprintf(fp, "\n  notifications:\n");
            yc_tree_children(bp, bp->ybd_roots[2]->ysn_child, mip, "    ",
                             detail, fp);
        }
    }
}
