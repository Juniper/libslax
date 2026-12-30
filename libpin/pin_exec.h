/*
 * Copyright (c) 2016, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer, August 2026
 *
 * Op-dispatch execution engine for libpin template bodies.
 *
 * Each xsl:template body is compiled into a linked list of nus_op_t nodes
 * stored in the rulebook's prb_ops pool.  When the matched element closes,
 * pin_exec_run() executes the op sequence against the retained subtree.
 *
 * The engine maintains three stacks in pin_exec_state_t:
 *   pes_rb[]    -- rulebook stack (active rulebook per input depth)
 *   pes_val[]   -- value stack (pin_value_t operands)
 *   pes_seq[]   -- op-sequence stack (pc + context node per frame)
 *
 * Temporary nodesets (select results, variable values) live in pes_nodesets[],
 * a heap-allocated growable table indexed by pin_value_t.pv_atom when
 * pv_type == PVT_NODESET.  Variable bindings use the same infrastructure.
 *
 * Include order: pin_exec.h may be included before pin_rules.h.
 * pin_rulebook_t is forward-declared here; pin_op_id_funcs_gen.h (which
 * references pin_rulebook_t) is included at the bottom of pin_rules.h.
 */

#ifndef LIBSLAX_PIN_EXEC_H
#define LIBSLAX_PIN_EXEC_H

#include <stdio.h>
#include <stdint.h>
#include <parrotdb/pacommon.h>
#include <libpsu/psufile.h>
#include <libpin/pin_value.h>
#include <libnus/nus_node.h>
#include <libnus/nus_code.h>

/* Forward declarations; definitions are in pin_rules.h and pin_parse.h */
struct pin_rulebook_s;
struct pin_parse_s;

/* Forward typedef so pin_op_func_t can use pin_exec_state_t * */
typedef struct pin_exec_state_s pin_exec_state_t;

/*
 * Operation types
 *
 * Types below PIN_OP_MAX_COMPLEX are also bit indices in
 * pin_op_cursor_t.poc_complexity.  The only bit set there is
 * PIN_OP_COMPLEX_EXPR, for a sort key that won't compile: a compile
 * that reports errors gives one, and the streaming trial compile
 * gives up on streaming.
 */

#define PIN_OP_NONE         0   /* Sentinel / null op -- never emitted */

/* Ops numbered below PIN_OP_MAX_COMPLEX */
#define PIN_OP_APPLY        1   /* Apply-templates (nop_name = mode, nop_name2 = sort-spec, nop_count = PIN_APPLY_*) */
#define PIN_OP_PUSH_NODE    2   /* Push context node itself -> PVT_NODE */
#define PIN_OP_COMPLEX_EXPR 3   /* Stub: unsupported test expression, always false */
/* 4-7: reserved for future complex ops */

#define PIN_OP_MAX_COMPLEX  8   /* First non-complex op number */

/* Ops numbered from PIN_OP_MAX_COMPLEX */
#define PIN_OP_EMIT_OPEN   (PIN_OP_MAX_COMPLEX +  0) /* Emit static open tag to output */
#define PIN_OP_EMIT_CLOSE  (PIN_OP_MAX_COMPLEX +  1) /* Emit static close tag to output */
#define PIN_OP_EMIT_ATTRIB (PIN_OP_MAX_COMPLEX +  2) /* Push name/value pair for next EMIT_OPEN */
#define PIN_OP_EMIT        (PIN_OP_MAX_COMPLEX +  3) /* Emit (pop + output) top of value stack */
#define PIN_OP_PUSH_STRING (PIN_OP_MAX_COMPLEX +  4) /* Push literal string atom -> PVT_STRING */
#define PIN_OP_PUSH_ATTR   (PIN_OP_MAX_COMPLEX +  5) /* Push attribute value -> PVT_STRING */
#define PIN_OP_PUSH_TEXT   (PIN_OP_MAX_COMPLEX +  6) /* Push text content -> PVT_STRING */
#define PIN_OP_PUSH_NODES  (PIN_OP_MAX_COMPLEX +  7) /* Push matching children -> PVT_NODESET */
#define PIN_OP_PUSH_BOOL   (PIN_OP_MAX_COMPLEX +  8) /* Convert top of stack to PVT_BOOLEAN */
#define PIN_OP_CONVERT     (PIN_OP_MAX_COMPLEX +  9) /* Convert top to type in nop_name */
#define PIN_OP_IF          (PIN_OP_MAX_COMPLEX + 10) /* Pop PVT_BOOLEAN; if false jump to nop_alt */
#define PIN_OP_GOTO        (PIN_OP_MAX_COMPLEX + 11) /* Unconditional jump to nop_alt */
#define PIN_OP_JUMP        (PIN_OP_MAX_COMPLEX + 12) /* Join point -- falls through nop_next */
#define PIN_OP_CALL        (PIN_OP_MAX_COMPLEX + 13) /* Invoke named template (future) */
#define PIN_OP_RETURN      (PIN_OP_MAX_COMPLEX + 14) /* Return from named template (future) */
#define PIN_OP_DISCARD     (PIN_OP_MAX_COMPLEX + 15) /* Pop and discard top of value stack */
#define PIN_OP_STORE_VAR   (PIN_OP_MAX_COMPLEX + 16) /* Pop top; declare variable nop_name in this scope */
#define PIN_OP_LOAD_VAR    (PIN_OP_MAX_COMPLEX + 17) /* Push value of variable named nop_name */
#define PIN_OP_FOR_EACH    (PIN_OP_MAX_COMPLEX + 18) /* Iterate matching children (nop_name=tag, nop_alt=body, nop_name2=sort-spec) */
#define PIN_OP_COPY_OF     (PIN_OP_MAX_COMPLEX + 19) /* Deep copy selected nodes to output (nop_name=path or null for ".") */
#define PIN_OP_WITH_PARAM  (PIN_OP_MAX_COMPLEX + 20) /* Pop top; stage as named param for next CALL (nop_name=param-name) */
#define PIN_OP_LOAD_PARAM  (PIN_OP_MAX_COMPLEX + 21) /* Push [value, bool]: param value (or null) then provided-flag */
#define PIN_OP_ELEMENT_OPEN  (PIN_OP_MAX_COMPLEX + 22) /* Open computed-name element; nop_name=static or pop string from stack */
#define PIN_OP_ELEMENT_CLOSE (PIN_OP_MAX_COMPLEX + 23) /* Close last computed-name element */
#define PIN_OP_COPY_OPEN     (PIN_OP_MAX_COMPLEX + 24) /* xsl:copy: emit open tag of context node (nop_alt = its COPY_CLOSE) */
#define PIN_OP_MESSAGE_OPEN  (PIN_OP_MAX_COMPLEX + 25) /* xsl:message: start text capture */
#define PIN_OP_MESSAGE_CLOSE (PIN_OP_MAX_COMPLEX + 26) /* xsl:message: flush to stderr; nop_name != null -> terminate */
#define PIN_OP_COMMENT_OPEN  (PIN_OP_MAX_COMPLEX + 27) /* xsl:comment: start text capture */
#define PIN_OP_COMMENT_CLOSE (PIN_OP_MAX_COMPLEX + 28) /* xsl:comment: flush as XML comment */
#define PIN_OP_PI_OPEN       (PIN_OP_MAX_COMPLEX + 29) /* xsl:processing-instruction: start capture; nop_name=target or null->pop */
#define PIN_OP_PI_CLOSE      (PIN_OP_MAX_COMPLEX + 30) /* xsl:processing-instruction: flush as XML PI */
#define PIN_OP_NUMBER        (PIN_OP_MAX_COMPLEX + 31) /* xsl:number: pops per PIN_NUM_*; nop_name2="format\nsep\nsize" */
#define PIN_OP_PUSH_AVT      (PIN_OP_MAX_COMPLEX + 32) /* Eval AVT in nop_name2 against context; push result string */
#define PIN_OP_EVAL          (PIN_OP_MAX_COMPLEX + 33) /* Run compiled xo_eval_prog_t nop_name indexes; push PVT_BOOLEAN or PVT_STRING */
#define PIN_OP_NS_PUSH       (PIN_OP_MAX_COMPLEX + 34) /* Push prefix/uri binding (nop_name=prefix atom, nop_name2=uri atom) */
#define PIN_OP_NS_POP        (PIN_OP_MAX_COMPLEX + 35) /* Pop nop_count bindings pushed by preceding NS_PUSH ops */
#define PIN_OP_BUILD_OPEN    (PIN_OP_MAX_COMPLEX + 36) /* Send output to a new fragment */
#define PIN_OP_BUILD_CLOSE   (PIN_OP_MAX_COMPLEX + 37) /* End the fragment; push it as a node set */
#define PIN_OP_APPEND_OPEN   (PIN_OP_MAX_COMPLEX + 38) /* Send output to the end of variable nop_name's fragment */
#define PIN_OP_APPEND_VALUE  (PIN_OP_MAX_COMPLEX + 39) /* Pop a value and send it to the output, as an mvar append does */
#define PIN_OP_APPEND_CLOSE  (PIN_OP_MAX_COMPLEX + 40) /* End the append */
#define PIN_OP_SET_VAR       (PIN_OP_MAX_COMPLEX + 41) /* Pop top; assign to the visible variable nop_name */
#define PIN_OP_EVAL_VALUE    (PIN_OP_MAX_COMPLEX + 42) /* PIN_OP_EVAL, but a node-set result is pushed as PVT_NODESET */
#define PIN_OP_PUSH_NUMBER   (PIN_OP_MAX_COMPLEX + 43) /* Push number literal (nop_name = its string) -> PVT_NUMBER */
#define PIN_OP_RESULT        (PIN_OP_MAX_COMPLEX + 44) /* Pop top; it's the running function's result */
#define PIN_OP_NOP           (PIN_OP_MAX_COMPLEX + 45) /* Nothing: the body of a streaming loop that does nothing */
#define PIN_OP_APPLY_IMPORTS (PIN_OP_MAX_COMPLEX + 46) /* xsl:apply-imports (nop_name = mode, nop_count = import precedence, or PIN_AI_CALLER) */
#define PIN_OP_WHILE         (PIN_OP_MAX_COMPLEX + 47) /* slax:while: run the pass at nop_alt in a loop frame */
#define PIN_OP_WHILE_TEST    (PIN_OP_MAX_COMPLEX + 48) /* Pop; if false, end the pass and the while loop */
#define PIN_OP_TRACE_TEST    (PIN_OP_MAX_COMPLEX + 49) /* slax:trace: jump to nop_alt when tracing is off */
#define PIN_OP_TRACE         (PIN_OP_MAX_COMPLEX + 50) /* Pop a value and write it to the trace */
#define PIN_OP_REDIRECT_OPEN (PIN_OP_MAX_COMPLEX + 51) /* Pop a URL; send output to that file (nop_count = PIN_REDIRECT_*, nop_name = method) */
#define PIN_OP_REDIRECT_CLOSE (PIN_OP_MAX_COMPLEX + 52) /* End the redirect; close the file */
#define PIN_OP_COPY_CLOSE    (PIN_OP_MAX_COMPLEX + 53) /* End an xsl:copy: close the context node's copy if it's an element */
#define PIN_OP_EVAL_TEST     (PIN_OP_MAX_COMPLEX + 54) /* PIN_OP_EVAL for a test: push the result's XPath boolean */
#define PIN_OP_FAIL          (PIN_OP_MAX_COMPLEX + 55) /* Stop the run with the error in nop_name */
#define PIN_OP_MAX           (PIN_OP_MAX_COMPLEX + 56) /* Sentinel: number of defined op codes */

/* PUSH_ATTR's nop_count: push whether the attribute is there, not its value */
#define PIN_ATTR_TEST	1

/*
 * ELEMENT_OPEN's and EMIT_ATTRIB's nop_count: a namespace= value was
 * pushed, over the computed name if there is one
 */
#define PIN_NS_PUSHED	1

/* REDIRECT_OPEN's nop_count: the element's output settings */
#define PIN_REDIRECT_APPEND (1<<0) /* append="true": add to the file */
#define PIN_REDIRECT_INDENT (1<<1) /* indent="yes" */
#define PIN_REDIRECT_DECL   (1<<2) /* Write the XML declaration */

/*
 * STORE_VAR's and SET_VAR's nop_count.  A global param takes a value
 * given at run time.  A fragment just built for a variable's value is
 * its own, so an append can grow it in place (see pin_var_binding_t).
 */
#define PIN_STORE_OVERRIDE (1<<0) /* Global param: a run-time value wins */
#define PIN_STORE_OWN      (1<<1) /* The value is a fragment built for it */
#define PIN_STORE_GLOBAL   (1<<2) /* Binds a global, seen inside calls */

/*
 * EMIT's nop_count: PIN_EMIT_LITERAL marks literal text from the
 * stylesheet, which libxslt copies without classifying it.  Its
 * data type is the one the stylesheet node's parent carries (set by
 * SLAX's JSON literal grammar), held in the PIN_EMIT_DATA_TYPE bits.
 */
#define PIN_EMIT_DATA_TYPE_MASK 0x7 /* BACK_DATA_TYPE_* of literal text */
#define PIN_EMIT_LITERAL (1<<3)	/* Literal text, not a computed value */
#define PIN_EMIT_NOESC (1<<4)	/* disable-output-escaping="yes" */

/*
 * PIN_OP_NUMBER's nop_count.  The level says what was pushed: for
 * VALUE, the value; for SINGLE and MULTIPLE, the counted ancestors
 * then their counted preceding siblings; for ANY, the counted nodes
 * at or before the context node.  Then the from= matches (the
 * ancestors, or for ANY the nodes at or before the context node),
 * with PIN_NUM_FROM; then "format\nsep\nsize", with PIN_NUM_SPEC.
 */
#define PIN_NUM_VALUE      0	/* value= */
#define PIN_NUM_SINGLE     1	/* level="single" */
#define PIN_NUM_MULTIPLE   2	/* level="multiple" */
#define PIN_NUM_ANY        3	/* level="any" */
#define PIN_NUM_LEVEL_MASK 0x3
#define PIN_NUM_FROM       (1<<2) /* from= matches were pushed */
#define PIN_NUM_DEFAULT    (1<<3) /* No count=: keep nodes like the context */
#define PIN_NUM_SPEC       (1<<4) /* The spec was pushed (an AVT) */

/* Values for PIN_OP_APPLY's nop_count: where the nodes come from */
#define PIN_APPLY_CHILDREN  0   /* The context node's children */
#define PIN_APPLY_POP       1   /* A node-set popped from the value stack */
#define PIN_APPLY_BUILTIN   2   /* Children, in the mode of the enclosing loop */
#define PIN_APPLY_SELF      3   /* The context node itself, in the parse's mode */
#define PIN_APPLY_KIND_MASK 0x3 /* nop_count's PIN_APPLY_* bits */
#define PIN_APPLY_PARAM_SHIFT 2 /* nop_count above it: number of WITH_PARAMs */

/*
 * Op dispatch table
 */

typedef uint32_t pin_op_flags_t;

#define PIN_OP_FUNC_ARGS \
        pin_exec_state_t *esp UNUSED, struct pin_parse_s *parsep UNUSED, \
	nus_op_t *opp UNUSED

typedef pin_value_t (*pin_op_func_t)(PIN_OP_FUNC_ARGS);

typedef struct pin_op_def_s {
    const char    *pod_name;   /* Human-readable mnemonic for psu_log()/dump */
    pin_op_func_t  pod_func;   /* Dispatch function */
    pin_op_flags_t pod_flags;  /* POF_* */
} pin_op_def_t;

extern pin_op_def_t pin_op_table[PIN_OP_MAX];

/*
 * Execution state (heap-allocated, one per parse session)
 */

/*
 * One entry in the pending-parameter staging buffer.
 * WITH_PARAM pops a value and appends here; CALL captures a range;
 * LOAD_PARAM reads from the nearest CALL frame's range.
 */
typedef struct pin_pending_param_s {
    uint32_t    ppp_name;   /* namepool pa_atom_t of the parameter name */
    pin_value_t ppp_value;  /* parameter value (any PVT_*) */
} pin_pending_param_t;

/*
 * One frame on the rulebook stack.
 * Pushed when the parser descends into a child element that switches state.
 */
typedef struct pin_exec_rb_frame_s {
    nus_rstate_id_t prf_sid;    /* State to restore on pop */
    nus_depth_t     prf_depth;  /* Input depth at which this state was pushed */
} pin_exec_rb_frame_t;

/*
 * An xsl:apply-imports op's nop_count when it's in a named template:
 * it uses the current template rule of the call, found at run time
 */
#define PIN_AI_CALLER	UINT16_MAX

/*
 * The current template rule, as xsl:apply-imports needs it: its import
 * precedence and mode.  A for-each makes it null; call-template keeps
 * the caller's.
 */
typedef struct pin_cur_rule_s {
    nus_name_id_t pcr_mode;	/* The rule's mode */
    int16_t pcr_prec;		/* The rule's import precedence */
    uint8_t pcr_set;		/* There is a current rule */
} pin_cur_rule_t;

/*
 * The state of one for-each or apply-templates loop.  A single frame
 * runs the whole loop: when its body finishes, the frame takes the
 * next item from here, so the number of items doesn't matter.
 */
typedef struct pin_exec_iter_s {
    uint8_t pei_kind;		/* Where the items come from (PEIK_*) */
    nus_op_id_t pei_body;	/* Body ops (for-each) */
    nus_name_id_t pei_name;	/* Child name (PEIK_CHILD) or mode (PEIK_APPLY) */
    nus_depth_t pei_depth;	/* Parent's depth; ends the child walk */
    nus_node_id_t pei_next;	/* Next child to look at */
    uint32_t pei_ns;		/* PEIK_NODESET, PEIK_APPLY: nodeset holding the items */
    uint32_t pei_pos;		/* PEIK_NODESET, PEIK_APPLY: next index in pei_ns */
    uint32_t pei_count;		/* Items given so far: the current position() */
    uint32_t pei_size;		/* Number of items: last() (0 = not counted yet) */
    uint8_t pei_imports;	/* PEIK_APPLY: xsl:apply-imports, so only
				   rules below pei_prec run */
    int16_t pei_prec;		/* The apply-imports template's precedence */
    pin_cur_rule_t pei_rule;	/* PEIK_APPLY: the current item's rule */
} pin_exec_iter_t;

/* Values for pei_kind */
#define PEIK_CHILD	1	/* Children of the context with a given name */
#define PEIK_NODESET	2	/* Nodes from a node-set: a path, a select, a sort */
#define PEIK_APPLY	4	/* A node-set, each node run by its rule in the mode */
#define PEIK_WHILE	8	/* slax:while: the same context, until the test
				   fails (pei_pos is then 1) */

/*
 * One frame on the op-sequence stack.
 * psf_context is the retained tree node for the matched element
 * (the node against which PUSH_ATTR, PUSH_TEXT, PUSH_NODES operate).
 */
typedef struct pin_exec_seq_frame_s {
    nus_op_id_t   psf_pc;        /* Next op to execute */
    nus_node_id_t psf_context;   /* Retained matched element node */
    uint32_t      psf_saved_var_count;     /* Var count when the scope began */
    uint32_t      psf_saved_nodeset_count; /* Nodeset count when the scope began */
    uint32_t      psf_saved_str_count;     /* String count when the scope began */
    uint32_t      psf_saved_frag_count;    /* Fragment count when the scope began */
    uint32_t      psf_param_base;          /* CALL frame: index of first pending param */
    uint32_t      psf_param_count;         /* CALL frame: number of pending params */
    uint8_t       psf_is_call;             /* PSF_CALL_* */
    pin_exec_iter_t *psf_iter;	/* Loop frame: where the next item comes from */
    pin_cur_rule_t psf_rule;	/* Base frame: the rule whose ops it runs */
} pin_exec_seq_frame_t;

/*
 * Values for psf_is_call.  A template call's scope ends when its frame
 * pops; a function's ends when its caller has taken the result.
 */
#define PSF_CALL_NONE		0	/* Not a call */
#define PSF_CALL_TEMPLATE	1	/* call-template */
#define PSF_CALL_FUNCTION	2	/* func:function */

/*
 * One key index entry: a node, and one of the values the key's use
 * gives it.  pke_seq is the node's place in document order, which
 * sorts a key() result.
 */
typedef struct pin_key_entry_s {
    char *pke_value;		/* The value (owned) */
    nus_node_id_t pke_node;	/* The node */
    uint32_t pke_seq;		/* Its document order */
} pin_key_entry_t;

/*
 * One key's index over one tree, built on the first key() call that
 * needs it.  Entries are sorted by value, then document order.
 */
typedef struct pin_key_index_s {
    uint32_t pki_key;		/* The key, by index in prb_keys */
    nus_node_id_t pki_top;	/* Top of the tree it covers */
    pin_key_entry_t *pki_entries; /* The entries */
    uint32_t pki_entry_count;	/* Entries in use */
    uint32_t pki_entry_max;	/* Allocated size of pki_entries */
} pin_key_index_t;

/*
 * A document that document() loaded; it lives for the whole run.
 * A file that changes gets a new entry, and older ones stay, since
 * nodes from them may still be held.
 */
typedef struct pin_exec_doc_s {
    char *ped_url;		/* Absolute URI, the map's key */
    nus_node_id_t ped_root;	/* Store root; null when it failed */
    psu_file_stamp_t ped_stamp; /* The file's state when read */
} pin_exec_doc_t;

typedef struct pin_exec_state_s {
    /* Rulebook stack (growable; pes_rb may be reallocated) */
    pin_exec_rb_frame_t *pes_rb;
    int                  pes_rb_top;
    int                  pes_rb_size;

    /* Value stack (growable; pes_val may be reallocated) */
    pin_value_t *pes_val;
    int          pes_val_top;
    int          pes_val_size;

    /* Op-sequence stack (growable; pes_seq may be reallocated) */
    pin_exec_seq_frame_t *pes_seq;
    int                   pes_seq_top;
    int                   pes_seq_size;

    /* Nodeset table: indexed by PVT_NODESET pv_atom */
    pin_ns_entry_t *pes_nodesets;
    uint32_t        pes_nodeset_count;
    uint32_t        pes_nodeset_size;

    /* Run-time string table: indexed by a PVF_RSTR value's pv_atom - 1 */
    pin_str_entry_t *pes_strs;
    uint32_t         pes_str_count;
    uint32_t         pes_str_size;

    /* Variable bindings (xsl:variable / mutable variables) */
    pin_var_binding_t *pes_vars;
    uint32_t           pes_var_count;
    uint32_t           pes_var_size;
    uint32_t           pes_global_var_count; /* The first ones are globals */
    uint32_t           pes_owned;   /* Some binding has had a pvb_own */
    uint32_t           pes_unbuilt; /* Number of PVBF_UNBUILT bindings */
    uint8_t            pes_late_build; /* pin_exec_run_late() is running */
    nus_workspace_t   *pes_late_wsp; /* Names an unbuilt global read */

    /*
     * Fragments built for values.  A rebinding doesn't free the old
     * one, since another variable may still hold it; the end of a
     * scope (a loop item, a call, a template) frees any it made that
     * no remaining variable holds (pin_exec_scope_release).
     */
    nus_node_id_t *pes_frags;
    uint32_t       pes_frag_count;
    uint32_t       pes_frag_size;
    uint32_t       pes_frag_max;	/* Most fragments live at once */

    /* Pending params staged by WITH_PARAM before a CALL */
    pin_pending_param_t *pes_pending;
    uint32_t             pes_pending_count;
    uint32_t             pes_pending_size;

    /* Namespace-binding stack maintained by PIN_OP_NS_PUSH / PIN_OP_NS_POP */
    nus_ns_map_t *pes_ns;
    uint32_t      pes_ns_cur;
    uint32_t      pes_ns_max;

    pin_value_t   pes_result;	/* The running function's func:result */

    /* key() indexes, by key and tree */
    pin_key_index_t *pes_key_indexes;
    uint32_t         pes_key_index_count;
    uint32_t         pes_key_index_max;

    /* document()'s documents, by URI, in load order */
    pin_exec_doc_t *pes_docs;
    uint32_t        pes_doc_count;
    uint32_t        pes_doc_max;

    /*
     * The files open redirects write, innermost last; NULL for one
     * that failed to open, whose output is built and dropped.
     */
    FILE          **pes_redirects;
    uint32_t        pes_redirect_count;
    uint32_t        pes_redirect_max;

    /*
     * Run-time errors reported (pin_exec_error).  The run goes on,
     * since the output may be streamed already, but the transform
     * has failed.
     */
    uint32_t        pes_errors;
} pin_exec_state_t;

/*
 * The sizes of the variable, node-set, string and param tables, saved before a
 * function's arguments are staged, so they can be put back once its
 * result has been taken.
 */
typedef struct pin_exec_marks_s {
    uint32_t pem_vars;		/* pes_var_count */
    uint32_t pem_nodesets;	/* pes_nodeset_count */
    uint32_t pem_strs;		/* pes_str_count */
    uint32_t pem_pending;	/* pes_pending_count */
} pin_exec_marks_t;

/*
 * Execute the op sequence starting at 'start' against 'context_node'.
 * 'rulep' is the template rule whose ops they are, or NULL (a
 * for-each body).  Returns 0 on success, -1 on error.
 */
int
pin_exec_run (pin_exec_state_t *esp, struct pin_parse_s *parsep,
	      nus_op_id_t start, nus_node_id_t context_node,
	      const pin_cur_rule_t *rulep);

/*
 * Apply templates, in 'mode', to the children of 'parent_id' from
 * 'first_id' on, as apply-templates does from the retained tree.
 * Returns 0 on success, -1 on error.
 */
int
pin_exec_apply_nodes (pin_exec_state_t *esp, struct pin_parse_s *parsep,
		      nus_node_id_t parent_id, nus_node_id_t first_id,
		      nus_name_id_t mode);

/*
 * Run a func:function body, with 'nparams' params staged, from inside
 * an XPath evaluation.  'context_node' is the caller's context node.
 * The body's output is thrown away, and its func:result is put in
 * *resultp (null when there's none).  Variables and node-sets the body
 * made are kept, since the result may be one; the caller takes what it
 * needs, then calls pin_exec_marks_restore.  Fragments stay with the
 * caller's scope.
 */
int
pin_exec_run_function (pin_exec_state_t *esp, struct pin_parse_s *parsep,
		       nus_op_id_t start, nus_node_id_t context_node,
		       uint32_t nparams, pin_value_t *resultp);

/* Save the table sizes, before staging a function's arguments */
void
pin_exec_marks_save (pin_exec_state_t *esp, pin_exec_marks_t *pemp);

/*
 * Free what was made since pin_exec_marks_save, apart from fragments
 * and what a remaining variable (a global the function assigned)
 * holds
 */
void
pin_exec_marks_restore (pin_exec_state_t *esp, struct pin_parse_s *parsep,
                        const pin_exec_marks_t *pemp);

/* The context node of the innermost running frame, or the null atom */
nus_node_id_t
pin_exec_context (pin_exec_state_t *esp);

/*
 * Report a run-time error from eval program 'idx', if one was raised
 * since pin_filter_clear_compile_error, and exit.
 */
void
pin_exec_eval_check (struct pin_rulebook_s *rb, uint32_t idx);

/*
 * Run eval program 'idx' with 'node' as the context node, at
 * 'position' of 'size'.  esp holds the variables in scope.  Returns
 * the string value, malloc'd, never NULL.
 */
char *
pin_exec_eval_string (struct pin_rulebook_s *rb, pin_exec_state_t *esp,
                      uint32_t idx, nus_node_id_t node, uint32_t position,
                      uint32_t size);

/*
 * Run the ops that bind global variables, with the document node as
 * their context (null when they read no input).  Unlike pin_exec_run,
 * the bindings and the fragments they hold are kept, for the whole run.
 */
int
pin_exec_run_globals (pin_exec_state_t *esp, struct pin_parse_s *parsep,
		      nus_op_id_t start, nus_node_id_t doc_node);

/*
 * Bind an unbuilt place for each global that the late ops "start"
 * (prb_late_ops) bind, after the early globals, so they stay among
 * the globals whatever is bound later.  Reading one before
 * pin_exec_run_late() fills it is a fatal error.
 */
int
pin_exec_bind_late (pin_exec_state_t *esp, struct pin_parse_s *parsep,
		    nus_op_id_t start);

/*
 * Run the late ops "start", with the document node as their context,
 * filling the places pin_exec_bind_late() made.  No template may be
 * running.
 */
int
pin_exec_run_late (pin_exec_state_t *esp, struct pin_parse_s *parsep,
		   nus_op_id_t start, nus_node_id_t doc_node);

/* Stage one {name, value} pending param for the next call.  Returns 0
 * on success, -1 on OOM. */
int
pin_exec_stage_pending_param (pin_exec_state_t *esp, uint32_t name_atom,
			      pin_value_t v);

/*
 * Dump all rulebooks, rules, and op sequences in human-readable form.
 * Format matches the examples in build/pin-plan.md.
 */
void
pin_exec_dump (struct pin_rulebook_s *rbp, struct pin_parse_s *parsep, FILE *out);

/* Rulebook stack helpers */
int pin_exec_rb_push (pin_exec_state_t *esp, nus_rstate_id_t sid,
		      nus_depth_t depth);
void pin_exec_rb_pop (pin_exec_state_t *esp);

/* Seq-frame stack helpers */
int pin_exec_push_seq_frame (pin_exec_state_t *esp, nus_op_id_t pc,
			     nus_node_id_t ctx);

/* Value stack helpers */
int pin_exec_push (pin_exec_state_t *esp, pin_value_t val);
pin_value_t pin_exec_pop (pin_exec_state_t *esp);
pin_value_t pin_exec_peek (pin_exec_state_t *esp);

/* The newest binding of variable "name_atom", or NULL */
pin_var_binding_t *pin_exec_var_find (pin_exec_state_t *esp,
				      uint32_t name_atom);

/* Nodeset table helpers */
uint32_t pin_exec_nodeset_alloc (pin_exec_state_t *esp);
void pin_exec_nodeset_free (pin_exec_state_t *esp, uint32_t idx);
void pin_exec_state_cleanup (pin_exec_state_t *esp);

/*
 * Free document()'s documents.  Call it before pin_exec_state_cleanup,
 * while the workspace that holds them is open.
 */
void pin_exec_docs_free (pin_exec_state_t *esp, nus_workspace_t *pwp);
int pin_exec_nodeset_append (pin_exec_state_t *esp, uint32_t idx,
			     uint32_t node_atom);

/* Record a fragment, to be freed when the current scope ends */
void pin_exec_frag_add (pin_exec_state_t *esp, nus_node_id_t root);

/* pin_op_id_funcs_gen.h (alloc/free/addr into prb_ops) is included
 * at the bottom of pin_rules.h, after pin_rulebook_t is defined.    */

/* Shared tree-walking utilities called from both pin_exec.c and pin_parse.c */
#include <libnus/nus_workspace.h>

/*
 * Run-time strings: a value of type "type" (PVT_STRING or PVT_NUMBER)
 * holding a copy of str, freed when the current scope ends; and the
 * string of any PVT_STRING or PVT_NUMBER value ("" when empty).
 */
pin_value_t pin_exec_str_value (pin_exec_state_t *esp, pin_value_type_t type,
				 const char *str, size_t len);
const char *pin_exec_value_str (pin_exec_state_t *esp, nus_workspace_t *pwp,
				pin_value_t v);

struct xo_buffer_s;

/*
 * Return the string value of the variable "name_atom" as the running
 * template sees it (between templates, a global), built in "bufp"
 * when needed, or NULL when it has no binding.
 */
const char *
pin_exec_var_string (pin_exec_state_t *esp, nus_workspace_t *pwp,
		     uint32_t name_atom, struct xo_buffer_s *bufp);
void pin_sort_nodes (struct pin_parse_s *parsep, pin_exec_state_t *esp,
                     const char *spec, nus_node_id_t *nodes, uint32_t count);
void pin_exec_eval_expr_append (nus_workspace_t *pwp, nus_node_id_t ctx_node,
                                const char *expr, size_t elen,
                                struct xo_buffer_s *bufp);

#endif /* LIBSLAX_PIN_EXEC_H */
