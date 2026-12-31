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
 * The YANG statement parser.  Every statement is
 *
 *     keyword [argument] ( ";" | "{" statement* "}" )
 *
 * and is stored as a yc_stmt_t in the schema db.  Whether a keyword
 * is known, and what it may contain, is checked later.
 */

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "slaxconfig.h"
#include "yc_int.h"

#define YC_PARSE_MAX_DEPTH 200	/* Deepest statement nesting accepted */

typedef struct yc_parse_s {
    yc_db_t *yp_db;
    yc_lex_t yp_lex;
    yc_diag_t *yp_diag;
    uint16_t yp_file;		/* Source file index for locations */
    char *yp_arg;		/* Argument being built */
    size_t yp_arg_len;
    size_t yp_arg_max;
    int yp_eof_reported;	/* Already said a '}' is missing */
} yc_parse_t;

static void
yc_parse_error (yc_parse_t *ypp, const char *fmt, ...)
{
    yc_lex_t *ylp = &ypp->yp_lex;
    char *msg = NULL;
    va_list vap;

    /* The lexer already said why the input ended */
    if (ylp->yl_type == YCT_EOF && ylp->yl_truncated)
        return;

    va_start(vap, fmt);
    if (vasprintf(&msg, fmt, vap) < 0)
        msg = NULL;
    va_end(vap);
    if (msg == NULL)
        return;

    yc_diag_add(ypp->yp_diag, YC_DIAG_ERROR, ylp->yl_tok_line,
                ylp->yl_tok_col, "%s", msg);
    free(msg);
}

/* Describe the current token, for error messages */
static const char *
yc_parse_token_name (yc_parse_t *ypp)
{
    switch (ypp->yp_lex.yl_type) {
    case YCT_EOF:
        return "end of file";
    case YCT_LBRACE:
        return "'{'";
    case YCT_RBRACE:
        return "'}'";
    case YCT_SEMI:
        return "';'";
    case YCT_PLUS:
        return "'+'";
    case YCT_STRING:
        return "a string";
    }

    return "a token";
}

/*
 * Skip the rest of a damaged statement.  Stop after its ";", after
 * its braced body, or before the "}" that ends the block holding it,
 * so the statements that follow are still parsed.
 */
static void
yc_parse_skip (yc_parse_t *ypp)
{
    yc_lex_t *ylp = &ypp->yp_lex;
    unsigned depth = 0;

    for (;;) {
        switch (ylp->yl_type) {
        case YCT_EOF:
            return;

        case YCT_SEMI:
            yc_lex_next(ylp);
            if (depth == 0)
                return;
            break;

        case YCT_LBRACE:
            depth += 1;
            yc_lex_next(ylp);
            break;

        case YCT_RBRACE:
            if (depth == 0)
                return;
            depth -= 1;
            yc_lex_next(ylp);
            if (depth == 0)
                return;
            break;

        default:
            yc_lex_next(ylp);
            break;
        }
    }
}

/*
 * Return TRUE if text is an identifier: an ASCII letter or
 * underscore, then letters, digits, underscore, hyphen and dot.
 */
static int
yc_parse_is_identifier (const char *cp, size_t len)
{
    size_t i;

    if (len == 0 || !((cp[0] >= 'a' && cp[0] <= 'z')
                      || (cp[0] >= 'A' && cp[0] <= 'Z') || cp[0] == '_'))
        return FALSE;

    for (i = 1; i < len; i++) {
        if (!((cp[i] >= 'a' && cp[i] <= 'z') || (cp[i] >= 'A' && cp[i] <= 'Z')
              || (cp[i] >= '0' && cp[i] <= '9') || cp[i] == '_'
              || cp[i] == '-' || cp[i] == '.'))
            return FALSE;
    }

    return TRUE;
}

/*
 * Return TRUE if text is a statement keyword: an identifier, or an
 * identifier, a colon and an identifier.  Set *extp for the latter.
 */
static int
yc_parse_is_keyword (const char *text, int *extp)
{
    const char *colon = strchr(text, ':');

    *extp = colon != NULL;
    if (colon == NULL)
        return yc_parse_is_identifier(text, strlen(text));

    return yc_parse_is_identifier(text, colon - text)
        && yc_parse_is_identifier(colon + 1, strlen(colon + 1));
}

static void
yc_parse_arg_append (yc_parse_t *ypp, const char *text, size_t len)
{
    if (ypp->yp_arg_len + len + 1 > ypp->yp_arg_max) {
        size_t max = (ypp->yp_arg_len + len + 1) * 2;
        char *arg = realloc(ypp->yp_arg, max);
        if (arg == NULL) {
            ypp->yp_lex.yl_failed = TRUE;
            return;
        }
        ypp->yp_arg = arg;
        ypp->yp_arg_max = max;
    }

    memcpy(ypp->yp_arg + ypp->yp_arg_len, text, len);
    ypp->yp_arg_len += len;
    ypp->yp_arg[ypp->yp_arg_len] = '\0';
}

/*
 * Read a statement's argument: one string, or quoted strings joined
 * by "+".  The current token is the first string.  Return -1 after
 * reporting an error.
 */
static int
yc_parse_arg (yc_parse_t *ypp)
{
    yc_lex_t *ylp = &ypp->yp_lex;
    int quoted = (ylp->yl_flags & YLTF_QUOTED) ? TRUE : FALSE;

    ypp->yp_arg_len = 0;
    yc_parse_arg_append(ypp, ylp->yl_text, ylp->yl_text_len);
    yc_lex_next(ylp);

    while (ylp->yl_type == YCT_PLUS) {
        if (!quoted) {
            yc_parse_error(ypp, "'+' can only join quoted strings");
            return -1;
        }

        yc_lex_next(ylp);
        if (ylp->yl_type != YCT_STRING || !(ylp->yl_flags & YLTF_QUOTED)) {
            yc_parse_error(ypp, "expected a quoted string after '+', "
                           "not %s", yc_parse_token_name(ypp));
            return -1;
        }

        yc_parse_arg_append(ypp, ylp->yl_text, ylp->yl_text_len);
        yc_lex_next(ylp);
    }

    return 0;
}

/* Set the flags of a statement */
static void
yc_parse_stmt_flag (yc_parse_t *ypp, yc_stmt_id_t id, yc_stmt_flags_t flags)
{
    yc_stmt_addr(ypp->yp_db, id)->ys_flags |= flags;
}

static yc_stmt_id_t
yc_parse_stmt (yc_parse_t *ypp, yc_stmt_id_t parent, unsigned depth);

/*
 * Parse the statements of a braced body, up to and including the
 * closing "}".  The "{" has been consumed.
 */
static void
yc_parse_block (yc_parse_t *ypp, yc_stmt_id_t parent, unsigned depth)
{
    yc_lex_t *ylp = &ypp->yp_lex;
    yc_db_t *dbp = ypp->yp_db;
    yc_stmt_id_t last = yc_stmt_id_null_atom();

    for (;;) {
        if (ylp->yl_type == YCT_RBRACE) {
            yc_lex_next(ylp);
            return;
        }

        if (ylp->yl_type == YCT_EOF) {
            if (!ypp->yp_eof_reported && !ylp->yl_failed) {
                yc_stmt_t *ysp = yc_stmt_addr(dbp, parent);

                yc_parse_error(ypp, "missing '}' for '%s' on line %u",
                               yc_stmt_keyword(dbp, ysp), ysp->ys_loc.nsl_line);
                ypp->yp_eof_reported = TRUE;
            }
            return;
        }

        yc_stmt_id_t child = yc_parse_stmt(ypp, parent, depth + 1);
        if (yc_stmt_id_is_null(child))
            continue;

        if (yc_stmt_id_is_null(last))
            yc_stmt_addr(dbp, parent)->ys_child = child;
        else
            yc_stmt_addr(dbp, last)->ys_next = child;
        last = child;
    }
}

/*
 * Parse one statement; the current token is its keyword.  Return
 * the new statement, or null if it was too damaged to keep.  Its
 * sibling links are the caller's job.
 */
static yc_stmt_id_t
yc_parse_stmt (yc_parse_t *ypp, yc_stmt_id_t parent, unsigned depth)
{
    yc_lex_t *ylp = &ypp->yp_lex;
    yc_db_t *dbp = ypp->yp_db;
    int ext;

    if (ylp->yl_type != YCT_STRING || (ylp->yl_flags & YLTF_QUOTED)) {
        yc_parse_error(ypp, "expected a statement keyword, not %s",
                       yc_parse_token_name(ypp));
        yc_parse_skip(ypp);
        return yc_stmt_id_null_atom();
    }

    if (!yc_parse_is_keyword(ylp->yl_text, &ext)) {
        yc_parse_error(ypp, "'%s' is not a valid statement keyword",
                       ylp->yl_text);
        yc_parse_skip(ypp);
        return yc_stmt_id_null_atom();
    }

    if (depth > YC_PARSE_MAX_DEPTH) {
        yc_parse_error(ypp, "statements nested too deeply");
        yc_parse_skip(ypp);
        return yc_stmt_id_null_atom();
    }

    yc_stmt_id_t id;
    yc_stmt_t *ysp = yc_stmt_alloc(dbp, &id);
    nus_name_id_t keyword = nus_namepool_atom(dbp->yd_work, ylp->yl_text,
                                              TRUE);
    if (ysp == NULL || nus_name_id_is_null(keyword)) {
        yc_parse_error(ypp, "out of memory");
        ylp->yl_failed = TRUE;
        return yc_stmt_id_null_atom();
    }

    ysp->ys_kw = YC_KW_NONE;
    ysp->ys_flags = ext ? YSF_EXT : 0;
    ysp->ys_spare = 0;
    ysp->ys_keyword = keyword;
    ysp->ys_arg = pa_arb_null_atom();
    ysp->ys_parent = parent;
    ysp->ys_child = yc_stmt_id_null_atom();
    ysp->ys_next = yc_stmt_id_null_atom();
    ysp->ys_loc.nsl_file = ypp->yp_file;
    ysp->ys_loc.nsl_line = ylp->yl_tok_line;
    ysp->ys_loc.nsl_col = ylp->yl_tok_col;

    yc_lex_next(ylp);

    if (ylp->yl_type == YCT_STRING) {
        int rc = yc_parse_arg(ypp);

        pa_arb_atom_t arg = pa_arb_alloc_string(dbp->yd_work->nw_textpool,
                                                ypp->yp_arg);
        if (pa_arb_is_null(arg)) {
            ylp->yl_failed = TRUE;
            return id;
        }
        yc_stmt_addr(dbp, id)->ys_arg = arg;

        if (rc < 0) {
            yc_parse_stmt_flag(ypp, id, YSF_ERROR);
            yc_parse_skip(ypp);
            return id;
        }
    }

    switch (ylp->yl_type) {
    case YCT_SEMI:
        yc_lex_next(ylp);
        break;

    case YCT_LBRACE:
        yc_lex_next(ylp);
        yc_parse_block(ypp, id, depth);
        break;

    default:
        yc_parse_error(ypp, "expected ';' or '{' after '%s', not %s",
                       yc_stmt_keyword(dbp, yc_stmt_addr(dbp, id)),
                       yc_parse_token_name(ypp));
        yc_parse_stmt_flag(ypp, id, YSF_ERROR);
        yc_parse_skip(ypp);
        break;
    }

    return id;
}

/* Return the YANG version a module states, defaulting to 1.0 */
int
yc_stmt_version (yc_db_t *dbp, yc_stmt_id_t root)
{
    yc_stmt_id_t id = yc_stmt_addr(dbp, root)->ys_child;

    for (; !yc_stmt_id_is_null(id); id = yc_stmt_addr(dbp, id)->ys_next) {
        yc_stmt_t *ysp = yc_stmt_addr(dbp, id);
        const char *arg = yc_stmt_arg(dbp, ysp);

        if (strcmp(yc_stmt_keyword(dbp, ysp), "yang-version") != 0)
            continue;

        if (arg && strcmp(arg, "1.1") == 0)
            return YC_VERSION_1_1;
        break;
    }

    return YC_VERSION_1_0;
}

/*
 * Parse the text of one YANG file.  The file holds one module or
 * submodule statement, which is the root of the returned tree.
 */
yc_stmt_id_t
yc_parse_buffer (yc_db_t *dbp, const char *path, const char *buf,
                 size_t len, yc_diag_t *ydgp)
{
    yc_parse_t yp;
    yc_lex_t *ylp = &yp.yp_lex;
    yc_stmt_id_t root = yc_stmt_id_null_atom();

    memset(&yp, 0, sizeof(yp));
    yp.yp_db = dbp;
    yp.yp_diag = ydgp;
    yc_lex_init(ylp, buf, len, ydgp);

    nus_srcfile_id_t file = nus_srcfile_find(dbp->yd_work, path, TRUE);
    yp.yp_file = nus_srcfile_index(file);

    if (yc_lex_check_chars(ylp) > 0)
        goto done;

    yc_lex_next(ylp);
    if (ylp->yl_type == YCT_EOF && !ylp->yl_failed && ydgp->ydg_errors == 0) {
        yc_diag_add(ydgp, YC_DIAG_ERROR, 1, 1,
                    "no module or submodule statement");
        goto done;
    }

    while (ylp->yl_type != YCT_EOF) {
        if (ylp->yl_type == YCT_RBRACE) {
            yc_parse_error(&yp, "unexpected '}'");
            yc_lex_next(ylp);
            continue;
        }

        if (!yc_stmt_id_is_null(root)) {
            yc_parse_error(&yp, "unexpected text after the end of the "
                           "module");
            break;
        }

        root = yc_parse_stmt(&yp, yc_stmt_id_null_atom(), 0);
    }

    if (!yc_stmt_id_is_null(root))
        yc_lex_apply_version(ylp, yc_stmt_version(dbp, root));

 done:
    free(yp.yp_arg);
    yc_lex_clean(ylp);
    return root;
}

/* Read and parse a YANG file */
yc_stmt_id_t
yc_parse_file (yc_db_t *dbp, const char *path, yc_diag_t *ydgp)
{
    yc_stmt_id_t root = yc_stmt_id_null_atom();
    struct stat sb;
    char *buf = NULL;
    size_t len = 0;
    size_t plen = strlen(path);
    FILE *fp;

    if (plen > 4 && strcmp(path + plen - 4, ".yin") == 0)
        return yc_yin_parse_file(dbp, path, ydgp);

    fp = fopen(path, "r");

    if (fp == NULL || fstat(fileno(fp), &sb) < 0) {
        yc_diag_add(ydgp, YC_DIAG_ERROR, 0, 0, "cannot read file");
        goto done;
    }

    buf = malloc(sb.st_size + 1);
    if (buf == NULL) {
        yc_diag_add(ydgp, YC_DIAG_ERROR, 0, 0, "out of memory");
        goto done;
    }

    len = fread(buf, 1, sb.st_size, fp);
    root = yc_parse_buffer(dbp, path, buf, len, ydgp);

 done:
    free(buf);
    if (fp)
        fclose(fp);
    return root;
}

/* Print a string in double quotes, with the escapes YANG uses */
static void
yc_dump_string (FILE *fp, const char *cp)
{
    fputc('"', fp);
    for (; *cp; cp++) {
        switch (*cp) {
        case '"':
            fputs("\\\"", fp);
            break;

        case '\\':
            fputs("\\\\", fp);
            break;

        case '\n':
            fputs("\\n", fp);
            break;

        case '\t':
            fputs("\\t", fp);
            break;

        default:
            if ((unsigned char) *cp < 0x20)
                fprintf(fp, "\\x%02x", (unsigned char) *cp);
            else
                fputc(*cp, fp);
            break;
        }
    }
    fputc('"', fp);
}

static void
yc_stmt_dump_level (yc_db_t *dbp, yc_stmt_id_t id, FILE *fp, int level)
{
    for (; !yc_stmt_id_is_null(id); id = yc_stmt_addr(dbp, id)->ys_next) {
        yc_stmt_t *ysp = yc_stmt_addr(dbp, id);
        const char *arg = yc_stmt_arg(dbp, ysp);

        fprintf(fp, "%*s%s", level * 2, "", yc_stmt_keyword(dbp, ysp));
        if (arg) {
            fputc(' ', fp);
            yc_dump_string(fp, arg);
        }
        fprintf(fp, " %u:%u\n", ysp->ys_loc.nsl_line, ysp->ys_loc.nsl_col);

        yc_stmt_dump_level(dbp, ysp->ys_child, fp, level + 1);
    }
}

/*
 * Print a statement tree, one statement per line: keyword, quoted
 * argument and line:column, indented by depth.
 */
void
yc_stmt_dump (yc_db_t *dbp, yc_stmt_id_t root, FILE *fp)
{
    yc_stmt_dump_level(dbp, root, fp, 0);
}
