/*
 * Copyright (c) 2006-2013, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 */

#ifndef SLAX_SLAXINTERNALS_H
#define SLAX_SLAXINTERNALS_H

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <sys/param.h>

#include <libxml/xmlmemory.h>
#include <libxml/parser.h>
#include <libxml/xmlsave.h>

#include <libxslt/documents.h>

#include "slaxconfig.h"

#include <libpsu/psucommon.h>
#include <libpsu/psualloc.h>
#include <libpsu/psulog.h>

#include "xmlsoft.h"
#include "slaxdyn.h"

/* Forward declarations for common structures */
struct slax_string_s; typedef struct slax_string_s slax_string_t;
struct slax_data_s; typedef struct slax_data_s slax_data_t;

#include "slaxnames.h"
#include "slaxstring.h"
#include "slaxlexer.h"
#include "slaxtree.h"
#include "slaxloader.h"
#include "slaxio.h"
#include "slaxprofiler.h"

extern int slaxYyDebug;

static inline const char *
slaxIntoString (const xmlChar *xp)
{
    return (const char *) xp;
}

/*
 * The rest of the .c files expose so little we don't bother with
 * distinct header files.
 */

/* --- slaxext.h --- */

/**
 * Emit an error using a parser context
 */
void
slaxTransformError (xmlXPathParserContextPtr ctxt, const char *fmt, ...);

/*
 * Emit an error using a transform context
 */
void
slaxTransformError2 (xsltTransformContextPtr tctxt, const char *fmt, ...);

/* --- slaxmvar.h --- */

/**
 * Called from the parser grammar for a "mvar $foo ...;" declaration to
 * mark the resulting <xsl:variable> as mutable. Old values used to be
 * kept alive via a compiler-synthesized "shadow" variable; that history
 * mechanism is gone now that RVT refcounting (mvars-redo.md, Section 6)
 * keeps a value's docs alive for as long as anything still references
 * them, so all that's left here is the "mutable" marker that
 * slaxMvarCompile() checks at compile time for `set`/`append`.
 *
 * @sdp: main slax parsing data structure
 */
void
slaxMvarMarkMutable (slax_data_t *sdp);

void
slaxMvarRegister (void);

xsltStackElemPtr
slaxMvarLookupQname (xsltTransformContextPtr tctxt, const xmlChar *svarname,
		     int *localp);

int
slaxMvarSet (const xmlChar *name, xsltStackElemPtr var,
	     xmlXPathObjectPtr value);

int
slaxMvarAppend (xsltTransformContextPtr ctxt, const xmlChar *name,
		xsltStackElemPtr var, xmlXPathObjectPtr value);

xmlDocPtr
slaxMvarEvalBlock (xsltTransformContextPtr ctxt, xmlNodePtr node,
		   xmlNodePtr inst);

/* --- slaxwriter.h --- */

struct slax_writer_s;
typedef struct slax_writer_s slax_writer_t;

slax_writer_t *
slaxGetWriter (slaxWriterFunc_t func, void *data);

void
slaxFreeWriter (slax_writer_t *swp);

void
slaxWriteSetFlags (slax_writer_t *swp, slaxWriterFlags_t flags);

void
slaxWriteSetVersion (slax_writer_t *swp, const char *version);

void
slaxWriteSetWidth (slax_writer_t *swp, int width);

void
slaxWrite (slax_writer_t *swp, const char *fmt, ...);

int
slaxWriteDocument (slax_writer_t *swp, xmlDocPtr docp);

void
slaxWriteIndent (slax_writer_t *swp, int change);

int
slaxWriteNewline (slax_writer_t *swp, int change);

#define NEWL_INDENT 1
#define NEWL_OUTDENT -1

/**
 * See if we need to rewrite a function call into something else.
 * The only current case is "..."/slax:build-sequnce.
 */
int
slaxWriteRedoFunction(slax_data_t *, const char *, slax_string_t *);

slax_string_t *
slaxWriteRedoTernary (slax_data_t *sdp, slax_string_t *);

slax_string_t *
slaxWriteRedoConcat (slax_data_t *sdp, slax_string_t *f);

slax_string_t *
slaxWriteRemoveParens (slax_data_t *sdp, slax_string_t *);

char *
slaxConvertExpression (const char *opt_expression, int is_slax);

/* --- slaxloader.h -- */
void
slaxDataCleanup (slax_data_t *sdp);

/*
 * Parse "input" using the given M_PARSE_* entry point ("ttype"),
 * grafting the result directly onto "context_node" in its live
 * document.  Returns the newly parsed node, already unlinked from
 * "context_node", or NULL on error.  The caller owns the returned
 * node.
 */
xmlNodePtr
slaxLoadBufferAt (const char *filename, char *input,
		   xmlNodePtr context_node, int ttype);

/* --- slaxdebugger.c -- */

/*
 * Callback for slaxDebugComplete(): invoked once per command name
 * matching the in-progress word.  "wordlen" is the number of bytes
 * of that in-progress word a completion should replace.  "is_value"
 * is non-zero for a value placeholder entry (DC_VALUE or DC_EXPR),
 * which stands for "a word goes here" rather than literal text the
 * user could type.
 */
typedef void (*slaxDebugCompleteFunc_t)(const char *name, const char *help,
	size_t wordlen, int is_value, void *arg);

/*
 * Find completions for sdb commands, given the input text up to the
 * cursor ("line").  Walks the same dc_nested command tables that
 * command dispatch descends through, then calls "emit" once per
 * command in the resulting table whose name the in-progress (final)
 * word in "line" is a prefix of.
 *
 * "honor_min" picks which prefix test is used: with it set, a word
 * must also meet each command's dc_min to match (the same way command
 * dispatch itself resolves an abbreviation), so "c" alone names only
 * "continue" even though "callflow"/"clear"/"condition" also start
 * with "c" -- their higher dc_min makes "c" too short to abbreviate
 * them.  This is the resolution question ("what would TAB/SPACE/ENTER
 * accept this as?") and is what ambiguity detection in
 * slaxDebugRunCommand() needs.
 *
 * Without "honor_min", every name-prefix match is emitted regardless
 * of dc_min -- the display question ("what could this still turn
 * into?"), used to show or narrow a completion list as the user
 * types, before enough has been typed to resolve anything.
 */
void
slaxDebugComplete (const char *line, slaxDebugCompleteFunc_t emit, void *arg,
	int honor_min);

/*
 * Report whether "cursor" bytes into "input" falls inside an open
 * single- or double-quote, scanning from the start of the line.
 * Used by the "?" key binding to decide between self-inserting the
 * literal character and showing completions.
 */
int
slaxDebugInQuote (const char *input, size_t cursor);

/*
 * Find the first word in "entry" that is a proper (longer) extension
 * of "prefix", for the ESC-/ dabbrev-expand key binding.  Returns
 * NULL if there is none, else the start of the match with its length
 * in "lenp".
 */
const char *
slaxDebugDabbrevMatch (const char *entry, const char *prefix,
	size_t prefixlen, size_t *lenp);

/*
 * Find the last token of "entry", for the ESC-. insert-last-argument
 * key binding.  Returns NULL if "entry" has one token or fewer, else
 * the start of the token with its length in "lenp".
 */
const char *
slaxDebugLastToken (const char *entry, size_t *lenp);

/*
 * Allow test jig to allow hidden commands
 */
void
slaxDebugSetAllowHidden (int value);

/*
 * Flags given to slaxDebugInitFlags() (SDBF_*)
 */
extern slaxDebugFlags_t slaxDebugFlags;

#endif /* SLAX_SLAXINTERNALS_H */
