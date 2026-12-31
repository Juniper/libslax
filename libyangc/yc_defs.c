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
 * Definitions: typedef, grouping, identity, feature and extension.
 * Every definition is collected, the scope rules of RFC 7950 section
 * 5.5 are checked, and every reference to a definition is resolved
 * (type, uses, base, if-feature and extension statements).  Then the
 * reference cycles are found, features are enabled or not, and the
 * derived-identity sets are computed.
 *
 * The results live in the process (yc_def_t), not in the db; the
 * tables that persist them arrive with the schema store.
 */

#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "slaxconfig.h"
#include "yc_int.h"
#include "yc_defs.h"

static const char *yc_dk_names[YDK_COUNT] = {
    "typedef", "grouping", "identity", "feature", "extension"
};

static const yc_kw_t yc_dk_kws[YDK_COUNT] = {
    YC_KW_TYPEDEF, YC_KW_GROUPING, YC_KW_IDENTITY, YC_KW_FEATURE,
    YC_KW_EXTENSION
};

static const char *yc_status_names[] = { "current", "deprecated", "obsolete" };

/* The built-in types, sorted */
static const char *yc_builtin_types[] = {
    "binary", "bits", "boolean", "decimal64", "empty", "enumeration",
    "identityref", "instance-identifier", "int16", "int32", "int64",
    "int8", "leafref", "string", "uint16", "uint32", "uint64", "uint8",
    "union"
};

#define YC_BUILTIN_COUNT (sizeof(yc_builtin_types) / sizeof(*yc_builtin_types))

static int
yc_builtin_cmp (const void *keyp, const void *elp)
{
    return strcmp(keyp, *(const char * const *) elp);
}

static const char *
yc_builtin_find (const char *name)
{
    const char **cpp = bsearch(name, yc_builtin_types, YC_BUILTIN_COUNT,
                               sizeof(*yc_builtin_types), yc_builtin_cmp);
    return cpp ? *cpp : NULL;
}

/*
 * Statement helpers
 */
static yc_modinfo_t *
yc_fam (yc_modinfo_t *mip)
{
    if ((mip->ymi_flags & YMF_SUBMODULE) && mip->ymi_belongs)
        return mip->ymi_belongs;
    return mip;
}

static int
yc_is_root (const yc_stmt_t *ysp)
{
    return ysp->ys_kw == YC_KW_MODULE || ysp->ys_kw == YC_KW_SUBMODULE;
}

/* The status of a statement: its own, else that of its parent */
static int
yc_stmt_status (yc_db_t *dbp, yc_stmt_id_t id)
{
    for (; !yc_stmt_id_is_null(id); id = yc_stmt_addr(dbp, id)->ys_parent) {
        const char *arg = yc_load_child_arg(dbp, id, YC_KW_STATUS);

        if (arg == NULL)
            continue;
        if (strcmp(arg, "deprecated") == 0)
            return YC_STATUS_DEPRECATED;
        if (strcmp(arg, "obsolete") == 0)
            return YC_STATUS_OBSOLETE;
        return YC_STATUS_CURRENT;
    }

    return YC_STATUS_CURRENT;
}

/*
 * The definition table
 */
static int
yc_def_cmp_top (const void *ap, const void *bp)
{
    const yc_def_t *a = *(yc_def_t * const *) ap;
    const yc_def_t *b = *(yc_def_t * const *) bp;
    int rc;

    if (a->yd_fam != b->yd_fam)
        return (uintptr_t) a->yd_fam < (uintptr_t) b->yd_fam ? -1 : 1;
    if (a->yd_kind != b->yd_kind)
        return a->yd_kind < b->yd_kind ? -1 : 1;
    rc = strcmp(a->yd_name, b->yd_name);
    if (rc)
        return rc;
    if (a->yd_modidx != b->yd_modidx)
        return a->yd_modidx < b->yd_modidx ? -1 : 1;
    if (YC_SNUM(a->yd_stmt) != YC_SNUM(b->yd_stmt))
        return YC_SNUM(a->yd_stmt) < YC_SNUM(b->yd_stmt) ? -1 : 1;
    return 0;
}

static int
yc_def_cmp_stmt (const void *ap, const void *bp)
{
    const yc_def_t *a = *(yc_def_t * const *) ap;
    const yc_def_t *b = *(yc_def_t * const *) bp;

    if (YC_SNUM(a->yd_stmt) != YC_SNUM(b->yd_stmt))
        return YC_SNUM(a->yd_stmt) < YC_SNUM(b->yd_stmt) ? -1 : 1;
    return 0;
}

static yc_def_t *
yc_defs_by_stmt (yc_defset_t *dsp, yc_stmt_id_t id)
{
    unsigned lo = 0, hi = dsp->ds_count;

    while (lo < hi) {
        unsigned mid = lo + (hi - lo) / 2;
        uint32_t num = YC_SNUM(dsp->ds_bystmt[mid]->yd_stmt);

        if (num == YC_SNUM(id))
            return dsp->ds_bystmt[mid];
        if (num < YC_SNUM(id))
            lo = mid + 1;
        else
            hi = mid;
    }

    return NULL;
}

/* Find the first top-level definition of a module, kind and name */
static yc_def_t *
yc_defs_find_top (yc_defset_t *dsp, yc_modinfo_t *fam, yc_dk_t kind,
                  const char *name)
{
    unsigned lo = 0, hi = dsp->ds_ntop;

    while (lo < hi) {
        unsigned mid = lo + (hi - lo) / 2;
        yc_def_t *ydp = dsp->ds_top[mid];
        int rc;

        if (ydp->yd_fam != fam)
            rc = (uintptr_t) ydp->yd_fam < (uintptr_t) fam ? -1 : 1;
        else if (ydp->yd_kind != kind)
            rc = ydp->yd_kind < kind ? -1 : 1;
        else
            rc = strcmp(ydp->yd_name, name);

        if (rc < 0)
            lo = mid + 1;
        else
            hi = mid;
    }

    if (lo < dsp->ds_ntop) {
        yc_def_t *ydp = dsp->ds_top[lo];

        if (ydp->yd_fam == fam && ydp->yd_kind == kind
                && strcmp(ydp->yd_name, name) == 0)
            return ydp;
    }

    return NULL;
}

static yc_def_t *
yc_defs_new (yc_defset_t *dsp, yc_modinfo_t *mip, unsigned modidx,
             yc_stmt_id_t id, yc_dk_t kind, const char *name, int scoped)
{
    yc_def_t *ydp;

    if (yc_array_grow((void **) &dsp->ds_all, &dsp->ds_max, dsp->ds_count,
                      sizeof(*dsp->ds_all)) < 0)
        return NULL;

    ydp = calloc(1, sizeof(*ydp));
    if (ydp == NULL)
        return NULL;

    ydp->yd_kind = kind;
    ydp->yd_name = strdup(name);
    ydp->yd_mod = mip;
    ydp->yd_fam = yc_fam(mip);
    ydp->yd_modidx = modidx;
    ydp->yd_stmt = id;
    ydp->yd_scoped = scoped;
    ydp->yd_status = yc_stmt_status(dsp->ds_db, id);
    if (ydp->yd_name == NULL) {
        free(ydp);
        return NULL;
    }

    dsp->ds_all[dsp->ds_count++] = ydp;
    return ydp;
}

static void
yc_def_add_ref (yc_def_t *ownerp, yc_def_t *target)
{
    unsigned i;

    if (ownerp == NULL || target == NULL)
        return;

    for (i = 0; i < ownerp->yd_nrefs; i++)
        if (ownerp->yd_refs[i] == target)
            return;

    if (yc_array_grow((void **) &ownerp->yd_refs, &ownerp->yd_maxrefs,
                      ownerp->yd_nrefs, sizeof(*ownerp->yd_refs)) < 0)
        return;
    ownerp->yd_refs[ownerp->yd_nrefs++] = target;
}

static void
yc_iff_clean (yc_iff_t *yip)
{
    free(yip->yi_items);
}

static void
yc_def_free (yc_def_t *ydp)
{
    unsigned i;

    for (i = 0; i < ydp->yd_niffs; i++)
        yc_iff_clean(&ydp->yd_iffs[i]);
    free(ydp->yd_iffs);
    free(ydp->yd_refs);
    free(ydp->yd_derived);
    free(ydp->yd_name);
    free(ydp);
}

/*
 * Collection: find every definition in the loaded files.
 */
static void
yc_defs_collect_walk (yc_defset_t *dsp, yc_modinfo_t *mip, unsigned modidx,
                      yc_stmt_id_t id)
{
    yc_db_t *dbp = dsp->ds_db;

    for (; !yc_stmt_id_is_null(id); id = yc_stmt_addr(dbp, id)->ys_next) {
        yc_stmt_t *ysp = yc_stmt_addr(dbp, id);
        const char *arg = yc_stmt_arg(dbp, ysp);
        yc_stmt_t *pp = yc_stmt_addr(dbp, ysp->ys_parent);
        int top = yc_is_root(pp);
        yc_dk_t kind;

        for (kind = 0; kind < YDK_COUNT; kind++)
            if (ysp->ys_kw == yc_dk_kws[kind])
                break;

        if (arg && kind < YDK_COUNT
                && (top || kind == YDK_TYPEDEF || kind == YDK_GROUPING))
            yc_defs_new(dsp, mip, modidx, id, kind, arg, !top);

        yc_defs_collect_walk(dsp, mip, modidx, ysp->ys_child);
    }
}

static void
yc_defs_collect (yc_defset_t *dsp)
{
    yc_modset_t *msp = dsp->ds_msp;
    unsigned i;

    for (i = 0; i < msp->yms_count; i++) {
        yc_modinfo_t *mip = msp->yms_mods[i];

        if (mip->ymi_flags & YMF_ERROR)
            continue;
        yc_defs_collect_walk(dsp, mip, i,
                             yc_stmt_addr(dsp->ds_db, mip->ymi_root)->ys_child);
    }

    dsp->ds_bystmt = calloc(dsp->ds_count ?: 1, sizeof(*dsp->ds_bystmt));
    dsp->ds_top = calloc(dsp->ds_count ?: 1, sizeof(*dsp->ds_top));
    if (dsp->ds_bystmt == NULL || dsp->ds_top == NULL) {
        free(dsp->ds_bystmt);
        free(dsp->ds_top);
        dsp->ds_bystmt = dsp->ds_top = NULL;
        dsp->ds_count = 0;
        return;
    }

    for (i = 0; i < dsp->ds_count; i++) {
        yc_def_t *ydp = dsp->ds_all[i];

        dsp->ds_bystmt[i] = ydp;
        if (!ydp->yd_scoped)
            dsp->ds_top[dsp->ds_ntop++] = ydp;
    }

    qsort(dsp->ds_bystmt, dsp->ds_count, sizeof(*dsp->ds_bystmt),
          yc_def_cmp_stmt);
    qsort(dsp->ds_top, dsp->ds_ntop, sizeof(*dsp->ds_top), yc_def_cmp_top);
}

/*
 * Scope checks (RFC 7950 5.5): a name is defined once per scope and
 * may not hide a definition of an enclosing scope.
 */
static void
yc_defs_where (yc_defset_t *dsp, yc_def_t *ydp, yc_def_t *other,
               char *buf, size_t len)
{
    yc_stmt_t *ysp = yc_stmt_addr(dsp->ds_db, other->yd_stmt);

    if (other->yd_mod == ydp->yd_mod)
        snprintf(buf, len, "line %u", ysp->ys_loc.nsl_line);
    else
        snprintf(buf, len, "'%s' line %u", other->yd_mod->ymi_name,
                 ysp->ys_loc.nsl_line);
}

static void
yc_defs_scope_check (yc_defset_t *dsp)
{
    yc_db_t *dbp = dsp->ds_db;
    unsigned i;
    char buf[300];

    /* Top level: unique across the module and its submodules */
    for (i = 1; i < dsp->ds_ntop; i++) {
        yc_def_t *prev = dsp->ds_top[i - 1];
        yc_def_t *ydp = dsp->ds_top[i];

        if (prev->yd_fam != ydp->yd_fam || prev->yd_kind != ydp->yd_kind
                || strcmp(prev->yd_name, ydp->yd_name) != 0)
            continue;

        /* Compare with the first of the group */
        unsigned first = i - 1;
        while (first > 0 && dsp->ds_top[first - 1]->yd_fam == ydp->yd_fam
               && dsp->ds_top[first - 1]->yd_kind == ydp->yd_kind
               && strcmp(dsp->ds_top[first - 1]->yd_name, ydp->yd_name) == 0)
            first -= 1;

        yc_defs_where(dsp, ydp, dsp->ds_top[first], buf, sizeof(buf));
        yc_load_diag(ydp->yd_mod, YC_DIAG_ERROR, dbp, ydp->yd_stmt,
                     "duplicate %s '%s' (already defined at %s)",
                     yc_dk_names[ydp->yd_kind], ydp->yd_name, buf);
    }

    for (i = 0; i < dsp->ds_count; i++) {
        yc_def_t *ydp = dsp->ds_all[i];
        yc_stmt_t *ysp = yc_stmt_addr(dbp, ydp->yd_stmt);
        yc_kw_t kw = yc_dk_kws[ydp->yd_kind];
        yc_stmt_id_t aid;
        int reported = 0;

        if (ydp->yd_kind == YDK_TYPEDEF && yc_builtin_find(ydp->yd_name))
            yc_load_diag(ydp->yd_mod, YC_DIAG_ERROR, dbp, ydp->yd_stmt,
                         "typedef '%s' has the name of a built-in type",
                         ydp->yd_name);

        if (!ydp->yd_scoped)
            continue;

        for (aid = ysp->ys_parent; !yc_stmt_id_is_null(aid); ) {
            yc_stmt_t *ap = yc_stmt_addr(dbp, aid);
            yc_stmt_id_t cid;

            if (yc_is_root(ap))
                break;

            for (cid = ap->ys_child; !yc_stmt_id_is_null(cid);
                 cid = yc_stmt_addr(dbp, cid)->ys_next) {
                yc_stmt_t *cp = yc_stmt_addr(dbp, cid);
                const char *carg = yc_stmt_arg(dbp, cp);
                yc_def_t *other;

                if (cp->ys_kw != kw || carg == NULL
                        || strcmp(carg, ydp->yd_name) != 0
                        || YC_SNUM(cid) == YC_SNUM(ydp->yd_stmt))
                    continue;

                other = yc_defs_by_stmt(dsp, cid);
                if (other == NULL)
                    continue;

                yc_defs_where(dsp, ydp, other, buf, sizeof(buf));
                if (YC_SNUM(aid) == YC_SNUM(ysp->ys_parent)) {
                    /* Same scope: report the later one only */
                    if (YC_SNUM(cid) < YC_SNUM(ydp->yd_stmt))
                        yc_load_diag(ydp->yd_mod, YC_DIAG_ERROR, dbp,
                                     ydp->yd_stmt, "duplicate %s '%s' "
                                     "(already defined at %s)",
                                     yc_dk_names[ydp->yd_kind],
                                     ydp->yd_name, buf);
                } else {
                    yc_load_diag(ydp->yd_mod, YC_DIAG_ERROR, dbp,
                                 ydp->yd_stmt, "%s '%s' hides the one "
                                 "defined at %s", yc_dk_names[ydp->yd_kind],
                                 ydp->yd_name, buf);
                    reported = 1;
                    break;
                }
            }

            if (reported)
                break;
            aid = ap->ys_parent;
        }

        yc_def_t *top = yc_defs_find_top(dsp, ydp->yd_fam, ydp->yd_kind,
                                         ydp->yd_name);
        if (top && !reported) {
            yc_defs_where(dsp, ydp, top, buf, sizeof(buf));
            yc_load_diag(ydp->yd_mod, YC_DIAG_ERROR, dbp, ydp->yd_stmt,
                         "%s '%s' hides the one defined at %s",
                         yc_dk_names[ydp->yd_kind], ydp->yd_name, buf);
        }
    }
}

/*
 * Reference resolution
 */

/* Did the import with this prefix fail?  It was reported already. */
static int
yc_defs_import_failed (yc_defset_t *dsp, yc_modinfo_t *mip, const char *pfx)
{
    yc_db_t *dbp = dsp->ds_db;
    yc_stmt_id_t id = yc_stmt_addr(dbp, mip->ymi_root)->ys_child;

    for (; !yc_stmt_id_is_null(id); id = yc_stmt_addr(dbp, id)->ys_next) {
        const char *arg;

        if (yc_stmt_addr(dbp, id)->ys_kw != YC_KW_IMPORT)
            continue;
        arg = yc_load_child_arg(dbp, id, YC_KW_PREFIX);
        if (arg && strcmp(arg, pfx) == 0)
            return 1;
    }

    return 0;
}

/* Has any file of the module had errors, so definitions may be missing? */
static int
yc_defs_fam_error (yc_defset_t *dsp, yc_modinfo_t *fam)
{
    yc_modset_t *msp = dsp->ds_msp;
    unsigned i;

    for (i = 0; i < msp->yms_count; i++)
        if ((msp->yms_mods[i]->ymi_flags & YMF_ERROR)
                && yc_fam(msp->yms_mods[i]) == fam)
            return 1;

    return 0;
}

yc_def_t *
yc_defs_lookup (yc_defset_t *dsp, yc_modinfo_t *mip, yc_stmt_id_t from,
                yc_dk_t kind, const char *text)
{
    yc_db_t *dbp = dsp->ds_db;
    const char *colon = strchr(text, ':');
    const char *name = text;
    yc_modinfo_t *target = mip;
    yc_def_t *ydp;

    if (colon) {
        char pfx[128];
        size_t plen = colon - text;

        name = colon + 1;
        if (plen >= sizeof(pfx))
            plen = sizeof(pfx) - 1;
        memcpy(pfx, text, plen);
        pfx[plen] = '\0';

        target = yc_load_prefix_mod(mip, pfx);
        if (target == NULL) {
            if (!yc_defs_import_failed(dsp, mip, pfx))
                yc_load_diag(mip, YC_DIAG_ERROR, dbp, from,
                             "unknown prefix '%s' in %s '%s'", pfx,
                             yc_dk_names[kind], text);
            return NULL;
        }
    }

    /* Typedefs and groupings of enclosing scopes come first */
    if (target == mip && (kind == YDK_TYPEDEF || kind == YDK_GROUPING)) {
        yc_stmt_id_t aid = yc_stmt_addr(dbp, from)->ys_parent;

        while (!yc_stmt_id_is_null(aid)) {
            yc_stmt_t *ap = yc_stmt_addr(dbp, aid);
            yc_stmt_id_t cid;

            if (yc_is_root(ap))
                break;

            for (cid = ap->ys_child; !yc_stmt_id_is_null(cid);
                 cid = yc_stmt_addr(dbp, cid)->ys_next) {
                yc_stmt_t *cp = yc_stmt_addr(dbp, cid);
                const char *carg = yc_stmt_arg(dbp, cp);

                if (cp->ys_kw == yc_dk_kws[kind] && carg
                        && strcmp(carg, name) == 0)
                    return yc_defs_by_stmt(dsp, cid);
            }

            aid = ap->ys_parent;
        }
    }

    ydp = yc_defs_find_top(dsp, yc_fam(target), kind, name);
    if (ydp == NULL) {
        if (!(target->ymi_flags & YMF_ERROR)
                && !yc_defs_fam_error(dsp, yc_fam(target)))
            yc_load_diag(mip, YC_DIAG_ERROR, dbp, from,
                         "%s '%s' not found%s%s", yc_dk_names[kind], text,
                         target == mip ? "" : " in module ",
                         target == mip ? "" : yc_fam(target)->ymi_name);
        return NULL;
    }

    /* A file sees its own module's definitions only through includes */
    if (target == mip && ydp->yd_mod != mip
            && !yc_modset_sees(dsp->ds_msp, mip, ydp->yd_mod)) {
        yc_load_diag(mip, YC_DIAG_ERROR, dbp, from,
                     "%s '%s' is defined in '%s', which is not included",
                     yc_dk_names[kind], text, ydp->yd_mod->ymi_name);
        return NULL;
    }

    return ydp;
}

/*
 * Status check (RFC 7950 7.21.2): a definition may not refer to one
 * that is less current.  Inside one module that is an error; across
 * modules it is a warning.
 */
static void
yc_defs_status_check (yc_defset_t *dsp, yc_modinfo_t *mip, yc_stmt_id_t from,
                      const yc_def_t *target)
{
    yc_db_t *dbp = dsp->ds_db;
    int fs = yc_stmt_status(dbp, from);

    if (target->yd_status <= fs)
        return;

    yc_load_diag(mip, yc_fam(mip) == target->yd_fam
                 ? YC_DIAG_ERROR : YC_DIAG_WARNING, dbp, from,
                 "%s '%s' refers to %s %s '%s'",
                 yc_status_names[fs],
                 yc_stmt_keyword(dbp, yc_stmt_addr(dbp, from)),
                 yc_status_names[target->yd_status],
                 yc_dk_names[target->yd_kind], target->yd_name);
}

/* The typedef or grouping a statement is part of, or NULL */
static yc_def_t *
yc_defs_owner (yc_defset_t *dsp, yc_stmt_id_t id, yc_kw_t kw, int via_type)
{
    yc_db_t *dbp = dsp->ds_db;

    id = yc_stmt_addr(dbp, id)->ys_parent;
    while (!yc_stmt_id_is_null(id)) {
        yc_stmt_t *ysp = yc_stmt_addr(dbp, id);

        if (ysp->ys_kw == kw)
            return yc_defs_by_stmt(dsp, id);
        if (via_type && ysp->ys_kw != YC_KW_TYPE)
            return NULL;
        id = ysp->ys_parent;
    }

    return NULL;
}

/*
 * if-feature expressions: expr = term ("or" term)*, term = factor
 * ("and" factor)*, factor = "not" factor | "(" expr ")" | feature.
 * The result is a postfix list.
 */
#define YC_IFF_DEPTH 64

typedef struct yc_ifp_s {
    yc_defset_t *ifp_ds;
    yc_modinfo_t *ifp_mod;
    yc_stmt_id_t ifp_stmt;
    yc_def_t *ifp_owner;	/* Feature or identity holding it, or NULL */
    const char *ifp_cp;
    yc_iff_t *ifp_out;
    int ifp_depth;
    int ifp_failed;
} yc_ifp_t;

static void
yc_iff_emit (yc_ifp_t *ifp, int op, yc_def_t *feat)
{
    yc_iff_t *yip = ifp->ifp_out;

    if (yc_array_grow((void **) &yip->yi_items, &yip->yi_max, yip->yi_count,
                      sizeof(*yip->yi_items)) < 0) {
        ifp->ifp_failed = 1;
        return;
    }

    yip->yi_items[yip->yi_count].yii_op = op;
    yip->yi_items[yip->yi_count].yii_feat = feat;
    yip->yi_count += 1;
}

static void
yc_iff_error (yc_ifp_t *ifp, const char *what, const char *at)
{
    if (ifp->ifp_failed)
        return;
    ifp->ifp_failed = 1;

    if (at && *at)
        yc_load_diag(ifp->ifp_mod, YC_DIAG_ERROR, ifp->ifp_ds->ds_db,
                     ifp->ifp_stmt, "if-feature: %s near '%.20s'", what, at);
    else
        yc_load_diag(ifp->ifp_mod, YC_DIAG_ERROR, ifp->ifp_ds->ds_db,
                     ifp->ifp_stmt, "if-feature: %s at end of expression",
                     what);
}

static void
yc_iff_skip (yc_ifp_t *ifp)
{
    while (isspace((unsigned char) *ifp->ifp_cp))
        ifp->ifp_cp += 1;
}

/* Return the length of the word at the cursor (0 if none) */
static size_t
yc_iff_word (yc_ifp_t *ifp)
{
    const char *cp = ifp->ifp_cp;

    while (*cp && !isspace((unsigned char) *cp) && *cp != '(' && *cp != ')')
        cp += 1;
    return cp - ifp->ifp_cp;
}

static int
yc_iff_is (yc_ifp_t *ifp, const char *kw)
{
    size_t len = yc_iff_word(ifp);

    return len == strlen(kw) && strncmp(ifp->ifp_cp, kw, len) == 0;
}

static void
yc_iff_expr (yc_ifp_t *ifp);

static void
yc_iff_factor (yc_ifp_t *ifp)
{
    yc_iff_skip(ifp);
    if (ifp->ifp_failed)
        return;

    if (*ifp->ifp_cp == '(') {
        if (++ifp->ifp_depth > YC_IFF_DEPTH) {
            yc_iff_error(ifp, "expression is nested too deeply", NULL);
            return;
        }
        ifp->ifp_cp += 1;
        yc_iff_expr(ifp);
        yc_iff_skip(ifp);
        if (ifp->ifp_failed)
            return;
        if (*ifp->ifp_cp != ')') {
            yc_iff_error(ifp, "missing ')'", ifp->ifp_cp);
            return;
        }
        ifp->ifp_cp += 1;
        ifp->ifp_depth -= 1;
        return;
    }

    if (yc_iff_is(ifp, "not")) {
        ifp->ifp_cp += 3;
        if (!isspace((unsigned char) *ifp->ifp_cp)
                && *ifp->ifp_cp != '(') {
            yc_iff_error(ifp, "'not' needs a following space",
                         ifp->ifp_cp);
            return;
        }
        if (++ifp->ifp_depth > YC_IFF_DEPTH) {
            yc_iff_error(ifp, "expression is nested too deeply", NULL);
            return;
        }
        yc_iff_factor(ifp);
        ifp->ifp_depth -= 1;
        yc_iff_emit(ifp, YII_NOT, NULL);
        return;
    }

    size_t len = yc_iff_word(ifp);
    if (len == 0 || yc_iff_is(ifp, "and") || yc_iff_is(ifp, "or")) {
        yc_iff_error(ifp, "feature name expected", ifp->ifp_cp);
        return;
    }

    char *name = strndup(ifp->ifp_cp, len);
    if (name == NULL) {
        ifp->ifp_failed = 1;
        return;
    }
    ifp->ifp_cp += len;

    yc_def_t *feat = yc_defs_lookup(ifp->ifp_ds, ifp->ifp_mod, ifp->ifp_stmt,
                                    YDK_FEATURE, name);
    free(name);
    if (feat == NULL) {
        ifp->ifp_failed = 1;
        return;
    }

    yc_defs_status_check(ifp->ifp_ds, ifp->ifp_mod, ifp->ifp_stmt, feat);
    if (ifp->ifp_owner && ifp->ifp_owner->yd_kind == YDK_FEATURE)
        yc_def_add_ref(ifp->ifp_owner, feat);
    yc_iff_emit(ifp, YII_FEAT, feat);
}

static void
yc_iff_term (yc_ifp_t *ifp)
{
    yc_iff_factor(ifp);
    for (;;) {
        yc_iff_skip(ifp);
        if (ifp->ifp_failed || !yc_iff_is(ifp, "and"))
            return;
        ifp->ifp_cp += 3;
        yc_iff_factor(ifp);
        yc_iff_emit(ifp, YII_AND, NULL);
    }
}

static void
yc_iff_expr (yc_ifp_t *ifp)
{
    yc_iff_term(ifp);
    for (;;) {
        yc_iff_skip(ifp);
        if (ifp->ifp_failed || !yc_iff_is(ifp, "or"))
            return;
        ifp->ifp_cp += 2;
        yc_iff_term(ifp);
        yc_iff_emit(ifp, YII_OR, NULL);
    }
}

static void
yc_defs_note_iff (yc_defset_t *dsp, yc_stmt_id_t id, yc_iff_t *expr);

/*
 * Compile one if-feature statement.  If "owner" is a feature or an
 * identity the expression is kept there, and its features become
 * dependencies of the owner.
 */
static void
yc_defs_if_feature (yc_defset_t *dsp, yc_modinfo_t *mip, yc_stmt_id_t id,
                    yc_def_t *owner)
{
    yc_db_t *dbp = dsp->ds_db;
    const char *text = yc_stmt_arg(dbp, yc_stmt_addr(dbp, id));
    yc_iff_t expr = { NULL, 0, 0 };
    yc_ifp_t ifp;

    if (text == NULL)
        return;

    memset(&ifp, 0, sizeof(ifp));
    ifp.ifp_ds = dsp;
    ifp.ifp_mod = mip;
    ifp.ifp_stmt = id;
    ifp.ifp_owner = owner;
    ifp.ifp_cp = text;
    ifp.ifp_out = &expr;

    yc_iff_expr(&ifp);
    yc_iff_skip(&ifp);
    if (!ifp.ifp_failed && *ifp.ifp_cp)
        yc_iff_error(&ifp, "unexpected text", ifp.ifp_cp);

    if (ifp.ifp_failed) {
        yc_iff_clean(&expr);
        return;
    }

    if (owner == NULL) {
        yc_defs_note_iff(dsp, id, &expr);
        return;
    }

    if (yc_array_grow((void **) &owner->yd_iffs, &owner->yd_maxiffs,
                      owner->yd_niffs, sizeof(*owner->yd_iffs)) < 0) {
        yc_iff_clean(&expr);
        return;
    }
    owner->yd_iffs[owner->yd_niffs++] = expr;
}

/* Evaluate a compiled expression */
static int
yc_iff_eval (const yc_iff_t *yip, int (*featp)(yc_def_t *), unsigned *errp)
{
    int stack[YC_IFF_DEPTH * 4];
    unsigned sp = 0, i;

    for (i = 0; i < yip->yi_count; i++) {
        const yc_iff_item_t *yii = &yip->yi_items[i];

        switch (yii->yii_op) {
        case YII_FEAT:
            if (sp >= sizeof(stack) / sizeof(*stack)) {
                *errp += 1;
                return 0;
            }
            stack[sp++] = featp(yii->yii_feat);
            break;

        case YII_NOT:
            if (sp < 1) {
                *errp += 1;
                return 0;
            }
            stack[sp - 1] = !stack[sp - 1];
            break;

        case YII_AND:
        case YII_OR:
            if (sp < 2) {
                *errp += 1;
                return 0;
            }
            sp -= 1;
            stack[sp - 1] = yii->yii_op == YII_AND
                ? (stack[sp - 1] && stack[sp])
                : (stack[sp - 1] || stack[sp]);
            break;
        }
    }

    return sp == 1 ? stack[0] : 0;
}

/*
 * Resolutions of type and base statements, kept in statement order
 * (the walk visits statements in order) so later phases can find the
 * typedef or identity a statement named without resolving it again.
 */
static void
yc_defs_note_resolved (yc_defset_t *dsp, yc_stmt_id_t id, yc_def_t *ydp)
{
    if (yc_array_grow((void **) &dsp->ds_res, &dsp->ds_resmax,
                      dsp->ds_nres, sizeof(*dsp->ds_res)) < 0)
        return;

    dsp->ds_res[dsp->ds_nres].yr_stmt = id;
    dsp->ds_res[dsp->ds_nres].yr_def = ydp;
    dsp->ds_nres += 1;
}

yc_def_t *
yc_defs_resolved (yc_defset_t *dsp, yc_stmt_id_t id)
{
    unsigned lo = 0, hi = dsp->ds_nres;

    while (lo < hi) {
        unsigned mid = lo + (hi - lo) / 2;
        uint32_t num = YC_SNUM(dsp->ds_res[mid].yr_stmt);

        if (num == YC_SNUM(id))
            return dsp->ds_res[mid].yr_def;
        if (num < YC_SNUM(id))
            lo = mid + 1;
        else
            hi = mid;
    }

    return NULL;
}

/*
 * The if-feature expressions of statements that are not features or
 * identities (enum, bit and so on), keyed by the statement holding
 * them.  The expression is taken over by the list.
 */
static void
yc_defs_note_iff (yc_defset_t *dsp, yc_stmt_id_t id, yc_iff_t *expr)
{
    yc_db_t *dbp = dsp->ds_db;

    if (yc_array_grow((void **) &dsp->ds_sif, &dsp->ds_sifmax,
                      dsp->ds_nsif, sizeof(*dsp->ds_sif)) < 0) {
        yc_iff_clean(expr);
        return;
    }

    dsp->ds_sif[dsp->ds_nsif].ysi_owner = yc_stmt_addr(dbp, id)->ys_parent;
    dsp->ds_sif[dsp->ds_nsif].ysi_expr = *expr;
    dsp->ds_nsif += 1;
}

static int
yc_defs_feat_state (yc_def_t *ydp)
{
    return ydp->yd_enabled;
}

/* Do all the if-feature expressions of a statement hold? */
int
yc_defs_stmt_enabled (yc_defset_t *dsp, yc_stmt_id_t id)
{
    unsigned i, errs = 0;

    for (i = 0; i < dsp->ds_nsif; i++)
        if (YC_SNUM(dsp->ds_sif[i].ysi_owner) == YC_SNUM(id)
                && !yc_iff_eval(&dsp->ds_sif[i].ysi_expr,
                                yc_defs_feat_state, &errs))
            return 0;

    return 1;
}

/* Find a top-level definition of a module (or its submodules), quietly */
yc_def_t *
yc_defs_find (yc_defset_t *dsp, yc_modinfo_t *mip, yc_dk_t kind,
              const char *name)
{
    return yc_defs_find_top(dsp, yc_fam(mip), kind, name);
}

yc_modinfo_t *
yc_defs_family (yc_modinfo_t *mip)
{
    return yc_fam(mip);
}

/*
 * Feature selection ("-F module:feat1,feat2")
 */
void
yc_modset_add_features (yc_modset_t *msp, const char *spec)
{
    yc_strlist_add(&msp->yms_features, spec);
}

static yc_fsel_t *
yc_defs_sel_find (yc_defset_t *dsp, const char *module, int create)
{
    unsigned i;

    for (i = 0; i < dsp->ds_nsel; i++)
        if (strcmp(dsp->ds_sel[i].yfs_module, module) == 0)
            return &dsp->ds_sel[i];

    if (!create || yc_array_grow((void **) &dsp->ds_sel, &dsp->ds_selmax,
                                 dsp->ds_nsel, sizeof(*dsp->ds_sel)) < 0)
        return NULL;

    yc_fsel_t *yfp = &dsp->ds_sel[dsp->ds_nsel];
    memset(yfp, 0, sizeof(*yfp));
    yfp->yfs_module = strdup(module);
    if (yfp->yfs_module == NULL)
        return NULL;
    dsp->ds_nsel += 1;
    return yfp;
}

static void
yc_defs_sel_parse (yc_defset_t *dsp)
{
    yc_modset_t *msp = dsp->ds_msp;
    unsigned i, j;

    for (i = 0; i < msp->yms_features.ysl_count; i++) {
        char *spec = strdup(msp->yms_features.ysl_items[i]);
        char *colon = spec ? strchr(spec, ':') : NULL;
        yc_fsel_t *yfp;
        char *cp, *save = NULL;

        if (spec == NULL)
            continue;
        if (colon == NULL) {
            yc_diag_add(&msp->yms_diag, YC_DIAG_ERROR, 0, 0,
                        "-F '%s': expected module:feature,...", spec);
            free(spec);
            continue;
        }
        *colon++ = '\0';

        /* The module must be loaded */
        for (j = 0; j < msp->yms_count; j++)
            if (!(msp->yms_mods[j]->ymi_flags & YMF_SUBMODULE)
                    && strcmp(msp->yms_mods[j]->ymi_name, spec) == 0)
                break;
        if (j == msp->yms_count)
            yc_diag_add_id(&msp->yms_diag, YC_DIAG_WARNING,
                           YC_MSG_FEATURE_SEL, 0, 0, "-F: module '%s' is not loaded", spec);

        yfp = yc_defs_sel_find(dsp, spec, 1);
        for (cp = strtok_r(colon, ",", &save); yfp && cp;
             cp = strtok_r(NULL, ",", &save)) {
            if (yc_array_grow((void **) &yfp->yfs_feats, &yfp->yfs_max,
                              yfp->yfs_count, sizeof(*yfp->yfs_feats)) < 0)
                break;
            yfp->yfs_feats[yfp->yfs_count] = strdup(cp);
            if (yfp->yfs_feats[yfp->yfs_count])
                yfp->yfs_count += 1;

            if (j < msp->yms_count
                    && yc_defs_find_top(dsp, msp->yms_mods[j], YDK_FEATURE,
                                        cp) == NULL)
                yc_diag_add_id(&msp->yms_diag, YC_DIAG_WARNING,
                               YC_MSG_FEATURE_SEL, 0, 0, "-F: feature '%s' is not defined in '%s'", cp,
                            spec);
        }

        free(spec);
    }
}

static int
yc_defs_selected (yc_defset_t *dsp, const yc_def_t *ydp)
{
    yc_fsel_t *yfp = yc_defs_sel_find(dsp, ydp->yd_fam->ymi_name, 0);
    unsigned i;

    if (yfp == NULL)
        return 1;

    for (i = 0; i < yfp->yfs_count; i++)
        if (strcmp(yfp->yfs_feats[i], ydp->yd_name) == 0)
            return 1;

    return 0;
}

/* Is a feature enabled: selected, and its own if-features hold? */
static int
yc_defs_feature_enabled (yc_def_t *ydp);

static yc_defset_t *yc_defs_cur;

static int
yc_defs_eval_all (yc_def_t *ydp)
{
    unsigned i, errs = 0;
    int on = 1;

    for (i = 0; i < ydp->yd_niffs; i++)
        if (!yc_iff_eval(&ydp->yd_iffs[i], yc_defs_feature_enabled, &errs))
            on = 0;

    return on;
}

static int
yc_defs_feature_enabled (yc_def_t *ydp)
{
    if (ydp->yd_eval == 2)
        return ydp->yd_enabled;
    if (ydp->yd_eval == 1)
        return 0;		/* A cycle; reported elsewhere */

    ydp->yd_eval = 1;
    ydp->yd_enabled = yc_defs_selected(yc_defs_cur, ydp)
        && yc_defs_eval_all(ydp);
    ydp->yd_eval = 2;
    return ydp->yd_enabled;
}

/*
 * Reference cycles: a depth-first walk of each kind's dependencies.
 */
static void
yc_defs_cycle_walk (yc_defset_t *dsp, yc_def_t *ydp)
{
    unsigned i, j;

    ydp->yd_color = 1;
    if (yc_array_grow((void **) &dsp->ds_stack, &dsp->ds_stack_max,
                      dsp->ds_depth, sizeof(*dsp->ds_stack)) < 0)
        return;
    dsp->ds_stack[dsp->ds_depth++] = ydp;

    for (i = 0; i < ydp->yd_nrefs; i++) {
        yc_def_t *next = ydp->yd_refs[i];

        if (next->yd_color == 0) {
            yc_defs_cycle_walk(dsp, next);
            continue;
        }
        if (next->yd_color != 1)
            continue;

        /* Back to a definition on the path: list the cycle */
        char list[1024];
        size_t len = 0;

        list[0] = '\0';
        for (j = 0; j < dsp->ds_depth; j++)
            if (dsp->ds_stack[j] == next)
                break;
        for (; j < dsp->ds_depth; j++) {
            dsp->ds_stack[j]->yd_cycle = 1;
            if (len < sizeof(list))
                len += snprintf(list + len, sizeof(list) - len, "%s -> ",
                                dsp->ds_stack[j]->yd_name);
        }
        if (len < sizeof(list))
            snprintf(list + len, sizeof(list) - len, "%s", next->yd_name);

        yc_load_diag(next->yd_mod, YC_DIAG_ERROR, dsp->ds_db, next->yd_stmt,
                     "%s '%s' refers to itself: %s",
                     yc_dk_names[next->yd_kind], next->yd_name, list);
    }

    dsp->ds_depth -= 1;
    ydp->yd_color = 2;
}

static void
yc_defs_cycles (yc_defset_t *dsp)
{
    unsigned i;

    for (i = 0; i < dsp->ds_count; i++)
        if (dsp->ds_all[i]->yd_color == 0)
            yc_defs_cycle_walk(dsp, dsp->ds_all[i]);
}

/*
 * The resolution walk: every statement that names a definition.
 */
static void
yc_defs_extension (yc_defset_t *dsp, yc_modinfo_t *mip, yc_stmt_id_t id)
{
    yc_db_t *dbp = dsp->ds_db;
    yc_stmt_t *ysp = yc_stmt_addr(dbp, id);
    const char *keyword = yc_stmt_keyword(dbp, ysp);
    yc_def_t *ydp = yc_defs_lookup(dsp, mip, id, YDK_EXTENSION, keyword);
    int needs, has;

    if (ydp == NULL)
        return;

    needs = !yc_stmt_id_is_null(yc_load_child(dbp, ydp->yd_stmt,
                                              YC_KW_ARGUMENT));
    has = yc_stmt_arg(dbp, ysp) != NULL;

    if (needs && !has)
        yc_load_diag(mip, YC_DIAG_ERROR, dbp, id,
                     "extension '%s' needs an argument", keyword);
    else if (!needs && has)
        yc_load_diag(mip, YC_DIAG_ERROR, dbp, id,
                     "extension '%s' takes no argument", keyword);
}

static void
yc_defs_type (yc_defset_t *dsp, yc_modinfo_t *mip, yc_stmt_id_t id)
{
    yc_db_t *dbp = dsp->ds_db;
    yc_stmt_t *ysp = yc_stmt_addr(dbp, id);
    const char *name = yc_stmt_arg(dbp, ysp);
    yc_def_t *owner = yc_defs_owner(dsp, id, YC_KW_TYPEDEF, 1);
    int direct = owner && YC_SNUM(ysp->ys_parent) == YC_SNUM(owner->yd_stmt);
    const char *builtin;
    yc_def_t *ydp;

    if (name == NULL)
        return;

    builtin = strchr(name, ':') ? NULL : yc_builtin_find(name);
    if (builtin) {
        if (direct)
            owner->yd_builtin = builtin;
        return;
    }

    ydp = yc_defs_lookup(dsp, mip, id, YDK_TYPEDEF, name);
    if (ydp == NULL)
        return;

    yc_defs_note_resolved(dsp, id, ydp);
    yc_defs_status_check(dsp, mip, id, ydp);
    yc_def_add_ref(owner, ydp);
    if (direct)
        owner->yd_parent = ydp;
}

static void
yc_defs_visit (yc_defset_t *dsp, yc_modinfo_t *mip, yc_stmt_id_t id)
{
    yc_db_t *dbp = dsp->ds_db;
    yc_stmt_t *ysp = yc_stmt_addr(dbp, id);
    const char *arg = yc_stmt_arg(dbp, ysp);
    yc_def_t *ydp, *owner;

    switch (ysp->ys_kw) {
    case YC_KW_EXT:
        yc_defs_extension(dsp, mip, id);
        break;

    case YC_KW_TYPE:
        yc_defs_type(dsp, mip, id);
        break;

    case YC_KW_USES:
        if (arg == NULL)
            break;
        ydp = yc_defs_lookup(dsp, mip, id, YDK_GROUPING, arg);
        if (ydp) {
            yc_defs_note_resolved(dsp, id, ydp);
            yc_defs_status_check(dsp, mip, id, ydp);
            yc_def_add_ref(yc_defs_owner(dsp, id, YC_KW_GROUPING, 0), ydp);
        }
        break;

    case YC_KW_BASE:
        if (arg == NULL)
            break;
        ydp = yc_defs_lookup(dsp, mip, id, YDK_IDENTITY, arg);
        if (ydp == NULL)
            break;
        yc_defs_note_resolved(dsp, id, ydp);
        yc_defs_status_check(dsp, mip, id, ydp);
        owner = yc_defs_by_stmt(dsp, ysp->ys_parent);
        if (owner && owner->yd_kind == YDK_IDENTITY)
            yc_def_add_ref(owner, ydp);
        break;

    case YC_KW_IF_FEATURE:
        owner = yc_defs_by_stmt(dsp, ysp->ys_parent);
        if (owner && owner->yd_kind != YDK_FEATURE
                && owner->yd_kind != YDK_IDENTITY)
            owner = NULL;
        yc_defs_if_feature(dsp, mip, id, owner);
        break;

    default:
        break;
    }
}

static void
yc_defs_resolve_walk (yc_defset_t *dsp, yc_modinfo_t *mip, yc_stmt_id_t id)
{
    yc_db_t *dbp = dsp->ds_db;

    for (; !yc_stmt_id_is_null(id); id = yc_stmt_addr(dbp, id)->ys_next) {
        yc_defs_visit(dsp, mip, id);
        yc_defs_resolve_walk(dsp, mip, yc_stmt_addr(dbp, id)->ys_child);
    }
}

/*
 * Identities: a bit per identity, and for each the set of identities
 * derived from it, directly or not.  Disabled identities are never
 * members of a set.
 */
static void
yc_defs_derived_sets (yc_defset_t *dsp)
{
    unsigned i, words, n = 0;
    uint8_t *seen;
    yc_def_t **stack;

    for (i = 0; i < dsp->ds_count; i++)
        if (dsp->ds_all[i]->yd_kind == YDK_IDENTITY)
            n += 1;
    if (n == 0)
        return;

    dsp->ds_idents = calloc(n, sizeof(*dsp->ds_idents));
    seen = calloc(n, 1);
    stack = calloc(n, sizeof(*stack));
    words = (n + 63) / 64;
    if (dsp->ds_idents == NULL || seen == NULL || stack == NULL) {
        free(seen);
        free(stack);
        return;
    }

    for (i = 0; i < dsp->ds_count; i++) {
        yc_def_t *ydp = dsp->ds_all[i];

        if (ydp->yd_kind != YDK_IDENTITY)
            continue;
        ydp->yd_index = dsp->ds_nident;
        ydp->yd_derived = calloc(words, sizeof(uint64_t));
        dsp->ds_idents[dsp->ds_nident++] = ydp;
        ydp->yd_enabled = yc_defs_eval_all(ydp);
    }

    for (i = 0; i < n; i++) {
        yc_def_t *ydp = dsp->ds_idents[i];
        unsigned sp = 0, j;

        if (!ydp->yd_enabled)
            continue;

        memset(seen, 0, n);
        seen[i] = 1;
        stack[sp++] = ydp;

        while (sp > 0) {
            yc_def_t *cur = stack[--sp];

            for (j = 0; j < cur->yd_nrefs; j++) {
                yc_def_t *base = cur->yd_refs[j];

                if (seen[base->yd_index])
                    continue;
                seen[base->yd_index] = 1;
                if (base->yd_derived)
                    base->yd_derived[i / 64] |= (uint64_t) 1 << (i % 64);
                stack[sp++] = base;
            }
        }
    }

    free(seen);
    free(stack);
}

int
yc_defs_derived (const yc_def_t *base, const yc_def_t *id, int orself)
{
    if (base == id)
        return orself;
    if (base->yd_derived == NULL)
        return 0;
    return (base->yd_derived[id->yd_index / 64]
            >> (id->yd_index % 64)) & 1;
}

/*
 * The driver
 */
void
yc_defs_run (yc_modset_t *msp)
{
    yc_defset_t *dsp = calloc(1, sizeof(*dsp));
    unsigned i;

    if (dsp == NULL)
        return;

    msp->yms_defs = dsp;
    dsp->ds_msp = msp;
    dsp->ds_db = msp->yms_db;
    yc_defs_cur = dsp;

    yc_defs_collect(dsp);
    yc_defs_scope_check(dsp);
    yc_defs_sel_parse(dsp);

    for (i = 0; i < msp->yms_count; i++) {
        yc_modinfo_t *mip = msp->yms_mods[i];

        if (!(mip->ymi_flags & YMF_ERROR))
            yc_defs_resolve_walk(dsp, mip,
                         yc_stmt_addr(dsp->ds_db, mip->ymi_root)->ys_child);
    }

    yc_defs_cycles(dsp);

    for (i = 0; i < dsp->ds_count; i++)
        if (dsp->ds_all[i]->yd_kind == YDK_FEATURE)
            yc_defs_feature_enabled(dsp->ds_all[i]);

    yc_defs_derived_sets(dsp);
    yc_defs_cur = NULL;
}

void
yc_defs_free (yc_modset_t *msp)
{
    yc_defset_t *dsp = msp->yms_defs;
    unsigned i, j;

    if (dsp == NULL)
        return;

    for (i = 0; i < dsp->ds_count; i++)
        yc_def_free(dsp->ds_all[i]);
    for (i = 0; i < dsp->ds_nsel; i++) {
        for (j = 0; j < dsp->ds_sel[i].yfs_count; j++)
            free(dsp->ds_sel[i].yfs_feats[j]);
        free(dsp->ds_sel[i].yfs_feats);
        free(dsp->ds_sel[i].yfs_module);
    }

    for (i = 0; i < dsp->ds_nsif; i++)
        yc_iff_clean(&dsp->ds_sif[i].ysi_expr);
    free(dsp->ds_sif);
    free(dsp->ds_res);
    free(dsp->ds_sel);
    free(dsp->ds_all);
    free(dsp->ds_top);
    free(dsp->ds_bystmt);
    free(dsp->ds_idents);
    free(dsp->ds_stack);
    free(dsp);
    msp->yms_defs = NULL;
}

/*
 * Dump (--dump-defs): what was found in each implemented module.
 */
#define YC_DUMP_BUF 2048

/* Append text to a bounded buffer */
static void
yc_dump_cat (char *buf, const char *str)
{
    size_t len = strlen(buf);

    if (len < YC_DUMP_BUF - 1)
        snprintf(buf + len, YC_DUMP_BUF - len, "%s", str);
}

/* Print an expression, fully parenthesized */
static void
yc_dump_iff (const yc_iff_t *yip, char *out)
{
    char *stack[YC_IFF_DEPTH * 4];
    unsigned sp = 0, i;

    out[0] = '\0';
    for (i = 0; i < yip->yi_count; i++) {
        const yc_iff_item_t *yii = &yip->yi_items[i];
        char *text = calloc(1, YC_DUMP_BUF);

        if (text == NULL || sp >= sizeof(stack) / sizeof(*stack))
            break;

        if (yii->yii_op == YII_FEAT) {
            yc_dump_cat(text, yii->yii_feat->yd_fam->ymi_name);
            yc_dump_cat(text, ":");
            yc_dump_cat(text, yii->yii_feat->yd_name);
        } else if (yii->yii_op == YII_NOT && sp >= 1) {
            yc_dump_cat(text, "(not ");
            yc_dump_cat(text, stack[sp - 1]);
            yc_dump_cat(text, ")");
            free(stack[--sp]);
        } else if (sp >= 2) {
            yc_dump_cat(text, "(");
            yc_dump_cat(text, stack[sp - 2]);
            yc_dump_cat(text, yii->yii_op == YII_AND ? " and " : " or ");
            yc_dump_cat(text, stack[sp - 1]);
            yc_dump_cat(text, ")");
            free(stack[--sp]);
            free(stack[--sp]);
        }
        stack[sp++] = text;
    }

    if (sp == 1)
        yc_dump_cat(out, stack[0]);
    while (sp > 0)
        free(stack[--sp]);
}

static void
yc_dump_scope (yc_defset_t *dsp, const yc_def_t *ydp, FILE *fp)
{
    yc_db_t *dbp = dsp->ds_db;
    yc_stmt_id_t aid = yc_stmt_addr(dbp, ydp->yd_stmt)->ys_parent;
    char path[YC_DUMP_BUF];

    path[0] = '\0';
    for (; !yc_stmt_id_is_null(aid); aid = yc_stmt_addr(dbp, aid)->ys_parent) {
        yc_stmt_t *ap = yc_stmt_addr(dbp, aid);
        const char *arg = yc_stmt_arg(dbp, ap);
        char one[300];

        if (yc_is_root(ap))
            break;
        snprintf(one, sizeof(one), "%s%s %s", path[0] ? " in " : "",
                 yc_stmt_keyword(dbp, ap), arg ?: "");
        /* Outer scopes are appended after inner ones */
        yc_dump_cat(path, one);
    }

    if (path[0])
        fprintf(fp, " (%s)", path);
}

static void
yc_dump_ref (const yc_def_t *ydp, FILE *fp)
{
    fprintf(fp, "%s:%s", ydp->yd_fam->ymi_name, ydp->yd_name);
}

static void
yc_dump_def (yc_defset_t *dsp, const yc_def_t *ydp, FILE *fp)
{
    unsigned i, j;
    char expr[YC_DUMP_BUF];
    yc_db_t *dbp = dsp->ds_db;

    fprintf(fp, "    %s %s", yc_dk_names[ydp->yd_kind], ydp->yd_name);
    if (ydp->yd_scoped)
        yc_dump_scope(dsp, ydp, fp);
    if (ydp->yd_status != YC_STATUS_CURRENT)
        fprintf(fp, " [%s]", yc_status_names[ydp->yd_status]);

    switch (ydp->yd_kind) {
    case YDK_TYPEDEF:
        if (ydp->yd_builtin)
            fprintf(fp, ": %s", ydp->yd_builtin);
        else if (ydp->yd_parent) {
            fprintf(fp, ": ");
            yc_dump_ref(ydp->yd_parent, fp);
        }
        break;

    case YDK_FEATURE:
        fprintf(fp, ": %s", ydp->yd_enabled ? "enabled" : "disabled");
        break;

    case YDK_IDENTITY:
        if (!ydp->yd_enabled)
            fprintf(fp, ": disabled");
        break;

    case YDK_EXTENSION: {
        yc_stmt_id_t aid = yc_load_child(dbp, ydp->yd_stmt, YC_KW_ARGUMENT);

        if (!yc_stmt_id_is_null(aid)) {
            const char *yin = yc_load_child_arg(dbp, aid, YC_KW_YIN_ELEMENT);

            fprintf(fp, ": argument %s%s",
                    yc_stmt_arg(dbp, yc_stmt_addr(dbp, aid)) ?: "?",
                    yin && strcmp(yin, "true") == 0 ? " (yin-element)" : "");
        }
        break;
    }

    default:
        break;
    }
    fprintf(fp, "\n");

    for (i = 0; i < ydp->yd_niffs; i++) {
        yc_dump_iff(&ydp->yd_iffs[i], expr);
        fprintf(fp, "        if-feature: %s\n", expr);
    }

    if (ydp->yd_kind == YDK_IDENTITY) {
        for (i = 0; i < ydp->yd_nrefs; i++) {
            fprintf(fp, "        base: ");
            yc_dump_ref(ydp->yd_refs[i], fp);
            fprintf(fp, "\n");
        }

        int any = 0;
        for (j = 0; j < dsp->ds_nident; j++) {
            if (dsp->ds_idents[j] == ydp || !yc_defs_derived(ydp,
                                                    dsp->ds_idents[j], 0))
                continue;
            fprintf(fp, "%s", any ? ", " : "        derived: ");
            yc_dump_ref(dsp->ds_idents[j], fp);
            any = 1;
        }
        if (any)
            fprintf(fp, "\n");
    }
}

void
yc_defs_dump (yc_modset_t *msp, FILE *fp)
{
    yc_defset_t *dsp = msp->yms_defs;
    unsigned i, j;
    char buf[256];

    if (dsp == NULL)
        return;

    for (i = 0; i < msp->yms_count; i++) {
        yc_modinfo_t *mip = msp->yms_mods[i];
        int printed = 0;

        if ((mip->ymi_flags & YMF_ERROR) || !(mip->ymi_flags & YMF_IMPLEMENTED))
            continue;

        /* In statement order, which is the order of the table */
        for (j = 0; j < dsp->ds_count; j++) {
            yc_def_t *ydp = dsp->ds_bystmt[j];

            if (ydp->yd_mod != mip)
                continue;
            if (!printed) {
                if (mip->ymi_revision)
                    snprintf(buf, sizeof(buf), "%s@%s", mip->ymi_name,
                             mip->ymi_revision);
                else
                    snprintf(buf, sizeof(buf), "%s", mip->ymi_name);
                fprintf(fp, "%s %s\n", (mip->ymi_flags & YMF_SUBMODULE)
                        ? "submodule" : "module", buf);
                printed = 1;
            }
            yc_dump_def(dsp, ydp, fp);
        }
    }
}
