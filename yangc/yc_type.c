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
 * Types.  Every type statement is resolved to a yc_type_t holding the
 * flattened restrictions of its whole typedef chain, the restrictions
 * are checked for legality (RFC 7950 section 9), and defaults are
 * checked against their types.  yc_value_check() checks a value
 * against a type and gives its canonical form.
 *
 * Leafref values are not checked against their target (the target is
 * not known until the schema is built), and instance-identifier
 * values are checked for syntax and prefixes only.
 *
 * The results live in the process, like the definitions.
 */

#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <limits.h>

#include <libxml/xmlregexp.h>

#include "slaxconfig.h"
#include "yc_int.h"
#include "yc_type.h"

struct yc_typeset_s {
    yc_modset_t *tms_msp;
    yc_defset_t *tms_defs;
    yc_db_t *tms_db;
    yc_type_t **tms_types;	/* Every type, in creation order */
    unsigned tms_count;
    unsigned tms_max;
    yc_type_t **tms_bystmt;	/* Sorted by statement */
    unsigned tms_nstmt;
    unsigned tms_stmt_max;
    yc_pat_t **tms_pats;	/* Every pattern */
    unsigned tms_pat_count;
    unsigned tms_pat_max;
};

static const char *yc_bt_names[YC_BT_MAX] = {
    "none", "binary", "bits", "boolean", "decimal64", "empty",
    "enumeration", "identityref", "instance-identifier", "int16", "int32",
    "int64", "int8", "leafref", "string", "uint16", "uint32", "uint64",
    "uint8", "union"
};

const char *
yc_bt_name (yc_bt_t bt)
{
    return yc_bt_names[bt];
}

static yc_bt_t
yc_bt_find (const char *name)
{
    unsigned i;

    for (i = YC_BT_BINARY; i < YC_BT_MAX; i++)
        if (strcmp(yc_bt_names[i], name) == 0)
            return i;

    return YC_BT_NONE;
}

static int
yc_bt_is_number (yc_bt_t bt)
{
    return bt == YC_BT_DECIMAL64 || (bt >= YC_BT_INT16 && bt <= YC_BT_INT8)
        || (bt >= YC_BT_UINT16 && bt <= YC_BT_UINT8);
}

static int
yc_bt_is_length (yc_bt_t bt)
{
    return bt == YC_BT_STRING || bt == YC_BT_BINARY;
}

/*
 * Numbers.  A magnitude and a sign cover every value of every
 * integer type and the scaled value of a decimal64.
 */
static void
yc_num_set (yc_num_t *ynp, int neg, uint64_t mag)
{
    ynp->yn_neg = mag ? neg : 0;
    ynp->yn_mag = mag;
}

static int
yc_num_cmp (const yc_num_t *ap, const yc_num_t *bp)
{
    if (ap->yn_neg != bp->yn_neg)
        return ap->yn_neg ? -1 : 1;

    if (ap->yn_mag == bp->yn_mag)
        return 0;

    if (ap->yn_neg)
        return ap->yn_mag > bp->yn_mag ? -1 : 1;
    return ap->yn_mag < bp->yn_mag ? -1 : 1;
}

/* Return the natural limits of a number type */
static void
yc_bt_limits (yc_bt_t bt, yc_num_t *lop, yc_num_t *hip)
{
    yc_num_set(lop, 0, 0);

    switch (bt) {
    case YC_BT_INT8:
        yc_num_set(lop, 1, 128);
        yc_num_set(hip, 0, 127);
        break;

    case YC_BT_INT16:
        yc_num_set(lop, 1, 32768);
        yc_num_set(hip, 0, 32767);
        break;

    case YC_BT_INT32:
        yc_num_set(lop, 1, 2147483648ULL);
        yc_num_set(hip, 0, 2147483647ULL);
        break;

    case YC_BT_DECIMAL64:
    case YC_BT_INT64:
        yc_num_set(lop, 1, 9223372036854775808ULL);
        yc_num_set(hip, 0, 9223372036854775807ULL);
        break;

    case YC_BT_UINT8:
        yc_num_set(hip, 0, 255);
        break;

    case YC_BT_UINT16:
        yc_num_set(hip, 0, 65535);
        break;

    case YC_BT_UINT32:
        yc_num_set(hip, 0, 4294967295ULL);
        break;

    default:			/* uint64, lengths */
        yc_num_set(hip, 0, UINT64_MAX);
        break;
    }
}

static uint64_t
yc_pow10 (unsigned digits)
{
    uint64_t val = 1;

    while (digits-- > 0)
        val *= 10;
    return val;
}

/* Return the value of a digit in a base, or -1 */
static int
yc_digit (int ch, unsigned base)
{
    int val;

    if (ch >= '0' && ch <= '9')
        val = ch - '0';
    else if (ch >= 'a' && ch <= 'f')
        val = ch - 'a' + 10;
    else if (ch >= 'A' && ch <= 'F')
        val = ch - 'A' + 10;
    else
        return -1;

    return (unsigned) val < base ? val : -1;
}

#define YC_NUM_SYNTAX	(-1)
#define YC_NUM_RANGE	(-2)	/* Too big, or too many fraction digits */

/*
 * Parse an integer: an optional sign, then decimal digits (leading
 * zeros allowed), or with "radix" the hex ("0x") and octal (leading
 * "0") forms statements may use.
 */
static int
yc_num_parse_int (const char *text, int radix, yc_num_t *ynp)
{
    const char *cp = text;
    unsigned base = 10;
    uint64_t mag = 0;
    int neg = 0, digits = 0;

    if (*cp == '-' || *cp == '+') {
        neg = *cp == '-';
        cp += 1;
    }

    if (radix && cp[0] == '0' && (cp[1] == 'x' || cp[1] == 'X')) {
        base = 16;
        cp += 2;
    } else if (radix && cp[0] == '0' && cp[1])
        base = 8;

    for (; *cp; cp++) {
        int val = yc_digit((unsigned char) *cp, base);

        if (val < 0)
            return YC_NUM_SYNTAX;
        if (mag > (UINT64_MAX - val) / base)
            return YC_NUM_RANGE;
        mag = mag * base + val;
        digits += 1;
    }

    if (digits == 0)
        return YC_NUM_SYNTAX;

    yc_num_set(ynp, neg, mag);
    return 0;
}

/*
 * Parse a decimal64: an optional sign, digits, and optionally "."
 * with more digits (no more than "fdigits" of them).  The result is
 * scaled to an integer.
 */
static int
yc_num_parse_dec (const char *text, unsigned fdigits, yc_num_t *ynp)
{
    const char *cp = text;
    uint64_t ipart = 0, fpart = 0, scale = yc_pow10(fdigits);
    unsigned nfrac = 0;
    int neg = 0, digits = 0;

    if (*cp == '-' || *cp == '+') {
        neg = *cp == '-';
        cp += 1;
    }

    for (; isdigit((unsigned char) *cp); cp++) {
        if (ipart > (UINT64_MAX - 9) / 10)
            return YC_NUM_RANGE;
        ipart = ipart * 10 + (*cp - '0');
        digits += 1;
    }
    if (digits == 0)
        return YC_NUM_SYNTAX;

    if (*cp == '.') {
        cp += 1;
        if (!isdigit((unsigned char) *cp))
            return YC_NUM_SYNTAX;

        for (; isdigit((unsigned char) *cp); cp++) {
            nfrac += 1;
            if (nfrac > fdigits)
                return YC_NUM_RANGE;
            fpart = fpart * 10 + (*cp - '0');
        }
    }

    if (*cp)
        return YC_NUM_SYNTAX;

    fpart *= yc_pow10(fdigits - nfrac);

    if (ipart > (UINT64_MAX - fpart) / scale)
        return YC_NUM_RANGE;

    yc_num_set(ynp, neg, ipart * scale + fpart);
    return 0;
}

static void
yc_num_fmt_int (const yc_num_t *ynp, char *buf, size_t len)
{
    snprintf(buf, len, "%s%llu", ynp->yn_neg ? "-" : "",
             (unsigned long long) ynp->yn_mag);
}

/* Format a scaled decimal64 in canonical form: one fraction digit at least */
static void
yc_num_fmt_dec (const yc_num_t *ynp, unsigned fdigits, char *buf, size_t len)
{
    uint64_t scale = yc_pow10(fdigits);
    uint64_t ipart = ynp->yn_mag / scale, fpart = ynp->yn_mag % scale;
    char frac[24];
    int flen = fdigits;

    snprintf(frac, sizeof(frac), "%0*llu", flen, (unsigned long long) fpart);
    while (flen > 1 && frac[flen - 1] == '0')
        flen -= 1;
    frac[flen] = '\0';

    snprintf(buf, len, "%s%llu.%s", ynp->yn_neg ? "-" : "",
             (unsigned long long) ipart, frac);
}

static void
yc_num_fmt (yc_bt_t bt, unsigned fdigits, const yc_num_t *ynp, char *buf,
            size_t len)
{
    if (bt == YC_BT_DECIMAL64)
        yc_num_fmt_dec(ynp, fdigits, buf, len);
    else
        yc_num_fmt_int(ynp, buf, len);
}

/*
 * The type table.  Types are found by their statement; the table is
 * kept sorted by insertion.
 */
static yc_type_t *
yc_types_by_stmt (yc_typeset_t *tsp, yc_stmt_id_t id)
{
    unsigned lo = 0, hi = tsp->tms_nstmt;

    while (lo < hi) {
        unsigned mid = lo + (hi - lo) / 2;
        uint32_t num = YC_SNUM(tsp->tms_bystmt[mid]->yt_stmt);

        if (num == YC_SNUM(id))
            return tsp->tms_bystmt[mid];
        if (num < YC_SNUM(id))
            lo = mid + 1;
        else
            hi = mid;
    }

    return NULL;
}

static yc_type_t *
yc_type_new (yc_typeset_t *tsp, yc_modinfo_t *mip, yc_stmt_id_t id)
{
    yc_type_t *typep = calloc(1, sizeof(*typep));
    unsigned lo = 0, hi = tsp->tms_nstmt;

    if (typep == NULL)
        return NULL;

    if (yc_array_grow((void **) &tsp->tms_types, &tsp->tms_max,
                      tsp->tms_count, sizeof(*tsp->tms_types)) < 0
            || yc_array_grow((void **) &tsp->tms_bystmt, &tsp->tms_stmt_max,
                      tsp->tms_nstmt, sizeof(*tsp->tms_bystmt)) < 0) {
        free(typep);
        return NULL;
    }

    typep->yt_stmt = id;
    typep->yt_mod = mip;
    typep->yt_flags = YTF_BUSY;
    tsp->tms_types[tsp->tms_count++] = typep;

    while (lo < hi) {
        unsigned mid = lo + (hi - lo) / 2;

        if (YC_SNUM(tsp->tms_bystmt[mid]->yt_stmt) < YC_SNUM(id))
            lo = mid + 1;
        else
            hi = mid;
    }

    memmove(&tsp->tms_bystmt[lo + 1], &tsp->tms_bystmt[lo],
            (tsp->tms_nstmt - lo) * sizeof(*tsp->tms_bystmt));
    tsp->tms_bystmt[lo] = typep;
    tsp->tms_nstmt += 1;

    return typep;
}

static void
yc_type_free (yc_type_t *typep)
{
    unsigned i;

    for (i = 0; i < typep->yt_enum_count; i++)
        free(typep->yt_enums[i].yen_name);

    free(typep->yt_segs);
    free(typep->yt_lim_text);
    free(typep->yt_lim_msg);
    free(typep->yt_lim_tag);
    free(typep->yt_pats);
    free(typep->yt_enums);
    free(typep->yt_members);
    free(typep->yt_bases);
    free(typep->yt_path);
    free(typep);
}

static void
yc_pat_free (yc_pat_t *ypp)
{
    if (ypp->ypt_re)
        xmlRegFreeRegexp(ypp->ypt_re);
    free(ypp->ypt_text);
    free(ypp->ypt_msg);
    free(ypp->ypt_tag);
    free(ypp);
}

void
yc_types_free (yc_modset_t *msp)
{
    yc_typeset_t *tsp = msp->yms_types;
    unsigned i;

    if (tsp == NULL)
        return;

    for (i = 0; i < tsp->tms_count; i++)
        yc_type_free(tsp->tms_types[i]);
    for (i = 0; i < tsp->tms_pat_count; i++)
        yc_pat_free(tsp->tms_pats[i]);

    free(tsp->tms_types);
    free(tsp->tms_bystmt);
    free(tsp->tms_pats);
    free(tsp);
    msp->yms_types = NULL;
}

yc_type_t *
yc_types_find (yc_modset_t *msp, yc_stmt_id_t id)
{
    return msp->yms_types ? yc_types_by_stmt(msp->yms_types, id) : NULL;
}

/*
 * Statement helpers
 */
static char *
yc_dup (const char *str)
{
    return str ? strdup(str) : NULL;
}

/* Return the n-th child of a statement of the given keyword, or null */
static yc_stmt_id_t
yc_child_next (yc_db_t *dbp, yc_stmt_id_t cid, yc_kw_t kw)
{
    for (; !yc_stmt_id_is_null(cid); cid = yc_stmt_addr(dbp, cid)->ys_next)
        if (yc_stmt_addr(dbp, cid)->ys_kw == kw)
            return cid;

    return cid;
}

static yc_stmt_id_t
yc_child_first (yc_db_t *dbp, yc_stmt_id_t id, yc_kw_t kw)
{
    return yc_child_next(dbp, yc_stmt_addr(dbp, id)->ys_child, kw);
}

static yc_stmt_id_t
yc_sibling_after (yc_db_t *dbp, yc_stmt_id_t id)
{
    return yc_stmt_addr(dbp, id)->ys_next;
}

static const char *
yc_status_of (yc_db_t *dbp, yc_stmt_id_t id)
{
    return yc_load_child_arg(dbp, id, YC_KW_STATUS);
}

static void
yc_type_error (yc_typeset_t *tsp, yc_type_t *typep, yc_stmt_id_t id,
               const char *fmt, ...) __attribute__((format(printf, 4, 5)));

/* Report a problem with a type, and stop checking it */
static void
yc_type_error (yc_typeset_t *tsp, yc_type_t *typep, yc_stmt_id_t id,
               const char *fmt, ...)
{
    va_list vap;
    char *msg = NULL;

    va_start(vap, fmt);
    if (vasprintf(&msg, fmt, vap) < 0)
        msg = NULL;
    va_end(vap);
    if (msg == NULL)
        return;

    yc_load_diag(typep->yt_mod, YC_DIAG_ERROR, tsp->tms_db, id, "%s", msg);
    free(msg);
    typep->yt_flags |= YTF_BAD;
}

/*
 * Range and length.  The argument is "lo..hi | lo..hi | value"; the
 * keywords "min" and "max" stand for the ends of the parent's range.
 */
static const char *
yc_seg_word (const char **cpp, char *buf, size_t len)
{
    const char *cp = *cpp;
    size_t wlen = 0;

    while (isspace((unsigned char) *cp))
        cp += 1;

    while (*cp && !isspace((unsigned char) *cp) && *cp != '|'
           && !(cp[0] == '.' && cp[1] == '.')) {
        if (wlen + 1 < len)
            buf[wlen++] = *cp;
        cp += 1;
    }

    buf[wlen] = '\0';
    while (isspace((unsigned char) *cp))
        cp += 1;

    *cpp = cp;
    return buf;
}

/* Parse one boundary of a range or length; return 0 or -1 (reported) */
static int
yc_bound_parse (yc_typeset_t *tsp, yc_type_t *typep, yc_stmt_id_t sid,
                const char *word, const yc_seg_t *parent, unsigned pcount,
                int is_hi, yc_num_t *ynp)
{
    int rc;

    if (strcmp(word, "min") == 0) {
        *ynp = parent[0].ysg_lo;
        return 0;
    }
    if (strcmp(word, "max") == 0) {
        *ynp = parent[pcount - 1].ysg_hi;
        return 0;
    }

    if (typep->yt_bt == YC_BT_DECIMAL64)
        rc = yc_num_parse_dec(word, typep->yt_fdigits, ynp);
    else
        rc = yc_num_parse_int(word, FALSE, ynp);

    if (rc == YC_NUM_SYNTAX) {
        yc_type_error(tsp, typep, sid, "'%s' is not a valid number", word);
        return -1;
    }
    if (rc == YC_NUM_RANGE) {
        yc_type_error(tsp, typep, sid, "'%s' is out of range for %s", word,
                      yc_bt_names[typep->yt_bt]);
        return -1;
    }

    if (!yc_bt_is_number(typep->yt_bt) && ynp->yn_neg) {
        yc_type_error(tsp, typep, sid, "length '%s' cannot be negative",
                      word);
        return -1;
    }

    (void) is_hi;
    return 0;
}

static int
yc_seg_within (const yc_seg_t *segp, const yc_seg_t *parent, unsigned pcount)
{
    unsigned i;

    for (i = 0; i < pcount; i++)
        if (yc_num_cmp(&segp->ysg_lo, &parent[i].ysg_lo) >= 0
                && yc_num_cmp(&segp->ysg_hi, &parent[i].ysg_hi) <= 0)
            return 1;

    return 0;
}

/*
 * Replace the effective range or length of a type with the one in a
 * range or length statement.  Return 0, or -1 with the error reported
 * and the old restriction kept.
 */
static int
yc_limit_apply (yc_typeset_t *tsp, yc_type_t *typep, yc_stmt_id_t sid,
                const char *what)
{
    yc_db_t *dbp = tsp->tms_db;
    const char *arg = yc_stmt_arg(dbp, yc_stmt_addr(dbp, sid));
    const char *cp = arg;
    yc_seg_t *segs = NULL;
    unsigned count = 0, max = 0;
    char lobuf[128], hibuf[128];

    if (arg == NULL)
        return -1;

    for (;;) {
        yc_seg_t seg;

        yc_seg_word(&cp, lobuf, sizeof(lobuf));
        if (yc_bound_parse(tsp, typep, sid, lobuf, typep->yt_segs,
                           typep->yt_seg_count, FALSE, &seg.ysg_lo) < 0)
            goto fail;

        if (cp[0] == '.' && cp[1] == '.') {
            cp += 2;
            yc_seg_word(&cp, hibuf, sizeof(hibuf));
            if (yc_bound_parse(tsp, typep, sid, hibuf, typep->yt_segs,
                               typep->yt_seg_count, TRUE, &seg.ysg_hi) < 0)
                goto fail;
        } else
            seg.ysg_hi = seg.ysg_lo;

        if (yc_num_cmp(&seg.ysg_lo, &seg.ysg_hi) > 0) {
            yc_type_error(tsp, typep, sid, "%s '%s': '%s' is greater than "
                          "'%s'", what, arg, lobuf, hibuf);
            goto fail;
        }

        if (count > 0 && yc_num_cmp(&segs[count - 1].ysg_hi,
                                    &seg.ysg_lo) >= 0) {
            yc_type_error(tsp, typep, sid, "%s '%s' is not ascending and "
                          "disjoint", what, arg);
            goto fail;
        }

        if (!yc_seg_within(&seg, typep->yt_segs, typep->yt_seg_count)) {
            yc_type_error(tsp, typep, sid, "%s '%s' is not within the "
                          "parent's %s '%s'", what, arg, what,
                          typep->yt_lim_text ?: "natural range");
            goto fail;
        }

        if (yc_array_grow((void **) &segs, &max, count, sizeof(*segs)) < 0)
            goto fail;
        segs[count++] = seg;

        if (*cp == '|') {
            cp += 1;
            continue;
        }

        if (*cp) {
            yc_type_error(tsp, typep, sid, "%s '%s' is not valid near '%s'",
                          what, arg, cp);
            goto fail;
        }
        break;
    }

    free(typep->yt_segs);
    typep->yt_segs = segs;
    typep->yt_seg_count = count;

    free(typep->yt_lim_text);
    free(typep->yt_lim_msg);
    free(typep->yt_lim_tag);
    typep->yt_lim_text = yc_dup(arg);
    typep->yt_lim_msg = yc_dup(yc_load_child_arg(dbp, sid,
                                                 YC_KW_ERROR_MESSAGE));
    typep->yt_lim_tag = yc_dup(yc_load_child_arg(dbp, sid,
                                                 YC_KW_ERROR_APP_TAG));
    typep->yt_flags |= YTF_LIMITED;
    return 0;

 fail:
    free(segs);
    return -1;
}

/* Start the effective range or length from the parent, or the natural one */
static void
yc_limit_inherit (yc_type_t *typep)
{
    yc_type_t *parent = typep->yt_parent;

    if (parent && parent->yt_segs) {
        typep->yt_segs = malloc(parent->yt_seg_count * sizeof(*typep->yt_segs));
        if (typep->yt_segs == NULL)
            return;
        memcpy(typep->yt_segs, parent->yt_segs,
               parent->yt_seg_count * sizeof(*typep->yt_segs));
        typep->yt_seg_count = parent->yt_seg_count;
        typep->yt_lim_text = yc_dup(parent->yt_lim_text);
        typep->yt_lim_msg = yc_dup(parent->yt_lim_msg);
        typep->yt_lim_tag = yc_dup(parent->yt_lim_tag);
        typep->yt_flags |= parent->yt_flags & YTF_LIMITED;
        return;
    }

    if (!yc_bt_is_number(typep->yt_bt) && !yc_bt_is_length(typep->yt_bt))
        return;

    typep->yt_segs = calloc(1, sizeof(*typep->yt_segs));
    if (typep->yt_segs == NULL)
        return;

    typep->yt_seg_count = 1;
    yc_bt_limits(typep->yt_bt, &typep->yt_segs[0].ysg_lo,
                 &typep->yt_segs[0].ysg_hi);
}

/*
 * Patterns accumulate: a value must match every pattern of the type
 * and its parents.
 */
static int
yc_pat_add (yc_type_t *typep, yc_pat_t *ypp)
{
    if (yc_array_grow((void **) &typep->yt_pats, &typep->yt_pat_max,
                      typep->yt_pat_count, sizeof(*typep->yt_pats)) < 0)
        return -1;

    typep->yt_pats[typep->yt_pat_count++] = ypp;
    return 0;
}

static void
yc_pattern_apply (yc_typeset_t *tsp, yc_type_t *typep, yc_stmt_id_t sid)
{
    yc_db_t *dbp = tsp->tms_db;
    const char *arg = yc_stmt_arg(dbp, yc_stmt_addr(dbp, sid));
    yc_pat_t *ypp;
    const char *mod;

    if (arg == NULL)
        return;

    ypp = calloc(1, sizeof(*ypp));
    if (ypp == NULL)
        return;

    if (yc_array_grow((void **) &tsp->tms_pats, &tsp->tms_pat_max,
                      tsp->tms_pat_count, sizeof(*tsp->tms_pats)) < 0) {
        free(ypp);
        return;
    }
    tsp->tms_pats[tsp->tms_pat_count++] = ypp;

    ypp->ypt_text = strdup(arg);
    ypp->ypt_stmt = sid;
    ypp->ypt_msg = yc_dup(yc_load_child_arg(dbp, sid, YC_KW_ERROR_MESSAGE));
    ypp->ypt_tag = yc_dup(yc_load_child_arg(dbp, sid, YC_KW_ERROR_APP_TAG));
    mod = yc_load_child_arg(dbp, sid, YC_KW_MODIFIER);
    ypp->ypt_invert = mod && strcmp(mod, "invert-match") == 0;

    ypp->ypt_re = xmlRegexpCompile((const xmlChar *) arg);
    if (ypp->ypt_re == NULL) {
        yc_type_error(tsp, typep, sid, "pattern '%s' is not a valid "
                      "regular expression", arg);
        return;
    }

    (void) yc_pat_add(typep, ypp);
}

/*
 * Enumerations and bits.  A new type numbers its members (the next
 * value is one more than the highest so far); a restriction picks
 * members of the parent and keeps their values.
 */
static yc_enum_t *
yc_enum_find (const yc_type_t *typep, const char *name)
{
    unsigned i;

    for (i = 0; i < typep->yt_enum_count; i++)
        if (strcmp(typep->yt_enums[i].yen_name, name) == 0)
            return &typep->yt_enums[i];

    return NULL;
}

static yc_enum_t *
yc_enum_add (yc_type_t *typep, const char *name)
{
    yc_enum_t *yep;

    if (yc_array_grow((void **) &typep->yt_enums, &typep->yt_enum_max,
                      typep->yt_enum_count, sizeof(*typep->yt_enums)) < 0)
        return NULL;

    yep = &typep->yt_enums[typep->yt_enum_count++];
    memset(yep, 0, sizeof(*yep));
    yep->yen_name = strdup(name);
    return yep;
}

static void
yc_enums_apply (yc_typeset_t *tsp, yc_type_t *typep, yc_stmt_id_t tid)
{
    yc_db_t *dbp = tsp->tms_db;
    int is_bit = typep->yt_bt == YC_BT_BITS;
    yc_kw_t kw = is_bit ? YC_KW_BIT : YC_KW_ENUM;
    const char *what = is_bit ? "bit" : "enum";
    const char *vkw = is_bit ? "position" : "value";
    yc_type_t *parent = typep->yt_parent;
    yc_stmt_id_t sid;
    int64_t next = 0;
    int have_next = TRUE;
    int64_t vmax = is_bit ? 4294967295LL : 2147483647LL;
    int64_t vmin = is_bit ? 0 : -2147483648LL;

    for (sid = yc_child_first(dbp, tid, kw); !yc_stmt_id_is_null(sid);
            sid = yc_child_next(dbp, yc_sibling_after(dbp, sid), kw)) {
        const char *name = yc_stmt_arg(dbp, yc_stmt_addr(dbp, sid));
        const char *vtext = yc_load_child_arg(dbp, sid,
                                      is_bit ? YC_KW_POSITION : YC_KW_VALUE);
        const char *status = yc_status_of(dbp, sid);
        yc_enum_t *yep, *pep = NULL;
        yc_num_t num;
        int64_t value = 0;
        unsigned i;

        if (name == NULL)
            continue;

        if (yc_enum_find(typep, name)) {
            yc_type_error(tsp, typep, sid, "%s '%s' is repeated", what,
                          name);
            continue;
        }

        if (vtext) {
            if (yc_num_parse_int(vtext, FALSE, &num) < 0
                    || (num.yn_neg ? -(int64_t) num.yn_mag : 0) < vmin
                    || (!num.yn_neg && num.yn_mag > (uint64_t) vmax)) {
                yc_type_error(tsp, typep, sid, "%s of %s '%s' is out of "
                              "range", vkw, what, name);
                continue;
            }
            value = num.yn_neg ? -(int64_t) num.yn_mag : (int64_t) num.yn_mag;
        }

        if (parent) {
            pep = yc_enum_find(parent, name);
            if (pep == NULL) {
                yc_type_error(tsp, typep, sid, "%s '%s' is not in the "
                              "parent type", what, name);
                continue;
            }
            if (vtext && value != pep->yen_value) {
                yc_type_error(tsp, typep, sid, "%s of %s '%s' differs from "
                              "the parent type's (%lld)", vkw, what, name,
                              (long long) pep->yen_value);
                continue;
            }
            value = pep->yen_value;

        } else if (!vtext) {
            if (!have_next) {
                yc_type_error(tsp, typep, sid, "no value can be assigned "
                              "to %s '%s'", what, name);
                continue;
            }
            value = next;
        }

        for (i = 0; i < typep->yt_enum_count; i++)
            if (typep->yt_enums[i].yen_value == value)
                break;
        if (i < typep->yt_enum_count) {
            yc_type_error(tsp, typep, sid, "%s of %s '%s' is the same as "
                          "that of '%s'", vkw, what, name,
                          typep->yt_enums[i].yen_name);
            continue;
        }

        yep = yc_enum_add(typep, name);
        if (yep == NULL)
            continue;

        yep->yen_value = value;
        yep->yen_stmt = sid;
        yep->yen_disabled = !yc_defs_stmt_enabled(tsp->tms_defs, sid);
        yep->yen_status = status && strcmp(status, "obsolete") == 0
            ? YC_STATUS_OBSOLETE
            : (status && strcmp(status, "deprecated") == 0
               ? YC_STATUS_DEPRECATED : YC_STATUS_CURRENT);

        if (value >= next) {
            if (value >= vmax)
                have_next = FALSE;
            else
                next = value + 1;
        }
    }
}

/*
 * The leafref path and the require-instance flag, checked by the
 * rules of the version of the module.
 */
static void
yc_type_apply_children (yc_typeset_t *tsp, yc_type_t *typep, yc_stmt_id_t tid,
                        int direct)
{
    yc_db_t *dbp = tsp->tms_db;
    yc_bt_t bt = typep->yt_bt;
    int v11 = typep->yt_mod->ymi_version >= YC_VERSION_1_1;
    yc_stmt_id_t sid;
    int have_enums = FALSE, have_members = FALSE;

    for (sid = yc_stmt_addr(tsp->tms_db, tid)->ys_child;
            !yc_stmt_id_is_null(sid); sid = yc_sibling_after(dbp, sid)) {
        yc_stmt_t *ysp = yc_stmt_addr(dbp, sid);
        const char *arg = yc_stmt_arg(dbp, ysp);

        switch (ysp->ys_kw) {
        case YC_KW_RANGE:
            if (!yc_bt_is_number(bt))
                yc_type_error(tsp, typep, sid, "range is not allowed on "
                              "type '%s'", yc_bt_names[bt]);
            else if (bt == YC_BT_DECIMAL64 && typep->yt_fdigits == 0)
                break;
            else
                (void) yc_limit_apply(tsp, typep, sid, "range");
            break;

        case YC_KW_LENGTH:
            if (!yc_bt_is_length(bt))
                yc_type_error(tsp, typep, sid, "length is not allowed on "
                              "type '%s'", yc_bt_names[bt]);
            else
                (void) yc_limit_apply(tsp, typep, sid, "length");
            break;

        case YC_KW_PATTERN:
            if (bt != YC_BT_STRING)
                yc_type_error(tsp, typep, sid, "pattern is not allowed on "
                              "type '%s'", yc_bt_names[bt]);
            else
                yc_pattern_apply(tsp, typep, sid);
            break;

        case YC_KW_FRACTION_DIGITS:
            if (bt != YC_BT_DECIMAL64 || !direct)
                yc_type_error(tsp, typep, sid, "fraction-digits is allowed "
                              "only on type 'decimal64' itself");
            break;

        case YC_KW_ENUM:
        case YC_KW_BIT:
            if (bt != (ysp->ys_kw == YC_KW_ENUM ? YC_BT_ENUMERATION
                       : YC_BT_BITS))
                yc_type_error(tsp, typep, sid, "%s is not allowed on type "
                              "'%s'", yc_stmt_keyword(dbp, ysp),
                              yc_bt_names[bt]);
            else if (!direct && !v11)
                yc_type_error(tsp, typep, sid, "%s restrictions need "
                              "yang-version 1.1", yc_stmt_keyword(dbp, ysp));
            else
                have_enums = TRUE;
            break;

        case YC_KW_PATH:
            if (bt != YC_BT_LEAFREF || !direct)
                yc_type_error(tsp, typep, sid, "path is allowed only on "
                              "type 'leafref' itself");
            else if (arg) {
                free(typep->yt_path);
                typep->yt_path = strdup(arg);
            }
            break;

        case YC_KW_BASE:
            if (bt != YC_BT_IDENTITYREF || !direct)
                yc_type_error(tsp, typep, sid, "base is allowed only on "
                              "type 'identityref' itself");
            else {
                yc_def_t *ydp = yc_defs_resolved(tsp->tms_defs, sid);

                if (ydp && yc_array_grow((void **) &typep->yt_bases,
                                         &typep->yt_base_max,
                                         typep->yt_base_count,
                                         sizeof(*typep->yt_bases)) == 0)
                    typep->yt_bases[typep->yt_base_count++] = ydp;
            }
            break;

        case YC_KW_REQUIRE_INSTANCE:
            if (bt == YC_BT_INSTANCE_ID || (bt == YC_BT_LEAFREF && v11)) {
                if (arg && strcmp(arg, "false") == 0)
                    typep->yt_flags &= ~YTF_REQUIRE_INSTANCE;
                else
                    typep->yt_flags |= YTF_REQUIRE_INSTANCE;
            } else if (bt == YC_BT_LEAFREF)
                yc_type_error(tsp, typep, sid, "require-instance on a "
                              "leafref needs yang-version 1.1");
            else
                yc_type_error(tsp, typep, sid, "require-instance is not "
                              "allowed on type '%s'", yc_bt_names[bt]);
            break;

        case YC_KW_TYPE:
            if (bt != YC_BT_UNION || !direct)
                yc_type_error(tsp, typep, sid, "a member type is allowed "
                              "only on type 'union' itself");
            else
                have_members = TRUE;
            break;

        default:
            break;
        }
    }

    if (have_enums)
        yc_enums_apply(tsp, typep, tid);

    (void) have_members;
}

/*
 * Build the type of a type statement, and the types of what it names.
 * A type already built is returned as it is; NULL comes back when the
 * type is unusable and the reason has been (or will be) reported.
 */
static yc_type_t *
yc_type_build (yc_typeset_t *tsp, yc_modinfo_t *mip, yc_stmt_id_t id)
{
    yc_db_t *dbp = tsp->tms_db;
    yc_type_t *typep = yc_types_by_stmt(tsp, id);
    const char *name;
    yc_bt_t bt;
    int direct;
    yc_stmt_id_t sid;

    if (typep)
        return (typep->yt_flags & (YTF_BUSY | YTF_BAD)) ? NULL : typep;

    if (mip->ymi_flags & YMF_ERROR)
        return NULL;

    name = yc_stmt_arg(dbp, yc_stmt_addr(dbp, id));
    if (name == NULL)
        return NULL;

    typep = yc_type_new(tsp, mip, id);
    if (typep == NULL)
        return NULL;

    bt = strchr(name, ':') ? YC_BT_NONE : yc_bt_find(name);
    direct = bt != YC_BT_NONE;

    if (direct)
        typep->yt_bt = bt;
    else {
        yc_def_t *ydp = yc_defs_resolved(tsp->tms_defs, id);
        yc_stmt_id_t pid;

        if (ydp == NULL)	/* Reported when the names were resolved */
            goto bad;

        pid = yc_child_first(dbp, ydp->yd_stmt, YC_KW_TYPE);
        if (yc_stmt_id_is_null(pid))
            goto bad;

        typep->yt_def = ydp;
        typep->yt_parent = yc_type_build(tsp, ydp->yd_mod, pid);
        if (typep->yt_parent == NULL)
            goto bad;

        typep->yt_bt = typep->yt_parent->yt_bt;
        typep->yt_fdigits = typep->yt_parent->yt_fdigits;
        typep->yt_flags |= typep->yt_parent->yt_flags
            & (YTF_REQUIRE_INSTANCE | YTF_HAS_LEAFREF);
    }

    if (typep->yt_bt == YC_BT_DECIMAL64 && direct) {
        const char *fd = yc_load_child_arg(dbp, id, YC_KW_FRACTION_DIGITS);

        if (fd == NULL) {
            yc_type_error(tsp, typep, id, "type 'decimal64' needs "
                          "fraction-digits");
            goto bad;
        }
        typep->yt_fdigits = atoi(fd);
    }

    if (typep->yt_bt == YC_BT_LEAFREF || typep->yt_bt == YC_BT_INSTANCE_ID)
        if (direct)
            typep->yt_flags |= YTF_REQUIRE_INSTANCE;
    if (typep->yt_bt == YC_BT_LEAFREF)
        typep->yt_flags |= YTF_HAS_LEAFREF;

    yc_limit_inherit(typep);

    /* A restriction starts from everything the parent's patterns need */
    if (typep->yt_parent)
        for (unsigned i = 0; i < typep->yt_parent->yt_pat_count; i++)
            (void) yc_pat_add(typep, typep->yt_parent->yt_pats[i]);

    if (typep->yt_parent && typep->yt_parent->yt_enum_count) {
        /*
         * A restriction without enum or bit statements is the
         * parent's set; otherwise the statements pick a subset.
         */
        yc_type_t *parent = typep->yt_parent;
        int restricted = !yc_stmt_id_is_null(yc_child_first(dbp, id,
                                   bt == YC_BT_BITS ? YC_KW_BIT : YC_KW_ENUM))
            || !yc_stmt_id_is_null(yc_child_first(dbp, id,
                                                  YC_KW_ENUM))
            || !yc_stmt_id_is_null(yc_child_first(dbp, id, YC_KW_BIT));

        if (!restricted) {
            for (unsigned i = 0; i < parent->yt_enum_count; i++) {
                yc_enum_t *yep = yc_enum_add(typep,
                                             parent->yt_enums[i].yen_name);

                if (yep) {
                    free(yep->yen_name);
                    *yep = parent->yt_enums[i];
                    yep->yen_name = strdup(parent->yt_enums[i].yen_name);
                }
            }
        }
    }

    if (typep->yt_parent && typep->yt_bt == YC_BT_IDENTITYREF) {
        yc_type_t *parent = typep->yt_parent;

        for (unsigned i = 0; i < parent->yt_base_count; i++)
            if (yc_array_grow((void **) &typep->yt_bases, &typep->yt_base_max,
                              typep->yt_base_count,
                              sizeof(*typep->yt_bases)) == 0)
                typep->yt_bases[typep->yt_base_count++] = parent->yt_bases[i];
    }

    if (typep->yt_parent && typep->yt_bt == YC_BT_LEAFREF
            && typep->yt_parent->yt_path)
        typep->yt_path = strdup(typep->yt_parent->yt_path);

    if (typep->yt_parent && typep->yt_bt == YC_BT_UNION) {
        yc_type_t *parent = typep->yt_parent;

        for (unsigned i = 0; i < parent->yt_member_count; i++)
            if (yc_array_grow((void **) &typep->yt_members,
                              &typep->yt_member_max, typep->yt_member_count,
                              sizeof(*typep->yt_members)) == 0)
                typep->yt_members[typep->yt_member_count++]
                    = parent->yt_members[i];
        if (parent->yt_flags & YTF_HAS_LEAFREF)
            typep->yt_flags |= YTF_HAS_LEAFREF;
    }

    yc_type_apply_children(tsp, typep, id, direct);

    /* What a new type must say */
    if (direct) {
        if (typep->yt_bt == YC_BT_ENUMERATION && typep->yt_enum_count == 0
                && !(typep->yt_flags & YTF_BAD))
            yc_type_error(tsp, typep, id, "type 'enumeration' needs an enum");
        if (typep->yt_bt == YC_BT_BITS && typep->yt_enum_count == 0
                && !(typep->yt_flags & YTF_BAD))
            yc_type_error(tsp, typep, id, "type 'bits' needs a bit");
        if (typep->yt_bt == YC_BT_LEAFREF && typep->yt_path == NULL)
            yc_type_error(tsp, typep, id, "type 'leafref' needs a path");
        if (typep->yt_bt == YC_BT_IDENTITYREF
                && typep->yt_base_count == 0
                && !(typep->yt_flags & YTF_BAD))
            yc_type_error(tsp, typep, id, "type 'identityref' needs a base");
    }

    if (typep->yt_bt == YC_BT_UNION && direct) {
        for (sid = yc_child_first(dbp, id, YC_KW_TYPE);
                !yc_stmt_id_is_null(sid);
                sid = yc_child_next(dbp, yc_sibling_after(dbp, sid),
                                    YC_KW_TYPE)) {
            yc_type_t *mem = yc_type_build(tsp, mip, sid);

            if (mem == NULL)
                continue;

            if (mip->ymi_version < YC_VERSION_1_1
                    && (mem->yt_bt == YC_BT_EMPTY
                        || mem->yt_bt == YC_BT_LEAFREF)) {
                yc_type_error(tsp, typep, sid, "a union member cannot be "
                              "type '%s' in yang-version 1.0",
                              yc_bt_names[mem->yt_bt]);
                continue;
            }

            if (mem->yt_flags & YTF_HAS_LEAFREF)
                typep->yt_flags |= YTF_HAS_LEAFREF;

            if (yc_array_grow((void **) &typep->yt_members,
                              &typep->yt_member_max, typep->yt_member_count,
                              sizeof(*typep->yt_members)) == 0)
                typep->yt_members[typep->yt_member_count++] = mem;
        }

        if (typep->yt_member_count == 0 && !(typep->yt_flags & YTF_BAD))
            yc_type_error(tsp, typep, id, "type 'union' needs a member type");
    }

    typep->yt_flags &= ~YTF_BUSY;
    return (typep->yt_flags & YTF_BAD) ? NULL : typep;

 bad:
    typep->yt_flags = (typep->yt_flags & ~YTF_BUSY) | YTF_BAD;
    return NULL;
}

/*
 * Value checking.
 */
static int
yc_vfail (yc_verr_t *errp, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

static int
yc_vfail (yc_verr_t *errp, const char *fmt, ...)
{
    va_list vap;

    va_start(vap, fmt);
    vsnprintf(errp->yve_reason, sizeof(errp->yve_reason), fmt, vap);
    va_end(vap);
    return -1;
}

static int
yc_vfail_limit (const yc_type_t *typep, yc_verr_t *errp, const char *what,
                const char *value)
{
    errp->yve_msg = typep->yt_lim_msg;
    errp->yve_tag = typep->yt_lim_tag;

    if (typep->yt_lim_text)
        return yc_vfail(errp, "%s %s does not satisfy '%s'", what, value,
                        typep->yt_lim_text);
    return yc_vfail(errp, "%s %s is out of range for %s", what, value,
                    yc_bt_names[typep->yt_bt]);
}

static int
yc_segs_hold (const yc_type_t *typep, const yc_num_t *ynp)
{
    unsigned i;

    for (i = 0; i < typep->yt_seg_count; i++)
        if (yc_num_cmp(ynp, &typep->yt_segs[i].ysg_lo) >= 0
                && yc_num_cmp(ynp, &typep->yt_segs[i].ysg_hi) <= 0)
            return 1;

    return 0;
}

static int
yc_check_integer (const yc_type_t *typep, const char *text,
                  const yc_vctx_t *ctxp, char **canonp, yc_verr_t *errp)
{
    yc_num_t num;
    char buf[64];
    int rc = yc_num_parse_int(text, (ctxp->yv_flags & YVF_STMT) != 0, &num);

    if (rc == YC_NUM_SYNTAX)
        return yc_vfail(errp, "'%s' is not a valid %s", text,
                        yc_bt_names[typep->yt_bt]);
    if (rc == YC_NUM_RANGE)
        return yc_vfail_limit(typep, errp, "value", text);

    if (!yc_segs_hold(typep, &num))
        return yc_vfail_limit(typep, errp, "value", text);

    yc_num_fmt_int(&num, buf, sizeof(buf));
    *canonp = strdup(buf);
    return 0;
}

static int
yc_check_decimal (const yc_type_t *typep, const char *text, char **canonp,
                  yc_verr_t *errp)
{
    yc_num_t num;
    char buf[64];
    int rc = yc_num_parse_dec(text, typep->yt_fdigits, &num);

    if (rc == YC_NUM_SYNTAX)
        return yc_vfail(errp, "'%s' is not a valid decimal64", text);
    if (rc == YC_NUM_RANGE)
        return yc_vfail(errp, "'%s' has more than %u fraction digits or is "
                        "too large", text, typep->yt_fdigits);

    if (!yc_segs_hold(typep, &num))
        return yc_vfail_limit(typep, errp, "value", text);

    yc_num_fmt_dec(&num, typep->yt_fdigits, buf, sizeof(buf));
    *canonp = strdup(buf);
    return 0;
}

/* Count the characters of a UTF-8 string */
static uint64_t
yc_utf8_length (const char *text)
{
    uint64_t len = 0;
    const char *cp;

    for (cp = text; *cp; cp++)
        if (((unsigned char) *cp & 0xc0) != 0x80)
            len += 1;

    return len;
}

static int
yc_check_length (const yc_type_t *typep, uint64_t len, yc_verr_t *errp)
{
    yc_num_t num;
    char buf[32];

    yc_num_set(&num, 0, len);
    if (yc_segs_hold(typep, &num))
        return 0;

    snprintf(buf, sizeof(buf), "%llu", (unsigned long long) len);
    return yc_vfail_limit(typep, errp, "length", buf);
}

static int
yc_check_string (const yc_type_t *typep, const char *text, char **canonp,
                 yc_verr_t *errp)
{
    unsigned i;

    if (yc_check_length(typep, yc_utf8_length(text), errp) < 0)
        return -1;

    for (i = 0; i < typep->yt_pat_count; i++) {
        yc_pat_t *ypp = typep->yt_pats[i];
        int rc = xmlRegexpExec(ypp->ypt_re, (const xmlChar *) text);

        if (rc < 0)
            return yc_vfail(errp, "pattern '%s' could not be run",
                            ypp->ypt_text);

        if ((rc == 0) != (ypp->ypt_invert != 0)) {
            errp->yve_msg = ypp->ypt_msg;
            errp->yve_tag = ypp->ypt_tag;
            return yc_vfail(errp, "'%s' %s pattern '%s'", text,
                            ypp->ypt_invert ? "matches the inverted"
                            : "does not match", ypp->ypt_text);
        }
    }

    *canonp = strdup(text);
    return 0;
}

static int
yc_check_binary (const yc_type_t *typep, const char *text, char **canonp,
                 yc_verr_t *errp)
{
    size_t len = strlen(text), pad = 0, i;
    static const char *alpha =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    if (len % 4)
        return yc_vfail(errp, "binary value is not a multiple of 4 "
                        "characters");

    for (i = 0; i < len; i++) {
        if (text[i] == '=') {
            pad = len - i;
            break;
        }
        if (strchr(alpha, text[i]) == NULL)
            return yc_vfail(errp, "binary value has the invalid character "
                            "'%c'", text[i]);
    }

    if (pad > 2)
        return yc_vfail(errp, "binary value has too much padding");
    for (i = len - pad; i < len; i++)
        if (text[i] != '=')
            return yc_vfail(errp, "binary value has data after padding");

    /* The unused bits of the last character must be zero */
    if (pad) {
        const char *cp = strchr(alpha, text[len - pad - 1]);
        unsigned bits = (unsigned) (cp - alpha);

        if ((pad == 1 && (bits & 0x3)) || (pad == 2 && (bits & 0xf)))
            return yc_vfail(errp, "binary value has non-zero padding bits");
    }

    if (yc_check_length(typep, len / 4 * 3 - pad, errp) < 0)
        return -1;

    *canonp = strdup(text);
    return 0;
}

static int
yc_bit_cmp (const void *ap, const void *bp)
{
    const yc_enum_t *a = *(yc_enum_t * const *) ap;
    const yc_enum_t *b = *(yc_enum_t * const *) bp;

    if (a->yen_value == b->yen_value)
        return 0;
    return a->yen_value < b->yen_value ? -1 : 1;
}

static int
yc_check_bits (const yc_type_t *typep, const char *text, char **canonp,
               yc_verr_t *errp)
{
    const char *cp = text;
    yc_enum_t **found = calloc(typep->yt_enum_count + 1, sizeof(*found));
    unsigned count = 0, i;
    size_t clen = 1;
    char *out;
    int rc = 0;

    if (found == NULL)
        return yc_vfail(errp, "out of memory");

    while (*cp) {
        const char *ep;
        char word[256];
        size_t wlen;
        yc_enum_t *yep;

        while (isspace((unsigned char) *cp))
            cp += 1;
        if (*cp == '\0')
            break;

        for (ep = cp; *ep && !isspace((unsigned char) *ep); ep++)
            continue;
        wlen = ep - cp;
        if (wlen >= sizeof(word))
            wlen = sizeof(word) - 1;
        memcpy(word, cp, wlen);
        word[wlen] = '\0';
        cp = ep;

        yep = yc_enum_find(typep, word);
        if (yep == NULL) {
            rc = yc_vfail(errp, "'%s' is not a bit of this type", word);
            goto done;
        }
        if (yep->yen_disabled) {
            rc = yc_vfail(errp, "bit '%s' is disabled by an if-feature",
                          word);
            goto done;
        }
        for (i = 0; i < count; i++)
            if (found[i] == yep) {
                rc = yc_vfail(errp, "bit '%s' is repeated", word);
                goto done;
            }

        found[count++] = yep;
        clen += strlen(word) + 1;
    }

    qsort(found, count, sizeof(*found), yc_bit_cmp);

    out = malloc(clen);
    if (out == NULL) {
        rc = yc_vfail(errp, "out of memory");
        goto done;
    }

    out[0] = '\0';
    for (i = 0; i < count; i++) {
        if (i)
            strcat(out, " ");
        strcat(out, found[i]->yen_name);
    }
    *canonp = out;

 done:
    free(found);
    return rc;
}

static int
yc_check_enum (const yc_type_t *typep, const char *text, char **canonp,
               yc_verr_t *errp)
{
    yc_enum_t *yep = yc_enum_find(typep, text);

    if (yep == NULL)
        return yc_vfail(errp, "'%s' is not an enum of this type", text);
    if (yep->yen_disabled)
        return yc_vfail(errp, "enum '%s' is disabled by an if-feature",
                        text);

    *canonp = strdup(text);
    return 0;
}

static int
yc_check_identityref (const yc_type_t *typep, const char *text,
                      const yc_vctx_t *ctxp, char **canonp, yc_verr_t *errp)
{
    const char *colon = strchr(text, ':');
    const char *name = colon ? colon + 1 : text;
    char pfx[128] = "";
    yc_modinfo_t *mip;
    yc_def_t *ydp;
    unsigned i;
    char *out;
    size_t len;

    if (colon) {
        size_t plen = colon - text;

        if (plen >= sizeof(pfx))
            plen = sizeof(pfx) - 1;
        memcpy(pfx, text, plen);
        pfx[plen] = '\0';
    }

    mip = ctxp->yv_prefix ? ctxp->yv_prefix(ctxp->yv_ctx,
                                            colon ? pfx : NULL) : NULL;
    if (mip == NULL) {
        if (colon)
            return yc_vfail(errp, "unknown prefix '%s' in '%s'", pfx, text);
        return yc_vfail(errp, "'%s' has no prefix and there is no default "
                        "namespace", text);
    }

    ydp = yc_defs_find(ctxp->yv_defs, mip, YDK_IDENTITY, name);
    if (ydp == NULL)
        return yc_vfail(errp, "identity '%s' is not defined in module '%s'",
                        name, yc_defs_family(mip)->ymi_name);
    if (!ydp->yd_enabled)
        return yc_vfail(errp, "identity '%s' is disabled by an if-feature",
                        text);

    for (i = 0; i < typep->yt_base_count; i++)
        if (!yc_defs_derived(typep->yt_bases[i], ydp, FALSE))
            return yc_vfail(errp, "identity '%s' is not derived from '%s:%s'",
                            text, yc_defs_family(typep->yt_bases[i]->yd_mod)
                            ->ymi_name, typep->yt_bases[i]->yd_name);

    len = strlen(yc_defs_family(mip)->ymi_name) + strlen(name) + 2;
    out = malloc(len);
    if (out) {
        snprintf(out, len, "%s:%s", yc_defs_family(mip)->ymi_name, name);
        *canonp = out;
    }
    return 0;
}

/*
 * Instance-identifier syntax: ("/" [prefix ":"] name predicate*)+
 * where a predicate is "[" (name | "." ) "=" quoted "]" or "[" digits
 * "]".  Prefixes must resolve; the nodes are not looked up.
 */
static const char *
yc_iid_skip (const char *cp)
{
    while (isspace((unsigned char) *cp))
        cp += 1;
    return cp;
}

static int
yc_iid_is_start (int ch)
{
    return isalpha(ch) || ch == '_';
}

static int
yc_iid_is_char (int ch)
{
    return isalnum(ch) || ch == '_' || ch == '-' || ch == '.';
}

/* Parse "[prefix:]name" and check the prefix; return the end or NULL */
static const char *
yc_iid_name (const char *cp, const yc_vctx_t *ctxp, yc_verr_t *errp)
{
    const char *start = cp, *colon = NULL;
    char pfx[128];

    if (!yc_iid_is_start((unsigned char) *cp)) {
        yc_vfail(errp, "node name expected at '%.20s'", cp);
        return NULL;
    }

    while (yc_iid_is_char((unsigned char) *cp)
           || (*cp == ':' && colon == NULL)) {
        if (*cp == ':')
            colon = cp;
        cp += 1;
    }

    if (colon) {
        size_t plen = colon - start;

        if (plen >= sizeof(pfx) || !yc_iid_is_start((unsigned char) colon[1])) {
            yc_vfail(errp, "bad node name at '%.20s'", start);
            return NULL;
        }
        memcpy(pfx, start, plen);
        pfx[plen] = '\0';
    }

    if (ctxp->yv_prefix == NULL
            || ctxp->yv_prefix(ctxp->yv_ctx, colon ? pfx : NULL) == NULL) {
        if (colon)
            yc_vfail(errp, "unknown prefix '%s'", pfx);
        else
            yc_vfail(errp, "node '%.20s' has no prefix and there is no "
                     "default namespace", start);
        return NULL;
    }

    return cp;
}

static int
yc_check_instance_id (const char *text, const yc_vctx_t *ctxp, char **canonp,
                      yc_verr_t *errp)
{
    const char *cp = text;

    if (*cp != '/')
        return yc_vfail(errp, "instance-identifier must start with '/'");

    while (*cp == '/') {
        cp = yc_iid_name(cp + 1, ctxp, errp);
        if (cp == NULL)
            return -1;

        while (*cp == '[') {
            cp = yc_iid_skip(cp + 1);

            if (isdigit((unsigned char) *cp)) {
                while (isdigit((unsigned char) *cp))
                    cp += 1;

            } else {
                if (*cp == '.')
                    cp += 1;
                else {
                    cp = yc_iid_name(cp, ctxp, errp);
                    if (cp == NULL)
                        return -1;
                }

                cp = yc_iid_skip(cp);
                if (*cp != '=')
                    return yc_vfail(errp, "'=' expected in predicate at "
                                    "'%.20s'", cp);
                cp = yc_iid_skip(cp + 1);

                if (*cp != '"' && *cp != '\'')
                    return yc_vfail(errp, "quoted value expected in "
                                    "predicate at '%.20s'", cp);
                char quote = *cp++;

                while (*cp && *cp != quote)
                    cp += 1;
                if (*cp == '\0')
                    return yc_vfail(errp, "unterminated value in predicate");
                cp += 1;
            }

            cp = yc_iid_skip(cp);
            if (*cp != ']')
                return yc_vfail(errp, "']' expected at '%.20s'", cp);
            cp += 1;
        }
    }

    if (*cp)
        return yc_vfail(errp, "unexpected '%.20s' in instance-identifier",
                        cp);

    *canonp = strdup(text);
    return 0;
}

static int
yc_check_union (const yc_type_t *typep, const char *text,
                const yc_vctx_t *ctxp, char **canonp, yc_verr_t *errp)
{
    unsigned i;

    for (i = 0; i < typep->yt_member_count; i++) {
        yc_verr_t sub;

        memset(&sub, 0, sizeof(sub));
        if (yc_value_check(typep->yt_members[i], text, ctxp, canonp,
                           &sub) == 0)
            return 0;
    }

    return yc_vfail(errp, "'%s' matches no member of the union", text);
}

int
yc_value_check (const yc_type_t *typep, const char *text,
                const yc_vctx_t *ctxp, char **canonp, yc_verr_t *errp)
{
    char *canon = NULL;
    yc_verr_t local;
    int rc;

    if (errp == NULL)
        errp = &local;
    errp->yve_reason[0] = '\0';
    errp->yve_msg = errp->yve_tag = NULL;

    switch (typep->yt_bt) {
    case YC_BT_INT8:
    case YC_BT_INT16:
    case YC_BT_INT32:
    case YC_BT_INT64:
    case YC_BT_UINT8:
    case YC_BT_UINT16:
    case YC_BT_UINT32:
    case YC_BT_UINT64:
        rc = yc_check_integer(typep, text, ctxp, &canon, errp);
        break;

    case YC_BT_DECIMAL64:
        rc = yc_check_decimal(typep, text, &canon, errp);
        break;

    case YC_BT_STRING:
        rc = yc_check_string(typep, text, &canon, errp);
        break;

    case YC_BT_BINARY:
        rc = yc_check_binary(typep, text, &canon, errp);
        break;

    case YC_BT_BITS:
        rc = yc_check_bits(typep, text, &canon, errp);
        break;

    case YC_BT_ENUMERATION:
        rc = yc_check_enum(typep, text, &canon, errp);
        break;

    case YC_BT_BOOLEAN:
        if (strcmp(text, "true") == 0 || strcmp(text, "false") == 0) {
            canon = strdup(text);
            rc = 0;
        } else
            rc = yc_vfail(errp, "'%s' is not 'true' or 'false'", text);
        break;

    case YC_BT_EMPTY:
        if (*text == '\0') {
            canon = strdup("");
            rc = 0;
        } else
            rc = yc_vfail(errp, "an empty value cannot have content");
        break;

    case YC_BT_IDENTITYREF:
        if (ctxp->yv_ident)
            rc = ctxp->yv_ident(ctxp->yv_ctx, typep, text, &canon, errp);
        else
            rc = yc_check_identityref(typep, text, ctxp, &canon, errp);
        break;

    case YC_BT_INSTANCE_ID:
        rc = yc_check_instance_id(text, ctxp, &canon, errp);
        break;

    case YC_BT_LEAFREF:
        canon = strdup(text);
        rc = 0;
        break;

    case YC_BT_UNION:
        rc = yc_check_union(typep, text, ctxp, &canon, errp);
        break;

    default:
        rc = yc_vfail(errp, "unknown type");
        break;
    }

    if (rc < 0 || canonp == NULL)
        free(canon);
    else
        *canonp = canon;

    return rc;
}

/* Resolve prefixes as the statements of one file do */
static yc_modinfo_t *
yc_vctx_module_prefix (void *ctx, const char *prefix)
{
    yc_modinfo_t *mip = ctx;

    if (prefix == NULL)
        return yc_defs_family(mip);
    return yc_load_prefix_mod(mip, prefix);
}

void
yc_vctx_module (yc_modset_t *msp, yc_modinfo_t *mip, yc_vctx_t *ctxp)
{
    memset(ctxp, 0, sizeof(*ctxp));
    ctxp->yv_defs = msp->yms_defs;
    ctxp->yv_prefix = yc_vctx_module_prefix;
    ctxp->yv_ctx = mip;
}

/*
 * The driver.  Every type statement is built; typedef, leaf and
 * leaf-list defaults are checked with the rules of statements.
 */
static void
yc_types_default_check (yc_typeset_t *tsp, yc_modinfo_t *mip,
                        yc_stmt_id_t id)
{
    yc_db_t *dbp = tsp->tms_db;
    yc_stmt_t *ysp = yc_stmt_addr(dbp, id);
    yc_stmt_id_t tid, did;
    yc_type_t *typep;
    yc_vctx_t ctx;

    if (ysp->ys_kw != YC_KW_TYPEDEF && ysp->ys_kw != YC_KW_LEAF
            && ysp->ys_kw != YC_KW_LEAF_LIST)
        return;

    tid = yc_child_first(dbp, id, YC_KW_TYPE);
    if (yc_stmt_id_is_null(tid))
        return;

    typep = yc_types_by_stmt(tsp, tid);
    if (typep == NULL || (typep->yt_flags & YTF_BAD))
        return;

    yc_vctx_module(tsp->tms_msp, mip, &ctx);
    ctx.yv_flags = YVF_STMT;

    for (did = yc_child_first(dbp, id, YC_KW_DEFAULT);
            !yc_stmt_id_is_null(did);
            did = yc_child_next(dbp, yc_sibling_after(dbp, did),
                                YC_KW_DEFAULT)) {
        const char *arg = yc_stmt_arg(dbp, yc_stmt_addr(dbp, did));
        yc_verr_t err;

        if (arg == NULL)
            continue;

        if (yc_value_check(typep, arg, &ctx, NULL, &err) < 0)
            yc_load_diag(mip, YC_DIAG_ERROR, dbp, did,
                         "default '%s' is not valid: %s", arg,
                         err.yve_reason);
    }
}

static void
yc_types_walk (yc_typeset_t *tsp, yc_modinfo_t *mip, yc_stmt_id_t id)
{
    yc_db_t *dbp = tsp->tms_db;

    for (; !yc_stmt_id_is_null(id); id = yc_stmt_addr(dbp, id)->ys_next) {
        yc_stmt_t *ysp = yc_stmt_addr(dbp, id);

        if (ysp->ys_kw == YC_KW_TYPE)
            (void) yc_type_build(tsp, mip, id);

        yc_types_walk(tsp, mip, ysp->ys_child);
    }
}

static void
yc_types_default_walk (yc_typeset_t *tsp, yc_modinfo_t *mip, yc_stmt_id_t id)
{
    yc_db_t *dbp = tsp->tms_db;

    for (; !yc_stmt_id_is_null(id); id = yc_stmt_addr(dbp, id)->ys_next) {
        yc_types_default_check(tsp, mip, id);
        yc_types_default_walk(tsp, mip, yc_stmt_addr(dbp, id)->ys_child);
    }
}

void
yc_types_run (yc_modset_t *msp)
{
    yc_typeset_t *tsp = calloc(1, sizeof(*tsp));
    unsigned i;

    if (tsp == NULL || msp->yms_defs == NULL) {
        free(tsp);
        return;
    }

    msp->yms_types = tsp;
    tsp->tms_msp = msp;
    tsp->tms_defs = msp->yms_defs;
    tsp->tms_db = msp->yms_db;

    for (i = 0; i < msp->yms_count; i++) {
        yc_modinfo_t *mip = msp->yms_mods[i];

        if (!(mip->ymi_flags & YMF_ERROR))
            yc_types_walk(tsp, mip,
                          yc_stmt_addr(tsp->tms_db, mip->ymi_root)->ys_child);
    }

    for (i = 0; i < msp->yms_count; i++) {
        yc_modinfo_t *mip = msp->yms_mods[i];

        if (!(mip->ymi_flags & YMF_ERROR))
            yc_types_default_walk(tsp, mip,
                          yc_stmt_addr(tsp->tms_db, mip->ymi_root)->ys_child);
    }
}

/*
 * Dump (--dump-types): one line for each typedef, leaf and leaf-list
 * of the implemented modules, then the details of its type.
 */
static void
yc_dump_type (const yc_type_t *typep, FILE *fp, int depth)
{
    char lo[64], hi[64];
    unsigned i;
    int is_num = yc_bt_is_number(typep->yt_bt);

    fprintf(fp, "%*s%s", depth * 4 + 8, "", yc_bt_names[typep->yt_bt]);
    if (typep->yt_def)
        fprintf(fp, " (via %s:%s)", yc_defs_family(typep->yt_def->yd_mod)
                ->ymi_name, typep->yt_def->yd_name);
    if (typep->yt_bt == YC_BT_DECIMAL64)
        fprintf(fp, " fraction-digits %u", typep->yt_fdigits);
    fprintf(fp, "\n");

    if (typep->yt_seg_count && (typep->yt_flags & YTF_LIMITED)) {
        fprintf(fp, "%*s%s:", depth * 4 + 12, "",
                is_num ? "range" : "length");
        for (i = 0; i < typep->yt_seg_count; i++) {
            yc_num_fmt(typep->yt_bt, typep->yt_fdigits,
                       &typep->yt_segs[i].ysg_lo, lo, sizeof(lo));
            yc_num_fmt(typep->yt_bt, typep->yt_fdigits,
                       &typep->yt_segs[i].ysg_hi, hi, sizeof(hi));
            fprintf(fp, "%s%s..%s", i ? " | " : " ", lo, hi);
        }
        if (typep->yt_lim_msg)
            fprintf(fp, " error-message \"%s\"", typep->yt_lim_msg);
        if (typep->yt_lim_tag)
            fprintf(fp, " error-app-tag %s", typep->yt_lim_tag);
        fprintf(fp, "\n");
    }

    for (i = 0; i < typep->yt_pat_count; i++)
        fprintf(fp, "%*spattern%s \"%s\"\n", depth * 4 + 12, "",
                typep->yt_pats[i]->ypt_invert ? " (invert)" : "",
                typep->yt_pats[i]->ypt_text);

    for (i = 0; i < typep->yt_enum_count; i++)
        fprintf(fp, "%*s%s %s = %lld%s\n", depth * 4 + 12, "",
                typep->yt_bt == YC_BT_BITS ? "bit" : "enum",
                typep->yt_enums[i].yen_name,
                (long long) typep->yt_enums[i].yen_value,
                typep->yt_enums[i].yen_disabled ? " (disabled)" : "");

    for (i = 0; i < typep->yt_base_count; i++)
        fprintf(fp, "%*sbase %s:%s\n", depth * 4 + 12, "",
                yc_defs_family(typep->yt_bases[i]->yd_mod)->ymi_name,
                typep->yt_bases[i]->yd_name);

    if (typep->yt_path)
        fprintf(fp, "%*spath %s%s\n", depth * 4 + 12, "", typep->yt_path,
                (typep->yt_flags & YTF_REQUIRE_INSTANCE) ? ""
                : " (require-instance false)");
    else if (typep->yt_bt == YC_BT_INSTANCE_ID
             && !(typep->yt_flags & YTF_REQUIRE_INSTANCE))
        fprintf(fp, "%*srequire-instance false\n", depth * 4 + 12, "");

    for (i = 0; i < typep->yt_member_count; i++) {
        fprintf(fp, "%*smember %u:\n", depth * 4 + 12, "", i + 1);
        yc_dump_type(typep->yt_members[i], fp, depth + 2);
    }
}

static void
yc_types_dump_walk (yc_typeset_t *tsp, yc_stmt_id_t id, FILE *fp)
{
    yc_db_t *dbp = tsp->tms_db;

    for (; !yc_stmt_id_is_null(id); id = yc_stmt_addr(dbp, id)->ys_next) {
        yc_stmt_t *ysp = yc_stmt_addr(dbp, id);

        if (ysp->ys_kw == YC_KW_TYPEDEF || ysp->ys_kw == YC_KW_LEAF
                || ysp->ys_kw == YC_KW_LEAF_LIST) {
            yc_stmt_id_t tid = yc_child_first(dbp, id, YC_KW_TYPE);
            yc_type_t *typep = yc_types_by_stmt(tsp, tid);

            fprintf(fp, "    %s %s\n", yc_stmt_keyword(dbp, ysp),
                    yc_stmt_arg(dbp, ysp) ?: "");
            if (typep && !(typep->yt_flags & YTF_BAD))
                yc_dump_type(typep, fp, 0);
            else if (!yc_stmt_id_is_null(tid))
                fprintf(fp, "        (unusable)\n");
        }

        yc_types_dump_walk(tsp, ysp->ys_child, fp);
    }
}

void
yc_types_dump (yc_modset_t *msp, FILE *fp)
{
    yc_typeset_t *tsp = msp->yms_types;
    unsigned i;

    if (tsp == NULL)
        return;

    for (i = 0; i < msp->yms_count; i++) {
        yc_modinfo_t *mip = msp->yms_mods[i];

        if ((mip->ymi_flags & YMF_ERROR)
                || !(mip->ymi_flags & YMF_IMPLEMENTED))
            continue;

        fprintf(fp, "%s %s\n", (mip->ymi_flags & YMF_SUBMODULE)
                ? "submodule" : "module", mip->ymi_name);
        yc_types_dump_walk(tsp, yc_stmt_addr(tsp->tms_db, mip->ymi_root)
                           ->ys_child, fp);
    }
}

/*
 * The test aid: each input line is "name value", where the name is
 * that of a typedef, leaf or leaf-list in an implemented module, and
 * the value is the rest of the line after one space.
 */
static yc_type_t *
yc_types_named (yc_modset_t *msp, const char *name, yc_modinfo_t **modp)
{
    yc_typeset_t *tsp = msp->yms_types;
    yc_db_t *dbp = tsp->tms_db;
    unsigned i;

    for (i = 0; i < msp->yms_count; i++) {
        yc_modinfo_t *mip = msp->yms_mods[i];
        yc_stmt_id_t id;

        if ((mip->ymi_flags & YMF_ERROR)
                || !(mip->ymi_flags & YMF_IMPLEMENTED))
            continue;

        for (id = yc_stmt_addr(dbp, mip->ymi_root)->ys_child;
                !yc_stmt_id_is_null(id);
                id = yc_stmt_addr(dbp, id)->ys_next) {
            yc_stmt_t *ysp = yc_stmt_addr(dbp, id);
            const char *arg = yc_stmt_arg(dbp, ysp);

            if ((ysp->ys_kw == YC_KW_TYPEDEF || ysp->ys_kw == YC_KW_LEAF
                 || ysp->ys_kw == YC_KW_LEAF_LIST)
                    && arg && strcmp(arg, name) == 0) {
                yc_stmt_id_t tid = yc_child_first(dbp, id, YC_KW_TYPE);

                *modp = mip;
                return yc_types_by_stmt(tsp, tid);
            }
        }
    }

    return NULL;
}

void
yc_types_check_file (yc_modset_t *msp, FILE *in, FILE *out)
{
    char line[1024];

    if (msp->yms_types == NULL)
        return;

    while (fgets(line, sizeof(line), in)) {
        size_t len = strlen(line);
        char *name = line, *value, *canon = NULL;
        yc_modinfo_t *mip = NULL;
        yc_type_t *typep;
        yc_vctx_t ctx;
        yc_verr_t err;
        int stmt = FALSE;

        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = '\0';
        if (len == 0 || line[0] == '#')
            continue;

        if (*name == '!') {
            stmt = TRUE;
            name += 1;
        }

        value = strchr(name, ' ');
        if (value)
            *value++ = '\0';
        else
            value = name + strlen(name);

        typep = yc_types_named(msp, name, &mip);
        if (typep == NULL || (typep->yt_flags & YTF_BAD)) {
            fprintf(out, "%s: no usable type\n", name);
            continue;
        }

        yc_vctx_module(msp, mip, &ctx);
        if (stmt)
            ctx.yv_flags |= YVF_STMT;

        if (yc_value_check(typep, value, &ctx, &canon, &err) == 0)
            fprintf(out, "%s '%s': ok '%s'\n", name, value, canon);
        else
            fprintf(out, "%s '%s': invalid: %s%s%s%s%s\n", name, value,
                    err.yve_reason, err.yve_msg ? " [message: " : "",
                    err.yve_msg ?: "", err.yve_msg ? "]" : "",
                    err.yve_tag ? " [tag set]" : "");
        if (err.yve_tag && yc_value_check(typep, value, &ctx, NULL, &err) < 0)
            fprintf(out, "    error-app-tag %s\n", err.yve_tag);
        free(canon);
    }
}
