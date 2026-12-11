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
    pin_source_t *pp_srcp;	/* Source of incoming tokens */
    pin_rulebook_t *pp_rulebook;	/* Current set of rules */
    pin_rule_t pp_default_rule;	/* Default rule for parsing */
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
    pin_exec_state_t pp_exec;	/* Op-dispatch execution state */
    int pp_capture;            /* 1=message, 2=comment, 3=PI: text capture active */
    unsigned pp_cap_name;      /* PI target name atom */
    char *pp_cap_data;         /* Heap-allocated capture buffer */
    int pp_cap_len;
    int pp_cap_size;
    pin_node_type_t pp_last_structural; /* Last OPEN or CLOSE token (0=none) */
    char *pp_ws_pending;       /* Buffered whitespace from open/? context */
    int pp_ws_pending_len;     /* Length of pp_ws_pending */
    uint8_t *pp_strip_stack;    /* per-depth strip mode (PIN_STRIP_*), heap-allocated */
    uint32_t pp_strip_len;      /* number of entries in use */
    uint32_t pp_strip_size;     /* allocated capacity */
    uint8_t *pp_dns_stack;	/* per-depth: a default namespace is in
				 * scope (parallel to pp_strip_stack) */
    pin_boolean_t pp_dns_seen;	/* The input has declared a default
				 * namespace */
    struct pin_output_s *pp_result; /* Fan-out of the attached sinks */
    struct pin_output_stack_s *pp_dests; /* Output destinations; top is current */
    struct pin_output_stack_s *pp_builds; /* Fragments being built; top is current */
    int pp_output_state;	/* PIN_OUTPUT_STATE_* */
} pin_parse_t;

/* Values for pp_output_state */
#define PIN_OUTPUT_STATE_NONE	 0 /* Not started */
#define PIN_OUTPUT_STATE_STARTED 1 /* "start" has been sent */
#define PIN_OUTPUT_STATE_DONE	 2 /* "finish" has been sent */

/* Flags for pp_flags: */
#define PIN_PF_DEBUG		(1<<0) /* Make some debug output */

#define PIN_STATE_EOL		0 /* Indicates end-of-list/invalid state */
#define PIN_STATE_INITIAL	1 /* Initial parser state */

typedef int (*pin_parse_emit_fn)(pin_parse_t *, pin_node_type_t,
				pin_node_id_t node_atom, pin_node_t *,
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

static inline pin_rstate_t *
pin_parse_stack_state (pin_parse_t *parsep)
{
    pin_insert_t *pip = parsep->pp_insert;
    return pip->pin_stack[pip->pin_depth].ps_statep;
}

pin_parse_t *
pin_parse_open (pa_mmap_t *pmap, pin_workspace_t *pwp, const char *name,
	       const char *filename, pin_source_flags_t flags);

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

struct pin_output_s;		/* See pin_output.h */
struct pin_output_funcs_s;
struct pin_output_stack_s;

void
pin_parse_emit_sink (pin_parse_t *parsep, const struct pin_output_s *sinkp);

/*
 * Attach a sink before the parse.  Output is sent to it as it is
 * made, rather than built in the store; more than one sink can be
 * attached, and each gets every event.  Returns 0 or -1.
 */
int
pin_parse_add_output (pin_parse_t *parsep,
		      const struct pin_output_funcs_s *funcs, void *opaque);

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
pin_node_id_t
pin_parse_build_push (pin_parse_t *parsep, pin_node_id_t root);

/* End the innermost build; returns its fragment's root */
pin_node_id_t
pin_parse_build_pop (pin_parse_t *parsep);

void
pin_parse_set_rulebook (pin_parse_t *parsep, pin_rulebook_t *rulebook);

void
pin_parse_set_default_rule (pin_parse_t *parsep, pin_action_type_t type);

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
 * Override a top-level parameter by name=value strings.
 * The parameter must already be declared in the compiled rulebook
 * (via xsl:param); a warning is emitted if it is not.
 * Returns 0 on success, -1 if the parameter was not declared.
 */
int
pin_parse_set_param (pin_parse_t *parsep, const char *name, const char *value);

static inline pin_workspace_t *
pin_parse_workspace (pin_parse_t *parsep)
{
    return parsep->pp_insert->pin_tree->pt_workspace;
}

pin_name_id_t
pin_parse_namepool_atom (pin_parse_t *parsep, const char *name);

/*
 * The mode an element is dispatched in: the parse-wide mode, or null
 * for the default mode.
 */
pin_name_id_t
pin_parse_current_mode (pin_parse_t *parsep);

const char *
pin_parse_namepool_string (pin_parse_t *parsep, pin_name_id_t name_id);

void
pin_parse_set_rulebook (pin_parse_t *parsep, pin_rulebook_t *rulebook);

void
pin_node_dump (pin_workspace_t *pwp, pin_node_type_t op,
	      pin_node_t *nodep, pin_node_id_t atom);

/*
 * Append name="value" to the attribute string in "buf" (of "size"
 * bytes) at "pos", with a separating space after the first.  The
 * value is escaped (see pin_output_escape_char), at most 6 bytes per
 * character ("&quot;").  Returns the new end, with buf
 * NUL-terminated there; an attribute that doesn't fit is left out.
 */
size_t
pin_parse_format_attrib (char *buf, size_t size, size_t pos,
			 const char *name, const char *value);

/* Low-level tree insertion (used by the op-dispatch engine) */
void
pin_insert_open (pin_parse_t *parsep, pin_name_id_t name_id,
		 const char *prefix, const char *name, char *attribs,
		 pin_action_type_t type);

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
		 pin_node_type_t type);

#endif /* LIBSLAX_PIN_PARSE_H */
