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
 * The parse's insertion state: the stacks of open input and output
 * elements, and where the next node goes in the tree being built.
 */

#ifndef LIBSLAX_PIN_INSERT_H
#define LIBSLAX_PIN_INSERT_H

#include <libnus/nus_common.h>
#include <libnus/nus_node.h>
#include <libnus/nus_tree.h>
#include <libpin/pin_engine.h>
#include <libpin/pin_body.h>
#include <libpin/pin_exec.h>
#include <libpin/pin_rules.h>

/*
 * The insertion stack
 */
typedef struct pin_istack_s {
    nus_node_id_t ps_atom;	/* Our node (atom) */
    nus_node_t *ps_node;		/* Our node (pointer) */
    nus_node_id_t ps_last_atom;	/* Last child we appended (atom) */
    nus_node_t *ps_last_node;	/* Last child we appended (pointer) */
    nus_action_type_t ps_action;	/* Action being taken (PIA_*) */
    nus_rstate_t *ps_statep;	/* Current parser state */
    nus_name_id_t ps_old_name;	/* Old (original) name atom; for use-tag="x" */
    nus_op_id_t ps_close_ops;	/* Op sequence to run when this element closes */
    pin_cur_rule_t ps_rule;	/* The template rule ps_close_ops belong to */
    int ps_context_retain;	/* Non-zero: children are kept as op context */
    nus_boolean_t ps_doc_context; /* Close ops see the document node (match="/") */
    unsigned ps_emit;		/* Output state of this frame (PSE_*) */
    nus_depth_t ps_idepth;	/* Output frame: input depth when opened */
    nus_node_id_t ps_prev_atom;	/* Parent's last child before us (atom) */
    nus_node_t *ps_prev_node;	/* Parent's last child before us (pointer) */
    nus_boolean_t ps_hold;	/* Read after it closes; freed as a whole */
    nus_boolean_t ps_keep_below; /* Something below us stays in the store */
    nus_boolean_t ps_scratch;	/* Not part of the result, even with no output */
    uint8_t ps_stream_read;	/* A streaming copy-of or value-of reads
				   us: how our children open (PSR_*) */
    uint32_t ps_misc;		/* Comments and PIs kept below us
				   (PIN_MISC_NONE, PIN_MISC_ALL, or a
				   node in prb_keeps) */
    nus_boolean_t ps_misc_here;	/* Our own misc children are kept */

    /*
     * A child read as a sibling has opened: from it on, the children
     * are kept, and dispatched when we close.  Our content isn't sent
     * until then; ps_sib_emit holds the PSE_CONTENT bit meanwhile.
     */
    nus_boolean_t ps_sib_defer;	/* Children are kept for our close */
    unsigned ps_sib_emit;	/* Our PSE_CONTENT, while deferring */
    nus_node_id_t ps_sib_first;	/* First kept child */

    /*
     * Until the late globals are built, the input they read stays in
     * the store, whatever its rules do with it.  This is our place in
     * that set (rulebook prb_late_keep).
     */
    uint32_t ps_late_keep;	/* PIN_LATE_*, or a node in prb_keeps */
    uint32_t ps_late_node;	/* Our node in the set, or the one
				   we're below if PIN_LATE_ALL; 0 if
				   none (for prb_late_in, _spine) */

    /*
     * On the set's path, while the late globals wait: from our first
     * child that isn't on the path, the children are kept without
     * dispatch and our text isn't sent.  Once the globals are built,
     * templates are applied to them and freed (pin_parse_late_flush).
     */
    nus_boolean_t ps_late_defer; /* Children wait for the globals */
    nus_boolean_t ps_late_hold;	/* Our ps_hold, while deferring */
    nus_node_id_t ps_late_first; /* First kept child */
    nus_node_id_t ps_late_prev;	/* The child before it, or null */
} pin_istack_t;

#define PIN_LATE_NONE	0	/* Not in the late globals' input set */
#define PIN_LATE_ALL	UINT32_MAX /* In it, with all below us */

/*
 * Values for ps_stream_read.  A child opens without dispatch: under
 * PSR_COPY as a copy, under PSR_TEXT as a pass, under PSR_DROP
 * discarded; under PSR_NODES as a copy (marked PSR_COPY), and under
 * PSR_CHILD as one if it matches the copy-of's step, else discarded
 * (marked PSR_DROP).  A child inherits its parent's value.
 */
#define PSR_NONE	0	/* Children are dispatched */
#define PSR_COPY	1	/* Inside a streamed copy */
#define PSR_TEXT	2	/* Inside a streamed value-of */
#define PSR_CHILD	3	/* copy-of of a step: the matched element */
#define PSR_NODES	4	/* copy-of of node(): the matched element */
#define PSR_DROP	5	/* Not selected by a copy-of's step */

/* Flags for ps_emit */
#define PSE_CONTENT	(1<<0)	/* Content of this frame goes to the output */
#define PSE_OPEN	(1<<1)	/* The output has an open element for us */

/*
 * An insertion point is all the information we need to add a node to
 * some sort of output tree.
 *
 * pin_stack holds one frame per open input element, so pin_depth is
 * the input depth.  pin_ostack holds the open output elements, which
 * have no node in the store.  The two nest strictly, so the innermost
 * open element is the top output frame if it was opened at the
 * current input depth, and the top input frame otherwise.
 */
typedef struct pin_insert_s {
    nus_tree_t *pin_tree;		/* Tree we are inserted into */
    nus_depth_t pin_depth;	/* Current input depth */
    nus_depth_t pin_odepth;	/* Current output depth */
    nus_depth_t pin_maxdepth;	/* Maximum depth seen */
    unsigned pin_relation;	/* How to handle the next insertion */
    nus_node_id_t pin_prev_atom; /* Last child before the newest (atom) */
    nus_node_t *pin_prev_node;	/* Last child before the newest (pointer) */
    uint32_t pin_live;		/* Nodes now in the store */
    uint32_t pin_live_max;	/* Most nodes seen in the store at once */
    pin_istack_t pin_stack[NUS_DEPTH_MAX]; /* Input elements */
    pin_istack_t pin_ostack[NUS_DEPTH_MAX]; /* Output elements */
    pin_body_exec_t pin_body;	/* Body FSM execution state */
} pin_insert_t;

/* Values for pin_relation */
#define PIR_SIBLING	1	/* Insert as sibling */
#define PIR_CHILD	2	/* Insert as child */

/*
 * True if the innermost open element is an output element.
 */
static inline nus_boolean_t
pin_insert_top_is_output (pin_insert_t *pip)
{
    return (pip->pin_odepth > 0
	    && pip->pin_ostack[pip->pin_odepth].ps_idepth == pip->pin_depth);
}

/*
 * The frame of the innermost open element, input or output.  Content
 * (text, attributes, child elements) is placed relative to it.
 */
static inline pin_istack_t *
pin_insert_top_frame (pin_insert_t *pip)
{
    if (pin_insert_top_is_output(pip))
	return &pip->pin_ostack[pip->pin_odepth];

    return &pip->pin_stack[pip->pin_depth];
}

/*
 * The frame of the innermost open input element.  New store nodes go
 * under it.
 */
static inline pin_istack_t *
pin_insert_input_frame (pin_insert_t *pip)
{
    return &pip->pin_stack[pip->pin_depth];
}

/*
 * The name of the innermost open element: its node's name, or, for an
 * output element, the name it was opened with.  A discarded input
 * element has neither.
 */
static inline nus_name_id_t
pin_insert_top_name (pin_insert_t *pip)
{
    if (pin_insert_top_is_output(pip))
	return pip->pin_ostack[pip->pin_odepth].ps_old_name;

    pin_istack_t *psp = &pip->pin_stack[pip->pin_depth];
    if (psp->ps_node)
	return psp->ps_node->nn_name;

    return nus_name_id_null_atom();
}

#endif /* LIBSLAX_PIN_INSERT_H */
