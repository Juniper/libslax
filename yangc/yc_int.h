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
 * Internal definitions for libyangc: the schema db, the statement
 * tree, the diagnostics list, the lexer and the parser.  Not
 * installed.
 */

#ifndef LIBSLAX_YC_INT_H
#define LIBSLAX_YC_INT_H

#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include <stddef.h>

#include <libpsu/psucommon.h>
#include <parrotdb/pacommon.h>
#include <parrotdb/paconfig.h>
#include <parrotdb/pammap.h>
#include <parrotdb/pafixed.h>
#include <parrotdb/paarb.h>
#include <parrotdb/paistr.h>
#include <parrotdb/papat.h>
#include <libnus/nus_workspace.h>

#include "yangc.h"

#include "gen/yc_stmt_id_gen.h"
#include "gen/yc_module_id_gen.h"

/*
 * The statement tree.  The grammar check classifies each statement
 * into ys_kw; until then it is YC_KW_NONE.
 */
typedef uint8_t yc_kw_t;
#define YC_KW_NONE      0	/* Not yet classified */
#define YC_KW_UNKNOWN   1	/* Unprefixed keyword inside an extension */
#define YC_KW_EXT       2	/* Extension statement ("prefix:name") */

    /* In the order of RFC 7950 section 14 */
#define YC_KW_MODULE    3
#define YC_KW_SUBMODULE 4
#define YC_KW_YANG_VERSION 5
#define YC_KW_IMPORT    6
#define YC_KW_INCLUDE   7
#define YC_KW_NAMESPACE 8
#define YC_KW_PREFIX    9
#define YC_KW_BELONGS_TO 10
#define YC_KW_ORGANIZATION 11
#define YC_KW_CONTACT   12
#define YC_KW_DESCRIPTION 13
#define YC_KW_REFERENCE 14
#define YC_KW_UNITS     15
#define YC_KW_REVISION  16
#define YC_KW_REVISION_DATE 17
#define YC_KW_EXTENSION 18
#define YC_KW_ARGUMENT  19
#define YC_KW_YIN_ELEMENT 20
#define YC_KW_IDENTITY  21
#define YC_KW_BASE      22
#define YC_KW_FEATURE   23
#define YC_KW_IF_FEATURE 24
#define YC_KW_TYPEDEF   25
#define YC_KW_TYPE      26
#define YC_KW_RANGE     27
#define YC_KW_FRACTION_DIGITS 28
#define YC_KW_LENGTH    29
#define YC_KW_PATTERN   30
#define YC_KW_MODIFIER  31
#define YC_KW_DEFAULT   32
#define YC_KW_ENUM      33
#define YC_KW_BIT       34
#define YC_KW_POSITION  35
#define YC_KW_VALUE     36
#define YC_KW_PATH      37
#define YC_KW_REQUIRE_INSTANCE 38
#define YC_KW_STATUS    39
#define YC_KW_CONFIG    40
#define YC_KW_MANDATORY 41
#define YC_KW_PRESENCE  42
#define YC_KW_ORDERED_BY 43
#define YC_KW_MUST      44
#define YC_KW_ERROR_MESSAGE 45
#define YC_KW_ERROR_APP_TAG 46
#define YC_KW_MIN_ELEMENTS 47
#define YC_KW_MAX_ELEMENTS 48
#define YC_KW_GROUPING  49
#define YC_KW_CONTAINER 50
#define YC_KW_LEAF      51
#define YC_KW_LEAF_LIST 52
#define YC_KW_LIST      53
#define YC_KW_KEY       54
#define YC_KW_UNIQUE    55
#define YC_KW_CHOICE    56
#define YC_KW_CASE      57
#define YC_KW_ANYDATA   58
#define YC_KW_ANYXML    59
#define YC_KW_USES      60
#define YC_KW_REFINE    61
#define YC_KW_AUGMENT   62
#define YC_KW_WHEN      63
#define YC_KW_RPC       64
#define YC_KW_ACTION    65
#define YC_KW_INPUT     66
#define YC_KW_OUTPUT    67
#define YC_KW_NOTIFICATION 68
#define YC_KW_DEVIATION 69
#define YC_KW_DEVIATE   70
#define YC_KW_MAX       71	/* Count of keywords; keep last */

typedef uint8_t yc_stmt_flags_t;
#define YSF_EXT		(1<<0)	/* Extension keyword ("prefix:name") */
#define YSF_ERROR	(1<<1)	/* Syntax error in the statement header */

typedef struct yc_stmt_s {
    uint8_t ys_kw;		/* Keyword (YC_KW_*) */
    yc_stmt_flags_t ys_flags;	/* YSF_* */
    uint16_t ys_spare;
    nus_name_id_t ys_keyword;	/* Keyword text; "pfx:name" for ext */
    pa_arb_atom_t ys_arg;	/* Argument (textpool), or null */
    yc_stmt_id_t ys_parent;
    yc_stmt_id_t ys_child;	/* First substatement */
    yc_stmt_id_t ys_next;	/* Next sibling */
    nus_srcloc_t ys_loc;	/* File, line, column */
} yc_stmt_t;

/*
 * The schema db: a parrotdb file holding a libnus workspace (names,
 * text, source files) and the yangc tables.
 */
struct yc_db_s {
    pa_mmap_t *yd_mmap;		/* The file, or anonymous memory */
    nus_workspace_t *yd_work;	/* Namepool, textpool, srcfiles */
    pa_fixed_t *yd_stmt;	/* yc_stmt_t table */
    pa_fixed_t *yd_module;	/* yc_module_t table */
    pa_arb_t *yd_list;		/* Counted arrays of ids (yc_list_id_t) */
    struct yc_info_s *yd_info;	/* The header (yc_store.h) */
    pa_fixed_t *yd_snode;	/* yc_snode_rec_t table */
    pa_fixed_t *yd_type;	/* yc_type_rec_t table */
    pa_fixed_t *yd_range;	/* yc_range_t table */
    pa_fixed_t *yd_pattern;	/* yc_pattern_t table */
    pa_fixed_t *yd_enum;	/* yc_enum_rec_t table */
    pa_fixed_t *yd_ident;	/* yc_ident_t table */
    pa_fixed_t *yd_feature;	/* yc_feature_t table */
    pa_fixed_t *yd_expr;	/* yc_expr_t table */
    pa_fixed_t *yd_ext;		/* yc_ext_t table */
    pa_fixed_t *yd_extinst;	/* yc_extinst_t table */
    pa_fixed_t *yd_lref;	/* yc_lref_rec_t table */
};

/* The number of a statement id, for sorting and searching */
#define YC_SNUM(_id) ((_id).ysid_atom.pfa_atom)

#define YC_SHIFT	12	/* Bit shift for fixed table paging */
#define YC_MAX_ATOMS	(1<<26)	/* Max entries in a table */

/*
 * One module or submodule.  The loader keeps the cross-references
 * (imports, includes, prefix maps) in the process; see yc_modinfo_t.
 */
typedef uint16_t yc_module_flags_t;
#define YMF_IMPLEMENTED	(1<<0)	/* Contributes data nodes and so on */
#define YMF_IMPORT_ONLY	(1<<1)	/* Only supplies definitions */
#define YMF_SUBMODULE	(1<<2)	/* Is a submodule */
#define YMF_BUNDLED	(1<<3)	/* Found in the installed module directory */
#define YMF_ERROR	(1<<4)	/* Had errors when loaded */

typedef struct yc_module_s {
    uint8_t ym_version;		/* YC_VERSION_* */
    uint8_t ym_spare;
    yc_module_flags_t ym_flags;	/* YMF_* */
    nus_name_id_t ym_name;
    nus_name_id_t ym_revision;	/* Newest revision, or null */
    nus_name_id_t ym_namespace;	/* Modules only */
    nus_name_id_t ym_prefix;	/* Module prefix, or belongs-to prefix */
    yc_module_id_t ym_belongs;	/* Submodule: the module, or null */
    yc_stmt_id_t ym_root;	/* The module or submodule statement */
} yc_module_t;

#include "gen/yc_stmt_funcs_gen.h"
#include "gen/yc_module_funcs_gen.h"

yc_db_t *
yc_db_open (const char *filename);

void
yc_db_close (yc_db_t *dbp);

/* Return the argument text of a statement, or NULL if it has none */
static inline const char *
yc_stmt_arg (yc_db_t *dbp, const yc_stmt_t *ysp)
{
    if (pa_arb_is_null(ysp->ys_arg))
        return NULL;
    return nus_textpool_string(dbp->yd_work, pa_arb_atom_of(ysp->ys_arg));
}

/* Return the keyword text of a statement */
static inline const char *
yc_stmt_keyword (yc_db_t *dbp, const yc_stmt_t *ysp)
{
    return nus_namepool_string(dbp->yd_work, ysp->ys_keyword);
}

/*
 * Diagnostics are collected per input file, then flushed in line
 * order, so the lexer can report version-dependent problems after
 * the parser has found the yang-version statement.
 */
typedef uint8_t yc_diag_level_t;
#define YC_DIAG_ERROR   0
#define YC_DIAG_WARNING 1

/*
 * Stable message ids, used by "-W no-<id>" and shown by "--msg-ids".
 * Messages without a specific id use the generic "error" or "warning".
 */
#define YC_MSG_ERROR "error"
#define YC_MSG_WARNING "warning"
#define YC_MSG_STMT_ORDER "stmt-order"
#define YC_MSG_BAD_ESCAPE "bad-escape"
#define YC_MSG_FEATURE_SEL "feature-select"
#define YC_MSG_DUP_MODULE "duplicate-module"
#define YC_MSG_REV_NAME "revision-name"
#define YC_MSG_ORPHAN_SUB "orphan-submodule"
#define YC_MSG_XML "xml"

typedef struct yc_diag_item_s {
    yc_diag_level_t ydi_level;
    unsigned ydi_line;		/* 0 if not tied to a place */
    unsigned ydi_col;
    unsigned ydi_seq;		/* Report order, for a stable sort */
    const char *ydi_id;		/* Stable message id (YC_MSG_*) */
    char *ydi_msg;
} yc_diag_item_t;

typedef struct yc_diag_s {
    const char *ydg_file;	/* Name used in messages */
    yc_diag_item_t *ydg_items;
    unsigned ydg_count;
    unsigned ydg_max;
    unsigned ydg_errors;	/* Total errors added */
    unsigned ydg_warnings;	/* Total warnings added */
} yc_diag_t;

void
yc_diag_init (yc_diag_t *ydgp, const char *file);

void
yc_diag_add (yc_diag_t *ydgp, yc_diag_level_t level, unsigned line,
             unsigned col, const char *fmt, ...);

void
yc_diag_add_id (yc_diag_t *ydgp, yc_diag_level_t level, const char *id,
                unsigned line, unsigned col, const char *fmt, ...);

int
yc_diag_option (const char *arg);

void
yc_diag_set_max_errors (unsigned max);

void
yc_diag_set_show_ids (int show);

void
yc_diag_flush (yc_diag_t *ydgp, FILE *fp);

void
yc_diag_clean (yc_diag_t *ydgp);

/*
 * The lexer.  A token is a string (quoted or not), a punctuation
 * character, or the end of the input.  Problems that depend on the
 * module's yang-version are noted as issues and reported by
 * yc_lex_apply_version().
 */
typedef uint8_t yc_tok_type_t;
#define YCT_EOF         0
#define YCT_LBRACE      1
#define YCT_RBRACE      2
#define YCT_SEMI        3
#define YCT_PLUS        4
#define YCT_STRING      5

typedef uint32_t yc_lex_tflags_t;
#define YLTF_QUOTED	(1<<0)	/* String was quoted */

typedef uint8_t yc_issue_kind_t;
#define YLI_BAD_ESCAPE  0	/* Backslash not followed by n t " \ */
#define YLI_QUOTE_IN_WORD 1	/* Quote character in an unquoted string */

typedef struct yc_lex_issue_s {
    yc_issue_kind_t yli_kind;
    unsigned yli_line;
    unsigned yli_col;
    int yli_ch;			/* Offending character, if any */
} yc_lex_issue_t;

typedef struct yc_lex_s {
    const char *yl_buf;		/* Input text */
    size_t yl_len;		/* Length of yl_buf */
    size_t yl_off;		/* Current offset */
    unsigned yl_line;		/* Current line, from 1 */
    unsigned yl_col;		/* Current column, from 1 */
    yc_diag_t *yl_diag;		/* Where problems are reported */
    yc_lex_issue_t *yl_issues;	/* Version-dependent problems */
    unsigned yl_issue_count;
    unsigned yl_issue_max;
    yc_tok_type_t yl_type;	/* Current token */
    yc_lex_tflags_t yl_flags;	/* YLTF_* of current token */
    unsigned yl_tok_line;	/* Where the token starts */
    unsigned yl_tok_col;
    char *yl_text;		/* Processed text of a string token */
    size_t yl_text_len;
    size_t yl_text_max;
    int yl_failed;		/* Out of memory */
    int yl_truncated;		/* Unterminated string or comment ended input */
} yc_lex_t;

/* YANG versions, as stored by yc_lex_apply_version() */
#define YC_VERSION_1_0	10
#define YC_VERSION_1_1	11

void
yc_lex_init (yc_lex_t *ylp, const char *buf, size_t len, yc_diag_t *ydgp);

void
yc_lex_clean (yc_lex_t *ylp);

/* Report bad UTF-8 and disallowed characters; return the count */
unsigned
yc_lex_check_chars (yc_lex_t *ylp);

/* Read the next token into the lexer's yl_* fields */
yc_tok_type_t
yc_lex_next (yc_lex_t *ylp);

/* Report the version-dependent problems seen so far */
void
yc_lex_apply_version (yc_lex_t *ylp, int version);

/*
 * The parser.  Statements are built into the db; the root statement
 * id is returned, or null if nothing usable was read.  Problems are
 * added to ydgp.
 */
yc_stmt_id_t
yc_parse_buffer (yc_db_t *dbp, const char *path, const char *buf,
                 size_t len, yc_diag_t *ydgp);

yc_stmt_id_t
yc_parse_file (yc_db_t *dbp, const char *path, yc_diag_t *ydgp);

/* Return the module's YANG version (YC_VERSION_*); 1.0 if not stated */
int
yc_stmt_version (yc_db_t *dbp, yc_stmt_id_t root);

/*
 * The keyword table (yc_kw.c).  Each keyword has an argument kind
 * and a list of the substatements it may hold.
 */
typedef uint8_t yc_arg_kind_t;
#define YC_AK_NONE      0	/* Takes no argument */
#define YC_AK_STRING    1	/* Any string */
#define YC_AK_IDENT     2	/* identifier */
#define YC_AK_PREFIX    3	/* prefix-arg: an identifier */
#define YC_AK_IDREF     4	/* [prefix ":"] identifier */
#define YC_AK_URI       5	/* uri (loose) */
#define YC_AK_DATE      6	/* date-arg */
#define YC_AK_VERSION   7	/* yang-version-arg */
#define YC_AK_BOOL      8	/* "true" or "false" */
#define YC_AK_STATUS    9	/* current, deprecated, obsolete */
#define YC_AK_MIN_VALUE 10	/* non-negative integer (32 bits) */
#define YC_AK_MAX_VALUE 11	/* "unbounded" or positive integer */
#define YC_AK_ORDERED_BY 12	/* user or system */
#define YC_AK_KEY       13	/* key-arg */
#define YC_AK_UNIQUE    14	/* unique-arg */
#define YC_AK_RANGE     15	/* range-arg */
#define YC_AK_LENGTH    16	/* length-arg */
#define YC_AK_FRACTION  17	/* fraction-digits-arg */
#define YC_AK_POSITION  18	/* position-value-arg */
#define YC_AK_INTEGER   19	/* integer-value-arg (32 bits) */
#define YC_AK_ENUM_NAME 20	/* enum name: not empty, no edge space */
#define YC_AK_DEVIATE   21	/* deviate-arg */
#define YC_AK_IF_FEATURE 22	/* identifier-ref (1.0) or expression */
#define YC_AK_PATH      23	/* path-arg (leafref) */
#define YC_AK_ABS_NODEID 24	/* absolute-schema-nodeid */
#define YC_AK_DESC_NODEID 25	/* descendant-schema-nodeid */
#define YC_AK_AUGMENT   26	/* absolute, or descendant inside uses */
#define YC_AK_MODIFIER  27	/* "invert-match" */

/* Substatement cardinality */
#define YC_CARD_OPT	0	/* Zero or one */
#define YC_CARD_ONE	1	/* Exactly one */
#define YC_CARD_ANY	2	/* Zero or more */
#define YC_CARD_PLUS	3	/* One or more */

/* Substatement flags */
#define YKSF_V11	(1<<0)	/* Allowed only in YANG 1.1 */
#define YKSF_ONCE10	(1<<1)	/* At most once in YANG 1.0 */

typedef struct yc_kw_sub_s {
    uint8_t yks_kw;		/* YC_KW_*, or YC_KW_NONE to end the list */
    uint8_t yks_card;		/* YC_CARD_* */
    uint8_t yks_flags;		/* YKSF_* */
} yc_kw_sub_t;

/* Where a module's children belong, per the order of section 14 */
#define YC_GROUP_NONE	0
#define YC_GROUP_HEADER	1
#define YC_GROUP_LINKAGE 2
#define YC_GROUP_META	3
#define YC_GROUP_REVISION 4
#define YC_GROUP_BODY	5

typedef struct yc_kw_info_s {
    const char *yki_name;
    uint8_t yki_kw;		/* YC_KW_* */
    uint8_t yki_arg;		/* YC_AK_* */
    uint8_t yki_version;	/* YC_VERSION_* that introduced it */
    uint8_t yki_group;		/* YC_GROUP_*, for module children */
    const yc_kw_sub_t *yki_subs; /* Allowed substatements */
} yc_kw_info_t;

/* Find a keyword by name; return NULL if it is not a YANG keyword */
const yc_kw_info_t *
yc_kw_lookup (const char *name);

/* Return the table entry of a YC_KW_* value, or NULL */
const yc_kw_info_t *
yc_kw_info (unsigned kw);

/* Check an argument; return NULL if it is good, else the reason */
const char *
yc_arg_check (yc_arg_kind_t kind, const char *arg, int version);

/*
 * Classify every statement under root (setting ys_kw) and check the
 * keywords, their substatements and their arguments.  Problems go to
 * ydgp.  Return the number of errors found.
 */
#define YC_GF_IETF_ORDER (1<<0)	/* Out-of-order statements are errors */
#define YC_GF_STRICT_XPATH (1<<1) /* Reject SLAX syntax in XPath */

unsigned
yc_grammar_check (yc_db_t *dbp, yc_stmt_id_t root, unsigned flags,
                  yc_diag_t *ydgp);

/*
 * The module loader (yc_load.c).  A module set holds the modules
 * loaded from the named files plus everything they import and
 * include.  Each module is a yc_module_t in the db; the references
 * between them are kept in yc_modinfo_t, in the process.
 */
typedef struct yc_modset_s yc_modset_t;
typedef struct yc_modinfo_s yc_modinfo_t;

yc_modset_t *
yc_modset_open (yc_db_t *dbp, unsigned gflags);

void
yc_modset_close (yc_modset_t *msp);

/* Add a "-p" directory to the module search path */
void
yc_modset_add_path (yc_modset_t *msp, const char *dir);

/* Request that "name" or "name@revision" be implemented ("-i") */
void
yc_modset_add_implemented (yc_modset_t *msp, const char *name);

/*
 * Parse and check a named file; it is implemented.  Returns NULL if
 * the file could not be parsed at all.  Imports and includes are
 * followed by yc_modset_run().
 */
yc_modinfo_t *
yc_modset_load_file (yc_modset_t *msp, const char *path);

/* Load everything the named files need, then check the whole set */
void
yc_modset_run (yc_modset_t *msp);

/* Print the messages of every file, in load order; return error count */
unsigned
yc_modset_flush (yc_modset_t *msp, FILE *fp);

/* Print one description of each module, for --dump-modules */
void
yc_modset_dump (yc_modset_t *msp, FILE *fp);

/* Return true if "from" can see the definitions of "to" */
int
yc_modset_sees (yc_modset_t *msp, yc_modinfo_t *from, yc_modinfo_t *to);

yc_stmt_id_t
yc_modinfo_root (yc_modinfo_t *mip);

unsigned
yc_modinfo_errors (yc_modinfo_t *mip);

/*
 * Loader data (yc_load.c).  Shared with the definition resolver
 * (yc_defs.c).
 */
typedef struct yc_strlist_s {
    char **ysl_items;
    unsigned ysl_count;
    unsigned ysl_max;
} yc_strlist_t;

/* One import or include */
typedef struct yc_modref_s {
    yc_modinfo_t *ymr_mod;	/* The module found */
    yc_stmt_id_t ymr_stmt;	/* The import or include statement */
    int ymr_import;		/* Import, not include */
} yc_modref_t;

/* One entry of a file's prefix map */
typedef struct yc_prefix_s {
    char *yp_prefix;
    yc_modinfo_t *yp_mod;	/* Target; NULL for the file's own prefix */
    yc_stmt_id_t yp_stmt;
} yc_prefix_t;

struct yc_modinfo_s {
    yc_module_id_t ymi_id;	/* The db record */
    char *ymi_path;
    char *ymi_name;
    char *ymi_revision;		/* Newest revision, or NULL */
    char *ymi_namespace;	/* Modules only */
    char *ymi_prefix;		/* Own prefix (belongs-to prefix) */
    char *ymi_belongs_name;	/* Submodules: the module named */
    yc_modinfo_t *ymi_belongs;	/* Submodules: the module loaded */
    yc_stmt_id_t ymi_root;
    int ymi_version;
    yc_module_flags_t ymi_flags;
    yc_diag_t ymi_diag;
    yc_modref_t *ymi_refs;	/* Imports and includes, in order */
    unsigned ymi_ref_count;
    unsigned ymi_ref_max;
    yc_prefix_t *ymi_prefixes;
    unsigned ymi_prefix_count;
    unsigned ymi_prefix_max;
    int ymi_color;		/* Cycle search: 0 new, 1 on path, 2 done */
    int ymi_deps_done;
};

struct yc_modset_s {
    yc_db_t *yms_db;
    unsigned yms_gflags;
    yc_strlist_t yms_pdirs;	/* "-p" directories */
    yc_strlist_t yms_fdirs;	/* Directories of the named files */
    yc_strlist_t yms_implement;	/* "-i" requests */
    yc_modinfo_t **yms_mods;	/* All modules, in load order */
    unsigned yms_count;
    unsigned yms_max;
    unsigned yms_next;		/* First module whose deps are not read */
    yc_modinfo_t **yms_stack;	/* Cycle search path */
    unsigned yms_depth;
    yc_diag_t yms_diag;		/* Problems not tied to one file */
    yc_strlist_t yms_features;	/* "-F" feature selections */
    struct yc_defset_s *yms_defs; /* Definitions (yc_defs.c) */
    struct yc_typeset_s *yms_types; /* Types (yc_type.c) */
    struct yc_build_s *yms_build; /* Schema tree (yc_build.c) */
};


int
yc_array_grow (void **arrp, unsigned *maxp, unsigned count, size_t size);

void
yc_strlist_add (yc_strlist_t *slp, const char *str);

yc_stmt_id_t
yc_load_child (yc_db_t *dbp, yc_stmt_id_t id, yc_kw_t kw);

const char *
yc_load_child_arg (yc_db_t *dbp, yc_stmt_id_t id, yc_kw_t kw);

/* Report a problem at a statement of a module */
void
yc_load_diag (yc_modinfo_t *mip, yc_diag_level_t level, yc_db_t *dbp,
              yc_stmt_id_t id, const char *fmt, ...);

/* Return the module a prefix names, as seen from "mip" */
yc_modinfo_t *
yc_load_prefix_mod (yc_modinfo_t *mip, const char *pfx);

/*
 * YIN input and YANG/YIN output (yc_yin.c).  Writing a YIN extension
 * statement needs its definition, which the loader supplies through
 * the ops: the argument name (and whether it is an element) and the
 * namespace of a prefix.
 */
typedef struct yc_yin_ops_s {
    void *yyo_ctx;
    const char *(*yyo_ext_arg)(void *ctx, const char *keyword,
                               int *elementp);
    const char *(*yyo_prefix_ns)(void *ctx, const char *prefix);
} yc_yin_ops_t;

yc_stmt_id_t
yc_yin_parse_file (yc_db_t *dbp, const char *path, yc_diag_t *ydgp);

void
yc_yang_write (yc_db_t *dbp, yc_stmt_id_t root, FILE *fp);

void
yc_yin_write (yc_db_t *dbp, yc_stmt_id_t root, FILE *fp,
              const yc_yin_ops_t *opsp);

/* Fill in ops that resolve extensions and prefixes as "mip" sees them */
typedef struct yc_modset_ops_s {
    yc_modset_t *ymo_set;
    yc_modinfo_t *ymo_mod;
} yc_modset_ops_t;

void
yc_modset_yin_ops (yc_modset_t *msp, yc_modinfo_t *mip,
                   yc_modset_ops_t *ctxp, yc_yin_ops_t *opsp);

/* Print a statement tree, for --dump-stmts */
void
yc_stmt_dump (yc_db_t *dbp, yc_stmt_id_t root, FILE *fp);

#endif /* LIBSLAX_YC_INT_H */
