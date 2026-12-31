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
 * Finishing the schema tree: the checks that need the whole tree,
 * after groupings, augments and deviations are settled.  Leafrefs are
 * resolved first, since keys and defaults need the effective types.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>

#include "slaxconfig.h"
#include "yc_int.h"
#include "yc_defs.h"
#include "yc_type.h"
#include "yc_build.h"
#include "yc_finish.h"

/*
 * Reporting.  Problems are reported where the statement is written;
 * the build dedups messages, since a grouping is expanded for each use.
 */
static void
yc_fin_msg (yc_finish_t *fp, int warn, yc_modinfo_t *file, yc_stmt_id_t id,
            const char *fmt, va_list vap)
{
    char msg[512];

    vsnprintf(msg, sizeof(msg), fmt, vap);
    if (warn)
        yc_build_warn(fp->yf_msp, file, id, msg);
    else
        yc_build_report(fp->yf_msp, file, id, msg);
}

void
yc_fin_error (yc_finish_t *fp, yc_modinfo_t *file, yc_stmt_id_t id,
              const char *fmt, ...)
{
    va_list vap;

    va_start(vap, fmt);
    yc_fin_msg(fp, 0, file, id, fmt, vap);
    va_end(vap);
}

void
yc_fin_warn (yc_finish_t *fp, yc_modinfo_t *file, yc_stmt_id_t id,
             const char *fmt, ...)
{
    va_list vap;

    va_start(vap, fmt);
    yc_fin_msg(fp, 1, file, id, fmt, vap);
    va_end(vap);
}

/* Report at the statement that made the node */
static void
yc_fin_node_error (yc_finish_t *fp, yc_snode_t *snp, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

static void
yc_fin_node_error (yc_finish_t *fp, yc_snode_t *snp, const char *fmt, ...)
{
    va_list vap;

    va_start(vap, fmt);
    yc_fin_msg(fp, 0, snp->ysn_loc_file, snp->ysn_loc, fmt, vap);
    va_end(vap);
}

/* Report at a substatement of the node's statement (key, default...) */
static void
yc_fin_sub_report (yc_finish_t *fp, int warn, yc_snode_t *snp, yc_kw_t kw,
                   const char *fmt, ...)
    __attribute__((format(printf, 5, 6)));

static void
yc_fin_sub_report (yc_finish_t *fp, int warn, yc_snode_t *snp, yc_kw_t kw,
                   const char *fmt, ...)
{
    yc_modinfo_t *file = snp->ysn_loc_file;
    yc_stmt_id_t id = snp->ysn_loc;
    va_list vap;

    if (!yc_stmt_id_is_null(snp->ysn_stmt) && snp->ysn_file) {
        yc_stmt_id_t cid = yc_load_child(fp->yf_db, snp->ysn_stmt, kw);

        if (!yc_stmt_id_is_null(cid)) {
            file = snp->ysn_file;
            id = cid;
        }
    }

    va_start(vap, fmt);
    yc_fin_msg(fp, warn, file, id, fmt, vap);
    va_end(vap);
}

/*
 * Tree helpers
 */
const char *
yc_fin_modname (const yc_snode_t *snp)
{
    return snp->ysn_module ? snp->ysn_module->ymi_name : "";
}

/* Look for a direct child (no looking through choice) */
static yc_snode_t *
yc_fin_direct_child (yc_snode_t *parent, const yc_modinfo_t *module,
                     const char *name)
{
    yc_snode_t *snp;

    for (snp = parent->ysn_child; snp; snp = snp->ysn_next)
        if (snp->ysn_kind != YC_SN_CASE && snp->ysn_kind != YC_SN_CHOICE
                && snp->ysn_module == module
                && strcmp(snp->ysn_name, name) == 0)
            return snp;

    return NULL;
}

/*
 * Split "pfx:name" into the module the node is in and the name.  The
 * prefix resolves through "file"; an unprefixed name is in "dflt".
 * Return the module (NULL, with an error reported, for a bad prefix)
 * and set *namep, which points into a copy the caller frees.
 */
yc_modinfo_t *
yc_fin_qname (yc_finish_t *fp, yc_modinfo_t *file, yc_modinfo_t *dflt,
              yc_stmt_id_t id, const char *text, char **copyp,
              const char **namep)
{
    char *copy = strdup(text);
    char *colon;
    yc_modinfo_t *mod;

    *copyp = copy;
    *namep = copy;
    if (copy == NULL)
        return NULL;

    colon = strchr(copy, ':');
    if (colon == NULL)
        return dflt;

    *colon = '\0';
    *namep = colon + 1;
    mod = yc_load_prefix_mod(file, copy);
    if (mod == NULL) {
        yc_fin_error(fp, file, id, "unknown prefix '%s' in '%s'", copy, text);
        return NULL;
    }

    return yc_defs_family(mod);
}

/* Is the leaf (or leaf-list) of a type that is not "empty" or the like? */
static yc_type_t *
yc_fin_type (const yc_snode_t *snp)
{
    return snp->ysn_eff_type ? snp->ysn_eff_type : snp->ysn_type;
}

/*
 * Keys (7950 7.8.2)
 */
static void
yc_fin_key_add (yc_snode_t *list, yc_snode_t *leaf)
{
    yc_snode_t **np;

    np = realloc(list->ysn_keys, (list->ysn_key_count + 1) * sizeof(*np));
    if (np == NULL)
        return;
    list->ysn_keys = np;
    np[list->ysn_key_count++] = leaf;
}

static void
yc_fin_keys (yc_finish_t *fp, yc_snode_t *snp)
{
    const char *p = snp->ysn_key;
    int version = snp->ysn_module ? snp->ysn_module->ymi_version : 11;

    if (p == NULL || *p == '\0') {
        if (snp->ysn_flags & YSNF_CONFIG)
            yc_fin_node_error(fp, snp,
                              "config list '%s' needs a key", snp->ysn_name);
        return;
    }

    while (*p) {
        yc_snode_t *leaf, *any;
        yc_modinfo_t *mod;
        const char *name;
        char *copy, *tok;
        size_t len;
        unsigned i;
        yc_stmt_id_t kid;
        yc_modinfo_t *file;

        while (isspace((unsigned char) *p))
            p += 1;
        if (*p == '\0')
            break;

        for (len = 0; p[len] && !isspace((unsigned char) p[len]); len++)
            continue;
        tok = strndup(p, len);
        p += len;
        if (tok == NULL)
            return;

        kid = yc_load_child(fp->yf_db, snp->ysn_stmt, YC_KW_KEY);
        file = snp->ysn_file;
        if (yc_stmt_id_is_null(kid) || file == NULL) {
            file = snp->ysn_loc_file;
            kid = snp->ysn_loc;
        }

        mod = yc_fin_qname(fp, file, snp->ysn_module, kid, tok, &copy, &name);
        if (mod == NULL) {
            free(copy);
            free(tok);
            continue;
        }

        leaf = yc_fin_direct_child(snp, mod, name);
        if (leaf == NULL) {
            any = yc_snode_data_child(snp, mod, name);
            if (any && any->ysn_kind == YC_SN_LEAF)
                yc_fin_error(fp, file, kid,
                             "key '%s' of list '%s' is inside a choice",
                             tok, snp->ysn_name);
            else
                yc_fin_error(fp, file, kid,
                             "key '%s' is not a child of list '%s'",
                             tok, snp->ysn_name);
        } else if (leaf->ysn_kind != YC_SN_LEAF) {
            yc_fin_error(fp, file, kid, "key '%s' of list '%s' is not a leaf",
                         tok, snp->ysn_name);
        } else {
            yc_type_t *typep = yc_fin_type(leaf);

            for (i = 0; i < snp->ysn_key_count; i++)
                if (snp->ysn_keys[i] == leaf)
                    break;

            if (i < snp->ysn_key_count) {
                yc_fin_error(fp, file, kid, "duplicate key '%s' in list '%s'",
                             tok, snp->ysn_name);
            } else {
                yc_fin_key_add(snp, leaf);
                leaf->ysn_flags |= YSNF_KEY;
            }

            if (typep && typep->yt_bt == YC_BT_EMPTY && version < 11)
                yc_fin_error(fp, file, kid,
                             "key '%s' may not be of type empty in YANG 1.0",
                             tok);

            if ((snp->ysn_flags & YSNF_CONFIG)
                    != (leaf->ysn_flags & YSNF_CONFIG))
                yc_fin_error(fp, file, kid,
                             "key '%s' must have the same config as list '%s'",
                             tok, snp->ysn_name);

            if (leaf->ysn_defaults.ysl_count > 0)
                yc_fin_error(fp, file, kid,
                             "key '%s' may not have a default", tok);

            if (leaf->ysn_flags & YSNF_MANDATORY)
                yc_fin_warn(fp, file, kid,
                            "mandatory on key '%s' is redundant", tok);
        }

        free(copy);
        free(tok);
    }
}

/*
 * Unique (7950 7.8.3): descendant schema node identifiers of leaves
 */
static void
yc_fin_unique_one (yc_finish_t *fp, yc_snode_t *list, yc_stmt_id_t cid,
                   yc_snode_set_t *setp)
{
    yc_modinfo_t *file = list->ysn_file ? list->ysn_file : list->ysn_loc_file;
    const char *arg = yc_stmt_arg(fp->yf_db, yc_stmt_addr(fp->yf_db, cid));
    const char *p = arg;

    if (arg == NULL)
        return;

    while (*p) {
        yc_snode_t *cur = list, *leaf = NULL;
        yc_modinfo_t *mod;
        char *tok, *step, *save, *copy;
        const char *name;
        size_t len;
        int bad = 0;

        while (isspace((unsigned char) *p))
            p += 1;
        if (*p == '\0')
            break;

        for (len = 0; p[len] && !isspace((unsigned char) p[len]); len++)
            continue;
        tok = strndup(p, len);
        p += len;
        if (tok == NULL)
            return;

        if (tok[0] == '/') {
            yc_fin_error(fp, file, cid,
                         "unique '%s' must be a descendant path", tok);
            free(tok);
            continue;
        }

        for (step = strtok_r(tok, "/", &save); step && !bad;
                step = strtok_r(NULL, "/", &save)) {
            yc_snode_t *next;

            if (cur->ysn_kind == YC_SN_LIST && cur != list) {
                yc_fin_error(fp, file, cid,
                             "unique '%s' passes through list '%s'",
                             arg, cur->ysn_name);
                bad = 1;
                break;
            }

            mod = yc_fin_qname(fp, file, list->ysn_module, cid, step,
                               &copy, &name);
            if (mod == NULL) {
                free(copy);
                bad = 1;
                break;
            }

            next = yc_snode_data_child(cur, mod, name);
            free(copy);
            if (next == NULL) {
                yc_fin_error(fp, file, cid,
                             "unique '%s': no node '%s'", arg, step);
                bad = 1;
                break;
            }
            cur = next;
            leaf = next;
        }

        if (!bad && leaf != NULL) {
            if (leaf->ysn_kind != YC_SN_LEAF) {
                yc_fin_error(fp, file, cid,
                             "unique '%s': '%s' is not a leaf",
                             arg, leaf->ysn_name);
            } else if ((leaf->ysn_flags & YSNF_CONFIG)
                       != (list->ysn_flags & YSNF_CONFIG)) {
                yc_fin_error(fp, file, cid,
                             "unique '%s': '%s' must have the same config"
                             " as list '%s'",
                             arg, leaf->ysn_name, list->ysn_name);
            } else {
                yc_snode_t **np = realloc(setp->yss_nodes,
                                (setp->yss_count + 1) * sizeof(*np));
                if (np) {
                    setp->yss_nodes = np;
                    np[setp->yss_count++] = leaf;
                }
            }
        }

        free(tok);
    }
}

static void
yc_fin_uniques (yc_finish_t *fp, yc_snode_t *snp)
{
    unsigned i;

    if (snp->ysn_unique_count == 0)
        return;

    snp->ysn_unique_sets = calloc(snp->ysn_unique_count,
                                  sizeof(*snp->ysn_unique_sets));
    if (snp->ysn_unique_sets == NULL)
        return;

    for (i = 0; i < snp->ysn_unique_count; i++)
        yc_fin_unique_one(fp, snp, snp->ysn_uniques[i],
                          &snp->ysn_unique_sets[i]);
}

/*
 * Defaults (7950 7.6.4, 7.7.2, 7.9.3) and mandatory (7.6.5, 7.9.4)
 */

/* Find the default statement holding "arg", for reporting */
static yc_stmt_id_t
yc_fin_default_stmt (yc_finish_t *fp, yc_snode_t *snp, const char *arg,
                     yc_modinfo_t **filep)
{
    yc_db_t *dbp = fp->yf_db;
    yc_stmt_id_t cid;

    *filep = snp->ysn_loc_file;
    if (yc_stmt_id_is_null(snp->ysn_stmt) || snp->ysn_file == NULL)
        return snp->ysn_loc;

    for (cid = yc_stmt_addr(dbp, snp->ysn_stmt)->ys_child;
            !yc_stmt_id_is_null(cid); cid = yc_stmt_addr(dbp, cid)->ys_next) {
        const char *text;

        if (yc_stmt_addr(dbp, cid)->ys_kw != YC_KW_DEFAULT)
            continue;
        text = yc_stmt_arg(dbp, yc_stmt_addr(dbp, cid));
        if (text && strcmp(text, arg) == 0) {
            *filep = snp->ysn_file;
            return cid;
        }
    }

    return snp->ysn_loc;
}

/* The default of the type (or of the nearest typedef that has one) */
static const char *
yc_fin_type_default (yc_finish_t *fp, const yc_type_t *typep)
{
    for (; typep; typep = typep->yt_parent) {
        if (typep->yt_def && !yc_stmt_id_is_null(typep->yt_def->yd_stmt)) {
            yc_stmt_id_t did = yc_load_child(fp->yf_db,
                                             typep->yt_def->yd_stmt,
                                             YC_KW_DEFAULT);
            if (!yc_stmt_id_is_null(did))
                return yc_stmt_arg(fp->yf_db, yc_stmt_addr(fp->yf_db, did));
        }
    }

    return NULL;
}

static void
yc_fin_defaults_check (yc_finish_t *fp, yc_snode_t *snp)
{
    yc_type_t *typep = yc_fin_type(snp);
    yc_modinfo_t *file;
    yc_vctx_t ctx;
    unsigned i;

    if (typep == NULL || (typep->yt_flags & YTF_BAD))
        return;

    for (i = 0; i < snp->ysn_defaults.ysl_count; i++) {
        const char *arg = snp->ysn_defaults.ysl_items[i];
        yc_stmt_id_t did;
        yc_verr_t err;
        char *canon = NULL;

        did = yc_fin_default_stmt(fp, snp, arg, &file);
        yc_vctx_module(fp->yf_msp, file ? file : snp->ysn_loc_file, &ctx);
        ctx.yv_flags = YVF_STMT;

        if (yc_value_check(typep, arg, &ctx, &canon, &err) < 0) {
            yc_fin_error(fp, file, did, "default '%s' is not valid: %s",
                         arg, err.yve_reason);
            continue;
        }

        if (canon && strcmp(canon, arg) != 0) {
            char *dup = strdup(canon);

            if (dup) {
                free(snp->ysn_defaults.ysl_items[i]);
                snp->ysn_defaults.ysl_items[i] = dup;
            }
        }
        free(canon);
    }
}

static void
yc_fin_leaf_defaults (yc_finish_t *fp, yc_snode_t *snp)
{
    int own = snp->ysn_defaults.ysl_count > 0;

    if (snp->ysn_kind == YC_SN_LEAF && own
            && (snp->ysn_flags & YSNF_MANDATORY))
        yc_fin_sub_report(fp, 0, snp, YC_KW_DEFAULT,
                          "mandatory leaf '%s' may not have a default",
                          snp->ysn_name);

    if (snp->ysn_kind == YC_SN_LEAF_LIST && own && snp->ysn_min > 0)
        yc_fin_sub_report(fp, 0, snp, YC_KW_DEFAULT,
                          "leaf-list '%s' has min-elements and a default",
                          snp->ysn_name);

    /* A leaf without a default inherits the default of its type */
    if (!own && !(snp->ysn_flags & (YSNF_MANDATORY | YSNF_KEY))
            && !(snp->ysn_kind == YC_SN_LEAF_LIST && snp->ysn_min > 0)) {
        const char *dflt = yc_fin_type_default(fp, snp->ysn_type);

        if (dflt) {
            yc_build_default_add(snp, dflt);
            snp->ysn_flags |= YSNF_TYPE_DEFAULT;
        }
    }

    /* A default taken from a typedef was checked with the typedef */
    if (snp->ysn_defaults.ysl_count > 0
            && (!(snp->ysn_flags & YSNF_TYPE_DEFAULT)
                || (snp->ysn_eff_type && snp->ysn_eff_type != snp->ysn_type)))
        yc_fin_defaults_check(fp, snp);
}

/* Does this child make its parent mandatory (7950 3.1)? */
static int
yc_fin_is_mandatory (const yc_snode_t *snp)
{
    if (snp->ysn_flags & YSNF_DISABLED)
        return 0;
    if (snp->ysn_flags & YSNF_MANDATORY)
        return 1;
    return (snp->ysn_kind == YC_SN_LIST || snp->ysn_kind == YC_SN_LEAF_LIST)
        && snp->ysn_min > 0;
}

static void
yc_fin_choice_default (yc_finish_t *fp, yc_snode_t *snp)
{
    yc_snode_t *cp, *kid;

    if (snp->ysn_default_case == NULL)
        return;

    if (snp->ysn_flags & YSNF_MANDATORY)
        yc_fin_sub_report(fp, 0, snp, YC_KW_DEFAULT,
                          "mandatory choice '%s' may not have a default",
                          snp->ysn_name);

    for (cp = snp->ysn_child; cp; cp = cp->ysn_next)
        if (cp->ysn_kind == YC_SN_CASE
                && strcmp(cp->ysn_name, snp->ysn_default_case) == 0)
            break;

    if (cp == NULL) {
        yc_fin_sub_report(fp, 0, snp, YC_KW_DEFAULT,
                          "default case '%s' not found in choice '%s'",
                          snp->ysn_default_case, snp->ysn_name);
        return;
    }

    for (kid = cp->ysn_child; kid; kid = kid->ysn_next)
        if (yc_fin_is_mandatory(kid))
            yc_fin_sub_report(fp, 0, snp, YC_KW_DEFAULT,
                              "default case '%s' of choice '%s' holds"
                              " mandatory node '%s'",
                              cp->ysn_name, snp->ysn_name, kid->ysn_name);
}

static void
yc_fin_minmax (yc_finish_t *fp, yc_snode_t *snp)
{
    if (snp->ysn_max != 0 && snp->ysn_min > snp->ysn_max)
        yc_fin_sub_report(fp, 0, snp, YC_KW_MIN_ELEMENTS,
                          "min-elements %u is more than max-elements %u"
                          " in '%s'", snp->ysn_min, snp->ysn_max,
                          snp->ysn_name);
}

/*
 * The walk
 */
static void
yc_fin_walk (yc_finish_t *fp, yc_snode_t *snp, yc_fin_func_t func)
{
    yc_snode_t *kid;

    for (kid = snp->ysn_child; kid; kid = kid->ysn_next) {
        if (kid->ysn_flags & YSNF_DISABLED)
            continue;
        func(fp, kid);
        yc_fin_walk(fp, kid, func);
    }
}

void
yc_fin_run_all (yc_finish_t *fp, yc_fin_func_t func)
{
    unsigned i;

    for (i = 0; i < YC_FIN_ROOTS; i++)
        if (fp->yf_roots[i])
            yc_fin_walk(fp, fp->yf_roots[i], func);
}

static void
yc_fin_stage_list (yc_finish_t *fp, yc_snode_t *snp)
{
    if (snp->ysn_kind == YC_SN_LIST) {
        yc_fin_keys(fp, snp);
        yc_fin_uniques(fp, snp);
    }
}

static void
yc_fin_stage_defaults (yc_finish_t *fp, yc_snode_t *snp)
{
    switch (snp->ysn_kind) {
    case YC_SN_LEAF:
    case YC_SN_LEAF_LIST:
        yc_fin_leaf_defaults(fp, snp);
        break;
    case YC_SN_CHOICE:
        yc_fin_choice_default(fp, snp);
        break;
    default:
        break;
    }

    if (snp->ysn_kind == YC_SN_LIST || snp->ysn_kind == YC_SN_LEAF_LIST)
        yc_fin_minmax(fp, snp);
}

void
yc_finish_snode_free (yc_snode_t *snp)
{
    unsigned i;

    free(snp->ysn_keys);
    if (snp->ysn_unique_sets) {
        for (i = 0; i < snp->ysn_unique_count; i++)
            free(snp->ysn_unique_sets[i].yss_nodes);
        free(snp->ysn_unique_sets);
    }
    free(snp->ysn_lrefs);

    for (i = 0; i < snp->ysn_must_count; i++)
        free(snp->ysn_musts[i].yse_canon);
    for (i = 0; i < snp->ysn_when_count; i++)
        free(snp->ysn_whens[i].yse_canon);
}

void
yc_finish_run (yc_modset_t *msp)
{
    yc_finish_t fin;
    unsigned i;

    memset(&fin, 0, sizeof(fin));
    fin.yf_msp = msp;
    fin.yf_db = msp->yms_db;
    fin.yf_defs = msp->yms_defs;
    for (i = 0; i < YC_FIN_ROOTS; i++)
        fin.yf_roots[i] = yc_build_root(msp, YC_SN_ROOT_DATA + i);

    yc_fin_stage_leafref(&fin);
    yc_fin_run_all(&fin, yc_fin_stage_list);
    yc_fin_run_all(&fin, yc_fin_stage_defaults);
    yc_fin_stage_xpath(&fin);
    yc_fin_stage_ext(&fin);
}

void
yc_fin_stage_ext (yc_finish_t *fp __attribute__((unused)))
{
}

/*
 * The dump: keys, unique sets, leafref targets and the defaults that
 * apply, one line each, in tree order.
 */
static void
yc_fin_path (FILE *fp, const yc_snode_t *snp)
{
    if (snp->ysn_parent && snp->ysn_parent->ysn_kind < YC_SN_ROOT_DATA)
        yc_fin_path(fp, snp->ysn_parent);
    if (snp->ysn_kind < YC_SN_ROOT_DATA)
        fprintf(fp, "/%s", snp->ysn_name);
}

static void
yc_fin_dump_node (FILE *fp, const yc_snode_t *snp)
{
    unsigned i, j;

    if (snp->ysn_kind == YC_SN_LIST
            && (snp->ysn_key_count > 0 || snp->ysn_unique_count > 0)) {
        fprintf(fp, "list ");
        yc_fin_path(fp, snp);
        fprintf(fp, ": key");
        for (i = 0; i < snp->ysn_key_count; i++)
            fprintf(fp, " %s", snp->ysn_keys[i]->ysn_name);
        for (i = 0; snp->ysn_unique_sets && i < snp->ysn_unique_count; i++) {
            if (snp->ysn_unique_sets[i].yss_count == 0)
                continue;
            fprintf(fp, "; unique {");
            for (j = 0; j < snp->ysn_unique_sets[i].yss_count; j++)
                fprintf(fp, "%s%s", j ? " " : "",
                        snp->ysn_unique_sets[i].yss_nodes[j]->ysn_name);
            fprintf(fp, "}");
        }
        fprintf(fp, "\n");
    }

    for (i = 0; i < snp->ysn_lref_count; i++) {
        fprintf(fp, "leafref ");
        yc_fin_path(fp, snp);
        fprintf(fp, " -> ");
        yc_fin_path(fp, snp->ysn_lrefs[i].ylr_target);
        fprintf(fp, "\n");
    }

    if (snp->ysn_eff_type && snp->ysn_eff_type != snp->ysn_type) {
        fprintf(fp, "eff-type ");
        yc_fin_path(fp, snp);
        fprintf(fp, ": %s\n", yc_bt_name(snp->ysn_eff_type->yt_bt));
    }

    if (snp->ysn_defaults.ysl_count > 0) {
        fprintf(fp, "default ");
        yc_fin_path(fp, snp);
        fprintf(fp, ":");
        for (i = 0; i < snp->ysn_defaults.ysl_count; i++)
            fprintf(fp, " '%s'", snp->ysn_defaults.ysl_items[i]);
        if (snp->ysn_flags & YSNF_TYPE_DEFAULT)
            fprintf(fp, " (from type)");
        fprintf(fp, "\n");
    }

    if (snp->ysn_default_case) {
        fprintf(fp, "default-case ");
        yc_fin_path(fp, snp);
        fprintf(fp, ": %s\n", snp->ysn_default_case);
    }
}

static void
yc_fin_dump_walk (FILE *fp, const yc_snode_t *snp)
{
    const yc_snode_t *kid;

    for (kid = snp->ysn_child; kid; kid = kid->ysn_next) {
        if (kid->ysn_flags & YSNF_DISABLED)
            continue;
        yc_fin_dump_node(fp, kid);
        yc_fin_dump_walk(fp, kid);
    }
}

static void
yc_fin_dump_ext (FILE *fp, const char *what, const yc_snode_t *snp)
{
    const yc_snode_t *kid;

    for (kid = snp->ysn_child; kid; kid = kid->ysn_next) {
        fprintf(fp, "%s ", what);
        yc_fin_path(fp, kid);
        fprintf(fp, ": %s", yc_sn_name(kid->ysn_kind));
        if (kid->ysn_type)
            fprintf(fp, " %s", yc_bt_name(kid->ysn_type->yt_bt));
        fprintf(fp, "\n");
        yc_fin_dump_ext(fp, what, kid);
    }
}

void
yc_finish_dump (yc_modset_t *msp, FILE *fp)
{
    const yc_annot_t *ap;
    unsigned i, count;

    for (i = 0; i < YC_FIN_ROOTS; i++) {
        yc_snode_t *root = yc_build_root(msp, YC_SN_ROOT_DATA + i);

        if (root)
            yc_fin_dump_walk(fp, root);
    }

    ap = yc_build_annots(msp, &count);
    for (i = 0; i < count; i++)
        fprintf(fp, "annotation %s:%s: %s\n", ap[i].yan_module->ymi_name,
                ap[i].yan_name,
                ap[i].yan_type ? yc_bt_name(ap[i].yan_type->yt_bt) : "?");

    yc_fin_dump_ext(fp, "yang-data",
                    yc_build_root(msp, YC_SN_ROOT_YANGDATA));
    yc_fin_dump_ext(fp, "structure",
                    yc_build_root(msp, YC_SN_ROOT_STRUCT));
}
