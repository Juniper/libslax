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
/*
 * Process-wide reporting controls: warnings turned off by id, warnings
 * promoted to errors, a cap on printed messages and id display.
 */
#define YC_DIAG_OFF_MAX 32
static const char *yc_diag_off[YC_DIAG_OFF_MAX];
static unsigned yc_diag_off_count;
static const char *yc_diag_on[YC_DIAG_OFF_MAX];
static unsigned yc_diag_on_count;
static int yc_diag_werror;
static unsigned yc_diag_max_errors;
static int yc_diag_show_ids;

static int
yc_diag_listed (const char **listp, unsigned count, const char *id)
{
    unsigned i;

    for (i = 0; i < count; i++)
        if (strcmp(listp[i], id) == 0)
            return TRUE;
    return FALSE;
}

/*
 * Handle a "-W" argument: "no-<id>" silences a warning, "<id>" makes
 * it an error, "error" makes every warning an error.  Return -1 if
 * the argument is not understood.
 */
int
yc_diag_option (const char *arg)
{
    const char *id = arg;
    const char **listp = yc_diag_on;
    unsigned *countp = &yc_diag_on_count;

    if (strcmp(arg, "error") == 0) {
        yc_diag_werror = TRUE;
        return 0;
    }

    if (strncmp(arg, "no-", 3) == 0) {
        id = arg + 3;
        listp = yc_diag_off;
        countp = &yc_diag_off_count;
    }

    if (*id == '\0' || *countp == YC_DIAG_OFF_MAX)
        return -1;

    listp[*countp] = id;
    *countp += 1;
    return 0;
}

void
yc_diag_set_max_errors (unsigned max)
{
    yc_diag_max_errors = max;
}

void
yc_diag_set_show_ids (int show)
{
    yc_diag_show_ids = show;
}

static void
yc_diag_addv (yc_diag_t *ydgp, yc_diag_level_t level, const char *id,
              unsigned line, unsigned col, const char *fmt, va_list vap)
{
    char *msg = NULL;

    if (level == YC_DIAG_WARNING) {
        if (yc_diag_listed(yc_diag_off, yc_diag_off_count, id))
            return;
        if (yc_diag_werror || yc_diag_listed(yc_diag_on, yc_diag_on_count,
                                             id))
            level = YC_DIAG_ERROR;
    }

    if (ydgp->ydg_count == ydgp->ydg_max) {
        unsigned max = ydgp->ydg_max ? ydgp->ydg_max * 2 : 16;
        yc_diag_item_t *items = realloc(ydgp->ydg_items,
                                        max * sizeof(*items));
        if (items == NULL)
            return;
        ydgp->ydg_items = items;
        ydgp->ydg_max = max;
    }

    if (vasprintf(&msg, fmt, vap) < 0)
        return;

    if (level == YC_DIAG_ERROR)
        ydgp->ydg_errors += 1;
    else
        ydgp->ydg_warnings += 1;

    yc_diag_item_t *itemp = &ydgp->ydg_items[ydgp->ydg_count++];
    itemp->ydi_level = level;
    itemp->ydi_line = line;
    itemp->ydi_col = col;
    itemp->ydi_seq = ydgp->ydg_errors + ydgp->ydg_warnings;
    itemp->ydi_id = id;
    itemp->ydi_msg = msg;
}

/* Add a message with an explicit id */
void
yc_diag_add_id (yc_diag_t *ydgp, yc_diag_level_t level, const char *id,
                unsigned line, unsigned col, const char *fmt, ...)
{
    va_list vap;

    va_start(vap, fmt);
    yc_diag_addv(ydgp, level, id, line, col, fmt, vap);
    va_end(vap);
}

/* Add a message with the generic id for its level */
void
yc_diag_add (yc_diag_t *ydgp, yc_diag_level_t level, unsigned line,
             unsigned col, const char *fmt, ...)
{
    va_list vap;

    va_start(vap, fmt);
    yc_diag_addv(ydgp, level, level == YC_DIAG_ERROR
                 ? YC_MSG_ERROR : YC_MSG_WARNING, line, col, fmt, vap);
    va_end(vap);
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
    unsigned i, shown = 0;

    qsort(ydgp->ydg_items, ydgp->ydg_count, sizeof(*ydgp->ydg_items),
          yc_diag_compare);

    for (i = 0; i < ydgp->ydg_count; i++) {
        yc_diag_item_t *itemp = &ydgp->ydg_items[i];
        const char *label = itemp->ydi_level == YC_DIAG_ERROR
            ? "error" : "warning";
        const char *idp = yc_diag_show_ids ? " [" : "";
        const char *idt = yc_diag_show_ids ? itemp->ydi_id : "";
        const char *ide = yc_diag_show_ids ? "]" : "";

        if (yc_diag_max_errors && itemp->ydi_level == YC_DIAG_ERROR
                && ++shown > yc_diag_max_errors) {
            free(itemp->ydi_msg);
            continue;
        }

        if (itemp->ydi_line)
            fprintf(fp, "%s:%u:%u: %s: %s%s%s%s\n", ydgp->ydg_file,
                    itemp->ydi_line, itemp->ydi_col, label, itemp->ydi_msg,
                    idp, idt, ide);
        else
            fprintf(fp, "%s: %s: %s%s%s%s\n", ydgp->ydg_file, label,
                    itemp->ydi_msg, idp, idt, ide);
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
