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
 * The parts of the public API (yangc.h) that wrap the internals.
 */

#include <stdlib.h>
#include <string.h>

#include "yc_int.h"
#include "yc_defs.h"
#include "yc_type.h"
#include "yc_build.h"
#include "yc_store.h"

void
yc_db_dump (yc_db_t *dbp, FILE *fp)
{
    yc_store_dump(dbp, fp);
}

unsigned
yc_parse_check (yc_db_t *dbp, const char *filename, FILE *fp)
{
    yc_diag_t diag;
    unsigned errors;
    yc_stmt_id_t root;

    yc_diag_init(&diag, filename);
    root = yc_parse_file(dbp, filename, &diag);

    yc_diag_flush(&diag, stderr);
    errors = diag.ydg_errors;
    if (errors == 0 && fp && !yc_stmt_id_is_null(root))
        yc_stmt_dump(dbp, root, fp);

    yc_diag_clean(&diag);
    return errors;
}

void
yc_modinfo_show (yc_modset_t *msp, yc_modinfo_t *mip, yc_show_t what,
                 FILE *fp)
{
    yc_db_t *dbp = msp->yms_db;

    switch (what) {
    case YC_SHOW_STMTS:
        yc_stmt_dump(dbp, yc_modinfo_root(mip), fp);
        break;

    case YC_SHOW_YANG:
        yc_yang_write(dbp, yc_modinfo_root(mip), fp);
        break;

    case YC_SHOW_YIN: {
        yc_modset_ops_t ctx;
        yc_yin_ops_t ops;

        yc_modset_yin_ops(msp, mip, &ctx, &ops);
        yc_yin_write(dbp, yc_modinfo_root(mip), fp, &ops);
        break;
    }
    }
}

void
yc_modset_dump_parts (yc_modset_t *msp, unsigned what, FILE *fp)
{
    if (what & YC_DUMP_MODULES)
        yc_modset_dump(msp, fp);
    if (what & YC_DUMP_DEFS)
        yc_defs_dump(msp, fp);
    if (what & YC_DUMP_TYPES)
        yc_types_dump(msp, fp);
    if (what & (YC_DUMP_TREE | YC_DUMP_TREE_DETAIL))
        yc_build_tree(msp, fp, (what & YC_DUMP_TREE_DETAIL) ? 1 : 0);
    if (what & YC_DUMP_FINISH)
        yc_finish_dump(msp, fp);
    if (what & YC_DUMP_XPATH)
        yc_finish_dump_xpath(msp, fp);
}

void
yc_modset_check_values (yc_modset_t *msp, FILE *in, FILE *out)
{
    yc_types_check_file(msp, in, out);
}
