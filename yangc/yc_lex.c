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
 * The YANG lexer (RFC 7950 sections 6.1 and 14).  It turns a buffer
 * into tokens, doing the string processing of section 6.1.3 for
 * double-quoted strings.  Columns count characters, with tab stops
 * every eight columns.
 *
 * The yang-version is not known until the parser reads that
 * statement, so escapes and quotes are lexed leniently and the
 * questionable ones are kept as issues, to be judged once the
 * version is known.
 */

#include <stdlib.h>
#include <string.h>

#include "slaxconfig.h"
#include "yc_int.h"

#define YC_TAB_WIDTH	8	/* Tab stops, and a tab in indentation */
#define YC_CHAR_ERRORS_MAX 20	/* Stop reporting bad characters here */

void
yc_lex_init (yc_lex_t *ylp, const char *buf, size_t len, yc_diag_t *ydgp)
{
    memset(ylp, 0, sizeof(*ylp));
    ylp->yl_buf = buf;
    ylp->yl_len = len;
    ylp->yl_line = 1;
    ylp->yl_col = 1;
    ylp->yl_diag = ydgp;
    ylp->yl_type = YCT_EOF;

    /* A byte order mark is not part of the module */
    if (len >= 3 && memcmp(buf, "\xef\xbb\xbf", 3) == 0)
        ylp->yl_off = 3;
}

void
yc_lex_clean (yc_lex_t *ylp)
{
    free(ylp->yl_issues);
    free(ylp->yl_text);
    ylp->yl_issues = NULL;
    ylp->yl_text = NULL;
}

/* Return the byte 'ahead' bytes from the current one, or -1 at the end */
static int
yc_lex_peek (yc_lex_t *ylp, size_t ahead)
{
    if (ylp->yl_off + ahead >= ylp->yl_len)
        return -1;
    return (unsigned char) ylp->yl_buf[ylp->yl_off + ahead];
}

/* Move a line and column past one byte */
static void
yc_lex_advance_pos (unsigned *linep, unsigned *colp, int ch)
{
    if (ch == '\n') {
        *linep += 1;
        *colp = 1;
    } else if (ch == '\t') {
        *colp = ((*colp - 1) / YC_TAB_WIDTH + 1) * YC_TAB_WIDTH + 1;
    } else if ((ch & 0xc0) != 0x80 && ch != '\r') {
        *colp += 1;             /* Not a continuation byte */
    }
}

/* Consume one byte */
static void
yc_lex_step (yc_lex_t *ylp)
{
    int ch = yc_lex_peek(ylp, 0);
    if (ch < 0)
        return;

    yc_lex_advance_pos(&ylp->yl_line, &ylp->yl_col, ch);
    ylp->yl_off += 1;
}

static void
yc_lex_add_char (yc_lex_t *ylp, int ch)
{
    if (ylp->yl_text_len + 1 >= ylp->yl_text_max) {
        size_t max = ylp->yl_text_max ? ylp->yl_text_max * 2 : 128;
        char *text = realloc(ylp->yl_text, max);
        if (text == NULL) {
            ylp->yl_failed = TRUE;
            return;
        }
        ylp->yl_text = text;
        ylp->yl_text_max = max;
    }

    ylp->yl_text[ylp->yl_text_len++] = ch;
    ylp->yl_text[ylp->yl_text_len] = '\0';
}

static void
yc_lex_add_issue (yc_lex_t *ylp, yc_issue_kind_t kind, unsigned line,
                  unsigned col, int ch)
{
    if (ylp->yl_issue_count == ylp->yl_issue_max) {
        unsigned max = ylp->yl_issue_max ? ylp->yl_issue_max * 2 : 8;
        yc_lex_issue_t *issues = realloc(ylp->yl_issues,
                                         max * sizeof(*issues));
        if (issues == NULL) {
            ylp->yl_failed = TRUE;
            return;
        }
        ylp->yl_issues = issues;
        ylp->yl_issue_max = max;
    }

    yc_lex_issue_t *ylip = &ylp->yl_issues[ylp->yl_issue_count++];
    ylip->yli_kind = kind;
    ylip->yli_line = line;
    ylip->yli_col = col;
    ylip->yli_ch = ch;
}

/*
 * Decode the UTF-8 sequence at 'cp'.  Return its length and set
 * *cpp to the code point, or return 0 if it is malformed.
 */
static int
yc_lex_utf8_decode (const unsigned char *cp, size_t avail, uint32_t *cpp)
{
    uint32_t code;
    int len, i;

    if (cp[0] < 0x80) {
        *cpp = cp[0];
        return 1;
    } else if (cp[0] >= 0xc2 && cp[0] <= 0xdf) {
        len = 2;
        code = cp[0] & 0x1f;
    } else if (cp[0] >= 0xe0 && cp[0] <= 0xef) {
        len = 3;
        code = cp[0] & 0x0f;
    } else if (cp[0] >= 0xf0 && cp[0] <= 0xf4) {
        len = 4;
        code = cp[0] & 0x07;
    } else
        return 0;

    if (avail < (size_t) len)
        return 0;

    for (i = 1; i < len; i++) {
        if ((cp[i] & 0xc0) != 0x80)
            return 0;
        code = (code << 6) | (cp[i] & 0x3f);
    }

    /* Overlong forms, surrogates and values past the last plane */
    if ((len == 3 && code < 0x800) || (len == 4 && code < 0x10000)
            || (code >= 0xd800 && code <= 0xdfff) || code > 0x10ffff)
        return 0;

    *cpp = code;
    return len;
}

/*
 * Check the whole input against the yang-char rule: UTF-8 only, no
 * NUL or other control characters (but tab, newline and carriage
 * return), and no code point whose low sixteen bits are FFFE or
 * FFFF.  Return the number of problems reported.
 */
unsigned
yc_lex_check_chars (yc_lex_t *ylp)
{
    const unsigned char *buf = (const unsigned char *) ylp->yl_buf;
    unsigned line = 1, col = 1;
    unsigned errors = 0;
    size_t off = ylp->yl_off;

    while (off < ylp->yl_len) {
        uint32_t code = 0;
        int len = yc_lex_utf8_decode(&buf[off], ylp->yl_len - off, &code);

        if (len == 0) {
            yc_diag_add(ylp->yl_diag, YC_DIAG_ERROR, line, col,
                        "invalid UTF-8 byte 0x%02x", buf[off]);
            errors += 1;

            /* Report a truncated sequence once, not once per byte */
            len = 1;
            if (buf[off] >= 0xc2) {
                while (len < 4 && off + len < ylp->yl_len
                       && (buf[off + len] & 0xc0) == 0x80)
                    len += 1;
            }
        } else if ((code < 0x20 && code != '\t' && code != '\n'
                    && code != '\r') || (code & 0xfffe) == 0xfffe) {
            yc_diag_add(ylp->yl_diag, YC_DIAG_ERROR, line, col,
                        "character U+%04X is not allowed in YANG", code);
            errors += 1;
        }

        if (errors >= YC_CHAR_ERRORS_MAX) {
            yc_diag_add(ylp->yl_diag, YC_DIAG_ERROR, line, col,
                        "too many invalid characters; giving up");
            break;
        }

        yc_lex_advance_pos(&line, &col, buf[off]);
        off += len;
    }

    return errors;
}

/*
 * Skip whitespace and comments.  Return -1 if a block comment is not
 * terminated.
 */
static int
yc_lex_skip_space (yc_lex_t *ylp)
{
    for (;;) {
        int ch = yc_lex_peek(ylp, 0);

        if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
            yc_lex_step(ylp);

        } else if (ch == '/' && yc_lex_peek(ylp, 1) == '/') {
            while (yc_lex_peek(ylp, 0) >= 0 && yc_lex_peek(ylp, 0) != '\n')
                yc_lex_step(ylp);

        } else if (ch == '/' && yc_lex_peek(ylp, 1) == '*') {
            unsigned line = ylp->yl_line, col = ylp->yl_col;

            yc_lex_step(ylp);
            yc_lex_step(ylp);
            while (yc_lex_peek(ylp, 0) != '*' || yc_lex_peek(ylp, 1) != '/') {
                if (yc_lex_peek(ylp, 0) < 0) {
                    yc_diag_add(ylp->yl_diag, YC_DIAG_ERROR, line, col,
                                "unterminated comment");
                    ylp->yl_truncated = TRUE;
                    return -1;
                }
                yc_lex_step(ylp);
            }
            yc_lex_step(ylp);
            yc_lex_step(ylp);

        } else
            return 0;
    }
}

/* Scan a single-quoted string; its text is kept as it is */
static int
yc_lex_squote (yc_lex_t *ylp)
{
    unsigned line = ylp->yl_line, col = ylp->yl_col;

    yc_lex_step(ylp);           /* The opening quote */

    for (;;) {
        int ch = yc_lex_peek(ylp, 0);

        if (ch < 0) {
            yc_diag_add(ylp->yl_diag, YC_DIAG_ERROR, line, col,
                        "unterminated single-quoted string");
            ylp->yl_truncated = TRUE;
            return -1;
        }

        yc_lex_step(ylp);
        if (ch == '\'')
            return 0;
        yc_lex_add_char(ylp, ch);
    }
}

/*
 * Remove the indentation of a continuation line: leading space and
 * tab characters up to and including the column of the opening
 * quote.  A tab counts as eight spaces here.  Part of a tab that
 * extends past the quote column stays as spaces.
 */
static void
yc_lex_strip_indent (yc_lex_t *ylp, unsigned quote_col)
{
    unsigned wcol = 1;          /* Column of the next whitespace */

    while (wcol <= quote_col) {
        int ch = yc_lex_peek(ylp, 0);

        if (ch == ' ') {
            yc_lex_step(ylp);
            wcol += 1;
        } else if (ch == '\t') {
            unsigned last = wcol + YC_TAB_WIDTH - 1;

            yc_lex_step(ylp);
            for (; last > quote_col; last -= 1)
                yc_lex_add_char(ylp, ' ');
            wcol += YC_TAB_WIDTH;
        } else
            break;
    }
}

/*
 * Scan a double-quoted string: strip trailing whitespace before each
 * newline and the indentation after it, then process the escapes.
 * Whitespace made by an escape is never stripped.  An unknown escape
 * is kept as written and noted as an issue.
 */
static int
yc_lex_dquote (yc_lex_t *ylp)
{
    unsigned line = ylp->yl_line, col = ylp->yl_col;
    size_t protect = 0;         /* Text before this came from escapes */

    yc_lex_step(ylp);           /* The opening quote */

    for (;;) {
        int ch = yc_lex_peek(ylp, 0);

        if (ch < 0) {
            yc_diag_add(ylp->yl_diag, YC_DIAG_ERROR, line, col,
                        "unterminated double-quoted string");
            ylp->yl_truncated = TRUE;
            return -1;
        }

        if (ch == '"') {
            yc_lex_step(ylp);
            return 0;
        }

        if (ch == '\\') {
            unsigned eline = ylp->yl_line, ecol = ylp->yl_col;
            int next = yc_lex_peek(ylp, 1);
            int out = -1;

            switch (next) {
            case 'n':
                out = '\n';
                break;

            case 't':
                out = '\t';
                break;

            case '"':
                out = '"';
                break;

            case '\\':
                out = '\\';
                break;
            }

            if (out >= 0) {
                yc_lex_step(ylp);
                yc_lex_step(ylp);
                yc_lex_add_char(ylp, out);
            } else {
                yc_lex_add_issue(ylp, YLI_BAD_ESCAPE, eline, ecol, next);
                yc_lex_step(ylp);
                yc_lex_add_char(ylp, '\\');
            }
            protect = ylp->yl_text_len;

        } else if (ch == '\r' && yc_lex_peek(ylp, 1) == '\n') {
            yc_lex_step(ylp);

        } else if (ch == '\n') {
            while (ylp->yl_text_len > protect
                    && (ylp->yl_text[ylp->yl_text_len - 1] == ' '
                        || ylp->yl_text[ylp->yl_text_len - 1] == '\t'))
                ylp->yl_text_len -= 1;

            yc_lex_step(ylp);
            yc_lex_add_char(ylp, '\n');
            protect = ylp->yl_text_len;
            yc_lex_strip_indent(ylp, col);

        } else {
            yc_lex_step(ylp);
            yc_lex_add_char(ylp, ch);
        }
    }
}

/* Return TRUE if ch ends an unquoted string */
static int
yc_lex_is_word_end (yc_lex_t *ylp, size_t ahead)
{
    int ch = yc_lex_peek(ylp, ahead);

    if (ch < 0 || ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r'
            || ch == ';' || ch == '{' || ch == '}')
        return TRUE;

    /* The start of a comment */
    return ch == '/' && (yc_lex_peek(ylp, ahead + 1) == '/'
                         || yc_lex_peek(ylp, ahead + 1) == '*');
}

/*
 * Scan an unquoted string.  A quote character inside one is not
 * allowed in YANG 1.1; note it for the version check.
 */
static void
yc_lex_word (yc_lex_t *ylp)
{
    int noted = FALSE;

    while (!yc_lex_is_word_end(ylp, 0)) {
        int ch = yc_lex_peek(ylp, 0);

        if ((ch == '"' || ch == '\'') && !noted) {
            yc_lex_add_issue(ylp, YLI_QUOTE_IN_WORD, ylp->yl_line,
                             ylp->yl_col, ch);
            noted = TRUE;
        }

        yc_lex_step(ylp);
        yc_lex_add_char(ylp, ch);
    }
}

/*
 * Read the next token.  The text of a string is in yl_text.  A
 * string that is not terminated ends the input.
 */
yc_tok_type_t
yc_lex_next (yc_lex_t *ylp)
{
    ylp->yl_text_len = 0;
    if (ylp->yl_text)
        ylp->yl_text[0] = '\0';
    ylp->yl_flags = 0;

    if (yc_lex_skip_space(ylp) < 0 || ylp->yl_failed) {
        ylp->yl_tok_line = ylp->yl_line;
        ylp->yl_tok_col = ylp->yl_col;
        return ylp->yl_type = YCT_EOF;
    }

    ylp->yl_tok_line = ylp->yl_line;
    ylp->yl_tok_col = ylp->yl_col;

    int ch = yc_lex_peek(ylp, 0);
    switch (ch) {
    case -1:
        return ylp->yl_type = YCT_EOF;

    case '{':
        yc_lex_step(ylp);
        return ylp->yl_type = YCT_LBRACE;

    case '}':
        yc_lex_step(ylp);
        return ylp->yl_type = YCT_RBRACE;

    case ';':
        yc_lex_step(ylp);
        return ylp->yl_type = YCT_SEMI;

    case '\'':
        ylp->yl_flags |= YLTF_QUOTED;
        if (yc_lex_squote(ylp) < 0)
            return ylp->yl_type = YCT_EOF;
        break;

    case '"':
        ylp->yl_flags |= YLTF_QUOTED;
        if (yc_lex_dquote(ylp) < 0)
            return ylp->yl_type = YCT_EOF;
        break;

    case '+':
        /* A "+" by itself joins strings; otherwise it is a word */
        if (yc_lex_is_word_end(ylp, 1) || yc_lex_peek(ylp, 1) == '"'
                || yc_lex_peek(ylp, 1) == '\'') {
            yc_lex_step(ylp);
            return ylp->yl_type = YCT_PLUS;
        }
        yc_lex_word(ylp);
        break;

    default:
        yc_lex_word(ylp);
        break;
    }

    /* Make sure an empty string still has text */
    yc_lex_add_char(ylp, '\0');
    ylp->yl_text_len -= 1;

    if (ylp->yl_failed)
        return ylp->yl_type = YCT_EOF;

    return ylp->yl_type = YCT_STRING;
}

/*
 * Report the problems that depend on the module's yang-version.
 * YANG 1.1 does not allow unknown escapes or quotes inside unquoted
 * strings; YANG 1.0 gets a warning for the escapes and accepts the
 * quotes.
 */
void
yc_lex_apply_version (yc_lex_t *ylp, int version)
{
    unsigned i;

    for (i = 0; i < ylp->yl_issue_count; i++) {
        yc_lex_issue_t *ylip = &ylp->yl_issues[i];

        switch (ylip->yli_kind) {
        case YLI_BAD_ESCAPE:;
            yc_diag_level_t level = version == YC_VERSION_1_0
                ? YC_DIAG_WARNING : YC_DIAG_ERROR;

            if (ylip->yli_ch < 0)
                yc_diag_add_id(ylp->yl_diag, level, YC_MSG_BAD_ESCAPE, ylip->yli_line,
                            ylip->yli_col, "backslash at end of input");
            else if (ylip->yli_ch == '\n' || ylip->yli_ch == '\r')
                yc_diag_add_id(ylp->yl_diag, level, YC_MSG_BAD_ESCAPE, ylip->yli_line,
                            ylip->yli_col, "backslash before a line break "
                            "is not a valid escape%s",
                            version == YC_VERSION_1_0 ? "; kept" : "");
            else
                yc_diag_add_id(ylp->yl_diag, level, YC_MSG_BAD_ESCAPE, ylip->yli_line,
                            ylip->yli_col, "unknown escape '\\%c'%s",
                            ylip->yli_ch,
                            version == YC_VERSION_1_0 ? "; kept" : "");
            break;

        case YLI_QUOTE_IN_WORD:
            if (version != YC_VERSION_1_0)
                yc_diag_add(ylp->yl_diag, YC_DIAG_ERROR, ylip->yli_line,
                            ylip->yli_col, "quote character (%c) is not "
                            "allowed in an unquoted string", ylip->yli_ch);
            break;
        }
    }
}
