/*
 * documents.c: Implementation of the documents handling
 *
 * See Copyright for the status of this software.
 *
 * daniel@veillard.com
 */

#define IN_LIBXSLT
#include "libxslt.h"

#include <string.h>

#include <libxml/xmlmemory.h>
#include <libxml/tree.h>
#include <libxml/hash.h>
#include <libxml/parser.h>
#include <libxml/parserInternals.h>
#include <libxml/uri.h>
#include <libpsu/psufile.h>
#include "xslt.h"
#include "xsltInternals.h"
#include "xsltutils.h"
#include "documents.h"
#include "transform.h"
#include "imports.h"
#include "keys.h"
#include "security.h"

#ifdef LIBXML_XINCLUDE_ENABLED
#include <libxml/xinclude.h>
#endif

#define WITH_XSLT_VERBOSE_DOCUMENTS 1

#ifdef WITH_XSLT_VERBOSE
#define WITH_XSLT_VERBOSE_DOCUMENTS 1
#endif

#include "xsltverbose.h"

/************************************************************************
 *									*
 *		Hooks for the document loader				*
 *									*
 ************************************************************************/

/**
 * xsltDocDefaultLoaderFunc:
 * @URI: the URI of the document to load
 * @dict: the dictionary to use when parsing that document
 * @options: parsing options, a set of xmlParserOption
 * @ctxt: the context, either a stylesheet or a transformation context
 * @type: the xsltLoadType indicating the kind of loading required
 *
 * Default function to load document not provided by the compilation or
 * transformation API themselve, for example when an xsl:import,
 * xsl:include is found at compilation time or when a document()
 * call is made at runtime.
 *
 * Returns the pointer to the document (which will be modified and
 * freed by the engine later), or NULL in case of error.
 */
static xmlDocPtr
xsltDocDefaultLoaderFunc (const xmlChar *URI, xmlDictPtr dict, int options,
                          void *ctxt UNUSED, xsltLoadType type UNUSED)
{
    xmlParserCtxtPtr pctxt;
    xmlParserInputPtr inputStream;
    xmlDocPtr doc;

    pctxt = xmlNewParserCtxt();
    if (pctxt == NULL)
        return NULL;
    if (dict != NULL) {
        xmlCtxtSetDict(pctxt, dict);
        xsltVerbose(XSLT_VB_GENERAL, xsltGenericDebugContext,
                    "Reusing dictionary for document\n");
    }
    xmlCtxtUseOptions(pctxt, options);
    inputStream = xmlLoadExternalEntity((const char *) URI, NULL, pctxt);
    if (inputStream == NULL) {
        xmlFreeParserCtxt(pctxt);
        return NULL;
    }

#if LIBXML_VERSION >= 21300
    doc = xmlCtxtParseDocument(pctxt, inputStream);
#else
    inputPush(pctxt, inputStream);

    xmlParseDocument(pctxt);

    if (xmlParserCtxtGetWellFormed(pctxt)) {
        doc = xmlParserCtxtGetMyDoc(pctxt);
    } else {
        doc = NULL;
        xmlFreeDoc(xmlParserCtxtGetMyDoc(pctxt));
        xmlParserCtxtSetMyDoc(pctxt, NULL);
    }
#endif

    xmlFreeParserCtxt(pctxt);

    return doc;
}

xsltDocLoaderFunc xsltDocDefaultLoader = xsltDocDefaultLoaderFunc;

/**
 * xsltSetLoaderFunc:
 * @f: the new function to handle document loading.
 *
 * Set the new function to load document, if NULL it resets it to the
 * default function.
 */

void
xsltSetLoaderFunc (xsltDocLoaderFunc f)
{
    if (f == NULL)
        xsltDocDefaultLoader = xsltDocDefaultLoaderFunc;
    else
        xsltDocDefaultLoader = f;
}

/************************************************************************
 *									*
 *			Module interfaces				*
 *									*
 ************************************************************************/

/*
 * A document() URI that failed to load, with the file state at that
 * attempt.  xsltLoadDocument() keeps a list of these on the context
 * so a URI that still can't be read doesn't warn on every call, only
 * when its state changes.
 */
struct _xsltFailedDoc {
    struct _xsltFailedDoc *next;
    xmlChar *uri;
    psu_file_stamp_t stamp;
};

/**
 * xsltNewDocument:
 * @ctxt: an XSLT transformation context (or NULL)
 * @doc:  a parsed XML document
 *
 * Register a new document, apply key computations
 *
 * Returns a handler to the document
 */
xsltDocumentPtr
xsltNewDocument (xsltTransformContextPtr ctxt, xmlDocPtr doc)
{
    xsltDocumentPtr cur;

    cur = (xsltDocumentPtr) xmlMalloc(sizeof(xsltDocument));
    if (cur == NULL) {
        xsltTransformError(ctxt, NULL, xmlDocAsNode(doc),
                           "xsltNewDocument : malloc failed\n");
        return NULL;
    }
    memset(cur, 0, sizeof(xsltDocument));
    cur->doc = doc;
    if (ctxt != NULL) {
        if (!XSLT_IS_RES_TREE_FRAG(doc)) {
            cur->next = ctxt->docList;
            ctxt->docList = cur;
        }
        /*
	* A key with a specific name for a specific document
	* will only be computed if there's a call to the key()
	* function using that specific name for that specific
	* document. I.e. computation of keys will be done in
	* xsltGetKey() (keys.c) on an on-demand basis.
	*
	* xsltInitCtxtKeys(ctxt, cur); not called here anymore
	*/
    }
    return cur;
}

/**
 * xsltNewStyleDocument:
 * @style: an XSLT style sheet
 * @doc:  a parsed XML document
 *
 * Register a new document, apply key computations
 *
 * Returns a handler to the document
 */
xsltDocumentPtr
xsltNewStyleDocument (xsltStylesheetPtr style, xmlDocPtr doc)
{
    xsltDocumentPtr cur;

    cur = (xsltDocumentPtr) xmlMalloc(sizeof(xsltDocument));
    if (cur == NULL) {
        xsltTransformError(NULL, style, xmlDocAsNode(doc),
                           "xsltNewStyleDocument : malloc failed\n");
        return NULL;
    }
    memset(cur, 0, sizeof(xsltDocument));
    cur->doc = doc;
    if (style != NULL) {
        cur->next = style->docList;
        style->docList = cur;
    }
    return cur;
}

/**
 * xsltFreeStyleDocuments:
 * @style: an XSLT stylesheet (representing a stylesheet-level)
 *
 * Frees the node-trees (and xsltDocument structures) of all
 * stylesheet-modules of the stylesheet-level represented by
 * the given @style.
 */
void
xsltFreeStyleDocuments (xsltStylesheetPtr style)
{
    xsltDocumentPtr doc, cur;

    if (style == NULL)
        return;


    cur = style->docList;
    while (cur != NULL) {
        doc = cur;
        cur = cur->next;
        xsltFreeDocumentKeys(doc);
        if (!doc->main)
            xmlFreeDoc(doc->doc);
        xmlFree(doc);
    }
}

/**
 * xsltFreeDocuments:
 * @ctxt: an XSLT transformation context
 *
 * Free up all the space used by the loaded documents
 */
void
xsltFreeDocuments (xsltTransformContextPtr ctxt)
{
    xsltDocumentPtr doc, cur;
    struct _xsltFailedDoc *failed, *nextFailed;

    cur = ctxt->docList;
    while (cur != NULL) {
        doc = cur;
        cur = cur->next;
        xsltFreeDocumentKeys(doc);
        if (!doc->main)
            xmlFreeDoc(doc->doc);
        xmlFree(doc);
    }
    cur = ctxt->styleList;
    while (cur != NULL) {
        doc = cur;
        cur = cur->next;
        xsltFreeDocumentKeys(doc);
        if (!doc->main)
            xmlFreeDoc(doc->doc);
        xmlFree(doc);
    }

    failed = ctxt->failedDocs;
    while (failed != NULL) {
        nextFailed = failed->next;
        xmlFree(failed->uri);
        xmlFree(failed);
        failed = nextFailed;
    }
}

/*
 * Return the pristine tree of the stylesheet module (the main one or
 * any it imports, at any depth) whose URL is URI, or NULL if none.
 */
static xmlDocPtr
xsltFindPristine (xsltStylesheetPtr style, const xmlChar *URI)
{
    for (; style != NULL; style = xsltNextImport(style)) {
        if (style->pristine != NULL && style->doc != NULL
                && xmlStrEqual(xmlDocGetURL(style->doc), URI))
            return style->pristine;
    }

    return NULL;
}

/*
 * The local path 'URI' names, or NULL when it isn't a local file (a
 * remote scheme or host).  Same rule as libpin's pin_xml_doc_path()
 * (pin_xml.c); not shared, since libpsu has no libxml dependency to
 * parse a URI with.
 */
static char *
xsltDocLocalPath (const xmlChar *URI)
{
    xmlURIPtr uri = xmlParseURI((const char *) URI);
    if (uri == NULL)
        return xmlMemStrdup((const char *) URI);

    char *path = NULL;
    if (uri->path != NULL
            && (uri->scheme == NULL || strcmp(uri->scheme, "file") == 0)
            && (uri->server == NULL || *uri->server == '\0'
                || strcmp(uri->server, "localhost") == 0))
        path = xmlMemStrdup(uri->path);

    xmlFreeURI(uri);
    return path;
}

/*
 * Fill '*stampp' with the current state of 'URI''s file, or
 * PSU_FILE_STAMP_NONE if it doesn't name a local file.
 */
static void
xsltDocStamp (const xmlChar *URI, psu_file_stamp_t *stampp)
{
    char *path = xsltDocLocalPath(URI);

    if (path == NULL) {
        memset(stampp, 0, sizeof(*stampp));
        stampp->pfs_kind = PSU_FILE_STAMP_NONE;
    } else {
        psu_file_stamp_path(path, stampp);
        xmlFree(path);
    }
}

/*
 * Record that 'URI' failed to load in state '*stampp', at the head of
 * ctxt->failedDocs (so the newest attempt is the one checked first).
 */
static void
xsltRecordFailedDoc (xsltTransformContextPtr ctxt, const xmlChar *URI,
                      const psu_file_stamp_t *stampp)
{
    struct _xsltFailedDoc *failed = xmlMalloc(sizeof(*failed));
    if (failed == NULL)
        return;

    failed->uri = xmlStrdup(URI);
    failed->stamp = *stampp;
    failed->next = ctxt->failedDocs;
    ctxt->failedDocs = failed;
}

/**
 * xsltLoadDocument:
 * @ctxt: an XSLT transformation context
 * @URI:  the computed URI of the document
 *
 * Try to load a document (not a stylesheet)
 * within the XSLT transformation context
 *
 * Returns the new xsltDocumentPtr or NULL in case of error
 */
xsltDocumentPtr
xsltLoadDocument (xsltTransformContextPtr ctxt, const xmlChar *URI)
{
    xsltDocumentPtr ret;
    xmlDocPtr doc, pristine;
    psu_file_stamp_t stamp;

    if (ctxt == NULL || URI == NULL)
        return NULL;

    /*
     * Security framework check
     */
    if (ctxt->sec != NULL) {
        int res;

        res = xsltCheckRead(ctxt->sec, ctxt, URI);
        if (res <= 0) {
            if (res == 0)
                xsltTransformError(
                    ctxt, NULL, NULL,
                    "xsltLoadDocument: read rights for %s denied\n", URI);
            return NULL;
        }
    }

    /*
     * Walk the context list to find the document if preparsed.  The
     * newest copy is first, so the first URI match wins, as long as
     * it's still current: a stamp of NONE means it's never rechecked
     * (the main document, an RTF, or a document("") copy of a
     * stylesheet module -- none of those get a stamp below).
     * Anything else is rechecked against the file's current state; a
     * changed file is treated as no match at all, to be reloaded
     * below.
     */
    ret = ctxt->docList;
    while (ret != NULL) {
        if (ret->doc != NULL && xmlDocGetURL(ret->doc) != NULL
            && xmlStrEqual(xmlDocGetURL(ret->doc), URI)) {
            if (ret->stamp.pfs_kind == PSU_FILE_STAMP_NONE)
                return ret;

            xsltDocStamp(URI, &stamp);
            if (psu_file_stamp_equal(&stamp, &ret->stamp))
                return ret;

            ret = NULL;
            break;
        }
        ret = ret->next;
    }

    /*
     * document() resolving to a stylesheet module's own URI (e.g.
     * document("") in the main stylesheet or in an imported one)
     * names a tree we already have in memory, taken before
     * compilation mutated the module's doc.  Hand back a copy of
     * that instead of reloading the URI: for a module parsed from
     * SLAX, there's no XML on disk to reload in the first place,
     * and for one parsed from XML, reloading would only reproduce
     * what xsltParseStylesheetUser() already saved.  The copy then
     * gets the same xinclude, strip-space, and ordering treatment
     * as any loaded document, and is left with no stamp, since it
     * never needs rereading.
     */
    pristine = xsltFindPristine(ctxt->style, URI);
    if (pristine != NULL) {
        doc = xmlCopyDoc(pristine, 1);
    } else {
        struct _xsltFailedDoc *failed;

        /*
         * Stamp the path before loading.  If the newest failure for
         * this URI is in the same state, don't retry: just say no,
         * without warning again.
         */
        xsltDocStamp(URI, &stamp);
        for (failed = ctxt->failedDocs; failed != NULL; failed = failed->next) {
            if (xmlStrEqual(failed->uri, URI)) {
                if (psu_file_stamp_equal(&failed->stamp, &stamp))
                    return NULL;
                break;
            }
        }

        doc = xsltDocDefaultLoader(URI, ctxt->dict, ctxt->parserOptions,
                                   (void *) ctxt, XSLT_LOAD_DOCUMENT);
    }

    if (doc == NULL) {
        if (pristine == NULL)
            xsltRecordFailedDoc(ctxt, URI, &stamp);
        return NULL;
    }

    if (ctxt->xinclude != 0) {
#ifdef LIBXML_XINCLUDE_ENABLED
#if LIBXML_VERSION >= 20603
        xmlXIncludeProcessFlags(doc, ctxt->parserOptions);
#else
        xmlXIncludeProcess(doc);
#endif
#else
        xsltTransformError(
            ctxt, NULL, NULL,
            "xsltLoadDocument(%s) : XInclude processing not compiled in\n",
            URI);
#endif
    }
    /*
     * Apply white-space stripping if asked for
     */
    if (xsltNeedElemSpaceHandling(ctxt))
        xsltApplyStripSpaces(ctxt, xmlDocGetRootElement(doc));
    if (xslDebugStatus == XSLT_DEBUG_NONE)
        xmlXPathOrderDocElems(doc);

    ret = xsltNewDocument(ctxt, doc);
    if (ret != NULL && pristine == NULL)
        ret->stamp = stamp;
    return ret;
}

/**
 * xsltLoadStyleDocument:
 * @style: an XSLT style sheet
 * @URI:  the computed URI of the document
 *
 * Try to load a stylesheet document within the XSLT transformation context
 *
 * Returns the new xsltDocumentPtr or NULL in case of error
 */
xsltDocumentPtr
xsltLoadStyleDocument (xsltStylesheetPtr style, const xmlChar *URI)
{
    xsltDocumentPtr ret;
    xmlDocPtr doc;
    xsltSecurityPrefsPtr sec;

    if (style == NULL || URI == NULL)
        return NULL;

    /*
     * Security framework check
     */
    sec = xsltGetDefaultSecurityPrefs();
    if (sec != NULL) {
        int res;

        res = xsltCheckRead(sec, NULL, URI);
        if (res <= 0) {
            if (res == 0)
                xsltTransformError(
                    NULL, NULL, NULL,
                    "xsltLoadStyleDocument: read rights for %s denied\n", URI);
            return NULL;
        }
    }

    /*
     * Walk the context list to find the document if preparsed
     */
    ret = style->docList;
    while (ret != NULL) {
        if (ret->doc != NULL && xmlDocGetURL(ret->doc) != NULL
            && xmlStrEqual(xmlDocGetURL(ret->doc), URI))
            return ret;
        ret = ret->next;
    }

    doc = xsltDocDefaultLoader(URI, style->dict, XSLT_PARSE_OPTIONS,
                               (void *) style, XSLT_LOAD_STYLESHEET);
    if (doc == NULL)
        return NULL;

    ret = xsltNewStyleDocument(style, doc);
    if (ret == NULL)
        xmlFreeDoc(doc);
    return ret;
}

/**
 * xsltFindDocument:
 * @ctxt: an XSLT transformation context
 * @doc: a parsed XML document
 *
 * Try to find a document within the XSLT transformation context.
 * This will not find document infos for temporary
 * Result Tree Fragments.
 *
 * Returns the desired xsltDocumentPtr or NULL in case of error
 */
xsltDocumentPtr
xsltFindDocument (xsltTransformContextPtr ctxt, xmlDocPtr doc)
{
    xsltDocumentPtr ret;

    if (ctxt == NULL || doc == NULL)
        return NULL;

    /*
     * Walk the context list to find the document
     */
    ret = ctxt->docList;
    while (ret != NULL) {
        if (ret->doc == doc)
            return ret;
        ret = ret->next;
    }
    if (doc == ctxt->style->doc)
        return ctxt->document;
    return NULL;
}
