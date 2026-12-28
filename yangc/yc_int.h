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

/*
 * The statement tree.  The grammar check classifies each statement
 * into ys_kw; until then it is YC_KW_NONE.
 */
#define YC_KW_NONE	0	/* Not yet classified */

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
};

#define YC_SHIFT	12	/* Bit shift for fixed table paging */
#define YC_MAX_ATOMS	(1<<26)	/* Max entries in a table */

#include "gen/yc_stmt_funcs_gen.h"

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
typedef enum yc_diag_level_e {
    YC_DIAG_ERROR,
    YC_DIAG_WARNING,
} yc_diag_level_t;

typedef struct yc_diag_item_s {
    yc_diag_level_t ydi_level;
    unsigned ydi_line;		/* 0 if not tied to a place */
    unsigned ydi_col;
    unsigned ydi_seq;		/* Report order, for a stable sort */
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
yc_diag_flush (yc_diag_t *ydgp, FILE *fp);

void
yc_diag_clean (yc_diag_t *ydgp);

/*
 * The lexer.  A token is a string (quoted or not), a punctuation
 * character, or the end of the input.  Problems that depend on the
 * module's yang-version are noted as issues and reported by
 * yc_lex_apply_version().
 */
typedef enum yc_tok_type_e {
    YCT_EOF,
    YCT_LBRACE,
    YCT_RBRACE,
    YCT_SEMI,
    YCT_PLUS,
    YCT_STRING,
} yc_tok_type_t;

typedef uint32_t yc_lex_tflags_t;
#define YLTF_QUOTED	(1<<0)	/* String was quoted */

typedef enum yc_issue_kind_e {
    YLI_BAD_ESCAPE,		/* Backslash not followed by n t " \ */
    YLI_QUOTE_IN_WORD,		/* Quote character in an unquoted string */
} yc_issue_kind_t;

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

/* Print a statement tree, for --dump-stmts */
void
yc_stmt_dump (yc_db_t *dbp, yc_stmt_id_t root, FILE *fp);

#endif /* LIBSLAX_YC_INT_H */
