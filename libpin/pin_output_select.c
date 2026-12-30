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
 * pin_output_select -- the selector sink.  It reads the rulebook, so
 * it lives with the engine; the methods and streams it uses are in
 * libnus.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <strings.h>

#include "slaxconfig.h"
#include <libpsu/psucommon.h>
#include <libpsu/psuerror.h>
#include <parrotdb/pacommon.h>
#include <parrotdb/paconfig.h>
#include <parrotdb/pammap.h>
#include <parrotdb/pafixed.h>
#include <parrotdb/paarb.h>
#include <parrotdb/paistr.h>
#include <parrotdb/papat.h>
#include <parrotdb/pabitmap.h>
#include <libnus/nus_common.h>
#include <libnus/nus_workspace.h>
#include <libnus/nus_output.h>
#include <libnus/nus_output_stream.h>
#include <libnus/nus_output_method.h>
#include <libpin/pin_rules.h>
#include <libpin/pin_output_select.h>
#include <libpin/pin_alloc.h>

/*
 * The selector's state.  The method is chosen at init, so a bad name
 * is reported before the parse; the method's sink is made on start,
 * which is where a method that waits for the first element (html)
 * will decide.
 */
typedef struct pin_output_select_s {
    const nus_output_method_t *psel_methodp; /* The chosen provider */
    nus_output_stream_t psel_stream; /* Copy of the caller's stream */
    nus_output_method_args_t psel_args; /* For the provider's init */
    char *psel_encoding;        /* Our copy of the encoding name */
    nus_output_t psel_sink;     /* The method's sink, after start */
} pin_output_select_t;

void
pin_output_select_args (const pin_rulebook_t *rb,
                        const nus_output_method_t *methodp,
                        const nus_output_stream_t *streamp, unsigned flags,
                        nus_output_method_args_t *argsp)
{
    unsigned indent = (methodp && (methodp->nom_flags
                                   & NUS_OUTPUT_METHOD_F_INDENT)) ? 1 : 0;

    bzero(argsp, sizeof(*argsp));
    argsp->noma_streamp = streamp;
    argsp->noma_debug = (flags & PIN_OUTPUT_SELECT_F_DEBUG) ? 1 : 0;

    if (rb) {
        const pin_output_settings_t *op = &rb->prb_output;

        if (op->pos_omit_xml_decl_set && !op->pos_omit_xml_decl)
            argsp->noma_decl = 1;

        if (!nus_name_id_is_null(op->pos_encoding))
            argsp->noma_encoding = nus_namepool_string(rb->prb_workspace,
                                                       op->pos_encoding);

        if (op->pos_indent_set)
            indent = op->pos_indent;
    }

    if (flags & PIN_OUTPUT_SELECT_F_FLAT)
        indent = 0;
    if (flags & PIN_OUTPUT_SELECT_F_INDENT)
        indent = 1;
    if (flags & PIN_OUTPUT_SELECT_F_DECL)
        argsp->noma_decl = 1;

    argsp->noma_indent = indent ? 1 : 0;
    argsp->noma_indent_width = PIN_OUTPUT_SELECT_WIDTH(flags);
}

/*
 * Make the method's sink, then pass start on to it.
 */
static int
pin_output_select_start (NUS_OUTPUT_START_ARGS)
{
    pin_output_select_t *pselp = opaque;

    if (pselp->psel_sink.no_funcs == NULL
            && nus_output_method_init(&pselp->psel_sink, pselp->psel_methodp,
                                      &pselp->psel_args) < 0) {
        psu_error(NULL, 0, "output method '%s' failed to start",
                  pselp->psel_methodp->nom_name);
        return -1;
    }

    const nus_output_funcs_t *funcs = pselp->psel_sink.no_funcs;
    return funcs->nof_start
        ? funcs->nof_start(pselp->psel_sink.no_opaque NUS_OUTPUT_START_PASS)
        : 0;
}

/*
 * Pass an event to the method's sink.  Before a good start there is
 * no sink, and the event fails.
 */
#define PIN_OUTPUT_SELECT_PASS(_opaque, _fn, _pass)                     \
    do {                                                                \
        pin_output_select_t *_pselp = (_opaque);                        \
        const nus_output_funcs_t *_funcs = _pselp->psel_sink.no_funcs;  \
        if (_funcs == NULL)                                             \
            return -1;                                                  \
        return _funcs->_fn                                              \
            ? _funcs->_fn(_pselp->psel_sink.no_opaque _pass) : 0;       \
    } while (0)

static int
pin_output_select_open (NUS_OUTPUT_OPEN_ARGS)
{
    PIN_OUTPUT_SELECT_PASS(opaque, nof_open, NUS_OUTPUT_OPEN_PASS);
}

static int
pin_output_select_ns (NUS_OUTPUT_NS_ARGS)
{
    PIN_OUTPUT_SELECT_PASS(opaque, nof_ns, NUS_OUTPUT_NS_PASS);
}

static int
pin_output_select_attrib (NUS_OUTPUT_ATTRIB_ARGS)
{
    PIN_OUTPUT_SELECT_PASS(opaque, nof_attrib, NUS_OUTPUT_ATTRIB_PASS);
}

static int
pin_output_select_attrib_raw (NUS_OUTPUT_ATTRIB_RAW_ARGS)
{
    PIN_OUTPUT_SELECT_PASS(opaque, nof_attrib_raw,
                           NUS_OUTPUT_ATTRIB_RAW_PASS);
}

static int
pin_output_select_end_attribs (NUS_OUTPUT_END_ATTRIBS_ARGS)
{
    PIN_OUTPUT_SELECT_PASS(opaque, nof_end_attribs,
                           NUS_OUTPUT_END_ATTRIBS_PASS);
}

static int
pin_output_select_text (NUS_OUTPUT_TEXT_ARGS)
{
    PIN_OUTPUT_SELECT_PASS(opaque, nof_text, NUS_OUTPUT_TEXT_PASS);
}

static int
pin_output_select_comment (NUS_OUTPUT_COMMENT_ARGS)
{
    PIN_OUTPUT_SELECT_PASS(opaque, nof_comment, NUS_OUTPUT_COMMENT_PASS);
}

static int
pin_output_select_pi (NUS_OUTPUT_PI_ARGS)
{
    PIN_OUTPUT_SELECT_PASS(opaque, nof_pi, NUS_OUTPUT_PI_PASS);
}

static int
pin_output_select_close (NUS_OUTPUT_CLOSE_ARGS)
{
    PIN_OUTPUT_SELECT_PASS(opaque, nof_close, NUS_OUTPUT_CLOSE_PASS);
}

static int
pin_output_select_finish (NUS_OUTPUT_FINISH_ARGS)
{
    PIN_OUTPUT_SELECT_PASS(opaque, nof_finish, NUS_OUTPUT_FINISH_PASS);
}

/*
 * Errors go to the method's sink, or to stderr when it has no error
 * callback (or hasn't started), so they are never lost.
 */
static void
pin_output_select_error (NUS_OUTPUT_ERROR_ARGS)
{
    pin_output_select_t *pselp = opaque;
    const nus_output_funcs_t *funcs = pselp->psel_sink.no_funcs;

    if (funcs && funcs->nof_error)
        funcs->nof_error(pselp->psel_sink.no_opaque NUS_OUTPUT_ERROR_PASS);
    else
        nus_output_error_stderr(NULL NUS_OUTPUT_ERROR_PASS);
}

static void
pin_output_select_free (NUS_OUTPUT_FREE_ARGS)
{
    pin_output_select_t *pselp = opaque;

    if (pselp == NULL)
        return;

    nus_output_free(&pselp->psel_sink);
    xo_free(pselp->psel_encoding);
    xo_free(pselp);
}

static const nus_output_funcs_t pin_output_select_funcs = {
    .nof_version     = NUS_OUTPUT_FUNCS_VERSION,
    .nof_name        = "select",
    .nof_start       = pin_output_select_start,
    .nof_open        = pin_output_select_open,
    .nof_ns          = pin_output_select_ns,
    .nof_attrib      = pin_output_select_attrib,
    .nof_attrib_raw  = pin_output_select_attrib_raw,
    .nof_end_attribs = pin_output_select_end_attribs,
    .nof_text        = pin_output_select_text,
    .nof_comment     = pin_output_select_comment,
    .nof_pi          = pin_output_select_pi,
    .nof_close       = pin_output_select_close,
    .nof_finish      = pin_output_select_finish,
    .nof_error       = pin_output_select_error,
    .nof_free        = pin_output_select_free,
};

/*
 * Apply the rule: the caller's name, else slax:make, else method,
 * else "xml".  "html" falls back to "xml" (with a warning) while
 * there is no provider for it.
 */
static const nus_output_method_t *
pin_output_select_find (pin_rulebook_t *rb, const char *name)
{
    if (name == NULL && rb)
        name = pin_rulebook_output_method_name(rb);
    if (name == NULL)
        name = "xml";

    const nus_output_method_t *methodp = nus_output_method_find(name);
    if (methodp)
        return methodp;

    if (strcmp(name, "html") == 0) {
        psu_warning(NULL, 0, "output method '%s' is not supported; "
                    "using 'xml'", name);
        return nus_output_method_find("xml");
    }

    psu_error(NULL, 0, "unknown output method '%s'", name);
    return NULL;
}

int
pin_output_select_init (nus_output_t *sinkp, pin_rulebook_t *rb,
                        nus_workspace_t *workp, const char *name,
                        const nus_output_stream_t *streamp, unsigned flags)
{
    if (streamp == NULL)
        return -1;

    const nus_output_method_t *methodp = pin_output_select_find(rb, name);
    if (methodp == NULL)
        return -1;

    pin_output_select_t *pselp = pin_calloc(1, sizeof(*pselp));
    if (pselp == NULL)
        return -1;

    pselp->psel_methodp = methodp;
    pselp->psel_stream = *streamp;
    pin_output_select_args(rb, methodp, &pselp->psel_stream, flags,
                           &pselp->psel_args);
    pselp->psel_args.noma_workp = workp;

    /* The namepool lives in an mmap that can move; keep our own copy */
    if (pselp->psel_args.noma_encoding) {
        pselp->psel_encoding = pin_strdup(pselp->psel_args.noma_encoding);
        if (pselp->psel_encoding == NULL) {
            xo_free(pselp);
            return -1;
        }

        pselp->psel_args.noma_encoding = pselp->psel_encoding;
    }

    sinkp->no_funcs = &pin_output_select_funcs;
    sinkp->no_opaque = pselp;
    return 0;
}
