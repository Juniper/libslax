/*
 * Copyright (c) 2016, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer, October 2026
 *
 * Callback hook by which a dynamic-loading provider (libslax, via
 * slaxEnable()) gives libpin a way to resolve "prefix:local(...)" XPath
 * function calls that libpin's own compiled-evaluator built-in table
 * does not recognize, without libpin linking against libslax or
 * libxslt itself. See build/plans/slax-funcs.rst, Part 1.
 */

#ifndef LIBSLAX_PIN_DYN_H
#define LIBSLAX_PIN_DYN_H

#include <libxo/xo_filter.h>
#include <libxml/tree.h>
#include <libxml/xpath.h>

typedef struct pin_dyn_ops_s {
    unsigned pdo_version;

    /*
     * pdo_resolve_prefix: resolve a namespace prefix with no in-scope
     * xmlns declaration (libpin's own namespace-scope lookup already
     * missed) to a URI string. Returns NULL if the prefix is unknown.
     */
    const char *(*pdo_resolve_prefix)(const char *prefix);

    /*
     * pdo_find_function: load and look up 'local' under 'uri', wrapped
     * in a calling-convention bridge, ready to call as an
     * xo_eval_ext_fn_t. Returns NULL if nothing provides local@uri.
     *
     * descp/arghelpp are optional (pass NULL if not wanted); on a
     * successful lookup they're filled with a short description and
     * an argument-list hint for the function (either may still come
     * back NULL, if the provider has none on file for it), for use in
     * a diagnostic "consider" hint. Untouched when the lookup fails.
     */
    xo_eval_ext_fn_t (*pdo_find_function)(const char *local,
                                           const char *uri,
                                           int *nargsp, int *min_argsp,
                                           const char **descp,
                                           const char **arghelpp);

    /*
     * pdo_find_function2: pdo_find_function for a typed function
     * (xo_eval_ext_fn2_t), tried first.  Read only when pdo_version is
     * 3 or more.
     */
    xo_eval_ext_fn2_t (*pdo_find_function2)(const char *local,
					    const char *uri,
					    int *nargsp, int *min_argsp,
					    const char **descp,
					    const char **arghelpp);

    /*
     * pdo_find_element: return non-zero if the provider runs an
     * extension element 'local' under 'uri' (one libxslt has
     * registered), which pin can't run.  Read only when pdo_version
     * is 4 or more.
     */
    int (*pdo_find_element)(const char *local, const char *uri);

    /*
     * pdo_trace_enabled: return non-zero if slax:trace output has
     * somewhere to go.  Read only when pdo_version is 5 or more.
     */
    int (*pdo_trace_enabled)(void);

    /*
     * pdo_trace: write one slax:trace item: 'nodep' when it's a node,
     * else the string 'str'.  Read only when pdo_version is 5 or more.
     */
    void (*pdo_trace)(xmlNodePtr nodep, const char *str);
} pin_dyn_ops_t;

#define PIN_DYN_OPS_VERSION 5

/*
 * Register the dynamic-loading provider's callbacks. Call once, at
 * application startup (e.g. from slaxEnable()). 'ops' is retained by
 * pointer, not copied; the caller must keep it valid (e.g. static
 * storage) for the life of the process. Passing NULL clears any
 * previously registered provider, making the xfdo_find_function hook
 * always return NULL for any name not in the built-in evaluator table.
 */
void
pin_set_dyn_ops (const pin_dyn_ops_t *ops);

/*
 * Return the provider registered with pin_set_dyn_ops(), or NULL if
 * there isn't one.  For a caller that wants to use the provider
 * directly, rather than through an XPath function call.
 */
const pin_dyn_ops_t *
pin_get_dyn_ops (void);

/*
 * The string value of a typed argument, as XPath's string() makes it,
 * for a typed function that wants strings.  'dp' is the one the
 * function was called with.  Free the result with pin_dyn_free().
 */
char *
pin_dyn_string (xo_filter_data_t *dp, const xo_eval_ext_value_t *xeep);

void
pin_dyn_free (char *str);

/*
 * Copy a call's node-set arguments into one new libxml2 doc.  For each
 * node-set argument argv[i], the copies of its nodes are added to
 * sets[i] in order; other arguments' sets are ignored.  A node in two
 * arguments, or inside another argument's node, is copied once, so
 * the function sees the same node in both, as it would in libxslt.  A
 * root node becomes the doc itself, and an attribute whose element
 * isn't copied sits on a holder element.  Each copy remembers the
 * store node it came from, for pin_dyn_store_nodes().  Returns the
 * doc, which the caller frees with pin_dyn_free_doc() once nothing
 * points into it, or NULL if there are no node-set arguments or
 * memory runs out.
 */
xmlDocPtr
pin_dyn_copy_nodes (xo_filter_data_t *dp, int argc,
		    const xo_eval_ext_value_t *argv, xmlNodeSetPtr *sets);

/* Free a doc from pin_dyn_copy_nodes() */
void
pin_dyn_free_doc (xo_filter_data_t *dp, xmlDocPtr docp);

/*
 * Turn a function's node-set or RTF result into a node-set value.  A
 * node copied by pin_dyn_copy_nodes() gives back its store node; other
 * nodes are copied into a store fragment, and an RTF's doc becomes a
 * fragment root.  The exec state owns the fragments.  'setp' is left
 * to the caller.  Returns XO_EVAL_EXT_MISSING if there's no exec state
 * or memory runs out.
 */
xo_eval_ext_value_t
pin_dyn_store_nodes (xo_filter_data_t *dp, xmlNodeSetPtr setp);

/*
 * Evaluate 'xpath', an expression made at run time (slax:evaluate),
 * as the function call 'dp' is running would: with the call's
 * context node, namespace bindings and variables.  Each distinct
 * expression is compiled once.  The result is pin's own value, so a
 * node-set is the input's nodes, not copies.  A NULL 'xpath' gives an
 * empty node-set.  On failure the result is an empty node-set and
 * '*errp' (when 'errp' isn't NULL) says why; it's NULL on success.
 */
xo_eval_ext_value_t
pin_dyn_evaluate (xo_filter_data_t *dp, const char *xpath, const char **errp);

#endif /* LIBSLAX_PIN_DYN_H */
