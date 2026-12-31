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
 * The YANG keyword table: for each keyword, its argument kind, the
 * version that introduced it, and the substatements it may hold with
 * their cardinality.  The entries follow the order of RFC 7950
 * section 14 (and the 1.0 grammar of RFC 6020 section 12), so the
 * table can be reviewed against it.
 *
 * Substatements that RFC 7950 allows only in 1.1 carry YKSF_V11;
 * ones that may repeat in 1.1 but not in 1.0 carry YKSF_ONCE10.
 * Extension statements are allowed anywhere and are not listed.
 */

#include <stdlib.h>
#include <string.h>

#include "slaxconfig.h"
#include "yc_int.h"

#define V10 YC_VERSION_1_0
#define V11 YC_VERSION_1_1

/* One substatement entry */
#define S(kw, card) { YC_KW_##kw, YC_CARD_##card, 0 }
#define S11(kw, card) { YC_KW_##kw, YC_CARD_##card, YKSF_V11 }
#define S10ONCE(kw) { YC_KW_##kw, YC_CARD_ANY, YKSF_ONCE10 }
#define SEND { YC_KW_NONE, 0, 0 }

/* Groups of substatements that recur */
#define STATUS_DESC_REF \
    S(STATUS, OPT), S(DESCRIPTION, OPT), S(REFERENCE, OPT)

#define ERROR_DESC_REF \
    S(ERROR_MESSAGE, OPT), S(ERROR_APP_TAG, OPT), \
    S(DESCRIPTION, OPT), S(REFERENCE, OPT)

#define DATA_DEFS \
    S(CONTAINER, ANY), S(LEAF, ANY), S(LEAF_LIST, ANY), S(LIST, ANY), \
    S(CHOICE, ANY), S11(ANYDATA, ANY), S(ANYXML, ANY), S(USES, ANY)

#define TYPEDEF_GROUPING S(TYPEDEF, ANY), S(GROUPING, ANY)

#define ACTION_NOTIF S11(ACTION, ANY), S11(NOTIFICATION, ANY)

/* The statements all of module and submodule share after the header */
#define MODULE_BODY \
    S(IMPORT, ANY), S(INCLUDE, ANY), \
    S(ORGANIZATION, OPT), S(CONTACT, OPT), S(DESCRIPTION, OPT), \
    S(REFERENCE, OPT), S(REVISION, ANY), \
    S(EXTENSION, ANY), S(FEATURE, ANY), S(IDENTITY, ANY), \
    S(TYPEDEF, ANY), S(GROUPING, ANY), DATA_DEFS, S(AUGMENT, ANY), \
    S(RPC, ANY), S(NOTIFICATION, ANY), S(DEVIATION, ANY)

static const yc_kw_sub_t yc_subs_module[] = {
    S(YANG_VERSION, OPT), S(NAMESPACE, ONE), S(PREFIX, ONE),
    MODULE_BODY, SEND
};

static const yc_kw_sub_t yc_subs_submodule[] = {
    S(YANG_VERSION, OPT), S(BELONGS_TO, ONE),
    MODULE_BODY, SEND
};

static const yc_kw_sub_t yc_subs_import[] = {
    S(PREFIX, ONE), S(REVISION_DATE, OPT),
    S11(DESCRIPTION, OPT), S11(REFERENCE, OPT), SEND
};

static const yc_kw_sub_t yc_subs_include[] = {
    S(REVISION_DATE, OPT),
    S11(DESCRIPTION, OPT), S11(REFERENCE, OPT), SEND
};

static const yc_kw_sub_t yc_subs_belongs_to[] = {
    S(PREFIX, ONE), SEND
};

static const yc_kw_sub_t yc_subs_revision[] = {
    S(DESCRIPTION, OPT), S(REFERENCE, OPT), SEND
};

static const yc_kw_sub_t yc_subs_extension[] = {
    S(ARGUMENT, OPT), STATUS_DESC_REF, SEND
};

static const yc_kw_sub_t yc_subs_argument[] = {
    S(YIN_ELEMENT, OPT), SEND
};

static const yc_kw_sub_t yc_subs_identity[] = {
    S11(IF_FEATURE, ANY), S10ONCE(BASE), STATUS_DESC_REF, SEND
};

static const yc_kw_sub_t yc_subs_feature[] = {
    S(IF_FEATURE, ANY), STATUS_DESC_REF, SEND
};

static const yc_kw_sub_t yc_subs_typedef[] = {
    S(TYPE, ONE), S(UNITS, OPT), S(DEFAULT, OPT), STATUS_DESC_REF, SEND
};

/*
 * Which of these a particular built-in type accepts is checked when
 * types are resolved.
 */
static const yc_kw_sub_t yc_subs_type[] = {
    S(FRACTION_DIGITS, OPT), S(RANGE, OPT), S(LENGTH, OPT),
    S(PATTERN, ANY), S(ENUM, ANY), S(BIT, ANY), S(PATH, OPT),
    S(REQUIRE_INSTANCE, OPT), S(BASE, ANY), S(TYPE, ANY), SEND
};

static const yc_kw_sub_t yc_subs_range[] = {
    ERROR_DESC_REF, SEND
};

static const yc_kw_sub_t yc_subs_pattern[] = {
    S11(MODIFIER, OPT), ERROR_DESC_REF, SEND
};

static const yc_kw_sub_t yc_subs_enum[] = {
    S11(IF_FEATURE, ANY), S(VALUE, OPT), STATUS_DESC_REF, SEND
};

static const yc_kw_sub_t yc_subs_bit[] = {
    S11(IF_FEATURE, ANY), S(POSITION, OPT), STATUS_DESC_REF, SEND
};

static const yc_kw_sub_t yc_subs_must[] = {
    ERROR_DESC_REF, SEND
};

static const yc_kw_sub_t yc_subs_grouping[] = {
    STATUS_DESC_REF, TYPEDEF_GROUPING, DATA_DEFS, ACTION_NOTIF, SEND
};

static const yc_kw_sub_t yc_subs_container[] = {
    S(WHEN, OPT), S(IF_FEATURE, ANY), S(MUST, ANY), S(PRESENCE, OPT),
    S(CONFIG, OPT), STATUS_DESC_REF, TYPEDEF_GROUPING, DATA_DEFS,
    ACTION_NOTIF, SEND
};

static const yc_kw_sub_t yc_subs_leaf[] = {
    S(WHEN, OPT), S(IF_FEATURE, ANY), S(TYPE, ONE), S(UNITS, OPT),
    S(MUST, ANY), S(DEFAULT, OPT), S(CONFIG, OPT), S(MANDATORY, OPT),
    STATUS_DESC_REF, SEND
};

static const yc_kw_sub_t yc_subs_leaf_list[] = {
    S(WHEN, OPT), S(IF_FEATURE, ANY), S(TYPE, ONE), S(UNITS, OPT),
    S(MUST, ANY), S11(DEFAULT, ANY), S(CONFIG, OPT),
    S(MIN_ELEMENTS, OPT), S(MAX_ELEMENTS, OPT), S(ORDERED_BY, OPT),
    STATUS_DESC_REF, SEND
};

static const yc_kw_sub_t yc_subs_list[] = {
    S(WHEN, OPT), S(IF_FEATURE, ANY), S(MUST, ANY), S(KEY, OPT),
    S(UNIQUE, ANY), S(CONFIG, OPT), S(MIN_ELEMENTS, OPT),
    S(MAX_ELEMENTS, OPT), S(ORDERED_BY, OPT), STATUS_DESC_REF,
    TYPEDEF_GROUPING, DATA_DEFS, ACTION_NOTIF, SEND
};

/* A choice holds cases, or the short form of one (no "uses") */
static const yc_kw_sub_t yc_subs_choice[] = {
    S(WHEN, OPT), S(IF_FEATURE, ANY), S(DEFAULT, OPT), S(CONFIG, OPT),
    S(MANDATORY, OPT), STATUS_DESC_REF,
    S(CONTAINER, ANY), S(LEAF, ANY), S(LEAF_LIST, ANY), S(LIST, ANY),
    S11(ANYDATA, ANY), S(ANYXML, ANY), S(CHOICE, ANY), S(CASE, ANY), SEND
};

static const yc_kw_sub_t yc_subs_case[] = {
    S(WHEN, OPT), S(IF_FEATURE, ANY), STATUS_DESC_REF, DATA_DEFS, SEND
};

static const yc_kw_sub_t yc_subs_any[] = {
    S(WHEN, OPT), S(IF_FEATURE, ANY), S(MUST, ANY), S(CONFIG, OPT),
    S(MANDATORY, OPT), STATUS_DESC_REF, SEND
};

static const yc_kw_sub_t yc_subs_uses[] = {
    S(WHEN, OPT), S(IF_FEATURE, ANY), STATUS_DESC_REF,
    S(REFINE, ANY), S(AUGMENT, ANY), SEND
};

static const yc_kw_sub_t yc_subs_refine[] = {
    S(IF_FEATURE, ANY), S(MUST, ANY), S(PRESENCE, OPT), S(DEFAULT, ANY),
    S(CONFIG, OPT), S(MANDATORY, OPT), S(MIN_ELEMENTS, OPT),
    S(MAX_ELEMENTS, OPT), S(DESCRIPTION, OPT), S(REFERENCE, OPT), SEND
};

/* Both the top-level augment and the one inside "uses" */
static const yc_kw_sub_t yc_subs_augment[] = {
    S(WHEN, OPT), S(IF_FEATURE, ANY), STATUS_DESC_REF,
    DATA_DEFS, S(CASE, ANY), ACTION_NOTIF, SEND
};

static const yc_kw_sub_t yc_subs_when[] = {
    S(DESCRIPTION, OPT), S(REFERENCE, OPT), SEND
};

static const yc_kw_sub_t yc_subs_rpc[] = {
    S(IF_FEATURE, ANY), STATUS_DESC_REF, TYPEDEF_GROUPING,
    S(INPUT, OPT), S(OUTPUT, OPT), SEND
};

static const yc_kw_sub_t yc_subs_input[] = {
    S11(MUST, ANY), TYPEDEF_GROUPING, DATA_DEFS, SEND
};

static const yc_kw_sub_t yc_subs_notification[] = {
    S(IF_FEATURE, ANY), S11(MUST, ANY), STATUS_DESC_REF,
    TYPEDEF_GROUPING, DATA_DEFS, SEND
};

static const yc_kw_sub_t yc_subs_deviation[] = {
    S(DESCRIPTION, OPT), S(REFERENCE, OPT), S(DEVIATE, PLUS), SEND
};

/*
 * Which of these a deviate accepts depends on its argument; see
 * yc_grammar.c.  In 1.0 "default" is single even for leaf-lists.
 */
static const yc_kw_sub_t yc_subs_deviate[] = {
    S(TYPE, OPT), S(UNITS, OPT), S(MUST, ANY), S(UNIQUE, ANY),
    S10ONCE(DEFAULT), S(CONFIG, OPT), S(MANDATORY, OPT),
    S(MIN_ELEMENTS, OPT), S(MAX_ELEMENTS, OPT), SEND
};

/* Entry for a keyword; the group is for children of a module */
#define K(kw, name, arg, ver, group, subs) \
    [YC_KW_##kw] = { name, YC_KW_##kw, YC_AK_##arg, ver, \
                     YC_GROUP_##group, subs }

static const yc_kw_info_t yc_kw_table[YC_KW_MAX] = {
    K(MODULE, "module", IDENT, V10, NONE, yc_subs_module),
    K(SUBMODULE, "submodule", IDENT, V10, NONE, yc_subs_submodule),
    K(YANG_VERSION, "yang-version", VERSION, V10, HEADER, NULL),
    K(IMPORT, "import", IDENT, V10, LINKAGE, yc_subs_import),
    K(INCLUDE, "include", IDENT, V10, LINKAGE, yc_subs_include),
    K(NAMESPACE, "namespace", URI, V10, HEADER, NULL),
    K(PREFIX, "prefix", PREFIX, V10, HEADER, NULL),
    K(BELONGS_TO, "belongs-to", IDENT, V10, HEADER, yc_subs_belongs_to),
    K(ORGANIZATION, "organization", STRING, V10, META, NULL),
    K(CONTACT, "contact", STRING, V10, META, NULL),
    K(DESCRIPTION, "description", STRING, V10, META, NULL),
    K(REFERENCE, "reference", STRING, V10, META, NULL),
    K(UNITS, "units", STRING, V10, NONE, NULL),
    K(REVISION, "revision", DATE, V10, REVISION, yc_subs_revision),
    K(REVISION_DATE, "revision-date", DATE, V10, NONE, NULL),
    K(EXTENSION, "extension", IDENT, V10, BODY, yc_subs_extension),
    K(ARGUMENT, "argument", IDENT, V10, NONE, yc_subs_argument),
    K(YIN_ELEMENT, "yin-element", BOOL, V10, NONE, NULL),
    K(IDENTITY, "identity", IDENT, V10, BODY, yc_subs_identity),
    K(BASE, "base", IDREF, V10, NONE, NULL),
    K(FEATURE, "feature", IDENT, V10, BODY, yc_subs_feature),
    K(IF_FEATURE, "if-feature", IF_FEATURE, V10, NONE, NULL),
    K(TYPEDEF, "typedef", IDENT, V10, BODY, yc_subs_typedef),
    K(TYPE, "type", IDREF, V10, NONE, yc_subs_type),
    K(RANGE, "range", RANGE, V10, NONE, yc_subs_range),
    K(FRACTION_DIGITS, "fraction-digits", FRACTION, V10, NONE, NULL),
    K(LENGTH, "length", LENGTH, V10, NONE, yc_subs_range),
    K(PATTERN, "pattern", STRING, V10, NONE, yc_subs_pattern),
    K(MODIFIER, "modifier", MODIFIER, V11, NONE, NULL),
    K(DEFAULT, "default", STRING, V10, NONE, NULL),
    K(ENUM, "enum", ENUM_NAME, V10, NONE, yc_subs_enum),
    K(BIT, "bit", IDENT, V10, NONE, yc_subs_bit),
    K(POSITION, "position", POSITION, V10, NONE, NULL),
    K(VALUE, "value", INTEGER, V10, NONE, NULL),
    K(PATH, "path", PATH, V10, NONE, NULL),
    K(REQUIRE_INSTANCE, "require-instance", BOOL, V10, NONE, NULL),
    K(STATUS, "status", STATUS, V10, NONE, NULL),
    K(CONFIG, "config", BOOL, V10, NONE, NULL),
    K(MANDATORY, "mandatory", BOOL, V10, NONE, NULL),
    K(PRESENCE, "presence", STRING, V10, NONE, NULL),
    K(ORDERED_BY, "ordered-by", ORDERED_BY, V10, NONE, NULL),
    K(MUST, "must", STRING, V10, NONE, yc_subs_must),
    K(ERROR_MESSAGE, "error-message", STRING, V10, NONE, NULL),
    K(ERROR_APP_TAG, "error-app-tag", STRING, V10, NONE, NULL),
    K(MIN_ELEMENTS, "min-elements", MIN_VALUE, V10, NONE, NULL),
    K(MAX_ELEMENTS, "max-elements", MAX_VALUE, V10, NONE, NULL),
    K(GROUPING, "grouping", IDENT, V10, BODY, yc_subs_grouping),
    K(CONTAINER, "container", IDENT, V10, BODY, yc_subs_container),
    K(LEAF, "leaf", IDENT, V10, BODY, yc_subs_leaf),
    K(LEAF_LIST, "leaf-list", IDENT, V10, BODY, yc_subs_leaf_list),
    K(LIST, "list", IDENT, V10, BODY, yc_subs_list),
    K(KEY, "key", KEY, V10, NONE, NULL),
    K(UNIQUE, "unique", UNIQUE, V10, NONE, NULL),
    K(CHOICE, "choice", IDENT, V10, BODY, yc_subs_choice),
    K(CASE, "case", IDENT, V10, NONE, yc_subs_case),
    K(ANYDATA, "anydata", IDENT, V11, BODY, yc_subs_any),
    K(ANYXML, "anyxml", IDENT, V10, BODY, yc_subs_any),
    K(USES, "uses", IDREF, V10, BODY, yc_subs_uses),
    K(REFINE, "refine", DESC_NODEID, V10, NONE, yc_subs_refine),
    K(AUGMENT, "augment", AUGMENT, V10, BODY, yc_subs_augment),
    K(WHEN, "when", STRING, V10, NONE, yc_subs_when),
    K(RPC, "rpc", IDENT, V10, BODY, yc_subs_rpc),
    K(ACTION, "action", IDENT, V11, NONE, yc_subs_rpc),
    K(INPUT, "input", NONE, V10, NONE, yc_subs_input),
    K(OUTPUT, "output", NONE, V10, NONE, yc_subs_input),
    K(NOTIFICATION, "notification", IDENT, V10, BODY,
      yc_subs_notification),
    K(DEVIATION, "deviation", ABS_NODEID, V10, BODY, yc_subs_deviation),
    K(DEVIATE, "deviate", DEVIATE, V10, NONE, yc_subs_deviate),
};

/* The table's indices, sorted by keyword text, for lookup by name */
static uint8_t yc_kw_sorted[YC_KW_MAX];
static unsigned yc_kw_sorted_count;

static int
yc_kw_compare_index (const void *vap, const void *vbp)
{
    const yc_kw_info_t *ap = &yc_kw_table[*(const uint8_t *) vap];
    const yc_kw_info_t *bp = &yc_kw_table[*(const uint8_t *) vbp];

    return strcmp(ap->yki_name, bp->yki_name);
}

static void
yc_kw_sort (void)
{
    unsigned kw;

    for (kw = 0; kw < YC_KW_MAX; kw++)
        if (yc_kw_table[kw].yki_name)
            yc_kw_sorted[yc_kw_sorted_count++] = kw;

    qsort(yc_kw_sorted, yc_kw_sorted_count, sizeof(yc_kw_sorted[0]),
          yc_kw_compare_index);
}

const yc_kw_info_t *
yc_kw_info (unsigned kw)
{
    if (kw >= YC_KW_MAX || yc_kw_table[kw].yki_name == NULL)
        return NULL;
    return &yc_kw_table[kw];
}

const yc_kw_info_t *
yc_kw_lookup (const char *name)
{
    unsigned lo = 0, hi;

    if (yc_kw_sorted_count == 0)
        yc_kw_sort();

    hi = yc_kw_sorted_count;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        const yc_kw_info_t *ykp = &yc_kw_table[yc_kw_sorted[mid]];
        int cmp = strcmp(name, ykp->yki_name);

        if (cmp == 0)
            return ykp;
        if (cmp < 0)
            hi = mid;
        else
            lo = mid + 1;
    }

    return NULL;
}
