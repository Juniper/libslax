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
 * The validator.  A structural pass walks the caller's data against
 * the schema, building the view.  For the FULL rules a second pass
 * adds defaults, then checks when, mandatory, min/max-elements, must,
 * leafref and instance-identifier, and unique.
 */

#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include <stdint.h>
#include "yc_vint.h"
#include <libback/back_data.h>

/* Handle */

yc_valid_t *
yc_valid_open (yc_db_t *dbp, const yc_data_ops_t *ops, void *ctx)
{
    yc_valid_t *vh;
    yc_info_t *ip;
    unsigned count;
    const uint32_t *items;

    if (dbp == NULL || ops == NULL || ops->ydo_version != YC_DATA_OPS_VERSION)
        return NULL;

    vh = calloc(1, sizeof(*vh));
    if (vh == NULL)
        return NULL;

    vh->yv_db = dbp;
    vh->yv_ops = ops;
    vh->yv_octx = ctx;

    ip = yc_db_info(dbp);
    count = yc_list_count(dbp, ip->yi_modules);
    items = yc_list_items(dbp, ip->yi_modules);
    vh->yv_mods = calloc(count ? count : 1, sizeof(*vh->yv_mods));
    if (vh->yv_mods == NULL) {
        free(vh);
        return NULL;
    }

    for (unsigned i = 0; i < count; i++) {
        yc_module_t *mp = yc_module_addr(dbp, yc_module_id(items[i]));
        const char *ns = yc_db_name(dbp, mp->ym_namespace);

        if ((mp->ym_flags & YMF_SUBMODULE) || ns == NULL)
            continue;

        yc_vmod_t *vmp = &vh->yv_mods[vh->yv_mod_count++];

        vmp->yvm_num = items[i];
        vmp->yvm_name = yc_db_name(dbp, mp->ym_name);
        vmp->yvm_prefix = yc_db_name(dbp, mp->ym_prefix);
        vmp->yvm_ns = ns;
        if (vmp->yvm_prefix == NULL)
            vmp->yvm_prefix = vmp->yvm_name;
    }

    yc_view_reset(vh);
    return vh;
}

void
yc_valid_close (yc_valid_t *vh)
{
    if (vh == NULL)
        return;

    yc_xrun_close(vh);
    yc_valid_clear(vh);
    yc_view_reset(vh);
    yc_vtype_free(vh);
    free(vh->yv_errors);
    free(vh->yv_nodes);
    free(vh->yv_mods);
    free(vh);
}

void
yc_valid_set_error_func (yc_valid_t *vh, yc_error_func_t func, void *ctx)
{
    vh->yv_func = func;
    vh->yv_func_ctx = ctx;
}

void
yc_valid_set_max_errors (yc_valid_t *vh, unsigned max)
{
    vh->yv_max_errors = max;
}

void
yc_validate_set_reference (yc_valid_t *vh, yc_dnode_t running)
{
    vh->yv_ref = running;
}

const yc_vmod_t *
yc_vmod_by_ns (yc_valid_t *vh, const char *ns)
{
    for (unsigned i = 0; ns && i < vh->yv_mod_count; i++)
        if (strcmp(vh->yv_mods[i].yvm_ns, ns) == 0)
            return &vh->yv_mods[i];
    return NULL;
}

const yc_vmod_t *
yc_vmod_by_name (yc_valid_t *vh, const char *name)
{
    for (unsigned i = 0; name && i < vh->yv_mod_count; i++)
        if (strcmp(vh->yv_mods[i].yvm_name, name) == 0)
            return &vh->yv_mods[i];
    return NULL;
}

const yc_vmod_t *
yc_vmod_by_num (yc_valid_t *vh, uint32_t num)
{
    for (unsigned i = 0; i < vh->yv_mod_count; i++)
        if (vh->yv_mods[i].yvm_num == num)
            return &vh->yv_mods[i];
    return NULL;
}

/*
 * Find a data child by module and name, looking through choice and
 * case, which have no instances.
 */
uint32_t
yc_vfind_child (yc_valid_t *vh, uint32_t sparent, uint32_t modnum,
                const char *name)
{
    yc_db_t *dbp = vh->yv_db;
    yc_snode_rec_t *pp = yc_vh_snode(vh, sparent);
    yc_snode_id_t id = pp ? pp->ysn_child : yc_snode_id_null_atom();

    while (!yc_snode_id_is_null(id)) {
        yc_snode_rec_t *srp = yc_snode_rec_addr(dbp, id);
        uint32_t num = yc_sn_num(id);

        id = srp->ysn_next;
        if (srp->ysn_kind == YC_SN_CHOICE || srp->ysn_kind == YC_SN_CASE) {
            uint32_t r = yc_vfind_child(vh, num, modnum, name);

            if (r)
                return r;
            continue;
        }

        if (yc_module_id_atom_of(srp->ysn_module).pfa_atom == modnum
                && strcmp(yc_db_name(dbp, srp->ysn_name), name) == 0)
            return num;
    }
    return 0;
}

/* The type number that a leaf's value is checked with */
uint32_t
yc_vleaf_type (yc_valid_t *vh UNUSED, const yc_snode_rec_t *srp)
{
    if (!yc_type_id_is_null(srp->ysn_eff_type))
        return yc_type_id_atom_of(srp->ysn_eff_type).pfa_atom;
    if (!yc_type_id_is_null(srp->ysn_type))
        return yc_type_id_atom_of(srp->ysn_type).pfa_atom;
    return 0;
}

/* Reporting shortcuts */

static void
yc_vw_err (yc_valid_t *vh, int tag, const char *app_tag, uint32_t vn,
           const char *name, const char *ns, yc_dnode_t dn, const char *iname,
           const char *ivalue, const char *msg)
{
    yc_vrep_t rep = {
        .yvr_severity = YC_ES_ERROR, .yvr_tag = tag, .yvr_app_tag = app_tag,
        .yvr_vnode = vn, .yvr_name = name, .yvr_ns = ns, .yvr_dnode = dn,
        .yvr_info_name = iname, .yvr_info_value = ivalue,
    };

    yc_vreport(vh, &rep, "%s", msg);
}

static const char *
yc_vw_snode_ns (yc_valid_t *vh, uint32_t snum)
{
    yc_snode_rec_t *srp = yc_vh_snode(vh, snum);
    const yc_vmod_t *vmp = srp ? yc_vmod_by_num(vh,
                    yc_module_id_atom_of(srp->ysn_module).pfa_atom) : NULL;

    return vmp ? vmp->yvm_ns : NULL;
}

/* Remember which case of each choice has data */
typedef struct yc_vocc_s {
    uint32_t yvo_choice;
    uint32_t yvo_case;
} yc_vocc_t;

typedef struct yc_vocc_set_s {
    yc_vocc_t *yvs_occ;
    unsigned yvs_count;
    unsigned yvs_max;
} yc_vocc_set_t;

static int
yc_vw_is_ws (const char *text)
{
    for ( ; text && *text; text++)
        if (!isspace((unsigned char) *text))
            return FALSE;
    return TRUE;
}

/*
 * Record that "snum" is used, and say if a case of the same choice
 * was already used.  Return the conflicting case's number, or 0.
 */
static uint32_t
yc_vw_occupy (yc_valid_t *vh, yc_vocc_set_t *osp, uint32_t snum,
              uint32_t *casep)
{
    yc_snode_rec_t *srp = yc_vh_snode(vh, snum);
    uint32_t conflict = 0;

    while (srp && !yc_snode_id_is_null(srp->ysn_parent)) {
        uint32_t cnum = yc_sn_num(srp->ysn_parent);
        yc_snode_rec_t *cp = yc_vh_snode(vh, cnum);
        yc_snode_rec_t *chp;
        uint32_t chnum;
        unsigned i;

        if (cp == NULL || cp->ysn_kind != YC_SN_CASE)
            break;
        chnum = yc_sn_num(cp->ysn_parent);
        chp = yc_vh_snode(vh, chnum);
        if (chp == NULL || chp->ysn_kind != YC_SN_CHOICE)
            break;

        for (i = 0; i < osp->yvs_count; i++)
            if (osp->yvs_occ[i].yvo_choice == chnum)
                break;

        if (i == osp->yvs_count) {
            if (osp->yvs_count == osp->yvs_max) {
                unsigned nmax = osp->yvs_max ? osp->yvs_max * 2 : 4;
                yc_vocc_t *np = realloc(osp->yvs_occ, nmax * sizeof(*np));

                if (np == NULL)
                    return 0;
                osp->yvs_occ = np;
                osp->yvs_max = nmax;
            }
            osp->yvs_occ[i].yvo_choice = chnum;
            osp->yvs_occ[i].yvo_case = cnum;
            osp->yvs_count += 1;
        } else if (osp->yvs_occ[i].yvo_case != cnum && conflict == 0) {
            conflict = osp->yvs_occ[i].yvo_case;
            *casep = cnum;
        }
        srp = chp;
    }
    return conflict;
}

/* Attributes */

static int
yc_vw_in(const char *value, const char *const *list)
{
    for ( ; *list; list++)
        if (strcmp(value, *list) == 0)
            return TRUE;
    return FALSE;
}

/* Check one attribute of the element for "vn", whose schema node is "srp" */
static void
yc_vw_attr (yc_valid_t *vh, uint32_t vn, yc_dnode_t dn, yc_snode_rec_t *srp,
            const char *ns, const char *name, const char *value,
            const yc_vwalk_t *wp)
{
    static const char *const ops[] = { "merge", "replace", "create", "delete",
                                       "remove", NULL };
    static const char *const inserts[] = { "first", "last", "before", "after",
                                           NULL };
    static const char *const bools[] = { "true", "false", "1", "0", NULL };
    yc_db_t *dbp = vh->yv_db;
    int edit = wp->yvw_rules == YC_VR_EDIT;
    int data = wp->yvw_class == YC_VC_DATA;

    if (ns && strcmp(ns, YC_NS_XML) == 0)
        return;

    if (ns && edit && strcmp(ns, YC_NS_NETCONF) == 0
            && strcmp(name, "operation") == 0) {
        if (!yc_vw_in(value, ops))
            yc_vw_err(vh, YC_ETAG_BAD_ATTRIBUTE, NULL, vn, NULL, NULL, dn,
                      "bad-attribute", name,
                      "invalid value for operation attribute");
        return;
    }

    if (ns && edit && strcmp(ns, YC_NS_YANG) == 0) {
        int user = srp && (srp->ysn_flags & YSNF_USER_ORDER);
        int list = srp && (srp->ysn_kind == YC_SN_LIST
                           || srp->ysn_kind == YC_SN_LEAF_LIST);

        if (strcmp(name, "insert") == 0) {
            if (!list || !user)
                yc_vw_err(vh, YC_ETAG_BAD_ATTRIBUTE, NULL, vn, NULL, NULL, dn,
                          "bad-attribute", name,
                          "insert is only for ordered-by user lists");
            else if (!yc_vw_in(value, inserts))
                yc_vw_err(vh, YC_ETAG_BAD_ATTRIBUTE, NULL, vn, NULL, NULL, dn,
                          "bad-attribute", name, "invalid value for insert");
            return;
        }
        if (strcmp(name, "key") == 0 || strcmp(name, "value") == 0) {
            if (!list || !user)
                yc_vw_err(vh, YC_ETAG_BAD_ATTRIBUTE, NULL, vn, NULL, NULL, dn,
                          "bad-attribute", name,
                          "attribute is only for ordered-by user lists");
            return;
        }
    }

    if (ns && data && strcmp(ns, YC_NS_WD) == 0
            && strcmp(name, "default") == 0) {
        if (!yc_vw_in(value, bools))
            yc_vw_err(vh, YC_ETAG_BAD_ATTRIBUTE, NULL, vn, NULL, NULL, dn,
                      "bad-attribute", name, "invalid value for default");
        return;
    }

    if (ns && data && strcmp(ns, YC_NS_ORIGIN) == 0
            && strcmp(name, "origin") == 0)
        return;

    /* ietf-netconf get-filter-element-attributes: type and select */
    if (ns == NULL && srp && srp->ysn_kind == YC_SN_ANYXML
            && (strcmp(name, "type") == 0 || strcmp(name, "select") == 0)) {
        const yc_vmod_t *nmp = yc_vmod_by_ns(vh, YC_NS_NETCONF);

        if (nmp && yc_module_id_atom_of(srp->ysn_module).pfa_atom == nmp->yvm_num
                && strcmp(yc_db_name(dbp, srp->ysn_name), "filter") == 0) {
            if (strcmp(name, "type") == 0 && strcmp(value, "subtree") != 0
                    && strcmp(value, "xpath") != 0)
                yc_vw_err(vh, YC_ETAG_BAD_ATTRIBUTE, NULL, vn, NULL, NULL, dn,
                          "bad-attribute", name,
                          "invalid value for filter type");
            return;
        }
    }

    /* md:annotation */
    const yc_vmod_t *vmp = ns ? yc_vmod_by_ns(vh, ns) : NULL;
    yc_info_t *ip = yc_db_info(dbp);
    unsigned count = yc_list_count(dbp, ip->yi_annots);
    const uint32_t *items = yc_list_items(dbp, ip->yi_annots);

    for (unsigned i = 0; vmp && i < count; i++) {
        yc_extinst_t *eip = yc_extinst_addr(dbp, yc_extinst_id(items[i]));
        const char *arg = yc_db_text(dbp, eip->yei_arg);

        if (yc_module_id_atom_of(eip->yei_module).pfa_atom != vmp->yvm_num
                || arg == NULL || strcmp(arg, name) != 0)
            continue;

        if (!yc_type_id_is_null(eip->yei_type)) {
            yc_verr_t err;

            if (yc_vtype_check(vh, yc_type_id_atom_of(eip->yei_type).pfa_atom,
                               value, dn, NULL, &err) < 0)
                yc_vw_err(vh, YC_ETAG_BAD_ATTRIBUTE, NULL, vn, NULL, NULL, dn,
                          "bad-attribute", name, err.yve_reason);
        }
        return;
    }

    yc_vw_err(vh, YC_ETAG_UNKNOWN_ATTRIBUTE, NULL, vn, NULL, NULL, dn,
              "bad-attribute", name, "unknown attribute");
}

static void
yc_vw_attrs (yc_valid_t *vh, uint32_t vn, yc_dnode_t dn, yc_snode_rec_t *srp,
             const yc_vwalk_t *wp)
{
    const char *ns, *name;
    char *value;

    for (unsigned i = 0; vh->yv_ops->ydo_attr(vh->yv_octx, dn, i, &ns, &name,
                                              &value) == 0; i++) {
        if (!wp->yvw_quiet)
            yc_vw_attr(vh, vn, dn, srp, ns, name, value, wp);
        free(value);
    }
}

/* Keys and duplicates */

typedef struct yc_vdup_s {
    char *yvd_key;
    uint32_t yvd_vn;
} yc_vdup_t;

static int
yc_vw_dup_cmp (const void *a, const void *b)
{
    const yc_vdup_t *ap = a, *bp = b;
    int rc = strcmp(ap->yvd_key, bp->yvd_key);

    if (rc)
        return rc;
    return ap->yvd_vn < bp->yvd_vn ? -1 : ap->yvd_vn > bp->yvd_vn;
}

/* Build the identity of a list entry or leaf-list value; NULL if unknown */
static char *
yc_vw_keystr (yc_valid_t *vh, uint32_t vn)
{
    yc_db_t *dbp = vh->yv_db;
    yc_vnode_t *vnp = &vh->yv_nodes[vn];
    yc_snode_rec_t *srp = yc_vh_snode(vh, vnp->yvn_snode);
    char num[16];
    size_t len = 16;
    char *buf;

    snprintf(num, sizeof(num), "%u\x01", vnp->yvn_snode);

    if (srp->ysn_kind == YC_SN_LEAF_LIST) {
        if (vnp->yvn_value == NULL)
            return NULL;
        len += strlen(vnp->yvn_value);
        buf = malloc(len);
        if (buf)
            snprintf(buf, len, "%s%s", num, vnp->yvn_value);
        return buf;
    }

    unsigned kcount = yc_list_count(dbp, srp->ysn_keys);
    const uint32_t *kitems = yc_list_items(dbp, srp->ysn_keys);

    if (kcount == 0)
        return NULL;

    for (unsigned k = 0; k < kcount; k++) {
        uint32_t kv = yc_view_child_by_snode(vh, vn, kitems[k]);

        if (kv == 0 || vh->yv_nodes[kv].yvn_value == NULL)
            return NULL;
        len += strlen(vh->yv_nodes[kv].yvn_value) + 1;
    }

    buf = malloc(len);
    if (buf == NULL)
        return NULL;
    snprintf(buf, len, "%s", num);
    for (unsigned k = 0; k < kcount; k++) {
        uint32_t kv = yc_view_child_by_snode(vh, vn, kitems[k]);

        strcat(buf, vh->yv_nodes[kv].yvn_value);
        strcat(buf, "\x01");
    }
    return buf;
}

/* Report list entries or leaf-list values that appear twice under a node */
static void
yc_vw_duplicates (yc_valid_t *vh, uint32_t vparent)
{
    yc_vdup_t *dups = NULL;
    unsigned count = 0, max = 0;

    for (uint32_t c = vh->yv_nodes[vparent].yvn_child; c;
                c = vh->yv_nodes[c].yvn_next) {
        yc_snode_rec_t *srp = yc_vh_snode(vh, vh->yv_nodes[c].yvn_snode);

        if (srp == NULL || (srp->ysn_kind != YC_SN_LIST
                            && srp->ysn_kind != YC_SN_LEAF_LIST)
                || !vh->yv_nodes[c].yvn_dnode)
            continue;

        char *key = yc_vw_keystr(vh, c);

        if (key == NULL)
            continue;
        if (count == max) {
            max = max ? max * 2 : 16;
            dups = realloc(dups, max * sizeof(*dups));
            if (dups == NULL)
                return;
        }
        dups[count].yvd_key = key;
        dups[count].yvd_vn = c;
        count += 1;
    }

    if (count > 1)
        qsort(dups, count, sizeof(*dups), yc_vw_dup_cmp);

    for (unsigned i = 1; i < count; i++)
        if (strcmp(dups[i - 1].yvd_key, dups[i].yvd_key) == 0)
            yc_vw_err(vh, YC_ETAG_OPERATION_FAILED, "data-not-unique",
                      dups[i].yvd_vn, NULL, NULL, NULL, NULL, NULL,
                      "duplicate list entry or leaf-list value");

    for (unsigned i = 0; i < count; i++)
        free(dups[i].yvd_key);
    free(dups);
}

/* Check the keys of a list entry: present and in schema order */
static void
yc_vw_keys (yc_valid_t *vh, uint32_t vn, yc_snode_rec_t *srp,
            const yc_vwalk_t *wp)
{
    yc_db_t *dbp = vh->yv_db;
    unsigned kcount = yc_list_count(dbp, srp->ysn_keys);
    const uint32_t *kitems = yc_list_items(dbp, srp->ysn_keys);
    uint32_t last = 0;
    int ordered = TRUE;

    for (unsigned k = 0; k < kcount; k++) {
        uint32_t kv = yc_view_child_by_snode(vh, vn, kitems[k]);

        if (kv == 0) {
            yc_snode_rec_t *krp = yc_vh_snode(vh, kitems[k]);

            yc_vw_err(vh, YC_ETAG_MISSING_ELEMENT, NULL, vn,
                      yc_db_name(dbp, krp->ysn_name),
                      yc_vw_snode_ns(vh, kitems[k]), NULL, "bad-element",
                      yc_db_name(dbp, krp->ysn_name),
                      "list key is missing");
            continue;
        }
        if (last && vh->yv_nodes[kv].yvn_prev != last
                && yc_view_child_by_snode(vh, vn, kitems[k - 1]) > kv)
            ordered = FALSE;
        last = kv;
    }

    if (!ordered) {
        yc_vrep_t rep = {
            .yvr_severity = (vh->yv_flags & YC_VF_STRICT_ORDER)
                ? YC_ES_ERROR : YC_ES_WARNING,
            .yvr_tag = YC_ETAG_BAD_ELEMENT, .yvr_vnode = vn,
        };

        if (!wp->yvw_quiet)
            yc_vreport(vh, &rep, "list keys are not in schema order");
    }
}

/* Walk the elements below "dparent" */

static void yc_vw_children (yc_valid_t *vh, uint32_t vparent,
                            yc_dnode_t dparent, uint32_t sparent,
                            const yc_vwalk_t *wp);

/*
 * Return the back_data_type_t for a value that passed its type's
 * check.  A union uses the first member that accepts the value.
 */
static unsigned
yc_vw_data_type (yc_valid_t *vh, uint32_t tnum, const char *value,
                 yc_dnode_t dn)
{
    yc_type_t *tp = yc_vtype_get(vh, tnum);

    if (tp == NULL)
        return BACK_DATA_TYPE_STRING;

    switch (tp->yt_bt) {
    case YC_BT_INT8:
    case YC_BT_INT16:
    case YC_BT_INT32:
    case YC_BT_INT64:
    case YC_BT_UINT8:
    case YC_BT_UINT16:
    case YC_BT_UINT32:
        return BACK_DATA_TYPE_INT64;

    case YC_BT_UINT64:
        return strtoull(value, NULL, 10) > INT64_MAX
            ? BACK_DATA_TYPE_UINT64 : BACK_DATA_TYPE_INT64;

    case YC_BT_DECIMAL64:
        return BACK_DATA_TYPE_DOUBLE;

    case YC_BT_BOOLEAN:
        return BACK_DATA_TYPE_BOOLEAN;

    case YC_BT_UNION:
        for (unsigned i = 0; i < tp->yt_member_count; i++) {
            yc_type_t *mp = tp->yt_members[i];
            yc_verr_t err;

            if (mp->yt_bt == YC_BT_LEAFREF)
                continue;
            if (yc_vtype_check(vh, mp->yt_dbid, value, dn, NULL, &err) == 0)
                return yc_vw_data_type(vh, mp->yt_dbid, value, dn);
        }
        return BACK_DATA_TYPE_STRING;

    default:
        return BACK_DATA_TYPE_STRING;
    }
}

/* Set the vnode's value from the element's text and check it */
static void
yc_vw_leaf (yc_valid_t *vh, uint32_t vn, yc_dnode_t dn, yc_snode_rec_t *srp,
            const yc_vwalk_t *wp)
{
    yc_vnode_t *vnp = &vh->yv_nodes[vn];
    char *text = vh->yv_ops->ydo_text(vh->yv_octx, dn);
    uint32_t tnum = yc_vleaf_type(vh, srp);
    char *canon = NULL;
    yc_verr_t err;

    if (vh->yv_ops->ydo_first_child(vh->yv_octx, dn))
        yc_vw_err(vh, YC_ETAG_BAD_ELEMENT, NULL, vn, NULL, NULL, dn,
                  "bad-element", yc_db_name(vh->yv_db, srp->ysn_name),
                  "a leaf cannot have child elements");

    if (tnum == 0 || yc_vtype_check(vh, tnum, text ? text : "", dn, &canon,
                                    &err) == 0) {
        yc_view_set_value(vh, vn, canon ? canon : (text ? text : ""));
        if ((vh->yv_flags & YC_VF_SET_DATA_TYPE) && tnum
                && vh->yv_ops->ydo_set_data_type)
            vh->yv_ops->ydo_set_data_type(vh->yv_octx, dn,
                    yc_vw_data_type(vh, tnum, canon ? canon : (text ? text : ""),
                                    dn));
    } else {
        yc_vrep_t rep = {
            .yvr_severity = YC_ES_ERROR, .yvr_tag = YC_ETAG_INVALID_VALUE,
            .yvr_app_tag = err.yve_tag, .yvr_vnode = vn, .yvr_dnode = dn,
        };

        vnp->yvn_flags |= YVN_BAD;
        yc_view_set_value(vh, vn, text ? text : "");
        if (!wp->yvw_quiet)
            yc_vreport(vh, &rep, "%s", err.yve_msg ? err.yve_msg
                                                   : err.yve_reason);
    }

    free(canon);
    free(text);
}

/*
 * Check the content of an anydata (RFC 7950 7.10): each element must
 * be a data node of a loaded module.  Keys and mandatory nodes are not
 * checked, since the content need not be a complete instance.  The
 * top level is looked up from the data root; below it, the schema node
 * found.  An element without a namespace takes its parent's module.
 */
static void
yc_vw_anydata (yc_valid_t *vh, uint32_t vn, yc_dnode_t parent,
               uint32_t sparent, const yc_vmod_t *pmod)
{
    const yc_data_ops_t *ops = vh->yv_ops;

    for (yc_dnode_t dn = ops->ydo_first_child(vh->yv_octx, parent);
                dn; dn = ops->ydo_next_sibling(vh->yv_octx, dn)) {
        const char *name = ops->ydo_name(vh->yv_octx, dn);
        const char *ns = ops->ydo_namespace(vh->yv_octx, dn);
        const yc_vmod_t *vmp = ns ? yc_vmod_by_ns(vh, ns) : pmod;
        uint32_t snum = vmp ? yc_vfind_child(vh, sparent, vmp->yvm_num, name)
                            : 0;
        yc_snode_rec_t *srp = yc_vh_snode(vh, snum);

        if (ns && vmp == NULL) {
            yc_vw_err(vh, YC_ETAG_UNKNOWN_NAMESPACE, NULL, vn, name, ns, dn,
                      "bad-namespace", ns, "unknown namespace");
        } else if (srp == NULL) {
            yc_vw_err(vh, YC_ETAG_UNKNOWN_ELEMENT, NULL, vn, name, ns, dn,
                      "bad-element", name, "unknown element in anydata");
        } else if (srp->ysn_kind == YC_SN_CONTAINER
                   || srp->ysn_kind == YC_SN_LIST) {
            yc_vw_anydata(vh, vn, dn, snum, vmp);
        }
        if (yc_verror_stop(vh))
            break;
    }
}

static void
yc_vw_element (yc_valid_t *vh, uint32_t vparent, yc_dnode_t dn,
               uint32_t sparent, yc_vocc_set_t *osp, const yc_vwalk_t *wp)
{
    yc_db_t *dbp = vh->yv_db;
    const yc_data_ops_t *ops = vh->yv_ops;
    const char *name = ops->ydo_name(vh->yv_octx, dn);
    const char *ns = ops->ydo_namespace(vh->yv_octx, dn);
    const yc_vmod_t *vmp = ns ? yc_vmod_by_ns(vh, ns) : NULL;
    yc_snode_rec_t *srp;
    uint32_t snum, vn;

    if (wp->yvw_quiet == FALSE && ns && vmp == NULL) {
        yc_vw_err(vh, YC_ETAG_UNKNOWN_NAMESPACE, NULL, vparent, name, ns, dn,
                  "bad-namespace", ns, "unknown namespace");
        return;
    }

    if (vmp == NULL && ns == NULL) {
        yc_snode_rec_t *pp = yc_vh_snode(vh, sparent);

        if (pp)
            vmp = yc_vmod_by_num(vh,
                        yc_module_id_atom_of(pp->ysn_module).pfa_atom);
    }
    snum = vmp ? yc_vfind_child(vh, sparent, vmp->yvm_num, name) : 0;
    srp = yc_vh_snode(vh, snum);

    if (srp == NULL) {
        if (!wp->yvw_quiet)
            yc_vw_err(vh, YC_ETAG_UNKNOWN_ELEMENT, NULL, vparent, name, ns, dn,
                      "bad-element", name, "unknown element");
        return;
    }

    if (srp->ysn_flags & YSNF_DISABLED) {
        if (!wp->yvw_quiet)
            yc_vw_err(vh, YC_ETAG_UNKNOWN_ELEMENT, NULL, vparent, name, ns, dn,
                      "bad-element", name,
                      "node is disabled by an if-feature");
        return;
    }

    if (wp->yvw_class == YC_VC_CONFIG && !(srp->ysn_flags & YSNF_CONFIG)) {
        if (!wp->yvw_quiet)
            yc_vw_err(vh, YC_ETAG_UNKNOWN_ELEMENT, NULL, vparent, name, ns, dn,
                      "bad-element", name,
                      "state data not allowed in configuration");
        return;
    }

    /* A second instance of a single-instance node */
    if (srp->ysn_kind != YC_SN_LIST && srp->ysn_kind != YC_SN_LEAF_LIST) {
        uint32_t prev = yc_view_child_by_snode(vh, vparent, snum);

        if (prev && vh->yv_nodes[prev].yvn_dnode) {
            if (!wp->yvw_quiet)
                yc_vw_err(vh, YC_ETAG_BAD_ELEMENT, NULL, vparent, name, ns,
                          dn, "bad-element", name,
                          "element appears more than once");
            return;
        }
    }

    uint32_t casenum = 0, conflict = yc_vw_occupy(vh, osp, snum, &casenum);

    if (conflict && !wp->yvw_quiet)
        yc_vw_err(vh, YC_ETAG_BAD_ELEMENT, NULL, vparent, name, ns, dn,
                  "bad-element", name,
                  "element is in a different case of the choice than "
                  "other data");

    vn = yc_view_add(vh, vparent, snum, dn,
                     (srp->ysn_kind == YC_SN_LEAF_LIST
                      || srp->ysn_kind == YC_SN_LIST) ? YVN_ENTRY : 0);
    if (vn == 0)
        return;

    yc_vw_attrs(vh, vn, dn, srp, wp);

    switch (srp->ysn_kind) {
    case YC_SN_CONTAINER:
    case YC_SN_LIST: {
        char *text = ops->ydo_text(vh->yv_octx, dn);

        if (!yc_vw_is_ws(text) && !wp->yvw_quiet)
            yc_vw_err(vh, YC_ETAG_BAD_ELEMENT, NULL, vn, NULL, NULL, dn,
                      "bad-element", name, "text is not allowed here");
        free(text);

        yc_vw_children(vh, vn, dn, snum, wp);
        if (srp->ysn_kind == YC_SN_LIST)
            yc_vw_keys(vh, vn, srp, wp);
        break;
    }

    case YC_SN_LEAF:
    case YC_SN_LEAF_LIST:
        yc_vw_leaf(vh, vn, dn, srp, wp);
        break;

    case YC_SN_ANYDATA:		/* Checked only if asked for */
        if ((vh->yv_flags & YC_VF_CHECK_ANYDATA) && !wp->yvw_quiet) {
            yc_info_t *ip = yc_db_info(dbp);

            yc_vw_anydata(vh, vn, dn, yc_sn_num(ip->yi_roots[0]), NULL);
        }
        break;

    default:		/* anyxml: not checked */
        break;
    }
    (void) dbp;
}

static void
yc_vw_children (yc_valid_t *vh, uint32_t vparent, yc_dnode_t dparent,
                uint32_t sparent, const yc_vwalk_t *wp)
{
    yc_vocc_set_t occ = { 0 };

    for (yc_dnode_t dn = vh->yv_ops->ydo_first_child(vh->yv_octx, dparent);
                dn; dn = vh->yv_ops->ydo_next_sibling(vh->yv_octx, dn)) {
        yc_vw_element(vh, vparent, dn, sparent, &occ, wp);
        if (yc_verror_stop(vh))
            break;
    }
    free(occ.yvs_occ);

    if (!wp->yvw_quiet)
        yc_vw_duplicates(vh, vparent);
}

/*
 * Walk the children of a data element "dparent" against the schema node
 * "sparent", adding what is found below the view node "vparent".
 */
int
yc_vwalk_content (yc_valid_t *vh, uint32_t vparent, yc_dnode_t dparent,
                  uint32_t sparent, const yc_vwalk_t *wp)
{
    vh->yv_walk = *wp;
    yc_vw_children(vh, vparent, dparent, sparent, wp);
    return 0;
}

/* The second pass: FULL rules */

/* Does "text" name a view node, as an instance-identifier? */
static char *
yc_vf_iid_canon (yc_valid_t *vh, yc_dnode_t dn, const char *text)
{
    size_t max = strlen(text) * 2 + 64;
    char *out = malloc(max), *op = out;
    const char *cp = text;
    char quote = 0;

    if (out == NULL)
        return NULL;

    while (*cp) {
        if (quote) {
            if (*cp == quote)
                quote = 0;
            *op++ = *cp++;
        } else if (*cp == '\'' || *cp == '"') {
            quote = *cp;
            *op++ = *cp++;
        } else if (isalpha((unsigned char) *cp) || *cp == '_') {
            const char *start = cp;
            const char *colon = NULL;

            while (isalnum((unsigned char) *cp) || *cp == '_' || *cp == '-'
                        || *cp == '.' || *cp == ':') {
                if (*cp == ':' && !colon)
                    colon = cp;
                cp += 1;
            }
            if (colon) {
                char pfx[128];
                size_t plen = colon - start;

                if (plen < sizeof(pfx)) {
                    memcpy(pfx, start, plen);
                    pfx[plen] = '\0';

                    const char *uri = vh->yv_ops->ydo_lookup_ns(vh->yv_octx,
                                                                dn, pfx);
                    const yc_vmod_t *vmp = yc_vmod_by_ns(vh, uri);

                    if (vmp) {
                        size_t mlen = strlen(vmp->yvm_name);

                        if ((size_t) (op - out) + mlen + (cp - colon) + 1
                                > max) {
                            free(out);
                            return NULL;
                        }
                        memcpy(op, vmp->yvm_name, mlen);
                        op += mlen;
                        memcpy(op, colon, cp - colon);
                        op += cp - colon;
                        continue;
                    }
                }
            }
            memcpy(op, start, cp - start);
            op += cp - start;
        } else {
            *op++ = *cp++;
        }
        if ((size_t) (op - out) + 8 > max) {
            free(out);
            return NULL;
        }
    }
    *op = '\0';
    return out;
}

/* Sorted values of the unpruned nodes of one schema node */
typedef struct yc_vitab_s {
    uint32_t yvt_snum;		/* Schema node number */
    unsigned yvt_count;
    const char **yvt_vals;	/* Sorted; point into the view nodes */
} yc_vitab_t;

static int
yc_vitab_cmp (const void *a, const void *b)
{
    return strcmp(*(const char * const *) a, *(const char * const *) b);
}

/* Forget the leafref tables; the view is about to change */
void
yc_vitab_free (yc_valid_t *vh)
{
    for (unsigned i = 0; i < vh->yv_itab_count; i++)
        free(vh->yv_itabs[i].yvt_vals);
    free(vh->yv_itabs);
    vh->yv_itabs = NULL;
    vh->yv_itab_count = 0;
}

static int
yc_vitab_collect (yc_valid_t *vh, uint32_t vn, uint32_t snum,
                  yc_vitab_t *tp, unsigned *maxp)
{
    for (uint32_t c = vh->yv_nodes[vn].yvn_child; c;
                c = vh->yv_nodes[c].yvn_next) {
        yc_vnode_t *cp = &vh->yv_nodes[c];

        if (cp->yvn_flags & YVN_PRUNED)
            continue;
        if (cp->yvn_snode == snum && cp->yvn_value) {
            if (tp->yvt_count == *maxp) {
                unsigned nmax = *maxp ? *maxp * 2 : 64;
                const char **np = realloc(tp->yvt_vals, nmax * sizeof(*np));

                if (np == NULL)
                    return -1;
                tp->yvt_vals = np;
                *maxp = nmax;
            }
            tp->yvt_vals[tp->yvt_count++] = cp->yvn_value;
        }
        if (yc_vitab_collect(vh, c, snum, tp, maxp) < 0)
            return -1;
    }
    return 0;
}

/* Find (or build) the value table for schema node "snum" */
static yc_vitab_t *
yc_vitab_get (yc_valid_t *vh, uint32_t snum)
{
    for (unsigned i = 0; i < vh->yv_itab_count; i++)
        if (vh->yv_itabs[i].yvt_snum == snum)
            return &vh->yv_itabs[i];

    yc_vitab_t *np = realloc(vh->yv_itabs,
                             (vh->yv_itab_count + 1) * sizeof(*np));
    if (np == NULL)
        return NULL;
    vh->yv_itabs = np;

    yc_vitab_t *tp = &np[vh->yv_itab_count];
    unsigned max = 0;

    memset(tp, 0, sizeof(*tp));
    tp->yvt_snum = snum;
    if (yc_vitab_collect(vh, YC_VN_ROOT, snum, tp, &max) < 0) {
        free(tp->yvt_vals);
        return NULL;
    }
    if (tp->yvt_count > 1)
        qsort(tp->yvt_vals, tp->yvt_count, sizeof(*tp->yvt_vals),
              yc_vitab_cmp);
    vh->yv_itab_count += 1;
    return tp;
}

/* True if some unpruned node of the view has snode "snum" and value "value" */
static int
yc_vf_has_instance (yc_valid_t *vh, uint32_t snum, const char *value)
{
    yc_vitab_t *tp = yc_vitab_get(vh, snum);

    if (tp == NULL)
        return FALSE;
    return bsearch(&value, tp->yvt_vals, tp->yvt_count, sizeof(*tp->yvt_vals),
                   yc_vitab_cmp) != NULL;
}

/* Does a non-leafref member of the leaf's union accept the value? */
static int
yc_vf_union_accepts (yc_valid_t *vh, uint32_t tnum, const char *value,
                     yc_dnode_t dn)
{
    yc_type_t *tp = yc_vtype_get(vh, tnum);

    if (tp == NULL || tp->yt_bt != YC_BT_UNION)
        return FALSE;

    for (unsigned i = 0; i < tp->yt_member_count; i++) {
        yc_type_t *mp = tp->yt_members[i];
        yc_verr_t err;

        if (mp->yt_bt == YC_BT_LEAFREF)
            continue;
        if (yc_vtype_check(vh, mp->yt_dbid, value, dn, NULL, &err) == 0)
            return TRUE;
    }
    return FALSE;
}

/* Leafref and instance-identifier require-instance */
static void
yc_vf_refs (yc_valid_t *vh, uint32_t vn, yc_snode_rec_t *srp)
{
    yc_db_t *dbp = vh->yv_db;
    yc_vnode_t *vnp = &vh->yv_nodes[vn];
    const char *name = yc_db_name(dbp, srp->ysn_name);

    if (vnp->yvn_value == NULL || (vnp->yvn_flags & YVN_BAD))
        return;

    unsigned count = yc_list_count(dbp, srp->ysn_lrefs);
    const uint32_t *items = yc_list_items(dbp, srp->ysn_lrefs);
    int need = FALSE, found = FALSE;

    for (unsigned i = 0; i < count; i++) {
        yc_lref_rec_t *lrp = yc_lref_rec_addr(dbp, yc_lref_id(items[i]));

        if (!lrp->ylr_require)
            continue;
        need = TRUE;
        if (yc_vf_has_instance(vh, yc_sn_num(lrp->ylr_target),
                               vnp->yvn_value))
            found = TRUE;
    }

    if (need && !found
            && !yc_vf_union_accepts(vh, yc_vleaf_type(vh, srp),
                                    vnp->yvn_value, vnp->yvn_dnode))
        yc_vw_err(vh, YC_ETAG_DATA_MISSING, "instance-required", vn, NULL,
                  NULL, NULL, "bad-element", name,
                  "required instance does not exist");

    /* instance-identifier */
    yc_type_rec_t *trp = yc_type_rec_addr(dbp,
                                yc_type_id(yc_vleaf_type(vh, srp)));

    if (trp && trp->yt_bt == YC_BT_INSTANCE_ID
            && (trp->yt_flags & YTF_REQUIRE_INSTANCE)
            && vnp->yvn_dnode) {
        char *canon = yc_vf_iid_canon(vh, vnp->yvn_dnode, vnp->yvn_value);
        uint32_t *nodes = NULL;
        unsigned ncount = 0;
        const char *why;

        if (canon && yc_xrun_nodes(vh, canon, YC_VN_ROOT, &nodes, &ncount,
                                   &why) == 0 && ncount == 0)
            yc_vw_err(vh, YC_ETAG_DATA_MISSING, "instance-required", vn, NULL,
                      NULL, NULL, "bad-element", name,
                      "required instance does not exist");
        free(nodes);
        free(canon);
    }
}

static void
yc_vf_musts (yc_valid_t *vh, uint32_t vn, yc_snode_rec_t *srp)
{
    yc_db_t *dbp = vh->yv_db;
    unsigned count = yc_list_count(dbp, srp->ysn_musts);
    const uint32_t *items = yc_list_items(dbp, srp->ysn_musts);

    for (unsigned i = 0; i < count; i++) {
        yc_expr_t *xp = yc_expr_addr(dbp, yc_expr_id(items[i]));
        const char *canon = yc_db_text(dbp, xp->yx_canon);
        const char *msg = yc_db_text(dbp, xp->yx_msg);
        const char *tag = yc_db_text(dbp, xp->yx_tag);
        const char *why;
        int res = TRUE;

        if (xp->yx_bad || canon == NULL)
            continue;

        if (yc_xrun_bool(vh, canon, vn, &res, &why) < 0) {
            yc_vrep_t rep = { .yvr_severity = YC_ES_WARNING,
                              .yvr_tag = YC_ETAG_OPERATION_FAILED,
                              .yvr_vnode = vn };

            yc_vreport(vh, &rep, "cannot evaluate must '%s': %s",
                       yc_db_text(dbp, xp->yx_text), why);
            continue;
        }
        if (res)
            continue;

        yc_vrep_t rep = { .yvr_severity = YC_ES_ERROR,
                          .yvr_tag = YC_ETAG_OPERATION_FAILED,
                          .yvr_app_tag = tag ? tag : "must-violation",
                          .yvr_vnode = vn };

        if (msg)
            yc_vreport(vh, &rep, "%s", msg);
        else
            yc_vreport(vh, &rep, "must condition '%s' not satisfied",
                       yc_db_text(dbp, xp->yx_text));
    }
}

/* Find the view node for schema node "snum" below "vn" */
static uint32_t
yc_vf_find_desc (yc_valid_t *vh, uint32_t vn, uint32_t snum)
{
    for (uint32_t c = vh->yv_nodes[vn].yvn_child; c;
                c = vh->yv_nodes[c].yvn_next) {
        if (vh->yv_nodes[c].yvn_snode == snum)
            return c;
        uint32_t r = yc_vf_find_desc(vh, c, snum);

        if (r)
            return r;
    }
    return 0;
}

/* Unique statements of the list entries below "vparent" */
static void
yc_vf_uniques (yc_valid_t *vh, uint32_t vparent)
{
    yc_db_t *dbp = vh->yv_db;
    uint32_t seen[64];
    unsigned nseen = 0;

    for (uint32_t c = vh->yv_nodes[vparent].yvn_child; c;
                c = vh->yv_nodes[c].yvn_next) {
        yc_snode_rec_t *srp = yc_vh_snode(vh, vh->yv_nodes[c].yvn_snode);
        uint32_t snum = vh->yv_nodes[c].yvn_snode;
        unsigned ucount;
        const uint32_t *uitems;
        unsigned i;

        if (srp == NULL || srp->ysn_kind != YC_SN_LIST
                || (vh->yv_nodes[c].yvn_flags & (YVN_PRUNED | YVN_REF)))
            continue;
        ucount = yc_list_count(dbp, srp->ysn_uniques);
        if (ucount == 0)
            continue;

        for (i = 0; i < nseen; i++)
            if (seen[i] == snum)
                break;
        if (i < nseen || nseen == 64)
            continue;
        seen[nseen++] = snum;

        uitems = yc_list_items(dbp, srp->ysn_uniques);
        for (unsigned u = 0; u < ucount; u++) {
            yc_list_id_t lid = yc_list_id(uitems[u]);
            unsigned lcount = yc_list_count(dbp, lid);
            const uint32_t *litems = yc_list_items(dbp, lid);
            yc_vdup_t *dups = NULL;
            unsigned count = 0, max = 0;

            for (uint32_t e = c; e; e = vh->yv_nodes[e].yvn_next) {
                if (vh->yv_nodes[e].yvn_snode != snum
                        || (vh->yv_nodes[e].yvn_flags & YVN_PRUNED))
                    continue;

                size_t len = 16;
                char *key;
                int complete = TRUE;
                const char *vals[16];

                for (unsigned l = 0; l < lcount && l < 16; l++) {
                    uint32_t lv = yc_vf_find_desc(vh, e, litems[l]);

                    vals[l] = lv ? vh->yv_nodes[lv].yvn_value : NULL;
                    if (vals[l] == NULL) {
                        complete = FALSE;
                        break;
                    }
                    len += strlen(vals[l]) + 1;
                }
                if (!complete)
                    continue;

                key = malloc(len);
                if (key == NULL)
                    continue;
                key[0] = '\0';
                for (unsigned l = 0; l < lcount && l < 16; l++) {
                    strcat(key, vals[l]);
                    strcat(key, "\x01");
                }
                if (count == max) {
                    max = max ? max * 2 : 16;
                    dups = realloc(dups, max * sizeof(*dups));
                    if (dups == NULL)
                        return;
                }
                dups[count].yvd_key = key;
                dups[count].yvd_vn = e;
                count += 1;
            }

            if (count > 1)
                qsort(dups, count, sizeof(*dups), yc_vw_dup_cmp);
            for (i = 1; i < count; i++)
                if (strcmp(dups[i - 1].yvd_key, dups[i].yvd_key) == 0)
                    yc_vw_err(vh, YC_ETAG_OPERATION_FAILED, "data-not-unique",
                              dups[i].yvd_vn, NULL, NULL, NULL, NULL, NULL,
                              "unique constraint violated");
            for (i = 0; i < count; i++)
                free(dups[i].yvd_key);
            free(dups);
        }
    }
}

/* Count the real (not default) instances of "snum" below "vn" */
static unsigned
yc_vf_count (yc_valid_t *vh, uint32_t vn, uint32_t snum)
{
    unsigned n = 0;

    for (uint32_t c = vh->yv_nodes[vn].yvn_child; c;
                c = vh->yv_nodes[c].yvn_next)
        if (vh->yv_nodes[c].yvn_snode == snum
                && !(vh->yv_nodes[c].yvn_flags & (YVN_PRUNED | YVN_REF)))
            n += 1;
    return n;
}

/* Does any node of the view below "vn" sit within schema node "snum"? */
static int
yc_vf_within (yc_valid_t *vh, uint32_t vn, uint32_t snum)
{
    for (uint32_t c = vh->yv_nodes[vn].yvn_child; c;
                c = vh->yv_nodes[c].yvn_next) {
        yc_snode_rec_t *srp = yc_vh_snode(vh, vh->yv_nodes[c].yvn_snode);

        if (vh->yv_nodes[c].yvn_flags & (YVN_PRUNED | YVN_REF))
            continue;
        while (srp) {
            uint32_t pnum;

            if (yc_snode_id_is_null(srp->ysn_parent))
                break;
            pnum = yc_sn_num(srp->ysn_parent);
            if (pnum == snum)
                return TRUE;
            srp = yc_vh_snode(vh, pnum);
            if (srp && srp->ysn_kind != YC_SN_CASE
                    && srp->ysn_kind != YC_SN_CHOICE)
                break;
        }
    }
    return FALSE;
}

/* Mandatory, min-elements and max-elements of the schema nodes below "sp" */
static void
yc_vf_schema (yc_valid_t *vh, uint32_t vn, uint32_t sparent)
{
    yc_db_t *dbp = vh->yv_db;
    yc_snode_rec_t *pp = yc_vh_snode(vh, sparent);

    if (pp == NULL)
        return;

    for (yc_snode_id_t id = pp->ysn_child; !yc_snode_id_is_null(id); ) {
        yc_snode_rec_t *srp = yc_snode_rec_addr(dbp, id);
        uint32_t num = yc_sn_num(id);
        const char *name = yc_db_name(dbp, srp->ysn_name);

        id = srp->ysn_next;
        if (yc_view_skip(vh, srp))
            continue;

        switch (srp->ysn_kind) {
        case YC_SN_CHOICE:
            if ((srp->ysn_flags & YSNF_MANDATORY)
                    && !yc_vf_within(vh, vn, num)
                    && (!(srp->ysn_flags & YSNF_HAS_WHEN)
                        || yc_view_whens(vh, num, vn, vn)))
                yc_vw_err(vh, YC_ETAG_DATA_MISSING, "missing-choice", vn,
                          name, NULL, NULL, "missing-choice", name,
                          "mandatory choice has no case");
            else
                yc_vf_schema(vh, vn, num);
            break;

        case YC_SN_CASE:
            if (yc_vf_within(vh, vn, num))
                yc_vf_schema(vh, vn, num);
            break;

        case YC_SN_LEAF:
            if ((srp->ysn_flags & YSNF_MANDATORY)
                    && yc_view_child_by_snode(vh, vn, num) == 0
                    && (!(srp->ysn_flags & YSNF_HAS_WHEN)
                        || yc_view_whens(vh, num, vn, vn)))
                yc_vw_err(vh, YC_ETAG_MISSING_ELEMENT, NULL, vn, name,
                          yc_vw_snode_ns(vh, num), NULL, "bad-element", name,
                          "mandatory leaf is missing");
            break;

        case YC_SN_LEAF_LIST:
        case YC_SN_LIST: {
            unsigned n = yc_vf_count(vh, vn, num);

            if (srp->ysn_min && n < srp->ysn_min)
                yc_vw_err(vh, YC_ETAG_DATA_MISSING, "too-few-elements", vn,
                          name, yc_vw_snode_ns(vh, num), NULL, NULL, NULL,
                          "too few elements");
            if (srp->ysn_max && n > srp->ysn_max)
                yc_vw_err(vh, YC_ETAG_OPERATION_FAILED, "too-many-elements",
                          vn, name, yc_vw_snode_ns(vh, num), NULL, NULL, NULL,
                          "too many elements");
            break;
        }

        default:
            break;
        }
    }
}

/* The top-down pass over the view: whens, musts, references, uniques */
static void
yc_vf_walk (yc_valid_t *vh, uint32_t vn)
{
    uint32_t c = vh->yv_nodes[vn].yvn_child;

    while (c) {
        uint32_t next = vh->yv_nodes[c].yvn_next;
        yc_vnode_t *cp = &vh->yv_nodes[c];
        yc_snode_rec_t *srp = yc_vh_snode(vh, cp->yvn_snode);

        c = next;
        if (srp == NULL || (cp->yvn_flags & (YVN_PRUNED | YVN_REF)))
            continue;
        if (yc_verror_stop(vh))
            return;

        if ((srp->ysn_flags & YSNF_HAS_WHEN)
                && !yc_view_when_ok(vh, (uint32_t) (cp - vh->yv_nodes))) {
            uint32_t idx = (uint32_t) (cp - vh->yv_nodes);

            if (cp->yvn_dnode)
                yc_vw_err(vh, YC_ETAG_UNKNOWN_ELEMENT, NULL, idx, NULL, NULL,
                          NULL, "bad-element",
                          yc_db_name(vh->yv_db, srp->ysn_name),
                          "node is not allowed: its when condition is false");
            cp->yvn_flags |= YVN_PRUNED;
            continue;
        }

        uint32_t idx = (uint32_t) (cp - vh->yv_nodes);

        if (srp->ysn_flags & YSNF_HAS_MUST)
            yc_vf_musts(vh, idx, srp);

        switch (srp->ysn_kind) {
        case YC_SN_LEAF:
        case YC_SN_LEAF_LIST:
            if (cp->yvn_dnode)
                yc_vf_refs(vh, idx, srp);
            break;

        case YC_SN_CONTAINER:
        case YC_SN_LIST:
            yc_vf_schema(vh, idx, cp->yvn_snode);
            yc_vf_walk(vh, idx);
            yc_vf_uniques(vh, idx);
            break;

        default:
            break;
        }
    }
}

/* Run the FULL checks on a walked view */
void
yc_vfull (yc_valid_t *vh, uint32_t vroot, uint32_t sroot)
{
    yc_view_order(vh);
    yc_view_instantiate(vh);
    yc_view_order(vh);

    yc_vf_schema(vh, vroot, sroot);
    yc_vitab_free(vh);
    yc_vf_walk(vh, vroot);
    yc_vf_uniques(vh, vroot);
}

/*
 * The schema node that an instance of yang-data "top" is validated
 * against: the yang-data whose container matches the first element
 * below "top".  The yang-data name is not part of the instance.  For
 * a structure, the structure root itself is used (its name is the
 * element).  Return 0 if nothing matches.
 */
static uint32_t
yc_vyangdata_root (yc_valid_t *vh, yc_dnode_t top, uint32_t root)
{
    yc_snode_rec_t *rp = yc_vh_snode(vh, root);
    yc_dnode_t first = vh->yv_ops->ydo_first_child(vh->yv_octx, top);
    const yc_vmod_t *vmp;
    yc_snode_id_t id;

    if (rp == NULL || first == NULL)
        return 0;
    vmp = yc_vmod_by_ns(vh, vh->yv_ops->ydo_namespace(vh->yv_octx, first));
    if (vmp == NULL)
        return 0;

    for (id = rp->ysn_child; !yc_snode_id_is_null(id);
            id = yc_snode_rec_addr(vh->yv_db, id)->ysn_next)
        if (yc_vfind_child(vh, yc_sn_num(id), vmp->yvm_num,
                           vh->yv_ops->ydo_name(vh->yv_octx, first)))
            return yc_sn_num(id);
    return 0;
}

/* Entry points */

/* Validate without discarding earlier errors */
int
yc_validate_in (yc_valid_t *vh, yc_dnode_t top, yc_vclass_t cls,
                yc_vrules_t rules, yc_vflags_t flags)
{
    yc_info_t *ip = yc_db_info(vh->yv_db);
    uint32_t sroot = yc_sn_num(ip->yi_roots[YC_VC_ROOT_INDEX(cls)]);
    yc_vwalk_t walk = { .yvw_class = cls, .yvw_rules = rules };

    yc_view_reset(vh);
    vh->yv_flags = flags;
    vh->yv_walk = walk;

    if (cls == YC_VC_YANGDATA) {
        yc_dnode_t first = vh->yv_ops->ydo_first_child(vh->yv_octx, top);

        sroot = yc_vyangdata_root(vh, top, sroot);
        if (sroot == 0) {
            if (first)
                yc_vw_err(vh, YC_ETAG_UNKNOWN_ELEMENT, NULL, YC_VN_ROOT,
                          vh->yv_ops->ydo_name(vh->yv_octx, first),
                          vh->yv_ops->ydo_namespace(vh->yv_octx, first),
                          first, "bad-element",
                          vh->yv_ops->ydo_name(vh->yv_octx, first),
                          "no yang-data has this container");
            return vh->yv_nerrors ? -1 : 0;
        }
    }

    vh->yv_sroot = sroot;
    if (!YC_VC_IS_TREE(cls))
        return yc_valid_content(vh, top, cls, rules, flags, 0, YC_VN_ROOT);

    vh->yv_nodes[YC_VN_ROOT].yvn_dnode = top;
    yc_vwalk_content(vh, YC_VN_ROOT, top, sroot, &walk);

    if (rules == YC_VR_FULL)
        yc_vfull(vh, YC_VN_ROOT, sroot);

    return vh->yv_nerrors ? -1 : 0;
}

int
yc_validate (yc_valid_t *vh, yc_dnode_t top, yc_vclass_t cls,
             yc_vrules_t rules, yc_vflags_t flags)
{
    yc_valid_clear(vh);
    yc_validate_in(vh, top, cls, rules, flags);
    return (int) vh->yv_nerrors;
}

int
yc_validate_datastore (yc_valid_t *vh, yc_dnode_t top, yc_vflags_t flags)
{
    return yc_validate(vh, top, YC_VC_CONFIG, YC_VR_FULL, flags);
}

/* Add what the last validation found to the caller's data */
int
yc_data_add_defaults (yc_valid_t *vh)
{
    yc_dnode_t top = vh->yv_nodes[YC_VN_ROOT].yvn_dnode;

    if (top == NULL || !(vh->yv_flags & YC_VF_ADD_DEFAULTS))
        return -1;
    yc_view_instantiate(vh);
    return yc_view_materialize(vh, top);
}
