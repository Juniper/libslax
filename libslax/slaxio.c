/*
 * Copyright (c) 2010-2025, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <paths.h>
#include <sys/types.h>
#include <sys/time.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/queue.h>

#include <libxml/xmlsave.h>
#include <libxml/xmlIO.h>
#include <libxslt/variables.h>
#include <libxslt/transform.h>

#include "slaxinternals.h"
#include <libslax/slax.h>

#if defined(HAVE_READLINE) || defined(HAVE_LIBEDIT)
/*
 * The readline header files contain function prototypes that
 * won't compile with our warning level.  We take the "lesser
 * of two evils" approach and fake a prototype here instead
 * of turning down our warning levels.
 */
extern char *readline (const char *);
extern void add_history (const char *);
extern FILE *rl_instream;
extern FILE *rl_outstream;
#endif /* defined(HAVE_READLINE) || defined(HAVE_LIBEDIT) */

#if defined(WITH_ISOCLINE)
#include <isocline.h>

/*
 * Forward a completion match from slaxDebugComplete() to isocline,
 * replacing the "wordlen" bytes of the in-progress word already
 * typed.  A value placeholder ("is_value") isn't real text the user
 * could type, so it's added as a display-only live-list row instead
 * of an ordinary completion candidate.
 */
static void
slaxIoCompleteEmit (const char *name, const char *help, size_t wordlen,
	int is_value, void *arg)
{
    if (is_value)
	ic_add_completion_info(arg, name, help);
    else
	ic_add_completion_prim(arg, name, NULL, help, (long) wordlen, 0);
}

/*
 * State for the honor_min=1 resolution pass in slaxIoCompleter(): the
 * first command seen, plus a count of how many have been seen.  Only a
 * count of exactly 1 means the word resolves unambiguously; a count
 * stays >= 2 once ambiguity is seen, since a third or later callback
 * must not un-ambiguate it again.
 */
typedef struct slaxIoResolveState_s {
    const char *irs_name;
    int irs_count;
} slaxIoResolveState_t;

/*
 * Callback for the honor_min=1 resolution pass in slaxIoCompleter():
 * records the first command's name and counts callbacks, so the caller
 * can tell "exactly one match" (count == 1) from "ambiguous" (count >=
 * 2), rather than just reacting to the latest callback.  A value
 * placeholder is skipped entirely: it must never become the lone
 * resolved match that ic_set_preferred_completion() turns into a dim
 * ghost hint, since its bracketed display text isn't something TAB
 * should actually insert.
 */
static void
slaxIoResolveEmit (const char *name, const char *help UNUSED,
	size_t wordlen UNUSED, int is_value, void *arg)
{
    slaxIoResolveState_t *irsp = arg;

    if (is_value)
	return;

    if (irsp->irs_count == 0)
	irsp->irs_name = name;
    irsp->irs_count += 1;
}

/*
 * isocline completer for sdb commands: "prefix" is the input text up
 * to the cursor, from which slaxDebugComplete() resolves which command
 * table applies and the in-progress word to complete.  Every command
 * whose name the word is a prefix of is listed, regardless of its
 * dc_min: this is the display question ("what could this still turn
 * into?"), not the resolution question dc_min answers at accept time.
 * Display/help text passed here is raw text, not bbcode markup;
 * isocline escapes it before rendering.
 *
 * A second pass asks the resolution question (honor_min=1): if it
 * picks exactly one command, that's the one ENTER/SPACE/TAB would
 * actually act on, so it's marked "preferred", letting isocline show
 * it as a dim completion hint and let TAB/SPACE commit to it directly
 * even though it's only one of several textual-prefix matches.
 */
static void
slaxIoCompleter (ic_completion_env_t *cenv, const char *prefix)
{
    slaxIoResolveState_t resolve = { NULL, 0 };

    slaxDebugComplete(prefix, slaxIoCompleteEmit, cenv, 0);
    slaxDebugComplete(prefix, slaxIoResolveEmit, &resolve, 1);

    if (resolve.irs_count == 1)
	ic_set_preferred_completion(cenv, resolve.irs_name);
}

/*
 * "?": inside an open quote, self-insert the literal "?" so quoted
 * text (e.g. an XPath string) isn't interrupted; otherwise open the
 * same live completion list TAB would, below the prompt, leaving the
 * prompt and cursor exactly where they are.  The quote-scan itself is
 * slaxDebugInQuote(), an isocline-agnostic function tested headlessly
 * via the hidden 'inquote' command.
 */
static void
slaxIoKeyHelp (ic_keyaction_env_t *kenv)
{
    long cursor;
    const char *input = ic_keyaction_input(kenv, &cursor);

    if (slaxDebugInQuote(input, (size_t) cursor)) {
	ic_keyaction_replace(kenv, "?", 0, 0);
	return;
    }

    ic_keyaction_open_completions(kenv);
}

static char *slaxIoDabbrevPrefix;
static long slaxIoDabbrevNext;
static long slaxIoDabbrevSuffixLen;

/*
 * ESC-/: dabbrev-style expansion of the word before the cursor,
 * searching backward through history (skipping history index 0, the
 * in-progress line's own placeholder entry) for a word that properly
 * extends it.  Repeated presses continue the same search, replacing
 * the previous expansion with the next match further back.  The word
 * match itself is slaxDebugDabbrevMatch(), an isocline-agnostic
 * function tested headlessly via the hidden 'dabbrev' command; only
 * the history walk and per-callback search state are isocline-side.
 */
static void
slaxIoKeyDabbrevExpand (ic_keyaction_env_t *kenv)
{
    long cursor;
    const char *input = ic_keyaction_input(kenv, &cursor);
    long wordstart = cursor;
    long wordlen;
    size_t prefixlen;
    long count;
    const char *match = NULL;
    size_t matchlen = 0;
    bool continuing;

    while (wordstart > 0 && !isspace((unsigned char) input[wordstart - 1]))
	wordstart -= 1;

    wordlen = cursor - wordstart;
    prefixlen = slaxIoDabbrevPrefix ? strlen(slaxIoDabbrevPrefix) : 0;
    continuing = slaxIoDabbrevPrefix != NULL
	    && (size_t) wordlen == prefixlen + (size_t) slaxIoDabbrevSuffixLen
	    && strncmp(input + wordstart, slaxIoDabbrevPrefix, prefixlen) == 0;

    if (!continuing) {
	free(slaxIoDabbrevPrefix);
	slaxIoDabbrevPrefix = strndup(input + wordstart, (size_t) wordlen);
	slaxIoDabbrevNext = 1;
	slaxIoDabbrevSuffixLen = 0;
    }

    prefixlen = strlen(slaxIoDabbrevPrefix);
    count = ic_history_count();

    for ( ; slaxIoDabbrevNext < count; slaxIoDabbrevNext += 1) {
	const char *entry = ic_history_get(slaxIoDabbrevNext);

	if (entry == NULL)
	    continue;

	match = slaxDebugDabbrevMatch(entry, slaxIoDabbrevPrefix, prefixlen,
		&matchlen);
	if (match != NULL) {
	    slaxIoDabbrevNext += 1;
	    break;
	}
    }

    if (match != NULL) {
	size_t suffixlen = matchlen - prefixlen;
	char *suffix = (char *) alloca(suffixlen + 1);

	memcpy(suffix, match + prefixlen, suffixlen);
	suffix[suffixlen] = '\0';

	ic_keyaction_replace(kenv, suffix, slaxIoDabbrevSuffixLen, 0);
	slaxIoDabbrevSuffixLen = (long) suffixlen;
    }
}

/*
 * ESC-.: insert the last token of the most recent multi-token history
 * entry, skipping single-token entries and the in-progress line's own
 * placeholder at history index 0.  The token itself is found by
 * slaxDebugLastToken(), an isocline-agnostic function tested
 * headlessly via the hidden 'lastarg' command; only the history walk
 * is isocline-side.
 */
static void
slaxIoKeyLastArg (ic_keyaction_env_t *kenv)
{
    long count = ic_history_count();
    long i;

    for (i = 1; i < count; i += 1) {
	const char *entry = ic_history_get(i);
	size_t len;
	const char *token;
	char *copy;

	if (entry == NULL)
	    continue;

	token = slaxDebugLastToken(entry, &len);
	if (token == NULL)
	    continue;

	copy = (char *) alloca(len + 1);
	memcpy(copy, token, len);
	copy[len] = '\0';

	ic_keyaction_replace(kenv, copy, 0, 0);
	return;
    }
}

/*
 * CTRL-G: abort the current input -- clears whatever's typed, leaving
 * an empty prompt to keep typing at, without submitting anything (an
 * empty line submitted to slaxDebugShell() re-runs the previous
 * command, which an abort must not trigger).  This is a full reset,
 * not just a dismissal of the word being edited: ic_keyaction_replace()
 * (via edit_keyaction_replace()) already drops whatever completions
 * or hint were showing, and this must not also mark completions
 * suppressed, since that would persist (isocline only lifts it on the
 * next word boundary, i.e. the next separator typed) and leave a
 * following "?" on the now-empty line with nothing to show.
 */
static void
slaxIoKeyAbort (ic_keyaction_env_t *kenv)
{
    long cursor;
    const char *input = ic_keyaction_input(kenv, &cursor);
    long len = (long) strlen(input);

    ic_keyaction_replace(kenv, "", cursor, len - cursor);
}

/*
 * Bind the "?"/ESC-//ESC-./CTRL-G keys once, alongside the completer,
 * the first time isocline is used.
 */
static void
slaxIoBindKeys (void)
{
    static bool bound;

    if (bound)
	return;

    bound = true;

    ic_bind_key('?', &slaxIoKeyHelp, NULL);
    ic_bind_key(IC_KEY_MOD_ALT | '/', &slaxIoKeyDabbrevExpand, NULL);
    ic_bind_key(IC_KEY_MOD_ALT | '.', &slaxIoKeyLastArg, NULL);
    ic_bind_key(7, &slaxIoKeyAbort, NULL);

    /* The sdb prompt is complete on its own; drop isocline's "> " marker. */
    ic_set_prompt_marker("", "");

    /*
     * With an empty continuation marker, disabling multiline indent
     * gives wrapped lines a zero-width indent instead of lining up
     * under the prompt.
     */
    ic_enable_multiline_indent(false);

    /* Wrap at word boundaries, with no mid-word wrap glyph. */
    ic_enable_wrap_marker(false);
    ic_enable_wrap_word_boundary(true);

    /* No filename: history is kept in memory only, for this session. */
    ic_set_history(NULL, -1);

    ic_enable_completion_live_list(true);
    ic_enable_completion_accept_on_space(true);
    ic_no_numbers(true);
    ic_no_selection_arrow(true);
    ic_inverse_selection(true);
}
#endif /* defined(WITH_ISOCLINE) */

/* Callback functions for input and output */
static slaxInputCallback_t slaxInputCallback;
static slaxOutputCallback_t slaxOutputCallback;
static xmlOutputWriteCallback slaxWriteCallback;
static slaxErrorCallback_t slaxErrorCallback;

static int slaxIoNoReadline UNUSED; /* If set, don't use readline/libedit */
static int slaxIoNoTty UNUSED;	/* If set, avoid isocline's raw tty mode */
static int slaxIoQuotedLines UNUSED; /* If set, strip a line's matching
					 first/last quote (hidden test-only
					 option; see SIF_QUOTED_LINES) */

static FILE *slaxIoTty;

static FILE *slaxIoFile;

int
slaxFilenameIsStdFile (const char *filename, int fd)
{
    if (filename == NULL)
	return TRUE;

    if (filename[0] == '-' && filename[1] == '\0')
	return TRUE;

    if (fd == 0 && streq(filename, "/dev/stdin"))
	return TRUE;

    if (fd == 1 && streq(filename, "/dev/stdout"))
	return TRUE;

    return FALSE;
}

/**
 * Use the input callback to get data
 * @prompt the prompt to be displayed
 */
char *
slaxInput (const char *prompt, unsigned flags)
{
    char *res, *cp;
    int count, len;

    /* slaxLog("slaxInput: -> [%s]", prompt); */
    res = slaxInputCallback ? slaxInputCallback(prompt, flags) : NULL;
    /* slaxLog("slaxInput: <- [%s]", res ?: "null"); */

    for (cp = res, count = 0, len = 0; cp && *cp; cp++, len++)
	if (iscntrl((int) *cp))
	    count += 1;

    if (count) {
	/*
	 * If we have control characters in the string, then we need
	 * to escape them into another (new) buffer.
	 */
	char *buf, *bp;

	buf = xmlMalloc(len + count * SLAX_UTF8_CNTRL_BYTES + 1);
	if (buf == NULL)
	    return res;

	for (cp = res, bp = buf; cp && *cp; cp++) {
	    if (iscntrl((int) *cp)) {
		unsigned word = SLAX_UTF8_CNTRL_BASE + (unsigned char) *cp;

		/*
		 * Mystical UTF-8 encoding rules.  I skipped the
		 * eye of newt, but the bat guano is essential.
		 */
		*bp++ = 0xe0 | (word >> 12);
		*bp++ = 0x80 | ((word >> 6) & 0x3f);
		*bp++ = 0x80 | (word & 0x3f);
	    } else
		*bp++ = *cp;
	}

	*bp = '\0';		/* Terminate the string */

	xmlFree(res);
	return buf;
    }

    return res;
}

/**
 * Use the callback to output a string
 * @fmt printf-style format string
 */
void
slaxOutput (const char *fmt, ...)
{
    if (slaxOutputCallback) {
	char buf[BUFSIZ];
	char *cp = buf;
	size_t len;
	va_list vap;

	va_start(vap, fmt);
	len = vsnprintf(buf, sizeof(buf), fmt, vap);
	if (len >= sizeof(buf)) {
	    va_end(vap);
	    va_start(vap, fmt);
	    if (vasprintf(&cp, fmt, vap) < 0 || cp == NULL)
		return;
	}
	va_end(vap);

	slaxOutputCallback("%s\n", cp);

	if (cp != buf)
	    free(cp);	/* Allocated by vasprintf() */
    }
}

/**
 * Output a node
 */
void
slaxOutputNode (xmlNodePtr node)
{
    xmlSaveCtxtPtr handle;

    if (slaxWriteCallback == NULL)
	return;

    handle = xmlSaveToIO(slaxWriteCallback, NULL, NULL, NULL,
		 XML_SAVE_FORMAT | XML_SAVE_NO_DECL | XML_SAVE_NO_XHTML);
    if (handle) {
        xmlSaveTree(handle, node);
        xmlSaveFlush(handle);
	slaxWriteCallback(NULL, "\n", 1);
	xmlSaveClose(handle);
    }
}

/**
 * Print the given nodeset. First we print the nodeset in a temp file.
 * Then read that file and send the the line to mgd one by one.
 */
void
slaxOutputNodeset (xmlNodeSetPtr nodeset)
{
    int i;

    for (i = 0; i < xmlNodeSetGetNodeNr(nodeset); i++)
	slaxOutputNode(xmlNodeSetGetNodeEntry(nodeset, i));
}

/*
 * Print an error message
 */
int
slaxError (const char *fmt, ...)
{
    va_list vap;
    int rc;

    if (slaxErrorCallback == NULL)
	return -1;

    va_start(vap, fmt);
    rc = slaxErrorCallback(fmt, vap);
    va_end(vap);
    return rc;
}

/*
 * Register debugger
 */
void
slaxIoRegister (slaxInputCallback_t input_callback,
		slaxOutputCallback_t output_callback,
		xmlOutputWriteCallback raw_write,
		slaxErrorCallback_t error_callback)
{
    slaxInputCallback = input_callback;
    slaxOutputCallback = output_callback;
    slaxWriteCallback = raw_write;
    slaxErrorCallback = error_callback;
}

void
slaxIoUseReadline (int none)
{
    slaxIoNoReadline = !none;
}

static char *
slaxIoStdioInputCallback (const char *prompt, unsigned flags UNUSED)
{
    char *cp;

    if (flags & SIF_SECRET) {
	cp = getpass(prompt);
	return cp ? (char *) xmlStrdup((xmlChar *) cp) : NULL;

#if defined(HAVE_READLINE) || defined(HAVE_LIBEDIT)
    } else if (!slaxIoNoReadline) {
	char *res;

	/*
	 * The readline library doesn't seem to like multi-line
	 * prompts.  So we avoid them.
	 */
	cp = strrchr(prompt, '\n');
	if (cp) {
	    fprintf(stderr, "%.*s", (int) (cp - prompt + 1), prompt);
	    prompt = cp + 1;
	}

	/*
	 * readline() will return a malloc'd buffer but we need to
	 * swap it for memory that's acquired via xmlMalloc().
	 */
	cp = readline(prompt);
	if (cp == NULL)
	    return NULL;

	/* Add the command to the shell history (if it's not blank) */
	if ((flags & SIF_HISTORY) && *cp)
	    add_history(cp);

	res = (char *) xmlStrdup((xmlChar *) cp);
	free(cp);
	return res;

#elif defined(WITH_ISOCLINE)
    } else if (!slaxIoNoReadline && !slaxIoNoTty) {
	char *res;

	slaxIoBindKeys();
	cp = ic_readline_ex(prompt, slaxIoCompleter, NULL, NULL, NULL);
	if (cp == NULL)
	    return NULL;

	/*
	 * ic_readline_ex() always records the line into isocline's
	 * own history, regardless of SIF_HISTORY; remove it again
	 * when the caller didn't ask for history, matching the
	 * add_history() behavior above.  isocline itself skips empty
	 * and single-character lines, so there's nothing to remove
	 * for those.
	 */
	if (!(flags & SIF_HISTORY) && strlen(cp) > 1)
	    ic_history_remove_last();

	res = (char *) xmlStrdup((xmlChar *) cp);
	free(cp);
	return res;

#endif /* HAVE_READLINE || HAVE_LIBEDIT || WITH_ISOCLINE */

    } else {
	char buf[BUFSIZ];
	int len;

	fputs(prompt, stderr);
	fflush(stderr);

	buf[0] = '\0';
	if (fgets(buf, sizeof(buf), slaxIoTty ?: stdin) == NULL)
	    return NULL;

	len = strlen(buf);
	if (len > 1 && buf[len - 1] == '\n') {
	    buf[len - 1] = '\0';
	    len -= 1;
	}

	/*
	 * With SIF_QUOTED_LINES (a hidden, test-only option; see
	 * slaxproc's undocumented --quoted-lines), a line whose first
	 * and last characters are the same quote has both discarded,
	 * letting a .cmd test file spell out significant
	 * leading/trailing whitespace ("complete clear ") that would
	 * otherwise be fragile to editors and diffs.
	 */
	if (slaxIoQuotedLines && len >= 2
		&& (buf[0] == '"' || buf[0] == '\'')
		&& buf[len - 1] == buf[0]) {
	    memmove(buf, buf + 1, len - 2);
	    buf[len - 2] = '\0';
	}

	return (char *) xmlStrdup((xmlChar *) buf);
    }
}

static void
slaxIoStdioOutputCallback (const char *fmt, ...)
{
    va_list vap;

    va_start(vap, fmt);
    vfprintf(stderr, fmt, vap);
    fflush(stderr);
    va_end(vap);
}

static int
slaxIoStdioRawwriteCallback (void *opaque UNUSED, const char *buf, int len)
{
    return write(fileno(stderr), buf, len);
}

static int
slaxIoStdioErrorCallback (const char *fmt, va_list vap)
{
    size_t len = strlen(fmt);
    char *cp = alloca(len + 2);
    memcpy(cp, fmt, len);
    cp[len] = '\n';
    cp[len + 1] = '\0';

    return vfprintf(stderr, cp, vap);
}

void
slaxIoUseStdio (unsigned flags)
{
    FILE *inst UNUSED = slaxIoTty;

    slaxIoNoTty = (flags & SIF_NO_TTY) ? TRUE : FALSE;
    slaxIoQuotedLines = (flags & SIF_QUOTED_LINES) ? TRUE : FALSE;

#if defined(HAVE_READLINE) || defined(HAVE_LIBEDIT)
    inst = rl_instream;
#endif /* defined(HAVE_READLINE) || defined(HAVE_LIBEDIT) */

#if defined(_PATH_TTY)
    /* Non-fatal failure; falls back to stdin */
    if (!(flags & SIF_NO_TTY) && inst == NULL)
	slaxIoTty = fopen(_PATH_TTY, "r+");
#endif /* _PATH_TTY */

#if defined(HAVE_READLINE) || defined(HAVE_LIBEDIT)
    rl_instream = rl_outstream = slaxIoTty;
#endif /* defined(HAVE_READLINE) || defined(HAVE_LIBEDIT) */

    slaxIoRegister(slaxIoStdioInputCallback, slaxIoStdioOutputCallback,
		   slaxIoStdioRawwriteCallback, slaxIoStdioErrorCallback);
}

/*
 * Called from slaxOutput to write to the currently opened file, or stderr
 * if the file isn't open (SNO).
 */
static void
slaxIoFileOutputCallback (const char *fmt, ...)
{
    va_list vap;
    FILE *fp = slaxIoFile ?: stderr;

    va_start(vap, fmt);
    vfprintf(fp, fmt, vap);
    fflush(fp);
    va_end(vap);
}

/*
 * Start writing slaxOutput() content to the specified file.
 */
int
slaxIoWriteOutputToFileStart (const char *filename)
{
    FILE *fp;

    if (filename == NULL || streq(filename, "-"))
	fp = stderr;
    else
	fp = fopen(filename, "w");

    if (fp == NULL)
	return -1;

    slaxIoFile = fp;
    slaxOutputCallback = slaxIoFileOutputCallback;

    return 0;
}

/*
 * Stop writing slaxOutput() content to our file; reset to stderr
 */
int
slaxIoWriteOutputToFileStop (void)
{
    FILE *fp = slaxIoFile;

    if (fp != stderr)
	fclose(fp);

    slaxIoFile = NULL;
    slaxOutputCallback = slaxIoStdioOutputCallback;

    return 0;
}

static void
slaxProcTrace (void *vfp, xmlNodePtr nodep, const char *fmt, ...)
{
    FILE *fp = vfp;
    va_list vap;

    va_start(vap, fmt);

#if !defined(NO_TRACE_CLOCK)
    {
	struct timeval cur_time;
	char *time_buffer;
	
	gettimeofday(&cur_time, NULL);
	time_buffer = ctime((time_t *)&cur_time.tv_sec);

	fprintf(fp, "%.15s: ", time_buffer + 4);  /* "Mmm dd hh:mm:ss" */
    }
#endif

    if (nodep) {
	xmlSaveCtxt *handle;

	fprintf(fp, "XML Content (%d)\n", xmlNodeGetType(nodep));
	fflush(fp);
	handle = xmlSaveToFd(fileno(fp), NULL,
			     XML_SAVE_FORMAT | XML_SAVE_NO_DECL);
	if (handle) {
	    xmlSaveTree(handle, nodep);
	    xmlSaveFlush(handle);
	    xmlSaveClose(handle);
	}

    } else {
	vfprintf(fp, fmt, vap);
    }

    fprintf(fp, "\n");
    fflush(fp);
    va_end(vap);
}

void
slaxTraceToFile (FILE *fp)
{
    slaxTraceEnable(slaxProcTrace, fp);
}

/**
 * Dump a formatted version of the XSL tree to a file
 *
 * @param fd file descriptor open for output
 * @param docp document pointer
 * @param partial Should we emit partial (snippet) output?
 */
void
slaxDumpToFd (int fd, xmlDocPtr docp, int partial)
{
    xmlSaveCtxtPtr handle;

    handle = xmlSaveToFd(fd, "UTF-8", XML_SAVE_FORMAT | XML_SAVE_FORCE_INDENT);

    if (!partial)
	xmlSaveDoc(handle, docp);
    else {
	xmlNodePtr nodep = xmlDocGetRootElement(docp);
	if (nodep)
	    nodep = xmlNodeGetChildren(nodep);

	for ( ; nodep; nodep = xmlNodeGetNext(nodep)) {
	    if (xmlNodeGetType(nodep) == XML_ELEMENT_NODE) {
		xmlSaveTree(handle, nodep);
		xmlSaveFlush(handle);
		int rc = write(fd, "\n", 1);
		if (rc < 0)
		    break;
	    }
	}
    }

    xmlSaveClose(handle);
}

/*
 * Dump a formatted version of the XSL tree to stdout
 */
void
slaxDump (xmlDocPtr docp)
{
    slaxDumpToFd(1, docp, 0);
}

static int slaxExitCode;

void
slaxSetExitCode (int code)
{
    slaxExitCode = code;
}

int
slaxGetExitCode (void)
{
    return slaxExitCode;
}

typedef struct slax_error_data_s {
    int sed_mode;		/* Mode (SLAX_ERROR_*) */
    xmlNodePtr sed_nodep;	/* Node to record into */
} slax_error_data_t;

static slax_error_data_t slax_error_data;

static void
slaxGenericError (void *opaque, const char *fmt, ...)
{
    slax_error_data_t *sedp = opaque;
    va_list vap;

    va_start(vap, fmt);

    switch (sedp->sed_mode) {
    case SLAX_ERROR_RECORD:
	if (sedp->sed_nodep) {
	    char buf[BUFSIZ];
	    int bufsiz = sizeof(buf);
	    char *bp = buf;
	    int rc = vsnprintf(buf, bufsiz, fmt, vap);
	    if (rc >= bufsiz) {
		bp = alloca(rc + 1);
		vsnprintf(bp, rc + 1, fmt, vap);
	    }
	    if (rc > 0) {
		xmlNodePtr tp = xmlNewText((const xmlChar *) bp);
		tp = slaxAddChild(sedp->sed_nodep, tp);
	    }
	}
	break;
    case SLAX_ERROR_LOG:
	if (slaxLogIsEnabled)
	    slaxLogv(fmt, FALSE, vap);
	break;
    }

    va_end(vap);
}

/*
 * Return the value corresponding to the given name
 */
int
slaxErrorValue (const char *name)
{
    if (streq(name, "ignore"))
	return SLAX_ERROR_IGNORE;
    if (streq(name, "record"))
	return SLAX_ERROR_RECORD;
    if (streq(name, "log"))
	return SLAX_ERROR_LOG;
    return SLAX_ERROR_DEFAULT;
}

/*
 * Catch errors and do something specific with them
 */
int
slaxCatchErrors (int mode, xmlNodePtr recorder)
{
    if (mode == SLAX_ERROR_RECORD && recorder == NULL) {
	slaxLog("slaxCatchErrors: can't catch with no target node");
	return -1;
    }

    slax_error_data.sed_mode = mode;
    slax_error_data.sed_nodep = recorder;

    xmlSetGenericErrorFunc(&slax_error_data, slaxGenericError);

    return 0;
}

static const char *slaxNodeTypeNames[] = {
    "zero",
    "XML_ELEMENT_NODE",
    "XML_ATTRIBUTE_NODE",
    "XML_TEXT_NODE",
    "XML_CDATA_SECTION_NODE",
    "XML_ENTITY_REF_NODE",
    "XML_ENTITY_NODE",
    "XML_PI_NODE",
    "XML_COMMENT_NODE",
    "XML_DOCUMENT_NODE",
    "XML_DOCUMENT_TYPE_NODE",
    "XML_DOCUMENT_FRAG_NODE",
    "XML_NOTATION_NODE",
    "XML_HTML_DOCUMENT_NODE",
    "XML_DTD_NODE",
    "XML_ELEMENT_DECL",
    "XML_ATTRIBUTE_DECL",
    "XML_ENTITY_DECL",
    "XML_NAMESPACE_DECL",
    "XML_XINCLUDE_START",
    "XML_XINCLUDE_END",
#ifdef LIBXML_DOCB_ENABLED
    "XML_DOCB_DOCUMENT_NODE",
#endif
};

static void
slaxDumpNodeIndent (xmlNodePtr node, const char *tag, int indent)
{
    xmlElementType type0 = xmlNodeGetType(node);
    const char *name = (type0 < NUM_ARRAY(slaxNodeTypeNames))
	? slaxNodeTypeNames[type0] : "(unknown)";

    for ( ; node; node = xmlNodeGetNext(node)) {
	if (xmlNodeGetType(node) == XML_DOCUMENT_NODE) {
	    xmlDocPtr docp = xmlNodeAsDoc(node);

	    slaxOutput("%*sdoc %p: type %s/%d, name '%s'/%p",
		       indent, tag, docp, name, xmlDocGetType(docp),
		       xmlDocGetName(docp), xmlDocGetName(docp));

	    slaxOutput("%*schildren %p, last %p, parent %p, "
		       "next %p, prev %p, doc %p",
		       indent + 2, tag, xmlDocGetChildren(docp),
		       xmlDocGetLast(docp), xmlDocGetParent(docp),
		       xmlDocGetNext(docp), xmlDocGetPrev(docp),
		       xmlDocGetDoc(docp));

	    slaxOutput("%*sstandalone %d, ns %p, dict %p, "
		       "psvi %p, parseflax %#x, properties %#x",
		       indent + 2, tag,
		       xmlDocGetStandalone(docp), xmlDocGetOldNs(docp),
		       xmlDocGetDict(docp), xmlDocGetPsvi(docp),
		       xmlDocGetParseFlags(docp), xmlDocGetProperties(docp));

	} else {
	    slaxOutput("%*snode %p: type %s/%d, name '%s'/%p",
		       indent, tag, node, name, xmlNodeGetType(node),
		       slaxIntoString(xmlNodeGetName(node)),
		       xmlNodeGetName(node));

	    slaxOutput("%*schildren %p, last %p, parent %p, "
		       "next %p, prev %p, doc %p",
		       indent + 2, tag, xmlNodeGetChildren(node),
		       xmlNodeGetLast(node), xmlNodeGetParent(node),
		       xmlNodeGetNext(node), xmlNodeGetPrev(node),
		       xmlNodeGetDoc(node));

	    slaxOutput("%*sns %p/%p, properties %p, psvi %p, line %d, extra %d",
		       indent + 2, tag, xmlNodeGetNs(node),
		       xmlNodeGetNsDef(node), xmlNodeGetProperties(node),
		       xmlNodeGetPsvi(node), xmlNodeGetLine(node),
		       xmlNodeGetExtra(node));
	}

	if (xmlNodeGetContentRaw(node)) {
	    slaxOutput("%*scontent %p: '%s'",
		       indent + 2, tag,
		       xmlNodeGetContentRaw(node),
		       slaxIntoString(xmlNodeGetContentRaw(node)));
	}

	if (xmlNodeGetChildren(node)) {
	    slaxOutput("%*schildren %p:",
		       indent + 2, tag, xmlNodeGetChildren(node));
	    slaxDumpNodeIndent(xmlNodeGetChildren(node), tag, indent + 4);
	}

	/* RTFs use the "next" pointer as a to-be-freed list; don't follow it */
	if (xsltIsResultTreeFragment(node))
	    break;
    }
}

void
slaxDumpNode (xmlNodePtr node)
{
    slaxDumpNodeIndent(node, "", 4);
}

static void
slaxDumpDocIndent (xmlDocPtr node, const char *tag, int indent)
{
    xmlElementType type0 = xmlDocGetType(node);
    const char *name = (type0 < NUM_ARRAY(slaxNodeTypeNames))
	? slaxNodeTypeNames[type0] : "(unknown)";

    slaxOutput("%*snode %p: type %s/%d, name '%s'/%p",
	       indent, tag, node, name, xmlDocGetType(node),
	       xmlDocGetName(node), xmlDocGetName(node));

    slaxOutput("%*schildren %p, last %p, parent %p, "
	       "next %p, prev %p, doc %p",
	       indent + 2, tag, xmlDocGetChildren(node), xmlDocGetLast(node),
	       xmlDocGetParent(node), xmlDocGetNext(node), xmlDocGetPrev(node),
	       xmlDocGetDoc(node));

    slaxOutput("%*sstandalone %d, ns %p, dict %p, "
	       "psvi %p, parseflax %#x, properties %#x",
	       indent + 2, tag, xmlDocGetStandalone(node), xmlDocGetOldNs(node),
	       xmlDocGetDict(node), xmlDocGetPsvi(node),
	       xmlDocGetParseFlags(node), xmlDocGetProperties(node));

    if (xmlDocGetChildren(node)) {
	slaxOutput("%*schildren %p:",
		   indent + 2, tag, xmlDocGetChildren(node));
	slaxDumpNodeIndent(xmlDocGetChildren(node), tag, indent + 4);
    }

    /*
     * "next" is not a doc, just a node, and it most likely just NULL,
     * but if it's something else, we want to know.
     */
    if (xmlDocGetNext(node))
	slaxDumpNodeIndent(xmlDocGetNext(node), tag, indent);
}

void
slaxDumpDoc (xmlDocPtr node)
{
    slaxDumpDocIndent(node, "", 4);
}

static void
slaxDumpNodesetIndent (xmlNodeSetPtr nsp, const char *tag, int indent)
{
    for (int i = 0; i < xmlNodeSetGetNodeNr(nsp); i++)
        slaxDumpNodeIndent(xmlNodeSetGetNodeEntry(nsp, i), tag, indent);
}

void
slaxDumpNodeset (xmlNodeSetPtr nsp)
{
    slaxDumpNodesetIndent(nsp, "", 4);
}


static void
slaxDumpObjectIndent (xmlXPathObjectPtr xop, const char *tag, int indent)
{
    static const char *names[] = {
	"XPATH_UNDEFINED",
	"XPATH_NODESET",
	"XPATH_BOOLEAN",
	"XPATH_NUMBER",
	"XPATH_STRING",
	"XPATH_POINT",
	"XPATH_RANGE",
	"XPATH_LOCATIONSET",
	"XPATH_USERS",
	"XPATH_XSLT_TREE",
    };

    const char *name = (xmlXPathObjectGetType(xop) < NUM_ARRAY(names))
	? names[xmlXPathObjectGetType(xop)] : "unknown";

    char buf[BUFSIZ];
    const char *value = buf;
    const char *quote = "";
    xmlNodeSetPtr nset;

    buf[0] = '\0';

    switch (xmlXPathObjectGetType(xop)) {
    case XPATH_UNDEFINED:
	value = "(undefined)";
	break;

#if 0 /* def LIBXML_XPTR_LOCS_ENABLED */
    case XPATH_RANGE:
    case XPATH_LOCATIONSET:
#endif /* LIBXML_XPTR_LOCS_ENABLED */

    case XPATH_USERS:
    case XPATH_NODESET:
    case XPATH_XSLT_TREE:
	value = NULL;
	break;

    case XPATH_BOOLEAN:
	value = xmlXPathObjectGetBoolval(xop) ? "true" : "false";
	break;

    case XPATH_NUMBER:
	snprintf(buf, sizeof(buf), "%lf", xmlXPathObjectGetFloatval(xop));
	break;

    case XPATH_STRING:
	if (xmlXPathObjectGetStringval(xop)) {
	    quote = "'";
	    value = (const char *) xmlXPathObjectGetStringval(xop);
	} else
	    value = "(string-null)";
	break;

    default:
	value = "(unknown)";
    }

    slaxOutput("%*sobject %p: type %s/%u%s%s%s%s (user %p/%p, index %u/%u)",
	       indent, tag, xop, name, xmlXPathObjectGetType(xop),
	       value ? ", value " : "", quote, value ?: "", value ? quote : "",
	       xmlXPathObjectGetUser(xop), xmlXPathObjectGetUser2(xop), xmlXPathObjectGetIndex(xop), xmlXPathObjectGetIndex2(xop));

    if (xmlXPathObjectGetType(xop) == XPATH_NODESET || xmlXPathObjectGetType(xop) == XPATH_XSLT_TREE) {
	nset = xmlXPathObjectGetNodesetval(xop);
	slaxOutput("%*snodesetval: %p -> %d", indent + 2, tag,
		   nset, nset ? xmlNodeSetGetNodeNr(nset) : 0);
	slaxDumpNodesetIndent(xmlXPathObjectGetNodesetval(xop), tag, indent + 4);
    }
}

void
slaxDumpObject (xmlXPathObjectPtr xop)
{
    slaxDumpObjectIndent(xop, "", 4);
}

static void
slaxDumpVarIndent (xsltStackElemPtr var, const char *tag, int indent)
{
    for (; var; var = xsltStackElemGetNext(var)) {
	slaxOutput("%*svar %p: comp %p, computed %d, name '%s', uri '%s'",
		   indent, tag, var, xsltStackElemGetComp(var),
		   xsltStackElemGetComputed(var),
		   slaxIntoString(xsltStackElemGetName(var)) ?: "",
		   slaxIntoString(xsltStackElemGetNameURI(var)) ?: "");
	slaxOutput("%*sselect '%s', level %d, flags %#04x, context %p",
		   indent + 2, tag, slaxIntoString(xsltStackElemGetSelect(var)) ?: "",
		   xsltStackElemGetLevel(var), xsltStackElemGetFlags(var),
		   xsltStackElemGetContext(var));

	if (xsltStackElemGetTree(var)) {
	    slaxOutput("%*stree (constructor): %p", indent + 2, tag,
		       xsltStackElemGetTree(var));
	}

        if (xsltStackElemGetValue(var)) {
	    slaxOutput("%*svalue: %p", indent + 2, tag, xsltStackElemGetValue(var));
	    slaxDumpObjectIndent(xsltStackElemGetValue(var), tag, indent + 4);
	}

	if (xsltStackElemGetFragment(var)) {
	    slaxOutput("%*sfragment %p:", indent + 2, tag,
		       xsltStackElemGetFragment(var));
	    slaxDump(xsltStackElemGetFragment(var));
	}
    }
}

void
slaxDumpVar (xsltStackElemPtr var)
{
    slaxDumpVarIndent(var, "", 4);
}
