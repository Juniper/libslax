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
 * Types for the validator: yc_type_t built from the schema db, and
 * the identityref check against the db's identity table.
 */

#include <stdlib.h>
#include <string.h>

#include "yc_vint.h"
#include <libxml/xmlregexp.h>

static yc_type_t *yc_vtype_build (yc_valid_t *vh, uint32_t tnum);

static char *
yc_vt_dup (const char *s)
{
    return s ? strdup(s) : NULL;
}

/* Grow the by-number cache to hold "tnum" */
static int
yc_vtype_room (yc_valid_t *vh, uint32_t tnum)
{
    if (tnum < vh->yv_type_max)
        return 0;

    unsigned nmax = tnum + 64;
    yc_type_t **np = realloc(vh->yv_types, nmax * sizeof(*np));

    if (np == NULL)
        return -1;

    memset(np + vh->yv_type_max, 0, (nmax - vh->yv_type_max) * sizeof(*np));
    vh->yv_types = np;
    vh->yv_type_max = nmax;
    return 0;
}

/*
 * Build the in-process type for a table entry.  The entry is put in
 * the cache before its members, so the table's cycles end.
 */
static yc_type_t *
yc_vtype_build (yc_valid_t *vh, uint32_t tnum)
{
    yc_db_t *dbp = vh->yv_db;
    yc_type_rec_t *trp = yc_type_rec_addr(dbp, yc_type_id(tnum));
    yc_type_t *tp;

    if (trp == NULL || yc_vtype_room(vh, tnum) < 0)
        return NULL;
    if (vh->yv_types[tnum])
        return vh->yv_types[tnum];

    tp = calloc(1, sizeof(*tp));
    if (tp == NULL)
        return NULL;
    vh->yv_types[tnum] = tp;

    tp->yt_bt = trp->yt_bt;
    tp->yt_flags = trp->yt_flags;
    tp->yt_fdigits = trp->yt_fdigits;
    tp->yt_dbid = tnum;
    tp->yt_lim_text = yc_vt_dup(yc_db_text(dbp, trp->yt_lim_text));
    tp->yt_lim_msg = yc_vt_dup(yc_db_text(dbp, trp->yt_lim_msg));
    tp->yt_lim_tag = yc_vt_dup(yc_db_text(dbp, trp->yt_lim_tag));
    tp->yt_path = yc_vt_dup(yc_db_text(dbp, trp->yt_path));

    unsigned count = yc_list_count(dbp, trp->yt_ranges);
    const uint32_t *items = yc_list_items(dbp, trp->yt_ranges);

    if (count) {
        tp->yt_segs = calloc(count, sizeof(*tp->yt_segs));
        for (unsigned i = 0; tp->yt_segs && i < count; i++) {
            yc_range_t *rp = yc_range_addr(dbp, yc_range_id(items[i]));

            tp->yt_segs[i].ysg_lo.yn_mag = rp->yr_lo;
            tp->yt_segs[i].ysg_lo.yn_neg = rp->yr_lo_neg;
            tp->yt_segs[i].ysg_hi.yn_mag = rp->yr_hi;
            tp->yt_segs[i].ysg_hi.yn_neg = rp->yr_hi_neg;
            tp->yt_seg_count += 1;
        }
    }

    count = yc_list_count(dbp, trp->yt_patterns);
    items = yc_list_items(dbp, trp->yt_patterns);
    if (count) {
        tp->yt_pats = calloc(count, sizeof(*tp->yt_pats));
        tp->yt_pat_max = tp->yt_pats ? count : 0;
    }
    for (unsigned i = 0; tp->yt_pats && i < count; i++) {
        yc_pattern_t *pp = yc_pattern_addr(dbp, yc_pattern_id(items[i]));
        yc_pat_t *ptp = calloc(1, sizeof(*ptp));

        if (ptp == NULL)
            break;
        ptp->ypt_text = yc_vt_dup(yc_db_text(dbp, pp->ypt_text));
        ptp->ypt_msg = yc_vt_dup(yc_db_text(dbp, pp->ypt_msg));
        ptp->ypt_tag = yc_vt_dup(yc_db_text(dbp, pp->ypt_tag));
        ptp->ypt_invert = pp->ypt_invert;
        if (ptp->ypt_text)
            ptp->ypt_re = xmlRegexpCompile((const xmlChar *) ptp->ypt_text);
        tp->yt_pats[tp->yt_pat_count++] = ptp;
    }

    count = yc_list_count(dbp, trp->yt_enums);
    items = yc_list_items(dbp, trp->yt_enums);
    if (count) {
        tp->yt_enums = calloc(count, sizeof(*tp->yt_enums));
        tp->yt_enum_max = tp->yt_enums ? count : 0;
    }
    for (unsigned i = 0; tp->yt_enums && i < count; i++) {
        yc_enum_rec_t *erp = yc_enum_rec_addr(dbp, yc_enum_id(items[i]));
        yc_enum_t *ep = &tp->yt_enums[tp->yt_enum_count++];

        ep->yen_name = yc_vt_dup(yc_db_name(dbp, erp->yen_name));
        ep->yen_value = erp->yen_value;
        ep->yen_status = erp->yen_status;
        ep->yen_disabled = erp->yen_disabled;
    }

    count = yc_list_count(dbp, trp->yt_members);
    items = yc_list_items(dbp, trp->yt_members);
    if (count) {
        tp->yt_members = calloc(count, sizeof(*tp->yt_members));
        tp->yt_member_max = tp->yt_members ? count : 0;
    }
    for (unsigned i = 0; tp->yt_members && i < count; i++) {
        yc_type_t *mp = yc_vtype_build(vh, items[i]);

        if (mp)
            tp->yt_members[tp->yt_member_count++] = mp;
    }

    return tp;
}

yc_type_t *
yc_vtype_get (yc_valid_t *vh, uint32_t tnum)
{
    if (tnum == 0)
        return NULL;
    if (tnum < vh->yv_type_max && vh->yv_types[tnum])
        return vh->yv_types[tnum];
    return yc_vtype_build(vh, tnum);
}

/* Free the cached types */
void
yc_vtype_free (yc_valid_t *vh)
{
    for (unsigned n = 0; n < vh->yv_type_max; n++) {
        yc_type_t *tp = vh->yv_types[n];

        if (tp == NULL)
            continue;

        free(tp->yt_segs);
        free(tp->yt_lim_text);
        free(tp->yt_lim_msg);
        free(tp->yt_lim_tag);
        free(tp->yt_path);
        for (unsigned i = 0; i < tp->yt_pat_count; i++) {
            yc_pat_t *pp = tp->yt_pats[i];

            if (pp->ypt_re)
                xmlRegFreeRegexp(pp->ypt_re);
            free(pp->ypt_text);
            free(pp->ypt_msg);
            free(pp->ypt_tag);
            free(pp);
        }
        free(tp->yt_pats);
        for (unsigned i = 0; i < tp->yt_enum_count; i++)
            free(tp->yt_enums[i].yen_name);
        free(tp->yt_enums);
        free(tp->yt_members);
        free(tp);
    }

    free(vh->yv_types);
    vh->yv_types = NULL;
    vh->yv_type_max = 0;
}

/* What the value check's hooks need */
typedef struct yc_vtx_s {
    yc_valid_t *yvt_vh;
    yc_dnode_t yvt_dn;		/* The node holding the value */
} yc_vtx_t;

/* The check only asks if a prefix is known; any non-NULL answer will do */
static yc_modinfo_t *
yc_vt_prefix (void *ctx, const char *prefix)
{
    static yc_modinfo_t known;
    yc_vtx_t *xp = ctx;
    const char *ns;

    if (xp->yvt_dn == NULL)
        return &known;

    ns = xp->yvt_vh->yv_ops->ydo_lookup_ns(xp->yvt_vh->yv_octx, xp->yvt_dn,
                                           prefix);
    return ns ? &known : NULL;
}

static void
yc_vt_fail (yc_verr_t *errp, const char *fmt, const char *text)
{
    snprintf(errp->yve_reason, sizeof(errp->yve_reason), fmt, text);
    errp->yve_msg = errp->yve_tag = NULL;
}

/*
 * An identityref value must name an identity derived from every base
 * of the type.  The identity's module comes from the prefix, which
 * the data node's namespace declarations resolve.
 */
static int
yc_vt_ident (void *ctx, const yc_type_t *typep, const char *text,
             char **canonp, yc_verr_t *errp)
{
    yc_vtx_t *xp = ctx;
    yc_valid_t *vh = xp->yvt_vh;
    yc_db_t *dbp = vh->yv_db;
    yc_info_t *ip = yc_db_info(dbp);
    const char *colon = strchr(text, ':');
    char prefix[128];
    const char *name = colon ? colon + 1 : text;
    const char *ns = NULL;
    const yc_vmod_t *vmp = NULL;

    if (colon) {
        size_t plen = colon - text;

        if (plen >= sizeof(prefix)) {
            yc_vt_fail(errp, "invalid identityref '%s'", text);
            return -1;
        }
        memcpy(prefix, text, plen);
        prefix[plen] = '\0';
    }

    if (xp->yvt_dn)
        ns = vh->yv_ops->ydo_lookup_ns(vh->yv_octx, xp->yvt_dn,
                                       colon ? prefix : NULL);
    if (ns)
        vmp = yc_vmod_by_ns(vh, ns);
    if (vmp == NULL && colon)
        vmp = yc_vmod_by_name(vh, prefix);	/* A module name is lenient */
    if (vmp == NULL && xp->yvt_dn) {
        const char *dns = vh->yv_ops->ydo_namespace(vh->yv_octx, xp->yvt_dn);

        if (!colon && dns)
            vmp = yc_vmod_by_ns(vh, dns);
    }
    if (vmp == NULL) {
        yc_vt_fail(errp, "unknown module for identityref '%s'", text);
        return -1;
    }

    /* Find the identity */
    yc_ident_t *idp = NULL;
    unsigned count = yc_list_count(dbp, ip->yi_idents);
    const uint32_t *items = yc_list_items(dbp, ip->yi_idents);

    for (unsigned i = 0; i < count; i++) {
        yc_ident_t *cp = yc_ident_addr(dbp, yc_ident_id(items[i]));
        const char *iname = yc_db_name(dbp, cp->yii_name);

        if (iname && strcmp(iname, name) == 0
                && yc_module_id_atom_of(cp->yii_module).pfa_atom
                        == vmp->yvm_num) {
            idp = cp;
            break;
        }
    }
    if (idp == NULL || idp->yii_disabled) {
        yc_vt_fail(errp, "identity '%s' is not defined", text);
        return -1;
    }

    /* It must derive from each base of the type */
    yc_type_rec_t *trp = yc_type_rec_addr(dbp, yc_type_id(typep->yt_dbid));
    unsigned bcount = trp ? yc_list_count(dbp, trp->yt_bases) : 0;
    const uint32_t *bitems = trp ? yc_list_items(dbp, trp->yt_bases) : NULL;
    int ok = bcount == 0;

    for (unsigned b = 0; b < bcount && !ok; b++) {
        yc_ident_t *bp = yc_ident_addr(dbp, yc_ident_id(bitems[b]));
        unsigned dcount = yc_list_count(dbp, bp->yii_derived);
        const uint32_t *ditems = yc_list_items(dbp, bp->yii_derived);

        for (unsigned d = 0; d < dcount; d++)
            if (yc_ident_addr(dbp, yc_ident_id(ditems[d])) == idp) {
                ok = TRUE;
                break;
            }
    }
    if (!ok) {
        yc_vt_fail(errp, "identity '%s' is not derived from the base",
                   text);
        return -1;
    }

    if (canonp) {
        size_t len = strlen(vmp->yvm_name) + strlen(name) + 2;

        *canonp = malloc(len);
        if (*canonp)
            snprintf(*canonp, len, "%s:%s", vmp->yvm_name, name);
    }
    return 0;
}

/*
 * Check "text" against a type of the db.  "dn" is the data node
 * holding the value (for prefixes), or NULL.
 */
int
yc_vtype_check (yc_valid_t *vh, uint32_t tnum, const char *text,
                yc_dnode_t dn, char **canonp, yc_verr_t *errp)
{
    yc_type_t *tp = yc_vtype_get(vh, tnum);
    yc_vtx_t vt = { vh, dn };
    yc_vctx_t vc = { 0 };

    if (tp == NULL) {
        yc_vt_fail(errp, "no type for '%s'", text);
        return -1;
    }

    vc.yv_prefix = yc_vt_prefix;
    vc.yv_ctx = &vt;
    vc.yv_ident = yc_vt_ident;

    return yc_value_check(tp, text, &vc, canonp, errp);
}
