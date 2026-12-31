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
 * Definitions (typedef, grouping, identity, feature, extension): the
 * scope tables, the reference resolver and the checks on them.  Not
 * installed.
 */

#ifndef LIBSLAX_YC_DEFS_H
#define LIBSLAX_YC_DEFS_H

typedef uint8_t yc_dk_t;
#define YDK_TYPEDEF     0
#define YDK_GROUPING    1
#define YDK_IDENTITY    2
#define YDK_FEATURE     3
#define YDK_EXTENSION   4
#define YDK_COUNT       5

struct yc_def_s;

/* A compiled if-feature expression, in postfix order */
#define YII_FEAT	0	/* Push the feature's enabled state */
#define YII_NOT		1
#define YII_AND		2
#define YII_OR		3

typedef struct yc_iff_item_s {
    int yii_op;			/* YII_* */
    struct yc_def_s *yii_feat;	/* YII_FEAT: the feature */
} yc_iff_item_t;

typedef struct yc_iff_s {
    yc_iff_item_t *yi_items;
    unsigned yi_count;
    unsigned yi_max;
} yc_iff_t;

#define YC_STATUS_CURRENT	0
#define YC_STATUS_DEPRECATED	1
#define YC_STATUS_OBSOLETE	2

/* One definition */
typedef struct yc_def_s {
    yc_dk_t yd_kind;
    char *yd_name;
    yc_modinfo_t *yd_mod;	/* The file holding it */
    yc_modinfo_t *yd_fam;	/* The module the file belongs to */
    unsigned yd_modidx;		/* Load order of the file */
    yc_stmt_id_t yd_stmt;
    uint8_t yd_status;		/* YC_STATUS_*, inherited */
    uint8_t yd_scoped;		/* Typedef or grouping below the top level */
    uint8_t yd_color;		/* Cycle search: 0 new, 1 on path, 2 done */
    uint8_t yd_eval;		/* Feature evaluation: 0 new, 1 busy, 2 done */
    uint8_t yd_enabled;		/* Feature enabled, identity not disabled */
    uint8_t yd_cycle;		/* Part of a reference cycle */
    struct yc_def_s **yd_refs;	/* Definitions this one depends on */
    unsigned yd_nrefs;
    unsigned yd_maxrefs;
    yc_iff_t *yd_iffs;		/* Feature, identity: if-features */
    unsigned yd_niffs;
    unsigned yd_maxiffs;
    const char *yd_builtin;	/* Typedef: name of a built-in base type */
    struct yc_def_s *yd_parent;	/* Typedef: the typedef it is based on */
    unsigned yd_index;		/* Identity: bit number */
    uint64_t *yd_derived;	/* Identity: bitmap of derived identities */
} yc_def_t;

typedef struct yc_fsel_s {
    char *yfs_module;
    char **yfs_feats;
    unsigned yfs_count;
    unsigned yfs_max;
} yc_fsel_t;

/* The typedef or identity named by a type or base statement */
typedef struct yc_res_s {
    yc_stmt_id_t yr_stmt;
    yc_def_t *yr_def;
} yc_res_t;

/* An if-feature expression held by a statement that is not a def */
typedef struct yc_sif_s {
    yc_stmt_id_t ysi_owner;
    yc_iff_t ysi_expr;
} yc_sif_t;

struct yc_defset_s {
    yc_modset_t *ds_msp;
    yc_db_t *ds_db;
    yc_def_t **ds_all;		/* Every definition, in creation order */
    unsigned ds_count;
    unsigned ds_max;
    yc_def_t **ds_top;		/* Top-level ones, by module, kind, name */
    unsigned ds_ntop;
    yc_def_t **ds_bystmt;	/* All of them, by statement */
    yc_def_t **ds_idents;	/* Identities, by bit number */
    unsigned ds_nident;
    yc_def_t **ds_stack;	/* Cycle search path */
    unsigned ds_depth;
    unsigned ds_stack_max;
    yc_fsel_t *ds_sel;		/* "-F" selections */
    unsigned ds_nsel;
    unsigned ds_selmax;
    yc_res_t *ds_res;		/* Type and base resolutions, by statement */
    unsigned ds_nres;
    unsigned ds_resmax;
    yc_sif_t *ds_sif;		/* If-features of enum, bit and so on */
    unsigned ds_nsif;
    unsigned ds_sifmax;
};

typedef struct yc_defset_s yc_defset_t;

/* Collect, resolve and check every definition of the module set */
void
yc_defs_run (yc_modset_t *msp);

/* Print what was found, for --dump-defs */
void
yc_defs_dump (yc_modset_t *msp, FILE *fp);

void
yc_defs_free (yc_modset_t *msp);

/* Record a "-F module:feat,..." selection */
void
yc_modset_add_features (yc_modset_t *msp, const char *spec);

/*
 * Resolve a reference ("name" or "prefix:name") made by statement
 * "from" of file "mip".  Problems are reported at "from"; NULL is
 * returned if nothing usable was found.
 */
yc_def_t *
yc_defs_lookup (yc_defset_t *dsp, yc_modinfo_t *mip, yc_stmt_id_t from,
                yc_dk_t kind, const char *text);

/* Return what a type or base statement resolved to, or NULL */
yc_def_t *
yc_defs_resolved (yc_defset_t *dsp, yc_stmt_id_t id);

/* Do all the if-feature expressions held by a statement hold? */
int
yc_defs_stmt_enabled (yc_defset_t *dsp, yc_stmt_id_t id);

/* Find a top-level definition of a module and its submodules, quietly */
yc_def_t *
yc_defs_find (yc_defset_t *dsp, yc_modinfo_t *mip, yc_dk_t kind,
              const char *name);

/* Return the module a file belongs to (itself, for a module) */
yc_modinfo_t *
yc_defs_family (yc_modinfo_t *mip);

/* Is "id" derived from "base" (or is it "base", if orself)? */
int
yc_defs_derived (const yc_def_t *base, const yc_def_t *id, int orself);

#endif /* LIBSLAX_YC_DEFS_H */
