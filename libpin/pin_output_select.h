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
 * pin_output_select -- the selector sink: picks the output method
 * from the caller's choice and the rulebook's settings, makes that
 * method's sink on start, and passes every event to it.
 *
 * The rule: the caller's name if given, else the rulebook's
 * slax:make, else its method, else "xml".  An unknown name is an
 * error, except "html" and "json", which warn and use "xml" while
 * there is no provider for them.
 */

#ifndef LIBSLAX_PIN_OUTPUT_SELECT_H
#define LIBSLAX_PIN_OUTPUT_SELECT_H

#include <libnus/nus_output.h>
#include <libnus/nus_output_stream.h>
#include <libnus/nus_output_method.h>

struct pin_rulebook_s;

/* Flags for pin_output_select_init() */
#define PIN_OUTPUT_SELECT_F_INDENT (1<<0) /* Caller asked to indent */
#define PIN_OUTPUT_SELECT_F_DEBUG  (1<<1) /* Write debug notes */
#define PIN_OUTPUT_SELECT_F_DECL   (1<<2) /* Write the XML declaration */
#define PIN_OUTPUT_SELECT_F_FLAT   (1<<3) /* Indent only for F_INDENT */

/* An indent width (spaces per level, 1-255; 0 = the method's own) */
#define PIN_OUTPUT_SELECT_WIDTH_SHIFT 8
#define PIN_OUTPUT_SELECT_F_WIDTH(_n) \
    (((unsigned) (_n) & 0xff) << PIN_OUTPUT_SELECT_WIDTH_SHIFT)
#define PIN_OUTPUT_SELECT_WIDTH(_flags) \
    (((_flags) >> PIN_OUTPUT_SELECT_WIDTH_SHIFT) & 0xff)

/*
 * Fill "argsp" for "methodp" from the rulebook's output settings
 * (NULL rulebook = defaults).  Strings in "argsp" point into the
 * rulebook's workspace.
 */
void
pin_output_select_args (const struct pin_rulebook_s *rb,
                        const nus_output_method_t *methodp,
                        const nus_output_stream_t *streamp, unsigned flags,
                        nus_output_method_args_t *argsp);

/*
 * Make a selector sink writing to "streamp", which the caller owns
 * and must keep open until the sink is freed.  "name" is the
 * caller's choice of method, or NULL.  Returns 0, or -1 (with the
 * error reported) if the method is unknown.
 */
int
pin_output_select_init (nus_output_t *sinkp, struct pin_rulebook_s *rb,
                        struct nus_workspace_s *workp, const char *name,
                        const nus_output_stream_t *streamp, unsigned flags);

#endif /* LIBSLAX_PIN_OUTPUT_SELECT_H */
