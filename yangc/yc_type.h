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
 * Types: the resolved form of every type statement, with its
 * restrictions flattened, and the checker for values of a type.  Not
 * installed.
 */

#ifndef LIBSLAX_YC_TYPE_H
#define LIBSLAX_YC_TYPE_H

#include "yc_defs.h"

/* The built-in types, in alphabetical order of their names */
typedef uint8_t yc_bt_t;
#define YC_BT_NONE      0
#define YC_BT_BINARY    1
#define YC_BT_BITS      2
#define YC_BT_BOOLEAN   3
#define YC_BT_DECIMAL64 4
#define YC_BT_EMPTY     5
#define YC_BT_ENUMERATION 6
#define YC_BT_IDENTITYREF 7
#define YC_BT_INSTANCE_ID 8
#define YC_BT_INT16     9
#define YC_BT_INT32     10
#define YC_BT_INT64     11
#define YC_BT_INT8      12
#define YC_BT_LEAFREF   13
#define YC_BT_STRING    14
#define YC_BT_UINT16    15
#define YC_BT_UINT32    16
#define YC_BT_UINT64    17
#define YC_BT_UINT8     18
#define YC_BT_UNION     19
#define YC_BT_MAX       20	/* Count of types; keep last */

/* A signed 65-bit number: a sign and a magnitude (zero is never negative) */
typedef struct yc_num_s {
    int yn_neg;
    uint64_t yn_mag;
} yc_num_t;

/* One segment of a range or length */
typedef struct yc_seg_s {
    yc_num_t ysg_lo;
    yc_num_t ysg_hi;
} yc_seg_t;

/* One pattern; patterns accumulate down a typedef chain */
typedef struct yc_pat_s {
    char *ypt_text;
    int ypt_invert;		/* invert-match */
    char *ypt_msg;		/* error-message, or NULL */
    char *ypt_tag;		/* error-app-tag, or NULL */
    void *ypt_re;		/* Compiled xmlRegexp */
    yc_stmt_id_t ypt_stmt;
} yc_pat_t;

/* An enum (value) or a bit (position) */
typedef struct yc_enum_s {
    char *yen_name;
    int64_t yen_value;
    uint8_t yen_status;		/* YC_STATUS_* */
    uint8_t yen_disabled;	/* An if-feature does not hold */
    yc_stmt_id_t yen_stmt;
} yc_enum_t;

typedef uint32_t yc_type_flags_t;
#define YTF_REQUIRE_INSTANCE	(1<<0)	/* leafref, instance-identifier */
#define YTF_HAS_LEAFREF		(1<<1)	/* A leafref is part of the type */
#define YTF_BUSY		(1<<2)	/* Being built (cycle guard) */
#define YTF_BAD			(1<<3)	/* Had errors; checks are skipped */
#define YTF_LIMITED		(1<<4)	/* Some level restricts range/length */

typedef struct yc_type_s yc_type_t;

/*
 * The effective (flattened) restrictions are held in each type, so a
 * value check is one step.  The messages are those of the level that
 * set the effective range or length.
 */
struct yc_type_s {
    yc_bt_t yt_bt;
    yc_type_flags_t yt_flags;	/* YTF_* */
    unsigned yt_fdigits;	/* decimal64 */
    yc_stmt_id_t yt_stmt;	/* The type statement */
    yc_modinfo_t *yt_mod;	/* The file holding it */
    yc_def_t *yt_def;		/* The typedef named, or NULL if built-in */
    yc_type_t *yt_parent;	/* The type of that typedef */
    yc_seg_t *yt_segs;		/* Range (numbers) or length (string, binary) */
    unsigned yt_seg_count;
    char *yt_lim_text;		/* Argument of the effective range/length */
    char *yt_lim_msg;		/* Its error-message, or NULL */
    char *yt_lim_tag;		/* Its error-app-tag, or NULL */
    yc_pat_t **yt_pats;		/* All patterns that apply */
    unsigned yt_pat_count;
    unsigned yt_pat_max;
    yc_enum_t *yt_enums;	/* Enums or bits */
    unsigned yt_enum_count;
    unsigned yt_enum_max;
    yc_type_t **yt_members;	/* Union members */
    unsigned yt_member_count;
    unsigned yt_member_max;
    yc_def_t **yt_bases;	/* identityref bases */
    unsigned yt_base_count;
    unsigned yt_base_max;
    char *yt_path;		/* leafref path */
    uint32_t yt_dbid;		/* Table entry it was built from, or 0 */
};

typedef struct yc_typeset_s yc_typeset_t;

/* Build and check the type of every type statement of the module set */
void
yc_types_run (yc_modset_t *msp);

void
yc_types_free (yc_modset_t *msp);

/* Return the type of a type statement, or NULL */
yc_type_t *
yc_types_find (yc_modset_t *msp, yc_stmt_id_t id);

/* Print what was found, for --dump-types */
void
yc_types_dump (yc_modset_t *msp, FILE *fp);

/*
 * Check the lines of "in" ("name value" or "!name value"; "!" gives
 * module-statement rules) against the top-level typedefs and leaves
 * of the implemented modules, printing one result per line to "out".
 * This is a test aid until the validator exists.
 */
void
yc_types_check_file (yc_modset_t *msp, FILE *in, FILE *out);

/*
 * Value checking.  The context says how to find the module that a
 * prefix names (NULL: the default namespace), for identityref and
 * instance-identifier values.
 */
typedef yc_modinfo_t *(*yc_vprefix_func_t)(void *ctx, const char *prefix);

#define YVF_STMT	(1<<0)	/* Value of a statement: hex and octal ok */

struct yc_vctx_s;
struct yc_verr_s;

/*
 * Check an identityref value when the identities are not in a module
 * set (the validator works from the schema db).  Return 0, setting
 * *canonp to the canonical form, or -1 describing the failure.
 */
typedef int (*yc_vident_func_t)(void *ctx, const struct yc_type_s *typep,
                                const char *text, char **canonp,
                                struct yc_verr_s *errp);

typedef struct yc_vctx_s {
    yc_defset_t *yv_defs;
    yc_vprefix_func_t yv_prefix;
    void *yv_ctx;
    unsigned yv_flags;		/* YVF_* */
    yc_vident_func_t yv_ident;	/* If set, checks identityref values */
} yc_vctx_t;

/* Why a value failed, and the messages of the restriction that did it */
typedef struct yc_verr_s {
    char yve_reason[256];
    const char *yve_msg;	/* error-message of the restriction */
    const char *yve_tag;	/* error-app-tag of the restriction */
} yc_verr_t;

/*
 * Check a value against a type.  Return 0 if it is valid, setting
 * *canonp (if not NULL) to the canonical form, which the caller
 * frees; else return -1 and describe the failure in *errp.
 */
int
yc_value_check (const yc_type_t *typep, const char *text,
                const yc_vctx_t *ctxp, char **canonp, yc_verr_t *errp);

/* Fill in a context that resolves prefixes as the module "mip" does */
void
yc_vctx_module (yc_modset_t *msp, yc_modinfo_t *mip, yc_vctx_t *ctxp);

/* Return the name of a built-in type */
const char *
yc_bt_name (yc_bt_t bt);

#endif /* LIBSLAX_YC_TYPE_H */
