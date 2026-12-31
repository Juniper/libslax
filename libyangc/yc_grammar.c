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
 * The grammar check.  It classifies each statement (ys_kw), then
 * checks it against the keyword table: the keyword is known and
 * allowed here, the substatements have the right cardinality, the
 * argument has the right form, and 1.1 features are not used in 1.0
 * modules.  Cross-references are not resolved here.
 */

#include <stdlib.h>
#include <string.h>

#include "slaxconfig.h"
#include "yc_int.h"

#define YC_IS_ALPHA(_c) \
    (((_c) >= 'a' && (_c) <= 'z') || ((_c) >= 'A' && (_c) <= 'Z'))
#define YC_IS_DIGIT(_c) ((_c) >= '0' && (_c) <= '9')
#define YC_IS_SPACE(_c) \
    ((_c) == ' ' || (_c) == '\t' || (_c) == '\n' || (_c) == '\r')

/* Skip white space */
static const char *
yc_arg_skip_space (const char *cp)
{
    while (YC_IS_SPACE(*cp))
        cp += 1;
    return cp;
}

/* Return the length of the identifier at cp, or 0 if there is none */
static size_t
yc_arg_scan_ident (const char *cp)
{
    const char *sp = cp;

    if (!(YC_IS_ALPHA(*cp) || *cp == '_'))
        return 0;

    for (cp += 1; YC_IS_ALPHA(*cp) || YC_IS_DIGIT(*cp) || *cp == '_'
             || *cp == '-' || *cp == '.'; cp++)
        continue;

    return cp - sp;
}

/* Return the length of "[prefix:]identifier" at cp, or 0 */
static size_t
yc_arg_scan_nodeid (const char *cp)
{
    size_t len = yc_arg_scan_ident(cp);

    if (len == 0 || cp[len] != ':')
        return len;

    size_t len2 = yc_arg_scan_ident(cp + len + 1);
    return len2 ? len + 1 + len2 : 0;
}

static const char *
yc_arg_ident (const char *arg, int version UNUSED)
{
    size_t len = yc_arg_scan_ident(arg);

    if (len == 0 || arg[len] != '\0')
        return "expected an identifier";

    if ((arg[0] == 'x' || arg[0] == 'X') && (arg[1] == 'm' || arg[1] == 'M')
            && (arg[2] == 'l' || arg[2] == 'L'))
        return "identifiers must not start with \"xml\"";

    return NULL;
}

static const char *
yc_arg_idref (const char *arg, int version UNUSED)
{
    size_t len = yc_arg_scan_nodeid(arg);

    if (len == 0 || arg[len] != '\0')
        return "expected an identifier, optionally prefixed";
    return NULL;
}

static const char *
yc_arg_uri (const char *arg, int version UNUSED)
{
    const char *cp = arg;

    if (!YC_IS_ALPHA(*cp))
        return "expected a URI with a scheme";

    for (cp += 1; YC_IS_ALPHA(*cp) || YC_IS_DIGIT(*cp) || *cp == '+'
             || *cp == '-' || *cp == '.'; cp++)
        continue;
    if (*cp != ':')
        return "expected a URI with a scheme";

    for (cp += 1; *cp; cp++)
        if ((unsigned char) *cp <= ' ' || *cp == '"' || *cp == '<'
                || *cp == '>' || *cp == '\\' || *cp == '^' || *cp == '`'
                || *cp == '{' || *cp == '|' || *cp == '}')
            return "invalid character in URI";

    return NULL;
}

static const char *
yc_arg_date (const char *arg, int version UNUSED)
{
    static const int days[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31,
                                30, 31 };
    int i;

    if (strlen(arg) != 10)
        return "expected a date as YYYY-MM-DD";

    for (i = 0; i < 10; i++) {
        if (i == 4 || i == 7) {
            if (arg[i] != '-')
                return "expected a date as YYYY-MM-DD";
        } else if (!YC_IS_DIGIT(arg[i]))
            return "expected a date as YYYY-MM-DD";
    }

    int year = atoi(arg);
    int month = atoi(arg + 5);
    int day = atoi(arg + 8);
    if (month < 1 || month > 12)
        return "month is out of range";

    int max = days[month - 1];
    if (month == 2 && (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0)))
        max = 29;
    if (day < 1 || day > max)
        return "day is out of range";

    return NULL;
}

static const char *
yc_arg_version (const char *arg, int version UNUSED)
{
    if (strcmp(arg, "1") == 0 || strcmp(arg, "1.1") == 0)
        return NULL;
    return "expected 1 or 1.1";
}

static const char *
yc_arg_bool (const char *arg, int version UNUSED)
{
    if (strcmp(arg, "true") == 0 || strcmp(arg, "false") == 0)
        return NULL;
    return "expected true or false";
}

static const char *
yc_arg_status (const char *arg, int version UNUSED)
{
    if (strcmp(arg, "current") == 0 || strcmp(arg, "deprecated") == 0
            || strcmp(arg, "obsolete") == 0)
        return NULL;
    return "expected current, deprecated or obsolete";
}

static const char *
yc_arg_ordered_by (const char *arg, int version UNUSED)
{
    if (strcmp(arg, "user") == 0 || strcmp(arg, "system") == 0)
        return NULL;
    return "expected user or system";
}

static const char *
yc_arg_deviate (const char *arg, int version UNUSED)
{
    if (strcmp(arg, "not-supported") == 0 || strcmp(arg, "add") == 0
            || strcmp(arg, "replace") == 0 || strcmp(arg, "delete") == 0)
        return NULL;
    return "expected not-supported, add, replace or delete";
}

static const char *
yc_arg_modifier (const char *arg, int version UNUSED)
{
    if (strcmp(arg, "invert-match") == 0)
        return NULL;
    return "expected invert-match";
}

/*
 * Check a decimal integer: no sign unless allow_neg, no leading
 * zeros, and no more than max digits' worth of value.  The value is
 * checked against lo and hi.
 */
static const char *
yc_arg_int_range (const char *arg, int allow_neg, long long lo,
                  long long hi)
{
    const char *cp = arg;
    int neg = FALSE;

    if (*cp == '-' && allow_neg) {
        neg = TRUE;
        cp += 1;
    }

    if (!YC_IS_DIGIT(*cp))
        return "expected an integer";
    if (*cp == '0' && cp[1] != '\0')
        return "expected an integer without leading zeros";

    long long val = 0;
    for (; YC_IS_DIGIT(*cp); cp++) {
        val = val * 10 + (*cp - '0');
        if (val > 100000000000LL)
            return "value is out of range";
    }
    if (*cp != '\0')
        return "expected an integer";

    if (neg)
        val = -val;
    if (val < lo || val > hi)
        return "value is out of range";

    return NULL;
}

static const char *
yc_arg_min_value (const char *arg, int version UNUSED)
{
    return yc_arg_int_range(arg, FALSE, 0, 4294967295LL);
}

static const char *
yc_arg_max_value (const char *arg, int version UNUSED)
{
    if (strcmp(arg, "unbounded") == 0)
        return NULL;
    return yc_arg_int_range(arg, FALSE, 1, 4294967295LL);
}

static const char *
yc_arg_position (const char *arg, int version UNUSED)
{
    return yc_arg_int_range(arg, FALSE, 0, 4294967295LL);
}

static const char *
yc_arg_integer (const char *arg, int version UNUSED)
{
    return yc_arg_int_range(arg, TRUE, -2147483648LL, 2147483647LL);
}

static const char *
yc_arg_fraction (const char *arg, int version UNUSED)
{
    return yc_arg_int_range(arg, FALSE, 1, 18);
}

static const char *
yc_arg_enum_name (const char *arg, int version UNUSED)
{
    size_t len = strlen(arg);

    if (len == 0)
        return "an enum name must not be empty";
    if (YC_IS_SPACE(arg[0]) || YC_IS_SPACE(arg[len - 1]))
        return "an enum name must not start or end with white space";
    return NULL;
}

/*
 * Scan one range or length boundary: min, max, or a number.  Decimals
 * are accepted for ranges and not for lengths.  Return the end of
 * the boundary, or NULL.
 */
static const char *
yc_arg_boundary (const char *cp, int is_length)
{
    if (strncmp(cp, "min", 3) == 0 || strncmp(cp, "max", 3) == 0)
        return cp + 3;

    if (*cp == '-' && !is_length)
        cp += 1;
    if (!YC_IS_DIGIT(*cp))
        return NULL;

    if (*cp == '0' && YC_IS_DIGIT(cp[1]))
        return NULL;                /* Leading zero */

    while (YC_IS_DIGIT(*cp))
        cp += 1;

    if (*cp == '.' && YC_IS_DIGIT(cp[1])) {
        if (is_length)
            return NULL;
        cp += 1;
        while (YC_IS_DIGIT(*cp))
            cp += 1;
    }

    return cp;
}

static const char *
yc_arg_range_parts (const char *arg, int is_length)
{
    const char *cp = yc_arg_skip_space(arg);

    for (;;) {
        cp = yc_arg_boundary(cp, is_length);
        if (cp == NULL)
            return is_length ? "expected a length boundary"
                : "expected a range boundary";

        cp = yc_arg_skip_space(cp);
        if (cp[0] == '.' && cp[1] == '.') {
            cp = yc_arg_skip_space(cp + 2);
            cp = yc_arg_boundary(cp, is_length);
            if (cp == NULL)
                return "expected a boundary after \"..\"";
            cp = yc_arg_skip_space(cp);
        }

        if (*cp == '\0')
            return NULL;
        if (*cp != '|')
            return "expected \"|\", \"..\" or the end of the argument";
        cp = yc_arg_skip_space(cp + 1);
    }
}

static const char *
yc_arg_range (const char *arg, int version UNUSED)
{
    return yc_arg_range_parts(arg, FALSE);
}

static const char *
yc_arg_length (const char *arg, int version UNUSED)
{
    return yc_arg_range_parts(arg, TRUE);
}

/* key-arg: node identifiers separated by white space */
static const char *
yc_arg_key (const char *arg, int version UNUSED)
{
    const char *cp = yc_arg_skip_space(arg);

    if (*cp == '\0')
        return "expected at least one key leaf name";

    while (*cp) {
        size_t len = yc_arg_scan_nodeid(cp);
        if (len == 0)
            return "expected a (prefixed) identifier";
        cp = cp + len;
        if (*cp && !YC_IS_SPACE(*cp))
            return "expected white space between key names";
        cp = yc_arg_skip_space(cp);
    }

    return NULL;
}

/* Check "a/b/c": node identifiers separated by "/", no leading "/" */
static const char *
yc_arg_scan_descendant (const char *cp, const char **endp)
{
    for (;;) {
        size_t len = yc_arg_scan_nodeid(cp);
        if (len == 0)
            return "expected a (prefixed) identifier";
        cp += len;

        if (*cp != '/')
            break;
        cp += 1;
    }

    *endp = cp;
    return NULL;
}

static const char *
yc_arg_desc_nodeid (const char *arg, int version UNUSED)
{
    const char *endp;
    const char *why = yc_arg_scan_descendant(arg, &endp);

    if (why)
        return why;
    if (*endp != '\0')
        return "unexpected character in schema node identifier";
    return NULL;
}

static const char *
yc_arg_abs_nodeid (const char *arg, int version UNUSED)
{
    const char *endp;

    if (*arg != '/')
        return "expected an absolute schema node identifier";

    const char *why = yc_arg_scan_descendant(arg + 1, &endp);
    if (why)
        return why;
    if (*endp != '\0')
        return "unexpected character in schema node identifier";
    return NULL;
}

/* unique-arg: descendant schema node identifiers, white-space separated */
static const char *
yc_arg_unique (const char *arg, int version UNUSED)
{
    const char *cp = yc_arg_skip_space(arg);

    if (*cp == '\0')
        return "expected at least one descendant schema node identifier";

    while (*cp) {
        const char *endp;
        const char *why = yc_arg_scan_descendant(cp, &endp);

        if (why)
            return why;
        if (*endp && !YC_IS_SPACE(*endp))
            return "unexpected character in schema node identifier";
        cp = yc_arg_skip_space(endp);
    }

    return NULL;
}

/*
 * The if-feature expression of 1.1:
 *
 *     expr   = term [ "or" expr ]
 *     term   = factor [ "and" term ]
 *     factor = "not" factor | "(" expr ")" | identifier-ref
 *
 * The operators must be surrounded by white space.
 */
typedef struct yc_iff_s {
    const char *yi_cp;		/* Current position */
    const char *yi_why;		/* Reason for failure */
    unsigned yi_depth;
} yc_iff_t;

static int
yc_iff_expr (yc_iff_t *yip);

/* Return TRUE if the word at cp is the operator, followed by space */
static int
yc_iff_is_op (const char *cp, const char *op)
{
    size_t len = strlen(op);

    return strncmp(cp, op, len) == 0 && YC_IS_SPACE(cp[len]);
}

static int
yc_iff_factor (yc_iff_t *yip)
{
    const char *cp = yc_arg_skip_space(yip->yi_cp);

    if (yip->yi_depth > 100) {
        yip->yi_why = "expression is nested too deeply";
        return -1;
    }

    if (yc_iff_is_op(cp, "not")) {
        yip->yi_cp = cp + 3;
        yip->yi_depth += 1;
        int rc = yc_iff_factor(yip);
        yip->yi_depth -= 1;
        return rc;
    }

    if (*cp == '(') {
        yip->yi_cp = cp + 1;
        yip->yi_depth += 1;
        int rc = yc_iff_expr(yip);
        yip->yi_depth -= 1;
        if (rc < 0)
            return rc;

        cp = yc_arg_skip_space(yip->yi_cp);
        if (*cp != ')') {
            yip->yi_why = "expected \")\"";
            return -1;
        }
        yip->yi_cp = cp + 1;
        return 0;
    }

    size_t len = yc_arg_scan_nodeid(cp);
    if (len == 0) {
        yip->yi_why = "expected a feature name, \"not\" or \"(\"";
        return -1;
    }

    yip->yi_cp = cp + len;
    return 0;
}

static int
yc_iff_term (yc_iff_t *yip)
{
    if (yc_iff_factor(yip) < 0)
        return -1;

    for (;;) {
        const char *cp = yip->yi_cp;

        if (!YC_IS_SPACE(*cp) && *cp != ')')
            return 0;
        cp = yc_arg_skip_space(cp);
        if (!yc_iff_is_op(cp, "and"))
            return 0;

        yip->yi_cp = cp + 3;
        if (yc_iff_factor(yip) < 0)
            return -1;
    }
}

static int
yc_iff_expr (yc_iff_t *yip)
{
    if (yc_iff_term(yip) < 0)
        return -1;

    for (;;) {
        const char *cp = yip->yi_cp;

        if (!YC_IS_SPACE(*cp) && *cp != ')')
            return 0;
        cp = yc_arg_skip_space(cp);
        if (!yc_iff_is_op(cp, "or"))
            return 0;

        yip->yi_cp = cp + 2;
        if (yc_iff_term(yip) < 0)
            return -1;
    }
}

static const char *
yc_arg_if_feature (const char *arg, int version)
{
    if (version < YC_VERSION_1_1) {
        size_t len = yc_arg_scan_nodeid(arg);

        if (len == 0 || arg[len] != '\0')
            return "expected a feature name (expressions need yang-version "
                "1.1)";
        return NULL;
    }

    yc_iff_t yi = { arg, NULL, 0 };

    if (yc_iff_expr(&yi) < 0)
        return yi.yi_why;

    if (*yc_arg_skip_space(yi.yi_cp) != '\0')
        return "unexpected text in if-feature expression";
    return NULL;
}

/*
 * Check a leafref path.  Predicates have the form
 *
 *     [ node-id = current() / ../ ... / node-id / ... ]
 */
static const char *
yc_path_skip_char (const char **cpp, char ch, const char *why)
{
    const char *cp = yc_arg_skip_space(*cpp);

    if (*cp != ch)
        return why;
    *cpp = yc_arg_skip_space(cp + 1);
    return NULL;
}

static const char *
yc_path_predicate (const char **cpp)
{
    const char *cp = yc_arg_skip_space(*cpp + 1);
    const char *why;
    size_t len = yc_arg_scan_nodeid(cp);

    if (len == 0)
        return "expected a node identifier in the predicate";

    cp += len;
    why = yc_path_skip_char(&cp, '=', "expected \"=\" in the predicate");
    if (why)
        return why;

    if (strncmp(cp, "current", 7) != 0)
        return "expected current() in the predicate";
    cp += 7;

    why = yc_path_skip_char(&cp, '(', "expected \"(\" after current");
    if (why)
        return why;
    why = yc_path_skip_char(&cp, ')', "expected \")\" after current(");
    if (why)
        return why;
    why = yc_path_skip_char(&cp, '/', "expected \"/\" after current()");
    if (why)
        return why;

    unsigned ups = 0;
    while (cp[0] == '.' && cp[1] == '.') {
        cp += 2;
        why = yc_path_skip_char(&cp, '/', "expected \"/\" after \"..\"");
        if (why)
            return why;
        ups += 1;
    }
    if (ups == 0)
        return "expected \"..\" after current()/";

    for (;;) {
        len = yc_arg_scan_nodeid(cp);
        if (len == 0)
            return "expected a node identifier in the predicate";
        cp += len;
        cp = yc_arg_skip_space(cp);
        if (*cp != '/')
            break;
        cp = yc_arg_skip_space(cp + 1);
    }

    if (*cp != ']')
        return "expected \"]\" at the end of the predicate";

    *cpp = cp + 1;
    return NULL;
}

/* Scan "node-id [predicate]*", the part between slashes of a path */
static const char *
yc_path_step (const char **cpp)
{
    size_t len = yc_arg_scan_nodeid(*cpp);

    if (len == 0)
        return "expected a (prefixed) identifier";
    *cpp += len;

    while (**cpp == '[' || (YC_IS_SPACE(**cpp)
                            && *yc_arg_skip_space(*cpp) == '[')) {
        *cpp = yc_arg_skip_space(*cpp);
        const char *why = yc_path_predicate(cpp);
        if (why)
            return why;
    }

    return NULL;
}

static const char *
yc_arg_path (const char *arg, int version UNUSED)
{
    const char *cp = arg;
    const char *why;

    if (*cp == '/') {
        for (; *cp == '/'; ) {
            cp += 1;
            why = yc_path_step(&cp);
            if (why)
                return why;
        }
    } else {
        unsigned ups = 0;

        while (cp[0] == '.' && cp[1] == '.' && cp[2] == '/') {
            cp += 3;
            ups += 1;
        }
        if (ups == 0)
            return "expected an absolute path or one starting with \"../\"";

        why = yc_path_step(&cp);
        if (why)
            return why;
        while (*cp == '/') {
            cp += 1;
            why = yc_path_step(&cp);
            if (why)
                return why;
        }
    }

    if (*cp != '\0')
        return "unexpected character in path";
    return NULL;
}

/*
 * Check the argument of a statement.  Return NULL if it is good, or
 * a short reason.
 */
const char *
yc_arg_check (yc_arg_kind_t kind, const char *arg, int version)
{
    switch (kind) {
    case YC_AK_NONE:
    case YC_AK_STRING:
        return NULL;

    case YC_AK_IDENT:
    case YC_AK_PREFIX:
        return yc_arg_ident(arg, version);

    case YC_AK_IDREF:
        return yc_arg_idref(arg, version);

    case YC_AK_URI:
        return yc_arg_uri(arg, version);

    case YC_AK_DATE:
        return yc_arg_date(arg, version);

    case YC_AK_VERSION:
        return yc_arg_version(arg, version);

    case YC_AK_BOOL:
        return yc_arg_bool(arg, version);

    case YC_AK_STATUS:
        return yc_arg_status(arg, version);

    case YC_AK_MIN_VALUE:
        return yc_arg_min_value(arg, version);

    case YC_AK_MAX_VALUE:
        return yc_arg_max_value(arg, version);

    case YC_AK_ORDERED_BY:
        return yc_arg_ordered_by(arg, version);

    case YC_AK_KEY:
        return yc_arg_key(arg, version);

    case YC_AK_UNIQUE:
        return yc_arg_unique(arg, version);

    case YC_AK_RANGE:
        return yc_arg_range(arg, version);

    case YC_AK_LENGTH:
        return yc_arg_length(arg, version);

    case YC_AK_FRACTION:
        return yc_arg_fraction(arg, version);

    case YC_AK_POSITION:
        return yc_arg_position(arg, version);

    case YC_AK_INTEGER:
        return yc_arg_integer(arg, version);

    case YC_AK_ENUM_NAME:
        return yc_arg_enum_name(arg, version);

    case YC_AK_DEVIATE:
        return yc_arg_deviate(arg, version);

    case YC_AK_IF_FEATURE:
        return yc_arg_if_feature(arg, version);

    case YC_AK_PATH:
        return yc_arg_path(arg, version);

    case YC_AK_ABS_NODEID:
        return yc_arg_abs_nodeid(arg, version);

    case YC_AK_DESC_NODEID:
        return yc_arg_desc_nodeid(arg, version);

    case YC_AK_AUGMENT:
        /* The caller picks absolute or descendant by context */
        return NULL;

    case YC_AK_MODIFIER:
        return yc_arg_modifier(arg, version);
    }

    return NULL;
}

/*
 * The state of one grammar check.  Messages are reported at the
 * statement's own position.
 */
typedef struct yc_gram_s {
    yc_db_t *yg_db;
    yc_diag_t *yg_diag;
    unsigned yg_flags;		/* YC_GF_* */
    int yg_version;		/* YC_VERSION_* of the module */
} yc_gram_t;

static void
yc_gram_error (yc_gram_t *ygp, const yc_stmt_t *ysp, const char *fmt, ...)
{
    char *msg = NULL;
    va_list vap;

    va_start(vap, fmt);
    if (vasprintf(&msg, fmt, vap) < 0)
        msg = NULL;
    va_end(vap);
    if (msg == NULL)
        return;

    yc_diag_add(ygp->yg_diag, YC_DIAG_ERROR, ysp->ys_loc.nsl_line,
                ysp->ys_loc.nsl_col, "%s", msg);
    free(msg);
}

/* Classify a statement by its keyword; return its table entry or NULL */
static const yc_kw_info_t *
yc_gram_classify (yc_gram_t *ygp, yc_stmt_t *ysp)
{
    const yc_kw_info_t *ykp = NULL;

    if (ysp->ys_flags & YSF_EXT)
        ysp->ys_kw = YC_KW_EXT;
    else {
        ykp = yc_kw_lookup(yc_stmt_keyword(ygp->yg_db, ysp));
        ysp->ys_kw = ykp ? ykp->yki_kw : YC_KW_UNKNOWN;
    }

    return ykp;
}

/*
 * Classify the statements under an extension statement.  Their
 * meaning is the extension's, so nothing is checked.
 */
static void
yc_gram_classify_ext (yc_gram_t *ygp, yc_stmt_id_t id)
{
    for (; !yc_stmt_id_is_null(id); id = yc_stmt_addr(ygp->yg_db, id)->ys_next) {
        yc_stmt_t *ysp = yc_stmt_addr(ygp->yg_db, id);

        yc_gram_classify(ygp, ysp);
        yc_gram_classify_ext(ygp, ysp->ys_child);
    }
}

/* Find the entry for a child in its parent's substatement list */
static const yc_kw_sub_t *
yc_gram_find_sub (const yc_kw_info_t *parentp, unsigned kw)
{
    const yc_kw_sub_t *subp;

    if (parentp == NULL || parentp->yki_subs == NULL)
        return NULL;

    for (subp = parentp->yki_subs; subp->yks_kw != YC_KW_NONE; subp++)
        if (subp->yks_kw == kw)
            return subp;

    return NULL;
}

/* Check the argument of a statement */
static void
yc_gram_check_arg (yc_gram_t *ygp, yc_stmt_t *ysp, const yc_kw_info_t *ykp,
                   const yc_kw_info_t *parentp)
{
    const char *arg = yc_stmt_arg(ygp->yg_db, ysp);
    const char *keyword = ykp->yki_name;
    yc_arg_kind_t kind = ykp->yki_arg;
    const char *why;

    if (kind == YC_AK_NONE) {
        if (arg)
            yc_gram_error(ygp, ysp, "'%s' does not take an argument",
                          keyword);
        return;
    }

    if (arg == NULL) {
        if (!(ysp->ys_flags & YSF_ERROR))
            yc_gram_error(ygp, ysp, "'%s' requires an argument", keyword);
        return;
    }

    /* An augment in "uses" is relative; elsewhere it is absolute */
    if (kind == YC_AK_AUGMENT)
        kind = parentp && parentp->yki_kw == YC_KW_USES
            ? YC_AK_DESC_NODEID : YC_AK_ABS_NODEID;

    why = yc_arg_check(kind, arg, ygp->yg_version);
    if (why)
        yc_gram_error(ygp, ysp, "invalid argument '%s' for '%s': %s",
                      arg, keyword, why);
}

/*
 * Check what a deviate may hold, which depends on its argument:
 * "not-supported" holds nothing; "add" and "delete" cannot change
 * the type; "replace" cannot add musts or uniques.
 */
static void
yc_gram_check_deviate_child (yc_gram_t *ygp, const yc_stmt_t *deviatep,
                             const yc_stmt_t *ysp)
{
    const char *arg = yc_stmt_arg(ygp->yg_db, deviatep);
    int bad = FALSE;

    if (arg == NULL)
        return;

    if (strcmp(arg, "not-supported") == 0)
        bad = TRUE;
    else if (strcmp(arg, "replace") == 0)
        bad = ysp->ys_kw == YC_KW_MUST || ysp->ys_kw == YC_KW_UNIQUE;
    else if (strcmp(arg, "add") == 0 || strcmp(arg, "delete") == 0)
        bad = ysp->ys_kw == YC_KW_TYPE;

    if (bad)
        yc_gram_error(ygp, ysp, "'%s' is not allowed in 'deviate %s'",
                      yc_stmt_keyword(ygp->yg_db, ysp), arg);
}

/* Check one statement and, recursively, what it holds */
static void
yc_gram_check_stmt (yc_gram_t *ygp, yc_stmt_id_t id,
                    const yc_kw_info_t *parentp, int in_ext);

/*
 * Check the substatements of a statement: classify them, apply the
 * table's rules, check their order, and descend.
 */
static void
yc_gram_check_children (yc_gram_t *ygp, yc_stmt_id_t id,
                        const yc_kw_info_t *ykp)
{
    yc_db_t *dbp = ygp->yg_db;
    yc_stmt_t *ysp = yc_stmt_addr(dbp, id);
    uint16_t counts[YC_KW_MAX] = { 0 };
    yc_stmt_id_t firsts[YC_KW_MAX];
    yc_stmt_id_t cid;
    unsigned top_group = YC_GROUP_NONE;
    const yc_kw_sub_t *subp;
    unsigned kw;

    memset(firsts, 0, sizeof(firsts));

    for (cid = ysp->ys_child; !yc_stmt_id_is_null(cid);
            cid = yc_stmt_addr(dbp, cid)->ys_next) {
        yc_stmt_t *csp = yc_stmt_addr(dbp, cid);
        const yc_kw_info_t *ckp = yc_gram_classify(ygp, csp);
        const char *name = yc_stmt_keyword(dbp, csp);

        if (csp->ys_kw == YC_KW_EXT) {
            yc_gram_classify_ext(ygp, csp->ys_child);
            continue;
        }

        if (ckp == NULL) {
            yc_gram_error(ygp, csp, "unknown statement '%s'", name);
            continue;
        }

        subp = yc_gram_find_sub(ykp, ckp->yki_kw);
        if (subp == NULL) {
            yc_gram_error(ygp, csp, "'%s' is not allowed in '%s'", name,
                          ykp->yki_name);
            continue;
        }

        if ((subp->yks_flags & YKSF_V11 || ckp->yki_version > YC_VERSION_1_0)
                && ygp->yg_version < YC_VERSION_1_1) {
            yc_gram_error(ygp, csp, "'%s' in '%s' requires yang-version 1.1",
                          name, ykp->yki_name);
            continue;
        }

        if (ykp->yki_kw == YC_KW_DEVIATE)
            yc_gram_check_deviate_child(ygp, ysp, csp);

        /* Count, and complain about the repeats */
        counts[ckp->yki_kw] += 1;
        if (counts[ckp->yki_kw] == 1)
            firsts[ckp->yki_kw] = cid;
        else {
            int once = subp->yks_card == YC_CARD_OPT
                || subp->yks_card == YC_CARD_ONE
                || ((subp->yks_flags & YKSF_ONCE10)
                    && ygp->yg_version < YC_VERSION_1_1);

            if (once)
                yc_gram_error(ygp, csp, "'%s' appears more than once in "
                              "'%s' (first on line %u)", name, ykp->yki_name,
                              yc_stmt_addr(dbp, firsts[ckp->yki_kw])
                              ->ys_loc.nsl_line);
        }

        /* Module-level order: header, linkage, meta, revision, body */
        if ((ykp->yki_kw == YC_KW_MODULE || ykp->yki_kw == YC_KW_SUBMODULE)
                && ckp->yki_group != YC_GROUP_NONE) {
            if (ckp->yki_group < top_group) {
                if (ygp->yg_flags & YC_GF_IETF_ORDER)
                    yc_gram_error(ygp, csp, "'%s' is out of order in '%s'",
                                  name, ykp->yki_name);
                else
                    yc_diag_add_id(ygp->yg_diag, YC_DIAG_WARNING,
                                   YC_MSG_STMT_ORDER, csp->ys_loc.nsl_line, csp->ys_loc.nsl_col,
                                "'%s' is out of order in '%s'", name,
                                ykp->yki_name);
            } else
                top_group = ckp->yki_group;
        }

        yc_gram_check_stmt(ygp, cid, ykp, FALSE);
    }

    /* Required substatements */
    if (ykp->yki_subs == NULL || (ysp->ys_flags & YSF_ERROR))
        return;

    for (subp = ykp->yki_subs; subp->yks_kw != YC_KW_NONE; subp++) {
        kw = subp->yks_kw;
        if (counts[kw] == 0 && (subp->yks_card == YC_CARD_ONE
                                || subp->yks_card == YC_CARD_PLUS))
            yc_gram_error(ygp, ysp, "'%s' requires a '%s' statement",
                          ykp->yki_name, yc_kw_info(kw)->yki_name);
    }
}

static void
yc_gram_check_stmt (yc_gram_t *ygp, yc_stmt_id_t id,
                    const yc_kw_info_t *parentp, int in_ext UNUSED)
{
    yc_stmt_t *ysp = yc_stmt_addr(ygp->yg_db, id);
    const yc_kw_info_t *ykp = yc_kw_info(ysp->ys_kw);

    if (ykp == NULL)
        return;

    yc_gram_check_arg(ygp, ysp, ykp, parentp);

    /* "unique" and "key" and friends need no more here */
    yc_gram_check_children(ygp, id, ykp);
}

/*
 * Classify and check a parsed file.  The root must be a module or a
 * submodule.  Return the number of errors added.
 */
unsigned
yc_grammar_check (yc_db_t *dbp, yc_stmt_id_t root, unsigned flags,
                  yc_diag_t *ydgp)
{
    yc_gram_t yg;
    unsigned errors = ydgp->ydg_errors;

    if (yc_stmt_id_is_null(root))
        return 0;

    memset(&yg, 0, sizeof(yg));
    yg.yg_db = dbp;
    yg.yg_diag = ydgp;
    yg.yg_flags = flags;
    yg.yg_version = yc_stmt_version(dbp, root);

    yc_stmt_t *ysp = yc_stmt_addr(dbp, root);
    const yc_kw_info_t *ykp = yc_gram_classify(&yg, ysp);

    if (ykp == NULL || (ykp->yki_kw != YC_KW_MODULE
                        && ykp->yki_kw != YC_KW_SUBMODULE)) {
        yc_gram_error(&yg, ysp, "expected 'module' or 'submodule', not '%s'",
                      yc_stmt_keyword(dbp, ysp));
        if (ysp->ys_kw == YC_KW_EXT)
            yc_gram_classify_ext(&yg, ysp->ys_child);
        return ydgp->ydg_errors - errors;
    }

    yc_gram_check_stmt(&yg, root, NULL, FALSE);
    return ydgp->ydg_errors - errors;
}
