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
 * The schema store.  After a module set has been built and checked,
 * yc_store_write() flattens the in-process schema (nodes, types,
 * identities, features, expressions, leafref targets) into the db
 * tables, and yc_store_dump() prints a db opened read-only.  The
 * info header is finished last, so a db that was not completed is
 * refused when opened.
 */

#include <stdlib.h>
#include <string.h>

#include "slaxconfig.h"
#include "yc_int.h"
#include "yc_defs.h"
#include "yc_build.h"
#include "yc_store.h"

/* The id number of a table entry, and an id made from a number */
#define YC_NUM(_prefix, _id) pa_fixed_atom_of(_prefix##_atom_of(_id))

/*
 * A map from a pointer to an id number, for turning the in-process
 * structures into table entries.  Open addressing; the number 0 means
 * "not found" since atom numbers start at 1.
 */
typedef struct yc_pmap_ent_s {
    const void *ype_key;
    uint32_t ype_num;
} yc_pmap_ent_t;

typedef struct yc_pmap_s {
    yc_pmap_ent_t *ypm_ents;
    unsigned ypm_count;
    unsigned ypm_max;		/* Power of two, or zero */
} yc_pmap_t;

static unsigned
yc_pmap_slot (const void *key, unsigned max)
{
    uintptr_t val = (uintptr_t) key;

    val ^= val >> 17;
    val *= 0x9e3779b1u;
    return (unsigned) (val >> 4) & (max - 1);
}

static uint32_t
yc_pmap_get (yc_pmap_t *ypmp, const void *key)
{
    if (ypmp->ypm_max == 0 || key == NULL)
        return 0;

    for (unsigned i = yc_pmap_slot(key, ypmp->ypm_max); ;
            i = (i + 1) & (ypmp->ypm_max - 1)) {
        if (ypmp->ypm_ents[i].ype_key == key)
            return ypmp->ypm_ents[i].ype_num;
        if (ypmp->ypm_ents[i].ype_key == NULL)
            return 0;
    }
}

static int
yc_pmap_put (yc_pmap_t *ypmp, const void *key, uint32_t num)
{
    if (ypmp->ypm_count * 2 >= ypmp->ypm_max) {
        yc_pmap_t old = *ypmp;
        unsigned max = old.ypm_max ? old.ypm_max * 2 : 256;

        ypmp->ypm_ents = calloc(max, sizeof(*ypmp->ypm_ents));
        if (ypmp->ypm_ents == NULL) {
            *ypmp = old;
            return -1;
        }
        ypmp->ypm_max = max;
        ypmp->ypm_count = 0;

        for (unsigned i = 0; i < old.ypm_max; i++)
            if (old.ypm_ents[i].ype_key)
                (void) yc_pmap_put(ypmp, old.ypm_ents[i].ype_key,
                                   old.ypm_ents[i].ype_num);
        free(old.ypm_ents);
    }

    unsigned i = yc_pmap_slot(key, ypmp->ypm_max);
    while (ypmp->ypm_ents[i].ype_key)
        i = (i + 1) & (ypmp->ypm_max - 1);

    ypmp->ypm_ents[i].ype_key = key;
    ypmp->ypm_ents[i].ype_num = num;
    ypmp->ypm_count += 1;
    return 0;
}

static void
yc_pmap_clean (yc_pmap_t *ypmp)
{
    free(ypmp->ypm_ents);
    memset(ypmp, 0, sizeof(*ypmp));
}

/* A list of 32-bit values under construction */
typedef struct yc_u32s_s {
    uint32_t *yus_items;
    unsigned yus_count;
    unsigned yus_max;
} yc_u32s_t;

static void
yc_u32s_add (yc_u32s_t *yusp, uint32_t val)
{
    if (yc_array_grow((void **) &yusp->yus_items, &yusp->yus_max,
                      yusp->yus_count, sizeof(*yusp->yus_items)) < 0)
        return;

    yusp->yus_items[yusp->yus_count++] = val;
}

/* Store a list in the db, and empty it */
static yc_list_id_t
yc_u32s_store (yc_db_t *dbp, yc_u32s_t *yusp)
{
    yc_list_id_t id = yc_list_id_null_atom();

    if (yusp->yus_count) {
        size_t len = (yusp->yus_count + 1) * sizeof(uint32_t);
        pa_arb_atom_t atom = pa_arb_alloc(dbp->yd_list, len);
        uint32_t *words = pa_arb_atom_addr(dbp->yd_list, atom);

        if (words) {
            words[0] = yusp->yus_count;
            memcpy(words + 1, yusp->yus_items,
                   yusp->yus_count * sizeof(*words));
            id = yc_list_id(pa_arb_atom_of(atom));
        }
    }

    free(yusp->yus_items);
    memset(yusp, 0, sizeof(*yusp));
    return id;
}

typedef struct yc_xctx_s {
    yc_modset_t *xc_msp;
    yc_db_t *xc_db;
    yc_defset_t *xc_defs;
    yc_pmap_t xc_snodes;	/* yc_snode_t -> snode id */
    yc_pmap_t xc_types;		/* yc_type_t -> type id */
    yc_pmap_t xc_defmap;	/* yc_def_t -> ident or feature id */
    yc_pmap_t xc_pats;		/* yc_pat_t -> pattern id */
    yc_u32s_t xc_idents;	/* Ident ids, in creation order */
    yc_u32s_t xc_features;	/* Feature ids */
    unsigned xc_snode_count;
    int xc_failed;
} yc_xctx_t;

static pa_arb_atom_t
yc_xtext (yc_xctx_t *xcp, const char *str)
{
    if (str == NULL)
        return pa_arb_null_atom();

    return pa_arb_alloc_string(xcp->xc_db->yd_work->nw_textpool, str);
}

static nus_name_id_t
yc_xname (yc_xctx_t *xcp, const char *str)
{
    if (str == NULL || *str == '\0')
        return nus_name_id_null_atom();

    return nus_namepool_atom(xcp->xc_db->yd_work, str, TRUE);
}

static yc_module_id_t
yc_xmodule (yc_modinfo_t *mip)
{
    return mip ? mip->ymi_id : yc_module_id_null_atom();
}

static yc_snode_id_t
yc_xsnode_id (yc_xctx_t *xcp, const yc_snode_t *snp)
{
    return yc_snode_id(yc_pmap_get(&xcp->xc_snodes, snp));
}

static yc_ident_id_t
yc_xident_id (yc_xctx_t *xcp, const yc_def_t *dp)
{
    return yc_ident_id(yc_pmap_get(&xcp->xc_defmap, dp));
}

static yc_type_id_t yc_xtype (yc_xctx_t *xcp, yc_type_t *tp);

/* Write the table entry for a type, and what it refers to */
static void
yc_xtype_fill (yc_xctx_t *xcp, yc_type_t *tp, yc_type_rec_t *trp)
{
    yc_db_t *dbp = xcp->xc_db;
    yc_u32s_t list = { 0 };

    trp->yt_bt = tp->yt_bt;
    trp->yt_flags = tp->yt_flags & ~YTF_BUSY;
    trp->yt_fdigits = tp->yt_fdigits;
    trp->yt_stmt = tp->yt_stmt;
    trp->yt_lim_text = yc_xtext(xcp, tp->yt_lim_text);
    trp->yt_lim_msg = yc_xtext(xcp, tp->yt_lim_msg);
    trp->yt_lim_tag = yc_xtext(xcp, tp->yt_lim_tag);
    trp->yt_path = yc_xtext(xcp, tp->yt_path);

    if (tp->yt_def) {
        trp->yt_name = yc_xname(xcp, tp->yt_def->yd_name);
        trp->yt_module = yc_xmodule(tp->yt_def->yd_mod);
    }

    if (tp->yt_parent)
        trp->yt_parent = yc_xtype(xcp, tp->yt_parent);

    for (unsigned i = 0; i < tp->yt_seg_count; i++) {
        yc_range_id_t rid;
        yc_range_t *rp = yc_range_alloc(dbp, &rid);

        if (rp == NULL)
            continue;
        rp->yr_lo = tp->yt_segs[i].ysg_lo.yn_mag;
        rp->yr_lo_neg = tp->yt_segs[i].ysg_lo.yn_neg ? 1 : 0;
        rp->yr_hi = tp->yt_segs[i].ysg_hi.yn_mag;
        rp->yr_hi_neg = tp->yt_segs[i].ysg_hi.yn_neg ? 1 : 0;
        yc_u32s_add(&list, YC_NUM(yc_range_id, rid));
    }
    trp->yt_ranges = yc_u32s_store(dbp, &list);

    for (unsigned i = 0; i < tp->yt_pat_count; i++) {
        yc_pat_t *pp = tp->yt_pats[i];
        uint32_t num = yc_pmap_get(&xcp->xc_pats, pp);

        if (num == 0) {
            yc_pattern_id_t pid;
            yc_pattern_t *ptp = yc_pattern_alloc(dbp, &pid);

            if (ptp == NULL)
                continue;
            ptp->ypt_text = yc_xtext(xcp, pp->ypt_text);
            ptp->ypt_msg = yc_xtext(xcp, pp->ypt_msg);
            ptp->ypt_tag = yc_xtext(xcp, pp->ypt_tag);
            ptp->ypt_invert = pp->ypt_invert ? 1 : 0;
            ptp->ypt_stmt = pp->ypt_stmt;
            num = YC_NUM(yc_pattern_id, pid);
            (void) yc_pmap_put(&xcp->xc_pats, pp, num);
        }
        yc_u32s_add(&list, num);
    }
    trp->yt_patterns = yc_u32s_store(dbp, &list);

    for (unsigned i = 0; i < tp->yt_enum_count; i++) {
        yc_enum_id_t eid;
        yc_enum_rec_t *erp = yc_enum_rec_alloc(dbp, &eid);

        if (erp == NULL)
            continue;
        erp->yen_name = yc_xname(xcp, tp->yt_enums[i].yen_name);
        erp->yen_value = tp->yt_enums[i].yen_value;
        erp->yen_status = tp->yt_enums[i].yen_status;
        erp->yen_disabled = tp->yt_enums[i].yen_disabled;
        erp->yen_stmt = tp->yt_enums[i].yen_stmt;
        yc_u32s_add(&list, YC_NUM(yc_enum_id, eid));
    }
    trp->yt_enums = yc_u32s_store(dbp, &list);

    for (unsigned i = 0; i < tp->yt_member_count; i++) {
        yc_type_id_t mid = yc_xtype(xcp, tp->yt_members[i]);

        yc_u32s_add(&list, YC_NUM(yc_type_id, mid));
    }
    trp->yt_members = yc_u32s_store(dbp, &list);

    for (unsigned i = 0; i < tp->yt_base_count; i++)
        yc_u32s_add(&list, YC_NUM(yc_ident_id,
                                  yc_xident_id(xcp, tp->yt_bases[i])));
    trp->yt_bases = yc_u32s_store(dbp, &list);
}

/*
 * Return the id of a type, writing it (and the types it is built
 * from) on first use.  The id is recorded before the contents so a
 * type that refers back to itself ends.
 */
static yc_type_id_t
yc_xtype (yc_xctx_t *xcp, yc_type_t *tp)
{
    yc_type_id_t id;

    if (tp == NULL)
        return yc_type_id_null_atom();

    uint32_t num = yc_pmap_get(&xcp->xc_types, tp);
    if (num)
        return yc_type_id(num);

    yc_type_rec_t *trp = yc_type_rec_alloc(xcp->xc_db, &id);
    if (trp == NULL) {
        xcp->xc_failed = TRUE;
        return yc_type_id_null_atom();
    }

    (void) yc_pmap_put(&xcp->xc_types, tp, YC_NUM(yc_type_id, id));

    /* The table may move when it grows, so fetch the address again */
    yc_type_rec_t rec = { 0 };
    yc_xtype_fill(xcp, tp, &rec);
    trp = yc_type_rec_addr(xcp->xc_db, id);
    *trp = rec;
    return id;
}

/*
 * Make an entry for every identity and feature, which the types and
 * nodes refer to.  The derived sets are filled in once all of the
 * identities have ids.
 */
static void
yc_xdefs (yc_xctx_t *xcp)
{
    yc_db_t *dbp = xcp->xc_db;
    yc_defset_t *dsp = xcp->xc_defs;

    if (dsp == NULL)
        return;

    for (unsigned i = 0; i < dsp->ds_count; i++) {
        yc_def_t *dp = dsp->ds_all[i];

        if (dp->yd_kind == YDK_IDENTITY) {
            yc_ident_id_t id;
            yc_ident_t *ip = yc_ident_alloc(dbp, &id);

            if (ip == NULL)
                continue;
            ip->yii_name = yc_xname(xcp, dp->yd_name);
            ip->yii_module = yc_xmodule(dp->yd_mod);
            ip->yii_status = dp->yd_status;
            ip->yii_disabled = dp->yd_enabled ? 0 : 1;
            ip->yii_index = dp->yd_index;
            ip->yii_stmt = dp->yd_stmt;
            (void) yc_pmap_put(&xcp->xc_defmap, dp, YC_NUM(yc_ident_id, id));
            yc_u32s_add(&xcp->xc_idents, YC_NUM(yc_ident_id, id));

        } else if (dp->yd_kind == YDK_FEATURE) {
            yc_feature_id_t id;
            yc_feature_t *fp = yc_feature_alloc(dbp, &id);

            if (fp == NULL)
                continue;
            fp->yfe_name = yc_xname(xcp, dp->yd_name);
            fp->yfe_module = yc_xmodule(dp->yd_mod);
            fp->yfe_status = dp->yd_status;
            fp->yfe_enabled = dp->yd_enabled ? 1 : 0;
            fp->yfe_stmt = dp->yd_stmt;
            (void) yc_pmap_put(&xcp->xc_defmap, dp, YC_NUM(yc_feature_id, id));
            yc_u32s_add(&xcp->xc_features, YC_NUM(yc_feature_id, id));

        } else if (dp->yd_kind == YDK_EXTENSION) {
            yc_ext_id_t id;
            yc_ext_t *ep = yc_ext_alloc(dbp, &id);

            if (ep == NULL)
                continue;
            ep->yet_name = yc_xname(xcp, dp->yd_name);
            ep->yet_module = yc_xmodule(dp->yd_mod);
            ep->yet_stmt = dp->yd_stmt;

            yc_stmt_id_t aid = yc_load_child(dbp, dp->yd_stmt,
                                             YC_KW_ARGUMENT);
            if (!yc_stmt_id_is_null(aid)) {
                ep->yet_arg = yc_xname(xcp, yc_stmt_arg(dbp,
                                              yc_stmt_addr(dbp, aid)));
                const char *yin = yc_load_child_arg(dbp, aid,
                                                    YC_KW_YIN_ELEMENT);
                ep->yet_yin_element = yin && strcmp(yin, "true") == 0;
            }
        }
    }

    /* Bases come from the dependencies; derived sets from the bitmaps */
    for (unsigned i = 0; i < dsp->ds_nident; i++) {
        yc_def_t *dp = dsp->ds_idents[i];
        yc_ident_t *ip = yc_ident_addr(dbp, yc_xident_id(xcp, dp));
        yc_u32s_t list = { 0 };

        if (ip == NULL)
            continue;

        for (unsigned j = 0; j < dp->yd_nrefs; j++)
            if (dp->yd_refs[j]->yd_kind == YDK_IDENTITY)
                yc_u32s_add(&list, YC_NUM(yc_ident_id,
                                  yc_xident_id(xcp, dp->yd_refs[j])));
        ip->yii_bases = yc_u32s_store(dbp, &list);

        for (unsigned j = 0; j < dsp->ds_nident; j++)
            if (yc_defs_derived(dp, dsp->ds_idents[j], FALSE))
                yc_u32s_add(&list, YC_NUM(yc_ident_id,
                                  yc_xident_id(xcp, dsp->ds_idents[j])));

        ip = yc_ident_addr(dbp, yc_xident_id(xcp, dp));
        ip->yii_derived = yc_u32s_store(dbp, &list);
    }
}

/* Give every node of a tree an id, so the nodes can refer to each other */
static void
yc_xsnode_alloc (yc_xctx_t *xcp, yc_snode_t *snp)
{
    for ( ; snp; snp = snp->ysn_next) {
        yc_snode_id_t id;

        if (yc_snode_rec_alloc(xcp->xc_db, &id) == NULL) {
            xcp->xc_failed = TRUE;
            return;
        }

        (void) yc_pmap_put(&xcp->xc_snodes, snp, YC_NUM(yc_snode_id, id));
        xcp->xc_snode_count += 1;
        yc_xsnode_alloc(xcp, snp->ysn_child);
    }
}

static yc_expr_id_t
yc_xexpr (yc_xctx_t *xcp, yc_snode_t *snp, const yc_sexpr_t *sep, int kind)
{
    yc_db_t *dbp = xcp->xc_db;
    yc_expr_id_t id;
    yc_expr_t *xp = yc_expr_alloc(dbp, &id);

    if (xp == NULL)
        return yc_expr_id_null_atom();

    xp->yx_kind = kind;
    xp->yx_ctx = sep->yse_ctx;
    xp->yx_reach = sep->yse_reach;
    xp->yx_bad = sep->yse_bad;
    xp->yx_stmt = sep->yse_stmt;
    xp->yx_module = yc_xmodule(snp->ysn_module);
    xp->yx_owner = yc_xsnode_id(xcp, snp);
    xp->yx_ctx_node = yc_xsnode_id(xcp, sep->yse_ctx_node);
    xp->yx_canon = yc_xtext(xcp, sep->yse_canon);

    if (!yc_stmt_id_is_null(sep->yse_stmt)) {
        xp->yx_text = yc_xtext(xcp, yc_stmt_arg(dbp,
                                   yc_stmt_addr(dbp, sep->yse_stmt)));
        xp->yx_msg = yc_xtext(xcp, yc_load_child_arg(dbp, sep->yse_stmt,
                                                 YC_KW_ERROR_MESSAGE));
        xp->yx_tag = yc_xtext(xcp, yc_load_child_arg(dbp, sep->yse_stmt,
                                                 YC_KW_ERROR_APP_TAG));
        xp->yx_desc = yc_xtext(xcp, yc_load_child_arg(dbp, sep->yse_stmt,
                                                  YC_KW_DESCRIPTION));
    }

    return id;
}

/* Fill the table entry of a node, and then those of its subtree */
static void
yc_xsnode_fill (yc_xctx_t *xcp, yc_snode_t *snp)
{
    yc_db_t *dbp = xcp->xc_db;

    for ( ; snp; snp = snp->ysn_next) {
        yc_snode_id_t id = yc_xsnode_id(xcp, snp);
        yc_snode_rec_t rec = { 0 };
        yc_u32s_t list = { 0 };

        rec.ysn_kind = snp->ysn_kind;
        rec.ysn_status = snp->ysn_status;
        rec.ysn_cfg = snp->ysn_cfg;
        rec.ysn_flags = snp->ysn_flags;
        rec.ysn_module = yc_xmodule(snp->ysn_module);
        rec.ysn_name = yc_xname(xcp, snp->ysn_name);
        rec.ysn_parent = yc_xsnode_id(xcp, snp->ysn_parent);
        rec.ysn_dparent = yc_xsnode_id(xcp, snp->ysn_dparent);
        rec.ysn_child = yc_xsnode_id(xcp, snp->ysn_child);
        rec.ysn_next = yc_xsnode_id(xcp, snp->ysn_next);
        rec.ysn_min = snp->ysn_min;
        rec.ysn_max = snp->ysn_max;
        rec.ysn_default_case = yc_xname(xcp, snp->ysn_default_case);
        rec.ysn_units = yc_xname(xcp, snp->ysn_units);
        rec.ysn_stmt = snp->ysn_stmt;
        rec.ysn_use = snp->ysn_use;

        if (snp->ysn_type)
            rec.ysn_type = yc_xtype(xcp, snp->ysn_type);
        if (snp->ysn_eff_type)
            rec.ysn_eff_type = yc_xtype(xcp, snp->ysn_eff_type);

        for (unsigned i = 0; i < snp->ysn_defaults.ysl_count; i++) {
            pa_arb_atom_t atom = yc_xtext(xcp, snp->ysn_defaults.ysl_items[i]);

            yc_u32s_add(&list, pa_arb_atom_of(atom));
        }
        rec.ysn_defaults = yc_u32s_store(dbp, &list);

        for (unsigned i = 0; i < snp->ysn_key_count; i++)
            yc_u32s_add(&list, YC_NUM(yc_snode_id,
                                  yc_xsnode_id(xcp, snp->ysn_keys[i])));
        rec.ysn_keys = yc_u32s_store(dbp, &list);

        yc_u32s_t outer = { 0 };
        for (unsigned i = 0; i < snp->ysn_unique_count; i++) {
            const yc_snode_set_t *ssp = &snp->ysn_unique_sets[i];

            for (unsigned j = 0; j < ssp->yss_count; j++)
                yc_u32s_add(&list, YC_NUM(yc_snode_id,
                                  yc_xsnode_id(xcp, ssp->yss_nodes[j])));
            yc_list_id_t inner = yc_u32s_store(dbp, &list);

            yc_u32s_add(&outer, yc_list_id_atom_of(inner));
        }
        rec.ysn_uniques = yc_u32s_store(dbp, &outer);

        for (unsigned i = 0; i < snp->ysn_must_count; i++) {
            yc_expr_id_t xid = yc_xexpr(xcp, snp, &snp->ysn_musts[i],
                                        YC_EK_MUST);

            yc_u32s_add(&list, YC_NUM(yc_expr_id, xid));
        }
        rec.ysn_musts = yc_u32s_store(dbp, &list);

        for (unsigned i = 0; i < snp->ysn_when_count; i++) {
            yc_expr_id_t xid = yc_xexpr(xcp, snp, &snp->ysn_whens[i],
                                        YC_EK_WHEN);

            yc_u32s_add(&list, YC_NUM(yc_expr_id, xid));
        }
        rec.ysn_whens = yc_u32s_store(dbp, &list);

        for (unsigned i = 0; i < snp->ysn_lref_count; i++) {
            yc_lref_id_t lid;
            yc_lref_rec_t *lrp = yc_lref_rec_alloc(dbp, &lid);

            if (lrp == NULL)
                continue;
            lrp->ylr_leaf = id;
            lrp->ylr_type = yc_xtype(xcp, snp->ysn_lrefs[i].ylr_type);
            lrp->ylr_target = yc_xsnode_id(xcp, snp->ysn_lrefs[i].ylr_target);
            lrp->ylr_require = snp->ysn_lrefs[i].ylr_type
                && (snp->ysn_lrefs[i].ylr_type->yt_flags
                    & YTF_REQUIRE_INSTANCE) ? 1 : 0;
            yc_u32s_add(&list, YC_NUM(yc_lref_id, lid));
        }
        rec.ysn_lrefs = yc_u32s_store(dbp, &list);

        yc_snode_rec_t *srp = yc_snode_rec_addr(dbp, id);
        *srp = rec;

        yc_xsnode_fill(xcp, snp->ysn_child);
    }
}

static void
yc_xannots (yc_xctx_t *xcp, yc_u32s_t *listp)
{
    unsigned count = 0;
    const yc_annot_t *aps = yc_build_annots(xcp->xc_msp, &count);

    for (unsigned i = 0; i < count; i++) {
        yc_extinst_id_t id;
        yc_extinst_t *eip = yc_extinst_alloc(xcp->xc_db, &id);

        if (eip == NULL)
            continue;
        eip->yei_arg = yc_xtext(xcp, aps[i].yan_name);
        eip->yei_stmt = aps[i].yan_stmt;
        eip->yei_module = yc_xmodule(aps[i].yan_module);
        eip->yei_type = yc_xtype(xcp, aps[i].yan_type);
        yc_u32s_add(listp, YC_NUM(yc_extinst_id, id));
    }
}

/*
 * Return a digest of which features are enabled, so a db can be
 * compared with the features a caller expects.  FNV-1a over the
 * module name, feature name and state of each feature.
 */
static uint64_t
yc_xdigest (yc_xctx_t *xcp)
{
    uint64_t hash = 0xcbf29ce484222325ULL;
    yc_defset_t *dsp = xcp->xc_defs;

    for (unsigned i = 0; dsp && i < dsp->ds_count; i++) {
        const yc_def_t *dp = dsp->ds_all[i];

        if (dp->yd_kind != YDK_FEATURE)
            continue;

        const char *strs[2] = { dp->yd_mod ? dp->yd_mod->ymi_name : "",
                                dp->yd_name };
        for (int j = 0; j < 2; j++) {
            for (const char *cp = strs[j]; *cp; cp++) {
                hash ^= (unsigned char) *cp;
                hash *= 0x100000001b3ULL;
            }
            hash ^= 0xff;
            hash *= 0x100000001b3ULL;
        }
        hash ^= dp->yd_enabled ? 1 : 0;
        hash *= 0x100000001b3ULL;
    }

    return hash;
}

/*
 * Write the compiled schema of a module set to its db.  The header
 * is filled in last, with the magic number and the complete state
 * as the final stores.  Return 0 on success.
 */
int
yc_store_write (yc_modset_t *msp)
{
    yc_db_t *dbp = msp->yms_db;
    yc_xctx_t xc = { .xc_msp = msp, .xc_db = dbp, .xc_defs = msp->yms_defs };
    yc_xctx_t *xcp = &xc;
    yc_snode_t *roots[YC_STORE_ROOTS];
    yc_info_t info = { 0 };
    yc_u32s_t list = { 0 };

    if (dbp == NULL || dbp->yd_info == NULL)
        return -1;

    yc_xdefs(xcp);

    for (int i = 0; i < YC_STORE_ROOTS; i++) {
        roots[i] = yc_build_root(msp, YC_SN_ROOT_DATA + i);
        yc_xsnode_alloc(xcp, roots[i]);
    }

    for (int i = 0; i < YC_STORE_ROOTS; i++) {
        /* A root has no siblings; fill only it and its subtree */
        yc_snode_t *next = roots[i] ? roots[i]->ysn_next : NULL;

        if (roots[i]) {
            roots[i]->ysn_next = NULL;
            yc_xsnode_fill(xcp, roots[i]);
            roots[i]->ysn_next = next;
        }
        info.yi_roots[i] = yc_xsnode_id(xcp, roots[i]);
    }

    for (unsigned i = 0; i < msp->yms_count; i++)
        yc_u32s_add(&list, YC_NUM(yc_module_id, msp->yms_mods[i]->ymi_id));
    info.yi_modules = yc_u32s_store(dbp, &list);

    yc_xannots(xcp, &list);
    info.yi_annots = yc_u32s_store(dbp, &list);

    info.yi_idents = yc_u32s_store(dbp, &xc.xc_idents);
    info.yi_features = yc_u32s_store(dbp, &xc.xc_features);
    info.yi_flags = msp->yms_gflags;
    info.yi_digest = yc_xdigest(xcp);
    info.yi_snode_count = xc.xc_snode_count;

    int rc = xc.xc_failed ? -1 : 0;

    yc_pmap_clean(&xc.xc_snodes);
    yc_pmap_clean(&xc.xc_types);
    yc_pmap_clean(&xc.xc_defmap);
    yc_pmap_clean(&xc.xc_pats);

    if (rc < 0)
        return rc;

    /* Everything but the identification, then the identification */
    *dbp->yd_info = info;
    dbp->yd_info->yi_version = YC_STORE_VERSION;
    dbp->yd_info->yi_magic = YC_STORE_MAGIC;
    dbp->yd_info->yi_state = YC_STORE_COMPLETE;
    return 0;
}

/* Find the data child of a node by namespace owner and name */
yc_snode_id_t
yc_store_child (yc_db_t *dbp, yc_snode_id_t dparent, yc_module_id_t module,
                const char *name)
{
    yc_snode_rec_t *pp = yc_snode_rec_addr(dbp, dparent);
    yc_snode_id_t id = pp ? pp->ysn_child : yc_snode_id_null_atom();

    for ( ; !yc_snode_id_is_null(id); ) {
        yc_snode_rec_t *srp = yc_snode_rec_addr(dbp, id);
        const char *sname = yc_db_name(dbp, srp->ysn_name);

        if (srp->ysn_kind != YC_SN_CASE && srp->ysn_kind != YC_SN_CHOICE
                && yc_module_id_atom_of(srp->ysn_module).pfa_atom
                    == yc_module_id_atom_of(module).pfa_atom
                && sname && strcmp(sname, name) == 0)
            return id;

        id = srp->ysn_next;
    }

    return yc_snode_id_null_atom();
}

static const char *
yc_dump_module_name (yc_db_t *dbp, yc_module_id_t mid)
{
    if (yc_module_id_is_null(mid))
        return "-";

    yc_module_t *mp = yc_module_addr(dbp, mid);
    const char *name = mp ? yc_db_name(dbp, mp->ym_name) : NULL;

    return name ? name : "?";
}

static void
yc_dump_type (yc_db_t *dbp, FILE *fp, yc_type_id_t tid)
{
    if (yc_type_id_is_null(tid)) {
        fprintf(fp, "-");
        return;
    }

    yc_type_rec_t *trp = yc_type_rec_addr(dbp, tid);
    const char *tname = yc_db_name(dbp, trp->yt_name);

    if (tname)
        fprintf(fp, "%s:%s/", yc_dump_module_name(dbp, trp->yt_module),
                tname);
    fprintf(fp, "%s", yc_bt_name(trp->yt_bt));
}

static void
yc_dump_num (FILE *fp, uint64_t mag, int neg)
{
    fprintf(fp, "%s%llu", neg ? "-" : "", (unsigned long long) mag);
}

/* Print the restrictions of a type, all read from the db */
static void
yc_dump_type_detail (yc_db_t *dbp, FILE *fp, yc_type_id_t tid)
{
    if (yc_type_id_is_null(tid))
        return;

    yc_type_rec_t *trp = yc_type_rec_addr(dbp, tid);
    unsigned count = yc_list_count(dbp, trp->yt_ranges);
    const uint32_t *items = yc_list_items(dbp, trp->yt_ranges);

    if (trp->yt_fdigits)
        fprintf(fp, " fraction-digits=%u", trp->yt_fdigits);

    /* A lone 0..max segment is the implicit length of a string */
    if (count == 1 && trp->yt_bt == YC_BT_STRING) {
        yc_range_t *rp = yc_range_addr(dbp, yc_range_id(items[0]));

        if (rp->yr_lo == 0 && rp->yr_hi == UINT64_MAX)
            count = 0;
    }

    for (unsigned i = 0; i < count; i++) {
        yc_range_t *rp = yc_range_addr(dbp, yc_range_id(items[i]));

        fprintf(fp, "%s", i ? "|" : " range=");
        yc_dump_num(fp, rp->yr_lo, rp->yr_lo_neg);
        if (rp->yr_lo != rp->yr_hi || rp->yr_lo_neg != rp->yr_hi_neg) {
            fprintf(fp, "..");
            yc_dump_num(fp, rp->yr_hi, rp->yr_hi_neg);
        }
    }

    if (yc_db_text(dbp, trp->yt_lim_text))
        fprintf(fp, " limit=\"%s\"", yc_db_text(dbp, trp->yt_lim_text));

    count = yc_list_count(dbp, trp->yt_patterns);
    items = yc_list_items(dbp, trp->yt_patterns);
    for (unsigned i = 0; i < count; i++) {
        yc_pattern_t *pp = yc_pattern_addr(dbp, yc_pattern_id(items[i]));

        fprintf(fp, " pattern%s=\"%s\"", pp->ypt_invert ? "!" : "",
                yc_db_text(dbp, pp->ypt_text));
    }

    count = yc_list_count(dbp, trp->yt_enums);
    items = yc_list_items(dbp, trp->yt_enums);
    for (unsigned i = 0; i < count; i++) {
        yc_enum_rec_t *erp = yc_enum_rec_addr(dbp, yc_enum_id(items[i]));

        fprintf(fp, " %s=%lld%s", yc_db_name(dbp, erp->yen_name),
                (long long) erp->yen_value,
                erp->yen_disabled ? "(disabled)" : "");
    }

    count = yc_list_count(dbp, trp->yt_bases);
    items = yc_list_items(dbp, trp->yt_bases);
    for (unsigned i = 0; i < count; i++) {
        yc_ident_t *ip = yc_ident_addr(dbp, yc_ident_id(items[i]));

        fprintf(fp, "%s%s:%s", i ? "," : " base=",
                yc_dump_module_name(dbp, ip->yii_module),
                yc_db_name(dbp, ip->yii_name));
    }

    if (yc_db_text(dbp, trp->yt_path))
        fprintf(fp, " path=\"%s\"", yc_db_text(dbp, trp->yt_path));
}

static void
yc_dump_exprs (yc_db_t *dbp, FILE *fp, yc_list_id_t list, const char *tag,
               int depth)
{
    unsigned count = yc_list_count(dbp, list);
    const uint32_t *items = yc_list_items(dbp, list);

    for (unsigned i = 0; i < count; i++) {
        yc_expr_t *xp = yc_expr_addr(dbp, yc_expr_id(items[i]));
        const char *text = yc_db_text(dbp, xp->yx_text);

        fprintf(fp, "  %*s  %s \"%s\"", depth * 2, "", tag, text ? text : "");
        if (yc_db_text(dbp, xp->yx_canon))
            fprintf(fp, " canon=\"%s\"", yc_db_text(dbp, xp->yx_canon));
        if (yc_db_text(dbp, xp->yx_msg))
            fprintf(fp, " message=\"%s\"", yc_db_text(dbp, xp->yx_msg));
        if (yc_db_text(dbp, xp->yx_tag))
            fprintf(fp, " app-tag=\"%s\"", yc_db_text(dbp, xp->yx_tag));
        if (xp->yx_bad)
            fprintf(fp, " bad");
        fprintf(fp, "\n");
    }
}

static void
yc_dump_snode (yc_db_t *dbp, FILE *fp, yc_snode_id_t id, int depth)
{
    for ( ; !yc_snode_id_is_null(id); ) {
        yc_snode_rec_t *srp = yc_snode_rec_addr(dbp, id);
        const char *name = yc_db_name(dbp, srp->ysn_name);

        fprintf(fp, "  %*s%s %s", depth * 2, "",
                yc_sn_name(srp->ysn_kind), name ? name : "-");
        fprintf(fp, " [%s] flags=%#x", yc_dump_module_name(dbp,
                                                     srp->ysn_module),
                srp->ysn_flags);

        if (!yc_type_id_is_null(srp->ysn_type)) {
            fprintf(fp, " type=");
            yc_dump_type(dbp, fp, srp->ysn_type);
            yc_dump_type_detail(dbp, fp, srp->ysn_type);
        }

        unsigned count = yc_list_count(dbp, srp->ysn_keys);
        const uint32_t *items = yc_list_items(dbp, srp->ysn_keys);
        for (unsigned i = 0; i < count; i++) {
            yc_snode_rec_t *krp = yc_snode_rec_addr(dbp, yc_snode_id(items[i]));

            fprintf(fp, "%s%s", i ? " " : " key=",
                    yc_db_name(dbp, krp->ysn_name));
        }

        count = yc_list_count(dbp, srp->ysn_defaults);
        items = yc_list_items(dbp, srp->ysn_defaults);
        for (unsigned i = 0; i < count; i++)
            fprintf(fp, " default=\"%s\"",
                    yc_db_text(dbp, pa_arb_atom(items[i])));

        if (srp->ysn_min || srp->ysn_max)
            fprintf(fp, " elements=%u..%u", srp->ysn_min, srp->ysn_max);

        count = yc_list_count(dbp, srp->ysn_musts);
        if (count)
            fprintf(fp, " musts=%u", count);
        count = yc_list_count(dbp, srp->ysn_whens);
        if (count)
            fprintf(fp, " whens=%u", count);
        count = yc_list_count(dbp, srp->ysn_lrefs);
        items = yc_list_items(dbp, srp->ysn_lrefs);
        for (unsigned i = 0; i < count; i++) {
            yc_lref_rec_t *lrp = yc_lref_rec_addr(dbp, yc_lref_id(items[i]));
            yc_snode_rec_t *trp = yc_snode_rec_addr(dbp, lrp->ylr_target);

            fprintf(fp, " leafref->%s%s", trp ? yc_db_name(dbp, trp->ysn_name)
                                            : "?",
                    lrp->ylr_require ? "" : "(no-require)");
        }

        fprintf(fp, "\n");

        yc_dump_exprs(dbp, fp, srp->ysn_musts, "must", depth);
        yc_dump_exprs(dbp, fp, srp->ysn_whens, "when", depth);

        yc_dump_snode(dbp, fp, srp->ysn_child, depth + 1);
        id = srp->ysn_next;

        /* A root's next link is not part of its tree */
        if (depth == 0)
            break;
    }
}

/*
 * Print the contents of a db: header, modules, the node trees, then
 * identities, features, and expressions.  The order is fixed so the
 * output can be compared.
 */
void
yc_store_dump (yc_db_t *dbp, FILE *fp)
{
    yc_info_t *yip = dbp->yd_info;
    unsigned count;
    const uint32_t *items;

    fprintf(fp, "yangc db: version %u, flags %#x, nodes %u\n",
            yip->yi_version, yip->yi_flags, yip->yi_snode_count);
    fprintf(fp, "feature digest: %016llx\n", (unsigned long long) yip->yi_digest);

    count = yc_list_count(dbp, yip->yi_modules);
    items = yc_list_items(dbp, yip->yi_modules);
    fprintf(fp, "modules: %u\n", count);
    for (unsigned i = 0; i < count; i++) {
        yc_module_t *mp = yc_module_addr(dbp, yc_module_id(items[i]));
        const char *rev = yc_db_name(dbp, mp->ym_revision);

        fprintf(fp, "  %s%s%s%s\n", yc_db_name(dbp, mp->ym_name),
                rev ? "@" : "", rev ? rev : "",
                (mp->ym_flags & YMF_IMPLEMENTED) ? " implemented" : "");
    }

    static const char *root_names[YC_STORE_ROOTS] = {
        "data", "rpc", "notification", "yang-data", "structure",
    };
    for (int i = 0; i < YC_STORE_ROOTS; i++) {
        yc_snode_id_t rid = yip->yi_roots[i];

        if (yc_snode_id_is_null(rid))
            continue;
        fprintf(fp, "%s:\n", root_names[i]);
        yc_dump_snode(dbp, fp, yc_snode_rec_addr(dbp, rid)->ysn_child, 0);
    }

    count = yc_list_count(dbp, yip->yi_annots);
    items = yc_list_items(dbp, yip->yi_annots);
    if (count)
        fprintf(fp, "annotations:\n");
    for (unsigned i = 0; i < count; i++) {
        yc_extinst_t *eip = yc_extinst_addr(dbp, yc_extinst_id(items[i]));

        fprintf(fp, "  %s:%s type=", yc_dump_module_name(dbp, eip->yei_module),
                yc_db_text(dbp, eip->yei_arg));
        yc_dump_type(dbp, fp, eip->yei_type);
        fprintf(fp, "\n");
    }

    fprintf(fp, "identities:\n");
    count = yc_list_count(dbp, yip->yi_idents);
    items = yc_list_items(dbp, yip->yi_idents);
    for (unsigned j = 0; j < count; j++) {
        yc_ident_t *ip = yc_ident_addr(dbp, yc_ident_id(items[j]));

        fprintf(fp, "  %s:%s%s", yc_dump_module_name(dbp, ip->yii_module),
                yc_db_name(dbp, ip->yii_name),
                ip->yii_disabled ? " disabled" : "");

        unsigned dcount = yc_list_count(dbp, ip->yii_derived);
        const uint32_t *ditems = yc_list_items(dbp, ip->yii_derived);
        for (unsigned i = 0; i < dcount; i++) {
            yc_ident_t *dp = yc_ident_addr(dbp, yc_ident_id(ditems[i]));

            fprintf(fp, " %s", yc_db_name(dbp, dp->yii_name));
        }
        fprintf(fp, "\n");
    }

    fprintf(fp, "features:\n");
    count = yc_list_count(dbp, yip->yi_features);
    items = yc_list_items(dbp, yip->yi_features);
    for (unsigned j = 0; j < count; j++) {
        yc_feature_t *ffp = yc_feature_addr(dbp, yc_feature_id(items[j]));

        fprintf(fp, "  %s:%s %s\n", yc_dump_module_name(dbp, ffp->yfe_module),
                yc_db_name(dbp, ffp->yfe_name),
                ffp->yfe_enabled ? "on" : "off");
    }
}
