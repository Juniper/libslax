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
 * Shared by the files that finish the schema tree.  Not installed.
 */

#ifndef LIBSLAX_YC_FINISH_H
#define LIBSLAX_YC_FINISH_H

#include "yc_build.h"
#include "yc_store.h"

/* Every schema root: data, rpcs, notifications, yang-data, structure */
#define YC_FIN_ROOTS YC_STORE_ROOTS

typedef struct yc_finish_s {
    yc_modset_t *yf_msp;
    yc_db_t *yf_db;
    struct yc_defset_s *yf_defs;
    yc_snode_t *yf_roots[YC_FIN_ROOTS];
} yc_finish_t;

void
yc_fin_error (yc_finish_t *fp, yc_modinfo_t *file, yc_stmt_id_t id,
              const char *fmt, ...) __attribute__((format(printf, 4, 5)));

void
yc_fin_warn (yc_finish_t *fp, yc_modinfo_t *file, yc_stmt_id_t id,
             const char *fmt, ...) __attribute__((format(printf, 4, 5)));

/* Name of the module that owns a node */
const char *
yc_fin_modname (const yc_snode_t *snp);

/* Split "pfx:name", see yc_finish.c */
yc_modinfo_t *
yc_fin_qname (yc_finish_t *fp, yc_modinfo_t *file, yc_modinfo_t *dflt,
              yc_stmt_id_t id, const char *text, char **copyp,
              const char **namep);

/* Call "func" for each node of the tree, except below disabled nodes */
typedef void (*yc_fin_func_t)(yc_finish_t *fp, yc_snode_t *snp);

void
yc_fin_run_all (yc_finish_t *fp, yc_fin_func_t func);

/* Stages in other files */
void
yc_fin_stage_leafref (yc_finish_t *fp);

void
yc_fin_stage_xpath (yc_finish_t *fp);

void
yc_fin_stage_ext (yc_finish_t *fp);

#endif /* LIBSLAX_YC_FINISH_H */
