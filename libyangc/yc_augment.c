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
 * Top-level augments.  The augments of every implemented module are
 * collected, and each round applies those whose target now exists;
 * an augment may target nodes made by another augment, so the order
 * of the modules does not matter.  What is left over has no target.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "slaxconfig.h"
#include "yc_int.h"
#include "yc_defs.h"
#include "yc_type.h"
#include "yc_build.h"

typedef struct yc_aug_s {
    yc_modinfo_t *ya_module;	/* The implemented module */
    yc_modinfo_t *ya_file;	/* The module or submodule holding it */
    yc_stmt_id_t ya_stmt;
    int ya_done;
} yc_aug_t;

typedef struct yc_augset_s {
    yc_aug_t *yas_items;
    unsigned yas_count;
    unsigned yas_max;
} yc_augset_t;

static int
yc_aug_collect_file (yc_modset_t *msp, yc_augset_t *asp, yc_modinfo_t *module,
                     yc_modinfo_t *file)
{
    yc_db_t *dbp = msp->yms_db;
    yc_stmt_id_t cid;

    for (cid = yc_stmt_addr(dbp, file->ymi_root)->ys_child;
            !yc_stmt_id_is_null(cid); cid = yc_stmt_addr(dbp, cid)->ys_next) {
        yc_aug_t *ap;

        if (yc_stmt_addr(dbp, cid)->ys_kw != YC_KW_AUGMENT)
            continue;

        if (yc_array_grow((void **) &asp->yas_items, &asp->yas_max,
                          asp->yas_count, sizeof(*asp->yas_items)) < 0)
            return -1;

        ap = &asp->yas_items[asp->yas_count++];
        memset(ap, 0, sizeof(*ap));
        ap->ya_module = module;
        ap->ya_file = file;
        ap->ya_stmt = cid;
    }

    return 0;
}

static void
yc_aug_collect (yc_modset_t *msp, yc_augset_t *asp)
{
    unsigned i, j;

    for (i = 0; i < msp->yms_count; i++) {
        yc_modinfo_t *mip = msp->yms_mods[i];

        if ((mip->ymi_flags & (YMF_SUBMODULE | YMF_ERROR))
                || !(mip->ymi_flags & YMF_IMPLEMENTED))
            continue;

        if (yc_aug_collect_file(msp, asp, mip, mip) < 0)
            return;

        for (j = 0; j < msp->yms_count; j++) {
            yc_modinfo_t *sub = msp->yms_mods[j];

            if ((sub->ymi_flags & YMF_SUBMODULE)
                    && !(sub->ymi_flags & YMF_ERROR)
                    && sub->ymi_belongs == mip
                    && yc_aug_collect_file(msp, asp, mip, sub) < 0)
                return;
        }
    }
}

/* Is the node a mandatory node (7950 section 3)? */
static int
yc_aug_mandatory (const yc_snode_t *snp)
{
    const yc_snode_t *child;

    switch (snp->ysn_kind) {
    case YC_SN_LEAF:
    case YC_SN_CHOICE:
    case YC_SN_ANYDATA:
    case YC_SN_ANYXML:
        return (snp->ysn_flags & YSNF_MANDATORY) ? 1 : 0;

    case YC_SN_LIST:
    case YC_SN_LEAF_LIST:
        return snp->ysn_min > 0;

    case YC_SN_CONTAINER:
        if (snp->ysn_flags & YSNF_PRESENCE)
            return 0;
        for (child = snp->ysn_child; child; child = child->ysn_next)
            if (yc_aug_mandatory(child))
                return 1;
        return 0;

    default:
        return 0;
    }
}

/* Does the augment have a when statement? */
static int
yc_aug_conditional (yc_db_t *dbp, yc_stmt_id_t aid)
{
    yc_stmt_id_t cid;

    for (cid = yc_stmt_addr(dbp, aid)->ys_child; !yc_stmt_id_is_null(cid);
            cid = yc_stmt_addr(dbp, cid)->ys_next)
        if (yc_stmt_addr(dbp, cid)->ys_kw == YC_KW_WHEN)
            return 1;

    return 0;
}

/*
 * Mandatory nodes may not be added to another module's tree (7950
 * 7.17).  1.1 allows it for state data, and for config data if the
 * augment has a when; 1.0 allows it for neither.
 */
static void
yc_aug_check_mandatory (yc_modset_t *msp, const yc_aug_t *ap,
                        const yc_snode_t *target, const yc_snode_t *first)
{
    const yc_snode_t *snp;
    int v11 = ap->ya_file->ymi_version == YC_VERSION_1_1;

    if (target->ysn_module == ap->ya_module)
        return;
    if (v11 && yc_aug_conditional(msp->yms_db, ap->ya_stmt))
        return;

    for (snp = first; snp; snp = snp->ysn_next) {
        char msg[256];

        if (!yc_aug_mandatory(snp))
            continue;
        if (v11 && !(snp->ysn_flags & YSNF_CONFIG))
            continue;

        snprintf(msg, sizeof(msg), "augment adds mandatory node '%s' to "
                 "another module's '%s'%s", snp->ysn_name, target->ysn_name,
                 v11 ? " without a 'when'" : "");
        yc_build_report(msp, ap->ya_file, ap->ya_stmt, msg);
        return;
    }
}

void
yc_augment_run (yc_modset_t *msp)
{
    yc_augset_t as;
    unsigned i;
    int progress;

    memset(&as, 0, sizeof(as));
    yc_aug_collect(msp, &as);

    do {
        progress = 0;

        for (i = 0; i < as.yas_count; i++) {
            yc_aug_t *ap = &as.yas_items[i];
            yc_snode_t *target, *first;

            if (ap->ya_done)
                continue;

            target = yc_build_augment_find(msp, ap->ya_file, ap->ya_stmt, 1);
            if (target == NULL)
                continue;

            ap->ya_done = 1;
            progress = 1;

            if (yc_build_augment_add(msp, target, ap->ya_module,
                                     ap->ya_file, ap->ya_stmt, &first) < 0)
                continue;

            /* Config flags are needed to judge the mandatory rule */
            yc_build_finish(msp, target);
            yc_aug_check_mandatory(msp, ap, target, first);
        }
    } while (progress);

    for (i = 0; i < as.yas_count; i++)
        if (!as.yas_items[i].ya_done)
            (void) yc_build_augment_find(msp, as.yas_items[i].ya_file,
                                         as.yas_items[i].ya_stmt, 0);

    free(as.yas_items);
}
