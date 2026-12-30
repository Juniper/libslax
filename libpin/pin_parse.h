/*
 * Copyright (c) 2016, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer (phil@) June 2016
 */

#ifndef LIBSLAX_PIN_PARSE_H
#define LIBSLAX_PIN_PARSE_H

#include <libpin/pin_insert.h>

typedef unsigned pin_parse_flags_t;

/*
 * Forward declaration so xo_filter_t * can appear in pin_parse_t
 * without requiring callers to pull in the full xo_filter.h header.
 */
struct xo_filter_s;
typedef struct xo_filter_s xo_filter_t;

/*
 * XSLT execution context.  Tracks the current mode and, in future,
 * variable bindings, the current input node, and a frame stack for
 * recursive xsl:apply-templates invocations.
 */
typedef struct pin_context_s {
    const char *pctx_mode;	/* Current XSLT mode (NULL = default mode) */
} pin_context_t;

/*
 * The state of the parser, meant to be both a handle to parsing
 * functionality as well as a means of restarting parsing.
 */
typedef struct pin_parse_s {
    pin_parse_flags_t pp_flags;  /* Flags for this parser */
    nus_source_t *pp_srcp;	/* Source of incoming tokens */
    pin_rulebook_t *pp_rulebook;	/* Current set of rules */
    nus_rule_t pp_default_rule;	/* Default rule for parsing */
    pin_insert_t *pp_insert;	/* Insertion point */
    xo_filter_t *pp_filter;	/* Optional default-mode XPath filter (pin_filter_create);
				 * named modes have their own filters, stored in
				 * pp_rulebook and looked up by mode id -- see
				 * pin_parse_current_filter() in pin_parse.c */
    pin_context_t pp_context;	/* Execution context (mode, etc.) */
    int pp_root_rule_fired;	/* Non-zero after match="/" rule has fired */
    int pp_root_dispatch;	/* The match="/" rule's BIA_APPLY paused:
				   dispatch the root element as usual */
    int pp_globals_built;	/* Non-zero after prb_global_ops has run */
    int pp_late_bound;		/* Non-zero after pin_exec_bind_late() */
    uint32_t pp_late_built;	/* The late groups built (bits), whose
				   plg_ops have run */
    pin_exec_state_t pp_exec;	/* Op-dispatch execution state */
    int pp_capture;            /* 1=message, 2=comment, 3=PI: text capture active */
    unsigned pp_cap_name;      /* PI target name atom */
    char *pp_cap_data;         /* Heap-allocated capture buffer */
    int pp_cap_len;
    int pp_cap_size;
    nus_node_type_t pp_last_structural; /* Last OPEN or CLOSE token (0=none) */
    char *pp_ws_pending;       /* Buffered whitespace from open/? context */
    int pp_ws_pending_len;     /* Length of pp_ws_pending */
    uint8_t *pp_strip_stack;    /* per-depth strip mode (PIN_STRIP_*), heap-allocated */
    uint32_t pp_strip_len;      /* number of entries in use */
    uint32_t pp_strip_size;     /* allocated capacity */
    uint8_t *pp_dns_stack;	/* per-depth: a default namespace is in
				 * scope (parallel to pp_strip_stack) */
    nus_boolean_t pp_dns_seen;	/* The input has declared a default
				 * namespace */
    struct nus_output_s *pp_result; /* Fan-out of the attached sinks */
    struct nus_output_stack_s *pp_dests; /* Output destinations; top is current */
    struct nus_output_stack_s *pp_builds; /* Fragments being built; top is current */
    int pp_output_state;	/* PIN_OUTPUT_STATE_* */
    char *pp_input_url;		/* The input's name, a base for
				 * document(); NULL for stdin */
    unsigned pp_indent_width;	/* Output indent per level (0 = the
				 * method's own) */
} pin_parse_t;

/* Values for pp_output_state */
#define PIN_OUTPUT_STATE_NONE	 0 /* Not started */
#define PIN_OUTPUT_STATE_STARTED 1 /* "start" has been sent */
#define PIN_OUTPUT_STATE_DONE	 2 /* "finish" has been sent */

/* Flags for pp_flags: */
#define PIN_PF_DEBUG		(1<<0) /* Make some debug output */
#define PIN_PF_STORE		(1<<1) /* No default output: the store
					  is the result */

#define PIN_STATE_EOL		0 /* Indicates end-of-list/invalid state */
#define PIN_STATE_INITIAL	1 /* Initial parser state */

typedef int (*pin_parse_emit_fn)(pin_parse_t *, nus_node_type_t,
				nus_node_id_t node_atom, nus_node_t *,
				const char *, void *);

static inline pin_parse_flags_t
pin_parse_flags_get (pin_parse_t *pxp)
{
    return pxp->pp_flags;
}

static inline int
pin_parse_flags_isset (pin_parse_t *pxp, pin_parse_flags_t flags)
{
    return (pxp->pp_flags & flags) ? 1 : 0;
}

static inline void
pin_parse_flags_set (pin_parse_t *pxp, pin_parse_flags_t flags)
{
    pxp->pp_flags |= flags;
}

static inline void
pin_parse_flags_clear (pin_parse_t *pxp, pin_parse_flags_t flags)
{
    pxp->pp_flags &= ~flags;
}

static inline nus_rstate_t *
pin_parse_stack_state (pin_parse_t *parsep)
{
    pin_insert_t *pip = parsep->pp_insert;
    return pip->pin_stack[pip->pin_depth].ps_statep;
}

pin_parse_t *
pin_parse_open (pa_mmap_t *pmap, nus_workspace_t *pwp, const char *name,
	       const char *filename, nus_source_flags_t flags);

void
pin_parse_destroy (pin_parse_t *parsep);

int
pin_parse (pin_parse_t *parsep);

void
pin_parse_dump (pin_parse_t *parsep);

/*
 * The most nodes the store held at once during the parse.
 */
uint32_t
pin_parse_store_high_water (pin_parse_t *parsep);

/*
 * The most fragments (values built from content) live at once.
 */
uint32_t
pin_parse_frag_high_water (pin_parse_t *parsep);

void
pin_parse_emit (pin_parse_t *parsep, pin_parse_emit_fn func, void *opaque);

void
pin_parse_emit_xml (pin_parse_t *parsep, FILE *out);

struct nus_output_s;		/* See nus_output.h */
struct nus_output_funcs_s;
struct nus_output_stack_s;

void
pin_parse_emit_sink (pin_parse_t *parsep, const struct nus_output_s *sinkp);

/*
 * Attach a sink before the parse.  Output is sent to it as it is
 * made, rather than built in the store; more than one sink can be
 * attached, and each gets every event.  Returns 0 or -1.
 */
int
pin_parse_add_output (pin_parse_t *parsep,
		      const struct nus_output_funcs_s *funcs, void *opaque);

struct nus_output_stream_s;

/*
 * Attach a selector writing to "streamp" (which the caller owns and
 * keeps open until pin_parse_destroy()).  The method is "name", or
 * the one the rulebook names (so set the rulebook first), or "xml".
 * "flags" are PIN_OUTPUT_SELECT_F_* (pin_output_select.h).  Returns
 * 0, or -1 (with the error reported) for an unknown method.
 */
int
pin_parse_add_output_method (pin_parse_t *parsep, const char *name,
                             const struct nus_output_stream_s *streamp,
                             unsigned flags);

/*
 * Attach an XML sink writing to "out", using the rulebook's output
 * settings (so set the rulebook first).
 */
int
pin_parse_add_output_xml (pin_parse_t *parsep, FILE *out);

/*
 * Build a fragment: until the matching pin_parse_build_pop(), all
 * output goes to it instead of to the current destination.  "root"
 * is a fragment to append to, or the null atom for a new one.
 * Returns the fragment's root, or the null atom on failure (and then
 * there is nothing to pop).
 */
nus_node_id_t
pin_parse_build_push (pin_parse_t *parsep, nus_node_id_t root);

/* End the innermost build; returns its fragment's root */
nus_node_id_t
pin_parse_build_pop (pin_parse_t *parsep);

/*
 * Send all output to "sinkp" (a redirect's file), as a build does,
 * until the matching pin_parse_sink_pop().  The parse owns the sink
 * from here on, even on failure.  Returns 0, or -1 on failure (and
 * then there is nothing to pop).
 */
int
pin_parse_sink_push (pin_parse_t *parsep, struct nus_output_s *sinkp);

/* Finish and free the innermost build or sink */
void
pin_parse_sink_pop (pin_parse_t *parsep);

void
pin_parse_set_rulebook (pin_parse_t *parsep, pin_rulebook_t *rulebook);

void
pin_parse_set_default_rule (pin_parse_t *parsep, nus_action_type_t type);

void
pin_parse_passthru (pin_parse_t *parsep, int enable);

/*
 * Attach an XPath filter to the parser.  When set, the filter FSM is
 * advanced on every element open/close; elements whose subtree cannot
 * match any pattern are discarded without consulting the rulebook.
 * Pass NULL to detach.  The caller retains ownership of xfp.
 */
void
pin_parse_set_filter (pin_parse_t *parsep, xo_filter_t *xfp);

/*
 * Set the current XSLT execution mode on the parser context.
 * Dispatch will only fire rules whose compiled mode matches 'mode'.
 * Pass NULL to select default-mode (no mode= attribute) templates.
 */
void
pin_parse_set_mode (pin_parse_t *parsep, const char *mode);

/*
 * Set the spaces per level for indented output (0, the default, is
 * each method's own).  It applies to sinks added after it, and to
 * redirects.
 */
void
pin_parse_set_indent_width (pin_parse_t *parsep, unsigned width);

/*
 * Override a top-level parameter by name=value strings.
 * The parameter must already be declared in the compiled rulebook
 * (via xsl:param); a warning is emitted if it is not.
 * Returns 0 on success, -1 if the parameter was not declared.
 */
int
pin_parse_set_param (pin_parse_t *parsep, const char *name, const char *value);

static inline nus_workspace_t *
pin_parse_workspace (pin_parse_t *parsep)
{
    return parsep->pp_insert->pin_tree->nt_workspace;
}

nus_name_id_t
pin_parse_namepool_atom (pin_parse_t *parsep, const char *name);

/*
 * The mode an element is dispatched in: the parse-wide mode, or null
 * for the default mode.
 */
nus_name_id_t
pin_parse_current_mode (pin_parse_t *parsep);

/*
 * The number of run-time errors the parse's transform reported.  Each
 * is reported as it happens and the run goes on, since the output may
 * be written already, but a non-zero count means the transform failed.
 */
unsigned
pin_parse_error_count (pin_parse_t *parsep);

const char *
pin_parse_namepool_string (pin_parse_t *parsep, nus_name_id_t name_id);

void
pin_parse_set_rulebook (pin_parse_t *parsep, pin_rulebook_t *rulebook);

void
pin_node_dump (nus_workspace_t *pwp, nus_node_type_t op,
	      nus_node_t *nodep, nus_node_id_t atom);

/* Low-level tree insertion (used by the op-dispatch engine) */
void
pin_insert_open (pin_parse_t *parsep, nus_name_id_t name_id,
		 const char *prefix, const char *name, char *attribs,
		 nus_action_type_t type);
void
pin_insert_open_uri (pin_parse_t *parsep, nus_name_id_t name_id,
		     const char *prefix, const char *uri, const char *name,
		     char *attribs, nus_action_type_t type);
void
pin_insert_open_typed (pin_parse_t *parsep, nus_name_id_t name_id,
		       const char *prefix, const char *name, char *attribs,
		       nus_action_type_t type, back_data_type_t data_type);

/*
 * Capture helpers: redirect pin_insert_text to an internal buffer.
 * mode: 1=message, 2=comment, 3=PI.  name_atom: PI target (for mode 3).
 * pin_capture_flush ends the capture and acts on the buffer.
 */
void
pin_capture_start (pin_parse_t *parsep, int mode, unsigned name_atom);

void
pin_capture_flush (pin_parse_t *parsep);

void
pin_insert_close (pin_parse_t *parsep, const char *prefix, const char *name);

void
pin_insert_attrib_pair (pin_parse_t *parsep, const char *name, const char *value);

void
pin_insert_attrib_ns (pin_parse_t *parsep, const char *prefix,
		      const char *uri, const char *name, const char *value);

/*
 * Pick a prefix for an attribute in namespace "uri" whose name has
 * none: "ns_1", or the first free "ns_1_N".  Returns it, in "xbp".
 */
const char *
pin_insert_ns_prefix (pin_parse_t *parsep, const char *uri,
		      xo_buffer_t *xbp);

void
pin_insert_text (pin_parse_t *parsep, const char *data, size_t len,
		 nus_node_type_t type);

/* pin_insert_text for a value of a known type (BACK_DATA_TYPE_*) */
void
pin_insert_text_typed (pin_parse_t *parsep, const char *data, size_t len,
		       nus_node_type_t type, back_data_type_t data_type);

/* pin_insert_text_typed(), written unescaped if "noesc" */
void
pin_insert_text_esc (pin_parse_t *parsep, const char *data, size_t len,
		     nus_node_type_t type, back_data_type_t data_type,
		     nus_boolean_t noesc);

#endif /* LIBSLAX_PIN_PARSE_H */
