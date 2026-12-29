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
 * Opening and closing the schema db.
 */

#include <stdlib.h>
#include <unistd.h>

#include "slaxconfig.h"
#include "yc_int.h"
#include "yc_store.h"

/*
 * The tables of the compiled schema, other than statements and
 * modules.  They are small compared to the statement table, so they
 * get a smaller page table.
 */
#define YC_STORE_SHIFT		10
#define YC_STORE_MAX_ATOMS	(1<<22)

typedef struct yc_table_s {
    const char *yt_name;
    size_t yt_offset;		/* Member of yc_db_t */
    size_t yt_size;		/* Record size */
} yc_table_t;

#define YC_TABLE(_name, _member, _type) \
    { _name, offsetof(yc_db_t, _member), sizeof(_type) }

static const yc_table_t yc_tables[] = {
    YC_TABLE("yangc.snode", yd_snode, yc_snode_rec_t),
    YC_TABLE("yangc.type", yd_type, yc_type_rec_t),
    YC_TABLE("yangc.range", yd_range, yc_range_t),
    YC_TABLE("yangc.pattern", yd_pattern, yc_pattern_t),
    YC_TABLE("yangc.enum", yd_enum, yc_enum_rec_t),
    YC_TABLE("yangc.ident", yd_ident, yc_ident_t),
    YC_TABLE("yangc.feature", yd_feature, yc_feature_t),
    YC_TABLE("yangc.expr", yd_expr, yc_expr_t),
    YC_TABLE("yangc.ext", yd_ext, yc_ext_t),
    YC_TABLE("yangc.extinst", yd_extinst, yc_extinst_t),
    YC_TABLE("yangc.lref", yd_lref, yc_lref_rec_t),
    { NULL, 0, 0 },
};

/* Return the member of the db that holds a table */
static pa_fixed_t **
yc_table_slot (yc_db_t *dbp, const yc_table_t *ytp)
{
    void *vp = (char *) dbp + ytp->yt_offset;

    return vp;
}

/* Open the statement, module and schema tables of a db */
static int
yc_db_open_tables (yc_db_t *dbp, int readonly)
{
    dbp->yd_stmt = pa_fixed_open(dbp->yd_mmap, "yangc.stmt", YC_SHIFT,
                                 sizeof(yc_stmt_t), YC_MAX_ATOMS);
    if (dbp->yd_stmt == NULL)
        return -1;

    if (!readonly)
        pa_fixed_set_flags(dbp->yd_stmt, PFF_INIT_ZERO);

    dbp->yd_module = pa_fixed_open(dbp->yd_mmap, "yangc.module", YC_SHIFT,
                                   sizeof(yc_module_t), YC_MAX_ATOMS);
    if (dbp->yd_module == NULL)
        return -1;

    if (!readonly)
        pa_fixed_set_flags(dbp->yd_module, PFF_INIT_ZERO);

    for (const yc_table_t *ytp = yc_tables; ytp->yt_name; ytp++) {
        pa_fixed_t **fpp = yc_table_slot(dbp, ytp);

        *fpp = pa_fixed_open(dbp->yd_mmap, ytp->yt_name, YC_STORE_SHIFT,
                             ytp->yt_size, YC_STORE_MAX_ATOMS);
        if (*fpp == NULL)
            return -1;

        if (!readonly)
            pa_fixed_set_flags(*fpp, PFF_INIT_ZERO);
    }

    dbp->yd_list = pa_arb_open(dbp->yd_mmap, "yangc.list");
    if (dbp->yd_list == NULL)
        return -1;

    return 0;
}

/*
 * Open a schema db.  A NULL filename gives an anonymous db; otherwise
 * any existing file is replaced.  The info header starts out zero,
 * which is not valid; yc_store_write() finishes it.
 */
yc_db_t *
yc_db_open (const char *filename)
{
    yc_db_t *dbp = calloc(1, sizeof(*dbp));
    if (dbp == NULL)
        return NULL;

    if (filename)
        unlink(filename);

    dbp->yd_mmap = pa_mmap_open(filename, "yangc", 0, 0644);
    if (dbp->yd_mmap == NULL)
        goto fail;

    dbp->yd_work = nus_workspace_open(dbp->yd_mmap, "yangc");
    if (dbp->yd_work == NULL)
        goto fail;

    if (yc_db_open_tables(dbp, FALSE) < 0)
        goto fail;

    dbp->yd_info = pa_mmap_header(dbp->yd_mmap, YC_STORE_INFO_NAME,
                                  PA_TYPE_OPAQUE, 0, sizeof(*dbp->yd_info));
    if (dbp->yd_info == NULL)
        goto fail;

    return dbp;

 fail:
    yc_db_close(dbp);
    return NULL;
}

/*
 * Open an existing schema db for reading.  Return NULL, with the
 * reason in *whyp, if the file is damaged, was written by another
 * version, or was never finished.
 */
yc_db_t *
yc_db_open_ro (const char *filename, const char **whyp)
{
    const char *why = "cannot open file";
    yc_db_t *dbp = calloc(1, sizeof(*dbp));
    if (dbp == NULL)
        return NULL;

    dbp->yd_mmap = pa_mmap_open(filename, "yangc", PMF_READ_ONLY, 0);
    if (dbp->yd_mmap == NULL)
        goto fail;

    /* A size of zero means the header is found but never created */
    why = "not a schema db";
    dbp->yd_info = pa_mmap_header(dbp->yd_mmap, YC_STORE_INFO_NAME,
                                  PA_TYPE_OPAQUE, 0, 0);
    if (dbp->yd_info == NULL)
        goto fail;

    if (dbp->yd_info->yi_magic == 0)
        why = "incomplete schema db";
    if (dbp->yd_info->yi_magic != YC_STORE_MAGIC)
        goto fail;

    why = "unsupported schema db version";
    if (dbp->yd_info->yi_version != YC_STORE_VERSION)
        goto fail;

    why = "incomplete schema db";
    if (dbp->yd_info->yi_state != YC_STORE_COMPLETE)
        goto fail;

    why = "damaged schema db";
    dbp->yd_work = nus_workspace_open(dbp->yd_mmap, "yangc");
    if (dbp->yd_work == NULL)
        goto fail;

    if (yc_db_open_tables(dbp, TRUE) < 0)
        goto fail;

    return dbp;

 fail:
    if (whyp)
        *whyp = why;
    yc_db_close(dbp);
    return NULL;
}

/* Return the info header of a db */
yc_info_t *
yc_db_info (yc_db_t *dbp)
{
    return dbp->yd_info;
}

/* Close a schema db and release its memory */
void
yc_db_close (yc_db_t *dbp)
{
    if (dbp == NULL)
        return;

    if (dbp->yd_list)
        pa_arb_close(dbp->yd_list);

    for (const yc_table_t *ytp = yc_tables; ytp->yt_name; ytp++) {
        pa_fixed_t *pfp = *yc_table_slot(dbp, ytp);

        if (pfp)
            pa_fixed_close(pfp);
    }

    if (dbp->yd_module)
        pa_fixed_close(dbp->yd_module);
    if (dbp->yd_stmt)
        pa_fixed_close(dbp->yd_stmt);
    if (dbp->yd_work)
        nus_workspace_close(dbp->yd_work);
    if (dbp->yd_mmap)
        pa_mmap_close(dbp->yd_mmap);

    free(dbp);
}
