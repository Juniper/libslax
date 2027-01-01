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
 * Leafref resolution (7950 9.9.2).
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
 * The leafref types of a type: the type itself, or the leafref
 * members of a union (to any depth).
 */
typedef struct yc_lr_list_s {
    yc_type_t **yll_types;
    unsigned yll_count;
} yc_lr_list_t;

static void
yc_lr_collect (yc_type_t *typep, yc_lr_list_t *lp, unsigned depth)
{
    unsigned i;

    if (typep == NULL || depth > 16 || (typep->yt_flags & YTF_BAD))
        return;

    if (typep->yt_bt == YC_BT_LEAFREF) {
        yc_type_t **np = realloc(lp->yll_types,
                                 (lp->yll_count + 1) * sizeof(*np));

        if (np) {
            lp->yll_types = np;
            np[lp->yll_count++] = typep;
        }
    } else if (typep->yt_bt == YC_BT_UNION) {
        for (i = 0; i < typep->yt_member_count; i++)
            yc_lr_collect(typep->yt_members[i], lp, depth + 1);
    }
}

/* The state of the resolution of one path */
typedef struct yc_lr_s {
    yc_finish_t *ylr_fin;
    yc_snode_t *ylr_node;	/* The leaf that holds the type */
    yc_modinfo_t *ylr_file;	/* Where the path is written */
    yc_stmt_id_t ylr_stmt;	/* The path statement */
    yc_modinfo_t *ylr_default;	/* Module of unprefixed names */
    const char *ylr_text;	/* The whole path */
    const char *ylr_p;		/* Cursor */
    int ylr_failed;
    int ylr_skip;		/* Path is in an unbuilt module */
} yc_lr_t;

static void
yc_lr_error (yc_lr_t *lrp, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

static void
yc_lr_error (yc_lr_t *lrp, const char *fmt, ...)
{
    char msg[400];
    va_list vap;

    if (lrp->ylr_failed)
        return;
    lrp->ylr_failed = 1;

    va_start(vap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, vap);
    va_end(vap);

    yc_fin_error(lrp->ylr_fin, lrp->ylr_file, lrp->ylr_stmt,
                 "leafref path '%s': %s", lrp->ylr_text, msg);
}

static void
yc_lr_ws (yc_lr_t *lrp)
{
    while (isspace((unsigned char) *lrp->ylr_p))
        lrp->ylr_p += 1;
}

static int
yc_lr_is_id (int ch)
{
    return isalnum(ch) || ch == '_' || ch == '-' || ch == '.';
}

/*
 * Read a node identifier: "name" or "prefix:name".  The module comes
 * back as the owner of the namespace (NULL if the prefix is bad).
 */
static int
yc_lr_ident (yc_lr_t *lrp, yc_modinfo_t **modp, char *name, size_t size)
{
    const char *p = lrp->ylr_p;
    char first[128], tmp[128];
    size_t len;

    for (len = 0; yc_lr_is_id(p[len]); len++)
        continue;
    if (len == 0 || len >= sizeof(first)) {
        yc_lr_error(lrp, "node name expected at '%.20s'", p);
        return -1;
    }
    memcpy(first, p, len);
    first[len] = '\0';
    p += len;

    *modp = lrp->ylr_default;
    snprintf(name, size, "%s", first);

    if (*p == ':') {
        size_t nlen;

        p += 1;
        for (nlen = 0; yc_lr_is_id(p[nlen]); nlen++)
            continue;
        if (nlen == 0 || nlen >= sizeof(tmp)) {
            yc_lr_error(lrp, "node name expected after '%s:'", first);
            return -1;
        }
        memcpy(tmp, p, nlen);
        tmp[nlen] = '\0';
        p += nlen;
        snprintf(name, size, "%s", tmp);

        *modp = yc_load_prefix_mod(lrp->ylr_file, first);
        if (*modp == NULL) {
            yc_lr_error(lrp, "unknown prefix '%s'", first);
            return -1;
        }
        *modp = yc_defs_family(*modp);
    }

    lrp->ylr_p = p;
    return 0;
}

/* The data parent of a node; the root above the top-level nodes */
static yc_snode_t *
yc_lr_up (yc_snode_t *snp)
{
    if (snp->ysn_kind >= YC_SN_ROOT_DATA)
        return NULL;
    return snp->ysn_dparent ? snp->ysn_dparent : snp->ysn_parent;
}

/* Find a child by name, looking through choice and case */
static yc_snode_t *
yc_lr_child (yc_snode_t *parent, yc_modinfo_t *mod, const char *name)
{
    yc_snode_t *kid, *found;

    for (kid = parent->ysn_child; kid; kid = kid->ysn_next) {
        if (kid->ysn_kind == YC_SN_CHOICE || kid->ysn_kind == YC_SN_CASE) {
            found = yc_lr_child(kid, mod, name);
            if (found)
                return found;
        } else if (kid->ysn_kind == YC_SN_INPUT
                   || kid->ysn_kind == YC_SN_OUTPUT) {
            if (strcmp(kid->ysn_name, name) == 0)
                return kid;
        } else if (kid->ysn_module == mod
                   && strcmp(kid->ysn_name, name) == 0) {
            return kid;
        }
    }

    return NULL;
}

/* Is "name" one of the keys of the list? (keys are settled later) */
static int
yc_lr_is_key (yc_snode_t *list, const char *name)
{
    const char *p = list->ysn_key;

    if (p == NULL || list->ysn_kind != YC_SN_LIST)
        return 0;

    while (*p) {
        size_t len;
        const char *colon;

        while (isspace((unsigned char) *p))
            p += 1;
        for (len = 0; p[len] && !isspace((unsigned char) p[len]); len++)
            continue;
        colon = memchr(p, ':', len);
        if (colon) {
            len -= (colon + 1) - p;
            p = colon + 1;
        }
        if (len == strlen(name) && strncmp(p, name, len) == 0)
            return 1;
        p += len;
    }

    return 0;
}

/*
 * A predicate: "[" key "=" current()/../x "]".  The key is a key of
 * the list "step"; the right side is a path from the leaf.
 */
static void
yc_lr_predicate (yc_lr_t *lrp, yc_snode_t *step)
{
    yc_modinfo_t *mod;
    char name[128];
    yc_snode_t *key, *cur;

    lrp->ylr_p += 1;			/* "[" */
    yc_lr_ws(lrp);

    if (yc_lr_ident(lrp, &mod, name, sizeof(name)) < 0)
        return;

    key = yc_lr_child(step, mod, name);
    if (key == NULL || key->ysn_kind != YC_SN_LEAF)
        yc_lr_error(lrp, "predicate key '%s' is not a leaf of '%s'",
                    name, step->ysn_name);
    else if (!yc_lr_is_key(step, name))
        yc_lr_error(lrp, "predicate '%s' is not a key of '%s'", name,
                    step->ysn_name);

    yc_lr_ws(lrp);
    if (*lrp->ylr_p != '=') {
        yc_lr_error(lrp, "'=' expected in predicate");
        return;
    }
    lrp->ylr_p += 1;
    yc_lr_ws(lrp);

    if (strncmp(lrp->ylr_p, "current", 7) == 0) {
        lrp->ylr_p += 7;
        yc_lr_ws(lrp);
        if (lrp->ylr_p[0] != '(') {
            yc_lr_error(lrp, "'(' expected after current");
            return;
        }
        lrp->ylr_p += 1;
        yc_lr_ws(lrp);
        if (lrp->ylr_p[0] != ')') {
            yc_lr_error(lrp, "')' expected after 'current('");
            return;
        }
        lrp->ylr_p += 1;
        yc_lr_ws(lrp);
        if (*lrp->ylr_p != '/') {
            yc_lr_error(lrp, "'/' expected after current()");
            return;
        }

        cur = lrp->ylr_node;
        while (*lrp->ylr_p == '/') {
            lrp->ylr_p += 1;
            yc_lr_ws(lrp);

            if (strncmp(lrp->ylr_p, "..", 2) == 0) {
                lrp->ylr_p += 2;
                cur = cur ? yc_lr_up(cur) : NULL;
                if (cur == NULL) {
                    yc_lr_error(lrp, "predicate goes above the root");
                    return;
                }
            } else {
                if (yc_lr_ident(lrp, &mod, name, sizeof(name)) < 0)
                    return;
                cur = yc_lr_child(cur, mod, name);
                if (cur == NULL) {
                    yc_lr_error(lrp, "no node '%s' in predicate", name);
                    return;
                }
            }
            yc_lr_ws(lrp);
        }

        if (cur->ysn_kind != YC_SN_LEAF && cur->ysn_kind != YC_SN_LEAF_LIST)
            yc_lr_error(lrp, "predicate value '%s' is not a leaf",
                        cur->ysn_name);
    } else {
        /* Older form: a node name, as seen from the leaf's parent */
        if (yc_lr_ident(lrp, &mod, name, sizeof(name)) < 0)
            return;
        cur = yc_lr_up(lrp->ylr_node);
        if (cur == NULL || yc_lr_child(cur, mod, name) == NULL)
            yc_lr_error(lrp, "no node '%s' in predicate", name);
    }

    yc_lr_ws(lrp);
    if (*lrp->ylr_p != ']') {
        yc_lr_error(lrp, "']' expected at '%.20s'", lrp->ylr_p);
        return;
    }
    lrp->ylr_p += 1;
}

/* Take the predicates after a step */
static void
yc_lr_predicates (yc_lr_t *lrp, yc_snode_t *step)
{
    yc_lr_ws(lrp);
    while (!lrp->ylr_failed && *lrp->ylr_p == '[') {
        yc_lr_predicate(lrp, step);
        yc_lr_ws(lrp);
    }
}

/* Resolve one path; return the node it names, or NULL */
static yc_snode_t *
yc_lr_resolve (yc_lr_t *lrp)
{
    yc_finish_t *fp = lrp->ylr_fin;
    yc_snode_t *cur = NULL;
    yc_modinfo_t *mod;
    char name[128];
    int absolute;

    yc_lr_ws(lrp);
    absolute = (*lrp->ylr_p == '/');

    if (!absolute) {
        cur = lrp->ylr_node;
        if (strncmp(lrp->ylr_p, "..", 2) != 0) {
            yc_lr_error(lrp, "path must start with '/' or '..'");
            return NULL;
        }

        while (strncmp(lrp->ylr_p, "..", 2) == 0) {
            lrp->ylr_p += 2;
            cur = yc_lr_up(cur);
            if (cur == NULL) {
                yc_lr_error(lrp, "'..' goes above the root");
                return NULL;
            }
            yc_lr_ws(lrp);
            if (*lrp->ylr_p != '/') {
                yc_lr_error(lrp, "'/' expected after '..'");
                return NULL;
            }
            lrp->ylr_p += 1;
            yc_lr_ws(lrp);
        }
    }

    for (;;) {
        if (absolute) {
            if (*lrp->ylr_p != '/')
                break;
            lrp->ylr_p += 1;
            yc_lr_ws(lrp);
        }

        if (yc_lr_ident(lrp, &mod, name, sizeof(name)) < 0)
            return NULL;

        if (cur == NULL) {
            /*
             * A yang-data or structure tree is its own root; other
             * nodes see the data, rpc and notification roots.
             * The loop below is skipped when the tree was searched.
             */
            yc_snode_t *top = lrp->ylr_node;
            unsigned i, last = 3;

            while (top->ysn_parent && top->ysn_kind < YC_SN_ROOT_DATA)
                top = top->ysn_parent;

            if (top->ysn_kind == YC_SN_ROOT_STRUCT) {
                cur = yc_lr_child(top, mod, name);
                last = 0;
            } else if (top->ysn_kind == YC_SN_ROOT_YANGDATA) {
                /* The yang-data name is not part of the path */
                yc_snode_t *wrap = lrp->ylr_node;

                while (wrap->ysn_parent != top)
                    wrap = wrap->ysn_parent;
                cur = yc_lr_child(wrap, mod, name);
                last = 0;
            }

            for (i = 0; i < last && cur == NULL; i++)
                if (fp->yf_roots[i])
                    cur = yc_lr_child(fp->yf_roots[i], mod, name);

            /*
             * A module that is only imported has no data tree, so a
             * typedef of its that names its own nodes cannot be
             * checked; the path is left unresolved.
             */
            if (cur == NULL && !(mod->ymi_flags & YMF_IMPLEMENTED)) {
                lrp->ylr_skip = 1;
                return NULL;
            }
        } else {
            cur = yc_lr_child(cur, mod, name);
        }

        if (cur == NULL) {
            yc_lr_error(lrp, "no node '%s'", name);
            return NULL;
        }

        yc_lr_predicates(lrp, cur);
        if (lrp->ylr_failed)
            return NULL;

        yc_lr_ws(lrp);
        if (*lrp->ylr_p == '\0')
            break;

        if (*lrp->ylr_p != '/') {
            yc_lr_error(lrp, "unexpected '%.20s'", lrp->ylr_p);
            return NULL;
        }

        /* A relative path takes its next step after the "/" */
        if (!absolute) {
            lrp->ylr_p += 1;
            yc_lr_ws(lrp);
        }
    }

    return cur;
}

/* Find the type in the typedef chain that holds the path statement */
static yc_type_t *
yc_lr_holder (yc_finish_t *fp, yc_type_t *typep)
{
    for (; typep; typep = typep->yt_parent) {
        if (yc_stmt_id_is_null(typep->yt_stmt))
            continue;
        if (!yc_stmt_id_is_null(yc_load_child(fp->yf_db, typep->yt_stmt,
                                              YC_KW_PATH)))
            return typep;
    }

    return NULL;
}

static void
yc_lr_add (yc_snode_t *snp, yc_type_t *typep, yc_snode_t *target)
{
    yc_lref_t *np = realloc(snp->ysn_lrefs,
                            (snp->ysn_lref_count + 1) * sizeof(*np));

    if (np == NULL)
        return;
    snp->ysn_lrefs = np;
    np[snp->ysn_lref_count].ylr_type = typep;
    np[snp->ysn_lref_count].ylr_target = target;
    snp->ysn_lref_count += 1;
}

static void
yc_lr_one (yc_finish_t *fp, yc_snode_t *snp, yc_type_t *typep)
{
    yc_type_t *holder = yc_lr_holder(fp, typep);
    yc_lr_t lr;
    yc_snode_t *target;

    if (holder == NULL || holder->yt_path == NULL)
        return;

    memset(&lr, 0, sizeof(lr));
    lr.ylr_fin = fp;
    lr.ylr_node = snp;
    lr.ylr_file = holder->yt_mod;
    lr.ylr_stmt = yc_load_child(fp->yf_db, holder->yt_stmt, YC_KW_PATH);
    lr.ylr_text = holder->yt_path;
    lr.ylr_p = holder->yt_path;

    /* A path written in a typedef names things in the typedef's module */
    if (holder == typep && snp->ysn_type && snp->ysn_type->yt_def == NULL)
        lr.ylr_default = snp->ysn_module;
    else
        lr.ylr_default = yc_defs_family(holder->yt_mod);

    target = yc_lr_resolve(&lr);
    if (target == NULL)
        return;

    if (target->ysn_kind != YC_SN_LEAF && target->ysn_kind != YC_SN_LEAF_LIST) {
        yc_lr_error(&lr, "'%s' is a %s, not a leaf or leaf-list",
                    target->ysn_name, yc_sn_name(target->ysn_kind));
        return;
    }

    if ((snp->ysn_flags & YSNF_CONFIG) && !(target->ysn_flags & YSNF_CONFIG)
            && (typep->yt_flags & YTF_REQUIRE_INSTANCE)) {
        yc_lr_error(&lr, "config leaf '%s' refers to non-config '%s'",
                    snp->ysn_name, target->ysn_name);
        return;
    }

    yc_lr_add(snp, typep, target);
}

static void
yc_fin_leafref_node (yc_finish_t *fp, yc_snode_t *snp)
{
    yc_lr_list_t list;
    unsigned i;

    if ((snp->ysn_kind != YC_SN_LEAF && snp->ysn_kind != YC_SN_LEAF_LIST)
            || snp->ysn_type == NULL)
        return;

    memset(&list, 0, sizeof(list));
    yc_lr_collect(snp->ysn_type, &list, 0);

    if (list.yll_count > 0)
        snp->ysn_flags |= YSNF_HAS_LEAFREF;

    for (i = 0; i < list.yll_count; i++)
        yc_lr_one(fp, snp, list.yll_types[i]);

    free(list.yll_types);
}

/*
 * Chains and cycles.  A leaf that is a leafref has the type of its
 * target; follow the chain, and report a leaf that leads back to
 * itself (through any member of a union as well).
 */
static yc_type_t *
yc_lr_effective (yc_finish_t *fp, yc_snode_t *snp)
{
    unsigned i;

    if (snp->ysn_lref_color == 2)
        return snp->ysn_eff_type ? snp->ysn_eff_type : snp->ysn_type;

    if (snp->ysn_lref_color == 1) {
        yc_fin_error(fp, snp->ysn_loc_file, snp->ysn_loc,
                     "leafref chain through '%s' leads back to itself",
                     snp->ysn_name);
        return NULL;
    }

    snp->ysn_lref_color = 1;

    for (i = 0; i < snp->ysn_lref_count; i++) {
        yc_type_t *tt = yc_lr_effective(fp, snp->ysn_lrefs[i].ylr_target);

        if (snp->ysn_type && snp->ysn_type->yt_bt == YC_BT_LEAFREF
                && snp->ysn_lref_count == 1 && tt
                && tt->yt_bt != YC_BT_LEAFREF)
            snp->ysn_eff_type = tt;
    }

    snp->ysn_lref_color = 2;
    return snp->ysn_eff_type ? snp->ysn_eff_type : snp->ysn_type;
}

static void
yc_fin_leafref_chain (yc_finish_t *fp, yc_snode_t *snp)
{
    if (snp->ysn_lref_count > 0)
        (void) yc_lr_effective(fp, snp);
}

void
yc_fin_stage_leafref (yc_finish_t *fp)
{
    yc_fin_run_all(fp, yc_fin_leafref_node);
    yc_fin_run_all(fp, yc_fin_leafref_chain);
}
