/*
 * $Id$
 *
 * Copyright (c) 2005-2025, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 */

#include <sys/types.h>
#include <stdio.h>
#include <unistd.h>
#include <string.h>
#include <sys/time.h>
#include <stdlib.h>
#include <time.h>

#include <sys/queue.h>

#include <libxml/xpathInternals.h>
#include <libxml/parser.h>
#include <libxml/tree.h>
#include <libxml/xmlsave.h>

#include <libslax/slaxconfig.h>

#include <libslax/xmlsoft.h>
#include <libxslt/extensions.h>
#include <libslax/slaxdata.h>
#include <libslax/slaxdyn.h>
#include <libslax/slaxext.h>
#include <libslax/slaxio.h>
#include <libslax/slaxinternals.h>
#include <libpsu/psucommon.h>
#include <libpsu/psulog.h>

#include "jsonlexer.h"
#include "jsonwriter.h"

#define XML_FULL_NS "http://xml.libslax.org/xutil"

#define ELT_TYPES	"types"
#define ELT_ROOT	"root"
#define ELT_CLEAN_NAMES	"clean-names"
#define VAL_NO		"no"
#define VAL_YES		"yes"

/*
 * Parse a string into an XML hierarchy:
 *     var $xml = xutil:string-to-xml($string);
 * Multiple strings can be passed in and they are automatically concatenated:
 *     var $xml = xutil:string-to-xml($string1, $string2, $string3);
 */
static void
extXutilStringToXml (xmlXPathParserContext *ctxt, int nargs)
{
    xmlXPathObjectPtr ret = NULL;
    xmlDocPtr xmlp = NULL;
    xmlDocPtr container = NULL;
    xmlNodePtr childp;
    xmlChar *strstack[nargs];	/* Stack for strings */
    int ndx;
    int bufsiz;
    char *buf;

    bzero(strstack, sizeof(strstack));
    for (ndx = nargs - 1; ndx >= 0; ndx--) {
	strstack[ndx] = xmlXPathPopString(ctxt);
    }

    for (bufsiz = 0, ndx = 0; ndx < nargs; ndx++)
	if (strstack[ndx])
	    bufsiz += xmlStrlen(strstack[ndx]);

    buf = alloca(bufsiz + 1);
    buf[bufsiz] = '\0';
    for (bufsiz = 0, ndx = 0; ndx < nargs; ndx++) {
	if (strstack[ndx]) {
	    int len = xmlStrlen(strstack[ndx]);
	    memcpy(buf + bufsiz, strstack[ndx], len);
	    bufsiz += len;
	}
    }

    /* buf now has the complete string */
    xmlp = xmlReadMemory(buf, bufsiz, "raw_data", NULL, XML_PARSE_NOENT);
    if (xmlp == NULL)
	goto bail;

    ret = xmlXPathNewNodeSet(NULL);
    if (ret == NULL)
	goto bail;

    /* Fake an RVT to hold the output of the template */
    container = slaxMakeRtf(ctxt);
    if (container == NULL)
	goto bail;

    /*
     * XXX There should be a way to read the xml input directly
     * into the RTF container.  Lacking that, we copy it.
     */
    childp = xmlDocGetRootElement(xmlp);
    if (childp) {
	xmlNodePtr newp = xmlDocCopyNode(childp, container, 1);
	if (newp) {
	    newp = slaxAddChild(xmlDocAsNode(container), newp);
	    if (newp)
		xmlXPathNodeSetAdd(xmlXPathObjectGetNodesetval(ret), newp);
	}
    }

bail:
    if (ret != NULL)
	valuePush(ctxt, ret);
    else
	valuePush(ctxt, xmlXPathNewNodeSet(NULL));

    if (xmlp)
	xmlFreeDoc(xmlp);

    for (ndx = nargs - 1; ndx >= 0; ndx--) {
	if (strstack[ndx])
	    xmlFree(strstack[ndx]);
    }
}

/*
 * Callback from the libxml2 IO mechanism to build the output string
 */
static int
extXutilRawwriteCallback (void *opaque, const char *buf, int len)
{
    slax_data_list_t *listp = opaque;

    if (listp == NULL)
	return 0;

    slaxDataListAddLen(listp, buf, len);

    return len;
}

/*
 * Encode an XML hierarchy into a string:
 *     var $string = xutil:xml-to-string($xml);
 * Multiple XML hierarchies can be passed in:
 *     var $string = xutil:xml-to-string($xml1, $xml2, $xml3);
 */
static void
extXutilXmlToString (xmlXPathParserContext *ctxt, int nargs)
{
    xmlSaveCtxtPtr handle;
    slax_data_list_t list;
    slax_data_node_t *dnp;
    xmlXPathObjectPtr xop;
    xmlXPathObjectPtr objstack[nargs];	/* Stack for objects */
    int ndx;
    char *buf;
    int bufsiz;
    int hit = 0;

    slaxDataListInit(&list);

    bzero(objstack, sizeof(objstack));
    for (ndx = nargs - 1; ndx >= 0; ndx--) {
	objstack[ndx] = valuePop(ctxt);
	if (objstack[ndx])
	    hit += 1;
    }

    /* If the args are empty, let's get out now */
    if (hit == 0) {
	xmlXPathReturnEmptyString(ctxt);
	return;
    }

    /* We make a custom IO handler to save content into a list of strings */
    handle = xmlSaveToIO(extXutilRawwriteCallback, NULL, &list, NULL,
                 XML_SAVE_FORMAT | XML_SAVE_NO_DECL | XML_SAVE_NO_XHTML);
    if (handle == NULL) {
	xmlXPathReturnEmptyString(ctxt);
	goto bail;
    }

    for (ndx = 0; ndx < nargs; ndx++) {
	xop = objstack[ndx];
	if (xop == NULL)
	    continue;

	if (xmlXPathObjectGetNodesetval(xop)) {
	    xmlNodeSetPtr tab = xmlXPathObjectGetNodesetval(xop);
	    int i;
	    for (i = 0; i < xmlNodeSetGetNodeNr(tab); i++) {
		xmlNodePtr node = xmlNodeSetGetNodeEntry(tab, i);

		xmlSaveTree(handle, node);
		xmlSaveFlush(handle);
	    }
	}
    }

    xmlSaveClose(handle);	/* This frees is also */

    /* Now we turn the saved data from a linked list into a single string */
    bufsiz = 0;
    SLAXDATALIST_FOREACH(dnp, &list) {
	bufsiz += dnp->dn_len;
    }

    /* If the objects are empty, let's get out now */
    if (bufsiz == 0) {
	xmlXPathReturnEmptyString(ctxt);
	goto bail;
    }

    buf = xmlMalloc(bufsiz + 1);
    if (buf == NULL) {
	xmlXPathReturnEmptyString(ctxt);
	goto bail;
    }
	
    bufsiz = 0;
    SLAXDATALIST_FOREACH(dnp, &list) {
	memcpy(buf + bufsiz, dnp->dn_data, dnp->dn_len);
	bufsiz += dnp->dn_len;
    }
    buf[bufsiz] = '\0';

    valuePush(ctxt, xmlXPathWrapCString(buf));

 bail:
    slaxDataListClean(&list);

    for (ndx = 0; ndx < nargs; ndx++)
	xmlXPathFreeObject(objstack[ndx]);
}

/*
 * Callback from the libxml2 IO mechanism to build the output string
 */
static int
extXutilWriteCallback (void *opaque, const char *fmt, ...)
{
    slax_data_list_t *listp = opaque;
    char buf[BUFSIZ];
    char *cp = buf;
    size_t len;
    va_list vap;

    if (listp == NULL)
	return 0;

    va_start(vap, fmt);
    len = vsnprintf(buf, sizeof(buf), fmt, vap);
    if (len >= sizeof(buf)) {
	va_end(vap);
	va_start(vap, fmt);
	if (vasprintf(&cp, fmt, vap) < 0 || cp == NULL)
	    return -1;
    }
    va_end(vap);

    slaxDataListAddLen(listp, cp, len);

    if (cp != buf)
	free(cp);   /* Allocated by vasprintf() */

    return len;
}

static void
extXutilXmlToJson (xmlXPathParserContext *ctxt UNUSED, int nargs UNUSED)
{
    int i;
    xmlXPathObject *xop;
    const char *value, *key;
    slax_data_list_t list;
    slax_data_node_t *dnp;
    char *buf;
    int bufsiz;
    unsigned flags = 0;

    if (nargs < 1 || nargs > 2) {
	xmlXPathSetArityError(ctxt);
	return;
    }

    if (nargs == 2) {
	xop = valuePop(ctxt);
	if (!xmlXPathObjectGetNodesetval(xop) || !xmlNodeSetGetNodeNr(xmlXPathObjectGetNodesetval(xop))) {
	    LX_ERR("xml-to-json: invalid second parameter\n");
	    xmlXPathFreeObject(xop);
	    xmlXPathReturnEmptyString(ctxt);
	    return;
	}

	for (i = 0; i < xmlNodeSetGetNodeNr(xmlXPathObjectGetNodesetval(xop)); i++) {
	    xmlNodePtr nop, cop;

	    nop = xmlNodeSetGetNodeEntry(xmlXPathObjectGetNodesetval(xop), i);
	    if (xmlNodeGetChildren(nop) == NULL)
		continue;

	    for (cop = xmlNodeGetChildren(nop); cop; cop = xmlNodeGetNext(cop)) {
		if (xmlNodeGetType(cop) != XML_ELEMENT_NODE)
		    continue;

		key = xmlNodeName(cop);
		if (!key)
		    continue;
		value = xmlNodeValue(cop);
		if (streq(key, ELT_PRETTY)) {
		    flags |= JWF_PRETTY;
		} else if (streq(key, ELT_QUOTES)) {
		    if (streq(value, VAL_OPTIONAL))
			flags |= JWF_OPTIONAL_QUOTES;
		}
	    }
	}

	xmlXPathFreeObject(xop);
    }

    xop = valuePop(ctxt);
    if (!xmlXPathObjectGetNodesetval(xop) || !xmlNodeSetGetNodeNr(xmlXPathObjectGetNodesetval(xop))) {
	LX_ERR("xml-to-json: invalid parameter\n");
	xmlXPathFreeObject(xop);
	xmlXPathReturnEmptyString(ctxt);
	return;
    }

    slaxDataListInit(&list);

    for (i = 0; i < xmlNodeSetGetNodeNr(xmlXPathObjectGetNodesetval(xop)); i++) {
	xmlNodePtr nop;

	nop = xmlNodeSetGetNodeEntry(xmlXPathObjectGetNodesetval(xop), i);
	if (xmlNodeGetType(nop) == XML_DOCUMENT_NODE)
	    nop = xmlNodeGetChildren(nop);
	if (xmlNodeGetType(nop) != XML_ELEMENT_NODE)
	    continue;

	slaxJsonWriteNode(extXutilWriteCallback, &list, nop, flags);
    }

    /* Now we turn the saved data from a linked list into a single string */
    bufsiz = 0;
    SLAXDATALIST_FOREACH(dnp, &list) {
	bufsiz += dnp->dn_len;
    }

    /* If the objects are empty, let's get out now */
    if (bufsiz == 0) {
	xmlXPathReturnEmptyString(ctxt);
	goto bail;
    }

    buf = xmlMalloc(bufsiz + 1);
    if (buf == NULL) {
	xmlXPathReturnEmptyString(ctxt);
	goto bail;
    }
	
    bufsiz = 0;
    SLAXDATALIST_FOREACH(dnp, &list) {
	memcpy(buf + bufsiz, dnp->dn_data, dnp->dn_len);
	bufsiz += dnp->dn_len;
    }
    buf[bufsiz] = '\0';

    valuePush(ctxt, xmlXPathWrapCString(buf));

 bail:
    slaxDataListClean(&list);
    xmlXPathFreeObject(xop);
}

static void
extXutilJsonToXml (xmlXPathParserContext *ctxt UNUSED, int nargs UNUSED)
{
    xmlXPathObjectPtr ret = NULL;
    unsigned flags = 0;
    xmlDocPtr docp = NULL;
    xmlDocPtr container = NULL;
    xmlNodePtr childp;
    int i;
    const char *value, *key;
    char *root_name = NULL;

    if (nargs < 1 || nargs > 2) {
	xmlXPathSetArityError(ctxt);
	return;
    }

    if (nargs == 2) {
	xmlXPathObject *xop = valuePop(ctxt);
	if (!xmlXPathObjectGetNodesetval(xop) || !xmlNodeSetGetNodeNr(xmlXPathObjectGetNodesetval(xop))) {
	    LX_ERR("json-to-xml: invalid second parameter\n");
	    xmlXPathFreeObject(xop);
	    xmlXPathReturnEmptyString(ctxt);
	    return;
	}

	for (i = 0; i < xmlNodeSetGetNodeNr(xmlXPathObjectGetNodesetval(xop)); i++) {
	    xmlNodePtr nop, cop;

	    nop = xmlNodeSetGetNodeEntry(xmlXPathObjectGetNodesetval(xop), i);
	    if (xmlNodeGetChildren(nop) == NULL)
		continue;

	    for (cop = xmlNodeGetChildren(nop); cop; cop = xmlNodeGetNext(cop)) {
		if (xmlNodeGetType(cop) != XML_ELEMENT_NODE)
		    continue;

		key = xmlNodeName(cop);
		if (!key)
		    continue;
		value = xmlNodeValue(cop);
		if (streq(key, ELT_TYPES)) {
		    if (streq(value, VAL_NO))
			flags |= SDF_NO_TYPES;
		} else if (streq(key, ELT_ROOT)) {
		    root_name = xmlStrdup2(value);
		} else if (streq(key, ELT_CLEAN_NAMES)) {
		    if (streq(value, VAL_YES))
			flags |= SDF_CLEAN_NAMES;
		}
	    }
	}

	xmlXPathFreeObject(xop);
    }

    char *json = (char *) xmlXPathPopString(ctxt);
    if (json == NULL)
	goto bail;

    docp = slaxJsonDataToXml(json, root_name, flags);
    if (docp == NULL)
	goto bail;
    
    ret = xmlXPathNewNodeSet(NULL);
    if (ret == NULL)
	goto bail;

    /* Fake an RVT to hold the output of the template */
    container = slaxMakeRtf(ctxt);
    if (container == NULL)
	goto bail;

    /*
     * XXX There should be a way to read the xml input directly
     * into the RTF container.  Lacking that, we copy it.
     */
    childp = xmlDocGetRootElement(docp);
    xmlNodePtr newp = xmlDocCopyNode(childp, container, 1);
    if (newp) {
	newp = slaxAddChild(xmlDocAsNode(container), newp);
	if (newp)
	    xmlXPathNodeSetAdd(xmlXPathObjectGetNodesetval(ret), newp);
    }

bail:
    if (root_name != NULL)
	xmlFree(root_name);

    if (ret != NULL)
	valuePush(ctxt, ret);
    else
	valuePush(ctxt, xmlXPathNewNodeSet(NULL));

    xmlFreeAndEasy(json);
    if (docp)
	xmlFreeDoc(docp);
}


/*
 * Implement slax-to-xml:
 *
 *     node slax:slax-to-xml(string);
 * where:
 * - string is a hierarchy of SLAX data
 */
static void
extXutilSlaxToXml (xmlXPathParserContext *ctxt, int nargs)
{
    if (nargs != 1) {
	xmlXPathSetArityError(ctxt);
	return;
    }
   
    char *str = (char *) xmlXPathPopString(ctxt);

    if (str == 0) {
	xmlXPathReturnEmptyString(ctxt);
	return;
    }
    
    /* slaxLoadBuffer owns and frees "str" */
    xmlDocPtr docp = slaxLoadBuffer("slax-to-xml", str, NULL, TRUE);

    xmlXPathObjectPtr ret = xmlXPathNewNodeSet(NULL);
    if (ret == NULL) {
	xmlFreeDoc(docp);
	return;
    }

    /*
     * The parsed document belongs to no one, so copy its top node
     * into an RTF the transform context will free, then drop it.
     */
    xmlNodePtr nodep = docp ? xmlDocGetChildren(docp) : NULL;
    xmlDocPtr container = nodep ? slaxMakeRtf(ctxt) : NULL;
    if (container) {
	xmlNodePtr newp = xmlDocCopyNode(nodep, container, 1);
	if (newp) {
	    newp = slaxAddChild(xmlDocAsNode(container), newp);
	    if (newp)
		xmlXPathNodeSetAdd(xmlXPathObjectGetNodesetval(ret), newp);
	}
    }

    xmlFreeDoc(docp);
    valuePush(ctxt, ret);
}

/*
 * Implement xml-to-slax:
 *
 *     string slax:xml-to-slax(node, version?);
 * where:
 * - node is a hierarchy of XML data
 * - "version" is a version string (e.g. "1.3"), similar to --write-version
 */
static void
extXutilXmlToSlax (xmlXPathParserContext *ctxt UNUSED, int nargs UNUSED)
{
    int i;
    slax_printf_buffer_t pb;
    int done = FALSE;

    bzero(&pb, sizeof(pb));

    if (nargs < 1 || nargs > 2) {
	xmlXPathSetArityError(ctxt);
	return;
    }

    char *version = NULL;

    if (nargs == 2)
	version = (char *) xmlXPathPopString(ctxt);

    xmlXPathObjectPtr xop = valuePop(ctxt);
    if (xop == NULL)
	return;

    if (xmlXPathObjectGetNodesetval(xop)) {
	xmlNodeSetPtr tab = xmlXPathObjectGetNodesetval(xop);

	for (i = 0; !done && i < xmlNodeSetGetNodeNr(tab); i++) {
	    xmlNodePtr nodep = xmlNodeSetGetNodeEntry(tab, i);

	    if (xmlNodeGetType(nodep) == XML_DOCUMENT_NODE) {
		if (slaxWriteDoc(slaxExtPrintWriter, &pb, xmlNodeAsDoc(nodep),
				 TRUE, version) == 0)
		    done = TRUE;

	    } else {
		if (slaxWriteNode(slaxExtPrintWriter, &pb, nodep,
				  version) == 0)
		    done = TRUE;
	    }
	}
    }

    xmlXPathFreeObject(xop);
    xmlFreeAndEasy(version);
    xmlXPathReturnString(ctxt, (xmlChar *) pb.pb_buf);
}

/*
 * Adjust the max call depth, the limit of recursion in libxml2:
 *     expr xutil:max-call-depth(5000);
 */
static void
extXutilMaxCallDepth (xmlXPathParserContext *ctxt, int nargs)
{
    int value;

    if (nargs == 0) {
	xmlXPathReturnNumber(ctxt, xsltGetMaxDepth());
	return;
    }

    value = xmlXPathPopNumber(ctxt);
    if (xmlXPathCheckError(ctxt))
	return;

    if (value > 0) {
#if LIBXSLT_VERSION >= 10127
	xsltTransformContextPtr tctxt;

	/* Set the value for _our_ transform context */
	tctxt = xsltXPathGetTransformContext(ctxt);
	if (tctxt)
	    xsltTransformContextSetMaxTemplateDepth(tctxt, value);
#endif /* LIBXSLT_VERSION >= 10127 */

	/* Set the value globally */
	xsltSetMaxDepth(value);
    } else {
        LX_ERR("xutil:max-call-depth invalid parameter\n");
        return;
    }

    xmlXPathReturnEmptyString(ctxt);
}

/*
 * EXSLT says:
 *
 *    The set:difference function returns the difference between two
 *    node sets - those nodes that are in the node set passed as the
 *    first argument that are not in the node set passed as the second
 *    argument.
 *
 * But this turns out to be mostly useless, since we don't care about
 * the _specific_ nodes, but the contents of the nodes.  So we make
 * our own set functions, tucked away in the xutil extension library.
 */

static int
extXutilSetsCheckOneValue (xmlNodePtr nop, xmlXPathObjectPtr xop)
{
    slaxLog("extXutilSetsCheckOneValue: %p %p", nop, xop);

    if (xmlNodeGetType(nop) != XML_ELEMENT_NODE)
	return FALSE;

    xmlNodePtr cop = xmlNodeGetChildren(nop);
    if (cop == NULL || xmlNodeGetPrev(cop) != NULL
	|| xmlNodeGetNext(cop) != NULL || xmlNodeGetContentRaw(cop) == NULL
	|| xmlNodeGetType(cop) != XML_TEXT_NODE)
	return FALSE;

    const char *cp = (const char *) xmlNodeGetContentRaw(cop);
    char buf[64];

    switch (xmlXPathObjectGetType(xop)) {
    case XPATH_BOOLEAN:
	return streq(cp, xmlXPathObjectGetFloatval(xop) ? "true" : "false");

    case XPATH_NUMBER:
	snprintf(buf, sizeof(buf), "%ld", (long) xmlXPathObjectGetFloatval(xop));
	return streq(cp, buf);

    case XPATH_STRING:
	return streq(cp, (const char *) xmlXPathObjectGetStringval(xop));

    default:
	return FALSE;
    }
}

static int
extXutilEqual (const xmlChar *a1, const xmlChar *a2)
{
    const char *s1 = (const char *) a1;
    const char *s2 = (const char *) a2;
 
    if (s1) {
	if (s2) {
	    if (!streq(s1, s2))
		return FALSE;
	} else
	    return FALSE;	/* s1 && !s2 */

    } else if (s2)
	return FALSE;		/* !s1 && s2 */

    return TRUE;
}

static int
extXutilIsWsNode (xmlNodePtr nop)
{
    if (nop == NULL || xmlNodeGetType(nop) != XML_TEXT_NODE)
	return FALSE;

    /* Detect the case where we're the only text node of an element */
    if (xmlNodeGetNext(nop) == NULL) {
	if (xmlNodeGetPrev(nop) == NULL)
	    return FALSE;	/* A text node that is the only child */

	xmlElementType type = xmlNodeGetType(xmlNodeGetPrev(nop));
	if (type != XML_ELEMENT_NODE)
	    return FALSE;	/* Only ns/attr/etc in front of us */
    }

    const char *cp = (const char *) xmlNodeGetContentRaw(nop);
    if (cp == NULL)
	return FALSE;

    for ( ; *cp; cp++)
	if (!isspace((int) *cp))
	    return FALSE;	/* Found a non-whitespace character */

    return TRUE;		/* Meets all our criteria */
}

static xmlNodePtr
extXutilSkipWs (xmlNodePtr nop, int ignore_ws)
{
    if (!ignore_ws)
	return nop;

    while (nop) {
	if (!extXutilIsWsNode(nop))
	    break;

	nop = xmlNodeGetNext(nop);
    }

    return nop;
}

static int
extXutilSetsCheckOneNode (xmlNodePtr n1, xmlNodePtr n2, int ignore_ws)
{
    slaxLog("extXutilSetsCheckOneNode: %p %p %d", n1, n2, ignore_ws);

    if (xmlNodeGetType(n1) != xmlNodeGetType(n2))
	return FALSE;

    if (!extXutilEqual(xmlNodeGetName(n1), xmlNodeGetName(n2)))
	return FALSE;

    switch (xmlNodeGetType(n1)) {
    case XML_TEXT_NODE:
    case XML_CDATA_SECTION_NODE:
    case XML_COMMENT_NODE:
    case XML_PI_NODE:
	if (!extXutilEqual(xmlNodeGetContentRaw(n1),
			   xmlNodeGetContentRaw(n2)))
	    return FALSE;
	break;

    default:
	break;
    }

    if ((xmlNodeGetNs(n1) == NULL) != (xmlNodeGetNs(n2) == NULL))
	return FALSE;

    /* An attribute's value is its children, like an element's content */
    if (xmlNodeGetType(n1) == XML_ELEMENT_NODE
	    || xmlNodeGetType(n1) == XML_ATTRIBUTE_NODE) {
	if (xmlNodeGetNs(n1)
	    && !extXutilEqual(xmlNsGetHref(xmlNodeGetNs(n1)), xmlNsGetHref(xmlNodeGetNs(n2))))
	    return FALSE;

	if ((xmlNodeGetChildren(n1) == NULL) != (xmlNodeGetChildren(n2) == NULL))
	    return FALSE;

	if (xmlNodeGetChildren(n1)) {
	    xmlNodePtr c1 = extXutilSkipWs(xmlNodeGetChildren(n1), ignore_ws);
	    xmlNodePtr c2 = extXutilSkipWs(xmlNodeGetChildren(n2), ignore_ws);

	    for ( ; c1 && c2; ) {
		if (!extXutilSetsCheckOneNode(c1, c2, ignore_ws))
		    return FALSE;

		c1 = extXutilSkipWs(xmlNodeGetNext(c1), ignore_ws);
		c2 = extXutilSkipWs(xmlNodeGetNext(c2), ignore_ws);
	    }

	    if (c1 != c2)	/* Leftover on one side or the other */
		return FALSE;
	}
    }

    return TRUE;
}

static int
extXutilSetsCheckNode (xmlNodeSet *results, xmlNodePtr nop,
		       xmlXPathObjectPtr *list, int count, int common)
{
    slaxLog("extXutilSetsCheckNode: %p %p %p %d %d",
	       results, nop, list, count, common);

    xmlXPathObjectPtr xop;
    xmlNodeSetPtr tab;
    int i;
    int match = FALSE;

    for (int ndx = 0; ndx < count; ndx++) {
	xop = list[ndx];

	switch (xmlXPathObjectGetType(xop)) {
	case XPATH_NODESET:
	case XPATH_XSLT_TREE:
	    if (xmlXPathObjectGetNodesetval(xop) == NULL)
		break;

	    /*
	     * A node here might be the root of a value tree (RTF),
	     * regardless of whether XPath's node-set/RTF type split
	     * is in effect (see xmlXPathSetRtfType()); check that
	     * structurally, and if so, compare its children, not
	     * the root itself.
	     */
	    tab = xmlXPathObjectGetNodesetval(xop);
	    for (i = 0; i < xmlNodeSetGetNodeNr(tab); i++) {
		xmlNode *cop = xmlNodeSetGetNodeEntry(tab, i);

		if (xsltIsResultTreeFragment(cop)) {
		    xmlNode *gop;
		    for (gop = xmlNodeGetChildren(cop); gop; gop = xmlNodeGetNext(gop)) {
			match = extXutilSetsCheckOneNode(nop, gop, TRUE);
			if (match)
			    break;
		    }
		} else {
		    match = extXutilSetsCheckOneNode(nop, cop, TRUE);
		}

		if (match)
		    break;
	    }

	    break;

	case XPATH_BOOLEAN:
	case XPATH_NUMBER:
	case XPATH_STRING:
	    match = extXutilSetsCheckOneValue(nop, xop);
	    break;

	default:
	    continue;
	}

	slaxLog("extXutilSetsCheckNode: inner %d %d",
		   common, match);

	if (match)
	    break;
    }

    slaxLog("extXutilSetsCheckNode: %d %d -> %d",
	       common, match, (!common == !match) ? 1 : 0);

    if (!common == !match)
	xmlXPathNodeSetAdd(results, nop);

    return 0;
}

/*
 * common: return the set of nodes that appear in all node sets.
 *
 *    node-set xutil:common(ns1, ns2, ...)
 */
static void
extXutilCheck (xmlXPathParserContext *ctxt, int nargs, int common)
{
    if (nargs < 2) {
	xmlXPathSetArityError(ctxt);
	return;
    }

    xmlXPathObjectPtr objstack[nargs];	/* Stack for objects */
    xmlXPathObjectPtr xop;
    int ndx;

    bzero(objstack, sizeof(objstack));
    int count = 0;
    for (ndx = nargs - 2; ndx >= 0; ndx--) {
	xop = valuePop(ctxt);
	if (xop == NULL)
	    continue;
	objstack[ndx] = xop;
	count += 1;
    }

    xmlNodeSet *results = xmlXPathNodeSetCreate(NULL);
    xmlNodeSetPtr tab;
    int i;

    /* First argument (last popped) is the 'base' we compare against */
    xmlXPathObjectPtr base = valuePop(ctxt);

    switch (xmlXPathObjectGetType(base)) {
    case XPATH_NODESET:
    case XPATH_XSLT_TREE:
	if (xmlXPathObjectGetNodesetval(base) == NULL)
	    break;

	/*
	 * A node here might be the root of a value tree (RTF),
	 * regardless of whether XPath's node-set/RTF type split is
	 * in effect (see xmlXPathSetRtfType()); check that
	 * structurally, and if so, use its children, not the root
	 * itself.
	 */
	tab = xmlXPathObjectGetNodesetval(base);
	for (i = 0; i < xmlNodeSetGetNodeNr(tab); i++) {
	    xmlNode *nop =  xmlNodeSetGetNodeEntry(tab, i);

	    if (xsltIsResultTreeFragment(nop)) {
		xmlNode *cop;
		for (cop = xmlNodeGetChildren(nop); cop; cop = xmlNodeGetNext(cop)) {
		    extXutilSetsCheckNode(results, cop, objstack, count, common);
		}
	    } else {
		extXutilSetsCheckNode(results, nop, objstack, count, common);
	    }
	}
	break;

    default:
	break;
    }

    /* The result nodes live in their documents, not in these objects */
    xmlXPathFreeObject(base);
    for (ndx = 0; ndx < nargs - 1; ndx++)
	xmlXPathFreeObject(objstack[ndx]);

    /* Wrap up our nodeset and return it */
    valuePush(ctxt, xmlXPathWrapNodeSet(results));
}

/*
 * common: return the set of nodes that appear in all node sets.
 *
 *    node-set xutil:common(ns1, ns2, ...)
 */
static void
extXutilCommon (xmlXPathParserContext *ctxt, int nargs)
{
    extXutilCheck(ctxt, nargs, TRUE);
}

/*
 * distinct: return the set of nodes that appear in the first
 * node sets that do not appear in the other nodesets.
 *
 *    node-set xutil:distinct(base, ns2, ...)
 */
static void
extXutilDistinct (xmlXPathParserContext *ctxt, int nargs)
{
    extXutilCheck(ctxt, nargs, FALSE);
}

/*
 * Return the first node of a popped argument's node-set, or NULL if
 * it has none. Frees xop either way.
 */
static xmlNodePtr
extXutilFirstNode (xmlXPathObjectPtr xop)
{
    xmlNodeSetPtr tab = xmlXPathObjectGetNodesetval(xop);
    xmlNodePtr nop = (tab != NULL && xmlNodeSetGetNodeNr(tab) > 0)
        ? xmlNodeSetGetNodeEntry(tab, 0) : NULL;

    xmlXPathFreeObject(xop);

    return nop;
}

/*
 * Name for an xmlDataType value, as used by node-type()/
 * set-node-type(); "" for XML_DATA_TYPE_NONE and anything else
 * unrecognized.
 */
static const char *
extXutilDataTypeName (unsigned char data_type)
{
    switch (data_type) {
    case XML_DATA_TYPE_STRING:
        return "string";
    case XML_DATA_TYPE_INT64:
        return "int64";
    case XML_DATA_TYPE_UINT64:
        return "uint64";
    case XML_DATA_TYPE_DOUBLE:
        return "double";
    case XML_DATA_TYPE_BOOLEAN:
        return "boolean";
    default:
        return "";
    }
}

/*
 * Reverse of extXutilDataTypeName(): the xmlDataType for a name, or
 * -1 if name isn't one of the recognized ones. "" (or NULL) maps to
 * XML_DATA_TYPE_NONE, the reset value -- handled directly, since
 * streq() assumes a non-empty first character on both sides.
 */
static int
extXutilDataTypeByName (const char *name)
{
    if (name == NULL || name[0] == '\0')
        return XML_DATA_TYPE_NONE;

    if (streq(name, "string"))
        return XML_DATA_TYPE_STRING;
    if (streq(name, "int64"))
        return XML_DATA_TYPE_INT64;
    if (streq(name, "uint64"))
        return XML_DATA_TYPE_UINT64;
    if (streq(name, "double"))
        return XML_DATA_TYPE_DOUBLE;
    if (streq(name, "boolean"))
        return XML_DATA_TYPE_BOOLEAN;

    return -1;
}

/*
 * node-type: report the in-memory data-type tag that xsltValueOf()/
 * xsltCopyOf() (or set-node-type(), below) recorded for a node's
 * content. "" means no tag was ever recorded.
 *
 *    string xutil:node-type($node)
 */
static void
extXutilNodeType (xmlXPathParserContext *ctxt, int nargs)
{
    xmlNodePtr nop;

    if (nargs != 1) {
        xmlXPathSetArityError(ctxt);
        return;
    }

    nop = extXutilFirstNode(valuePop(ctxt));
    if (nop == NULL) {
        LX_ERR("xutil:node-type: invalid parameter\n");
        xmlXPathReturnEmptyString(ctxt);
        return;
    }

    xmlXPathReturnString(ctxt, xmlStrdup(
        (const xmlChar *) extXutilDataTypeName(xmlNodeGetDataType(nop))));
}

/*
 * set-node-type: set the in-memory data-type tag on a node directly,
 * for code that computes a value some other way (e.g. string
 * concatenation known to be numeric) and wants it to serialize
 * accordingly. An unrecognized $data-type is an error; "" resets the
 * tag to unset.
 *
 *    xutil:set-node-type($node, $data-type)
 */
static void
extXutilSetNodeType (xmlXPathParserContext *ctxt, int nargs)
{
    xmlXPathObjectPtr type_xop;
    xmlNodePtr nop;
    xmlChar *name;
    int data_type;

    if (nargs != 2) {
        xmlXPathSetArityError(ctxt);
        return;
    }

    type_xop = valuePop(ctxt);
    name = xmlXPathCastToString(type_xop);
    xmlXPathFreeObject(type_xop);

    nop = extXutilFirstNode(valuePop(ctxt));

    if (nop == NULL) {
        LX_ERR("xutil:set-node-type: invalid first parameter\n");
        xmlFree(name);
        xmlXPathReturnEmptyString(ctxt);
        return;
    }

    data_type = extXutilDataTypeByName((const char *) name);
    xmlFree(name);

    if (data_type < 0) {
        LX_ERR("xutil:set-node-type: invalid data-type parameter\n");
        xmlXPathReturnEmptyString(ctxt);
        return;
    }

    xmlNodeSetDataType(nop, data_type);
    xmlXPathReturnEmptyString(ctxt);
}

slax_function_table_t slaxXutilTable[] = {
    {
	"xml-to-string", extXutilXmlToString,
	"Encodes XML hierarchies as text strings",
	"(xml-data)", XPATH_STRING, -1, -1,
    },
    {
	"string-to-xml", extXutilStringToXml,
	"Decodes data from strings into XML nodes",
	"(string)", XPATH_XSLT_TREE, -1, -1,
    },
    {
	"xml-to-json", extXutilXmlToJson,
	"Encodes XML hierarchies as JSON data",
	"(xml-data)", XPATH_STRING, -1, -1,
    },
    {
	"json-to-xml", extXutilJsonToXml,
	"Decodes data from JSON into XML nodes",
	"(string)", XPATH_XSLT_TREE, -1, -1,
    },
    {
	"max-call-depth", extXutilMaxCallDepth,
	"Sets the maximum call depth for recursion in the XSLT engine",
	"(call-depth)", XPATH_UNDEFINED, -1, -1,
    },
    {
	"xml-to-slax", extXutilXmlToSlax,
	"Converts an XML hierarchy into a string of SLAX syntax",
	"(data, version-string)", XPATH_STRING, -1, -1,
    },
    {
	"slax-to-xml", extXutilSlaxToXml,
	"Converts a string containing a SLAX hierarchy into an XML hierarchy",
	"(string)", XPATH_STRING, -1, -1,
    },
    {
	"common", extXutilCommon,
	"Return the nodes in the first nodeset that appear in any others",
	"(ns1, ns2, ...)", XPATH_NODESET, -1, -1,
    },
    {
	"distinct", extXutilDistinct,
	"Return the nodes that appear only in the first nodeset",
	"(ns1, ns2, ...)", XPATH_NODESET, -1, -1,
    },
    {
	"node-type", extXutilNodeType,
	"Returns the in-memory data-type tag recorded for a node's value",
	"(node)", XPATH_STRING, -1, -1,
    },
    {
	"set-node-type", extXutilSetNodeType,
	"Sets the in-memory data-type tag on a node directly",
	"(node, data-type)", XPATH_STRING, -1, -1,
    },
    { NULL, NULL, NULL, NULL, XPATH_UNDEFINED, 0, 0 }
};

SLAX_DYN_FUNC(slaxDynLibInit)
{
    arg->da_functions = slaxXutilTable; /* Fill in our function table */

    return SLAX_DYN_VERSION;
}
