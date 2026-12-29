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
 * The compile side of the XPath of must and when (7950 7.5.3,
 * 7.21.5).  A small scanner checks and rewrites the names: prefixes
 * resolve through the file that holds the expression, and each name
 * is written as "module:name" in the canonical text.  libxo's parser
 * checks the syntax and says what part of the tree the expression
 * reads.  With --strict-xpath, SLAX forms of the operators are errors.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <ctype.h>

#include "slaxconfig.h"
#include "yc_int.h"
#include "yc_defs.h"
#include "yc_type.h"
#include "yc_build.h"
#include "yc_finish.h"

#include <libxo/xo.h>
#include <libxo/xo_buf.h>
#include <libxo/xo_filter.h>

/*
 * The functions that may be called: those of XPath 1.0 (7950 6.4.1),
 * then those of YANG.  libxo supplies all of the core functions but
 * id() and lang(), which are known here (todo.rst).
 */
#define YC_FN_CORE	0
#define YC_FN_YANG10	1
#define YC_FN_YANG11	2

typedef struct yc_xp_func_s {
    const char *yxf_name;
    int yxf_kind;
} yc_xp_func_t;

static const yc_xp_func_t yc_xp_funcs[] = {
    { "last", YC_FN_CORE }, { "position", YC_FN_CORE },
    { "count", YC_FN_CORE }, { "id", YC_FN_CORE },
    { "local-name", YC_FN_CORE }, { "namespace-uri", YC_FN_CORE },
    { "name", YC_FN_CORE }, { "string", YC_FN_CORE },
    { "concat", YC_FN_CORE }, { "starts-with", YC_FN_CORE },
    { "contains", YC_FN_CORE }, { "substring-before", YC_FN_CORE },
    { "substring-after", YC_FN_CORE }, { "substring", YC_FN_CORE },
    { "string-length", YC_FN_CORE }, { "normalize-space", YC_FN_CORE },
    { "translate", YC_FN_CORE }, { "boolean", YC_FN_CORE },
    { "not", YC_FN_CORE }, { "true", YC_FN_CORE }, { "false", YC_FN_CORE },
    { "lang", YC_FN_CORE }, { "number", YC_FN_CORE }, { "sum", YC_FN_CORE },
    { "floor", YC_FN_CORE }, { "ceiling", YC_FN_CORE },
    { "round", YC_FN_CORE },
    { "current", YC_FN_YANG10 }, { "deref", YC_FN_YANG10 },
    { "re-match", YC_FN_YANG11 }, { "derived-from", YC_FN_YANG11 },
    { "derived-from-or-self", YC_FN_YANG11 }, { "enum-value", YC_FN_YANG11 },
    { "bit-is-set", YC_FN_YANG11 },
    { NULL, 0 }
};

static const char *yc_xp_node_types[] = {
    "text", "comment", "node", "processing-instruction", NULL
};

#define YC_XP_DEPTH 32

/* The state of the scan of one expression */
typedef struct yc_xp_s {
    yc_finish_t *yx_fin;
    yc_modinfo_t *yx_file;	/* Prefixes resolve through this file */
    yc_stmt_id_t yx_stmt;
    yc_modinfo_t *yx_default;	/* Module of unprefixed names */
    int yx_version;		/* yang-version, 10 or 11 */
    int yx_strict;
    const char *yx_text;
    char *yx_out;		/* Canonical text */
    size_t yx_len;
    size_t yx_max;
    size_t *yx_ends;		/* End of each token in the text */
    unsigned yx_nends;
    unsigned yx_maxends;
    int yx_errors;
    struct {
        char name[40];		/* Function whose arguments these are */
        unsigned commas;
    } yx_stack[YC_XP_DEPTH];
    unsigned yx_depth;
} yc_xp_t;

/* Line and column (1-based) of an offset in the expression */
static void
yc_xp_where (const char *text, size_t off, unsigned *linep, unsigned *colp)
{
    unsigned line = 1, col = 1;
    size_t i;

    for (i = 0; i < off && text[i]; i++) {
        if (text[i] == '\n') {
            line += 1;
            col = 1;
        } else {
            col += 1;
        }
    }

    *linep = line;
    *colp = col;
}

/* Report a problem with the expression, "off" bytes into its text */
static void
yc_xp_error (yc_xp_t *xp, size_t off, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

static void
yc_xp_error (yc_xp_t *xp, size_t off, const char *fmt, ...)
{
    char msg[256], shown[96];
    unsigned line, col;
    va_list vap;

    va_start(vap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, vap);
    va_end(vap);

    yc_xp_where(xp->yx_text, off, &line, &col);
    snprintf(shown, sizeof(shown), "%.80s%s", xp->yx_text,
             strlen(xp->yx_text) > 80 ? "..." : "");

    yc_fin_error(xp->yx_fin, xp->yx_file, xp->yx_stmt,
                 "xpath '%s': %s (line %u, column %u)", shown, msg, line, col);
    xp->yx_errors += 1;
}

static void
yc_xp_add (yc_xp_t *xp, const char *str, size_t len)
{
    if (xp->yx_len + len + 1 > xp->yx_max) {
        size_t max = (xp->yx_len + len + 1) * 2;
        char *np = realloc(xp->yx_out, max);

        if (np == NULL)
            return;
        xp->yx_out = np;
        xp->yx_max = max;
    }

    memcpy(xp->yx_out + xp->yx_len, str, len);
    xp->yx_len += len;
    xp->yx_out[xp->yx_len] = '\0';
}

static void
yc_xp_end (yc_xp_t *xp, size_t off)
{
    if (xp->yx_nends == xp->yx_maxends) {
        unsigned max = xp->yx_maxends ? xp->yx_maxends * 2 : 32;
        size_t *np = realloc(xp->yx_ends, max * sizeof(*np));

        if (np == NULL)
            return;
        xp->yx_ends = np;
        xp->yx_maxends = max;
    }

    xp->yx_ends[xp->yx_nends++] = off;
}

static int
yc_xp_name_start (int ch)
{
    return isalpha(ch) || ch == '_' || (ch & 0x80);
}

static int
yc_xp_name_char (int ch)
{
    return isalnum(ch) || ch == '_' || ch == '-' || ch == '.' || (ch & 0x80);
}

/* The name of the module that a prefix names, or NULL if it is unknown */
static const char *
yc_xp_prefix_module (yc_xp_t *xp, size_t off, const char *pfx, size_t plen)
{
    char buf[128];
    yc_modinfo_t *mod;

    if (plen >= sizeof(buf)) {
        yc_xp_error(xp, off, "prefix is too long");
        return NULL;
    }
    memcpy(buf, pfx, plen);
    buf[plen] = '\0';

    mod = yc_load_prefix_mod(xp->yx_file, buf);
    if (mod == NULL) {
        yc_xp_error(xp, off, "unknown prefix '%s'", buf);
        return NULL;
    }

    return yc_defs_family(mod)->ymi_name;
}

static const yc_xp_func_t *
yc_xp_func_find (const char *name, size_t len)
{
    const yc_xp_func_t *fp;

    for (fp = yc_xp_funcs; fp->yxf_name; fp++)
        if (strlen(fp->yxf_name) == len
                && strncmp(fp->yxf_name, name, len) == 0)
            return fp;

    return NULL;
}

static int
yc_xp_is_node_type (const char *name, size_t len)
{
    const char **tp;

    for (tp = yc_xp_node_types; *tp; tp++)
        if (strlen(*tp) == len && strncmp(*tp, name, len) == 0)
            return 1;

    return 0;
}

static int
yc_xp_is_opname (const char *name, size_t len)
{
    return (len == 3 && (strncmp(name, "and", 3) == 0
                         || strncmp(name, "div", 3) == 0
                         || strncmp(name, "mod", 3) == 0))
        || (len == 2 && strncmp(name, "or", 2) == 0);
}

static void
yc_xp_slax (yc_xp_t *xp, size_t off, const char *what)
{
    if (xp->yx_strict)
        yc_xp_error(xp, off, "SLAX syntax '%s' is not XPath 1.0", what);
}

/*
 * A string literal.  The second argument of derived-from and
 * derived-from-or-self is an identity: its prefix is the module's.
 */
static const char *
yc_xp_literal (yc_xp_t *xp, const char *p)
{
    const char *text = xp->yx_text, *start = p, *end;
    char quote = *p;
    unsigned top = xp->yx_depth;

    end = strchr(p + 1, quote);
    if (end == NULL) {
        yc_xp_error(xp, start - text, "unterminated string");
        return p + strlen(p);
    }

    if (top > 0 && xp->yx_stack[top - 1].commas == 1
            && (strcmp(xp->yx_stack[top - 1].name, "derived-from") == 0
                || strcmp(xp->yx_stack[top - 1].name,
                          "derived-from-or-self") == 0)) {
        const char *q = end + 1, *colon;

        while (isspace((unsigned char) *q))
            q += 1;
        colon = memchr(start + 1, ':', end - (start + 1));

        if (*q == ')' && colon) {
            const char *mod = yc_xp_prefix_module(xp, start - text,
                                                  start + 1,
                                                  colon - (start + 1));
            if (mod) {
                yc_xp_add(xp, start, 1);
                yc_xp_add(xp, mod, strlen(mod));
                yc_xp_add(xp, colon, end - colon);
                yc_xp_add(xp, end, 1);
                return end + 1;
            }
        }
    }

    yc_xp_add(xp, start, end + 1 - start);
    return end + 1;
}

/*
 * A name, a prefixed name or a function, with "p" at its first
 * character.  Return the cursor past what was taken.
 */
static const char *
yc_xp_name (yc_xp_t *xp, const char *p, int after_at, int prev_operand)
{
    const char *text = xp->yx_text, *start = p, *local, *q;
    size_t plen = 0, nlen;
    const char *mod = NULL;
    int has_prefix = 0, is_call;

    while (yc_xp_name_char((unsigned char) *p))
        p += 1;
    nlen = p - start;

    /* An operator, or the SLAX concatenation operator */
    if (prev_operand) {
        if (yc_xp_is_opname(start, nlen)) {
            yc_xp_add(xp, start, nlen);
            return p;
        }
        if (nlen == 1 && *start == '_') {
            yc_xp_slax(xp, start - text, "_");
            yc_xp_add(xp, start, nlen);
            return p;
        }
    }

    /* An axis name */
    if (p[0] == ':' && p[1] == ':') {
        yc_xp_add(xp, start, nlen);
        return p;
    }

    local = start;
    if (p[0] == ':' && (yc_xp_name_start((unsigned char) p[1]) || p[1] == '*')) {
        plen = nlen;
        has_prefix = 1;
        p += 1;
        local = p;
        if (*p == '*') {
            p += 1;
        } else {
            while (yc_xp_name_char((unsigned char) *p))
                p += 1;
        }
        nlen = p - local;
    }

    for (q = p; isspace((unsigned char) *q); q++)
        continue;
    is_call = (*q == '(');

    if (is_call && !has_prefix && yc_xp_is_node_type(local, nlen)) {
        yc_xp_add(xp, local, nlen);
        return p;
    }

    if (has_prefix) {
        mod = yc_xp_prefix_module(xp, start - text, start, plen);
        if (mod == NULL) {
            yc_xp_add(xp, start, p - start);
            return p;
        }
    }

    if (is_call) {
        const yc_xp_func_t *func = NULL;

        if (!has_prefix) {
            func = yc_xp_func_find(local, nlen);
            if (func == NULL)
                yc_xp_error(xp, start - text, "unknown function '%.*s'",
                            (int) nlen, local);
            else if (func->yxf_kind == YC_FN_YANG11 && xp->yx_version < 11)
                yc_xp_error(xp, start - text,
                            "function '%s' needs yang-version 1.1",
                            func->yxf_name);
        }

        if (has_prefix) {
            yc_xp_add(xp, mod, strlen(mod));
            yc_xp_add(xp, ":", 1);
        }
        yc_xp_add(xp, local, nlen);

        /* The "(" is taken by the caller; leave the name for its stack */
        snprintf(xp->yx_stack[xp->yx_depth < YC_XP_DEPTH
                              ? xp->yx_depth : YC_XP_DEPTH - 1].name,
                 sizeof(xp->yx_stack[0].name), "%.*s",
                 has_prefix ? 0 : (int) nlen, local);
        return p;
    }

    /* A name test: unprefixed names are the module's, except attributes */
    if (has_prefix) {
        yc_xp_add(xp, mod, strlen(mod));
        yc_xp_add(xp, ":", 1);
    } else if (!after_at && xp->yx_default) {
        yc_xp_add(xp, xp->yx_default->ymi_name,
                  strlen(xp->yx_default->ymi_name));
        yc_xp_add(xp, ":", 1);
    }
    yc_xp_add(xp, local, nlen);
    return p;
}

/* Scan the expression, building the canonical text */
static void
yc_xp_scan (yc_xp_t *xp)
{
    const char *text = xp->yx_text, *p = text;
    int prev_operand = 0, after_at = 0;
    int call_pending = 0;

    while (*p) {
        int ch = (unsigned char) *p;
        int next_operand = 0, next_at = 0;
        const char *start = p;

        if (isspace(ch)) {
            yc_xp_add(xp, p, 1);
            p += 1;
            continue;
        }

        if (ch == '\'' || ch == '"') {
            p = yc_xp_literal(xp, p);
            next_operand = 1;
        } else if (isdigit(ch) || (ch == '.' && isdigit((unsigned char) p[1]))) {
            while (isdigit((unsigned char) *p))
                p += 1;
            if (*p == '.')
                p += 1;
            while (isdigit((unsigned char) *p))
                p += 1;
            yc_xp_add(xp, start, p - start);
            next_operand = 1;
        } else if (ch == '.') {
            if (p[1] == '.' && p[2] == '.') {
                yc_xp_slax(xp, start - text, "...");
                p += 3;
            } else if (p[1] == '.') {
                p += 2;
                next_operand = 1;
            } else {
                p += 1;
                next_operand = 1;
            }
            yc_xp_add(xp, start, p - start);
        } else if (ch == '$') {
            p += 1;
            while (yc_xp_name_char((unsigned char) *p) || *p == ':')
                p += 1;
            yc_xp_slax(xp, start - text, "$variable");
            yc_xp_add(xp, start, p - start);
            next_operand = 1;
        } else if (yc_xp_name_start(ch)) {
            unsigned depth = xp->yx_depth;

            xp->yx_stack[depth < YC_XP_DEPTH ? depth : YC_XP_DEPTH - 1]
                .name[0] = '\0';
            p = yc_xp_name(xp, p, after_at, prev_operand);
            call_pending = 0;
            for (const char *q = p; ; q++) {
                if (isspace((unsigned char) *q))
                    continue;
                call_pending = (*q == '(');
                break;
            }
            next_operand = !call_pending && (p[0] != ':' || p[1] != ':')
                && !(p > start && !prev_operand
                     && yc_xp_is_opname(start, p - start)
                     && prev_operand);
            if (p[0] == ':' && p[1] == ':')
                next_operand = 0;
            else if (prev_operand && yc_xp_is_opname(start, p - start))
                next_operand = 0;
            else if (prev_operand && p - start == 1 && *start == '_')
                next_operand = 0;
        } else {
            switch (ch) {
            case '(': {
                const char *fn = "";

                if (call_pending && xp->yx_depth < YC_XP_DEPTH)
                    fn = xp->yx_stack[xp->yx_depth].name;
                if (xp->yx_depth < YC_XP_DEPTH) {
                    snprintf(xp->yx_stack[xp->yx_depth].name,
                             sizeof(xp->yx_stack[0].name), "%s",
                             call_pending ? fn : "");
                    xp->yx_stack[xp->yx_depth].commas = 0;
                }
                xp->yx_depth += 1;
                call_pending = 0;
                p += 1;
                yc_xp_add(xp, start, 1);
                break;
            }
            case ')':
                if (xp->yx_depth > 0)
                    xp->yx_depth -= 1;
                p += 1;
                yc_xp_add(xp, start, 1);
                next_operand = 1;
                break;
            case ']':
                p += 1;
                yc_xp_add(xp, start, 1);
                next_operand = 1;
                break;
            case ',':
                if (xp->yx_depth > 0 && xp->yx_depth <= YC_XP_DEPTH)
                    xp->yx_stack[xp->yx_depth - 1].commas += 1;
                p += 1;
                yc_xp_add(xp, start, 1);
                break;
            case '*':
                p += 1;
                yc_xp_add(xp, start, 1);
                next_operand = !prev_operand;
                break;
            case '@':
                p += 1;
                yc_xp_add(xp, start, 1);
                next_at = 1;
                break;
            case '/':
                p += (p[1] == '/') ? 2 : 1;
                yc_xp_add(xp, start, p - start);
                break;
            case '!':
                if (p[1] == '=') {
                    p += 2;
                } else {
                    yc_xp_slax(xp, start - text, "!");
                    p += 1;
                }
                yc_xp_add(xp, start, p - start);
                break;
            case '=':
                if (p[1] == '=') {
                    yc_xp_slax(xp, start - text, "==");
                    p += 2;
                } else {
                    p += 1;
                }
                yc_xp_add(xp, start, p - start);
                break;
            case '&':
                if (p[1] == '&') {
                    yc_xp_slax(xp, start - text, "&&");
                    p += 2;
                    yc_xp_add(xp, start, 2);
                } else {
                    yc_xp_error(xp, start - text, "unexpected '&'");
                    p += 1;
                    yc_xp_add(xp, start, 1);
                }
                break;
            case '|':
                if (p[1] == '|') {
                    yc_xp_slax(xp, start - text, "||");
                    p += 2;
                } else {
                    p += 1;
                }
                yc_xp_add(xp, start, p - start);
                break;
            case '<':
            case '>':
                p += (p[1] == '=') ? 2 : 1;
                yc_xp_add(xp, start, p - start);
                break;
            case '[':
            case '+':
            case '-':
                p += 1;
                yc_xp_add(xp, start, 1);
                break;
            case ':':
                p += 1;
                yc_xp_add(xp, start, 1);
                break;
            default:
                yc_xp_error(xp, start - text, "unexpected character '%c'", ch);
                p += 1;
                yc_xp_add(xp, start, 1);
                break;
            }
        }

        yc_xp_end(xp, p - text);
        prev_operand = next_operand;
        after_at = next_at;
    }
}

/*
 * libxo's parser: syntax and reach.  Its messages come to a buffer.
 */
typedef struct yc_xp_catch_s {
    char ycc_msg[320];
} yc_xp_catch_t;

static void
yc_xp_warn (void *data, const char *fmt, va_list vap)
{
    yc_xp_catch_t *ccp = data;

    if (ccp->ycc_msg[0] == '\0')
        vsnprintf(ccp->ycc_msg, sizeof(ccp->ycc_msg), fmt, vap);
}

static xo_filter_t *
yc_xp_filter_open (yc_xp_catch_t *ccp)
{
    static const int none[] = { 0 };
    xo_filter_t *xfp = xo_filter_create_standalone();

    if (xfp) {
        xo_filter_set_unsupported_features(xfp, none);
        xo_filter_set_warn_func(xfp, yc_xp_warn, ccp);
    }

    return xfp;
}

/* Cut libxo's message down to what was wrong ("; expected ..." is long) */
static void
yc_xp_trim (char *msg)
{
    static const char prefix[] = "filter expression error: ";
    char *semi;

    if (strncmp(msg, prefix, sizeof(prefix) - 1) == 0)
        memmove(msg, msg + sizeof(prefix) - 1, strlen(msg) - sizeof(prefix) + 2);
    semi = strstr(msg, "; expected");
    if (semi)
        *semi = '\0';
}

/*
 * The parse failed.  Find the first token that breaks it: a prefix of
 * the text that fails for any reason but its end is where it went wrong.
 */
static size_t
yc_xp_locate (yc_xp_t *xp, size_t *offp)
{
    unsigned i;
    size_t len = strlen(xp->yx_text);

    for (i = 0; i < xp->yx_nends; i++) {
        yc_xp_catch_t cc;
        xo_filter_t *xfp;
        char *copy;
        ssize_t root;

        if (xp->yx_ends[i] >= len)
            break;

        cc.ycc_msg[0] = '\0';
        xfp = yc_xp_filter_open(&cc);
        copy = strndup(xp->yx_text, xp->yx_ends[i]);
        if (xfp == NULL || copy == NULL) {
            free(copy);
            if (xfp)
                xo_filter_destroy_standalone(xfp);
            break;
        }

        root = xo_filter_parse_expr(NULL, xfp, copy);
        xo_filter_destroy_standalone(xfp);
        free(copy);

        if (root < 0 && strstr(cc.ycc_msg, "end of expression") == NULL) {
            *offp = i > 0 ? xp->yx_ends[i - 1] : 0;
            return 1;
        }
    }

    *offp = len;
    return 0;
}

static xo_eval_reach_t
yc_xp_parse (yc_xp_t *xp, int *failp)
{
    yc_xp_catch_t cc;
    xo_filter_t *xfp;
    ssize_t root;
    xo_eval_reach_t reach = 0;

    *failp = 0;
    cc.ycc_msg[0] = '\0';
    xfp = yc_xp_filter_open(&cc);
    if (xfp == NULL) {
        *failp = 1;
        return 0;
    }

    root = xo_filter_parse_expr(NULL, xfp, xp->yx_text);
    if (root < 0) {
        size_t off;

        (void) yc_xp_locate(xp, &off);
        yc_xp_trim(cc.ycc_msg);
        yc_xp_error(xp, off, "%s", cc.ycc_msg[0] ? cc.ycc_msg
                    : "syntax error");
        *failp = 1;
    } else {
        reach = xo_eval_reach(xo_filter_xparse_data(NULL, xfp), root, 1,
                              NULL, NULL, NULL);
    }

    xo_filter_destroy_standalone(xfp);
    return reach;
}

/* Compile one must or when */
static void
yc_xp_compile (yc_finish_t *fin, yc_snode_t *snp, yc_sexpr_t *ep, int is_when)
{
    yc_db_t *dbp = fin->yf_db;
    const char *text = yc_stmt_arg(dbp, yc_stmt_addr(dbp, ep->yse_stmt));
    yc_modinfo_t *fam = yc_defs_family(ep->yse_file);
    yc_xp_t xp;
    int fail = 0;

    if (is_when && ep->yse_ctx != YC_WC_SELF)
        ep->yse_ctx_node = snp->ysn_dparent;
    else
        ep->yse_ctx_node = snp;

    if (text == NULL) {
        ep->yse_bad = 1;
        return;
    }

    memset(&xp, 0, sizeof(xp));
    xp.yx_fin = fin;
    xp.yx_file = ep->yse_file;
    xp.yx_stmt = ep->yse_stmt;
    xp.yx_default = snp->ysn_module ? snp->ysn_module : fam;
    xp.yx_version = fam ? fam->ymi_version : 11;
    xp.yx_strict = (fin->yf_msp->yms_gflags & YC_GF_STRICT_XPATH) != 0;
    xp.yx_text = text;

    yc_xp_scan(&xp);
    if (xp.yx_errors == 0)
        ep->yse_reach = yc_xp_parse(&xp, &fail);
    else
        fail = 1;

    ep->yse_bad = fail ? 1 : 0;
    free(ep->yse_canon);
    ep->yse_canon = xp.yx_out;
    free(xp.yx_ends);
}

static void
yc_fin_xpath_node (yc_finish_t *fp, yc_snode_t *snp)
{
    unsigned i;

    for (i = 0; i < snp->ysn_must_count; i++)
        yc_xp_compile(fp, snp, &snp->ysn_musts[i], 0);
    for (i = 0; i < snp->ysn_when_count; i++)
        yc_xp_compile(fp, snp, &snp->ysn_whens[i], 1);
}

void
yc_fin_stage_xpath (yc_finish_t *fp)
{
    yc_fin_run_all(fp, yc_fin_xpath_node);
}

/*
 * The dump: each expression as written and as compiled
 */
static void
yc_xp_path (FILE *fp, const yc_snode_t *snp)
{
    if (snp->ysn_parent && snp->ysn_parent->ysn_kind < YC_SN_ROOT_DATA)
        yc_xp_path(fp, snp->ysn_parent);
    if (snp->ysn_kind < YC_SN_ROOT_DATA)
        fprintf(fp, "/%s", snp->ysn_name);
}

static const char *
yc_xp_reach_name (uint8_t reach, char *buf, size_t size)
{
    static const struct {
        uint8_t bit;
        const char *name;
    } names[] = {
        { XO_REACH_SUBTREE, "subtree" }, { XO_REACH_SPINE, "spine" },
        { XO_REACH_OTHER, "other" }, { XO_REACH_MISC, "misc" },
    };
    size_t i, len = 0;

    buf[0] = '\0';
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (reach & names[i].bit)
            len += snprintf(buf + len, size - len, "%s%s",
                            len ? "," : "", names[i].name);
    if (len == 0)
        snprintf(buf, size, "self");

    return buf;
}

static void
yc_xp_dump_one (yc_finish_t *fin, FILE *fp, const yc_snode_t *snp,
                const yc_sexpr_t *ep, int is_when)
{
    static const char *ctx_names[] = {
        "self", "data-parent", "uses-parent", "augment-target"
    };
    yc_db_t *dbp = fin->yf_db;
    const char *text = yc_stmt_arg(dbp, yc_stmt_addr(dbp, ep->yse_stmt));
    char buf[64];

    fprintf(fp, "%s ", is_when ? "when" : "must");
    yc_xp_path(fp, snp);
    fprintf(fp, "\n    text:    %s\n    canon:   %s\n",
            text ? text : "", ep->yse_canon ? ep->yse_canon : "");

    if (ep->yse_ctx_node) {
        fprintf(fp, "    context: %s ", yc_sn_name(ep->yse_ctx_node->ysn_kind));
        yc_xp_path(fp, ep->yse_ctx_node);
    } else {
        fprintf(fp, "    context: root");
    }
    if (is_when)
        fprintf(fp, " (%s)", ctx_names[ep->yse_ctx]);
    fprintf(fp, "\n");

    if (ep->yse_bad)
        fprintf(fp, "    reach:   (not compiled)\n");
    else
        fprintf(fp, "    reach:   %s\n",
                yc_xp_reach_name(ep->yse_reach, buf, sizeof(buf)));
}

static void
yc_xp_dump_walk (yc_finish_t *fin, FILE *fp, const yc_snode_t *snp)
{
    const yc_snode_t *kid;
    unsigned i;

    for (kid = snp->ysn_child; kid; kid = kid->ysn_next) {
        if (kid->ysn_flags & YSNF_DISABLED)
            continue;
        for (i = 0; i < kid->ysn_must_count; i++)
            yc_xp_dump_one(fin, fp, kid, &kid->ysn_musts[i], 0);
        for (i = 0; i < kid->ysn_when_count; i++)
            yc_xp_dump_one(fin, fp, kid, &kid->ysn_whens[i], 1);
        yc_xp_dump_walk(fin, fp, kid);
    }
}

void
yc_finish_dump_xpath (yc_modset_t *msp, FILE *fp)
{
    yc_finish_t fin;
    unsigned i;

    memset(&fin, 0, sizeof(fin));
    fin.yf_msp = msp;
    fin.yf_db = msp->yms_db;
    for (i = 0; i < YC_FIN_ROOTS; i++) {
        yc_snode_t *root = yc_build_root(msp, YC_SN_ROOT_DATA + i);

        if (root)
            yc_xp_dump_walk(&fin, fp, root);
    }
}
