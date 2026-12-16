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

#ifndef LIBSLAX_PIN_CODE_H
#define LIBSLAX_PIN_CODE_H

#include <stdint.h>
#include <parrotdb/pacommon.h>
#include <parrotdb/pafixed.h>
#include <parrotdb/pabitmap.h>
#include <libnus/pin_common.h>
#include <libnus/pin_node.h>

/* Generated typed atoms (wrapping pa_fixed_atom_t) for each pool's ids */
#include "gen/pin_op_id_gen.h"
#include "gen/pin_body_instr_id_gen.h"
#include "gen/pin_rule_id_gen.h"
#include "gen/pin_rstate_id_gen.h"
#include "gen/pin_apply_id_gen.h"

typedef uint16_t pin_op_type_t;	/* Opcode (PIN_OP_*, in pin_exec.h) */

/*
 * Compiled op node (stored in prb_ops pa_fixed pool)
 */

typedef struct pin_op_s {
    pin_op_id_t    po_next;      /* Next op in sequence; null = end of list */
    pin_op_id_t    po_alt;       /* Branch target: IF false / GOTO / join */
    pin_op_type_t  po_type;      /* Opcode -- index into pin_op_table[] */
    uint16_t       po_count;     /* CALL: number of preceding WITH_PARAM ops;
				    FOR_EACH, COPY_OF: 1 = pop the selection;
				    APPLY: PIN_APPLY_* and param count;
				    ELEMENT_OPEN, EMIT_ATTRIB: PIN_NS_PUSHED */
    pin_name_id_t  po_name;      /* Primary operand: tag / attr / string atom */
    pin_name_id_t  po_name2;     /* Secondary operand (e.g. attribute value);
				    EMIT_ATTRIB: the prefix's uri */
    pin_name_id_t  po_prefix;    /* EMIT_OPEN, EMIT_ATTRIB: name's prefix */
    pin_name_id_t  po_src_file;  /* Namepool atom: source XSLT filename */
    uint32_t       po_src_line;  /* Source line number */
} pin_op_t;

typedef uint8_t pin_body_instr_type_t; /* BIA_*, in pin_body.h */

/*
 * A single compiled body instruction.
 * Instructions form a singly-linked list via bi_next.
 */
typedef struct pin_body_instr_s {
    pin_body_instr_id_t bi_next;    /* Next instruction; null = end of list */
    pin_body_instr_id_t bi_else;    /* BIA_IF: first instruction after the true-body */
    pin_body_instr_type_t bi_type;
    pin_name_id_t bi_tag;           /* BIA_EMIT_OPEN / BIA_EMIT_CLOSE: tag name atom */
    pin_name_id_t bi_text;          /* BIA_EMIT_TEXT: text content atom */
    pin_name_id_t bi_select;        /* BIA_EMIT_OPEN: attribute string;
				       BIA_VALUE_OF: attribute name;
				       BIA_FOR_EACH: select;
				       BIA_ELEMENT_OPEN: name AVT */
    pin_name_id_t bi_prefix;        /* BIA_EMIT_OPEN: tag's prefix atom */
    uint32_t bi_filter_idx;         /* BIA_IF: index into prb_if_filters[] */
    uint32_t bi_eval_idx;           /* BIA_FOR_EACH: its keep-set, an
				       index into prb_keeps[], or
				       PIN_KEEP_ALL */
} pin_body_instr_t;

typedef uint8_t pin_action_type_t; /* PIA_*, in pin_rules.h */

/*
 * A rule defines a behavior for an incoming token.  A token can be
 * copied, saved, or discarded.  Or a function callback can triggered.
 */
typedef struct pin_rule_s {
    pin_rule_id_t pr_next;	/* Next rule for this state */
    uint32_t pr_flags;		/* Flags for this rule */
    pa_bitmap_id_t pr_bitmap;	/* Elements affected by this rule */
    pin_action_type_t pr_action;	/* What to do when the rule matches */
    pin_name_id_t pr_mode;	/* Mode (namepool atom; null = default mode) */

    pin_rstate_id_t pr_child_state; /* Rulebook state for children */
    pin_op_id_t pr_close_ops;	/* Op sequence to run on CLOSE; null = use pr_action */
    pin_op_id_t pr_tree_ops;	/* The whole body as ops, run when an
				   apply-templates in a retained subtree
				   reaches the element; null if the body
				   needs more than the op engine has */
    pin_name_id_t pr_src_file;	/* Namepool atom: source XSLT filename (for debugging) */
    uint32_t pr_src_line;	/* Source line number (for debugging) */

    /* Fields for the literal, wrap and body actions */
    pin_name_id_t pr_use_tag;	/* For PIA_LITERAL: namepool atom of literal element name */
    pin_rstate_id_t pr_new_state;/* New state to enter on OPEN (for-each containers) */
    pin_name_id_t pr_literal_text; /* For PIA_LITERAL/PIA_WRAP: text of pre-emit literal content */
    pin_name_id_t pr_pre_tag;	/* For PIA_WRAP: pre-emit element name (before the wrap) */
    pin_body_instr_id_t pr_body; /* First body instruction; null = use pr_action */
    uint8_t pr_reach;		/* XO_REACH_* mask of the op sequence's XPath */
} pin_rule_t;

/*
 * A state represents a set of associated rules
 */
typedef struct pin_rstate_s {
    pin_rule_id_t prbs_first_rule; /* Number of first rule (in xb_rules) */
    pin_rule_id_t prbs_default_rule; /* Number of default rule (in xb_rules) */
    uint16_t prbs_flags;	/* Flags for this state */
} pin_rstate_t;

/*
 * Patricia-tree key for pin_apply_entry_t: (mode, name), mode leading.
 * Every entry is indexed by this key, not just default-mode ones; the
 * mode-scoped apply-templates dispatch in pin_parse.c looks entries up
 * directly by (apply_mode, name) instead of scanning the linked list.
 */
typedef struct pin_apply_key2_s {
    uint32_t pak_mode_be;   /* Mode atom (0 = default mode) */
    uint32_t pak_name_be;   /* Element name atom */
} pin_apply_key2_t;

/*
 * One entry in the apply-templates dispatch patricia tree.
 * Keyed by pae_key2 (mode, name); see pin_apply_key2_t.
 */
typedef struct pin_apply_entry_s {
    pin_name_id_t  pae_name;         /* Element name atom */
    pin_name_id_t  pae_mode;         /* Mode atom (null = default mode) */
    pin_apply_key2_t pae_key2;       /* Patricia tree key: (pae_mode, pae_name) */
    pin_rule_id_t  pae_rule;         /* Rule to dispatch to via apply-templates */
    pin_apply_id_t pae_next;         /* Next entry in all-entries linked list */
    float          pae_priority;     /* Explicit or default priority (XSLT section 5.5) */
    int16_t        pae_import_prec;  /* 0 = main; -1,-2,... = imported depth */
} pin_apply_entry_t;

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
typedef struct pin_mode_key_s {
    uint32_t pmk_mode_be;             /* Mode atom (0 = default mode) */
    uint16_t pmk_priority_inv_be;     /* UINT16_MAX - scaled/biased priority */
    uint16_t pmk_import_prec_inv_be;  /* UINT16_MAX - biased import_prec */
    uint32_t pmk_uniq_be;             /* Insertion-order uniquifier: final tiebreak */
} pin_mode_key_t;

#endif /* LIBSLAX_PIN_CODE_H */
