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
 * nus_output_method -- output method providers.
 *
 * An output method ("xml", "text", "json") turns output events into
 * bytes on a stream.  A provider is a named constructor for that
 * method's sink.  Providers live in a process-wide registry: the
 * built-ins are a static table, and nus_output_method_register()
 * adds more.  A registered name hides a built-in of the same name, so
 * a program (or a test) can replace one.  Registration is not
 * thread-safe; register before any parse.
 *
 * Choosing a method (from a stylesheet's settings and a caller's
 * request) is not done here; that belongs to the engine.
 */

#ifndef LIBSLAX_NUS_OUTPUT_METHOD_H
#define LIBSLAX_NUS_OUTPUT_METHOD_H

#include <libnus/nus_output.h>
#include <libnus/nus_output_stream.h>

#define NUS_OUTPUT_METHOD_VERSION 1

struct nus_workspace_s;

/*
 * What a provider's init gets.  The stream is the caller's; the sink
 * writes to it but doesn't close or free it.
 */
typedef struct nus_output_method_args_s {
    const nus_output_stream_t *noma_streamp; /* Where the bytes go */
    struct nus_workspace_s *noma_workp; /* For a method that buffers */
    const char *noma_encoding;  /* Encoding name (NULL = "UTF-8") */
    unsigned noma_decl;         /* Write a declaration */
    unsigned noma_indent;       /* Indent (0 = no) */
    unsigned noma_indent_width; /* Spaces per level (0 = method's own) */
    unsigned noma_debug;        /* Write debug notes */
} nus_output_method_args_t;

/* Flags for nom_flags */
#define NUS_OUTPUT_METHOD_F_WHOLE (1<<0) /* Keeps the whole result */
#define NUS_OUTPUT_METHOD_F_INDENT (1<<1) /* Indents unless told not to */

typedef int (*nus_output_method_init_fn_t)(nus_output_t *sinkp,
                                const nus_output_method_args_t *argsp);

/* A provider: a method's name and the constructor for its sink */
typedef struct nus_output_method_s {
    unsigned nom_version;       /* NUS_OUTPUT_METHOD_VERSION */
    const char *nom_name;       /* "xml", "text", "json" */
    unsigned nom_flags;         /* NUS_OUTPUT_METHOD_F_* */
    nus_output_method_init_fn_t nom_init; /* Make the sink */
} nus_output_method_t;

/*
 * Add a provider.  The structure must last as long as the process
 * (or until no parse can look it up).  Returns 0, or -1 if the
 * version doesn't match or memory runs out.
 */
int
nus_output_method_register (const nus_output_method_t *methodp);

/*
 * Find a provider by exact name: the latest registered one with that
 * name, else the built-in.  Returns NULL if there is none.
 */
const nus_output_method_t *
nus_output_method_find (const char *name);

/*
 * Make a sink for "methodp".  Returns 0, or -1 if the provider's
 * version doesn't match or its init fails.
 */
int
nus_output_method_init (nus_output_t *sinkp,
                        const nus_output_method_t *methodp,
                        const nus_output_method_args_t *argsp);

#endif /* LIBSLAX_NUS_OUTPUT_METHOD_H */
