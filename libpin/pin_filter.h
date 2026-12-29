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
 * libpin data backend for xo_filter's trie/FSM.
 *
 * Wraps xo_filter_create_with_data to supply a pin_workspace-backed
 * data context: element names in the compiled trie are stored as paistr atoms,
 * so the hot-path name comparison is an integer equality check rather
 * than a string compare.
 */

#ifndef LIBSLAX_PIN_FILTER_H
#define LIBSLAX_PIN_FILTER_H

#include <stddef.h>
#include <libxo/xo.h>
#include <libpsu/psuerror.h>
#include <libnus/nus_workspace.h>
#include <libpin/pin_rules.h>

struct xo_filter_s;
typedef struct xo_filter_s xo_filter_t;
struct xo_xparse_data_s;

/*
 * Create an xo_filter backed by a pin workspace.
 *
 * The caller retains ownership of pwp and xop.  The returned filter
 * and its data context are freed when the filter is destroyed via the normal
 * xo_filter destroy path.
 *
 * XPath expressions are added with xo_filter_add_one(); the filter is
 * driven by calling the outer xo_filter_ops_t functions (open_container,
 * close_container, key, get_status, etc.) exactly as for any other filter.
 */
xo_filter_t *
pin_filter_create (xo_handle_t *xop, nus_workspace_t *pwp);

/*
 * Free a filter from pin_filter_create or pin_filter_create_eval.
 * pin_parse_set_filter only borrows the filter, so the caller frees
 * it after pin_parse_destroy.  NULL is ignored.
 */
void
pin_filter_destroy (xo_filter_t *xfp);

/*
 * Create the filter for compiled XPath expressions.  Its ops give
 * libxo node-sets over the retained tree, so the context node
 * (xo_eval_prog_run_ctx's xec_node, from pin_filter_eval_node) is
 * where paths start.
 */
xo_filter_t *
pin_filter_create_eval (xo_handle_t *xop, nus_workspace_t *pwp);

uint32_t
pin_filter_eval_node (nus_node_id_t id);

/*
 * Add one alternative of a parsed match pattern to a filter returned
 * by pin_filter_create: 'alt' is a node in 'src_xdp' (see
 * xo_filter_add_parsed).  'rid' is recorded in the terminal trie node,
 * so when the filter reports XO_STATUS_FULL, the matching rule comes
 * straight from xo_filter_walk_get_action.
 *
 * 'priority' is the pattern's XSLT priority (explicit priority= or the
 * computed default); 'import_prec' is its import precedence (see
 * pin_rulebook_apply_add).  Two templates can register patterns that land on
 * the same trie node (e.g. "author" and "author[life-span/born]" both
 * terminate on the "author" node, or the same pattern redefined by an
 * importing stylesheet); import_prec and priority decide which one's
 * action/predicate the node keeps, in the same order and with the same
 * precedence as pin_rulebook_apply_add's Patricia-tree conflict resolution.
 */
int
pin_filter_add_parsed (xo_filter_t *xfp, struct xo_xparse_data_s *src_xdp,
		       ssize_t alt, nus_rule_id_t rid, double priority,
		       int16_t import_prec);

/*
 * Set the raw XML attribute string for the element about to be walked open.
 * Must be called immediately before pin_filter_walk_open (or
 * xo_filter_walk_open) so that xfdo_value_of can resolve attribute values
 * for predicate evaluation.  'attribs' may be NULL when there are none.
 */
void
pin_filter_set_attribs (xo_filter_t *xfp, const char *attribs);

/*
 * Record the retained-tree node id for the element currently open at the
 * filter's current depth, so that multi-element predicate paths (e.g.
 * "life-span/born") can be resolved against the mmap tree.  Call this
 * once the caller has created (or reused) the node for the element most
 * recently passed to pin_filter_walk_open/xo_filter_walk_open.
 */
void
pin_filter_set_cur_node (xo_filter_t *xfp, nus_node_id_t node);

/*
 * Set the parser whose exec state runs func:function bodies called
 * from this filter's expressions.
 */
struct pin_parse_s;
void
pin_filter_set_parse (xo_filter_t *xfp, struct pin_parse_s *parsep);

/*
 * Set the exec state that xfdo_variable_of resolves $name references
 * against, for filters created to evaluate PIN_OP_EVAL expressions.
 * Call this before each run; 'esp' may be NULL.
 */
void
pin_filter_set_esp (xo_filter_t *xfp, pin_exec_state_t *esp);

/*
 * Move the eval filter's node-set 'ns' into the exec state's node-set
 * table, so it can sit on the value stack or in a variable.  'ns' is
 * freed either way.  Returns the new slot, or UINT32_MAX.
 */
uint32_t
pin_filter_ns_take (xo_filter_t *xfp, uint32_t ns);

/*
 * Is the eval filter's node-set 'ns' non-empty?  'ns' is freed.
 */
bool
pin_filter_ns_test (xo_filter_t *xfp, uint32_t ns);

/*
 * Set the rulebook whose global variables back $name references that
 * no local binding answers.
 */
struct pin_rulebook_s;
void
pin_filter_set_rulebook (xo_filter_t *xfp, struct pin_rulebook_s *prbp);

/*
 * Record the in-scope prefix/uri bindings (the compiler's namespace
 * stack, innermost last) that an XPath expression is being compiled
 * "at", so that xfdo_find_function can resolve a namespace prefix
 * against one of them before falling back to the pin_dyn_ops_t
 * provider's pdo_resolve_prefix.  Call this immediately before
 * compiling an expression (e.g. before xo_eval_compile); 'bindings' is
 * retained by pointer, not copied, so it must stay valid for the
 * compile (a compiler's own pin_op_cursor_t namespace stack fits this).
 * 'bindings' may be NULL (with count 0), which simply disables the
 * in-scope lookup for that compile (every prefix then falls straight
 * through to pdo_resolve_prefix, the pre-step-5 behavior).
 */
void
pin_filter_set_compile_ns (xo_filter_t *xfp, const nus_ns_map_t *bindings,
			    size_t count);

/*
 * Return TRUE if name, a function name as written, is a node-set()
 * or slax-ext:no-rtf() that turns a result tree fragment into a
 * node-set, resolving its prefix with the bindings in scope.
 */
int
pin_filter_is_node_set (xo_filter_t *xfp, const nus_ns_map_t *bindings,
			size_t count, const char *name);

/*
 * Return the stylesheet's func:function that name, a function name as
 * written, calls, resolving its prefix with the bindings set by
 * pin_filter_set_compile_ns, or NULL if it isn't one.
 */
pin_function_t *
pin_filter_function_lookup (xo_filter_t *xfp, pin_rulebook_t *rb,
			    const char *name);

/*
 * Message from the most recent xo_eval_compile()/evaluation failure
 * reported through this backend's xfdo_error, or NULL if none is
 * pending.  Only meaningful immediately after a failing call into the
 * filter; clear it with pin_filter_clear_compile_error() before that
 * call so a stale message from an earlier, unrelated failure can't be
 * mistaken for this one.
 */
const char *
pin_filter_last_compile_error (void);

/*
 * Report an XPath failure clang-style: the location, the source line
 * with a caret, and the message.  'expr' is the expression's text and
 * 'node_line' the line of 'fn' its element starts on; 'eline'/'ecol'
 * (1-based) place the caret within 'expr'.  'severity' is a
 * PSU_COMPLAIN_* value.  pin_report_run_fail() does this as a "fatal
 * error" for the most recent run-time failure (see
 * xo_eval_run_fail_info()), falling back to 'msg' when libxo has no
 * location for it.
 */
PSU_PRINTFLIKE(7, 8)
void
pin_report_expr (const char *fn, int node_line, const char *expr,
		 unsigned eline, unsigned ecol, int severity,
		 const char *fmt, ...);

void
pin_report_run_fail (const char *fn, int node_line, const char *expr,
		     const char *msg);

/*
 * Report a diagnostic clang-style at the element named 'qname' (may be
 * NULL) starting on 'line' of 'fn', echoing the source line with a
 * caret under the start tag.  'severity' is a PSU_COMPLAIN_* value.
 */
void
pin_report_nodev (const char *fn, int line, const char *qname,
		  int severity, const char *fmt, va_list vap);

/*
 * Report a diagnostic at 'locp', a location the compiler recorded,
 * naming the file by its base name as libxslt does.  With a column on a readable line, the line is echoed with a caret
 * at the column; otherwise only the location is given.  'severity' is
 * a PSU_COMPLAIN_* value.
 */
PSU_PRINTFLIKE(4, 5)
void
pin_report_src (nus_workspace_t *pwp, const nus_srcloc_t *locp,
		int severity, const char *fmt, ...);

/* pin_report_src, with the arguments in 'vap' */
void
pin_report_srcv (nus_workspace_t *pwp, const nus_srcloc_t *locp,
		 int severity, const char *fmt, va_list vap);

void
pin_filter_clear_compile_error (void);

/*
 * Name/description/argument-hint of the function most recently
 * resolved via the pin_dyn_ops_t provider (e.g. "bit:and", "requires 2
 * bit-strings", "(left, right)"), or all NULL if none is on record.
 * Only meaningful immediately after a failing xo_eval_compile() whose
 * failure was an arity mismatch on a dynamically-resolved function;
 * used to build a "consider: ..." diagnostic hint.
 */
void
pin_filter_last_function_help (const char **namep, const char **descp,
				const char **arghelpp);

/*
 * Return what a call of the XSLT function 'name' (unprefixed, one pin
 * provides, such as lang()) reads beyond its arguments, as XO_REACH_*
 * bits; XO_REACH_SELF for any other name.
 */
unsigned
pin_filter_unprefixed_reach (const char *name);

/*
 * The reach of a call to the prefixed function 'name' beyond its
 * arguments, for a provider function pin knows about (slax:evaluate
 * reaches anywhere); XO_REACH_SELF for any other name.  The prefix
 * resolves through the bindings set by pin_filter_set_compile_ns.
 * '*whyp' gets the function's name when the reach isn't SELF.
 */
unsigned
pin_filter_prefixed_reach (xo_filter_t *xfp, const char *name,
			   const char **whyp);

/*
 * Return true if the pin_dyn_ops_t provider runs the extension element
 * local@uri, so copying it as a literal would be wrong.  False when
 * there's no provider, as with libxslt, which copies an extension
 * element it doesn't know.
 */
bool
pin_filter_has_element (const char *local, const char *uri);

/* Redirect elements, by pin_filter_redirect_kind() */
#define PIN_REDIRECT_KIND_NONE  0 /* Not a redirect element */
#define PIN_REDIRECT_KIND_XALAN 1 /* redirect:write */
#define PIN_REDIRECT_KIND_EXSLT 2 /* exsl:document */
#define PIN_REDIRECT_KIND_SAXON 3 /* saxon:output */

/*
 * Return which redirect element local@uri is, or
 * PIN_REDIRECT_KIND_NONE.  pin runs these when the provider has them.
 */
int
pin_filter_redirect_kind (const char *local, const char *uri);

/*
 * Return TRUE if the provider has somewhere to write slax:trace
 * output (slaxproc's -t file).  FALSE when there's no provider.
 */
int
pin_filter_trace_enabled (void);

/*
 * Write the slax:trace value 'v' through the provider.  'xfp' is the
 * rulebook's eval filter, whose data copies nodes to libxml2.
 */
void
pin_filter_trace (xo_filter_t *xfp, pin_exec_state_t *esp, pin_value_t v);

#endif /* LIBSLAX_PIN_FILTER_H */
