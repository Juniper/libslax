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
} pin_dyn_ops_t;

#define PIN_DYN_OPS_VERSION 3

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
 * The string value of a typed argument, as XPath's string() makes it,
 * for a typed function that wants strings.  'dp' is the one the
 * function was called with.  Free the result with pin_dyn_free().
 */
char *
pin_dyn_string (xo_filter_data_t *dp, const xo_eval_ext_value_t *xeep);

void
pin_dyn_free (char *str);

/*
 * Copy a node-set argument's nodes into a new libxml2 doc, adding the
 * copies to 'setp' in order.  A root node becomes the doc itself, and
 * an attribute sits on a holder element.  Copies have no identity in
 * common with the store or with other calls.  Returns the doc, which
 * the caller frees with xmlFreeDoc() once nothing points into it, or
 * NULL if the argument isn't a node-set or memory runs out.
 */
xmlDocPtr
pin_dyn_copy_nodes (xo_filter_data_t *dp, const xo_eval_ext_value_t *xeep,
		    xmlNodeSetPtr setp);

#endif /* LIBSLAX_PIN_DYN_H */
