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
 * Apply an edit-config <config> to a datastore (RFC 6241 7.2, RFC 7950
 * 7.x and 8.3).  The edit has already passed the EDIT rules.
 */

#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "yc_vint.h"

typedef uint8_t yc_edop_t;
#define ED_NONE         0
#define ED_MERGE        1
#define ED_REPLACE      2
#define ED_CREATE       3
#define ED_DELETE       4
#define ED_REMOVE       5

typedef struct yc_ed_s {
    yc_valid_t *ye_vh;
    const yc_data_ops_t *ye_ops;
    void *ye_oc;
    yc_edit_opts_t ye_o;
    yc_dnode_t ye_config;
    yc_dnode_t *ye_touched;	/* Nodes the edit made or changed */
    unsigned ye_tcount;
    unsigned ye_tmax;
    unsigned ye_changes;	/* Count of real changes */
    unsigned ye_errors;
    int ye_stop;
} yc_ed_t;

void
yc_edit_opts_init (yc_edit_opts_t *opts)
{
    memset(opts, 0, sizeof(*opts));
    opts->yeo_defop = YC_DO_MERGE;
    opts->yeo_test = YC_TO_TEST_THEN_SET;
    opts->yeo_error = YC_EO_STOP;
}

/* Node access */

#define ED_FIRST(ed, dn) ((ed)->ye_ops->ydo_first_child((ed)->ye_oc, (dn)))
#define ED_NEXT(ed, dn) ((ed)->ye_ops->ydo_next_sibling((ed)->ye_oc, (dn)))
#define ED_NAME(ed, dn) ((ed)->ye_ops->ydo_name((ed)->ye_oc, (dn)))
#define ED_NS(ed, dn) ((ed)->ye_ops->ydo_namespace((ed)->ye_oc, (dn)))

static void
ed_touch (yc_ed_t *ed, yc_dnode_t dn)
{
    if (ed->ye_tcount == ed->ye_tmax) {
        unsigned max = ed->ye_tmax ? ed->ye_tmax * 2 : 64;
        yc_dnode_t *np = realloc(ed->ye_touched, max * sizeof(*np));

        if (np == NULL)
            return;
        ed->ye_touched = np;
        ed->ye_tmax = max;
    }
    ed->ye_touched[ed->ye_tcount++] = dn;
}

static int
ed_touched (yc_ed_t *ed, yc_dnode_t dn)
{
    for (unsigned i = 0; i < ed->ye_tcount; i++)
        if (ed->ye_touched[i] == dn)
            return TRUE;
    return FALSE;
}

/* Forget a node that is about to be freed, and those below it */
static void
ed_untouch (yc_ed_t *ed, yc_dnode_t dn)
{
    for (yc_dnode_t c = ED_FIRST(ed, dn); c; c = ED_NEXT(ed, c))
        ed_untouch(ed, c);
    for (unsigned i = 0; i < ed->ye_tcount; i++)
        if (ed->ye_touched[i] == dn) {
            ed->ye_touched[i] = ed->ye_touched[--ed->ye_tcount];
            return;
        }
}

/* Remove a node of the data, counting it as a change */
static void
ed_remove (yc_ed_t *ed, yc_dnode_t dn)
{
    ed_untouch(ed, dn);
    ed->ye_ops->ydo_remove(ed->ye_oc, dn);
    ed->ye_changes += 1;
}

static char *
ed_attr (yc_ed_t *ed, yc_dnode_t dn, const char *ns, const char *name)
{
    const char *ans, *an;
    char *value;

    for (unsigned i = 0; ed->ye_ops->ydo_attr(ed->ye_oc, dn, i, &ans, &an,
                                              &value) == 0; i++) {
        if (ans && strcmp(ans, ns) == 0 && strcmp(an, name) == 0)
            return value;
        free(value);
    }
    return NULL;
}

static char *
ed_trim (const char *text)
{
    const char *end;
    char *out;

    if (text == NULL)
        return strdup("");
    while (isspace((unsigned char) *text))
        text += 1;
    end = text + strlen(text);
    while (end > text && isspace((unsigned char) end[-1]))
        end -= 1;
    out = malloc(end - text + 1);
    if (out) {
        memcpy(out, text, end - text);
        out[end - text] = '\0';
    }
    return out;
}

/* The canonical value of a leaf or leaf-list node's text */
static char *
ed_value (yc_ed_t *ed, uint32_t snum, yc_dnode_t dn)
{
    yc_valid_t *vh = ed->ye_vh;
    yc_snode_rec_t *srp = yc_vh_snode(vh, snum);
    char *text = ed->ye_ops->ydo_text(ed->ye_oc, dn);
    char *trim = ed_trim(text), *canon = NULL;
    uint32_t tnum = srp ? yc_vleaf_type(vh, srp) : 0;
    yc_verr_t err;

    free(text);
    if (trim && tnum
            && yc_vtype_check(vh, tnum, trim, dn, &canon, &err) == 0
            && canon) {
        free(trim);
        return canon;
    }
    free(canon);
    return trim;
}

/* Error reporting.  The path is made from the edit's nodes. */

static char *
ed_path (yc_ed_t *ed, yc_dnode_t dn)
{
    yc_dnode_t chain[64];
    unsigned depth = 0;
    size_t len = 1;
    char *out;
    const char *last = NULL;

    for ( ; dn && dn != ed->ye_config && depth < 64;
                dn = ed->ye_ops->ydo_parent(ed->ye_oc, dn))
        chain[depth++] = dn;

    out = calloc(1, 1);
    for (unsigned i = depth; out && i > 0; i--) {
        const char *ns = ED_NS(ed, chain[i - 1]);
        const yc_vmod_t *vmp = ns ? yc_vmod_by_ns(ed->ye_vh, ns) : NULL;
        const char *name = ED_NAME(ed, chain[i - 1]);
        const char *mod = vmp ? vmp->yvm_name : NULL;
        size_t add = strlen(name) + (mod ? strlen(mod) : 0) + 3;
        char *np = realloc(out, len + add);

        if (np == NULL)
            break;
        out = np;
        snprintf(out + len - 1, add + 1, "/%s%s%s",
                 mod && (last == NULL || strcmp(mod, last)) ? mod : "",
                 mod && (last == NULL || strcmp(mod, last)) ? ":" : "", name);
        len = strlen(out) + 1;
        if (mod)
            last = mod;
    }
    return out;
}

static void
ed_err (yc_ed_t *ed, int tag, const char *app_tag, yc_dnode_t dn,
        const char *iname, const char *ivalue, const char *msg)
{
    char *path = ed_path(ed, dn);
    yc_vrep_t rep = {
        .yvr_type = YC_ET_APPLICATION, .yvr_severity = YC_ES_ERROR,
        .yvr_tag = tag, .yvr_app_tag = app_tag, .yvr_dnode = dn,
        .yvr_info_name = iname, .yvr_info_value = ivalue, .yvr_path = path,
    };

    yc_vreport(ed->ye_vh, &rep, "%s", msg);
    free(path);
    ed->ye_errors += 1;
    if (ed->ye_o.yeo_error != YC_EO_CONTINUE)
        ed->ye_stop = TRUE;
}

/* Schema lookups */

static uint32_t
ed_find_snode (yc_ed_t *ed, uint32_t sparent, yc_dnode_t dn)
{
    yc_valid_t *vh = ed->ye_vh;
    const char *ns = ED_NS(ed, dn);
    const yc_vmod_t *vmp = ns ? yc_vmod_by_ns(vh, ns) : NULL;

    if (vmp == NULL && ns == NULL) {
        yc_snode_rec_t *pp = yc_vh_snode(vh, sparent);

        if (pp)
            vmp = yc_vmod_by_num(vh,
                        yc_module_id_atom_of(pp->ysn_module).pfa_atom);
    }
    return vmp ? yc_vfind_child(vh, sparent, vmp->yvm_num, ED_NAME(ed, dn)) : 0;
}

/* The namespace of the module that owns a schema node */
static const char *
ed_snode_ns (yc_ed_t *ed, yc_snode_rec_t *srp)
{
    const yc_vmod_t *vmp = yc_vmod_by_num(ed->ye_vh,
                        yc_module_id_atom_of(srp->ysn_module).pfa_atom);

    return vmp ? vmp->yvm_ns : NULL;
}

/* True if "dn" is an instance of schema node "snum" */
static int
ed_is_instance (yc_ed_t *ed, yc_dnode_t dn, uint32_t snum, yc_snode_rec_t *srp)
{
    const char *ns = ED_NS(ed, dn);
    const char *sns = ed_snode_ns(ed, srp);

    if (strcmp(ED_NAME(ed, dn), yc_vh_snode_name(ed->ye_vh, snum)) != 0)
        return FALSE;
    return ns == NULL || sns == NULL || strcmp(ns, sns) == 0;
}

/* Find the child of "dn" that is a leaf of the module of "srp" */
static yc_dnode_t
ed_child_named (yc_ed_t *ed, yc_dnode_t dn, uint32_t snum)
{
    yc_snode_rec_t *srp = yc_vh_snode(ed->ye_vh, snum);

    for (yc_dnode_t c = ED_FIRST(ed, dn); c; c = ED_NEXT(ed, c))
        if (ed_is_instance(ed, c, snum, srp))
            return c;
    return NULL;
}

/* Do the keys (or the value) of two instances of "snum" agree? */
static int
ed_same_entry (yc_ed_t *ed, uint32_t snum, yc_dnode_t a, yc_dnode_t b)
{
    yc_valid_t *vh = ed->ye_vh;
    yc_snode_rec_t *srp = yc_vh_snode(vh, snum);
    int same = TRUE;

    if (srp->ysn_kind == YC_SN_LEAF_LIST) {
        char *av = ed_value(ed, snum, a), *bv = ed_value(ed, snum, b);

        same = av && bv && strcmp(av, bv) == 0;
        free(av);
        free(bv);
        return same;
    }

    unsigned kcount = yc_list_count(vh->yv_db, srp->ysn_keys);
    const uint32_t *kitems = yc_list_items(vh->yv_db, srp->ysn_keys);

    for (unsigned k = 0; same && k < kcount; k++) {
        yc_dnode_t ka = ed_child_named(ed, a, kitems[k]);
        yc_dnode_t kb = ed_child_named(ed, b, kitems[k]);
        char *av, *bv;

        if (ka == NULL || kb == NULL)
            return FALSE;
        av = ed_value(ed, kitems[k], ka);
        bv = ed_value(ed, kitems[k], kb);
        same = av && bv && strcmp(av, bv) == 0;
        free(av);
        free(bv);
    }
    return kcount ? same : FALSE;
}

/* Find the instance in "tparent" that "edn" identifies */
static yc_dnode_t
ed_find_target (yc_ed_t *ed, yc_dnode_t tparent, uint32_t snum, yc_dnode_t edn)
{
    yc_snode_rec_t *srp = yc_vh_snode(ed->ye_vh, snum);
    int multi = srp->ysn_kind == YC_SN_LIST
        || srp->ysn_kind == YC_SN_LEAF_LIST;

    for (yc_dnode_t c = ED_FIRST(ed, tparent); c; c = ED_NEXT(ed, c)) {
        if (!ed_is_instance(ed, c, snum, srp))
            continue;
        if (!multi || ed_same_entry(ed, snum, c, edn))
            return c;
    }
    return NULL;
}

/* The choice and case that a schema node sits in, innermost first */
static int
ed_in_choice (yc_ed_t *ed, uint32_t snum, uint32_t *chp, uint32_t *csp,
              unsigned max)
{
    yc_valid_t *vh = ed->ye_vh;
    yc_snode_rec_t *srp = yc_vh_snode(vh, snum);
    uint32_t cur = snum;
    int n = 0;

    while (srp && !yc_snode_id_is_null(srp->ysn_parent)) {
        uint32_t pnum = yc_sn_num(srp->ysn_parent);
        yc_snode_rec_t *pp = yc_vh_snode(vh, pnum);

        if (pp == NULL)
            break;
        if (pp->ysn_kind == YC_SN_CASE) {
            uint32_t chnum = yc_sn_num(pp->ysn_parent);

            if ((unsigned) n < max) {
                csp[n] = pnum;
                chp[n] = chnum;
                n += 1;
            }
            cur = chnum;
            srp = yc_vh_snode(vh, cur);
            continue;
        }
        if (pp->ysn_kind != YC_SN_CHOICE)
            break;
        cur = pnum;
        srp = pp;
    }
    return n;
}

/*
 * Remove existing data in other cases of the choices that "snum" is
 * in.  "sparent" is the schema parent of the data nodes.
 */
static void
ed_case_replace (yc_ed_t *ed, yc_dnode_t tparent, uint32_t sparent,
                 uint32_t snum)
{
    uint32_t ch[8], cs[8], ch2[8], cs2[8];
    int n = ed_in_choice(ed, snum, ch, cs, 8);

    if (n == 0)
        return;

    yc_dnode_t c = ED_FIRST(ed, tparent);

    while (c) {
        yc_dnode_t next = ED_NEXT(ed, c);
        uint32_t sp = ed_find_snode(ed, sparent, c);
        int n2 = sp ? ed_in_choice(ed, sp, ch2, cs2, 8) : 0;
        int gone = FALSE;

        for (int i = 0; !gone && i < n; i++)
            for (int j = 0; !gone && j < n2; j++)
                if (ch2[j] == ch[i] && cs2[j] != cs[i])
                    gone = TRUE;
        if (gone)
            ed_remove(ed, c);
        c = next;
    }
}

/* Position of ordered-by user entries */

/* Find the entry named by a key attribute: [name='value'][...] */
static yc_dnode_t
ed_key_ref (yc_ed_t *ed, yc_dnode_t tparent, uint32_t snum, const char *key)
{
    yc_valid_t *vh = ed->ye_vh;
    yc_snode_rec_t *srp = yc_vh_snode(vh, snum);
    unsigned kcount = yc_list_count(vh->yv_db, srp->ysn_keys);
    const uint32_t *kitems = yc_list_items(vh->yv_db, srp->ysn_keys);

    for (yc_dnode_t c = ED_FIRST(ed, tparent); c; c = ED_NEXT(ed, c)) {
        if (!ed_is_instance(ed, c, snum, srp))
            continue;

        int all = TRUE;

        for (unsigned k = 0; all && k < kcount; k++) {
            const char *kname = yc_vh_snode_name(vh, kitems[k]);
            yc_dnode_t kc = ed_child_named(ed, c, kitems[k]);
            char *cv = kc ? ed_value(ed, kitems[k], kc) : NULL;
            int found = FALSE;

            for (const char *p = key; cv && *p; ) {
                const char *nm, *q;
                char quote;

                while (*p && *p != '[')
                    p += 1;
                if (*p == '\0')
                    break;
                p += 1;
                while (isspace((unsigned char) *p))
                    p += 1;
                nm = p;
                while (*p && *p != '=' && !isspace((unsigned char) *p))
                    p += 1;
                q = strchr(nm, ':');
                if (q && q < p)
                    nm = q + 1;
                size_t nlen = p - nm;

                while (*p && *p != '\'' && *p != '"')
                    p += 1;
                if (*p == '\0')
                    break;
                quote = *p++;

                const char *vstart = p;

                while (*p && *p != quote)
                    p += 1;
                if (strlen(kname) == nlen && strncmp(kname, nm, nlen) == 0
                        && strlen(cv) == (size_t) (p - vstart)
                        && strncmp(cv, vstart, p - vstart) == 0)
                    found = TRUE;
            }
            free(cv);
            all = found;
        }
        if (all && kcount)
            return c;
    }
    return NULL;
}

static yc_dnode_t
ed_value_ref (yc_ed_t *ed, yc_dnode_t tparent, uint32_t snum, const char *value)
{
    yc_snode_rec_t *srp = yc_vh_snode(ed->ye_vh, snum);
    char *want = ed_trim(value);
    yc_dnode_t found = NULL;

    for (yc_dnode_t c = ED_FIRST(ed, tparent); c && want; c = ED_NEXT(ed, c)) {
        if (!ed_is_instance(ed, c, snum, srp))
            continue;

        char *cv = ed_value(ed, snum, c);

        if (cv && strcmp(cv, want) == 0)
            found = c;
        free(cv);
        if (found)
            break;
    }
    free(want);
    return found;
}

/* The next sibling of "dn" that is not "dn" itself, for "after" */
static yc_dnode_t
ed_after (yc_ed_t *ed, yc_dnode_t dn)
{
    return ED_NEXT(ed, dn);
}

/*
 * Put "tdn" where the insert attribute of "edn" says.  Returns -1 after
 * reporting an error.
 */
static int
ed_position (yc_ed_t *ed, yc_dnode_t tparent, uint32_t snum, yc_dnode_t tdn,
             yc_dnode_t edn)
{
    yc_snode_rec_t *srp = yc_vh_snode(ed->ye_vh, snum);
    char *ins = ed_attr(ed, edn, YC_NS_YANG, "insert");
    int rc = 0;

    if (ins == NULL)
        return 0;

    if (strcmp(ins, "last") == 0) {
        if (ED_NEXT(ed, tdn)) {
            ed->ye_ops->ydo_move_before(ed->ye_oc, tdn, NULL);
            ed->ye_changes += 1;
        }
    } else if (strcmp(ins, "first") == 0) {
        yc_dnode_t first = NULL;

        for (yc_dnode_t c = ED_FIRST(ed, tparent); c; c = ED_NEXT(ed, c))
            if (ed_is_instance(ed, c, snum, srp)) {
                first = c;
                break;
            }
        if (first && first != tdn) {
            ed->ye_ops->ydo_move_before(ed->ye_oc, tdn, first);
            ed->ye_changes += 1;
        }
    } else {
        int list = srp->ysn_kind == YC_SN_LIST;
        const char *aname = list ? "key" : "value";
        char *aval = ed_attr(ed, edn, YC_NS_YANG, aname);
        yc_dnode_t ref = NULL;

        if (aval == NULL) {
            ed_err(ed, YC_ETAG_MISSING_ATTRIBUTE, NULL, edn, "bad-attribute",
                   aname, "attribute is needed with insert before or after");
            rc = -1;
        } else {
            ref = list ? ed_key_ref(ed, tparent, snum, aval)
                       : ed_value_ref(ed, tparent, snum, aval);
            if (ref == NULL || ref == tdn) {
                ed_err(ed, YC_ETAG_BAD_ATTRIBUTE, "missing-instance", edn,
                       "bad-attribute", aname,
                       "the instance named by the insert attribute "
                       "does not exist");
                rc = -1;
            } else {
                yc_dnode_t before = strcmp(ins, "before") == 0
                    ? ref : ed_after(ed, ref);

                if (before != tdn) {
                    ed->ye_ops->ydo_move_before(ed->ye_oc, tdn, before);
                    ed->ye_changes += 1;
                }
            }
        }
        free(aval);
    }
    free(ins);
    return rc;
}

/* Applying the edit */

static void
ed_apply_children (yc_ed_t *ed, yc_dnode_t tparent, uint32_t sparent,
                   yc_dnode_t eparent, yc_edop_t inherit);

static yc_edop_t
ed_op_of (yc_ed_t *ed, yc_dnode_t edn, yc_edop_t inherit)
{
    char *op = ed_attr(ed, edn, YC_NS_NETCONF, "operation");
    yc_edop_t rc = inherit;

    if (op) {
        if (strcmp(op, "merge") == 0)
            rc = ED_MERGE;
        else if (strcmp(op, "replace") == 0)
            rc = ED_REPLACE;
        else if (strcmp(op, "create") == 0)
            rc = ED_CREATE;
        else if (strcmp(op, "delete") == 0)
            rc = ED_DELETE;
        else if (strcmp(op, "remove") == 0)
            rc = ED_REMOVE;
        free(op);
    }
    return rc;
}

/* Make an element for "edn" under "tparent" (children are not copied) */
static yc_dnode_t
ed_make (yc_ed_t *ed, yc_dnode_t tparent, uint32_t snum, yc_dnode_t edn)
{
    yc_valid_t *vh = ed->ye_vh;
    yc_snode_rec_t *srp = yc_vh_snode(vh, snum);
    const char *ns = ED_NS(ed, edn);
    yc_dnode_t tdn;

    if (ns == NULL)
        ns = ed_snode_ns(ed, srp);

    if (srp->ysn_kind == YC_SN_ANYDATA || srp->ysn_kind == YC_SN_ANYXML)
        tdn = ed->ye_ops->ydo_copy_child(ed->ye_oc, tparent, edn);
    else {
        tdn = ed->ye_ops->ydo_add_child(ed->ye_oc, tparent, ns,
                                        ED_NAME(ed, edn), NULL);
        if (tdn && (srp->ysn_kind == YC_SN_LEAF
                    || srp->ysn_kind == YC_SN_LEAF_LIST))
            ed->ye_ops->ydo_copy_text(ed->ye_oc, tdn, edn);
    }
    return tdn;
}

/* Copy the key leaves of a new list entry, in key order */
static void
ed_make_keys (yc_ed_t *ed, yc_dnode_t tdn, uint32_t snum, yc_dnode_t edn)
{
    yc_valid_t *vh = ed->ye_vh;
    yc_snode_rec_t *srp = yc_vh_snode(vh, snum);
    unsigned kcount = yc_list_count(vh->yv_db, srp->ysn_keys);
    const uint32_t *kitems = yc_list_items(vh->yv_db, srp->ysn_keys);

    for (unsigned k = 0; k < kcount; k++) {
        yc_dnode_t kc = ed_child_named(ed, edn, kitems[k]);

        if (kc)
            ed_make(ed, tdn, kitems[k], kc);
    }
}

/* Remove the existing node and make "edn" again where it was */
static yc_dnode_t
ed_apply_one (yc_ed_t *ed, yc_dnode_t tparent, uint32_t sparent,
              uint32_t snum, yc_dnode_t edn, yc_edop_t op)
{
    yc_valid_t *vh = ed->ye_vh;
    yc_snode_rec_t *srp = yc_vh_snode(vh, snum);
    yc_dnode_t tdn = ed_find_target(ed, tparent, snum, edn);
    int leaf = srp->ysn_kind == YC_SN_LEAF || srp->ysn_kind == YC_SN_LEAF_LIST;
    int any = srp->ysn_kind == YC_SN_ANYDATA || srp->ysn_kind == YC_SN_ANYXML;
    int multi = srp->ysn_kind == YC_SN_LIST
        || srp->ysn_kind == YC_SN_LEAF_LIST;
    int user = multi && (srp->ysn_flags & YSNF_USER_ORDER);

    switch (op) {
    case ED_DELETE:
        if (tdn == NULL) {
            ed_err(ed, YC_ETAG_DATA_MISSING, NULL, edn, NULL, NULL,
                   "data to delete does not exist");
            return NULL;
        }
        ed_remove(ed, tdn);
        return NULL;

    case ED_REMOVE:
        if (tdn)
            ed_remove(ed, tdn);
        return NULL;

    case ED_CREATE:
        if (tdn) {
            ed_err(ed, YC_ETAG_DATA_EXISTS, NULL, edn, NULL, NULL,
                   "data to create already exists");
            return NULL;
        }
        break;

    case ED_NONE:
        if (tdn == NULL) {
            /* Only descendants with their own operation can create it */
            if (leaf || any)
                return NULL;
        }
        break;

    case ED_REPLACE:
        if (tdn && !leaf) {
            yc_dnode_t next = ED_NEXT(ed, tdn);

            ed_remove(ed, tdn);

            /* Make the new copy where the old one was */
            yc_dnode_t nd = ed_make(ed, tparent, snum, edn);

            if (nd == NULL)
                return NULL;
            if (srp->ysn_kind == YC_SN_LIST)
                ed_make_keys(ed, nd, snum, edn);
            if (next)
                ed->ye_ops->ydo_move_before(ed->ye_oc, nd, next);
            if (user && ed_position(ed, tparent, snum, nd, edn) < 0) {
                ed->ye_ops->ydo_remove(ed->ye_oc, nd);
                return NULL;
            }
            ed_touch(ed, nd);
            if (!any)
                ed_apply_children(ed, nd, snum, edn, ED_REPLACE);
            return nd;
        }
        break;

    default:
        break;
    }

    if (tdn == NULL) {
        int tentative = op == ED_NONE;
        unsigned before = ed->ye_changes;

        ed_case_replace(ed, tparent, sparent, snum);
        tdn = ed_make(ed, tparent, snum, edn);
        if (tdn == NULL)
            return NULL;
        if (srp->ysn_kind == YC_SN_LIST)
            ed_make_keys(ed, tdn, snum, edn);
        if (!tentative) {
            ed->ye_changes += 1;
            ed_touch(ed, tdn);
        }
        if (user && ed_position(ed, tparent, snum, tdn, edn) < 0) {
            ed_untouch(ed, tdn);
            ed->ye_ops->ydo_remove(ed->ye_oc, tdn);
            return NULL;
        }
        if (!leaf && !any) {
            ed_apply_children(ed, tdn, snum, edn,
                              op == ED_NONE ? ED_NONE : ED_MERGE);
            if (tentative && ed->ye_changes == before) {
                ed->ye_ops->ydo_remove(ed->ye_oc, tdn);
                return NULL;
            }
            if (tentative)
                ed_touch(ed, tdn);
        }
        return tdn;
    }

    /* The node exists */
    if (leaf || any) {
        if (srp->ysn_kind == YC_SN_LEAF && op != ED_NONE) {
            char *ev = ed_value(ed, snum, edn), *tv = ed_value(ed, snum, tdn);

            if (ev && tv && strcmp(ev, tv) != 0) {
                ed->ye_ops->ydo_copy_text(ed->ye_oc, tdn, edn);
                ed->ye_changes += 1;
                ed_touch(ed, tdn);
            }
            free(ev);
            free(tv);
        } else if (any && op != ED_NONE) {
            yc_dnode_t next = ED_NEXT(ed, tdn);

            ed_remove(ed, tdn);
            tdn = ed_make(ed, tparent, snum, edn);
            if (tdn && next)
                ed->ye_ops->ydo_move_before(ed->ye_oc, tdn, next);
            if (tdn)
                ed_touch(ed, tdn);
        }
    } else
        ed_apply_children(ed, tdn, snum, edn,
                          op == ED_NONE ? ED_NONE : ED_MERGE);

    if (user && op != ED_NONE)
        ed_position(ed, tparent, snum, tdn, edn);

    return tdn;
}

static void
ed_apply_children (yc_ed_t *ed, yc_dnode_t tparent, uint32_t sparent,
                   yc_dnode_t eparent, yc_edop_t inherit)
{
    for (yc_dnode_t edn = ED_FIRST(ed, eparent); edn && !ed->ye_stop;
                edn = ED_NEXT(ed, edn)) {
        uint32_t snum = ed_find_snode(ed, sparent, edn);
        yc_edop_t op;

        if (snum == 0)
            continue;		/* The EDIT rules reported it */

        op = ed_op_of(ed, edn, inherit);
        ed_apply_one(ed, tparent, sparent, snum, edn, op);
    }
}

/* Remove untouched nodes whose when became false; true if any went */
static int
ed_when_prune (yc_ed_t *ed, yc_dnode_t target, unsigned base)
{
    yc_valid_t *vh = ed->ye_vh;
    yc_vflags_t flags = ed->ye_o.yeo_flags;
    int any = FALSE;

    for (int iter = 0; iter < 16; iter++) {
        uint32_t *kill = NULL;
        unsigned nkill = 0;

        yc_validate_in(vh, target, YC_VC_CONFIG, YC_VR_FULL, flags);

        for (unsigned i = 2; i < vh->yv_node_count; i++) {
            yc_vnode_t *vnp = &vh->yv_nodes[i];

            if (!(vnp->yvn_flags & YVN_PRUNED) || vnp->yvn_dnode == NULL
                    || (vnp->yvn_flags & (YVN_DEFAULT | YVN_NP | YVN_REF))
                    || ed_touched(ed, vnp->yvn_dnode))
                continue;

            int under = FALSE;

            for (uint32_t p = vnp->yvn_parent; p; p = vh->yv_nodes[p].yvn_parent)
                if (vh->yv_nodes[p].yvn_flags & YVN_PRUNED) {
                    under = TRUE;
                    break;
                }
            if (under)
                continue;

            uint32_t *np = realloc(kill, (nkill + 1) * sizeof(*np));

            if (np == NULL)
                break;
            kill = np;
            kill[nkill++] = i;
        }

        if (nkill == 0) {
            free(kill);
            break;
        }

        /* Collect the data nodes first; the view is replaced next */
        yc_dnode_t *dns = malloc(nkill * sizeof(*dns));

        for (unsigned i = 0; dns && i < nkill; i++)
            dns[i] = vh->yv_nodes[kill[i]].yvn_dnode;
        free(kill);
        yc_valid_truncate(vh, base);
        for (unsigned i = 0; dns && i < nkill; i++)
            ed_remove(ed, dns[i]);
        free(dns);
        any = TRUE;
    }

    return any;
}

/* The result is checked as a datastore, after when-triggered deletes */
static void
ed_final (yc_ed_t *ed, yc_dnode_t target)
{
    yc_valid_t *vh = ed->ye_vh;
    unsigned base = vh->yv_error_count;

    ed_when_prune(ed, target, base);
    /* The last pass of the prune left its errors in place */
}

int
yc_edit_apply (yc_valid_t *vh, yc_dnode_t target, yc_dnode_t config,
               const yc_edit_opts_t *opts, int *commitp)
{
    yc_info_t *ip = yc_db_info(vh->yv_db);
    yc_ed_t ed;
    yc_edop_t defop = ED_MERGE;
    int commit;

    memset(&ed, 0, sizeof(ed));
    ed.ye_vh = vh;
    ed.ye_ops = vh->yv_ops;
    ed.ye_oc = vh->yv_octx;
    ed.ye_o = *opts;
    ed.ye_config = config;

    if (target == NULL || config == NULL || vh->yv_ops->ydo_remove == NULL
            || vh->yv_ops->ydo_copy_text == NULL
            || vh->yv_ops->ydo_move_before == NULL
            || vh->yv_ops->ydo_copy_child == NULL
            || vh->yv_ops->ydo_add_child == NULL) {
        if (commitp)
            *commitp = FALSE;
        return -1;
    }

    yc_valid_clear(vh);
    vh->yv_flags = opts->yeo_flags;

    if (opts->yeo_defop == YC_DO_REPLACE)
        defop = ED_REPLACE;
    else if (opts->yeo_defop == YC_DO_NONE)
        defop = ED_NONE;

    ed_apply_children(&ed, target, yc_sn_num(ip->yi_roots[0]), config, defop);

    unsigned apply_errors = vh->yv_error_count;

    if ((ed.ye_errors == 0 || opts->yeo_error == YC_EO_CONTINUE)
            && opts->yeo_test != YC_TO_SET)
        ed_final(&ed, target);

    /* Lines in the changed target say nothing useful */
    for (unsigned i = apply_errors; i < vh->yv_error_count; i++)
        vh->yv_errors[i].yer_line = 0;

    switch (opts->yeo_test) {
    case YC_TO_TEST_ONLY:
        commit = FALSE;
        break;
    case YC_TO_SET:
        commit = ed.ye_errors == 0 || opts->yeo_error == YC_EO_STOP
            || opts->yeo_error == YC_EO_CONTINUE;
        break;
    default:
        commit = vh->yv_nerrors == 0;
        break;
    }
    if (opts->yeo_error == YC_EO_ROLLBACK && vh->yv_nerrors)
        commit = FALSE;

    free(ed.ye_touched);
    if (commitp)
        *commitp = commit;
    return (int) vh->yv_nerrors;
}

/* Reading a request */

static yc_dnode_t
ed_child (yc_valid_t *vh, yc_dnode_t dn, const char *ns, const char *name)
{
    for (yc_dnode_t c = vh->yv_ops->ydo_first_child(vh->yv_octx, dn); c;
                c = vh->yv_ops->ydo_next_sibling(vh->yv_octx, c)) {
        const char *cns = vh->yv_ops->ydo_namespace(vh->yv_octx, c);

        if (strcmp(vh->yv_ops->ydo_name(vh->yv_octx, c), name) == 0
                && cns && strcmp(cns, ns) == 0)
            return c;
    }
    return NULL;
}

static char *
ed_child_text (yc_valid_t *vh, yc_dnode_t dn, const char *name)
{
    yc_dnode_t c = ed_child(vh, dn, YC_NS_NETCONF, name);
    char *text = c ? vh->yv_ops->ydo_text(vh->yv_octx, c) : NULL;
    char *trim = text ? ed_trim(text) : NULL;

    free(text);
    return trim;
}

int
yc_edit_request (yc_valid_t *vh, yc_dnode_t target, yc_dnode_t req,
                 const yc_edit_opts_t *opts, int *commitp)
{
    const yc_data_ops_t *ops = vh->yv_ops;
    yc_edit_opts_t eo = *opts;
    yc_dnode_t ec = req, config;
    const char *name = ops->ydo_name(vh->yv_octx, req);
    int rc;

    if (commitp)
        *commitp = FALSE;

    if (strcmp(name, "rpc") == 0) {
        rc = yc_validate_request(vh, req, opts->yeo_flags);
        if (rc)
            return rc;
        ec = ops->ydo_first_child(vh->yv_octx, req);
        if (ec == NULL || strcmp(ops->ydo_name(vh->yv_octx, ec),
                                 "edit-config") != 0) {
            yc_vrep_t rep = { .yvr_type = YC_ET_PROTOCOL,
                              .yvr_tag = YC_ETAG_OPERATION_NOT_SUPPORTED,
                              .yvr_dnode = req };

            yc_vreport(vh, &rep, "the request is not an edit-config");
            return (int) vh->yv_nerrors;
        }
    }

    if (strcmp(name, "config") == 0) {
        config = req;
        rc = yc_validate(vh, config, YC_VC_CONFIG, YC_VR_EDIT, opts->yeo_flags);
        if (rc)
            return rc;
    } else {
        char *text;

        config = ed_child(vh, ec, YC_NS_NETCONF, "config");
        if (config == NULL) {
            yc_valid_clear(vh);
            yc_vrep_t rep = { .yvr_type = YC_ET_PROTOCOL,
                              .yvr_tag = YC_ETAG_MISSING_ELEMENT,
                              .yvr_dnode = ec, .yvr_info_name = "bad-element",
                              .yvr_info_value = "config" };

            yc_vreport(vh, &rep, "edit-config needs a config element");
            return (int) vh->yv_nerrors;
        }

        text = ed_child_text(vh, ec, "default-operation");
        if (text) {
            eo.yeo_defop = strcmp(text, "replace") == 0 ? YC_DO_REPLACE
                : strcmp(text, "none") == 0 ? YC_DO_NONE : YC_DO_MERGE;
            free(text);
        }
        text = ed_child_text(vh, ec, "test-option");
        if (text) {
            eo.yeo_test = strcmp(text, "set") == 0 ? YC_TO_SET
                : strcmp(text, "test-only") == 0 ? YC_TO_TEST_ONLY
                : YC_TO_TEST_THEN_SET;
            free(text);
        }
        text = ed_child_text(vh, ec, "error-option");
        if (text) {
            eo.yeo_error = strcmp(text, "continue-on-error") == 0
                ? YC_EO_CONTINUE
                : strcmp(text, "rollback-on-error") == 0 ? YC_EO_ROLLBACK
                : YC_EO_STOP;
            free(text);
        }
    }

    /* The reference was the running datastore for the request; the
     * result is checked on its own */
    yc_validate_set_reference(vh, NULL);
    return yc_edit_apply(vh, target, config, &eo, commitp);
}
