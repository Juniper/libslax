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
 * Diagnostics: collect messages for one input file, then print them
 * in line order as "file:line:col: error: text".
 */

#include <stdlib.h>
#include <string.h>

#include "slaxconfig.h"
#include "yc_int.h"

void
yc_diag_init (yc_diag_t *ydgp, const char *file)
{
    memset(ydgp, 0, sizeof(*ydgp));
    ydgp->ydg_file = file;
}

/*
 * Add a message.  A line of zero means the message is about the
 * file as a whole.
 */
void
yc_diag_add (yc_diag_t *ydgp, yc_diag_level_t level, unsigned line,
             unsigned col, const char *fmt, ...)
{
    va_list vap;
    char *msg = NULL;

    if (level == YC_DIAG_ERROR)
        ydgp->ydg_errors += 1;
    else
        ydgp->ydg_warnings += 1;

    if (ydgp->ydg_count == ydgp->ydg_max) {
        unsigned max = ydgp->ydg_max ? ydgp->ydg_max * 2 : 16;
        yc_diag_item_t *items = realloc(ydgp->ydg_items,
                                        max * sizeof(*items));
        if (items == NULL)
            return;
        ydgp->ydg_items = items;
        ydgp->ydg_max = max;
    }

    va_start(vap, fmt);
    if (vasprintf(&msg, fmt, vap) < 0)
        msg = NULL;
    va_end(vap);
    if (msg == NULL)
        return;

    yc_diag_item_t *itemp = &ydgp->ydg_items[ydgp->ydg_count++];
    itemp->ydi_level = level;
    itemp->ydi_line = line;
    itemp->ydi_col = col;
    itemp->ydi_seq = ydgp->ydg_errors + ydgp->ydg_warnings;
    itemp->ydi_msg = msg;
}

static int
yc_diag_compare (const void *vap, const void *vbp)
{
    const yc_diag_item_t *ap = vap;
    const yc_diag_item_t *bp = vbp;

    if (ap->ydi_line != bp->ydi_line)
        return ap->ydi_line < bp->ydi_line ? -1 : 1;
    if (ap->ydi_col != bp->ydi_col)
        return ap->ydi_col < bp->ydi_col ? -1 : 1;
    if (ap->ydi_seq != bp->ydi_seq)
        return ap->ydi_seq < bp->ydi_seq ? -1 : 1;
    return 0;
}

/* Print the collected messages in position order and discard them */
void
yc_diag_flush (yc_diag_t *ydgp, FILE *fp)
{
    unsigned i;

    qsort(ydgp->ydg_items, ydgp->ydg_count, sizeof(*ydgp->ydg_items),
          yc_diag_compare);

    for (i = 0; i < ydgp->ydg_count; i++) {
        yc_diag_item_t *itemp = &ydgp->ydg_items[i];
        const char *label = itemp->ydi_level == YC_DIAG_ERROR
            ? "error" : "warning";

        if (itemp->ydi_line)
            fprintf(fp, "%s:%u:%u: %s: %s\n", ydgp->ydg_file,
                    itemp->ydi_line, itemp->ydi_col, label, itemp->ydi_msg);
        else
            fprintf(fp, "%s: %s: %s\n", ydgp->ydg_file, label,
                    itemp->ydi_msg);
        free(itemp->ydi_msg);
    }

    ydgp->ydg_count = 0;
}

/* Release the list; the error and warning counts remain */
void
yc_diag_clean (yc_diag_t *ydgp)
{
    unsigned i;

    for (i = 0; i < ydgp->ydg_count; i++)
        free(ydgp->ydg_items[i].ydi_msg);

    free(ydgp->ydg_items);
    ydgp->ydg_items = NULL;
    ydgp->ydg_count = 0;
    ydgp->ydg_max = 0;
}
