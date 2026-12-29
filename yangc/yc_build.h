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
 * The schema tree: one snode per schema node of the implemented
 * modules, with groupings expanded in place.  Not installed.
 */

#ifndef LIBSLAX_YC_BUILD_H
#define LIBSLAX_YC_BUILD_H

#include "yc_defs.h"
#include "yc_type.h"

/* The kinds of schema node */
typedef enum yc_sn_e {
    YC_SN_NONE = 0,
    YC_SN_CONTAINER,
    YC_SN_LEAF,
    YC_SN_LEAF_LIST,
    YC_SN_LIST,
    YC_SN_CHOICE,
    YC_SN_CASE,
    YC_SN_ANYDATA,
    YC_SN_ANYXML,
    YC_SN_RPC,
    YC_SN_ACTION,
    YC_SN_INPUT,
    YC_SN_OUTPUT,
    YC_SN_NOTIFICATION,
    YC_SN_ROOT_DATA,		/* Parent of top-level data nodes */
    YC_SN_ROOT_RPC,		/* Parent of rpc nodes */
    YC_SN_ROOT_NOTIF,		/* Parent of top-level notifications */
    YC_SN_MAX			/* Count of kinds; keep last */
} yc_sn_t;

typedef uint32_t yc_snode_flags_t;
#define YSNF_CONFIG	(1<<0)	/* Effective config is true */
#define YSNF_NOCONFIG	(1<<1)	/* In an rpc, action or notification */
#define YSNF_PRESENCE	(1<<2)	/* Container with a presence statement */
#define YSNF_NP_CONTAINER (1<<3) /* Container without presence */
#define YSNF_MANDATORY	(1<<4)	/* Mandatory */
#define YSNF_USER_ORDER	(1<<5)	/* ordered-by user */
#define YSNF_DISABLED	(1<<6)	/* An if-feature does not hold */
#define YSNF_HAS_WHEN	(1<<7)	/* At least one when applies */
#define YSNF_HAS_MUST	(1<<8)	/* At least one must applies */
#define YSNF_AUGMENTED	(1<<9)	/* Added by an augment */
#define YSNF_IMPLICIT	(1<<10)	/* Case of a shorthand, or input/output
                                   with no statement */

/* The explicit setting of a config statement */
#define YC_CFG_UNSET	0
#define YC_CFG_TRUE	1
#define YC_CFG_FALSE	2

/*
 * Where a when expression is evaluated from (7950 7.21.5).  A when
 * on a data node uses the node itself; on a choice or case, the
 * closest data ancestor; on uses and augment, the parent of the
 * place of use and the target of the augment.
 */
#define YC_WC_SELF		0
#define YC_WC_DPARENT		1
#define YC_WC_USES_PARENT	2
#define YC_WC_AUGMENT_TARGET	3

/*
 * A must, a when or an if-feature owner, with the file that holds it
 * (prefixes in the expression resolve through that file).
 */
typedef struct yc_sexpr_s {
    yc_stmt_id_t yse_stmt;	/* The must or when; the owner of if-features */
    yc_modinfo_t *yse_file;
    uint8_t yse_ctx;		/* YC_WC_* for a when */
} yc_sexpr_t;

typedef struct yc_snode_s yc_snode_t;

struct yc_snode_s {
    uint8_t ysn_kind;		/* YC_SN_* */
    uint8_t ysn_status;		/* YC_STATUS_* */
    uint8_t ysn_cfg;		/* YC_CFG_*: the config statement */
    uint8_t ysn_spare;
    yc_snode_flags_t ysn_flags;	/* YSNF_* */
    unsigned ysn_seq;		/* Creation order */
    char *ysn_name;
    yc_modinfo_t *ysn_module;	/* Namespace owner: the using module */
    yc_modinfo_t *ysn_file;	/* File holding ysn_stmt */
    yc_modinfo_t *ysn_loc_file;	/* Where to report problems */
    yc_stmt_id_t ysn_loc;	/* Statement in ysn_loc_file */
    yc_snode_t *ysn_parent;	/* Schema parent (includes choice, case) */
    yc_snode_t *ysn_dparent;	/* Nearest data-node ancestor */
    yc_snode_t *ysn_child;
    yc_snode_t *ysn_last;
    yc_snode_t *ysn_next;
    yc_stmt_id_t ysn_stmt;	/* Defining statement (null if implicit) */
    yc_stmt_id_t ysn_use;	/* The uses or augment that made it */
    yc_stmt_id_t ysn_type_stmt;	/* leaf, leaf-list: the type statement */
    yc_type_t *ysn_type;
    yc_stmt_id_t ysn_cfg_stmt;	/* The config statement in effect */
    yc_modinfo_t *ysn_cfg_file;
    yc_strlist_t ysn_defaults;	/* leaf, leaf-list: default values */
    char *ysn_default_case;	/* choice: name of the default case */
    char *ysn_units;
    char *ysn_key;		/* list: argument of key */
    yc_stmt_id_t *ysn_uniques;	/* list: unique statements */
    unsigned ysn_unique_count;
    unsigned ysn_unique_max;
    uint32_t ysn_min;		/* min-elements */
    uint32_t ysn_max;		/* max-elements, 0 for unbounded */
    yc_sexpr_t *ysn_musts;
    unsigned ysn_must_count;
    unsigned ysn_must_max;
    yc_sexpr_t *ysn_whens;
    unsigned ysn_when_count;
    unsigned ysn_when_max;
    yc_sexpr_t *ysn_iffs;	/* Statements holding if-features */
    unsigned ysn_iff_count;
    unsigned ysn_iff_max;
};

typedef struct yc_build_s yc_build_t;

/* Build the schema tree of the implemented modules */
void
yc_build_run (yc_modset_t *msp);

void
yc_build_free (yc_modset_t *msp);

/* Return the root of the data, rpc or notification nodes, or NULL */
yc_snode_t *
yc_build_root (yc_modset_t *msp, yc_sn_t kind);

/*
 * Find the data child of "parent" with the given module and name,
 * looking through choices and cases.  A choice is found by its own
 * name.  The module is the namespace owner of the child.
 */
yc_snode_t *
yc_snode_data_child (yc_snode_t *parent, const yc_modinfo_t *module,
                     const char *name);

/* Return the name of a kind of node */
const char *
yc_sn_name (yc_sn_t kind);

/*
 * Settle config inheritance (7950 7.21.1) and the uniqueness of
 * data sibling names (6.2.1) for a subtree, or for the whole tree if
 * "node" is NULL.  Run again after nodes are added or changed.
 */
void
yc_build_finish (yc_modset_t *msp, yc_snode_t *node);

/*
 * Support for yc_augment.c.  Find the target of a top-level augment
 * (reporting problems unless "quiet"), apply an augment to its
 * target, and report an error at a statement.
 */
yc_snode_t *
yc_build_augment_find (yc_modset_t *msp, yc_modinfo_t *file,
                       yc_stmt_id_t aid, int quiet);

int
yc_build_augment_add (yc_modset_t *msp, yc_snode_t *target,
                      yc_modinfo_t *module, yc_modinfo_t *file,
                      yc_stmt_id_t aid, yc_snode_t **firstp);

void
yc_build_report (yc_modset_t *msp, yc_modinfo_t *file, yc_stmt_id_t id,
                 const char *msg);

/* Apply the top-level augments of the implemented modules */
void
yc_augment_run (yc_modset_t *msp);

/* Print the tree of each implemented module, for --tree */
void
yc_build_tree (yc_modset_t *msp, FILE *fp, int detail);

#endif /* LIBSLAX_YC_BUILD_H */
