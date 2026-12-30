/*
 * Copyright (c) 2006-2025, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * This file contains code that recursively descends an XSLT document,
 * emitting SLAX code that is functionaly equivalent.  Most of the work
 * is dull and most of the arguments are identical (and are often
 * unused), so the level of comments here is decidedly lower.
 *
 * One big item to be aware of is that the SWF_VERS_10 is used to
 * limit slaxwriter to avoid 1.1 (and later) features.
 */

#include "slaxinternals.h"
#include <string.h>
#include <libpsu/psustring.h>
#include <libslax/slax.h>
#include <libexslt/exslt.h>
#include "slaxparser.h"
#include "jsonlexer.h"

#define BUF_EXTEND 2048		/* Bump the buffer by this amount */

struct slax_writer_s {
    const char *sw_filename;	/* Filename being parsed */
    slaxWriterFunc_t sw_write;	/* Client callback */
    void *sw_data;		/* Client data */
    int sw_width;		/* Width limit */
    int sw_indent;		/* Indentation count */
    int sw_indent_extra;	/* Extra special indentation */
    char *sw_buf;		/* Output buffer */
    int sw_cur;			/* Current index in output buffer */
    int sw_bufsiz;		/* Size of the buffer in sw_buf[] */
    int sw_errors;		/* Errors reading or writing data */
    int sw_vers;		/* Target SLAX version number times 10 */
    char sw_version[8];		/* Version string */
    unsigned sw_flags;		/* Flags for this instance (SWF_*) */
};

/* Flags for sw_flags */
#define SWF_BLANKLINE	(1<<0)	/* Just wrote a blank line */
#define SWF_FORLOOP	(1<<1)	/* Just wrote a "for" loop */
#define SWF_LINENO	(1<<2)	/* Show line numbers */
#define SWF_WANT_PARENS	(1<<3)	/* Don't do the no-parens style (1.3) */
#define SWF_DOTDOTDOT	(1<<4)	/* Expression is a for/for-each select */

/* Values for sw_vers */
#define SWF_VERS_10	10	/* Version 1.0 features only */
#define SWF_VERS_11	11	/* Version 1.1 features only */
#define SWF_VERS_12	12	/* Version 1.2 features only */
#define SWF_VERS_13	13	/* Version 1.3 features only */

static const char slaxVarNsCallExt[] = EXT_PREFIX ":node-set(";
static const char slaxVarNsCallExsl[] = EXSL_PREFIX ":node-set(";
static const char slaxVarNsCallNoRtf[] = EXT_PREFIX ":no-rtf(";
static char slaxForVariablePrefix[] = FOR_VARIABLE_PREFIX;
static char slaxTernaryPrefix[] = SLAX_TERNARY_PREFIX;
static char slaxEltArgPrefix[] = SLAX_ELTARG_PREFIX;
static char slaxEltArgCall[] = EXT_PREFIX ":node-set($" SLAX_ELTARG_PREFIX;
char slaxEltArgCallPref[] = EXT_PREFIX ":node-set($";
static char slaxEltArgCallP2[] = EXT_PREFIX ":node-set";
static char slaxEltArgCallExsl[] = EXSL_PREFIX ":node-set($" SLAX_ELTARG_PREFIX;
char slaxEltArgCallPrefExsl[] = EXSL_PREFIX ":node-set($";
static char slaxEltArgCallP2Exsl[] = EXSL_PREFIX ":node-set";
static char slaxEltArgCallNoRtf[] = EXT_PREFIX ":no-rtf($" SLAX_ELTARG_PREFIX;
char slaxEltArgCallPrefNoRtf[] = EXT_PREFIX ":no-rtf($";
static char slaxEltArgCallP2NoRtf[] = EXT_PREFIX ":no-rtf";

/*
 * Return a pointer just past whichever RTF-avoidance wrap call prefix
 * (the legacy "slax-ext:node-set(", the "exsl:node-set(" the
 * "exsl-node-set-default" plan emitted for a while, or the current
 * "slax-ext:no-rtf(", see slaxAvoidRtf() in slaxloader.c) matches the
 * start of "str", or NULL if none do.  Lets the decompiler recognize
 * the wrap regardless of which form was in effect when the SLAX was
 * compiled.
 */
static const char *
slaxVarNsCallMatch (const char *str)
{
    size_t len;

    if (str == NULL)
	return NULL;

    len = sizeof(slaxVarNsCallExt) - 1;
    if (strncmp(str, slaxVarNsCallExt, len) == 0)
	return str + len;

    len = sizeof(slaxVarNsCallExsl) - 1;
    if (strncmp(str, slaxVarNsCallExsl, len) == 0)
	return str + len;

    len = sizeof(slaxVarNsCallNoRtf) - 1;
    if (strncmp(str, slaxVarNsCallNoRtf, len) == 0)
	return str + len;

    return NULL;
}

#define SLAX_CONTINUATION 2 /* Multiplier for indent of continuation lines  */
#define SLAX_FUZZ 10	    /* Fuzz factor for indentation */
#define SLAX_FUZZ_2 4	    /* Another fuzz factor that helps us feel safe */

static inline int
slaxV11 (slax_writer_t *swp)
{
    return (swp->sw_vers == 0 || swp->sw_vers >= SWF_VERS_11) ? TRUE : FALSE;
}

static inline int
slaxV12 (slax_writer_t *swp)
{
    return (swp->sw_vers == 0 || swp->sw_vers >= SWF_VERS_12) ? TRUE : FALSE;
}

static inline int
slaxV13 (slax_writer_t *swp)
{
    return (swp->sw_vers == 0 || swp->sw_vers >= SWF_VERS_13) ? TRUE : FALSE;
}

static inline int
slaxWantParens (slax_writer_t *swp)
{
    return (swp->sw_flags & SWF_WANT_PARENS);
}

/* Forward function declarations */
static int slaxTreeUsesExsl (xmlNodePtr nodep);
static void slaxWriteChildren(slax_writer_t *, xmlDocPtr, xmlNodePtr,
			      int, int, int);
static void slaxWriteXslElement(slax_writer_t *swp, xmlDocPtr docp,
				xmlNodePtr nodep, int *statep);
static void slaxWriteSort (slax_writer_t *, xmlDocPtr, xmlNodePtr);
static void slaxWriteCommentStatement (slax_writer_t *, xmlDocPtr, xmlNodePtr);
static void slaxWriteCallTemplate (slax_writer_t *swp, xmlDocPtr docp,
				   xmlNodePtr nodep);

static int slaxIndent = 4;
static const char *slaxSpacesAroundAttributeEquals = "";

void
slaxSetIndent (int indent)
{
    slaxIndent = indent;
}

void
slaxSetSpacesAroundAttributeEquals (int spaces)
{
    slaxSpacesAroundAttributeEquals = spaces ? " " : "";
}

void
slaxWriteIndent (slax_writer_t *swp, int change)
{
    swp->sw_indent += change;
}

static inline void *
slaxMemrchr (void *s, int c, size_t n)
{
    unsigned char *cp = s;
    unsigned char ch = (unsigned char) c;

    if (n != 0) {
	cp += n;
	do {
	    if (*(--cp) == ch)
		return cp;
	} while (--n != 0);
    }

    return NULL;
}

/*
 * slaxMemrnchr: like memrchr(), but the negative form: return a
 * pointer to right-most character that does not match the given
 * character.  
 */
static inline void *
slaxMemrnchr (void *vp, int c, size_t len)
{
    unsigned char *start = vp;
    unsigned char *cp;
    unsigned char ch = (unsigned char) c;

    if (len == 0)
	return NULL;

    for (cp = start + len - 1;; cp--) {
	if (*cp != ch)		/* If the character doesn't fit... */
	    return cp;		/* ... you must-a quit */
	if (cp == start)	/* Stop before going off the left end */
	    break;
    }

    return NULL;
}

/*
 * slaxMemnchr: like memchr(), but the negative form: return a
 * pointer to right-most character that does not match the given
 * character.  
 */
static inline void *
slaxMemnchr (void *vp, int c, size_t len)
{
    unsigned char *start = vp;
    unsigned char *endp = start + len;
    unsigned char *cp;
    unsigned char ch = (unsigned char) c;

    if (len == 0)
	return NULL;

    for (cp = start; cp < endp; cp++) {
	if (*cp != ch)		/* If the character doesn't fit... */
	    return cp;		/* ... you must-a quit */
    }

    return NULL;
}

int
slaxWriteNewline (slax_writer_t *swp, int change)
{
    int rc;

    if (swp->sw_buf == NULL)
	return 0;

    if (swp->sw_cur == 0)
	swp->sw_flags |= SWF_BLANKLINE;
    else swp->sw_flags &= ~SWF_BLANKLINE;

    if (change < 0)
	swp->sw_indent += change;

    rc = (*swp->sw_write)(swp->sw_data, "%*s%s\n",
			  swp->sw_indent * slaxIndent, "", swp->sw_buf);
    if (rc < 0)
	swp->sw_errors += 1;

    if (change > 0) {
	swp->sw_indent += change;
	if (swp->sw_indent_extra) {
	    swp->sw_indent += swp->sw_indent_extra;
	    swp->sw_indent_extra = 0;
	}
	swp->sw_flags |= SWF_BLANKLINE; /* Indenting counts as a blank line */
    }

    swp->sw_cur = 0;
    swp->sw_buf[0] = '\0';
    return rc;
}

static int
slaxWriteBlankline (slax_writer_t *swp)
{
    if (swp->sw_flags & SWF_BLANKLINE)
	return 0;

    return slaxWriteNewline(swp, 0);
}

static char *
slaxWriteRealloc (slax_writer_t *swp, int need)
{
    char *cp;

    /* Make sure we're making enough room for the future */
    if (need < 2 * swp->sw_bufsiz)
	need = 2 * swp->sw_bufsiz;

    cp = xmlRealloc(swp->sw_buf, need);
    if (cp == NULL) {
	slaxLog("memory allocation failure");
	swp->sw_errors += 1;
	return NULL;
    }
    
    swp->sw_buf = cp;
    swp->sw_bufsiz = need;
    return cp;
}

static int
slaxIsXsl (xmlNodePtr nodep)
{
    xmlNsPtr ns = nodep ? xmlNodeGetNs(nodep) : NULL;

    if (ns && xmlNsGetHref(ns)
		&& streq((const char *) xmlNsGetHref(ns), XSL_URI))
	return TRUE;
    return FALSE;
}

static int
slaxIsXslAttr (xmlAttrPtr attrp)
{
    xmlNsPtr ns = attrp ? xmlAttrGetNs(attrp) : NULL;

    if (ns && xmlNsGetHref(ns)
		&& streq((const char *) xmlNsGetHref(ns), XSL_URI))
	return TRUE;
    return FALSE;
}

static inline int
slaxIsXslElement (xmlNodePtr nodep, const char *name)
{
    return nodep && xmlNodeGetType(nodep) == XML_ELEMENT_NODE
	&& slaxIsXsl(nodep) && streq(xmlNodeName(nodep), name);
}

/*
 * version 1.2 and earlier required parens for logic statements, but
 * we aren't needed for 1.3 and later.
 */
static const char **
slaxParens (slax_writer_t *swp)
{
    static const char *all_parens[] = { "", "", " {", "(", ")", ") {" };
    const char **parens = slaxWantParens(swp) ? all_parens + 3 : all_parens;

    return parens;
}

void
slaxWrite (slax_writer_t *swp, const char *fmt, ...)
{
    int rc = 0, len;
    char *cp;
    va_list vap;

    for (;;) {
	if (swp->sw_bufsiz != 0) {
	    len = swp->sw_bufsiz - swp->sw_cur;
	    cp = swp->sw_buf + swp->sw_cur;

	    va_start(vap, fmt);
	    rc = vsnprintf(cp, len, fmt, vap);
	    va_end(vap);

	    if (rc < 0)
		break;

	    if (rc < len) {		/* The text and its NUL fit */
		swp->sw_cur += rc;
		break;
	    }
	}

	len = swp->sw_cur + BUF_EXTEND;
	if (slaxWriteRealloc(swp, len) == NULL)
	    return;
    }
}

/*
 * Search a space seperated list of namespaces for a given one
 */
static int
slaxNsIsMember (const xmlChar *prefix_xmlchar, const char *list)
{
    const char *prefix = (const char *) prefix_xmlchar;
    static const char delims[] = " \t\n";
    const char *cp, *next;
    int len = strlen(prefix);

    for (cp = list; *cp; cp = next) {
	next = cp + strcspn(cp, delims);
	if (len == next - cp && *prefix == *cp
	        && strncmp(prefix, cp, next - cp) == 0)
	    return TRUE;

	/*
	 * If we're not at the end of the string, more over any whitespace
	 */
	if (*next)
	    next += strspn(next, delims);
    }

    return FALSE;
}

static int
slaxIsWhiteString (const xmlChar *str)
{
    for ( ; *str; str++)
	if (*str != ' ' && *str != '\t' && *str != '\r'  && *str != '\n')
	    return FALSE;

    return TRUE;
}

/*
 * We reserve all prefixes, valiable names, etc starting with 'slax'
 */
static int
slaxIsReserved (const char *name)
{
    return (name
	    && name[0] == 's'
	    && name[1] == 'l'
	    && name[2] == 'a'
	    && name[3] == 'x');
}

static void
slaxWriteNamespaceAlias (slax_writer_t *swp, xmlDocPtr docp UNUSED,
			 xmlNodePtr nodep)
{
    char *alias = slaxGetAttrib(nodep, ATT_STYLESHEET_PREFIX);
    char *results = slaxGetAttrib(nodep, ATT_RESULT_PREFIX);

    slaxWrite(swp, "ns-alias %s %s;",
	      alias ?: UNKNOWN_EXPR, results ?: UNKNOWN_EXPR);
    slaxWriteNewline(swp, 0);

    xmlFreeAndEasy(alias);
    xmlFreeAndEasy(results);
}

static int
slaxWriteIsXmlns (xmlAttrPtr attrp)
{
    return slaxIsXmlns((const char *) xmlAttrGetName(attrp));
}

static int
slaxWriteAllNs2 (slax_writer_t *swp, xmlDocPtr docp, xmlNodePtr nodep)
{
    char *excludes = slaxGetAttrib(nodep, ATT_EXCLUDE_RESULT_PREFIXES);
    char *extensions = slaxGetAttrib(nodep, ATT_EXTENSION_ELEMENT_PREFIXES);
    int hit = 0;
    xmlNodePtr childp;
    xmlNsPtr cur;

    for (cur = xmlNodeGetNsDef(nodep); cur; cur = xmlNsGetNext(cur)) {
	if (xmlNsGetHref(cur) && streq((const char *) xmlNsGetHref(cur), XSL_URI))
	    continue;

	if (slaxIsReserved((const char *) xmlNsGetPrefix(cur)))
	    continue;

	/*
	 * The "exsl" namespace is added unconditionally whenever we
	 * wrap a ":=" assignment (see slaxAvoidRtf()), but the
	 * decompiler may later collapse that wrap's
	 * "exsl:node-set(...)" text back into a plain ":=", leaving
	 * the namespace declared but never referenced.  Skip it in
	 * that case; genuine hand-written "exsl:" usage elsewhere in
	 * the tree still gets its "ns" line.
	 */
	if (xmlNsGetPrefix(cur)
		&& streq((const char *) xmlNsGetPrefix(cur), EXSL_PREFIX)) {
	    xmlNodePtr root = docp ? xmlDocGetRootElement(docp) : nodep;

	    if (!slaxTreeUsesExsl(root))
		continue;
	}

	if (xmlNsGetPrefix(cur)) {
	    const char *tag1 = "";
	    const char *tag2 = "";

	    slaxWrite(swp, "ns %s ", xmlNsGetPrefix(cur));
	    if (excludes && slaxNsIsMember(xmlNsGetPrefix(cur), excludes))
		tag1 = "exclude ";
	    if (extensions && slaxNsIsMember(xmlNsGetPrefix(cur), extensions))
		tag2 = "extension ";
	    slaxWrite(swp, "%s%s= \"%s\";", tag1, tag2, xmlNsGetHref(cur));
	} else slaxWrite(swp, "ns \"%s\";", xmlNsGetHref(cur));

	slaxWriteNewline(swp, 0);
	hit += 1;
    }

    if (slaxV11(swp)) {
	for (childp = xmlNodeGetChildren(nodep); childp; childp = xmlNodeGetNext(childp)) {
	    if (xmlNodeGetType(childp) ==  XML_ELEMENT_NODE
		&& slaxIsXsl(childp)
		&& streq((const char *) xmlNodeGetName(childp), "namespace-alias")) {

		slaxWriteNamespaceAlias(swp, docp, childp);
		hit += 1;
	    }
	}
    }

    xmlFreeAndEasy(excludes);
    xmlFreeAndEasy(extensions);

    return hit;
}

static void
slaxWriteAllNs (slax_writer_t *swp, xmlDocPtr docp UNUSED, xmlNodePtr nodep)
{
    int hit = slaxWriteAllNs2(swp, docp, nodep);
    if (hit)
	slaxWriteNewline(swp, 0);
}

/*
 * slaxIsDisableOutputEscaping:
 *   See if the "disable-output-escaping" attribute is set to "yes".
 * SLAX uses quoted text to represent text data (i.e. "foo") and
 * inline XPath expressions.  But if the disable-output-escaping attribute
 * is set, we don't want to do this, since it'll wreck everyone's fun.
 * So we test for it and the caller should do something sensible if we
 * return TRUE.
 */
static int
slaxIsDisableOutputEscaping (xmlNodePtr nodep)
{
    int rc;
    char *dis = slaxGetAttrib(nodep, ATT_DISABLE_OUTPUT_ESCAPING);
    if (dis == NULL)
	return FALSE;

    rc = streq(dis, "yes");

    xmlFreeAndEasy(dis);
    return rc;
}

static char *
slaxWriteCheckRoom (slax_writer_t *swp, int space)
{
    if (swp->sw_cur + space >= swp->sw_bufsiz)
	if (slaxWriteRealloc(swp, swp->sw_cur + space + BUF_EXTEND) == NULL)
	    return NULL;

    return swp->sw_buf + swp->sw_cur;
}

#define SEF_NEWLINE	(1<<0)	/* Escape newlines */
#define SEF_DOUBLEQ	(1<<1)	/* Escape double quotes */
#define SEF_SINGLEQ	(1<<2)	/* Escape single quotes */

#define SEF_ATTRIB	(SEF_NEWLINE | SEF_DOUBLEQ)
#define SEF_TEXT	(SEF_NEWLINE | SEF_DOUBLEQ)

/*
 * Write an escaped character to the output file.  Note that this
 * is "slax-escaped", which means C-style backslashed characters.
 */
static const char *
slaxWriteEscapedChar (slax_writer_t *swp, const char *inp, unsigned flags)
{
    char *outp;
    unsigned char ch = *inp;

    switch (ch) {
    case '\n':
	if (!(flags & SEF_NEWLINE))
	    goto escape_one;
	ch = 'n';
	goto escape_two;

    case '\r':
	ch = 'r';
	goto escape_two;

    case '\"':
	if (!(flags & SEF_DOUBLEQ))
	    goto escape_one;
	/* fallthru */

    case '\\':
    escape_two:
	outp = slaxWriteCheckRoom(swp, 2);
	if (outp == NULL)
	    return NULL;
	*outp++ = '\\';
	*outp++ = ch;
	swp->sw_cur += 2;
	break;

    case '\'':
	if (flags & SEF_SINGLEQ)
	    goto escape_two;
	/* fallthru */

    default:
    escape_one:
	outp = slaxWriteCheckRoom(swp, 1);
	if (outp == NULL)
	    return NULL;
	*outp++ = ch;
	swp->sw_cur += 1;
    }

    return inp;
}

static void
slaxWriteEscaped (slax_writer_t *swp, const char *str, unsigned flags)
{
    const char *inp;
    char *outp;

    outp = slaxWriteCheckRoom(swp, 1); /* Save room for trailing NUL */
    if (outp == NULL)
	return;

    for (inp = str; inp && *inp; inp++)
	inp = slaxWriteEscapedChar(swp, inp, flags);
}

static void
slaxWriteExpr (slax_writer_t *swp, xmlChar *content,
	       int initializer, int disable_escaping)
{
    slaxWrite(swp, "%s\"",
	      initializer ? ""
	      : (slaxV11(swp) && disable_escaping) ? "uexpr " : "expr ");
    slaxWriteEscaped(swp, (char *) content, SEF_TEXT);
    slaxWrite(swp, "\";");
    slaxWriteNewline(swp, 0);
}

static void
slaxWriteText (slax_writer_t *swp, xmlDocPtr docp UNUSED, xmlNodePtr nodep)
{
    xmlNodePtr childp;
    int disable_escaping = slaxIsDisableOutputEscaping(nodep);

    for (childp = xmlNodeGetChildren(nodep); childp; childp = xmlNodeGetNext(childp)) {
	if (xmlNodeGetType(childp) == XML_TEXT_NODE)
	    slaxWriteExpr(swp, xmlNodeGetContentRaw(childp), FALSE, disable_escaping);
    }
}

static int
slaxNeedsBraces (xmlNodePtr nodep)
{
    xmlNodePtr childp;
    int hits = 0;

    if (xmlNodeGetNsDef(nodep))
	return TRUE;

    for (childp = xmlNodeGetChildren(nodep); childp; childp = xmlNodeGetNext(childp)) {
	if (xmlNodeGetType(childp) == XML_TEXT_NODE) {
	    if (!slaxIsWhiteString(xmlNodeGetContentRaw(childp)))
		if (hits++)
		    return TRUE;
	    continue;
	}

	if (xmlNodeGetType(childp) == XML_ELEMENT_NODE && slaxIsXsl(childp)) {

	    if (streq((const char *) xmlNodeGetName(childp), ELT_VALUE_OF)
		    || streq((const char *) xmlNodeGetName(childp), ELT_TEXT)) {
		if (slaxIsDisableOutputEscaping(childp))
		    return TRUE;

		if (hits++)
		    return TRUE;
		continue;
	    }
	}

	/*
	 * Anything else requires a level of braces
	 */
	return TRUE;
    }

    return FALSE;
}

/*
 * slaxNeedsBlock:
 *   Determine if the node needs a containing block (braces)
 * nodep: the node to inspect
 * Returns TRUE if the node needs a block
 */
static int
slaxNeedsBlock (xmlNodePtr nodep)
{
    xmlNodePtr childp;
    int count = 0;

    if (xmlNodeGetNsDef(nodep))
	return TRUE;

    for (childp = xmlNodeGetChildren(nodep); childp; childp = xmlNodeGetNext(childp)) {
	if (xmlNodeGetType(childp) == XML_TEXT_NODE) {
	    if (slaxIsWhiteString(xmlNodeGetContentRaw(childp)))
		continue;
	    if (count++)
		return TRUE;
	}

	if (xmlNodeGetType(childp) == XML_ELEMENT_NODE) {
	    /*
	     * If this is an XSLT element, we need to bust it out
	     */
	    if (slaxIsXsl(childp))
		return TRUE;

	    /*
	     * If there are multiple elements, they'll need a block
	     */
	    if (count++)
		return TRUE;
	}
    }

    return FALSE;
}

static inline void
slaxWriteValue (slax_writer_t *swp, const char *value)
{
    /*
     * This is a remnant from when slaxWriteValue handled concat()
     * expansion, and should shortly be removed altogether.
     */
    slaxWrite(swp, "%s", value);
}

static int
slaxRewriteEltArgWriter (void *data, const char *fmt, ...)
{
    char buf[BUFSIZ], *bp = buf;
    slax_string_t ***resp = data, *ssp;
    int rc;

    va_list vap;

    va_start(vap, fmt);

    rc = vsnprintf(buf, sizeof(buf), fmt, vap);
    if (rc > (int) sizeof(buf)) {
	bp = alloca(rc + 1);
	rc = vsnprintf(bp, rc, fmt, vap);
    }

    ssp = slaxStringLiteral(bp, 0);
    if (ssp) {
	**resp = ssp;
	*resp = &ssp->ss_next;
    }

    va_end(vap);

    return 0;
}

/*
 * Rewrite a element argument inside an xpath expression.  This
 * involves (a) finding the argument, (b) parsing the associated
 * variable, and (c) inserting it back into the string.  Since a
 * slax_string is just a linked list of tokens, the insert is
 * the easy part.
 */
static slax_string_t *
slaxRewriteEltArg (slax_writer_t *swp, xmlNodePtr nodep,
		   slax_string_t *data)
{
    slax_string_t *results = data;
    slax_string_t **tailp = &results;
    slax_string_t *ssp;
    slax_string_t *output, *trash;
    slax_string_t **val;
    char *varname, *name;
    slax_writer_t sw;
    int need_braces;
    xmlNodePtr curp;
    char *buf = NULL;
    int bufsiz = 0;
    xmlNodePtr searchp;

    searchp = slaxHandleEltArgSafeInsert(nodep);
    if (searchp)
	nodep = searchp;

    /* Use our own writer and write function */

    bzero(&sw, sizeof(sw));
    sw.sw_vers = swp->sw_vers;
    sw.sw_flags = swp->sw_flags;

    sw.sw_write = slaxRewriteEltArgWriter;

    for (;; tailp = &ssp->ss_next) {
	ssp = *tailp;
	if (ssp == NULL)
	    break;
	if (!streq(ssp->ss_token, slaxEltArgCallP2)
	    && !streq(ssp->ss_token, slaxEltArgCallP2Exsl)
	    && !streq(ssp->ss_token, slaxEltArgCallP2NoRtf))
	    continue;
	ssp = ssp->ss_next;
	if (ssp == NULL)
	    break;
	if (ssp->ss_ttype != L_OPAREN)
	    continue;
	ssp = ssp->ss_next;
	if (ssp == NULL)
	    break;
	varname = ssp->ss_token;
	if (ssp->ss_ttype != T_VAR || varname[0] != '$'
	    || strncmp(++varname, slaxEltArgPrefix,
		       sizeof(slaxEltArgPrefix) - 1) != 0)
	    continue;
	ssp = ssp->ss_next;
	if (ssp == NULL)
	    break;
	if (ssp->ss_ttype != L_CPAREN)
	    continue;

	/*
	 * Okay, so now we've found one.  tailp points to the location to
	 * put the new string (either our data parameter or some slax_string's
	 * ss_next field), varname is the name of our variable (with no '$'),
	 * and nodep is the node where we should be looking for our definition.
	 */
	slaxLog("slaxRewriteEltArg: found '%s'", varname);
	for (curp = nodep; curp; curp = xmlNodeGetPrev(curp)) {
	    if (xmlNodeGetType(curp) != XML_ELEMENT_NODE)
		continue;
	    if (!streq(ELT_VARIABLE, (const char *) xmlNodeGetName(curp)))
		continue;
	    if (!slaxIsXsl(curp))
		continue;
	    name = slaxGetAttrib(curp, ATT_NAME);
	    if (name == NULL)
		continue;
	    if (streq(varname, name)) {
		xmlFree(name);
		break;
	    }
	    xmlFree(name);
	}

	if (curp == NULL) {
	    slaxLog("slaxRewriteEltArg: variable not found: %s", varname);
	    continue;
	}

	/*
	 * Now we have the variable and it's contents.  We just need
	 * to write them into the XPath slax_string_t chain.  To do
	 * this, we need to build our own slax_writer_t with a custom
	 * function that churns out slax_string_t's into a chain.
	 * Intentation is also tricky, but we use sw_indent_extra
	 * to get what we need.  It's a one-time indent bonus for
	 * the next indent (slaxWriteNewline) call.
	 */
	need_braces = slaxNeedsBlock(curp);
	output = NULL;
	val = &output;
	sw.sw_data = &val;
	sw.sw_cur = 0;
	sw.sw_errors = 0;
	sw.sw_indent = 0;
	sw.sw_indent_extra = swp->sw_indent;

	if (need_braces) {
	    slaxWrite(&sw, "{");
	    slaxWriteNewline(&sw, NEWL_INDENT);
	}

	slaxWriteChildren(&sw, xmlNodeGetDoc(curp), curp, TRUE, FALSE, need_braces);

	if (need_braces)
	    slaxWrite(&sw, "}");

	/* Make a string of anything left in the buffer */
	if (sw.sw_cur) {
	    if (sw.sw_indent) {
		/*
		 * We have to build an "indentation string" ourselves,
		 * since we don't want to make a newline after the close
		 * brace.  This is easy enough, since we just make some
		 * padding, build a string and insert it into the chain.
		 * The only tricky bit is that we know that when the
		 * slaxString concatenation code fires off, it will put
		 * spaces between tokens like this, so we trim the
		 * padding by two, one for the space inserted before and
		 * one for after.
		 */
		int len = swp->sw_indent * slaxIndent - 2;
		slax_string_t *padp;

		if (len > bufsiz) {
		    bufsiz = (((len + BUFSIZ) / BUFSIZ) + 1) * BUFSIZ;
		    buf = alloca(bufsiz);
		}

		memset(buf, ' ', len);
		buf[len] = '\0';
		padp = slaxStringLiteral(buf, 0);
		if (padp) {
		    *val = padp;
		    val = &(*val)->ss_next;
		}
	    }

	    sw.sw_buf[sw.sw_cur] = '\0';
	    *val = slaxStringLiteral(sw.sw_buf, 0);
	    val = &(*val)->ss_next;
	}

	if (output == NULL)
	    continue;

	/*
	 * Now we have the string, ready to be assembled.  Put the
	 * part together and discard the slax:node-set() we are
	 * replacing.
	 */
	trash = *tailp;
	*tailp = output;
	*val = ssp->ss_next;
	ssp->ss_next = NULL;
	ssp = *val;
	slaxStringFree(trash);
    }

    xmlFreeAndEasy(sw.sw_buf);

    return results;
}

/*
 * Return TRUE if xpath is one slax:build-sequence() call and nothing
 * else (no other call to it inside), so it can be written as "...".
 */
static int
slaxWriteIsSequence (const char *xpath)
{
    static const char fname[] = SLAX_PREFIX ":" FUNC_BUILD_SEQUENCE "(";
    const char *cp = xpath;
    int depth = 0;

    while (isspace((int) *cp))
	cp += 1;

    if (strncmp(cp, fname, sizeof(fname) - 1) != 0)
	return FALSE;

    cp += sizeof(fname) - 2;	/* Point at the '(' */
    if (strstr(cp, FUNC_BUILD_SEQUENCE "(") != NULL)
	return FALSE;

    for ( ; *cp; cp++) {
	if (*cp == '\'' || *cp == '"') {
	    const char *ep = strchr(cp + 1, *cp);
	    if (ep == NULL)
		return FALSE;
	    cp = ep;
	} else if (*cp == '(') {
	    depth += 1;
	} else if (*cp == ')') {
	    depth -= 1;
	    if (depth == 0)
		break;
	}
    }

    if (*cp != ')')
	return FALSE;

    for (cp += 1; isspace((int) *cp); cp++)
	continue;

    return (*cp == '\0');
}

/*
 * Turn an XPath expression into a SLAX one.  Returns a freshly
 * allocated string, or NULL.
 */
static slax_string_t *
slaxMakeExpressionString (slax_writer_t *swp, xmlNodePtr nodep,
			  const char *xpath)
{
    slax_data_t sd;
    int rc;
    xmlParserCtxtPtr ctxt;
    xmlNodePtr fakep = NULL;
    char *buf;

    if (xpath == NULL || *xpath == '\0')
	return NULL;

    ctxt = slaxSetupFakeContext();
    if (ctxt == NULL)
	return NULL;

    bzero(&sd, sizeof(sd));
    sd.sd_parse = sd.sd_ttype = M_PARSE_XPATH; /* We want to parse XPath */
    sd.sd_ctxt = ctxt;
    sd.sd_flags |= SDF_NO_SLAX_KEYWORDS;

    /*
     * The parser takes "..." only as the whole select of a for or
     * for-each, so only there can build-sequence() be written as one.
     */
    if ((swp->sw_flags & SWF_DOTDOTDOT) && slaxWriteIsSequence(xpath))
	sd.sd_flags |= SDF_DOTDOTDOT;

    /* sd_nodep is used for ternary expression, which aren't in SLAX-1.0 */
    if (slaxV11(swp))
	sd.sd_nodep = nodep;

    xmlParserCtxtSetVersion(ctxt, xmlCharStrdup(XML_DEFAULT_VERSION));
    xmlParserCtxtSetUserData(ctxt, &sd);

    if (nodep)
	sd.sd_line = xmlNodeGetLine(nodep);

    fakep = xmlNewNode(NULL, (const xmlChar *) ELT_STYLESHEET);
    if (fakep == NULL)
	goto fail;

    sd.sd_xsl_ns = xmlNewNs(fakep, (const xmlChar *) XSL_URI,
			    (const xmlChar *) XSL_PREFIX);
    xmlSetNs(fakep, sd.sd_xsl_ns); /* Noop if NULL */

    xmlParserPushNode(ctxt, fakep);

    sd.sd_len = strlen(xpath);
    buf = alloca(sd.sd_len + 1);
    if (buf == NULL)		/* Should not occur */
	goto fail;
    memcpy(buf, xpath, sd.sd_len + 1);
    sd.sd_buf = buf;

    rc = slaxParse(&sd);

    fakep = xmlParserPopNode(ctxt);
    if (fakep)
	xmlFreeNode(fakep);

    xmlFreeParserCtxt(ctxt);
    ctxt = NULL;

    if (sd.sd_errors) {
	swp->sw_errors += sd.sd_errors;
	xmlParserError(ctxt, "%s: %d error%s detected during parsing (%d)\n",
	     sd.sd_filename, sd.sd_errors, (sd.sd_errors == 1) ? "" : "s", rc);
	goto fail;
    }

    if (sd.sd_xpath == NULL) {
	/*
	 * Something's wrong so we punt and return the original string
	 */
	slaxLog("slax: xpath conversion failed: nothing returned");
	swp->sw_errors += 1;
	goto fail;
    }

    /* Rewrite any elements-as-arguments in the Xpath expression */
    if (slaxV12(swp))
	slaxRewriteEltArg(swp, nodep, sd.sd_xpath);

    return sd.sd_xpath;

fail:
    if (ctxt)
	xmlFreeParserCtxt(ctxt);

    return NULL;
}

/*
 * Return TRUE if an expression needs parens to be written as the
 * value of an attribute on a literal element.  The attribute grammar
 * (the "xpl_" rules) has no relational operators, since ">" ends the
 * tag, and refuses "/" alone.  The lexer takes "div", "mod", "and"
 * and "or" there as names, since they can be attribute names.
 * Inside parens or brackets anything goes.
 */
static int
slaxAttribNeedsParens (slax_string_t *ssp)
{
    int depth = 0;

    if (ssp->ss_ttype == L_SLASH && ssp->ss_next == NULL)
	return TRUE;

    for ( ; ssp; ssp = ssp->ss_next) {
	switch (ssp->ss_ttype) {
	case L_OPAREN:
	case L_OBRACK:
	    depth += 1;
	    break;

	case L_CPAREN:
	case L_CBRACK:
	    depth -= 1;
	    break;

	case K_AND:
	case K_DIV:
	case K_MOD:
	case K_OR:
	case L_GRTR:
	case L_GRTREQ:
	case L_LESS:
	case L_LESSEQ:
	    if (depth == 0)
		return TRUE;
	    break;
	}
    }

    return FALSE;
}

/*
 * Return a freshly allocated copy of a string, wrapped in parens.
 */
static char *
slaxParenDup (const char *str)
{
    size_t len = strlen(str);
    char *res = xmlMalloc(len + 3);
    if (res == NULL)
	return NULL;

    res[0] = '(';
    memcpy(res + 1, str, len);
    res[len + 1] = ')';
    res[len + 2] = '\0';

    return res;
}

/*
 * Turn an XPath expression into a SLAX one.  Returns a freshly
 * allocated buffer, or NULL.  If "attrib" is set, the result is
 * the value of an attribute on a literal element, so it gets parens
 * when it needs them (see slaxAttribNeedsParens()).
 */
static char *
slaxDoMakeExpression (slax_writer_t *swp, xmlNodePtr nodep,
		      const char *xpath, int attrib)
{
    slax_string_t *ssp;
    char *buf;

    ssp = slaxMakeExpressionString(swp, nodep, xpath);
    if (ssp == NULL) {
fail:
	/*
	 * SLAX XPath expressions are completely backwards compatible
	 * with XSLT, so we can make an ugly version of the expression
	 * by simply returning a copy of our input.  You get "and" instead
	 * of "&&", but it's safe enough.  An attribute value can't
	 * be checked, so it always gets parens.
	 */
	if (attrib)
	    return slaxParenDup(xpath);
	return (char *) xmlCharStrdup(xpath);
    }

    buf = slaxStringAsChar(ssp, SSF_QUOTES | SSF_ESCAPE);

    if (buf == NULL) {
	slaxLog("slax: xpath conversion failed: no buffer");
	goto fail;
    }

    slaxLog("slax: xpath conversion: %s", buf);

    if (attrib && slaxAttribNeedsParens(ssp)) {
	char *res = slaxParenDup(buf);

	xmlFree(buf);
	buf = res;
    }

    slaxStringFree(ssp);

    return buf;
}

static char *
slaxMakeExpression (slax_writer_t *swp, xmlNodePtr nodep, const char *xpath)
{
    return slaxDoMakeExpression(swp, nodep, xpath, FALSE);
}

/*
 * Emit an expression, performing a basic token-based line wrapping.
 * We don't always stay within the line limits, if the tokens are
 * insanely long, but we try to ensure line breaks are at reasonable
 * spots, as identified by the "marks" array, which is of equal size
 * to the "buf" expression data (len) and contains marks for each
 * token, as generated by slaxStringCopyMarked(), which inserts the
 * marks as it copies various tokens (slax_string_t) into the buffer.
 * This data contains no 'nesting' information, so we can't be truly
 * smart, but it's enough so we don't put a line break in the middle
 * of a quoted string.
 *
 * Note that the normal slaxWrite() funciton handles the real
 * indentation, so we don't have to.  We only add some "extra" for
 * continuation lines.
 */
static int
slaxWriteEmitExpression (slax_writer_t *swp, char *buf, int len,
			 int extra, char *marks)
{
    int line_width = swp->sw_width;

    /* If there's no width limit, just handle it quickly */
    if (line_width == 0) {
	slaxWriteValue(swp, buf);
	return FALSE;
    }

    char *bp = buf;
    char *mp = marks;
    char *cp;

    int base_length = swp->sw_indent * slaxIndent;
    int starting_length = swp->sw_cur + base_length + extra;
    int continuation = slaxIndent * SLAX_CONTINUATION;
    int next_length = starting_length + continuation;

    /* If the line is too long already, see what we can do about it */
    int too_far = (line_width >> 1) + (line_width >> 2); /* 3/4 of width */
    if (starting_length > too_far) {
	/*
	 * We are running out of space and at risk of making something
	 * ugly.  We've only got 1/4 of the line free, so we are
	 * willing to overflow by a bit, rather than end up putting
	 * one token per line.  It's a desperate choice of bad
	 * readability.
	 */
	if (starting_length > line_width - 3) /* Too close to the end */
	    goto just_print_it;

	/*
	 * The minimum continuation has to be adjusted, to shorten
	 * next_length to give us some hope, if just a little ...
	 */
	continuation = slaxIndent;
	next_length = base_length + continuation;

	cp = slaxMemnchr(mp, ' ', len);
	int first_length = cp ? cp - mp : 0;

	if (line_width - (swp->sw_cur + first_length) > SLAX_FUZZ_2) {
	    /*
	     * Too much already on the line, so we just toss it out and move on
	     */
	    slaxWriteNewline(swp, 0);
	    slaxWrite(swp, "%*s", continuation, "");
	    starting_length = next_length;
	}
    }

    /*
     * Emit output lines, wrapping lines when appropriate.  The
     * 'marks' array has a set of markers for when it's appropriate to
     * break lines.  It's not as pretty as a human, but it's not as
     * ugly as putting it all on one line.  Somewhere in the middle.
     */
    for (;;) {
	int count;
	int this_width = line_width ? line_width - starting_length : 0;

	if (this_width == 0 || len < this_width) {
	just_print_it:
	    slaxWriteValue(swp, bp);
	    break;
	}

	cp = slaxMemrnchr(mp, ' ', this_width);
	if (cp == NULL || cp == mp) {     /* No breaks?  */
	    /*
	     * Okay, no breaks in the first 'this_width' characters
	     * looking backward, but let's look forward, starting at
	     * that limit.
	     */
	    cp = slaxMemnchr(mp + this_width, ' ', len - this_width);
	    if (cp == NULL)	/* No spaces remaining in the line */
		goto just_print_it; /* ... so just print it */

	    count = cp - mp;	/* Update count for new mark */
	}

	/* We want to break _after_ a comma */
	if (cp[0] == ',' && cp[1] == ' ')
	    cp += 1;

	count = cp - mp;
	if (count == 0)		/* Something's broken; bail */
	    goto just_print_it;

	slaxWrite(swp, "%*.*s", count, count, bp);
	slaxWriteNewline(swp, 0);
	slaxWrite(swp, "%*s", continuation, "");

	bp += count;
	mp += count;
	len -= count;

	starting_length = next_length;
    }

    return FALSE;
}

/*
 * Turn an XPath expression into a SLAX one.  Write in to the output
 * with proper indentation, etc.
 */
static int
slaxWriteExpression (slax_writer_t *swp, xmlNodePtr nodep,
		     const char *xpath, const char *trailer, int change)
{
    unsigned flags = SSF_QUOTES | SSF_ESCAPE | SSF_NOT;
    slax_string_t *ssp;

    if (xpath == NULL)
	xpath = UNKNOWN_EXPR;

    ssp = slaxMakeExpressionString(swp, nodep, xpath);
    if (ssp == NULL) {
	/*
	 * SLAX XPath expressions are completely backwards compatible
	 * with XSLT, so we can make an ugly version of the expression
	 * by simply returning a copy of our input.  You get "and" instead
	 * of "&&", but it's safe enough.
	 */
	slaxWriteValue(swp, xpath);
    }

    int bufsiz;
    int has_parens = FALSE;
    int *has_parensp = (flags & SSF_NOPARENS) ? &has_parens : NULL;

    bufsiz = slaxStringLengthCheck(ssp, flags, has_parensp);
    if (bufsiz == 0)
	return TRUE;

    /*
     * If the expression does not have enclosing parens, drop the
     * SSF_NOPARENS flag, since slaxStringCopy() will honor it.
     */
    if (!has_parens)
	flags &= ~SSF_NOPARENS;

    char *buf = xmlMalloc(bufsiz);
    if (buf == NULL)
	return TRUE;

    char *marks = xmlMalloc(bufsiz);
    if (marks == NULL) {
	xmlFreeAndEasy(buf);
	return TRUE;
    }

    int len = slaxStringCopyMarked(buf, bufsiz, marks, ssp, flags);
    slaxLog("slax: xpath conversion: '%s'", buf);
    slaxLog("slax: xpath marks.....: '%s'", marks);

    int extra = trailer ? strlen(trailer) : 0;
    int rc = slaxWriteEmitExpression(swp, buf, len, extra, marks);

    if (trailer) {
	slaxWrite(swp, trailer);
	slaxWriteNewline(swp, change);
    }

    slaxStringFree(ssp);
    xmlFreeAndEasy(marks);
    xmlFreeAndEasy(buf);

    return rc;
}

char *
slaxConvertExpression (const char *opt_expression, int is_slax)
{
    char *res = NULL;
    slax_writer_t sw;

    bzero(&sw, sizeof(sw));
    sw.sw_filename = "internal";

    if (is_slax) {
	res = slaxSlaxToXpath(sw.sw_filename, 1, opt_expression, NULL);
    } else {
	res = slaxMakeExpression(&sw, NULL, opt_expression);
    }
    return res;
}

/*
 * Turn an attribute value template into a SLAX expression.  The
 * template can contain three things:
 *    literal strings:  "foo"
 *    XPath expressions in curly braces:  "{$foo+one}"
 *    Escaped braces: "{{" == "{", "}}" = "}"
 * Put this together and you get: "one{$two}{three[four = five]}{'six'}{{}}"
 *
 * If "attrib" is set, the result is the value of an attribute on a
 * literal element (see slaxDoMakeExpression()).
 */
static char *
slaxDoMakeAttribValueTemplate (slax_writer_t *swp, xmlNodePtr nodep,
			       const char *value, int attrib)
{
    slax_string_t *first = NULL, **tail = &first;

    char *buf = NULL, *endp, *sbuf;
    size_t slen = 0, blen;
    char *start, *cur;

    blen = strlen(value);
    if (blen == 0)
	return (char *) xmlCharStrdup("\"\"");

    buf = alloca(blen + 1);
    endp = buf + blen;
    memcpy(buf, value, blen + 1);

    for (start = cur = buf; cur < endp; cur++) {
	/* Unescaped "}}" */
	if (cur[0] == '}' && cur[1] == '}') {
	    memmove(cur + 1, cur + 2, endp-- - (cur + 2));
	    continue;
	}

	if (*cur != '{')	/* Ignore everything else */
	    continue;

	/* Unescaped "{{" */
	if (cur[1] == '{') {
	    memmove(cur + 1, cur + 2, endp-- - (cur + 2));
	    continue;
	}

	/*
	 * We're at the start of a sub-expression, and 'cur' points
	 * to the open brace.  Turn this into a string segment at
	 * the end of the string we're building.
	 */
	if (*start != '\0' && start != cur) {
	    if (slaxStringAddTail(&tail, first, start, cur - start, T_QUOTED))
		goto fail;
	}

	start = ++cur;		/* Save the start of the expression */

	/*
	 * Look for the closing brace.  This is not easy, since the spec
	 * says:
	 *
	 *    When an attribute value template is instantiated, a double
	 *    left or right curly brace outside an expression will be
	 *    replaced by a single curly brace. It is an error if a right
	 *    curly brace occurs in an attribute value template outside
	 *    an expression without being followed by a second right
	 *    curly brace. A right curly brace inside a Literal in an
	 *    expression is not recognized as terminating the expression.
	 *
	 * We could pass the whole expression into the XPath parser and
	 * let it find the closing brace, but that's an emmense pain.
	 * Instead, we track quotes and avoid terminating the expression
	 * for quoted close braces.
   	 */
	for (; cur < endp; cur++) {
	    if (*cur == '}') /* Found the close brace */
		break;

	    if (*cur == '\'' || *cur == '\"') {
		int quotes = *cur;

		for (cur++; cur < endp; cur++)
		    if (*cur == quotes)
			break;
	    }
	}

	/*
	 * We're now looking at the end of a sub-expression, with
	 * 'cur' pointing at the end and 'start' pointing at the
	 * beginning.
	 *
	 * At this point, we know we're looking at an XPath expression.
	 * We make a copy of this expression (so we can NUL terminate it)
	 * and call slaxMakeExpression to rebuild the expression in
	 * SLAX style.
	 */
        slen = cur - start;
	sbuf = alloca(slen + 1);
	memcpy(sbuf, start, slen);
	sbuf[slen] = '\0';

	char *mbuf = slaxDoMakeExpression(swp, nodep, sbuf, attrib);

	if (mbuf == NULL
	    || slaxStringAddTail(&tail, first, mbuf, strlen(mbuf), M_XPATH))
	    goto fail;

	xmlFree(mbuf);

	start = cur + 1;
    }

    /* If there's any trailing text, add it */
    
    if (start < endp) {
	if (slaxStringAddTail(&tail, first, start, endp - start, T_QUOTED))
	    goto fail;
    }

    buf = slaxStringAsChar(first, SSF_QUOTES | SSF_ESCAPE);

    slaxStringFree(first);

    return buf;
    
 fail:

    if (first)
	slaxStringFree(first);

    return NULL;
}

static char *
slaxMakeAttribValueTemplate (slax_writer_t *swp, xmlNodePtr nodep,
			     const char *value)
{
    return slaxDoMakeAttribValueTemplate(swp, nodep, value, FALSE);
}

/*
 * Return the quoting style suitable for the given content.  Sadly,
 * XML supports only one or the other, with no escaping mechanism.
 */
static unsigned
slaxWriteContentQuote (slax_writer_t *swp UNUSED, const char *content)
{
    for (const char *cp = content; *cp; cp++) {
	if (*cp == '\'')
	    return SEF_NEWLINE | SEF_DOUBLEQ;
	else if (*cp == '\"')
	    return SEF_NEWLINE | SEF_SINGLEQ;
    }

    return SEF_NEWLINE;
}

static void
slaxWriteContent (slax_writer_t *swp, xmlDocPtr docp UNUSED, xmlNodePtr nodep)
{
    xmlNodePtr childp;
    int first = TRUE;

    for (childp = xmlNodeGetChildren(nodep); childp; childp = xmlNodeGetNext(childp)) {

	if (xmlNodeGetType(childp) == XML_TEXT_NODE) {
	    if (!slaxIsWhiteString(xmlNodeGetContentRaw(childp))) {
		if (!first)
		    slaxWrite(swp, " _ ");
		else first = FALSE;
		unsigned flags = slaxWriteContentQuote(swp,
				    (const char *) xmlNodeGetContentRaw(childp));
		const char *quote = (flags & SEF_SINGLEQ) ? "'" : "\"";
		slaxWrite(swp, quote);
		slaxWriteEscaped(swp, (char *) xmlNodeGetContentRaw(childp), flags);
		slaxWrite(swp, quote);
	    }
	    continue;
	}

	if (xmlNodeGetType(childp) == XML_ELEMENT_NODE && slaxIsXsl(childp)) {

	    if (streq((const char *) xmlNodeGetName(childp), ELT_VALUE_OF)) {
		char *sel = slaxGetAttrib(childp, ATT_SELECT);
		if (sel) {
		    if (!first)
			slaxWrite(swp, " _ ");
		    else first = FALSE;
		    slaxWriteExpression(swp, nodep, sel, NULL, 0);
		    xmlFreeAndEasy(sel);
		}

	    } else if (streq((const char *) xmlNodeGetName(childp), ELT_TEXT)) {
		xmlNodePtr gcp;

		for (gcp = xmlNodeGetChildren(childp); gcp; gcp = xmlNodeGetNext(gcp)) {
		    if (xmlNodeGetType(gcp) == XML_TEXT_NODE
			&& !slaxIsWhiteString(xmlNodeGetContentRaw(gcp))) {
			if (!first)
			    slaxWrite(swp, " _ ");
			else
			    first = FALSE;

			unsigned flags = slaxWriteContentQuote(swp,
					    (const char *) xmlNodeGetContentRaw(gcp));
			const char *quote = (flags & SEF_SINGLEQ) ? "'" : "\"";
			slaxWrite(swp, quote);
			slaxWriteEscaped(swp, (char *) xmlNodeGetContentRaw(gcp), flags);
			slaxWrite(swp, quote);
		    }
		}
	    }
	}
    }
}

static int
slaxWriteJsonArrayOneliner (xmlNodePtr nodep)
{
    xmlNodePtr childp;

    for (nodep = xmlNodeGetChildren(nodep); nodep; nodep = xmlNodeGetNext(nodep)) {
	if (xmlNodeGetType(nodep) != XML_ELEMENT_NODE) /* Must be an element */
	    return FALSE;

	/* Should look at the attributes of that element, but .... */

	childp = xmlNodeGetChildren(nodep);
	if (childp == NULL) /* Must have one child */
	    return FALSE;
	if (xmlNodeGetNext(childp) != NULL) /* Must have one exactly child */
	    return FALSE;

	if (xmlNodeGetType(childp) != XML_TEXT_NODE) /* Must be a text node */
	    return FALSE;
    }

    return TRUE;
}

static int
slaxWriteJsonIsArray (xmlNodePtr nodep)
{
    xmlNodePtr parent = xmlNodeGetParent(nodep);

    if (parent == NULL)
	return FALSE;

    if (!slaxJsonIsTaggedNode(nodep))
	return FALSE;

    if (parent) {
	xmlAttrPtr attrp;
	for (attrp = xmlNodeGetProperties(parent); attrp; attrp = xmlAttrGetNext(attrp)) {
	    if (xmlAttrGetChildren(attrp) && xmlNodeGetContentRaw(xmlAttrGetChildren(attrp))) {
		char *content = (char *) xmlNodeGetContentRaw(xmlAttrGetChildren(attrp));

		if (streq((const char *) xmlAttrGetName(attrp), ATT_TYPE)
		    && streq(content, VAL_ARRAY))
		    return TRUE;
	    }
	}
    }

    return FALSE;
}

static void
slaxWriteJsonValueTyped (slax_writer_t *swp, xmlDocPtr docp UNUSED,
			 xmlNodePtr nodep, int trailing_newline,
			 const char *type_name)
{
    const char *comma = xmlNodeGetNext(nodep) ? "," : "";

    if (type_name == NULL) {
	goto simple;
    } else if (streq(type_name, "number")) {
	xmlNodePtr children = xmlNodeGetChildren(nodep);
	if (children && xmlNodeGetType(children) == XML_TEXT_NODE) {
	    slaxWrite(swp, " %s%s", xmlNodeGetContentRaw(children), comma);
	    if (trailing_newline)
		slaxWriteNewline(swp, 0);
	} else goto simple;

    } else if (streq(type_name, "true")
	       || streq(type_name, "false")
	       || streq(type_name, "null")) {
	slaxWrite(swp, " %s%s", type_name, comma);
	if (trailing_newline)
	    slaxWriteNewline(swp, 0);

    } else {
    simple:
	if (xmlNodeGetChildren(nodep))
	    slaxWrite(swp, " \"%s\"%s", xmlNodeGetContentRaw(xmlNodeGetChildren(nodep)), comma);

	if (trailing_newline)
	    slaxWriteNewline(swp, 0);
    }
}

static void
slaxWriteJsonValue (slax_writer_t *swp, xmlDocPtr docp, xmlNodePtr nodep,
		    int trailing_newline)
{
    xmlAttrPtr attrp;

    for (attrp = xmlNodeGetProperties(nodep); attrp; attrp = xmlAttrGetNext(attrp)) {
	if (xmlAttrGetChildren(attrp) && xmlNodeGetContentRaw(xmlAttrGetChildren(attrp))) {
	    char *content = (char *) xmlNodeGetContentRaw(xmlAttrGetChildren(attrp));

	    if (streq((const char *) xmlAttrGetName(attrp), ATT_TYPE)) {
		slaxWriteJsonValueTyped(swp, docp, nodep, trailing_newline,
					content);
		return;
	    }
	}
    }
}

static void
slaxWriteJsonElement (slax_writer_t *swp, xmlDocPtr docp, xmlNodePtr nodep,
		      int trailing_newline, const char *elt_name,
		      const char *type_name)
{
    int array = slaxWriteJsonIsArray(nodep);

    if (elt_name == NULL)
	elt_name = (const char *) xmlNodeGetName(nodep);

    if (!array)
	slaxWrite(swp, "\"%s\":", elt_name);

    if (type_name == NULL) {
	if (xmlNodeGetChildren(nodep) == NULL) {
	    slaxWrite(swp, "(null: %s)", type_name);
	    if (trailing_newline)
		slaxWriteNewline(swp, 0);

	} else if (xmlNodeGetType(xmlNodeGetChildren(nodep)) != XML_TEXT_NODE) {
	    slaxWrite(swp, " {");
	    slaxWriteNewline(swp, NEWL_INDENT);
	    slaxWriteChildren(swp, docp, nodep, FALSE, FALSE, trailing_newline);
	    slaxWrite(swp, "}");
	    if (trailing_newline)
		slaxWriteNewline(swp, NEWL_OUTDENT);

	} else {
	    slaxWriteJsonValueTyped(swp, docp, nodep, trailing_newline, NULL);
	}

    } else if (streq(type_name, "array")) {
	int oneliner = slaxWriteJsonArrayOneliner(nodep);

	if (oneliner) {
	    xmlNodePtr childp;

	    slaxWrite(swp, " [");
	    for (childp = xmlNodeGetChildren(nodep); childp; childp = xmlNodeGetNext(childp)) {
		slaxWriteJsonValue(swp, docp, childp, FALSE);
	    }
	    slaxWrite(swp, " ],");
	    if (trailing_newline)
		slaxWriteNewline(swp, 0);
	} else {
	    slaxWrite(swp, " [");
	    slaxWriteNewline(swp, NEWL_INDENT);
	    slaxWriteChildren(swp, docp, nodep, FALSE, FALSE, TRUE);
	    slaxWrite(swp, "],");
	    if (trailing_newline)
		slaxWriteNewline(swp, NEWL_OUTDENT);
	}

    } else {
	slaxWriteJsonValueTyped(swp, docp, nodep, trailing_newline, type_name);
    }
}

/*
 * Check if we need to write a newline; if so, do it.  Returns if we did,
 * though I can't see anyone caring at this point.
 */
static int
slaxWriteAttribCheckNewline (slax_writer_t *swp, const char *pref,
			     const xmlChar *rname, const char *content)
{
    int line_width = swp->sw_width;
    if (line_width == 0)
	return FALSE;

    const char *name = (const char *) rname;
    int base_length = swp->sw_indent * slaxIndent;
    int starting_length = swp->sw_cur + base_length;
    int my_length = 0;

    my_length += name ? strlen(name) : 0;
    my_length += pref ? strlen(pref) + 1 : 0; /* 1 for colon */
    my_length += slaxSpacesAroundAttributeEquals[0] ? 2 : 0; /* two spaces */
    my_length += (content ? strlen(content) + 3 : 0) + 1;    /* quotes */

    if (starting_length + my_length < line_width)
	return FALSE;

    slaxWriteNewline(swp, 0);
    slaxWrite(swp, "%*s", slaxIndent * SLAX_CONTINUATION, "");

    return TRUE;
}

static void
slaxWriteAttributes (slax_writer_t *swp, xmlNodePtr nodep, int *must_bracesp)
{
    const char *pref = NULL;
    xmlAttrPtr attrp;

    for (attrp = xmlNodeGetProperties(nodep); attrp; attrp = xmlAttrGetNext(attrp)) {
	static char ext_attr[] = ATT_EXTENSION_ELEMENT_PREFIXES;

	if (slaxWriteIsXmlns(attrp)) /* Skip namespaces */ {
	    *must_bracesp = TRUE;
	    continue;
	}

	if (slaxIsXslAttr(attrp)
	    && streq((const char *) xmlAttrGetName(attrp), ext_attr))
	    continue;

	if (xmlAttrGetChildren(attrp) && xmlNodeGetContentRaw(xmlAttrGetChildren(attrp))) {
	    char *content = (char *) xmlNodeGetContentRaw(xmlAttrGetChildren(attrp));

	    /*
	     * The attribute might be an attribute value template,
	     * which xslt uses as a simple concatenation and xpath
	     * interpretation mechanism.  We need to recode it
	     * according to SLAX syntax.
	     */
	    content = slaxDoMakeAttribValueTemplate(swp, nodep, content, TRUE);

	    xmlNsPtr attrns = xmlAttrGetNs(attrp);
	    pref = (attrns && xmlNsGetPrefix(attrns))
		? (const char *) xmlNsGetPrefix(attrns) : NULL;

	    slaxWriteAttribCheckNewline(swp, pref, xmlAttrGetName(attrp), content);

	    slaxWrite(swp, " %s%s%s%s=%s", pref ?: "", pref ? ":" : "",
		      xmlAttrGetName(attrp), slaxSpacesAroundAttributeEquals,
		      slaxSpacesAroundAttributeEquals);
	    slaxWrite(swp, "%s", content ?: UNKNOWN_EXPR);
	    xmlFreeAndEasy(content);
	}
    }
}


static void
slaxWriteElementFull (slax_writer_t *swp, xmlDocPtr docp, xmlNodePtr nodep,
		      int trailing_newline, int must_braces)
{
    const char *pref = NULL;

    xmlNsPtr nodens = xmlNodeGetNs(nodep);
    if (nodens && xmlNsGetPrefix(nodens))
	pref = (const char *) xmlNsGetPrefix(nodens);

    if (pref == NULL) {
	char *json = NULL, *type_name = NULL, *elt_name = NULL;
	xmlAttrPtr attrp;
	for (attrp = xmlNodeGetProperties(nodep); attrp; attrp = xmlAttrGetNext(attrp)) {
	    if (xmlAttrGetChildren(attrp) && xmlNodeGetContentRaw(xmlAttrGetChildren(attrp))) {
		char *content = (char *) xmlNodeGetContentRaw(xmlAttrGetChildren(attrp));

		if (streq((const char *) xmlAttrGetName(attrp), ATT_JSON)) {
		    json = content;
		} else if (streq((const char *) xmlAttrGetName(attrp), ATT_TYPE)) {
		    type_name = content;
		} else if (streq((const char *) xmlAttrGetName(attrp), ATT_NAME)) {
		    elt_name = content;
		} else {
		    break;
		}
	    }
	}

	if (attrp == NULL && json) {
	    /*
	     * To be a considered a "json" node, it needs a json
	     * attribute and an optional type attribute, and not other
	     * attributes.
	     */
	    slaxWriteJsonElement(swp, docp, nodep, trailing_newline,
				 elt_name, type_name);
	    return;
	}
    }

    slaxWrite(swp, "<%s%s%s", pref ?: "", pref ? ":" : "", xmlNodeGetName(nodep));

    if (xmlNodeGetProperties(nodep))
	slaxWriteAttributes(swp, nodep, &must_braces);

    slaxWrite(swp, ">");

    if (xmlNodeGetNsDef(nodep))
	must_braces = TRUE;

    if (must_braces) {
	slaxWrite(swp, " ");

    } else {
	if (xmlNodeGetChildren(nodep) == NULL) {
	    if (trailing_newline) {
		slaxWrite(swp, ";");
		slaxWriteNewline(swp, 0);
	    }
	    return;
	}
	
	slaxWrite(swp, " ");

	if (!slaxNeedsBraces(nodep)) {
	    slaxWriteContent(swp, docp, nodep);
	    if (trailing_newline) {
		slaxWrite(swp, ";");
		slaxWriteNewline(swp, 0);
	    }
	    return;
	}
    }

    slaxWrite(swp, "{");
    slaxWriteNewline(swp, NEWL_INDENT);

    int hit = slaxWriteAllNs2(swp, docp, nodep);

    slaxWriteChildren(swp, docp, nodep, FALSE, hit, TRUE);

    slaxWrite(swp, "}");
    if (trailing_newline)
	slaxWriteNewline(swp, NEWL_OUTDENT);
}

static void
slaxWriteElement (slax_writer_t *swp, xmlDocPtr docp, xmlNodePtr nodep)
{
    slaxWriteElementFull(swp, docp, nodep, TRUE, FALSE);
}

static void
slaxWriteElementSimple (slax_writer_t *swp, xmlDocPtr docp UNUSED,
			xmlNodePtr nodep)
{
    slaxWrite(swp, "%s;", xmlNodeGetName(nodep));
    slaxWriteNewline(swp, 0);
}

static void
slaxWriteImport (slax_writer_t *swp, xmlDocPtr docp UNUSED, xmlNodePtr nodep)
{
    char *href = slaxGetAttrib(nodep, ATT_HREF);

    slaxWrite(swp, "%s \"%s\";", xmlNodeGetName(nodep), href ? href : "????");
    slaxWriteNewline(swp, 0);

    xmlFreeAndEasy(href);
}

static int
slaxWriteTemplateNeedsNewline (slax_writer_t *swp, const char *rname,
			       const char *sel)
{
    int line_width = swp->sw_width;
    if (line_width == 0)
	return FALSE;

    int starting_length = swp->sw_cur + swp->sw_indent * slaxIndent;

    int my_length = (rname ? strlen(rname) : 0)
	+ (sel ? strlen(sel) + 3 : 0) + 1;

    return (starting_length + my_length + SLAX_FUZZ >= line_width);
}

/*
 * Forward declarations; full definitions (and the "why") are with
 * slaxWriteVariable(), the primary user of this var/param-RTF-wrap
 * unrolling logic.
 */
static int
slaxVarWasAssign (slax_writer_t *swp, xmlNodePtr nodep, char *name, char *sel);
static char *
slaxVarIsAssign (slax_writer_t *swp, xmlNodePtr nodep, char *name);
static const char *
slaxVarAssignOperator (slax_writer_t *swp);

static void
slaxWriteNamedTemplateParams (slax_writer_t *swp, xmlDocPtr docp,
			      xmlNodePtr nodep, int all, int complex)
{
    int first = TRUE;
    xmlNodePtr childp;

    for (childp = xmlNodeGetChildren(nodep); childp; childp = xmlNodeGetNext(childp)) {
	char *name, *rname;
	char *sel;

	if (xmlNodeGetType(childp) != XML_ELEMENT_NODE
	    || !slaxIsXsl(childp)
	    || !streq((const char *) xmlNodeGetName(childp), ELT_PARAM))
	    continue;

	name = slaxGetAttrib(childp, ATT_NAME);
	sel = slaxGetAttrib(childp, ATT_SELECT);

	/*
	 * Skip the wrapper half of a param RTF-avoidance pair; it's
	 * reconstructed (using ":=") when we reach the sibling that
	 * holds the real content.  See slaxVarWasAssign().
	 */
	if (slaxVarWasAssign(swp, childp, name, sel)) {
	    xmlFreeAndEasy(name);
	    xmlFreeAndEasy(sel);
	    continue;
	}

	if (sel || xmlNodeGetChildren(childp) == NULL) {
	    if (complex && !all) {
		xmlFreeAndEasy(name);
		xmlFreeAndEasy(sel);
		continue;
	    }

	    rname = (name && *name == '$') ? name + 1 : name;

	    if (all) {
		slaxWrite(swp, "param $%s%s", 
			  rname, sel ? " = " : "");
		if (sel)
		    slaxWriteExpression(swp, childp, sel, ";", 0);
		else {
		    slaxWrite(swp, ";");
		    slaxWriteNewline(swp, 0);
		}

	    } else {
		if (slaxWriteTemplateNeedsNewline(swp, rname, sel)) {
		    if (!first)
			slaxWrite(swp, ",");

		    first = TRUE; /* Flat out lie, but avoids comma below */
		    slaxWriteNewline(swp, 0);
		    slaxWrite(swp, "%*s", slaxIndent * SLAX_CONTINUATION, "");
		}

		slaxWrite(swp, "%s$%s%s", first ? "" : ", ",
			  rname, sel ? " = " : "");
		first = FALSE;
		if (sel) {
		    slaxWriteExpression(swp, childp, sel, NULL, 0);
		}
	    }

	} else {
	    if (!complex) {
		xmlFreeAndEasy(name);
		xmlFreeAndEasy(sel);
		continue;
	    }

	    rname = (name && *name == '$') ? name + 1 : name;

	    if (slaxV11(swp) && name
		&& strncmp(name, slaxTernaryPrefix + 1,
			   sizeof(slaxTernaryPrefix) - 2) == 0) {
		xmlFreeAndEasy(name);
		xmlFreeAndEasy(sel);
		continue;
	    }

	    char *aname = slaxVarIsAssign(swp, childp, name);
	    const char *operator;

	    if (aname) {
		operator = slaxVarAssignOperator(swp);
	    } else {
		operator = "=";
		aname = rname;
	    }

	    slaxWrite(swp, "param $%s %s {", aname, operator);
	    slaxWriteNewline(swp, NEWL_INDENT);

	    slaxWriteAllNs(swp, docp, childp);
	    slaxWriteChildren(swp, docp, childp, FALSE, FALSE, TRUE);

	    slaxWrite(swp, "}");
	    slaxWriteNewline(swp, NEWL_OUTDENT);

	    if (aname != rname)
		xmlFreeAndEasy(aname);
	}

	xmlFreeAndEasy(name);
	xmlFreeAndEasy(sel);
    }
}

/**
 * slaxNeedsBlankline:
 *
 *    determine if we should emit a blank line before this xsl element
 *
 * @param nodep the node
 * @return TRUE if the element should be preceeded by a blank line
 */
static int
slaxNeedsBlankline (xmlNodePtr nodep)
{
    if (xmlNodeGetPrev(nodep) == NULL)
	return TRUE;

    /* Allow whitespace-only text nodes */
    for (nodep = xmlNodeGetPrev(nodep); nodep && xmlNodeGetType(nodep) == XML_TEXT_NODE;
	 nodep = xmlNodeGetPrev(nodep))
	if (!slaxIsWhiteString(xmlNodeGetContentRaw(nodep)))
	    return TRUE;

    /*
     * This is the real test: is the preceeding node a comment?
     * If so, we assume that it's related to the element (a header
     * comment for element) and want to emit it immediately
     * preceeding the element, with no interloping blank line.
     * If not, we assume it's unrelated to the element and want
     * to emit a blank line.
     */
    if (nodep && xmlNodeGetType(nodep) != XML_COMMENT_NODE)
	return TRUE;

    return FALSE;
}

static xmlNodePtr
slaxWriteIsMainElt (xmlNodePtr nodep)
{
    xmlNodePtr res = NULL;

    for ( ; nodep; nodep = xmlNodeGetNext(nodep)) {
	if (slaxNodeIsXsl(nodep, NULL))
	    return NULL;

	if (xmlNodeGetType(nodep) == XML_ELEMENT_NODE) {
	    if (res)
		return NULL;
	    res = nodep;
	} else if (xmlNodeGetType(nodep) == XML_TEXT_NODE
		   && slaxStringIsWhitespace((const char *) xmlNodeGetContentRaw(nodep))) {
	    continue;
	} else
	    return NULL;
    }

    return res;
}

/**
 * slaxWriteTemplate:
 *
 * Emit a template (named or match) by descending thru the given node's
 * hierarchy.
 */
static void
slaxWriteTemplate (slax_writer_t *swp, xmlDocPtr docp, xmlNodePtr nodep)
{
    char *name = slaxGetAttrib(nodep, ATT_NAME);
    char *match = slaxGetAttrib(nodep, ATT_MATCH);
    char *priority = slaxGetAttrib(nodep, ATT_PRIORITY);
    char *mode = slaxGetAttrib(nodep, ATT_MODE);
    int hit = 0;

    if (slaxNeedsBlankline(nodep))
	slaxWriteBlankline(swp);

    if (name) {
	slaxWrite(swp, "template %s%s%s (", name, match ? " match " : "",
		  match ?: "");
	slaxWriteNamedTemplateParams(swp, docp, nodep, FALSE, FALSE);
	slaxWrite(swp, ")");

    } else if (match) {
	if (slaxV12(swp) && streq(match, "/")) {
	    xmlNodePtr childp = xmlNodeGetChildren(nodep);

	    slaxWrite(swp, "main");

	    if (childp && priority == NULL && mode == NULL
		&& xmlNodeGetNsDef(nodep) == NULL) {
		childp = slaxWriteIsMainElt(childp);
		if (childp) {
		    /* We have the case where 'main' can take an element */
		    slaxWrite(swp, " ");
		    slaxWriteElementFull(swp, docp, childp, TRUE, TRUE);
		    goto done;
		}
	    }

	} else {
	    slaxWrite(swp, "match ");
	    slaxWriteExpression(swp, nodep, match, NULL, 0);
	}

    } else {
	/* XXX error */
    }

    if (xmlNodeGetChildren(nodep) || priority || mode || xmlNodeGetNsDef(nodep)) {
	slaxWrite(swp, " {");
	slaxWriteNewline(swp, NEWL_INDENT);

	if (mode) {
	    slaxWrite(swp, "mode \"%s\";", mode);
	    slaxWriteNewline(swp, 0);
	    hit += 1;
	}

	if (priority) {
	    slaxWrite(swp, "priority %s;", priority);
	    slaxWriteNewline(swp, 0);
	    hit += 1;
	}

	/*
	 * If we emitted a mode or priority statement and we need
	 * to emit some content, emit a blank line first.
	 */
	if (hit && xmlNodeGetChildren(nodep))
	    slaxWriteBlankline(swp);

	slaxWriteNamedTemplateParams(swp, docp, nodep, name == NULL, TRUE);

	slaxWriteAllNs(swp, docp, nodep);
	slaxWriteChildren(swp, docp, nodep, FALSE, FALSE, TRUE);

	slaxWrite(swp, "}");
	slaxWriteNewline(swp, NEWL_OUTDENT);

    } else {
	slaxWrite(swp, " { }");
	slaxWriteNewline(swp, 0);
    }

 done:
    xmlFreeAndEasy(mode);
    xmlFreeAndEasy(priority);
    xmlFreeAndEasy(match);
    xmlFreeAndEasy(name);
}

static void
slaxWriteFunctionResult (slax_writer_t *swp, xmlNodePtr nodep, char *sel)
{
    slaxWrite(swp, "result ");
    slaxWriteExpression(swp, nodep, sel, ";", 0);
}

static int
slaxWriteFunctionResultNeedsBraces (slax_writer_t *swp UNUSED, xmlNodePtr nodep)
{
    xmlNsPtr cur;

    for (cur = xmlNodeGetNsDef(nodep); cur; cur = xmlNsGetNext(cur)) {
	if (xmlNsGetHref(cur) && streq((const char *) xmlNsGetHref(cur), XSL_URI))
	    continue;
	if (slaxIsReserved((const char *) xmlNsGetPrefix(cur)))
	    continue;
	return TRUE;
    }

    return FALSE;
}

static void
slaxWriteFunctionElement (slax_writer_t *swp, xmlDocPtr docp, xmlNodePtr nodep)
{
    const char *name = (const char *) xmlNodeGetName(nodep);
    char *sel = NULL, *fn;

    if (streq(name, "function")) {
	fn = slaxGetAttrib(nodep, ATT_NAME);

	if (fn == NULL) {
	    slaxLog("slax: function without a name");
	    return;
	}

	if (slaxNeedsBlankline(nodep))
	    slaxWriteBlankline(swp);

	slaxWrite(swp, "function %s (", fn);
	slaxWriteNamedTemplateParams(swp, docp, nodep, FALSE, FALSE);
	slaxWrite(swp, ") {");
	slaxWriteNewline(swp, NEWL_INDENT);

	slaxWriteNamedTemplateParams(swp, docp, nodep, FALSE, TRUE);

	xmlFree(fn);

    } else if (streq(name, "result")) {
	sel = slaxGetAttrib(nodep, ATT_SELECT);

	/*
	 * If we have a select attribute, then this attribute is the
	 * expresion on the "result" statement.
	 */
	if (sel && !slaxWriteFunctionResultNeedsBraces(swp, nodep)) {
	    slaxWriteFunctionResult(swp, nodep, sel);
	    xmlFree(sel);
	    return;
	}

	/*
	 * Otherwise we need to put the contents of this <xx:result> element
	 * into a "result" statement.
	 */
	slaxWrite(swp, "result {");
	slaxWriteNewline(swp, NEWL_INDENT);

    } else {
	slaxLog("slax: unknown element: %s", name);
	return;
    }

    slaxWriteAllNs(swp, docp, nodep);

    if (sel) {
	slaxWriteFunctionResult(swp, nodep, sel);
	xmlFree(sel);

    } else {
	slaxWriteChildren(swp, docp, nodep, FALSE, FALSE, TRUE);
    }

    slaxWrite(swp, "}");
    slaxWriteNewline(swp, NEWL_OUTDENT);
}

static void
slaxWriteValueOf (slax_writer_t *swp, xmlDocPtr docp UNUSED, xmlNodePtr nodep)
{
    char *sel = slaxGetAttrib(nodep, ATT_SELECT);
    int disable_escaping = slaxIsDisableOutputEscaping(nodep);

    slaxWrite(swp, disable_escaping ? "uexpr " : "expr ");
    slaxWriteExpression(swp, nodep, sel, ";", 0);

    xmlFreeAndEasy(sel);
}

/**
 * slaxIsSimpleElement:
 *   determine if node contains just a single simple element, allowing
 *   us to avoid using braces for the value
 *
 * @param node node to test
 * @return TRUE if the node contains a single simple element
 */
static int
slaxIsSimpleElement (xmlNodePtr nodep)
{
    int hit = 0;

    if (slaxJsonIsTaggedNode(nodep))
	return FALSE;

    for ( ; nodep; nodep = xmlNodeGetNext(nodep)) {
	if (xmlNodeGetType(nodep) == XML_ELEMENT_NODE) {
	    xmlNsPtr ns = xmlNodeGetNs(nodep);
	    if (ns && xmlNsGetHref(ns)) {
		/* Two special namespaces mean this is not simple */
		if (slaxIsXsl(nodep))
		    return FALSE;

		if (streq((const char *) xmlNsGetHref(ns), SLAX_URI))
		    return FALSE;
	    }

	    if (hit++)
		return FALSE;

	} else if (xmlNodeGetType(nodep) == XML_TEXT_NODE) {
	    if (!slaxIsWhiteString(xmlNodeGetContentRaw(nodep)))
		return FALSE;

	} else {
	    return FALSE;
	}
    }

    if (hit == 1)
	return TRUE;

    return FALSE;
}

static xmlNodePtr
slaxWriterFindNext (xmlNodePtr start, const char *name,
		    const char *uri, int first)
{
    xmlNodePtr cur;

    for (cur = start; cur; cur = xmlNodeGetNext(cur)) {
	if (xmlNodeGetType(cur) != XML_ELEMENT_NODE)
	    continue;

	xmlNsPtr curns = xmlNodeGetNs(cur);
	if (curns && streq((const char *) xmlNodeGetName(cur), name)
		    && streq((const char *) xmlNsGetHref(curns), uri))
	    return cur;

	if (first)
	    return NULL;
    }

    return NULL;
}

/*
 * We are looking at a for loop, which turns:
 *
 *         for $i (item) {
 *
 * into:
 *
 *      <xsl:variable name="slax-dot-3" select="."/>
 *      <xsl:for-each select="item">
 *        <xsl:variable name="i" select="."/>
 *        <xsl:for-each select="$slax-dot-3">
 *
 * We need to ensure this is really what we're looking at, and encode it
 * as proper SLAX.  If it isn't a valid "for" loop, then we return TRUE
 * to clue the caller in.
 */
static int
slaxWriteForLoop (slax_writer_t *swp, xmlDocPtr docp, xmlNodePtr outer_var,
		  const char *vname, const char *vselect)
{
    xmlNodePtr outer_for;
    xmlNodePtr inner_for;
    xmlNodePtr inner_var;
    xmlNodePtr cur;
    char *cp, *expr;

    /* Must be 'select="."' */
    if (vselect[0] != '.' || vselect[1] != '\0')
	return TRUE;

    outer_for = slaxWriterFindNext(xmlNodeGetNext(outer_var),
				   ELT_FOR_EACH, XSL_URI, TRUE);
    if (outer_for == NULL)
	return TRUE;

    inner_var = slaxWriterFindNext(xmlNodeGetChildren(outer_for),
				   ELT_VARIABLE, XSL_URI, FALSE);
    if (inner_var == NULL)
	return TRUE;

    inner_for = slaxWriterFindNext(xmlNodeGetNext(inner_var),
				   ELT_FOR_EACH, XSL_URI, TRUE);
    if (inner_for == NULL)
	return TRUE;

    /* Some final checks */
    /* Check: nothing else in for loop */
    for (cur = xmlNodeGetNext(inner_for); cur; cur = xmlNodeGetNext(cur)) {
	if (xmlNodeGetType(cur) == XML_ELEMENT_NODE)
	    return TRUE;
    }

    /* Check: First inner variable select must be "." */
    cp = slaxGetAttrib(inner_var, ATT_SELECT);
    if (cp[0] != '.' || cp[1] != '\0') {
	xmlFree(cp);
	return TRUE;
    }
    xmlFree(cp);

    /* Check: The variable names must match */
    cp = slaxGetAttrib(inner_for, ATT_SELECT);
    if (cp[0] != '$' || !streq(cp + 1, vname)) {
	xmlFree(cp);
	return TRUE;
    }
    xmlFree(cp);

    /* We have all the pieces; now we start writing */
    cp = slaxGetAttrib(inner_var, ATT_NAME);
    expr = slaxGetAttrib(outer_for, ATT_SELECT);

    slaxWriteBlankline(swp);
    swp->sw_flags |= SWF_DOTDOTDOT;
    if (!slaxWantParens(swp)) {
	slaxWrite(swp, "for $%s in ", cp);
	slaxWriteExpression(swp, outer_for, expr, " {", NEWL_INDENT);
    } else {
	slaxWrite(swp, "for $%s (", cp);
	slaxWriteExpression(swp, outer_for, expr, ") {", NEWL_INDENT);
    }
    swp->sw_flags &= ~SWF_DOTDOTDOT;

    xmlFree(cp);
    xmlFree(expr);

    /* Now we need to check for any "sort" statements */
    for (cur = xmlNodeGetChildren(outer_for); cur; cur = xmlNodeGetNext(cur)) {
	if (cur == inner_var)
	    break;

	if (xmlNodeGetType(cur) != XML_ELEMENT_NODE)
	    continue;

	if (xmlNodeGetNs(cur) && streq((const char *) xmlNodeGetName(cur), ELT_SORT)
		&& slaxIsXsl(cur))
	    slaxWriteSort(swp, docp, cur);
    }

    slaxWriteChildren(swp, docp, inner_for, FALSE, FALSE, TRUE);

    slaxWrite(swp, "}");
    slaxWriteNewline(swp, NEWL_OUTDENT);

    /*
     * Turn on the SWF_FORLOOP flag but only _after_ we've written
     * our children.  This tell slaxWriteForEach that we've already
     * done his job.
     */
    swp->sw_flags |= SWF_FORLOOP;

    return FALSE;
}

/*
 * Extract the name of the real variable from a call to slax:node-set()
 * during the deconstruction of the assignment operator (":=").  The
 * caller must free the string.
 */
static char *
slaxVarAssignName (const char *name)
{
    const char *cp, *start, *endp;
    char *vname;

    cp = slaxVarNsCallMatch(name);
    if (cp == NULL)
	return NULL;

    if (*cp++ != '$')
	return NULL;

    start = cp;		/* Save variable name starting point */
    for ( ; *cp; cp++) {
	if (*cp == ')') {

	    /* Detect the temporary name part added in slaxAvoidRtf() */
	    /* XXX handle if -temp- is part of the user name; use "slax-" */
	    endp = strstr(start, "-temp-");
	    if (endp == NULL)
		return NULL;

	    vname = xmlMalloc(endp - start + 1);
	    if (vname == NULL) /* Cannot happen, but feels good anyway */
		return FALSE;

	    memcpy(vname, start, endp - start);
	    vname[endp - start ] = '\0'; 

	    return vname;
	}

	if (!slaxIsVarChar(*cp))
	    return FALSE;
    }

    return NULL;
}


/*
 * Was this variable the second part of the expansion of an assignment
 * operator?  In order to avoid RTFs, we turn "var $x := <this>;" into
 * a temporary variable that holds the RTF and then make the real
 * variable with a call to slax:node-set().  To undo this, we need to
 * notice the temp variable and unroll the logic.
 */
static int
slaxVarWasAssign (slax_writer_t *swp UNUSED, xmlNodePtr nodep,
		  char *name UNUSED, char *sel)
{
    char *cp, *vname;
    xmlNodePtr cur;

    vname = slaxVarAssignName(sel);
    if (vname == NULL)
	return FALSE;

    /* Find the previous variable and look at the variable name */
    for (cur = xmlNodeGetPrev(nodep); cur; cur = xmlNodeGetPrev(cur)) {
	if (xmlNodeGetType(cur) == XML_ELEMENT_NODE) {
	    /*
	     * XXX this can't be right; 'nodep' should be 'cur', but
	     * making that change breaks 'make test'.  Likely the
	     * entire loop should be removed and only nodep should be
	     * tested.
	     */
	    cp = slaxGetAttrib(nodep, ATT_NAME);
	    if (cp && streq(cp, vname)) {
		xmlFree(cp);
		xmlFree(vname);
		return TRUE;
	    }

	    xmlFreeAndEasy(cp);
	    xmlFree(vname);
	    return FALSE;	/* Otherwise, it's not our's */
	}
    }

    xmlFree(vname);
    return FALSE;
}

/*
 * Determine if this is the second part of the assignment expansion.
 * See slaxVarWasAssign() for details.
 */
static char *
slaxVarIsAssign (slax_writer_t *swp UNUSED, xmlNodePtr nodep, char *name UNUSED)
{
    char *cp, *vname;
    xmlNodePtr cur;

    /* Find the next variable and look at the select attribute */
    for (cur = xmlNodeGetNext(nodep); cur; cur = xmlNodeGetNext(cur)) {
	if (xmlNodeGetType(cur) == XML_ELEMENT_NODE) {
	    cp = slaxGetAttrib(cur, ATT_SELECT);
	    vname = slaxVarAssignName(cp);
	    xmlFree(cp);

	    if (vname)
		return vname;

	    return NULL;	/* Otherwise, it's not our's */
	}
    }

    return NULL;
}

/*
 * Choose the operator to re-emit for the first half of a collapsed
 * ":=" wrap pair (see slaxVarIsAssign()).  A wrap pair found in
 * arbitrary (hand-written, or older-compiled) XSLT input doesn't by
 * itself say whether the author meant "=" or ":="; by default we
 * decompile it back to the simpler "=".  Passing "--rtfs" with
 * "--xslt-to-slax" (as SWDF_RTFS) asks for the unambiguous ":="
 * instead.
 */
static const char *
slaxVarAssignOperator (slax_writer_t *swp)
{
    return (swp->sw_flags & SWDF_RTFS) ? ":=" : "=";
}

/*
 * Extract the raw "$name" referenced inside a call to node-set(), with
 * no splitting at "-temp-".  Used to recognize a with-param's hoisted
 * RTF-avoidance variable by its exact, full name.  The caller must
 * free the string.
 */
static char *
slaxVarNodeSetName (const char *sel)
{
    const char *cp, *start;
    char *vname;

    cp = slaxVarNsCallMatch(sel);
    if (cp == NULL)
	return NULL;

    if (*cp++ != '$')
	return NULL;

    start = cp;
    for ( ; *cp; cp++) {
	if (*cp == ')') {
	    vname = xmlMalloc(cp - start + 1);
	    if (vname == NULL) /* Cannot happen, but feels good anyway */
		return NULL;

	    memcpy(vname, start, cp - start);
	    vname[cp - start] = '\0';

	    return vname;
	}

	if (!slaxIsVarChar(*cp))
	    return NULL;
    }

    return NULL;
}

/*
 * Is "nodep" a variable that was hoisted out of a with-param's content
 * by slaxAvoidRtf(), to be re-inlined as "with $x := { ... }" when we
 * reach the call-template/apply-templates that references it?  A
 * with-param's value can't be referenced by a sibling with-param (see
 * slaxAvoidRtf() in slaxloader.c), so unlike the var/param wrap pair,
 * this hoisted variable sits before the call, not before a with-param.
 */
static int
slaxVarIsWithParamHoist (xmlNodePtr nodep, const char *name)
{
    xmlNodePtr cur, wp;
    char *sel, *vname;
    int rc = FALSE;

    for (cur = xmlNodeGetNext(nodep); cur; cur = xmlNodeGetNext(cur)) {
	if (xmlNodeGetType(cur) != XML_ELEMENT_NODE)
	    continue;

	/* Other hoisted with-param variables for this same call may sit here */
	if (streq((const char *) xmlNodeGetName(cur), ELT_VARIABLE))
	    continue;

	if (!streq((const char *) xmlNodeGetName(cur), ELT_CALL_TEMPLATE)
		&& !streq((const char *) xmlNodeGetName(cur), ELT_APPLY_TEMPLATES))
	    break;

	for (wp = xmlNodeGetChildren(cur); wp && !rc; wp = xmlNodeGetNext(wp)) {
	    if (xmlNodeGetType(wp) != XML_ELEMENT_NODE)
		continue;
	    if (!streq((const char *) xmlNodeGetName(wp), ELT_WITH_PARAM))
		continue;

	    sel = slaxGetAttrib(wp, ATT_SELECT);
	    vname = slaxVarNodeSetName(sel);
	    xmlFreeAndEasy(sel);

	    if (vname && streq(vname, name))
		rc = TRUE;
	    xmlFreeAndEasy(vname);
	}

	break;
    }

    return rc;
}

/*
 * Does with-param "name"'s "sel" reference a variable hoisted out of
 * its OWN content by slaxAvoidRtf() (see slaxVarIsWithParamHoist())?
 * This is distinct from a select that instead came from
 * slaxHandleEltArg()'s unrelated, pre-existing elt-arg mechanism
 * (named "slax-temp-arg-N", not "name-temp-N") -- both shapes look
 * alike (a bare node-set() select), but recompiling the elt-arg form
 * takes the parens-style call-argument grammar path, so the two must
 * stay distinguished here to keep decompiled output round-trip
 * stable: a with-param's own hoist always redecompiles back to
 * braces-style "with $name = { ... }" (see slaxWriteCallTemplate()
 * and slaxWriteApplyTemplates()), never collapsed into the call's
 * parens list, so recompiling it takes the same with-param grammar
 * path that produced it in the first place.
 */
static int
slaxVarIsWithParamHoistSel (const char *name, const char *sel)
{
    char *vname;
    int rc;

    if (name == NULL || sel == NULL)
	return FALSE;

    vname = slaxVarAssignName(sel);
    if (vname == NULL)
	return FALSE;

    rc = streq(vname, name);
    xmlFree(vname);

    return rc;
}

static char *
slaxVarAssignContents (const char *expr)
{
    const char *cp, *endp;
    char *res;

    cp = slaxVarNsCallMatch(expr);
    if (cp == NULL)
	return NULL;

    endp = cp + strlen(cp) - 1;
    if (*endp != ')')
	return NULL;

    res = xmlMalloc(endp - cp + 1);
    memcpy(res, cp, endp - cp);
    res[endp - cp] = '\0';

    return res;
}

/*
 * Return TRUE if the "exsl" namespace is genuinely referenced
 * somewhere under nodep in the decompiled output.  slaxAvoidRtf()
 * unconditionally declares "exsl" on the tree whenever it wraps a
 * select in "exsl:node-set(...)", but slaxWriteVariable() always
 * strips that wrap back off at print time (see slaxVarAssignContents()
 * and slaxVarWasAssign()) -- so the attribute's literal
 * "exsl:node-set(...)" text never actually makes it into the
 * decompiled output, even though the namespace node stays on the
 * tree.  We use the same slaxVarAssignContents() match the real
 * unwrap uses to recognize and skip over those attributes, so we
 * only count an "exsl:" occurrence as "used" when the real write
 * pass would print it too.
 */
static int
slaxTreeUsesExsl (xmlNodePtr nodep)
{
    xmlAttrPtr attrp;
    xmlNodePtr childp;
    char *content;
    char *contents;

    for (attrp = xmlNodeGetProperties(nodep); attrp; attrp = xmlAttrGetNext(attrp)) {
	content = (char *) xmlNodeGetContentRaw(xmlAttrGetChildren(attrp));
	if (content == NULL)
	    continue;

	contents = slaxVarAssignContents(content);
	if (contents) {
	    xmlFree(contents);
	    continue;
	}

	if (strstr(content, EXSL_PREFIX ":"))
	    return TRUE;
    }

    for (childp = xmlNodeGetChildren(nodep); childp; childp = xmlNodeGetNext(childp)) {
	if (xmlNodeGetType(childp) == XML_ELEMENT_NODE
		&& slaxTreeUsesExsl(childp))
	    return TRUE;
    }

    return FALSE;
}

static void
slaxWriteVariable (slax_writer_t *swp, xmlDocPtr docp, xmlNodePtr nodep)
{
    char *name;
    char *sel;
    char *mutable = slaxGetAttrib(nodep, ATT_MUTABLE);
    const char *tag = (xmlNodeGetName(nodep)[0] == 'v') ? "var" : "param";
    xmlNodePtr vnode = nodep;
    char *aname;
    const char *operator;

    if (mutable) {
	tag = "mvar";
	xmlFree(mutable);
    }

    name = slaxGetAttrib(nodep, ATT_NAME);
    sel = slaxGetAttrib(nodep, ATT_SELECT);

    if (name && sel && slaxV11(swp)
	&& strncmp(name, slaxForVariablePrefix + 1,
		   sizeof(slaxForVariablePrefix) - 2) == 0) {
	if (!slaxWriteForLoop(swp, docp, nodep, name, sel)) {
	    xmlFree(sel);
	    xmlFree(name);
	    return;
	}
	/* Otherwise it wasn't a "real" "for" loop, so continue */
    }

    /*
     * Skim ternary variables
     */
    if (name && sel == NULL && slaxV11(swp)
	&& strncmp(name, slaxTernaryPrefix + 1,
		   sizeof(slaxTernaryPrefix) - 2) == 0) {
	xmlFree(name);
	return;
    }

    /*
     * Skip element-as-argument variables
     */
    if (name && sel == NULL && slaxV12(swp)
	&& strncmp(name, slaxEltArgPrefix,
		   sizeof(slaxEltArgPrefix) - 1) == 0) {
	xmlFree(name);
	return;
    }

    /*
     * If this is the second part of an assignment operator (":="),
     * skip it.
     */
    if (slaxVarWasAssign(swp, nodep, name, sel)) {
	xmlFree(sel);
	xmlFree(name);
	return;
    }

    /*
     * Skip a variable hoisted out of a with-param's RTF-avoidance
     * wrap; it's reconstructed (using "with $x := { ... }") when we
     * reach the call-template/apply-templates that references it.
     * See slaxVarIsWithParamHoist().
     */
    if (name && sel == NULL && xmlNodeGetChildren(vnode)
	    && slaxVarIsWithParamHoist(nodep, name)) {
	xmlFreeAndEasy(sel);
	xmlFreeAndEasy(name);
	return;
    }

    /*
     * If this is the first part of assignment, use the name of
     * the real variable.
     */
    aname = slaxVarIsAssign(swp, nodep, name);
    if (aname) {
	operator = slaxVarAssignOperator(swp);
    } else {
	operator = "=";
	aname = name;
    }

    if (xmlNodeGetChildren(vnode)) {
	xmlNodePtr childp = xmlNodeGetChildren(vnode);

	if (xmlNodeGetNext(childp) == NULL && xmlNodeGetType(childp) == XML_TEXT_NODE) {
	    /*
	     * If there's only one child and it's text, we can emit
	     * a simple string initializer.
	     */
	    slaxWrite(swp, "%s $%s %s \"", tag, aname, operator);
	    slaxWriteEscaped(swp, (char *) xmlNodeGetContentRaw(childp), SEF_DOUBLEQ);
	    slaxWrite(swp, "\";");
	    slaxWriteNewline(swp, 0);

	} else if (xmlNodeGetNext(childp) == NULL && !slaxWantParens(swp)
		   && slaxIsXslElement(childp, ELT_CALL_TEMPLATE)) {

	    slaxWrite(swp, "%s $%s %s ", tag, aname, operator);
	    slaxWriteCallTemplate(swp, docp, childp);


	} else if (slaxIsSimpleElement(childp)) {
	    slaxWrite(swp, "%s $%s %s ", tag, aname, operator);
	    slaxWriteChildren(swp, docp, vnode, FALSE, FALSE, TRUE);

	} else {
	    slaxWrite(swp, "%s $%s %s {", tag, aname, operator);
	    slaxWriteNewline(swp, NEWL_INDENT);

	    slaxWriteAllNs(swp, docp, vnode);
	    slaxWriteChildren(swp, docp, vnode, FALSE, FALSE, TRUE);

	    slaxWrite(swp, "}");
	    slaxWriteNewline(swp, NEWL_OUTDENT);
	}

    } else if (sel) {
	char *selval = sel;

	/*
	 * The select might be an assignment if this is a function.
	 */
	char *expr = slaxMakeExpression(swp, nodep, selval);
	char *contents = slaxVarAssignContents(expr);

	if (contents) {
	    xmlFreeAndEasy(expr);
	    expr = contents;
	    operator = slaxVarAssignOperator(swp);

	    slaxWrite(swp, "%s $%s %s ", tag, aname, operator);
	    slaxWriteValue(swp, expr); /* Might be 'contents' */
	    slaxWrite(swp, ";");
	    slaxWriteNewline(swp, 0);

	} else {
	    slaxWrite(swp, "%s $%s %s ", tag, aname, operator);
	    slaxWriteExpression(swp, nodep, selval, ";", 0);
	}

	xmlFreeAndEasy(expr);

    } else {
	slaxWrite(swp, "%s $%s;", tag, aname);
	slaxWriteNewline(swp, 0);
    }

    if (name != aname) /* Could have been allocated by slaxVarIsAssign */
	xmlFreeAndEasy(aname);

    xmlFreeAndEasy(name);
    xmlFreeAndEasy(sel);
}

static void
slaxWriteTraceStmt (slax_writer_t *swp, xmlDocPtr docp UNUSED,
		    xmlNodePtr nodep)
{
    char *sel = slaxGetAttrib(nodep, ATT_SELECT);

    if (xmlNodeGetChildren(nodep)) {
	xmlNodePtr childp = xmlNodeGetChildren(nodep);

	if (xmlNodeGetNext(childp) == NULL && xmlNodeGetType(childp) == XML_TEXT_NODE) {
	    /*
	     * If there's only one child and it's text, we can emit
	     * a simple string value.
	     */
	    slaxWrite(swp, "trace \"");
	    slaxWriteEscaped(swp, (char *) xmlNodeGetContentRaw(childp), SEF_DOUBLEQ);
	    slaxWrite(swp, "\";");
	    slaxWriteNewline(swp, 0);

	} else {
	    slaxWrite(swp, "trace {");
	    slaxWriteNewline(swp, NEWL_INDENT);

	    slaxWriteChildren(swp, docp, nodep, FALSE, FALSE, TRUE);

	    slaxWrite(swp, "}");
	    slaxWriteNewline(swp, NEWL_OUTDENT);
	}

    } else if (sel) {
	slaxWrite(swp, "trace ");
	slaxWriteExpression(swp, nodep, sel, ";", 0);

    } else {
	slaxWrite(swp, "trace { }");
	slaxWriteNewline(swp, 0);
    }

    xmlFreeAndEasy(sel);
}

static void
slaxWriteWhileStmt (slax_writer_t *swp, xmlDocPtr docp UNUSED,
		    xmlNodePtr nodep)
{
    char *expr = slaxGetAttrib(nodep, ATT_TEST);
    const char **parens = slaxParens(swp);

    slaxWrite(swp, "while %s", parens[0]);
    slaxWriteExpression(swp, nodep, expr, parens[2], NEWL_INDENT);

    xmlFreeAndEasy(expr);

    slaxWriteChildren(swp, docp, nodep, FALSE, FALSE, TRUE);

    slaxWrite(swp, "}");
    slaxWriteNewline(swp, NEWL_OUTDENT);
}

static void
slaxWriteMvarStmt (slax_writer_t *swp, xmlDocPtr docp UNUSED,
		   xmlNodePtr nodep, int append)
{
    char *name = slaxGetAttrib(nodep, ATT_NAME);
    char *sel = slaxGetAttrib(nodep, ATT_SELECT);
    const char *sn = append ? "append" : "set";
    const char *op = append ? "+=" : "=";

    if (xmlNodeGetChildren(nodep)) {
	xmlNodePtr childp = xmlNodeGetChildren(nodep);

	if (xmlNodeGetNext(childp) == NULL && xmlNodeGetType(childp) == XML_TEXT_NODE) {
	    /*
	     * If there's only one child and it's text, we can emit
	     * a simple string value.
	     */
	    slaxWrite(swp, "%s $%s %s \"", sn, name, op);
	    slaxWriteEscaped(swp, (char *) xmlNodeGetContentRaw(childp), SEF_DOUBLEQ);
	    slaxWrite(swp, "\";");
	    slaxWriteNewline(swp, 0);

	} else if (slaxIsSimpleElement(childp)) {
	    slaxWrite(swp, "%s $%s %s ", sn, name, op);
	    slaxWriteChildren(swp, docp, nodep, FALSE, FALSE, TRUE);

	} else {
	    slaxWrite(swp, "%s $%s %s {", sn, name, op);
	    slaxWriteNewline(swp, NEWL_INDENT);

	    slaxWriteChildren(swp, docp, nodep, FALSE, FALSE, TRUE);

	    slaxWrite(swp, "}");
	    slaxWriteNewline(swp, NEWL_OUTDENT);
	}

    } else if (sel) {
	slaxWrite(swp, "%s $%s %s ", sn, name, op);
	slaxWriteExpression(swp, nodep, sel, ";", 0);

    } else {
	slaxWrite(swp, "%s $%s %s { }", sn, name, op);
	slaxWriteNewline(swp, 0);
    }

    xmlFreeAndEasy(sel);
    xmlFreeAndEasy(name);
}

static void
slaxWriteMvarSetStmt (slax_writer_t *swp, xmlDocPtr docp, xmlNodePtr nodep)
{
    slaxWriteMvarStmt(swp, docp, nodep, FALSE);
}

static void
slaxWriteMvarAppendStmt (slax_writer_t *swp, xmlDocPtr docp, xmlNodePtr nodep)
{
    slaxWriteMvarStmt(swp, docp, nodep, TRUE);
}

static void
slaxWriteParam (slax_writer_t *swp, xmlDocPtr docp UNUSED, xmlNodePtr nodep)
{
    if (swp->sw_indent > 2) {
	slaxWrite(swp, "/* 'param' statement is inappropriately nested */");
	slaxWriteNewline(swp, 0);
    }

    /*
     * If indent equals 1, we are in a template. For templates,
     * slaxWriteNamedTemplateParams() will have emitted the parameter
     * list already, so we must not repeat it here.
     */
    if (swp->sw_indent != 1)
	slaxWriteVariable(swp, docp, nodep);
}

static void
slaxWriteSlaxElement (slax_writer_t *swp, xmlDocPtr docp,
		     xmlNodePtr nodep)
{
    if (streq((const char *) xmlNodeGetName(nodep), ELT_TRACE))
	slaxWriteTraceStmt(swp, docp, nodep);

    else if (streq((const char *) xmlNodeGetName(nodep), ELT_WHILE))
	slaxWriteWhileStmt(swp, docp, nodep);

    else if (streq((const char *) xmlNodeGetName(nodep), ELT_SET_VARIABLE))
	slaxWriteMvarSetStmt(swp, docp, nodep);

    else if (streq((const char *) xmlNodeGetName(nodep), ELT_APPEND_TO_VARIABLE))
	slaxWriteMvarAppendStmt(swp, docp, nodep);
    /*
     * Add new slax elements here
     */

    /* XXX : need to add append, set, etc) */

    else
	slaxWriteElement(swp, docp, nodep);
}

static int
slaxWriteIsEltArg (slax_writer_t *swp, const char *sel)
{
    return (slaxV12(swp)
	    && (strncmp(sel, slaxEltArgCall, sizeof(slaxEltArgCall) - 1) == 0
		|| strncmp(sel, slaxEltArgCallExsl,
			   sizeof(slaxEltArgCallExsl) - 1) == 0
		|| strncmp(sel, slaxEltArgCallNoRtf,
			   sizeof(slaxEltArgCallNoRtf) - 1) == 0))
	? TRUE : FALSE;
}

static int
slaxWriteEltArg (slax_writer_t *swp UNUSED, xmlDocPtr docp, xmlNodePtr curp,
		 const char *sel, int *need_bracesp)
{
    xmlNodePtr searchp, nodep;
    char *varname, *cp;
    int off, save_indent = swp->sw_indent, need_braces;
    char *name;

    if (strncmp(sel, slaxEltArgCallPref, sizeof(slaxEltArgCallPref) - 1) == 0)
	sel += sizeof(slaxEltArgCallPref) - 1;
    else if (strncmp(sel, slaxEltArgCallPrefExsl,
		      sizeof(slaxEltArgCallPrefExsl) - 1) == 0)
	sel += sizeof(slaxEltArgCallPrefExsl) - 1;
    else
	sel += sizeof(slaxEltArgCallPrefNoRtf) - 1;

    cp = strchr(sel, ')');
    if (cp == NULL)
	return FALSE;

    off = cp - sel;
    varname = alloca(off + 1);
    memcpy(varname, sel, off);
    varname[off] = '\0';

    slaxLog("EltArg: %s", varname);

    searchp = slaxHandleEltArgSafeInsert(curp);
    for (nodep = searchp; nodep; nodep = xmlNodeGetPrev(nodep)) {
	if (xmlNodeGetType(nodep) != XML_ELEMENT_NODE)
	    continue;
	if (!streq(ELT_VARIABLE, (const char *) xmlNodeGetName(nodep)))
	    continue;
	if (!slaxIsXsl(nodep))
	    continue;
	name = slaxGetAttrib(nodep, ATT_NAME);
	if (name == NULL)
	    continue;
	if (streq(varname, name)) {
	    xmlFree(name);
	    break;
	}
	xmlFree(name);
    }

    if (nodep == NULL || xmlNodeGetChildren(nodep) == NULL)
	return FALSE;

    need_braces = slaxNeedsBlock(nodep);

    if (need_braces) {
	slaxWrite(swp, "{");
	slaxWriteNewline(swp, NEWL_INDENT);
    }

    slaxWriteChildren(swp, docp, nodep, TRUE, FALSE, need_braces);

    if (need_braces)
	slaxWrite(swp, "}");

    swp->sw_indent = save_indent;
    swp->sw_indent_extra = 0;   /* Just in case it wasn't needed */

    if (need_bracesp)
	*need_bracesp = need_braces;

    return TRUE;
}

static void
slaxWriteApplyTemplates (slax_writer_t *swp, xmlDocPtr docp, xmlNodePtr nodep)
{
    char *mode = slaxGetAttrib(nodep, ATT_MODE);
    char *sel = slaxGetAttrib(nodep, ATT_SELECT);
    xmlNodePtr childp;
    int has_no_contents = (xmlNodeGetChildren(nodep) == NULL
			&& mode == NULL && xmlNodeGetNsDef(nodep) == NULL);
    const char *trailer = has_no_contents ? ";" : " {";
    int change = has_no_contents ? 0 : NEWL_INDENT;

    slaxWrite(swp, "apply-templates");
    if (sel) {
	slaxWrite(swp, " ");
	slaxWriteExpression(swp, nodep, sel, trailer, change);

	xmlFreeAndEasy(sel);

    } else if (has_no_contents) {
	slaxWrite(swp, ";");
	slaxWriteNewline(swp, 0);

    } else {
	slaxWrite(swp, " {");
	slaxWriteNewline(swp, NEWL_INDENT);
    }

    if (has_no_contents)
	return;

    if (mode) {
	slaxWrite(swp, "mode \"%s\";", mode);
	slaxWriteNewline(swp, 0);
	xmlFree(mode);
    }

    slaxWriteAllNs(swp, docp, nodep);

    for (childp = xmlNodeGetChildren(nodep); childp; childp = xmlNodeGetNext(childp)) {
	char *name;

	if (xmlNodeGetType(childp) != XML_ELEMENT_NODE)
	    continue;

	if (streq((const char *) xmlNodeGetName(childp), "with-param")) {
	    char *aname;
	    const char *operator;

	    name = slaxGetAttrib(childp, ATT_NAME);
	    sel = slaxGetAttrib(childp, ATT_SELECT);

	    if (sel && sel[0] == '$'
		    && streq(sel + 1, name)) {
		slaxWrite(swp, "with $%s;", name);
		slaxWriteNewline(swp, 0);

	    } else if (sel) {
		/*
		 * The select might be a scalar wrapped in-place by
		 * slaxAvoidRtf() (no hoisted
		 * "-temp-" variable, since there's no element content
		 * to split out); if so, unwrap it instead of printing
		 * the raw node-set() call.  See slaxVarAssignContents().
		 * Skip this when sel is an elt-arg hoist reference
		 * (slaxWriteIsEltArg()); slaxMakeExpression() tokenizes
		 * and rewrites it via slaxRewriteEltArg(), which assumes
		 * the call is embedded in a larger expression and
		 * mishandles one standing alone as the whole select.
		 */
		char *expr = !slaxWriteIsEltArg(swp, sel)
		    ? slaxMakeExpression(swp, childp, sel) : NULL;
		char *contents = expr ? slaxVarAssignContents(expr) : NULL;

		if (contents && *contents == '$' && streq(name, contents + 1)) {
		    /*
		     * The unwrapped value is just "$name" -- the
		     * by-name shorthand, but compile-time RTF-avoidance
		     * wrapped the select before we could see it as such
		     * above.  Collapse it the same way.
		     */
		    slaxWrite(swp, "with $%s;", name);
		    slaxWriteNewline(swp, 0);
		    xmlFree(contents);

		} else if (contents) {
		    slaxWrite(swp, "with $%s %s ", name,
			      slaxVarAssignOperator(swp));
		    slaxWriteValue(swp, contents);
		    slaxWrite(swp, ";");
		    slaxWriteNewline(swp, 0);
		    xmlFree(contents);

		} else {
		    slaxWrite(swp, "with $%s = ", name);

		    /*
		     * The select might reference a variable hoisted out of
		     * this with-param's content by slaxAvoidRtf(); if so,
		     * inline that content instead of printing the raw
		     * node-set() call.  See slaxVarIsWithParamHoist().  A
		     * block value needs no trailing ";" (the closing "}"
		     * already ends the statement); a bare expression does.
		     */
		    int elt_need_braces;

		    if (slaxVarNsCallMatch(sel) != NULL
			    && slaxWriteEltArg(swp, docp, childp, sel,
						&elt_need_braces)) {
			if (!elt_need_braces)
			    slaxWrite(swp, ";");
			slaxWriteNewline(swp, 0);
		    } else {
			slaxWriteExpression(swp, childp, sel, ";", 0);
		    }
		}

		xmlFreeAndEasy(expr);

	    } else if (xmlNodeGetChildren(childp)) {
		int need_braces = slaxNeedsBlock(childp);

		aname = slaxVarIsAssign(swp, childp, name);
		if (aname) {
		    operator = slaxVarAssignOperator(swp);
		} else {
		    operator = "=";
		    aname = name;
		}

		slaxWrite(swp, "with $%s %s ", aname, operator);

		if (need_braces) {
		    slaxWrite(swp, "{");
		    slaxWriteNewline(swp, NEWL_INDENT);
		    slaxWriteAllNs(swp, docp, childp);
		}

		slaxWriteChildren(swp, docp, childp, TRUE, FALSE, TRUE);

		if (need_braces) {
		    slaxWrite(swp, "}");
		    slaxWriteNewline(swp, NEWL_OUTDENT);
		}

		if (name != aname)
		    xmlFreeAndEasy(aname);
	    }

	    xmlFreeAndEasy(sel);
	    xmlFreeAndEasy(name);

	} else if (slaxIsXsl(childp)) {
	    slaxWriteXslElement(swp, docp, childp, NULL);

	} else if (xmlNodeGetNs(childp) && xmlNsGetHref(xmlNodeGetNs(childp))
		   && slaxV11(swp)
		   && streq((const char *) xmlNsGetHref(xmlNodeGetNs(childp)),
			    SLAX_URI)) {
	    slaxWriteSlaxElement(swp, docp, childp);

	} else {
	    slaxWriteElement(swp, docp, childp);
	}
    }

    slaxWrite(swp, "}");
    slaxWriteNewline(swp, NEWL_OUTDENT);
}

static void
slaxWriteCallTemplate (slax_writer_t *swp, xmlDocPtr docp, xmlNodePtr nodep)
{
    char *name = slaxGetAttrib(nodep, ATT_NAME);
    char *sel;
    char *aname;
    const char *operator;
    xmlNodePtr childp;
    int need_braces = FALSE;
    int first = TRUE;

    slaxWrite(swp, "call %s(", name ?: "?????");

    xmlFreeAndEasy(name);

    if (xmlNodeGetChildren(nodep) == NULL) {
	slaxWrite(swp, ");");
	slaxWriteNewline(swp, 0);
	return;
    }

    for (childp = xmlNodeGetChildren(nodep); childp; childp = xmlNodeGetNext(childp)) {
	if (xmlNodeGetType(childp) != XML_ELEMENT_NODE)
	    continue;

	if (xmlNodeGetChildren(childp)) {
	    need_braces = TRUE;
	    continue;
	}

	name = slaxGetAttrib(childp, ATT_NAME);
	sel = slaxGetAttrib(childp, ATT_SELECT);

	/*
	 * A with-param's own RTF-avoidance hoist (see
	 * slaxVarIsWithParamHoistSel()) is written as braces-style
	 * "with $name = { ... }" below, not inlined here, so that
	 * recompiling it takes the same with-param grammar path (and
	 * naming scheme) that produced it -- keeping the round trip
	 * stable instead of switching to slaxHandleEltArg()'s unrelated
	 * elt-arg mechanism.
	 */
	if (slaxVarIsWithParamHoistSel(name, sel)) {
	    need_braces = TRUE;
	    xmlFreeAndEasy(sel);
	    xmlFreeAndEasy(name);
	    continue;
	}

	/* Passing byname means "$a = $a", which we abbreviate as just "$a" */
	int by_name = (name && sel && *sel == '$' && streq(name, sel + 1));

	if (slaxWriteTemplateNeedsNewline(swp, name, by_name ? NULL : sel)) {
	    if (!first)
		slaxWrite(swp, ",");

	    slaxWriteNewline(swp, 0);
	    slaxWrite(swp, "%*s", slaxIndent * SLAX_CONTINUATION, "");

	} else if (!first)
	    slaxWrite(swp, ", ");
	first = FALSE;

	slaxWrite(swp, "$%s", name);
	if (!by_name) {
	    /*
	     * The select might be a scalar wrapped in-place by
	     * slaxAvoidRtf() (no hoisted "-temp-"
	     * variable, since there's no element content to split
	     * out); if so, unwrap it instead of printing the raw
	     * node-set() call.  See slaxVarAssignContents().  Skip this
	     * when sel is an elt-arg hoist reference
	     * (slaxWriteIsEltArg()); slaxMakeExpression() tokenizes and
	     * rewrites it via slaxRewriteEltArg(), which assumes the
	     * call is embedded in a larger expression and mishandles
	     * one standing alone as the whole select.
	     */
	    char *expr = (sel && !slaxWriteIsEltArg(swp, sel))
		? slaxMakeExpression(swp, nodep, sel) : NULL;
	    char *contents = expr ? slaxVarAssignContents(expr) : NULL;

	    if (contents && *contents == '$' && streq(name, contents + 1)) {
		/*
		 * The unwrapped value is just "$name" -- the "$a = $a"
		 * by-name abbreviation, but compile-time RTF-avoidance
		 * wrapped the select before the "by_name" check above
		 * could see it as such.  We've already written "$name"
		 * above, so there's nothing more to write.
		 */
		xmlFree(contents);

	    } else if (contents) {
		slaxWrite(swp, " %s ", slaxVarAssignOperator(swp));
		slaxWriteValue(swp, contents);
		xmlFree(contents);

	    } else {
		slaxWrite(swp, " = ");
		if (sel) {
		    if ((!slaxWriteIsEltArg(swp, sel)
			    && slaxVarNsCallMatch(sel) == NULL)
			|| !slaxWriteEltArg(swp, docp, childp, sel, NULL)) {

			slaxWriteExpression(swp, nodep, sel, NULL, 0);
		    }

		} else slaxWrite(swp, "''");
	    }

	    xmlFreeAndEasy(expr);
	}

	xmlFreeAndEasy(sel);
	xmlFreeAndEasy(name);
    }

    slaxWrite(swp, ")");

    if (!need_braces) {
	slaxWrite(swp, ";");
	slaxWriteNewline(swp, 0);
	return;
    }

    slaxWrite(swp, " {");
    slaxWriteNewline(swp, NEWL_INDENT);

    slaxWriteAllNs(swp, docp, nodep);

    for (childp = xmlNodeGetChildren(nodep); childp; childp = xmlNodeGetNext(childp)) {
	if (xmlNodeGetType(childp) != XML_ELEMENT_NODE)
	    continue;

	name = slaxGetAttrib(childp, ATT_NAME);
	sel = slaxGetAttrib(childp, ATT_SELECT);

	/*
	 * This with-param's own RTF-avoidance hoist (deferred here by
	 * the parens loop above); inline the hoisted content back as
	 * block value.  See slaxVarIsWithParamHoistSel().
	 */
	if (slaxVarIsWithParamHoistSel(name, sel)) {
	    int elt_need_braces;

	    slaxWrite(swp, "with $%s = ", name);
	    if (slaxWriteEltArg(swp, docp, childp, sel, &elt_need_braces)) {
		if (!elt_need_braces)
		    slaxWrite(swp, ";");
	    } else {
		slaxWriteExpression(swp, childp, sel, NULL, 0);
		slaxWrite(swp, ";");
	    }
	    slaxWriteNewline(swp, 0);

	    xmlFreeAndEasy(sel);
	    xmlFreeAndEasy(name);
	    continue;
	}

	xmlFreeAndEasy(sel);

	if (xmlNodeGetChildren(childp) == NULL) {
	    xmlFreeAndEasy(name);
	    continue;
	}

	aname = slaxVarIsAssign(swp, childp, name);
	if (aname) {
	    operator = slaxVarAssignOperator(swp);
	} else {
	    operator = "=";
	    aname = name;
	}

	slaxWrite(swp, "with $%s %s {", aname ?: "????", operator);
	slaxWriteNewline(swp, NEWL_INDENT);

	slaxWriteAllNs(swp, docp, childp);
	slaxWriteChildren(swp, docp, childp, FALSE, FALSE, TRUE);

	slaxWrite(swp, " }");
	slaxWriteNewline(swp, NEWL_OUTDENT);

	if (name != aname)
	    xmlFreeAndEasy(aname);
	xmlFreeAndEasy(name);
    }

    slaxWrite(swp, "}");
    slaxWriteNewline(swp, NEWL_OUTDENT);
}

static void
slaxWriteIf (slax_writer_t *swp, xmlDocPtr docp, xmlNodePtr nodep)
{
    char *test = slaxGetAttrib(nodep, ATT_TEST);
    const char **parens = slaxParens(swp);

    slaxWriteBlankline(swp);
    slaxWrite(swp, "if %s", parens[0]);
    slaxWriteExpression(swp, nodep, test, parens[2], NEWL_INDENT);

    xmlFreeAndEasy(test);

    slaxWriteAllNs(swp, docp, nodep);
    slaxWriteChildren(swp, docp, nodep, FALSE, FALSE, TRUE);

    slaxWrite(swp, "}");
    slaxWriteNewline(swp, NEWL_OUTDENT);
}

static void
slaxWriteForEach (slax_writer_t *swp, xmlDocPtr docp, xmlNodePtr nodep)
{
    char *sel;
    const char **parens = slaxParens(swp);

    /* If we just rendered a for-each loop as a 'for' loop, then we're done */
    if (swp->sw_flags & SWF_FORLOOP) {
	swp->sw_flags &= ~SWF_FORLOOP;
	return;
    }

    sel = slaxGetAttrib(nodep, ATT_SELECT);

    slaxWriteBlankline(swp);
    slaxWrite(swp, "for-each %s", parens[0]);
    swp->sw_flags |= SWF_DOTDOTDOT;
    slaxWriteExpression(swp, nodep, sel, parens[2], NEWL_INDENT);
    swp->sw_flags &= ~SWF_DOTDOTDOT;
    xmlFreeAndEasy(sel);

    slaxWriteAllNs(swp, docp, nodep);
    slaxWriteChildren(swp, docp, nodep, FALSE, FALSE, TRUE);

    slaxWrite(swp, "}");
    slaxWriteNewline(swp, NEWL_OUTDENT);
}

static void
slaxWriteCopyOf (slax_writer_t *swp, xmlDocPtr docp UNUSED, xmlNodePtr nodep)
{
    char *sel = slaxGetAttrib(nodep, ATT_SELECT);

    if (sel) {
	slaxWrite(swp, "copy-of ");
	slaxWriteExpression(swp, nodep, sel, ";", 0);
	xmlFree(sel);
    }
}

/*
 * Indicate whether slaxWriteAllAttributes() would write any
 * output, that is, if there are any attributes for the given
 * node that are _not_ in the skip list.
 */
static int
slaxHasOtherAttributes (xmlNodePtr nodep, const char **skip)
{
    xmlAttrPtr attrp;
    const char **cpp;

    for (attrp = xmlNodeGetProperties(nodep); attrp; attrp = xmlAttrGetNext(attrp)) {
	if (xmlAttrGetChildren(attrp)
		&& xmlNodeGetContentRaw(xmlAttrGetChildren(attrp))) {

	    /* If the attribute appears in the "skip" list, skip it */
	    for (cpp = skip; cpp && *cpp; cpp++)
		if (streq((const char *) xmlAttrGetName(attrp), *cpp))
		    break;
	    if (cpp && *cpp)
		continue;

	    return TRUE;
	}
    }

    return FALSE;
}

static void
slaxWriteAllAttributes (slax_writer_t *swp, xmlNodePtr nodep,
			const char **skip, int avt)
{
    xmlAttrPtr attrp;
    const char *pref = NULL;
    char *content;
    const char **cpp;

    for (attrp = xmlNodeGetProperties(nodep); attrp; attrp = xmlAttrGetNext(attrp)) {
	if (xmlAttrGetChildren(attrp)
		&& xmlNodeGetContentRaw(xmlAttrGetChildren(attrp))) {

	    /* If the attribute appears in the "skip" list, skip it */
	    for (cpp = skip; cpp && *cpp; cpp++)
		if (streq((const char *) xmlAttrGetName(attrp), *cpp))
		    break;
	    if (cpp && *cpp)
		continue;

	    content = (char *) xmlNodeGetContentRaw(xmlAttrGetChildren(attrp));

	    /*
	     * The attribute might be an attribute value template,
	     * which xslt uses as a simple concatenation and xpath
	     * interpretation mechanism.  We need to recode it
	     * according to SLAX syntax.
	     */
	    if (avt)
		content = slaxMakeAttribValueTemplate(swp, nodep, content);

	    pref = (xmlAttrGetNs(attrp) && xmlNsGetPrefix(xmlAttrGetNs(attrp)))
		? (const char *) xmlNsGetPrefix(xmlAttrGetNs(attrp)) : NULL;

	    slaxWrite(swp, "%s%s%s %s;", pref ?: "", pref ? ":" : "",
		      xmlAttrGetName(attrp), content ?: UNKNOWN_EXPR);
	    slaxWriteNewline(swp, 0);

	    if (avt)
		xmlFreeAndEasy(content);
	}
    }
}

#define S1A_NONE	0	/* No special processing */
#define S1A_AVT		1	/* Attribute value template */
#define S1A_XP		2	/* XPath expression */

static void
slaxWriteStatementOneAttribute (slax_writer_t *swp, xmlNodePtr nodep,
				const char *sname, const char *aname,
				int style)
{
    char *cp = slaxGetAttrib(nodep, aname);
    char *content;

    if (cp) {
	if (style == S1A_AVT)
	    content =  slaxMakeAttribValueTemplate(swp, nodep, cp);
	else if (style == S1A_XP)
	    content = slaxMakeExpression(swp, nodep, cp);
	else
	    content = cp;

	slaxWrite(swp, "%s %s;", sname, content ?: UNKNOWN_EXPR);
	slaxWriteNewline(swp, 0);

	if (content != cp)
	    xmlFreeAndEasy(content);
	xmlFree(cp);
    }
}

static void
slaxWriteSortStatement (slax_writer_t *swp, xmlDocPtr docp UNUSED,
			xmlNodePtr nodep, const char *sname,
			int optional, int avt)
{
    const char *skip[] = { ATT_LANG, ATT_SELECT, NULL };
    char *aval = slaxGetAttrib(nodep, ATT_SELECT);

    slaxWrite(swp, "%s%s%s", sname, (aval || !optional) ? " " : "",
	      aval ?: optional ? "" : UNKNOWN_EXPR);

    if (slaxHasOtherAttributes(nodep, skip)) {
	slaxWrite(swp, " {");
	slaxWriteNewline(swp, NEWL_INDENT);

	slaxWriteStatementOneAttribute(swp, nodep, "language",
				       ATT_LANG, S1A_XP);

	slaxWriteAllAttributes(swp, nodep, skip, avt);

	slaxWrite(swp, "}");
	slaxWriteNewline(swp, NEWL_OUTDENT);
    } else {
	slaxWrite(swp, ";");
	slaxWriteNewline(swp, 0);
    }

    xmlFreeAndEasy(aval);
}

static void
slaxWriteSort (slax_writer_t *swp, xmlDocPtr docp,
		       xmlNodePtr nodep)
{
    int avt = !slaxV13(swp);
    slaxWriteSortStatement(swp, docp, nodep,
				     "sort", TRUE, avt);
}

static void
slaxWriteNumber (slax_writer_t *swp, xmlDocPtr docp UNUSED,
		       xmlNodePtr nodep)
{
    const char *skip[] = { ATT_VALUE, NULL };
    const char *skip2[] = { ATT_VALUE, ATT_FROM, ATT_COUNT, ATT_LANG, NULL };
    char *aval = slaxGetAttrib(nodep, ATT_VALUE);

    slaxWrite(swp, "number%s%s", aval ? " " : "", aval ?: "");

    if (slaxHasOtherAttributes(nodep, skip)) {
	slaxWrite(swp, " {");
	slaxWriteNewline(swp, NEWL_INDENT);

	slaxWriteAllAttributes(swp, nodep, skip2, TRUE);

	slaxWriteStatementOneAttribute(swp, nodep, "language",
				       ATT_LANG, S1A_XP);
	slaxWriteStatementOneAttribute(swp, nodep, "from", ATT_FROM, S1A_XP);
	slaxWriteStatementOneAttribute(swp, nodep, "count", ATT_COUNT, S1A_XP);

	slaxWrite(swp, "}");
	slaxWriteNewline(swp, NEWL_OUTDENT);
    } else {
	slaxWrite(swp, ";");
	slaxWriteNewline(swp, 0);
    }

    xmlFreeAndEasy(aval);
}

static void
slaxWriteCopyNode (slax_writer_t *swp, xmlDocPtr docp UNUSED,
		   xmlNodePtr nodep)
{
    char *value = slaxGetAttrib(nodep, ATT_VALUE);
    char *use = slaxGetAttrib(nodep, ATT_USE_ATTRIBUTE_SETS);

    slaxWrite(swp, "copy-node%s%s", value ? " " : "", value ?: "");

    if (xmlNodeGetChildren(nodep) || use) {
	slaxWrite(swp, " {");
	slaxWriteNewline(swp, NEWL_INDENT);

	if (use) {
	    slaxWrite(swp, "use-attribute-sets %s;", use);
	    slaxWriteNewline(swp, 0);
	    xmlFree(use);
	}

	slaxWriteAllNs(swp, docp, nodep);
	slaxWriteChildren(swp, docp, nodep, FALSE, FALSE, TRUE);

	slaxWrite(swp, "}");
	slaxWriteNewline(swp, NEWL_OUTDENT);
    } else {
	slaxWrite(swp, ";");
	slaxWriteNewline(swp, 0);
    }

    xmlFreeAndEasy(value);
}

static void
slaxWriteDecimalFormat (slax_writer_t *swp, xmlDocPtr docp UNUSED,
		   xmlNodePtr nodep)
{
    const char *skip[] = { ATT_NAME, NULL };
    const char *skip2[] = { ATT_NAME, ATT_NAN, NULL };
    char *aval = slaxGetAttrib(nodep, ATT_NAME);

    slaxWrite(swp, "decimal-format %s", aval ?: UNKNOWN_EXPR);

    if (slaxHasOtherAttributes(nodep, skip)) {
	slaxWrite(swp, " {");
	slaxWriteNewline(swp, NEWL_INDENT);

	slaxWriteAllAttributes(swp, nodep, skip2, TRUE);
	slaxWriteStatementOneAttribute(swp, nodep, "nan", ATT_NAN, S1A_AVT);

	slaxWrite(swp, "}");
	slaxWriteNewline(swp, NEWL_OUTDENT);
    } else {
	slaxWrite(swp, ";");
	slaxWriteNewline(swp, 0);
    }

    xmlFreeAndEasy(aval);
}

static void
slaxWriteOutputMethod (slax_writer_t *swp, xmlDocPtr docp UNUSED,
		       xmlNodePtr nodep)
{
    const char *skip[] = { ATT_METHOD, ATT_MAKE, NULL };
    const char *skip2[] = { ATT_METHOD, ATT_CDATA_SECTION_ELEMENTS,
			    ATT_MAKE, NULL };
    char *aval = slaxGetAttrib(nodep, ATT_METHOD);

    if (slaxV13(swp)) {
	char *sval = slaxGetAttrib(nodep, ATT_MAKE);

	if (sval) {
	    if (streq(sval, "json") && streq(aval, "xml")) {
		xmlFreeAndEasy(aval);
		aval = sval;
	    } else
		xmlFreeAndEasy(sval);
	}
    }

    slaxWrite(swp, "output-method%s%s", aval ? " " : "", aval ?: "");

    if (slaxHasOtherAttributes(nodep, skip)) {
	slaxWrite(swp, " {");
	slaxWriteNewline(swp, NEWL_INDENT);

	slaxWriteAllAttributes(swp, nodep, skip2, TRUE);
	slaxWriteStatementOneAttribute(swp, nodep, "cdata-section-elements",
				       ATT_CDATA_SECTION_ELEMENTS, S1A_NONE);

	slaxWrite(swp, "}");
	slaxWriteNewline(swp, NEWL_OUTDENT);
    } else {
	slaxWrite(swp, ";");
	slaxWriteNewline(swp, 0);
    }

    slaxWriteBlankline(swp);

    xmlFreeAndEasy(aval);
}

static void
slaxWriteKey (slax_writer_t *swp, xmlDocPtr docp UNUSED,
			 xmlNodePtr nodep)
{
    char *name = slaxGetAttrib(nodep, ATT_NAME);

    if (slaxNeedsBlankline(nodep))
	slaxWriteBlankline(swp);

    slaxWrite(swp, "key %s {", name ?: "???");
    slaxWriteNewline(swp, NEWL_INDENT);

    slaxWriteStatementOneAttribute(swp, nodep, "match", ATT_MATCH, S1A_XP);
    slaxWriteStatementOneAttribute(swp, nodep, "value", ATT_USE, S1A_XP);

    slaxWrite(swp, "}");
    slaxWriteNewline(swp, NEWL_OUTDENT);

    xmlFreeAndEasy(name);
}

static void
slaxWriteAttributeStatement (slax_writer_t *swp, xmlDocPtr docp UNUSED,
			 xmlNodePtr nodep)
{
    char *name = slaxGetAttrib(nodep, ATT_NAME);
    char *expr = slaxMakeAttribValueTemplate(swp, nodep, name);

    slaxWrite(swp, "attribute %s {", expr ?: UNKNOWN_EXPR);
    slaxWriteNewline(swp, NEWL_INDENT);

    slaxWriteStatementOneAttribute(swp, nodep,
				   "ns-template", ATT_NAMESPACE, S1A_AVT);

    slaxWriteAllNs(swp, docp, nodep);
    slaxWriteChildren(swp, docp, nodep, FALSE, FALSE, TRUE);

    slaxWrite(swp, "}");
    slaxWriteNewline(swp, NEWL_OUTDENT);

    xmlFreeAndEasy(expr);
    xmlFreeAndEasy(name);
}

static void
slaxWriteAttributeSetStatement (slax_writer_t *swp, xmlDocPtr docp UNUSED,
				xmlNodePtr nodep)
{
    char *name = slaxGetAttrib(nodep, ATT_NAME);
    char *asets = slaxGetAttrib(nodep, ATT_USE_ATTRIBUTE_SETS);

    if (slaxNeedsBlankline(nodep))
	slaxWriteBlankline(swp);

    slaxWrite(swp, "attribute-set %s", name);
    if (xmlNodeGetChildren(nodep) || xmlNodeGetNsDef(nodep) || asets) {
	slaxWrite(swp, " {");
	slaxWriteNewline(swp, NEWL_INDENT);

	slaxWriteAllNs(swp, docp, nodep);
	if (asets) {
	    slaxWrite(swp, "use-attribute-sets %s;", asets);
	    slaxWriteNewline(swp, 0);
	}
	slaxWriteChildren(swp, docp, nodep, FALSE, FALSE, TRUE);

	slaxWrite(swp, "}");
	slaxWriteNewline(swp, NEWL_OUTDENT);

    } else {
	/* This should be an error */
	slaxWrite(swp, " { }");
	slaxWriteNewline(swp, 0);
    }

    xmlFreeAndEasy(asets);
    xmlFreeAndEasy(name);
}

static void
slaxWriteElementStatement (slax_writer_t *swp, xmlDocPtr docp UNUSED,
			 xmlNodePtr nodep)
{
    char *name = slaxGetAttrib(nodep, ATT_NAME);
    char *ns = slaxGetAttrib(nodep, ATT_NAMESPACE);
    char *asets = slaxGetAttrib(nodep, ATT_USE_ATTRIBUTE_SETS);
    char *expr = slaxMakeAttribValueTemplate(swp, nodep, name);

    slaxWrite(swp, "element %s", expr);
    if (xmlNodeGetChildren(nodep) || xmlNodeGetNsDef(nodep) || asets || ns) {
	slaxWrite(swp, " {");
	slaxWriteNewline(swp, NEWL_INDENT);

	if (ns) {
	    char *content =  slaxMakeAttribValueTemplate(swp, nodep, ns);

	    slaxWrite(swp, "ns-template %s;", content ?: UNKNOWN_EXPR);
	    slaxWriteNewline(swp, 0);
	    xmlFree(content);
	    xmlFree(ns);
	}

	/* Then write all other (xmlns:) namespaces */
	slaxWriteAllNs(swp, docp, nodep);

	if (asets) {
	    slaxWrite(swp, "use-attribute-sets %s;", asets);
	    slaxWriteNewline(swp, 0);
	}

	slaxWriteChildren(swp, docp, nodep, FALSE, FALSE, TRUE);

	slaxWrite(swp, "}");
	slaxWriteNewline(swp, NEWL_OUTDENT);

    } else {
	slaxWrite(swp, ";");
	slaxWriteNewline(swp, 0);
    }

    xmlFreeAndEasy(expr);
    xmlFreeAndEasy(asets);
    xmlFreeAndEasy(name);
}

static void
slaxWriteChoose (slax_writer_t *swp, xmlDocPtr docp, xmlNodePtr nodep)
{
    xmlNodePtr childp;
    int first = TRUE;
    const char **parens = slaxParens(swp);

    slaxWriteBlankline(swp);
    for (childp = xmlNodeGetChildren(nodep); childp; childp = xmlNodeGetNext(childp)) {

	if (xmlNodeGetType(childp) != XML_ELEMENT_NODE)
	    continue;

	if (streq((const char *) xmlNodeGetName(childp), ELT_WHEN)) {
	    char *test = slaxGetAttrib(childp, ATT_TEST);

	    if (!first)
		slaxWriteNewline(swp, NEWL_OUTDENT);
		
	    slaxWrite(swp, "%sif %s", first ? "" : "} else ",
		      parens[0]);
	    slaxWriteExpression(swp, nodep, test, parens[2], NEWL_INDENT);

	    xmlFreeAndEasy(test);

	    slaxWriteAllNs(swp, docp, childp);
	    slaxWriteChildren(swp, docp, childp, FALSE, FALSE, TRUE);

	} else if (streq((const char *) xmlNodeGetName(childp), ELT_OTHERWISE)) {
	    slaxWriteNewline(swp, NEWL_OUTDENT);
	    slaxWrite(swp, "} else {");
	    slaxWriteNewline(swp, NEWL_INDENT);

	    slaxWriteAllNs(swp, docp, childp);
	    slaxWriteChildren(swp, docp, childp, FALSE, FALSE, TRUE);

	} /* XXX else error */

	first = FALSE;
    }

    if (!first) {
	slaxWrite(swp, "}");
	slaxWriteNewline(swp, NEWL_OUTDENT);
    }
}

static void
slaxWritePreAndStripSpace (slax_writer_t *swp, xmlDocPtr docp UNUSED,
			    xmlNodePtr nodep)
{
    if (swp->sw_indent == 0) {
	const char *name = (const char *) xmlNodeGetName(nodep);
	char *elements = slaxGetAttrib(nodep, ATT_ELEMENTS);
    
	slaxWrite(swp, "%s %s;", name, elements);
	slaxWriteNewline(swp, 0);
	xmlFreeAndEasy(elements);
    }
}

static void
slaxWriteFallback (slax_writer_t *swp, xmlDocPtr docp UNUSED,
			    xmlNodePtr nodep)
{
    slaxWrite(swp, "fallback {");
    slaxWriteNewline(swp, NEWL_INDENT);

    slaxWriteAllNs(swp, docp, nodep);
    slaxWriteChildren(swp, docp, nodep, FALSE, FALSE, TRUE);

    slaxWrite(swp, "}");
    slaxWriteNewline(swp, NEWL_OUTDENT);
}

static void
slaxWriteComplexElement (slax_writer_t *swp, xmlDocPtr docp UNUSED,
			 xmlNodePtr nodep, const char *stmt, const char *arg,
			 int oneliner)
{
    slaxWrite(swp, "%s%s%s", stmt, arg ? " " : "", arg ?: "");

    if (xmlNodeGetChildren(nodep) == NULL) {
	slaxWrite(swp, ";");
	slaxWriteNewline(swp, 0);
	return;
    }

    if (oneliner && !slaxNeedsBraces(nodep)) {
	if (arg == NULL)
	    slaxWrite(swp, " ");
	slaxWriteContent(swp, docp, nodep);
	slaxWrite(swp, ";");
	slaxWriteNewline(swp, 0);
	return;
    }

    slaxWrite(swp, " {");
    slaxWriteNewline(swp, NEWL_INDENT);

    slaxWriteAllNs(swp, docp, nodep);
    slaxWriteChildren(swp, docp, nodep, FALSE, FALSE, TRUE);

    slaxWrite(swp, "}");
    slaxWriteNewline(swp, NEWL_OUTDENT);
}

static void
slaxWriteMessage (slax_writer_t *swp, xmlDocPtr docp UNUSED,
			    xmlNodePtr nodep)
{
    char *term = slaxGetAttrib(nodep, ATT_TERMINATE);
    const char *stmt = (term && streq(term, "yes")) ? "terminate" : "message";

    slaxWriteComplexElement(swp, docp, nodep, stmt, NULL, TRUE);

    xmlFreeAndEasy(term);
}

static void
slaxWriteProcessingInstruction (slax_writer_t *swp, xmlDocPtr docp UNUSED,
			    xmlNodePtr nodep)
{
    char *name = slaxGetAttrib(nodep, ATT_NAME);
    char *content =  slaxMakeAttribValueTemplate(swp, nodep, name);

    slaxWriteComplexElement(swp, docp, nodep,
			    "processing-instruction", content, FALSE);

    xmlFreeAndEasy(content);
    xmlFreeAndEasy(name);
}

typedef void (*slax_func_t)(slax_writer_t *, xmlDocPtr, xmlNodePtr);

typedef struct slax_func_table_s {
    const char *sft_name;	/* Element name (xsl:*) */ 
    slax_func_t sft_func;	/* Function to handle that element */
    unsigned sft_flags;		/* Flags for this statement */
} slax_func_table_t;

/* Flags for sft_flags */
#define SFTF_V11	(1<<0)	/* Statement is 1.1 and later (not 1.0) */
slax_func_table_t slax_func_table[] = {
    { "apply-imports", slaxWriteElementSimple, 0 },
    { "apply-templates", slaxWriteApplyTemplates, 0 },
    { "attribute", slaxWriteAttributeStatement, SFTF_V11 },
    { "attribute-set", slaxWriteAttributeSetStatement, SFTF_V11 },
    { "call-template", slaxWriteCallTemplate, 0 },
    { "choose", slaxWriteChoose, 0 },
    { "copy-of", slaxWriteCopyOf, 0 },
    { "copy", slaxWriteCopyNode, SFTF_V11 },
    { "comment", slaxWriteCommentStatement, 0 },
    { "decimal-format", slaxWriteDecimalFormat, SFTF_V11 },
    { "element", slaxWriteElementStatement, SFTF_V11 },
    { "fallback", slaxWriteFallback, SFTF_V11 },
    { "for-each", slaxWriteForEach, 0 },
    { "if", slaxWriteIf, 0 },
    { "import", slaxWriteImport, 0 },
    { "include", slaxWriteImport, 0 },
    { "key", slaxWriteKey, SFTF_V11 },
    { "message", slaxWriteMessage, SFTF_V11 },
    { "namespace-alias", NULL, 0 }, /* Skip them; handled in slaxWriteNsAll */
    { "number", slaxWriteNumber, SFTF_V11 },
    { "output", slaxWriteOutputMethod, SFTF_V11 },
    { "param", slaxWriteParam, 0 },
    { "preserve-space", slaxWritePreAndStripSpace, 0 },
    { "processing-instruction", slaxWriteProcessingInstruction, 0 },
    { "sort", slaxWriteSort, SFTF_V11 },
    { "strip-space", slaxWritePreAndStripSpace, 0 },
    { "template", slaxWriteTemplate, 0 },
    { "text", slaxWriteText, 0 },
    { "value-of", slaxWriteValueOf, 0 },
    { "variable", slaxWriteVariable, 0 },
    { NULL, NULL, 0 }
};

/*
 * Values for *statep;  This state variable is meant to record
 * where we are in the flow of a block; have we seen the first
 * set of variable or parameter declarations?  have we seen the
 * end of them?  It's just a style nit, but we want to emit a
 * blank line after the first set of variable and parameter
 * declarations.
 */
#define STATE_ZERO	0	/* Initial state; haven't seen anything */
#define STATE_IN_DECLS	1	/* Seen one var or param */
#define STATE_PAST_DECLS 2	/* Seen something after var/params */

static void
slaxWriteXslElement (slax_writer_t *swp, xmlDocPtr docp,
		     xmlNodePtr nodep, int *statep)
{
    const char *name = (const char *) xmlNodeGetName(nodep);
    slax_func_table_t *sftp;
    slax_func_t func = slaxWriteElement;

    if (statep) {
	if (*statep == STATE_PAST_DECLS) {
	    /* nothing */

	} else if (xmlNodeGetType(nodep) == XML_COMMENT_NODE) {
	    /* nothing */

	} else if (streq(name, "variable") || streq(name, "param")) {
	    *statep = STATE_IN_DECLS;

	} else if (*statep == STATE_IN_DECLS) {
	    if (slaxNeedsBlankline(nodep))
		slaxWriteBlankline(swp);
	    *statep = STATE_PAST_DECLS;
	}
    }

    for (sftp = slax_func_table; sftp->sft_name; sftp++) {
	/* If it's a 1.1 feature and we're writing 1.0 SLAX, skip it */
	if ((sftp->sft_flags & SFTF_V11) && !slaxV11(swp))
	    continue;

	if (streq(sftp->sft_name, name)) {
	    func = sftp->sft_func;
	    break;
	}
    }

    if (swp->sw_flags & SWF_LINENO) {
	/* We want to show line numbers, but there's no pretty way */
	slaxWrite(swp, "/* line %d */\n", xmlNodeGetLine(nodep));
    }

    if (func)
	(*func)(swp, docp, nodep);
}

static char *
slaxWriteCommentSkipLeader (char *start)
{
    if (start[0] == '*' && start[1] == ' ')
	start += 2;
    else if (start[0] == ' ' && start[1] == '*' && start[2] == ' ')
	start += 3;

    return start;
}

static char *
slaxWriteWrapComment (slax_writer_t *swp, size_t line_width,
		      char *start, char *endp)
{
    char *next_start;

    for ( ;; start = next_start) {
	for ( ; start < endp && isspace((int) *start); start++)
	    continue;

	if ((size_t) (endp - start) < line_width)
	    break;

	next_start = slaxMemrchr(start, ' ', line_width);
	char *np = next_start;
	if (np == NULL)
	    break;

	for ( ; np > start && !isspace((int) *np); np--)
	    continue;

	start = slaxWriteCommentSkipLeader(start);

	char *ep = np;
	for ( ; ep > start; ep--)
	    if (!isspace((int) ep[-1]))
		break;

	slaxWrite(swp, " * %.*s", ep - start, start);
	slaxWriteNewline(swp, 0);
    }

    start = slaxWriteCommentSkipLeader(start);

    return start;
}

static int
slaxWriteCommentMustWrap (const char *str, int line_width)
{
    int len = strlen(str);

    if (line_width > 0 && len >= line_width)
	return TRUE;

    if (memchr(str, '\n', len) != NULL)
	return TRUE;

    return FALSE;
}

static inline char *
slaxWriteAppend (char *bp, char *ep, char ch)
{
    if (bp + 1 < ep)  /* Leave room for trailing NUL */
        *bp++ = ch;
    return bp;
}

static void
slaxWriteComment (slax_writer_t *swp, xmlDocPtr docp UNUSED, xmlNodePtr nodep)
{
    char *cp = (char *) xmlNodeGetContentRaw(nodep);
    int first = TRUE;
    char *start;

    if (cp == NULL || *cp == '\0')
	return;

    int blen = strlen(cp) + 1;
    char buf[blen], *bp = buf, *ep = buf + blen;

    cp += strspn(cp, " \t");

    if (cp[0] == '/' && cp[1] == '*') {
	cp += 2;
	cp += strspn(cp, " \t");
    }

    slaxWriteBlankline(swp);	/* Never a bad time for a blank line (almost) */

    int margin = swp->sw_indent * slaxIndent + 3; /* For the leading ' * ' */
    size_t line_width = swp->sw_width ? swp->sw_width - margin : 0;
    int must_wrap = slaxWriteCommentMustWrap(cp, line_width);

    if (must_wrap) {
	slaxWrite(swp, "/*");
	slaxWriteNewline(swp, 0);
	first = FALSE;
    }

    for (; *cp; cp++) {
	if (*cp == '\n' || bp + 1 > ep) {
	    /*
	     * Flush the current line out, after trimming any
	     * leading and trailing whitespace.
	     */
	    while (bp > buf && bp[-1] == ' ')
		bp -= 1;
	    *bp = '\0';

	    for (start = buf; start < bp && isspace((int) *start); start++)
		continue;

	    /* Do we have to wrap the comment? */
	    if (must_wrap && (size_t) (bp - start) > line_width)
		start = slaxWriteWrapComment(swp, line_width, start, bp);
	    else
		start = slaxWriteCommentSkipLeader(start);
    
	    slaxWrite(swp, "%s%s%s", first ? "/*" : must_wrap ? " * " : "",
		      (first && *start) ? " " : "", start);
	    slaxWriteNewline(swp, 0);

	    bp = buf;
	    if (cp[1]) {
		int move = strspn(cp + 1, " \t");
		if (move > 0 && cp[move] && cp[move + 1] == '*')
		    move -= 1;
		cp += move;
	    }
		    
	    first = FALSE;
	    continue;

	} else if (*cp == '/') {
	    if (cp[1] == '*') {
		/* Putting slash-star inside a comment is not permitted */
		bp = slaxWriteAppend(bp, ep, *cp);
		bp = slaxWriteAppend(bp, ep, ' ');
		continue;
	    }

	} else if (*cp == '*') {
	    if (cp[1] == '/') {
		/* Putting a star-slash is similar */
		int tlen = strlen(cp + 2);
		int wlen = strspn(cp + 2, " \t\n\r");

		if (tlen == wlen)
		    break;

		bp = slaxWriteAppend(bp, ep, *cp);
		bp = slaxWriteAppend(bp, ep, ' ');
		continue;
	    }

	} else if (*cp == '\r') {
	    continue;
	}

	bp = slaxWriteAppend(bp, ep, *cp);
    }

    while (bp > buf && bp[-1] == ' ')
	bp -= 1;

    *bp = '\0';   /* Always room for the trailing NUL */

    start = buf;

    /* Do we have to wrap the comment? */
    if (must_wrap) {
	start = slaxWriteWrapComment(swp, line_width, buf, bp);
	slaxWrite(swp, " * %s", start);
	slaxWriteNewline(swp, 0);

	slaxWrite(swp, " */");
	slaxWriteNewline(swp, 0);

    } else {
	slaxWrite(swp, "%s%s */", first ? "/* " : "", start);
	slaxWriteNewline(swp, 0);
    }

    /* Comments count as a blank line, but purposes of whitespace */
    swp->sw_flags |= SWF_BLANKLINE;
}

static void
slaxWriteCommentStatement (slax_writer_t *swp, xmlDocPtr docp, xmlNodePtr nodep)
{
    slaxWrite(swp, "comment");

    if (xmlNodeGetChildren(nodep) == NULL) {
	slaxWrite(swp, ";");
	slaxWriteNewline(swp, 0);
	return;
    }
	
    slaxWrite(swp, " ");

    if (!slaxNeedsBraces(nodep)) {
	slaxWriteContent(swp, docp, nodep);
	slaxWrite(swp, ";");
	slaxWriteNewline(swp, 0);
	return;
    }

    slaxWrite(swp, "{");
    slaxWriteNewline(swp, NEWL_INDENT);

    slaxWriteAllNs(swp, docp, nodep);
    slaxWriteChildren(swp, docp, nodep, FALSE, FALSE, TRUE);

    slaxWrite(swp, "}");
    slaxWriteNewline(swp, NEWL_OUTDENT);
}

/**
 * slaxWriteChildren: recursively write the contents of the children
 * of the current node
 *
 * @param swp output stream writer
 * @param docp current document
 * @param nodep current node
 * @param initializer are we called to emit the initial value of param or var?
 */
static void
slaxWriteChildren (slax_writer_t *swp, xmlDocPtr docp, xmlNodePtr nodep,
		   int initializer, int leading_newline, int trailing_newline)
{
    xmlNodePtr childp;
    int state = 0;

#define WRITE_LEADING_NEWLINE()			\
	if (leading_newline) {			\
	    slaxWriteNewline(swp, 0);		\
	    leading_newline = FALSE;		\
        }

    for (childp = xmlNodeGetChildren(nodep); childp; childp = xmlNodeGetNext(childp)) {
	/*
	 * Do not recurse if we've already seen write errors
	 */
	if (swp->sw_errors)
	    return;

	switch (xmlNodeGetType(childp)) {
	case XML_TEXT_NODE:
	    if (!slaxIsWhiteString(xmlNodeGetContentRaw(childp))) {
		WRITE_LEADING_NEWLINE();
		slaxWriteExpr(swp, xmlNodeGetContentRaw(childp), initializer, FALSE);
		state = STATE_PAST_DECLS;
	    }
	    break;

	case XML_ELEMENT_NODE:
	    if (slaxIsXsl(childp)) {
		WRITE_LEADING_NEWLINE();
		slaxWriteXslElement(swp, docp, childp, &state);

	    } else if (slaxV11(swp) && xmlNodeGetNs(childp)
		       && xmlNsGetHref(xmlNodeGetNs(childp))
		       && streq((const char *) xmlNsGetHref(xmlNodeGetNs(childp)),
				(const char *) FUNC_URI)) {
		WRITE_LEADING_NEWLINE();
		slaxWriteFunctionElement(swp, docp, childp);

	    } else if (slaxV11(swp) && xmlNodeGetNs(childp)
		       && xmlNsGetHref(xmlNodeGetNs(childp))
		       && streq((const char *) xmlNsGetHref(xmlNodeGetNs(childp)),
				SLAX_URI)) {
		WRITE_LEADING_NEWLINE();
		slaxWriteSlaxElement(swp, docp, childp);

	    } else {
		if (state == STATE_IN_DECLS && slaxNeedsBlankline(childp))
		    slaxWriteBlankline(swp);

		WRITE_LEADING_NEWLINE();
		slaxWriteElementFull(swp, docp, childp,
				     trailing_newline, FALSE);
		state = STATE_PAST_DECLS;
	    }

	    break;

	case XML_COMMENT_NODE:
	    WRITE_LEADING_NEWLINE();
	    slaxWriteComment(swp, docp, childp);
	    break;

	case XML_PI_NODE:
	default:
	    /* ignore */;
	}
    }
}

static void
slaxWriteCleanup (slax_writer_t *swp)
{
    if (swp->sw_buf) {
	xmlFree(swp->sw_buf);
	swp->sw_buf = NULL;
    }
}

slax_writer_t *
slaxGetWriter (slaxWriterFunc_t func, void *data)
{
    slax_writer_t *swp = xmlMalloc(sizeof(*swp));

    if (swp == NULL)
	return NULL;

    bzero(swp, sizeof(*swp));

    swp->sw_write = func;
    swp->sw_data = data;

    return swp;
}

void
slaxWriteSetFlags (slax_writer_t *swp, slaxWriterFlags_t flags)
{
    swp->sw_flags |= flags;
}

void
slaxWriteSetVersion (slax_writer_t *swp, const char *version)
{
    /* If the user asked for version 1.0, we avoid 1.1 features */
    if (version) {
	strlcpy(swp->sw_version, version, sizeof(swp->sw_version));

	if (streq(version, "1.0"))
	    swp->sw_vers = SWF_VERS_10;
	else if (streq(version, "1.1"))
	    swp->sw_vers = SWF_VERS_11;
	else if (streq(version, "1.2"))
	    swp->sw_vers = SWF_VERS_12;
	else if (streq(version, "1.3"))
	    swp->sw_vers = SWF_VERS_13;
    }
}

void
slaxWriteSetWidth (slax_writer_t *swp, int width)
{
    /* Don't bother with painfully low numbers */
    if (width == 0 || width >= 40)
	swp->sw_width = width;
}

void
slaxFreeWriter (slax_writer_t *swp)
{
    slaxWriteCleanup(swp);
    xmlFree(swp);
}

int
slaxWriteDocument (slax_writer_t *swp, xmlDocPtr docp)
{
    xmlNodePtr nodep;
    xmlNodePtr childp;
    int want_parens = swp->sw_flags & SWDF_WANT_PARENS;
    int partial = swp->sw_flags & SWDF_PARTIAL;

    nodep = xmlDocGetRootElement(docp);
    if (nodep == NULL || xmlNodeGetName(nodep) == NULL)
	return TRUE;

    if (!partial) {
	slaxWrite(swp, "version %s;",
		  swp->sw_version[0] ? swp->sw_version : SLAX_VERSION);
	slaxWriteNewline(swp, 0);
	slaxWriteNewline(swp, 0);
    }

    /* The "new" parens style starts in 1.3 */
    if (want_parens || (swp->sw_vers != 0 && swp->sw_vers < SWF_VERS_13))
	swp->sw_flags |= SWF_WANT_PARENS;

    /*
     * Write out all top-level comments before doing anything else
     */
    for (childp = xmlDocGetChildren(docp); childp; childp = xmlNodeGetNext(childp))
	if (xmlNodeGetType(childp) == XML_COMMENT_NODE)
	    slaxWriteComment(swp, docp, childp);

    slaxWriteAllNs(swp, docp, nodep);

    if (streq((const char *) xmlNodeGetName(nodep), ELT_STYLESHEET)
		|| streq((const char *) xmlNodeGetName(nodep), ELT_TRANSFORM)) {
	slaxWriteChildren(swp, docp, nodep, FALSE, FALSE, TRUE);

    } else if (partial) {
	slaxWriteElement(swp, docp, nodep);

    } else {
	/*
	 * The input document isn't an XSLT transform or stylesheet, so
	 * it must be a "iteral result element".  See the XSLT spec:
	 * [7.1.1 Literal Result Elements]).
	 */
	slaxWrite(swp, "match / {");
	slaxWriteNewline(swp, NEWL_INDENT);

	slaxWriteElement(swp, docp, nodep);

	slaxWrite(swp, "}");
	slaxWriteNewline(swp, NEWL_OUTDENT);
    }

    return FALSE;
}

/**
 * slaxWriteDocParens:
 * Write an XSLT document in SLAX format
 * @param func fprintf-like callback function to write data
 * @param data data passed to callback
 * @param docp source document (XSLT stylesheet)
 * @param version Version number to use
 * @param flags Flags for different behaviors (SWDF_*)
 */
int
slaxWriteDocFlags (slaxWriterFunc_t func, void *data, xmlDocPtr docp,
		   const char *version, slaxWriterFlags_t flags)
{
    slax_writer_t sw;

    bzero(&sw, sizeof(sw));
    sw.sw_write = func;
    sw.sw_data = data;
    sw.sw_flags = flags;

    slaxWriteSetVersion(&sw, version);

    slaxWriteDocument(&sw, docp);

    slaxWriteCleanup(&sw);

    return (sw.sw_errors == 0);
}

/**
 * slaxWriteDoc:
 * Write an XSLT document in SLAX format
 * @param func fprintf-like callback function to write data
 * @param data data passed to callback
 * @param docp source document (XSLT stylesheet)
 * @param partial Should we write partial (snippet) output?
 * @param version Version number to use
 */
int
slaxWriteDoc (slaxWriterFunc_t func, void *data, xmlDocPtr docp,
	      int partial,  const char *version)
{
    slaxWriterFlags_t flags =  partial ? SWDF_PARTIAL : 0;
    return slaxWriteDocFlags(func, data, docp, version, flags);
}

int
slaxWriteNode (slaxWriterFunc_t func, void *data, xmlNodePtr nodep,
	      const char *version)
{
    slax_writer_t sw;

    bzero(&sw, sizeof(sw));
    sw.sw_write = func;
    sw.sw_data = data;

    slaxWriteSetVersion(&sw, version);

    if (sw.sw_vers < SWF_VERS_13)
	sw.sw_flags |= SWF_WANT_PARENS;

    slaxWriteAllNs(&sw, NULL, nodep);

    slaxWriteElement(&sw, NULL, nodep);

    slaxWriteCleanup(&sw);

    return (sw.sw_errors == 0);
}

/**
 * See if we need to rewrite a function call into something else.
 * The only current case is "..."/slax:build-sequnce.
 */
int
slaxWriteRedoFunction (slax_data_t *sdp, const char *func,
		       slax_string_t *xpath)
{
    slax_string_t *cur, *prev;
    int depth;

    slaxLog("slaxWriteFunction: function %s", func);

    if (xpath && (sdp->sd_flags & SDF_DOTDOTDOT)
	    && streq(func, SLAX_PREFIX ":" FUNC_BUILD_SEQUENCE)) {
	slaxLog("slaxWriteFunction: %s ... ??? ",
		  xpath ? xpath->ss_token : "");

	for (depth = 0, prev = xpath, cur = xpath->ss_next; cur;
			prev = cur, cur = cur->ss_next) {
	    if (streq(cur->ss_token, ",") && depth == 0) {
		slax_string_t *dotdotdot;

		dotdotdot = slaxStringLiteral("...", L_DOTDOTDOT);

		if (dotdotdot) {
		    /* Rewrite the link of strings */
		    prev->ss_next = dotdotdot;
		    dotdotdot->ss_next = cur->ss_next;
		    cur->ss_next = NULL;
		    slaxStringFree(cur);
		    return TRUE;
		}

	    } else if (streq(cur->ss_token, "(")) {
		depth += 1;
	    } else if (streq(cur->ss_token, ")")) {
		depth -= 1;
	    }
	}
    }

    return FALSE;
}

static slax_string_t *
slaxWriteAddTailLiteral (slax_string_t ***tailp, const char *str, int ttype)
{
    slax_string_t *ssp = slaxStringLiteral(str, ttype);

    if (ssp) {
	**tailp = ssp;
	*tailp = &ssp->ss_next;
    }

    return ssp;
}

static void
slaxWriteAddTailAppend (slax_string_t ***tailp, slax_string_t *ssp)
{
    **tailp = ssp;
    while (ssp->ss_next)	/* Follow to the end of the string */
	ssp = ssp->ss_next;
    *tailp = &ssp->ss_next;
}

static void
slaxWriteTernaryExpression (slax_data_t *sdp, xmlNodePtr cur,
			    const char *xpath, slax_string_t ***tailp)
{
    slax_string_t *expr;
    slax_writer_t sw;

    bzero(&sw, sizeof(sw));
    sw.sw_filename = (const char *) xmlDocGetName(xmlNodeGetDoc(cur));

    expr = slaxMakeExpressionString(&sw, cur, xpath);
    sdp->sd_errors += sw.sw_errors;

    if (expr) {
	slaxWriteAddTailAppend(tailp, expr);

    } else {
	slaxStringAddTail(tailp, NULL, xpath, strlen(xpath), M_TERNARY);
    }
}

/*
 * Find a child with the given name under the given parent.
 */
static xmlNodePtr
slaxWriteFind (xmlNodePtr nodep, const char *name)
{
    xmlNodePtr cur;

    for (cur = xmlNodeGetChildren(nodep); cur; cur = xmlNodeGetNext(cur)) {
	if (xmlNodeGetType(cur) != XML_ELEMENT_NODE)
	    continue;

	if (xmlNodeGetNs(cur) && streq((const char *) xmlNodeGetName(cur), name)
		&& slaxIsXsl(cur))
	    return cur;
    }

    return NULL;
}

/*
 * Return the ternary expresion as a string, instead of the expand
 * content pointed to by cur.
 */
static slax_string_t *
slaxWriteTernaryAsString (slax_data_t *sdp, xmlNodePtr cur)
{
    slax_string_t *first = NULL, **tail = &first;
    xmlNodePtr varp, choosep, whenp, otherp;
    char *teststr, *whenstr, *otherstr;

    varp = slaxWriteFind(cur, ELT_VARIABLE);
    choosep = slaxWriteFind(cur, ELT_CHOOSE);
    if (choosep == NULL)
	return NULL;

    whenp = slaxWriteFind(choosep, ELT_WHEN);
    otherp = slaxWriteFind(choosep, ELT_OTHERWISE);
    if (whenp == NULL || otherp == NULL)
	return NULL;

    teststr = varp ? slaxGetAttrib(varp, ATT_SELECT)
	: slaxGetAttrib(whenp, ATT_TEST);
    if (teststr == NULL)
	return NULL;

    whenp = slaxWriteFind(whenp, ELT_COPY_OF);
    otherp = slaxWriteFind(otherp, ELT_COPY_OF);
    if (whenp && otherp) {
	otherstr = slaxGetAttrib(otherp, ATT_SELECT);
	whenstr = varp ? NULL : slaxGetAttrib(whenp, ATT_SELECT);
	
	/*
	 * At this point we have the expressions for the three
	 * operands of "?:".
	 */
	slaxWriteTernaryExpression(sdp, varp ?: whenp, teststr, &tail);
	slaxWriteAddTailLiteral(&tail, "?", L_QUESTION);
	if (whenstr)
	    slaxWriteTernaryExpression(sdp, whenp, whenstr, &tail);
	slaxWriteAddTailLiteral(&tail, ":", L_COLON);
	slaxWriteTernaryExpression(sdp, otherp, otherstr, &tail);
    
	xmlFreeAndEasy(whenstr);
	xmlFreeAndEasy(otherstr);
    }

    xmlFreeAndEasy(teststr);

    return first;
}

/*
 * Rewrite a ternary ("?:") expression as a string and return
 * the string.
 */
slax_string_t *
slaxWriteRedoTernary (slax_data_t *sdp, slax_string_t *func)
{
    slax_string_t *var, *newp;
    char *vname;
    xmlNodePtr nodep, cur;

    /* Sanity checks */
    if (sdp->sd_nodep == NULL || func == NULL
	|| func->ss_ttype != T_FUNCTION_NAME
	|| func->ss_next == NULL || func->ss_next->ss_next == NULL)
	return NULL;

    if (!streq(func->ss_token, SLAX_TERNARY_FUNCTION))
	return NULL;

    var = func->ss_next->ss_next;
    vname = var->ss_token + 1;
    nodep = sdp->sd_nodep;
    slaxLog("slaxTernaryCheck: %s", vname);

    for (cur = xmlNodeGetPrev(nodep); cur; cur = xmlNodeGetPrev(cur)) {
	if (xmlNodeGetType(cur) == XML_ELEMENT_NODE) {
	    char *cp = slaxGetAttrib(cur, ATT_NAME);
	    int match = (cp && streq(cp, vname));

	    xmlFreeAndEasy(cp);
	    if (match) {
		newp = slaxWriteTernaryAsString(sdp, cur);
		if (newp) {
		    slaxStringFree(func);
		    return newp;
		}
		return NULL;
	    }
	}
    }

    return NULL;
}

/*
 * Rewrite a concat function call expression as a string and return
 * the string.
 */
slax_string_t *
slaxWriteRedoConcat (slax_data_t *sdp UNUSED, slax_string_t *func)
{
    slax_string_t *ssp;
    int level = 0;

    if (func == NULL || func->ss_next == NULL || func->ss_next->ss_next == NULL
	|| !streq(func->ss_token, "concat"))
	return NULL;

    for (ssp = func; ssp->ss_next; ssp = ssp->ss_next) {
	if (ssp->ss_ttype == L_COMMA) {
	    if (level == 1) {
		ssp->ss_ttype = L_UNDERSCORE;
		ssp->ss_token[0] = '_';
	    }
	} else if (ssp->ss_ttype == L_OPAREN) {
	    level += 1;
	} else if (ssp->ss_ttype == L_CPAREN) {
	    level -= 1;
	}
    }

    ssp = func->ss_next;
    func->ss_next = NULL;
    slaxStringFree(func);	/* Free leading concat token */

    return ssp;
}

/*
 * The logic in slaxWriteRedoConcat that unthreads concat() functions
 * into the "_" operator does not know if the resulting expression
 * needs parens.  So it has to leave them (really just leaving the
 * parens from the "concat(...)" invocation).  When the expression
 * is completely, we are called to remove that extraneous set of
 * parens.  We know the first chunk of expr is a L_OPAREN, but need
 * to look at the rest to ensure the parens are truly extraneous.
 * If so, peel them off and return the rest of the expression.
 */
slax_string_t *
slaxWriteRemoveParens (slax_data_t *sdp UNUSED, slax_string_t *expr)
{
    slax_string_t *ssp, *last = NULL;
    int parens = 1;

    for (ssp = expr->ss_next; ssp->ss_next; ssp = ssp->ss_next) {
	if (ssp->ss_ttype == L_OPAREN)
	    parens += 1;
	else if (ssp->ss_ttype == L_CPAREN)
	    if (--parens == 0)
		return expr;
	last = ssp;
    }

    if (ssp->ss_ttype != L_CPAREN || parens != 1 || last == NULL)
	return expr;

    /* Free the trailing L_CPAREN */
    last->ss_next = NULL;
    slaxStringFree(ssp);

    /* Free the leading L_OPAREN) */
    ssp = expr->ss_next;
    expr->ss_next = NULL;
    slaxStringFree(expr);
    return ssp;
}

#ifdef UNIT_TEST

int
main (int argc, char **argv)
{
    xmlDocPtr docp;
    int ch;
    const char *filename = "-";

    while ((ch = getopt(argc, argv, "df:y")) != EOF) {
        switch (ch) {
        case 'd':
	    slaxLogIsEnabled = TRUE;
	    break;

        case 'f':
	    filename = optarg;
	    break;

        case 'y':		/* Ignore this: compatibility w/ slaxloader */
	    break;

	default:
	    fprintf(stderr, "invalid option\n");
	    return -1;
	}
    }

    /*
     * Start the XML API
     */
    xmlInitParser();
    slaxEnable(SLAX_DISABLE);

    docp = xmlReadFile(filename, NULL, XSLT_PARSE_OPTIONS);
    if (docp == NULL) {
	xsltTransformError(NULL, NULL, NULL,
                "xsltParseStylesheetFile : cannot parse %s\n", filename);
        return -1;
    }

    slaxWriteDoc((slaxWriterFunc_t) fprintf, stdout, docp, 0, NULL);

    return 0;
}

#endif /* UNIT_TEST */
