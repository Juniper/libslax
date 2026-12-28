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

/*
 * Open a schema db.  A NULL filename gives an anonymous db; otherwise
 * any existing file is replaced.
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

    dbp->yd_stmt = pa_fixed_open(dbp->yd_mmap, "yangc.stmt", YC_SHIFT,
                                 sizeof(yc_stmt_t), YC_MAX_ATOMS);
    if (dbp->yd_stmt == NULL)
        goto fail;

    pa_fixed_set_flags(dbp->yd_stmt, PFF_INIT_ZERO);

    dbp->yd_module = pa_fixed_open(dbp->yd_mmap, "yangc.module", YC_SHIFT,
                                   sizeof(yc_module_t), YC_MAX_ATOMS);
    if (dbp->yd_module == NULL)
        goto fail;

    pa_fixed_set_flags(dbp->yd_module, PFF_INIT_ZERO);
    return dbp;

 fail:
    yc_db_close(dbp);
    return NULL;
}

/* Close a schema db and release its memory */
void
yc_db_close (yc_db_t *dbp)
{
    if (dbp == NULL)
        return;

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
