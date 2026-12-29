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
 * The records of the compiled schema in the db: info header, schema
 * nodes, types and their restrictions, identities, features,
 * expressions, leafref targets and extensions.  Not installed.
 *
 * The records of snodes, types, enums and leafrefs are named
 * "*_rec_t" since the compiler uses yc_snode_t and friends for its
 * in-process form.
 */

#ifndef LIBSLAX_YC_STORE_H
#define LIBSLAX_YC_STORE_H

#include "yc_int.h"

#include "gen/yc_snode_id_gen.h"
#include "gen/yc_type_id_gen.h"
#include "gen/yc_range_id_gen.h"
#include "gen/yc_pattern_id_gen.h"
#include "gen/yc_enum_id_gen.h"
#include "gen/yc_ident_id_gen.h"
#include "gen/yc_feature_id_gen.h"
#include "gen/yc_expr_id_gen.h"
#include "gen/yc_ext_id_gen.h"
#include "gen/yc_extinst_id_gen.h"
#include "gen/yc_lref_id_gen.h"
#include "gen/yc_list_id_gen.h"

#define YC_STORE_MAGIC		0x59434442 /* "YCDB" */
#define YC_STORE_VERSION	1
#define YC_STORE_COMPLETE	0x434f4d50 /* "COMP"; written last */
#define YC_STORE_INFO_NAME	"yangc.info"

/* Schema roots held in the info header, in yc_build.c order */
#define YC_STORE_ROOTS		5

/*
 * The header, kept in the db's named header area.  The state is set
 * to YC_STORE_COMPLETE after everything else is written, so a db
 * that was not finished is never valid.
 */
typedef struct yc_info_s {
    uint32_t yi_magic;		/* YC_STORE_MAGIC */
    uint32_t yi_version;	/* YC_STORE_VERSION */
    uint32_t yi_state;		/* YC_STORE_COMPLETE when valid */
    uint32_t yi_flags;		/* YC_GF_* the schema was compiled with */
    uint64_t yi_digest;		/* Digest of the feature states */
    uint32_t yi_snode_count;
    uint32_t yi_spare;
    yc_list_id_t yi_idents;	/* yc_ident_id_t, in identity order */
    yc_list_id_t yi_features;	/* yc_feature_id_t */
    yc_list_id_t yi_modules;	/* yc_module_id_t, in load order */
    yc_list_id_t yi_annots;	/* yc_extinst_id_t of md:annotations */
    yc_snode_id_t yi_roots[YC_STORE_ROOTS]; /* data, rpc, notif, yang-data,
                                               structure */
} yc_info_t;

/*
 * One schema node.  The child and next links make the tree; a child
 * is found by name by walking them.
 */
typedef struct yc_snode_rec_s {
    uint8_t ysn_kind;		/* YC_SN_* */
    uint8_t ysn_status;		/* YC_STATUS_* */
    uint8_t ysn_cfg;		/* YC_CFG_*: the config statement */
    uint8_t ysn_spare;
    uint32_t ysn_flags;		/* YSNF_* */
    yc_module_id_t ysn_module;	/* Namespace owner */
    nus_name_id_t ysn_name;
    yc_snode_id_t ysn_parent;	/* Schema parent (includes choice, case) */
    yc_snode_id_t ysn_dparent;	/* Nearest data-node ancestor */
    yc_snode_id_t ysn_child;
    yc_snode_id_t ysn_next;
    yc_type_id_t ysn_type;	/* leaf, leaf-list */
    yc_type_id_t ysn_eff_type;	/* Type for value checks (leafref: target) */
    yc_list_id_t ysn_defaults;	/* Canonical defaults, as text atoms */
    uint32_t ysn_min;		/* min-elements */
    uint32_t ysn_max;		/* max-elements, 0 = unbounded */
    yc_list_id_t ysn_keys;	/* list: key snodes, in order */
    yc_list_id_t ysn_uniques;	/* list: yc_list_id_t of snodes */
    yc_list_id_t ysn_musts;	/* yc_expr_id_t */
    yc_list_id_t ysn_whens;	/* yc_expr_id_t, with contexts */
    yc_list_id_t ysn_lrefs;	/* yc_lref_id_t */
    nus_name_id_t ysn_default_case; /* choice: name of the default case */
    nus_name_id_t ysn_units;
    yc_stmt_id_t ysn_stmt;	/* Defining statement */
    yc_stmt_id_t ysn_use;	/* "uses"/"augment" that made it */
} yc_snode_rec_t;

/* A type.  Restrictions are the effective (flattened) ones. */
typedef struct yc_type_rec_s {
    uint8_t yt_bt;		/* YC_BT_* */
    uint8_t yt_spare[3];
    uint32_t yt_flags;		/* YTF_* (not the build flags) */
    uint32_t yt_fdigits;	/* decimal64 */
    yc_type_id_t yt_parent;	/* Type of the typedef this one names */
    nus_name_id_t yt_name;	/* Typedef name, or null */
    yc_module_id_t yt_module;	/* Module of that typedef */
    yc_stmt_id_t yt_stmt;	/* The type statement */
    yc_list_id_t yt_ranges;	/* yc_range_id_t: range or length */
    pa_arb_atom_t yt_lim_text;	/* Argument of the effective range/length */
    pa_arb_atom_t yt_lim_msg;	/* Its error-message */
    pa_arb_atom_t yt_lim_tag;	/* Its error-app-tag */
    yc_list_id_t yt_patterns;	/* yc_pattern_id_t, all that apply */
    yc_list_id_t yt_enums;	/* yc_enum_id_t: enums or bits */
    yc_list_id_t yt_members;	/* yc_type_id_t: union members */
    yc_list_id_t yt_bases;	/* yc_ident_id_t: identityref bases */
    pa_arb_atom_t yt_path;	/* leafref path text */
} yc_type_rec_t;

/* One segment of a range or length: sign and magnitude of each end */
typedef struct yc_range_s {
    uint64_t yr_lo;
    uint64_t yr_hi;
    uint8_t yr_lo_neg;
    uint8_t yr_hi_neg;
    uint16_t yr_spare;
} yc_range_t;

typedef struct yc_pattern_s {
    pa_arb_atom_t ypt_text;
    pa_arb_atom_t ypt_msg;
    pa_arb_atom_t ypt_tag;
    uint32_t ypt_invert;	/* invert-match */
    yc_stmt_id_t ypt_stmt;
} yc_pattern_t;

typedef struct yc_enum_rec_s {
    nus_name_id_t yen_name;
    int64_t yen_value;		/* Value or bit position */
    uint8_t yen_status;
    uint8_t yen_disabled;	/* An if-feature does not hold */
    uint16_t yen_spare;
    yc_stmt_id_t yen_stmt;
} yc_enum_rec_t;

typedef struct yc_ident_s {
    nus_name_id_t yii_name;
    yc_module_id_t yii_module;
    uint8_t yii_status;
    uint8_t yii_disabled;
    uint16_t yii_spare;
    uint32_t yii_index;		/* Position in the identity table order */
    yc_list_id_t yii_bases;	/* yc_ident_id_t */
    yc_list_id_t yii_derived;	/* yc_ident_id_t, sorted, transitive */
    yc_stmt_id_t yii_stmt;
} yc_ident_t;

typedef struct yc_feature_s {
    nus_name_id_t yfe_name;
    yc_module_id_t yfe_module;
    uint8_t yfe_status;
    uint8_t yfe_enabled;
    uint16_t yfe_spare;
    yc_stmt_id_t yfe_stmt;
} yc_feature_t;

/* Kinds of expression */
#define YC_EK_MUST	0
#define YC_EK_WHEN	1

typedef struct yc_expr_s {
    uint8_t yx_kind;		/* YC_EK_* */
    uint8_t yx_ctx;		/* YC_WC_*, for a when */
    uint8_t yx_reach;		/* XO_REACH_* bits */
    uint8_t yx_bad;		/* Did not compile */
    pa_arb_atom_t yx_text;	/* As written */
    pa_arb_atom_t yx_canon;	/* Names qualified with module names */
    pa_arb_atom_t yx_msg;	/* error-message of a must */
    pa_arb_atom_t yx_tag;	/* error-app-tag of a must */
    pa_arb_atom_t yx_desc;	/* description */
    yc_module_id_t yx_module;	/* Module of the owning node */
    yc_snode_id_t yx_owner;	/* The node holding it */
    yc_snode_id_t yx_ctx_node;	/* Context node (null: the data root) */
    yc_stmt_id_t yx_stmt;
} yc_expr_t;

/* The target of one leafref type of a leaf */
typedef struct yc_lref_rec_s {
    yc_snode_id_t ylr_leaf;
    yc_type_id_t ylr_type;	/* The leafref type */
    yc_snode_id_t ylr_target;	/* The leaf or leaf-list it names */
    uint32_t ylr_require;	/* require-instance */
} yc_lref_rec_t;

typedef struct yc_ext_s {
    nus_name_id_t yet_name;
    yc_module_id_t yet_module;
    nus_name_id_t yet_arg;	/* Argument name, or null */
    uint32_t yet_yin_element;
    yc_stmt_id_t yet_stmt;
} yc_ext_t;

/* An extension instance that has a meaning to the validator */
typedef struct yc_extinst_s {
    yc_ext_id_t yei_ext;
    pa_arb_atom_t yei_arg;
    yc_stmt_id_t yei_stmt;
    yc_snode_id_t yei_snode;
    yc_type_id_t yei_type;	/* md:annotation: the type */
    yc_module_id_t yei_module;
} yc_extinst_t;

#include "gen/yc_snode_funcs_gen.h"
#include "gen/yc_type_funcs_gen.h"
#include "gen/yc_range_funcs_gen.h"
#include "gen/yc_pattern_funcs_gen.h"
#include "gen/yc_enum_funcs_gen.h"
#include "gen/yc_ident_funcs_gen.h"
#include "gen/yc_feature_funcs_gen.h"
#include "gen/yc_expr_funcs_gen.h"
#include "gen/yc_ext_funcs_gen.h"
#include "gen/yc_extinst_funcs_gen.h"
#include "gen/yc_lref_funcs_gen.h"

/*
 * Lists are counted arrays of 32-bit atoms in the yangc.list arb:
 * the first word is the count.
 */
static inline unsigned
yc_list_count (yc_db_t *dbp, yc_list_id_t id)
{
    const uint32_t *items;

    if (yc_list_id_is_null(id))
        return 0;
    items = pa_arb_atom_addr(dbp->yd_list, pa_arb_atom(yc_list_id_atom_of(id)));
    return items ? items[0] : 0;
}

static inline const uint32_t *
yc_list_items (yc_db_t *dbp, yc_list_id_t id)
{
    const uint32_t *items;

    if (yc_list_id_is_null(id))
        return NULL;
    items = pa_arb_atom_addr(dbp->yd_list, pa_arb_atom(yc_list_id_atom_of(id)));
    return items ? items + 1 : NULL;
}

/* Return a string held in the textpool, or NULL for a null atom */
static inline const char *
yc_db_text (yc_db_t *dbp, pa_arb_atom_t atom)
{
    if (pa_arb_is_null(atom))
        return NULL;
    return nus_textpool_string(dbp->yd_work, pa_arb_atom_of(atom));
}

/* Return a name from the namepool, or NULL for a null name */
static inline const char *
yc_db_name (yc_db_t *dbp, nus_name_id_t id)
{
    if (nus_name_id_is_null(id))
        return NULL;
    return nus_namepool_string(dbp->yd_work, id);
}

/*
 * Open an existing db for reading.  It is refused (NULL, with the
 * reason in *whyp) if it is damaged, from another version of yangc,
 * or was never finished.
 */
yc_db_t *
yc_db_open_ro (const char *filename, const char **whyp);

/* Return the info header of a db */
yc_info_t *
yc_db_info (yc_db_t *dbp);

/*
 * Write the compiled schema of a module set to its db.  The header
 * is finished last.  Return 0 on success.
 */
int
yc_store_write (yc_modset_t *msp);

/* Find the data child of a node by namespace owner and name */
yc_snode_id_t
yc_store_child (yc_db_t *dbp, yc_snode_id_t dparent, yc_module_id_t module,
                const char *name);

/* Print the db contents, for --dump-db */
void
yc_store_dump (yc_db_t *dbp, FILE *fp);

#endif /* LIBSLAX_YC_STORE_H */
