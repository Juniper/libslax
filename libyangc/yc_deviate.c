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
 * Deviations (7950 7.20.3).  The deviations of every implemented
 * module are applied to the schema tree after the augments, in module
 * load order, so a deviation can name an augmented node.  A deviation
 * that changes the same property of the same node as one from another
 * module is reported as a warning; the later one wins.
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

#define YC_SNM_UNITS	(YC_SNM(YC_SN_LEAF) | YC_SNM(YC_SN_LEAF_LIST))
#define YC_SNM_UNIQUE	YC_SNM(YC_SN_LIST)
#define YC_SNM_TYPE	(YC_SNM(YC_SN_LEAF) | YC_SNM(YC_SN_LEAF_LIST))

/* The kinds of deviate */
#define YC_DOP_NOT_SUPPORTED	0
#define YC_DOP_ADD		1
#define YC_DOP_REPLACE		2
#define YC_DOP_DELETE		3

/* A property of a node that a deviation has changed, and who did it */
typedef struct yc_dev_note_s {
    yc_snode_t *ydn_node;
    yc_kw_t ydn_kw;
    yc_modinfo_t *ydn_module;
} yc_dev_note_t;

typedef struct yc_devset_s {
    yc_modset_t *yds_msp;
    yc_db_t *yds_db;
    yc_dev_note_t *yds_notes;
    unsigned yds_count;
    unsigned yds_max;
} yc_devset_t;

/* The state of one deviate statement */
typedef struct yc_dctx_s {
    yc_devset_t *ydc_set;
    yc_modinfo_t *ydc_module;	/* The deviating module */
    yc_modinfo_t *ydc_file;	/* The module or submodule holding it */
    yc_snode_t *ydc_node;	/* The target */
    int ydc_op;			/* YC_DOP_* */
    int ydc_cleared;		/* Defaults were replaced already */
} yc_dctx_t;

static void
yc_dev_error (yc_dctx_t *dcp, yc_stmt_id_t id, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

static void
yc_dev_error (yc_dctx_t *dcp, yc_stmt_id_t id, const char *fmt, ...)
{
    char msg[512];
    va_list vap;

    va_start(vap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, vap);
    va_end(vap);

    yc_build_report(dcp->ydc_set->yds_msp, dcp->ydc_file, id, msg);
}

/*
 * Record that the module changed a property of the target, and warn
 * if another module already did.
 */
static void
yc_dev_note (yc_dctx_t *dcp, yc_stmt_id_t id, yc_kw_t kw)
{
    yc_devset_t *dsp = dcp->ydc_set;
    unsigned i;
    char msg[512];

    for (i = 0; i < dsp->yds_count; i++) {
        yc_dev_note_t *ndp = &dsp->yds_notes[i];

        if (ndp->ydn_node != dcp->ydc_node || ndp->ydn_kw != kw)
            continue;
        if (ndp->ydn_module == dcp->ydc_module)
            return;

        snprintf(msg, sizeof(msg), "deviation of '%s' in '%s' conflicts "
                 "with one in module '%s'", yc_kw_info(kw)->yki_name,
                 dcp->ydc_node->ysn_name, ndp->ydn_module->ymi_name);
        yc_build_warn(dsp->yds_msp, dcp->ydc_file, id, msg);
        ndp->ydn_module = dcp->ydc_module;
        return;
    }

    if (yc_array_grow((void **) &dsp->yds_notes, &dsp->yds_max,
                      dsp->yds_count, sizeof(*dsp->yds_notes)) < 0)
        return;

    dsp->yds_notes[dsp->yds_count].ydn_node = dcp->ydc_node;
    dsp->yds_notes[dsp->yds_count].ydn_kw = kw;
    dsp->yds_notes[dsp->yds_count].ydn_module = dcp->ydc_module;
    dsp->yds_count += 1;
}

/* Return the part of a name after any prefix */
static const char *
yc_dev_local (const char *name)
{
    const char *cp = strchr(name, ':');

    return cp ? cp + 1 : name;
}

/* Is the node named in the key of its parent list? */
static int
yc_dev_is_key (const yc_snode_t *snp)
{
    const yc_snode_t *list = snp->ysn_dparent;
    const char *cp;
    size_t len = strlen(snp->ysn_name);

    if (list == NULL || list->ysn_kind != YC_SN_LIST || list->ysn_key == NULL
            || snp->ysn_kind != YC_SN_LEAF)
        return 0;

    for (cp = list->ysn_key; *cp; ) {
        size_t tlen;
        char token[256];

        while (*cp == ' ' || *cp == '\t' || *cp == '\n')
            cp += 1;
        tlen = strcspn(cp, " \t\n");
        if (tlen == 0)
            break;

        if (tlen < sizeof(token)) {
            memcpy(token, cp, tlen);
            token[tlen] = '\0';
            if (strlen(yc_dev_local(token)) == len
                    && strcmp(yc_dev_local(token), snp->ysn_name) == 0)
                return 1;
        }
        cp += tlen;
    }

    return 0;
}

static uint32_t
yc_dev_limit (const char *arg)
{
    return strcmp(arg, "unbounded") == 0 ? 0 : strtoul(arg, NULL, 10);
}

/* Return the index of a default equal to "arg", or -1 */
static int
yc_dev_default_find (const yc_snode_t *snp, const char *arg)
{
    unsigned i;

    for (i = 0; i < snp->ysn_defaults.ysl_count; i++)
        if (strcmp(snp->ysn_defaults.ysl_items[i], arg) == 0)
            return i;

    return -1;
}

static void
yc_dev_default_remove (yc_snode_t *snp, unsigned slot)
{
    yc_strlist_t *slp = &snp->ysn_defaults;

    free(slp->ysl_items[slot]);
    memmove(&slp->ysl_items[slot], &slp->ysl_items[slot + 1],
            (slp->ysl_count - slot - 1) * sizeof(slp->ysl_items[0]));
    slp->ysl_count -= 1;
}

/* Return the mask of node kinds for which a property is allowed */
static unsigned
yc_dev_mask (yc_dctx_t *dcp, yc_kw_t kw)
{
    unsigned mask;

    switch (kw) {
    case YC_KW_CONFIG:
        return YC_SNM_CONFIG;
    case YC_KW_MANDATORY:
        return YC_SNM_MANDATORY;
    case YC_KW_MIN_ELEMENTS:
    case YC_KW_MAX_ELEMENTS:
        return YC_SNM_MINMAX;
    case YC_KW_MUST:
        return YC_SNM_MUST;
    case YC_KW_UNITS:
        return YC_SNM_UNITS;
    case YC_KW_UNIQUE:
        return YC_SNM_UNIQUE;
    case YC_KW_TYPE:
        return YC_SNM_TYPE;

    case YC_KW_DEFAULT:
        mask = YC_SNM_DEFAULT;
        if (dcp->ydc_file->ymi_version != YC_VERSION_1_1)
            mask &= ~YC_SNM(YC_SN_LEAF_LIST);
        return mask;

    default:
        return 0;
    }
}

/* Apply "default" */
static void
yc_dev_default (yc_dctx_t *dcp, yc_stmt_id_t cid, const char *arg)
{
    yc_snode_t *snp = dcp->ydc_node;
    int choice = snp->ysn_kind == YC_SN_CHOICE;
    int have = choice ? snp->ysn_default_case != NULL
        : snp->ysn_defaults.ysl_count > 0;
    int slot;

    switch (dcp->ydc_op) {
    case YC_DOP_ADD:
        if (choice || snp->ysn_kind == YC_SN_LEAF) {
            if (have) {
                yc_dev_error(dcp, cid, "'%s' already has a default",
                             snp->ysn_name);
                return;
            }
        } else if (yc_dev_default_find(snp, arg) >= 0) {
            yc_dev_error(dcp, cid, "'%s' already has default '%s'",
                         snp->ysn_name, arg);
            return;
        }

        if (choice) {
            free(snp->ysn_default_case);
            snp->ysn_default_case = strdup(arg);
        } else
            yc_build_default_add(snp, arg);
        break;

    case YC_DOP_REPLACE:
        /*
         * A default may come from the type, which is not known
         * here, so a leaf with none of its own is not an error.
         */
        if (!have && snp->ysn_kind != YC_SN_LEAF) {
            yc_dev_error(dcp, cid, "'%s' has no default to replace",
                         snp->ysn_name);
            return;
        }

        if (choice) {
            free(snp->ysn_default_case);
            snp->ysn_default_case = strdup(arg);
            break;
        }

        /* The first default replaces all of them */
        if (!dcp->ydc_cleared) {
            yc_build_default_clear(snp);
            dcp->ydc_cleared = 1;
        }
        yc_build_default_add(snp, arg);
        break;

    case YC_DOP_DELETE:
        if (choice) {
            if (snp->ysn_default_case == NULL
                    || strcmp(snp->ysn_default_case, arg) != 0) {
                yc_dev_error(dcp, cid, "'%s' does not have default '%s'",
                             snp->ysn_name, arg);
                return;
            }
            free(snp->ysn_default_case);
            snp->ysn_default_case = NULL;
            break;
        }

        slot = yc_dev_default_find(snp, arg);
        if (slot < 0) {
            yc_dev_error(dcp, cid, "'%s' does not have default '%s'",
                         snp->ysn_name, arg);
            return;
        }
        yc_dev_default_remove(snp, slot);
        break;
    }
}

/* Apply "must" and "unique": add or delete one by its text */
static void
yc_dev_list (yc_dctx_t *dcp, yc_kw_t kw, yc_stmt_id_t cid, const char *arg)
{
    yc_snode_t *snp = dcp->ydc_node;
    yc_db_t *dbp = dcp->ydc_set->yds_db;
    unsigned i;

    if (dcp->ydc_op == YC_DOP_ADD) {
        if (kw == YC_KW_MUST)
            yc_build_must_add(snp, cid, dcp->ydc_file);
        else
            yc_build_unique_add(snp, cid);
        return;
    }

    if (kw == YC_KW_MUST) {
        for (i = 0; i < snp->ysn_must_count; i++) {
            yc_stmt_t *ysp = yc_stmt_addr(dbp, snp->ysn_musts[i].yse_stmt);
            const char *text = yc_stmt_arg(dbp, ysp);

            if (text == NULL || strcmp(text, arg) != 0)
                continue;

            memmove(&snp->ysn_musts[i], &snp->ysn_musts[i + 1],
                    (snp->ysn_must_count - i - 1) * sizeof(*snp->ysn_musts));
            snp->ysn_must_count -= 1;
            if (snp->ysn_must_count == 0)
                snp->ysn_flags &= ~YSNF_HAS_MUST;
            return;
        }
    } else {
        for (i = 0; i < snp->ysn_unique_count; i++) {
            yc_stmt_t *ysp = yc_stmt_addr(dbp, snp->ysn_uniques[i]);
            const char *text = yc_stmt_arg(dbp, ysp);

            if (text == NULL || strcmp(text, arg) != 0)
                continue;

            memmove(&snp->ysn_uniques[i], &snp->ysn_uniques[i + 1],
                    (snp->ysn_unique_count - i - 1)
                    * sizeof(*snp->ysn_uniques));
            snp->ysn_unique_count -= 1;
            return;
        }
    }

    yc_dev_error(dcp, cid, "'%s' does not have %s '%s'", snp->ysn_name,
                 yc_kw_info(kw)->yki_name, arg);
}

/* Apply "min-elements" and "max-elements" */
static void
yc_dev_limit_apply (yc_dctx_t *dcp, yc_kw_t kw, yc_stmt_id_t cid,
                    const char *arg)
{
    yc_snode_t *snp = dcp->ydc_node;
    int is_max = kw == YC_KW_MAX_ELEMENTS;
    uint32_t *valuep = is_max ? &snp->ysn_max : &snp->ysn_min;
    uint32_t value = yc_dev_limit(arg);

    switch (dcp->ydc_op) {
    case YC_DOP_ADD:
        if (*valuep != 0) {
            yc_dev_error(dcp, cid, "'%s' already has %s", snp->ysn_name,
                         yc_kw_info(kw)->yki_name);
            return;
        }
        *valuep = value;
        break;

    case YC_DOP_REPLACE:
        *valuep = value;
        break;

    case YC_DOP_DELETE:
        if (*valuep != value) {
            yc_dev_error(dcp, cid, "%s of '%s' is not '%s'",
                         yc_kw_info(kw)->yki_name, snp->ysn_name, arg);
            return;
        }
        *valuep = 0;
        break;
    }
}

/* Apply "units" */
static void
yc_dev_units (yc_dctx_t *dcp, yc_stmt_id_t cid, const char *arg)
{
    yc_snode_t *snp = dcp->ydc_node;

    switch (dcp->ydc_op) {
    case YC_DOP_ADD:
        if (snp->ysn_units) {
            yc_dev_error(dcp, cid, "'%s' already has units", snp->ysn_name);
            return;
        }
        break;

    case YC_DOP_DELETE:
        if (snp->ysn_units == NULL || strcmp(snp->ysn_units, arg) != 0) {
            yc_dev_error(dcp, cid, "units of '%s' are not '%s'",
                         snp->ysn_name, arg);
            return;
        }
        free(snp->ysn_units);
        snp->ysn_units = NULL;
        return;

    default:
        break;
    }

    free(snp->ysn_units);
    snp->ysn_units = strdup(arg);
}

/* Apply "config", which takes effect for the whole subtree */
static void
yc_dev_config (yc_dctx_t *dcp, yc_stmt_id_t cid, const char *arg)
{
    yc_snode_t *snp = dcp->ydc_node;

    if (dcp->ydc_op == YC_DOP_ADD && snp->ysn_cfg != YC_CFG_UNSET) {
        yc_dev_error(dcp, cid, "'%s' already has config", snp->ysn_name);
        return;
    }

    snp->ysn_cfg = strcmp(arg, "true") == 0 ? YC_CFG_TRUE : YC_CFG_FALSE;
    snp->ysn_cfg_stmt = cid;
    snp->ysn_cfg_file = dcp->ydc_file;
}

/* Apply "mandatory" */
static void
yc_dev_mandatory (yc_dctx_t *dcp, yc_stmt_id_t cid, const char *arg)
{
    yc_snode_t *snp = dcp->ydc_node;
    int value = strcmp(arg, "true") == 0;

    if (dcp->ydc_op == YC_DOP_ADD && (snp->ysn_flags & YSNF_MANDATORY)) {
        yc_dev_error(dcp, cid, "'%s' is already mandatory", snp->ysn_name);
        return;
    }

    if (value)
        snp->ysn_flags |= YSNF_MANDATORY;
    else
        snp->ysn_flags &= ~YSNF_MANDATORY;
}

/* Apply one substatement of a deviate that is not "not-supported" */
static void
yc_dev_prop (yc_dctx_t *dcp, yc_stmt_id_t cid)
{
    yc_db_t *dbp = dcp->ydc_set->yds_db;
    yc_stmt_t *ysp = yc_stmt_addr(dbp, cid);
    yc_snode_t *snp = dcp->ydc_node;
    const char *arg = yc_stmt_arg(dbp, ysp);
    yc_kw_t kw = ysp->ys_kw;
    unsigned mask = yc_dev_mask(dcp, kw);
    const char *opname;

    if (mask == 0 || arg == NULL)       /* description, reference, extension */
        return;

    opname = dcp->ydc_op == YC_DOP_ADD ? "add"
        : dcp->ydc_op == YC_DOP_REPLACE ? "replace" : "delete";

    if (!(mask & YC_SNM(snp->ysn_kind))) {
        yc_dev_error(dcp, cid, "deviate %s of '%s': '%s' is not allowed "
                     "for a %s", opname, snp->ysn_name,
                     yc_kw_info(kw)->yki_name, yc_sn_name(snp->ysn_kind));
        return;
    }

    if (dcp->ydc_op == YC_DOP_DELETE
            && (kw == YC_KW_CONFIG || kw == YC_KW_MANDATORY)) {
        yc_dev_error(dcp, cid, "'%s' is not allowed in 'deviate delete'",
                     yc_kw_info(kw)->yki_name);
        return;
    }

    if (kw != YC_KW_MUST && kw != YC_KW_UNIQUE)
        yc_dev_note(dcp, cid, kw);

    switch (kw) {
    case YC_KW_CONFIG:
        yc_dev_config(dcp, cid, arg);
        break;

    case YC_KW_MANDATORY:
        yc_dev_mandatory(dcp, cid, arg);
        break;

    case YC_KW_MIN_ELEMENTS:
    case YC_KW_MAX_ELEMENTS:
        yc_dev_limit_apply(dcp, kw, cid, arg);
        break;

    case YC_KW_DEFAULT:
        yc_dev_default(dcp, cid, arg);
        break;

    case YC_KW_UNITS:
        yc_dev_units(dcp, cid, arg);
        break;

    case YC_KW_MUST:
    case YC_KW_UNIQUE:
        yc_dev_list(dcp, kw, cid, arg);
        break;

    case YC_KW_TYPE:
        snp->ysn_type_stmt = cid;
        snp->ysn_type = yc_types_find(dcp->ydc_set->yds_msp, cid);
        break;

    default:
        break;
    }
}

/* Apply "deviate not-supported": remove the target and what it holds */
static void
yc_dev_remove (yc_dctx_t *dcp, yc_stmt_id_t did)
{
    yc_snode_t *snp = dcp->ydc_node;

    if (yc_dev_is_key(snp)) {
        yc_dev_error(dcp, did, "key leaf '%s' of list '%s' cannot be "
                     "not-supported", snp->ysn_name, snp->ysn_dparent->ysn_name);
        return;
    }

    yc_dev_note(dcp, did, YC_KW_DEVIATE);
    yc_build_unlink(snp);
}

/*
 * Apply one deviation statement.  A deviation may hold several
 * deviates; they apply to the target in order.
 */
static void
yc_dev_apply (yc_devset_t *dsp, yc_modinfo_t *module, yc_modinfo_t *file,
              yc_stmt_id_t vid)
{
    yc_modset_t *msp = dsp->yds_msp;
    yc_db_t *dbp = dsp->yds_db;
    yc_snode_t *target;
    yc_stmt_id_t did, cid;
    yc_dctx_t ctx;
    int changed = 0, removed = 0;

    target = yc_build_path_find(msp, file, vid, 0, "deviation target");
    if (target == NULL)
        return;

    memset(&ctx, 0, sizeof(ctx));
    ctx.ydc_set = dsp;
    ctx.ydc_module = module;
    ctx.ydc_file = file;
    ctx.ydc_node = target;

    for (did = yc_stmt_addr(dbp, vid)->ys_child; !yc_stmt_id_is_null(did);
            did = yc_stmt_addr(dbp, did)->ys_next) {
        yc_stmt_t *dsp_stmt = yc_stmt_addr(dbp, did);
        const char *arg = yc_stmt_arg(dbp, dsp_stmt);

        if (dsp_stmt->ys_kw != YC_KW_DEVIATE || arg == NULL)
            continue;

        ctx.ydc_cleared = 0;

        if (strcmp(arg, "not-supported") == 0) {
            ctx.ydc_op = YC_DOP_NOT_SUPPORTED;
            yc_dev_remove(&ctx, did);
            removed = 1;
            break;              /* Nothing is left to change */
        }

        ctx.ydc_op = strcmp(arg, "add") == 0 ? YC_DOP_ADD
            : strcmp(arg, "replace") == 0 ? YC_DOP_REPLACE : YC_DOP_DELETE;

        for (cid = dsp_stmt->ys_child; !yc_stmt_id_is_null(cid);
                cid = yc_stmt_addr(dbp, cid)->ys_next)
            yc_dev_prop(&ctx, cid);
        changed = 1;
    }

    /* Config and mandatory changes ripple down, and names may clash */
    if (changed && !removed)
        yc_build_finish(msp, target);
}

static void
yc_dev_collect_file (yc_devset_t *dsp, yc_modinfo_t *module,
                     yc_modinfo_t *file)
{
    yc_db_t *dbp = dsp->yds_db;
    yc_stmt_id_t cid;

    for (cid = yc_stmt_addr(dbp, file->ymi_root)->ys_child;
            !yc_stmt_id_is_null(cid); cid = yc_stmt_addr(dbp, cid)->ys_next)
        if (yc_stmt_addr(dbp, cid)->ys_kw == YC_KW_DEVIATION)
            yc_dev_apply(dsp, module, file, cid);
}

/*
 * Apply the deviations of the implemented modules, and of their
 * submodules, in the order the modules were loaded.
 */
void
yc_deviate_run (yc_modset_t *msp)
{
    yc_devset_t ds;
    unsigned i, j;

    memset(&ds, 0, sizeof(ds));
    ds.yds_msp = msp;
    ds.yds_db = msp->yms_db;

    for (i = 0; i < msp->yms_count; i++) {
        yc_modinfo_t *mip = msp->yms_mods[i];

        if ((mip->ymi_flags & (YMF_SUBMODULE | YMF_ERROR))
                || !(mip->ymi_flags & YMF_IMPLEMENTED))
            continue;

        yc_dev_collect_file(&ds, mip, mip);

        for (j = 0; j < msp->yms_count; j++) {
            yc_modinfo_t *sub = msp->yms_mods[j];

            if ((sub->ymi_flags & YMF_SUBMODULE)
                    && !(sub->ymi_flags & YMF_ERROR)
                    && sub->ymi_belongs == mip)
                yc_dev_collect_file(&ds, mip, sub);
        }
    }

    free(ds.yds_notes);
}
