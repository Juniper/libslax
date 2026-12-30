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
 * nus_output_method -- the provider registry and the built-in
 * providers.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "slaxconfig.h"
#include <libpsu/psucommon.h>
#include <libnus/nus_output.h>
#include <libnus/nus_output_stream.h>
#include <libnus/nus_output_method.h>

/*
 * The "xml" provider: the XML sink, with the declaration written
 * only when asked for.
 */
static int
nus_output_method_xml_init (nus_output_t *sinkp,
                            const nus_output_method_args_t *argsp)
{
    nus_output_xml_opts_t opts = {
        .noxo_encoding = argsp->noma_decl
            ? (argsp->noma_encoding ?: "UTF-8") : NULL,
        .noxo_indent = argsp->noma_indent
            ? (argsp->noma_indent_width ?: NUS_OUTPUT_XML_INDENT) : 0,
        .noxo_debug = argsp->noma_debug,
    };

    return nus_output_xml_init_stream(sinkp, argsp->noma_streamp, &opts);
}

/*
 * The "text" provider: text only, so none of the args but the stream
 * matter.
 */
static int
nus_output_method_text_init (nus_output_t *sinkp,
                             const nus_output_method_args_t *argsp)
{
    return nus_output_text_init_stream(sinkp, argsp->noma_streamp);
}

/*
 * The "json" provider: it buffers the result in the workspace, and
 * writes pretty output when an indent is asked for.
 */
static int
nus_output_method_json_init (nus_output_t *sinkp,
                             const nus_output_method_args_t *argsp)
{
    return nus_output_json_init_stream(sinkp, argsp->noma_streamp,
                                       argsp->noma_workp,
                                       argsp->noma_indent
                                       ? (argsp->noma_indent_width
                                          ?: NUS_OUTPUT_JSON_INDENT) : 0);
}

static const nus_output_method_t nus_output_method_builtins[] = {
    {
        .nom_version = NUS_OUTPUT_METHOD_VERSION,
        .nom_name = "xml",
        .nom_flags = NUS_OUTPUT_METHOD_F_INDENT,
        .nom_init = nus_output_method_xml_init,
    },
    {
        .nom_version = NUS_OUTPUT_METHOD_VERSION,
        .nom_name = "text",
        .nom_init = nus_output_method_text_init,
    },
    {
        .nom_version = NUS_OUTPUT_METHOD_VERSION,
        .nom_name = "json",
        .nom_flags = NUS_OUTPUT_METHOD_F_WHOLE,
        .nom_init = nus_output_method_json_init,
    },
};

#define NUS_OUTPUT_METHOD_BUILTIN_COUNT \
    (sizeof(nus_output_method_builtins) / sizeof(nus_output_method_builtins[0]))

/* Providers added by nus_output_method_register(), oldest first */
static const nus_output_method_t **nus_output_method_registered;
static unsigned nus_output_method_registered_count;
static unsigned nus_output_method_registered_max;

int
nus_output_method_register (const nus_output_method_t *methodp)
{
    if (methodp == NULL || methodp->nom_version != NUS_OUTPUT_METHOD_VERSION
            || methodp->nom_name == NULL || methodp->nom_init == NULL)
        return -1;

    if (nus_output_method_registered_count
            >= nus_output_method_registered_max) {
        unsigned max = nus_output_method_registered_max
            ? nus_output_method_registered_max * 2 : 4;
        const nus_output_method_t **newp
            = realloc(nus_output_method_registered, max * sizeof(*newp));
        if (newp == NULL)
            return -1;

        nus_output_method_registered = newp;
        nus_output_method_registered_max = max;
    }

    nus_output_method_registered[nus_output_method_registered_count]
        = methodp;
    nus_output_method_registered_count += 1;
    return 0;
}

const nus_output_method_t *
nus_output_method_find (const char *name)
{
    if (name == NULL)
        return NULL;

    /* Newest first, so a later registration hides an earlier one */
    for (unsigned i = nus_output_method_registered_count; i > 0; i--) {
        const nus_output_method_t *methodp
            = nus_output_method_registered[i - 1];
        if (strcmp(methodp->nom_name, name) == 0)
            return methodp;
    }

    for (unsigned i = 0; i < NUS_OUTPUT_METHOD_BUILTIN_COUNT; i++) {
        const nus_output_method_t *methodp = &nus_output_method_builtins[i];
        if (strcmp(methodp->nom_name, name) == 0)
            return methodp;
    }

    return NULL;
}

int
nus_output_method_init (nus_output_t *sinkp,
                        const nus_output_method_t *methodp,
                        const nus_output_method_args_t *argsp)
{
    if (methodp == NULL || methodp->nom_version != NUS_OUTPUT_METHOD_VERSION
            || methodp->nom_init == NULL || argsp == NULL
            || argsp->noma_streamp == NULL)
        return -1;

    return methodp->nom_init(sinkp, argsp);
}
