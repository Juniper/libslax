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
 * The layout of compiled code in parrotdb pools: ops, body
 * instructions, rules, rule states, and the apply and mode index
 * entries.  These are data: a compiled stylesheet's shape, stored
 * like a tree.  What the type and flag fields mean (opcode numbers,
 * instruction types, rule actions, flag bits) belongs to the
 * engine, in pin_exec.h, pin_body.h and pin_rules.h.
 */

#ifndef LIBSLAX_NUS_CODE_H
#define LIBSLAX_NUS_CODE_H

#include <stdint.h>
#include <parrotdb/pacommon.h>
#include <parrotdb/pafixed.h>
#include <parrotdb/pabitmap.h>
#include <libnus/nus_common.h>
#include <libnus/nus_node.h>
#include <libnus/nus_srcfile.h>

/* Generated typed atoms (wrapping pa_fixed_atom_t) for each pool's ids */
#include "gen/nus_op_id_gen.h"
#include "gen/nus_body_instr_id_gen.h"
#include "gen/nus_rule_id_gen.h"
#include "gen/nus_rstate_id_gen.h"
#include "gen/nus_apply_id_gen.h"

typedef uint16_t nus_op_type_t;	/* Opcode (PIN_OP_*, in pin_exec.h) */

/*
 * Compiled op node (stored in prb_ops pa_fixed pool)
 */

typedef struct nus_op_s {
    nus_op_id_t    nop_next;      /* Next op in sequence; null = end of list */
    nus_op_id_t    nop_alt;       /* Branch target: IF false / GOTO / join */
    nus_op_type_t  nop_type;      /* Opcode -- index into pin_op_table[] */
    uint16_t       nop_count;     /* CALL: number of preceding WITH_PARAM ops;
				    FOR_EACH, COPY_OF: 1 = pop the selection;
				    APPLY: PIN_APPLY_* and param count;
				    ELEMENT_OPEN, EMIT_ATTRIB: PIN_NS_PUSHED */
    nus_name_id_t  nop_name;      /* Primary operand: tag / attr / string atom */
    nus_name_id_t  nop_name2;     /* Secondary operand (e.g. attribute value);
				    EMIT_ATTRIB: the prefix's uri */
    nus_name_id_t  nop_prefix;    /* EMIT_OPEN, EMIT_ATTRIB: name's prefix */
    nus_srcloc_t   nop_src;       /* Where in the script it came from */
} nus_op_t;

typedef uint8_t nus_body_instr_type_t; /* BIA_*, in pin_body.h */

/*
 * A single compiled body instruction.
 * Instructions form a singly-linked list via nbi_next.
 */
typedef struct nus_body_instr_s {
    nus_body_instr_id_t nbi_next;    /* Next instruction; null = end of list */
    nus_body_instr_id_t nbi_else;    /* BIA_IF: first instruction after the true-body */
    nus_body_instr_type_t nbi_type;
    nus_name_id_t nbi_tag;           /* BIA_EMIT_OPEN / BIA_EMIT_CLOSE: tag name atom */
    nus_name_id_t nbi_text;          /* BIA_EMIT_TEXT: text content atom;
				       BIA_VALUE_OF: "{select}" AVT */
    nus_name_id_t nbi_select;        /* BIA_EMIT_OPEN: attribute string;
				       BIA_VALUE_OF: attribute name;
				       BIA_FOR_EACH: select;
				       BIA_ELEMENT_OPEN: name AVT */
    nus_name_id_t nbi_prefix;        /* BIA_EMIT_OPEN: tag's prefix atom */
    uint32_t nbi_filter_idx;         /* BIA_IF: index into prb_if_filters[] */
    uint32_t nbi_eval_idx;           /* BIA_FOR_EACH: its keep-set, an
				       index into prb_keeps[], or
				       PIN_KEEP_ALL */
    uint32_t nbi_misc;               /* BIA_FOR_EACH: the comments and
				       PIs kept in each item (see
				       PIN_MISC_NONE) */
} nus_body_instr_t;

typedef uint8_t nus_action_type_t; /* PIA_*, in pin_rules.h */

/*
 * A rule defines a behavior for an incoming token.  A token can be
 * copied, saved, or discarded.  Or a function callback can triggered.
 */
typedef struct nus_rule_s {
    nus_rule_id_t nr_next;	/* Next rule for this state */
    uint32_t nr_flags;		/* Flags for this rule */
    uint32_t nr_late_groups;	/* PRF_LATE_READ: the late groups read */
    pa_bitmap_id_t nr_bitmap;	/* Elements affected by this rule */
    nus_action_type_t nr_action;	/* What to do when the rule matches */
    nus_name_id_t nr_mode;	/* Mode (namepool atom; null = default mode) */
    int16_t nr_import_prec;	/* The template's import precedence */

    nus_rstate_id_t nr_child_state; /* Rulebook state for children */
    nus_op_id_t nr_close_ops;	/* Op sequence to run on CLOSE; null = use nr_action */
    nus_op_id_t nr_tree_ops;	/* The whole body as ops, run when an
				   apply-templates in a retained subtree
				   reaches the element; null only for
				   an empty body */
    nus_srcloc_t nr_src;	/* Where the template is in the script */

    /* Fields for the literal, wrap and body actions */
    nus_name_id_t nr_use_tag;	/* For PIA_LITERAL: namepool atom of literal element name */
    nus_rstate_id_t nr_new_state;/* New state to enter on OPEN (for-each containers) */
    nus_name_id_t nr_literal_text; /* For PIA_LITERAL/PIA_WRAP: text of pre-emit literal content */
    nus_name_id_t nr_pre_tag;	/* For PIA_WRAP: pre-emit element name (before the wrap) */
    nus_body_instr_id_t nr_body; /* First body instruction; null = use nr_action */
    uint8_t nr_reach;		/* XO_REACH_* mask of the op sequence's XPath */
    uint32_t nr_misc;		/* The comments and PIs kept in the
				   element when nr_close_ops runs (see
				   PIN_MISC_NONE) */
} nus_rule_t;

/*
 * A state represents a set of associated rules
 */
typedef struct nus_rstate_s {
    nus_rule_id_t nrs_first_rule; /* Number of first rule (in xb_rules) */
    nus_rule_id_t nrs_default_rule; /* Number of default rule (in xb_rules) */
    uint16_t nrs_flags;	/* Flags for this state */
} nus_rstate_t;

/*
 * Patricia-tree key for nus_apply_entry_t: (mode, name), mode leading.
 * Every entry is indexed by this key, not just default-mode ones; the
 * mode-scoped apply-templates dispatch in pin_parse.c looks entries up
 * directly by (apply_mode, name) instead of scanning the linked list.
 */
typedef struct nus_apply_key2_s {
    uint32_t nak_mode_be;   /* Mode atom (0 = default mode) */
    uint32_t nak_name_be;   /* Element name atom */
} nus_apply_key2_t;

/*
 * One entry in the apply-templates dispatch patricia tree.
 * Keyed by nae_key2 (mode, name); see nus_apply_key2_t.
 */
typedef struct nus_apply_entry_s {
    nus_name_id_t  nae_name;         /* Element name atom */
    nus_name_id_t  nae_mode;         /* Mode atom (null = default mode) */
    nus_apply_key2_t nae_key2;       /* Patricia tree key: (nae_mode, nae_name) */
    nus_rule_id_t  nae_rule;         /* Rule to dispatch to via apply-templates */
    nus_apply_id_t nae_next;         /* Next entry in all-entries linked list */
    float          nae_priority;     /* Explicit or default priority (XSLT section 5.5) */
    int16_t        nae_import_prec;  /* 0 = main; imports below; higher wins */
} nus_apply_entry_t;

/*
 * Patricia-tree key for pin_mode_entry_t (prb_mode_pat).  Partitions
 * xsl:template match patterns by mode (the leading field, so ascending
 * pa_pat_find_next traversal visits all of one mode's entries together,
 * with the default mode's atom 0 sorting first) and, within a mode, orders
 * them by decreasing priority, then decreasing import precedence, then
 * insertion order -- the same order pin_compile_build_mode_filters replays
 * them into pin_filter_add_parsed, so its own last-wins tie-break
 * reproduces "later definition wins" on an exact priority/import_prec tie.
 * All fields are stored big-endian so ascending traversal order matches
 * the numeric order described above.
 */
typedef struct nus_mode_key_s {
    uint32_t nmk_mode_be;             /* Mode atom (0 = default mode) */
    uint16_t nmk_priority_inv_be;     /* UINT16_MAX - scaled/biased priority */
    uint16_t nmk_import_prec_inv_be;  /* UINT16_MAX - biased import_prec */
    uint32_t nmk_uniq_be;             /* Insertion-order uniquifier: final tiebreak */
} nus_mode_key_t;

#endif /* LIBSLAX_NUS_CODE_H */
