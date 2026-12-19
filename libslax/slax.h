/*
 * Copyright (c) 2006-2025, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 */

#ifndef LIBSLAX_SLAX_H
#define LIBSLAX_SLAX_H

#include "slaxconfig.h"
#include <libpsu/psucommon.h>

#define SLAX_VERSION "1.3"
#define SLAX_VERSION_NUMBER 13

/* Forward declarations for libxml2/libxslt structures */
struct _xmlDoc;
struct _xmlDict;
struct _xmlNode;
struct _xmlXPathObject;
struct _xmlParserCtxt;
struct _xsltTransformContext;
struct _xsltStylesheet;

/**
 * Turn on the SLAX XSLT document parsing hook.  This must be
 * called before SLAX files can be parsed.
 * @param enable [in] new setting for enabling slax
 */
void slaxEnable(int enable);
#define SLAX_DISABLE	0	/**< SLAX is not available */
#define SLAX_ENABLE	1	/**< SLAX is auto-detected */
#define SLAX_FORCE	2	/**< SLAX is forced on */
#define SLAX_CLEANUP	3	/**< Clean up and shutdown */

/**
 * @typedef A callback used to write data to a destination, typically
 * referenced by the opaque `data` parameter.
 * @param data [in] opaque value passed thru to function
 * @param fmt [in] printf-style format argument
 */
typedef int (*slaxWriterFunc_t)(void *data, const char *fmt, ...);

int
slaxWriteDoc(slaxWriterFunc_t func, void *data, struct _xmlDoc *docp,
	     int partial, const char *vers);

typedef unsigned long slaxWriterFlags_t;

/* Flags for slaxWriterFlags_t */
#define SWDF_PARTIAL	(1<<0)	/* Partial SLAX document */
#define SWDF_WANT_PARENS (1<<1)	/* Want parens even for version 1.3+ */
#define SWDF_RTFS	(1<<4)	/* Decompile node-set() wrap pairs as
				   ":=" instead of "=" (--rtfs); bit
				   4 to avoid colliding with the internal
				   SWF_* bits in slaxwriter.c, which share
				   this flags word */

/**
 * slaxWriteDocFlags:
 * Write an XSLT document in SLAX format
 * @param func fprintf-like callback function to write data
 * @param data data passed to callback
 * @param docp source document (XSLT stylesheet)
 * @param version Version number to use
 * @param flags Flags for different behaviors (SWDF_*)
 */
int
slaxWriteDocFlags (slaxWriterFunc_t func, void *data, xmlDocPtr docp,
		    const char *version, slaxWriterFlags_t flags);

int
slaxWriteNode (slaxWriterFunc_t func, void *data, xmlNodePtr nodep,
	       const char *version);

/*
 * Read a SLAX stylesheet from an open file descriptor.
 * Written as a clone of libxml2's xmlCtxtReadFd().
 */
struct _xmlDoc *
slaxCtxtReadFd(struct _xmlParserCtxt *ctxt, int fd,
	       const char *URL, const char *encoding, int options);

/*
 * Read a SLAX file from an open file pointer
 */
struct _xmlDoc *
slaxLoadFile(const char *, FILE *, struct _xmlDict *, int);

/**
 * Read a SLAX file from a memory buffer
 *
 * @param filename Name of the file (or "-")
 * @param input Input data
 * @param dict libxml2 dictionary
 * @param partial TRUE if parsing partial SLAX contents
 * @return xml document pointer
 */
struct _xmlDoc *
slaxLoadBuffer (const char *filename, char *input,
		struct _xmlDict *dict, int partial);

/*
 * Prefer text expressions be stored in <xsl:text> elements
 * THIS FUNCTION IS DEPRECATED.
 */
void
slaxSetTextAsElement (int enable);

/*
 * Dump a formatted version of the XSL tree to a file
 */
void
slaxDumpToFd (int fd, struct _xmlDoc *docp, int);

/*
 * Dump a formatted version of the XSL tree to stdout
 */
void
slaxDump (struct _xmlDoc *docp);

void
slaxSetIndent (int indent);

void
slaxSetSpacesAroundAttributeEquals (int spaces);

/* ----------------------------------------------------------------------
 * Tracing
 */

typedef void (*slaxTraceCallback_t)(void *, struct _xmlNode *,
				    const char *fmt, ...);

/**
 * Enable tracing with a callback
 *
 * @func callback function
 * @data opaque data passed to callback
 */
void
slaxTraceEnable (slaxTraceCallback_t func, void *data);

/* ----------------------------------------------------------------------
 * Progress messages
 */

typedef void (*slaxProgressCallback_t)(void *, const char *fmt, ...);

/**
 * Enable progress messages with a callback
 *
 * @func callback function
 * @data opaque data passed to callback
 */
void
slaxProgressEnable (slaxProgressCallback_t func, void *data);

/**
 * Determine if progress messages are written to user or trace file.
 */
int
slaxEmitProgressMessages (int);

/* ---------------------------------------------------------------------- */

/* Flags for slaxInputCallback_t */
#define SIF_HISTORY	(1<<0)	/* Add input line to history */
#define SIF_SECRET	(1<<1)	/* Secret/password text (do not echo) */
#define SIF_NO_TTY	(1<<2)	/* Avoid the real terminal tty (use stdin) */
#define SIF_QUOTED_LINES (1<<3)	/* A quoted line has its matching first/last
				   quote discarded (hidden test-only option) */

/*
 * IO hooks
 */
typedef char *(*slaxInputCallback_t)(const char *, unsigned flags);
typedef void (*slaxOutputCallback_t)(const char *, ...);
typedef int (*slaxErrorCallback_t)(const char *, va_list vap);

#if defined(XMLCALL) /* Need xml headers for xmlOutputWriteCallback */
void
slaxIoRegister (slaxInputCallback_t input_callback,
		slaxOutputCallback_t output_callback,
		xmlOutputWriteCallback raw_write,
		slaxErrorCallback_t error_callback);
#endif /* XMLCALL */

void
slaxIoUseReadline (int none);

void slaxIoUseStdio (unsigned flags);	/* Use the stock std{in,out} */
void slaxTraceToFile (FILE *fp);

/**
 * Use the input callback to get data
 * @prompt the prompt to be displayed
 */
char *
slaxInput (const char *prompt, unsigned flags);

/**
 * Use the callback to output a string
 * @fmt printf-style format string
 */
void
#ifdef HAVE_PRINTFLIKE
__printflike(1, 2)
#endif /* HAVE_PRINTFLIKE */
slaxOutput (const char *fmt, ...);

int
#ifdef HAVE_PRINTFLIKE
__printflike(1, 2)
#endif /* HAVE_PRINTFLIKE */
slaxError (const char *fmt, ...);

/* ---------------------------------------------------------------------- */
/*
 * Some fairly simple hooks for the debugger.
 */

/*
 * Register debugger
 */
int
slaxDebugInit (void);

typedef unsigned slaxDebugFlags_t;
#define SDBF_ENABLE		(1<<0) /* Enable debugger */
#define SDBF_PROFILE_ONLY	(1<<1) /* Just report profile output */
#define SDBF_PROFILE_BRIEF	(1<<2) /* ... and only brief output */
#define SDBF_PROFILE_WALL	(1<<3) /* ... and wall-clock output */
#define SDBF_ECHO_INPUT		(1<<4) /* Echo each command before running it */
#define SDBF_PROFILE_CALLGRAPH	(1<<5) /* Profile via xsltApplyStylesheetUser */
#define SDBF_PROFILE_FLAMEGRAPH (1<<6) /* Profile via per-path self time */
#define SDBF_PROFILE_FIXED	(1<<7) /* Report 42 for timings (for tests) */

int
slaxDebugInitFlags (slaxDebugFlags_t flags);

/**
 * Set the top-most stylesheet
 *
 * @stylep the stylesheet aka script
 */
void
slaxDebugSetStylesheet (struct _xsltStylesheet *stylep);

/**
 * Tell the debugger to use an in-memory buffer for the script
 */
void
slaxDebugSetScriptBuffer (const char *buffer);

/**
 * Give the debugger the filename to use for the callgraph/flamegraph
 * profiler report ("--profile-mode callgraph|flamegraph" on the
 * command line); the report is written to this file directly, never
 * via slaxIoWriteOutputToFileStart(), so no other output ever lands
 * in it.  The same slot is set interactively by "profile callgraph
 * <file>"/"profile flamegraph <file>".
 *
 * @filename target file for the report, or NULL for none
 */
void
slaxDebugSetProfileFile (const char *filename);

/**
 * Set a search path for included and imported files
 *
 * @includes array of search paths
 */
void
slaxDebugSetIncludes (const char **includes);

/**
 * Called whenever a variable is assigned a new value, whether by
 * normal script execution or by an interactive "set"/"append", so
 * any matching watchpoint can force an interactive stop.
 *
 * @name bare name (no leading "$") of the variable just assigned
 */
void
slaxDebugCheckWatchpoints (const char *name);

/**
 * Apply a stylesheet to an input document, returning the results.
 *
 * @scriptname Name of the script, or NULL to prohibit reloading
 * @style stylesheet aka script
 * @docname Name of the input document, or NULL to prohibit reloading
 * @doc input document
 * @params set of parameters
 * @returns output document
 */
struct _xmlDoc *
slaxDebugApplyStylesheet (const char *scriptname,
			  struct _xsltStylesheet *style,
			  const char *docname, struct _xmlDoc *doc,
			  const char **params);

/*
 * Register our extension functions.
 */
int
slaxExtRegisterOther (const char *namespace);

/**
 * Registers the SLAX extensions
 */
void slaxExtRegister (void);

/*
 * Look up the arity of a slax: extension function by name, as
 * recorded in its slax_function_table_t entry.  Returns 0 and
 * fills nargsp/min_argsp if found; returns -1 (leaving them
 * untouched) if "name" is not a known slax: function.
 *
 * descp/arghelpp are optional (pass NULL if not wanted); when found,
 * they're filled with the entry's ft_desc/ft_arghelp (may themselves
 * be NULL if the table entry doesn't set them), for use as a
 * diagnostic "consider" hint.
 */
int
slaxExtFindArity (const char *name, int *nargsp, int *min_argsp,
		   const char **descp, const char **arghelpp);

/**
 * Initial the randomizer
 */
void
slaxInitRandomizer (void);

typedef void (*slaxRestartFunc)(void);
void slaxRestartListAdd(slaxRestartFunc func);
void slaxRestartListCall(void);

void
slaxSetPreserveFlag (struct _xsltTransformContext *tctxt,
		     struct _xmlXPathObject *ret);

/*
 * Add a directory to the list of directories searched for import
 * and include files
 */
void
slaxIncludeAdd (const char *dir);

/*
 * Add a set of directories to the list of directories searched for import
 * and include files.  The argument should contain a set of directory
 * names, seperated by colons ("/dir/one:/dir/two:/dir/three").
 */
void
slaxIncludeAddPath (const char *dir);

/*
 * Find and open a file, filling in buf with the name of the file
 */
FILE *
slaxFindIncludeFile (const char *url, char *buf, size_t bufsiz);

/*
 * Add a directory to the list of directories searched for dynamic
 * extension libraries
 */
void
slaxDynAdd (const char *dir);
void
slaxDynAddPath (const char *path);

int
slaxFilenameIsStdFile (const char *filename, int fd);

static inline int
slaxFilenameIsStd (const char *filename)
{
    return slaxFilenameIsStdFile(filename, -1);
}

void
slaxSetExitCode (int code);
int
slaxGetExitCode (void);

int
slaxDynMarkLoaded (const char *);

void
slaxDynMarkExslt (void);

/*
 * Give the script's doc to the extension functions called under pin,
 * which parse it into the stylesheet behind their transform context.
 * The doc is taken over; NULL frees the current one.
 */
void
slaxDynSetPinScript (xmlDocPtr docp);

#endif /* LIBSLAX_SLAX_H */
