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
 * Body instruction set for the template body FSM.
 *
 * Each xsl:template body is compiled into a linked list of nus_body_instr_t
 * nodes stored in the rulebook's prb_body_instrs pool.  At runtime the
 * body FSM in pin_parse.c executes the instruction list, pausing at a
 * streaming for-each (BIA_FOR_EACH) and resuming when the matched
 * element closes.
 *
 * Only pin_compile_rule() builds a body, for a template with a
 * streamable for-each whose other content reads only attributes (see
 * pin_subtree_attrs_only()).  The numbering keeps gaps where the
 * instructions such a body can't hold used to be.
 */

#ifndef LIBSLAX_PIN_BODY_H
#define LIBSLAX_PIN_BODY_H

#include <parrotdb/pacommon.h>
#include <parrotdb/pafixed.h>
#include <libnus/nus_common.h>
#include <libnus/nus_node.h>
#include <libxo/xo.h>
#include <libxo/xo_buf.h>
#include <libnus/nus_code.h>

/*
 * Body instruction type codes.
 */
#define BIA_NONE        0   /* Sentinel / null instruction */
#define BIA_EMIT_OPEN   1   /* Emit static open tag to output */
#define BIA_EMIT_TEXT   2   /* Emit static text content to output */
#define BIA_EMIT_CLOSE  3   /* Emit static close tag to output */
#define BIA_VALUE_OF    7   /* Emit the matched element's attribute nbi_select */
#define BIA_JUMP        8   /* Unconditional fall-through join point (follows nbi_next) */
#define BIA_IF          9   /* Conditional: if true, follow nbi_next; if false, nbi_else */
#define BIA_GOTO       10   /* Unconditional jump to nbi_else (used for else-branch skip) */
#define BIA_FOR_EACH   11   /* Streaming for-each: nbi_select=path,
				nbi_filter_idx=atom of the body's op sequence,
				nbi_eval_idx=keep-set (see PBMODE_FOR_EACH_STREAM) */
#define BIA_ELEMENT_OPEN  14  /* xsl:element open: nbi_select=name-AVT, nbi_text=attrs-AVT */
#define BIA_ELEMENT_CLOSE 15  /* close the last BIA_ELEMENT_OPEN element */
#define BIA_ATTRIB        16  /* xsl:attribute: nbi_tag=name, nbi_text=value-AVT */
#define BIA_MESSAGE_OPEN  18  /* xsl:message: start text capture */
#define BIA_MESSAGE_CLOSE 19  /* xsl:message: flush capture to stderr; nbi_tag != null -> terminate */
#define BIA_COMMENT_OPEN  20  /* xsl:comment: start text capture */
#define BIA_COMMENT_CLOSE 21  /* xsl:comment: flush capture as XML comment */
#define BIA_APPLY         22  /* Streaming apply-templates of the children
				 (see PBMODE_APPLY_STREAM) */
#define BIA_COPY_OF       23  /* Streaming copy-of: nbi_select=null for
				 ".", else one child step ("*" or a name);
				 nbi_filter_idx=PIN_COPY_NODES for node()
				 (see PBMODE_COPY_STREAM) */
#define BIA_VALUE_SELF    24  /* Streaming value-of "." (see
				 PBMODE_VALUE_STREAM) */

/* nbi_filter_idx of a BIA_COPY_OF of "node()" */
#define PIN_COPY_NODES    1

/*
 * A streamed for-each item's descendants are kept by its keep-set (see
 * pin_keep_t).  For a level below the item: everything is kept, or
 * nothing.
 */
#define PIN_KEEP_ALL 0
#define PIN_KEEP_NONE UINT32_MAX

/* Levels below an item that a keep-set names (see XO_REACH_NAMES_MAX) */
#define PIN_KEEP_LEVELS 33

/*
 * Which comments and PIs ("misc") an element keeps in the store: none,
 * all in its subtree, or as an index into prb_keeps, the node whose
 * pk_misc and children say.  Zero is none, so a cleared frame or rule
 * keeps none.
 */
#define PIN_MISC_NONE 0
#define PIN_MISC_ALL UINT32_MAX

/*
 * Body execution modes (for pin_body_frame_t.pbf_mode).
 */
typedef uint8_t pin_body_mode_t;

#define PBMODE_NONE          0   /* Not executing a body */
#define PBMODE_EXEC          1   /* Running EMIT_* instructions; no input consumed */
#define PBMODE_FOR_EACH_STREAM 7 /* Streaming BIA_FOR_EACH: the matched element is not
				    retained; children not named by the select are
				    dropped, and each one that is enters
				    PBMODE_FOR_EACH_ITEM */
#define PBMODE_FOR_EACH_ITEM 8   /* Retaining one streaming for-each item; the body runs
				    against it when it closes, then back to
				    PBMODE_FOR_EACH_STREAM */
#define PBMODE_APPLY_STREAM 9   /* Streaming BIA_APPLY: the matched element
				    is open as a pass, so each child is
				    dispatched as it opens; the body resumes
				    at the element's close (for match="/",
				    the root element's) */
#define PBMODE_COPY_STREAM 10   /* Streaming BIA_COPY_OF: the matched
				    element (or its selected children) is
				    copied to the output as it arrives,
				    without dispatch; the body resumes at
				    the element's close */
#define PBMODE_VALUE_STREAM 11  /* Streaming BIA_VALUE_SELF: the matched
				    element is open as a pass, and only
				    its text goes to the output; the body
				    resumes at the element's close */

/*
 * One frame on the body execution stack.
 * A new frame is pushed each time a rule with nr_body fires.
 */
typedef struct pin_body_frame_s {
    nus_body_instr_id_t pbf_pc;         /* Next instruction to run on resume */
    pin_body_mode_t pbf_mode;           /* Current body execution mode */
    nus_name_id_t pbf_match_name;       /* Name of the matched input element */
    const char *pbf_match_prefix;       /* Namespace prefix of matched element */
    char *pbf_match_attribs;            /* Attribute string from matched element open */
    nus_depth_t pbf_copy_depth;         /* Input depth of the matched element */
    uint8_t pbf_at_open;                /* Running at the matched element's open,
					    before it is in the store */
    uint8_t pbf_match_framed;           /* The matched element was opened for
					    PBMODE_FOR_EACH_STREAM, and is closed
					    when the mode ends */
    uint32_t pbf_stream_ops;            /* PBMODE_FOR_EACH_STREAM/ITEM: atom of the
					    op sequence run for each item */
    nus_name_id_t pbf_stream_select;    /* PBMODE_FOR_EACH_STREAM: the select, a path
					    of child steps */
    nus_depth_t pbf_stream_steps;       /* PBMODE_FOR_EACH_STREAM: steps in the select */
    uint32_t pbf_keep_root;             /* PBMODE_FOR_EACH_STREAM: the items'
					    keep-set (see pin_keep_t) */
    uint32_t pbf_misc_root;             /* PBMODE_FOR_EACH_STREAM: the items'
					    misc set (see PIN_MISC_NONE) */
    uint32_t pbf_keep[PIN_KEEP_LEVELS]; /* PBMODE_FOR_EACH_ITEM: the keep-set
					    node of the open element at each
					    level below the item, or
					    PIN_KEEP_ALL or PIN_KEEP_NONE */
    char *pbf_attribs_owned;            /* Heap copy of pbf_match_attribs, made when the
					    body outlives the open event that supplied
					    them (a streaming for-each); freed with the
					    frame */
    uint32_t pbf_position;              /* PBMODE_FOR_EACH_STREAM/ITEM: 1-based
					    position of the current item */
    uint8_t pbf_doc_context;            /* The match="/" rule: its context is
					    the document node, so BIA_APPLY
					    dispatches the root element */
} pin_body_frame_t;

/*
 * Body execution state embedded in pin_insert_t.
 * pbe_depth is the number of active body frames (0 = idle).
 */
typedef struct pin_body_exec_s {
    pin_body_frame_t *pbe_stack;   /* heap-allocated frame stack, pbe_size entries */
    int pbe_depth;
    int pbe_size;
} pin_body_exec_t;

#endif /* LIBSLAX_PIN_BODY_H */
