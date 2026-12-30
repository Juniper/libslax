/*
 * dynamic.c: Implementation of the EXSLT -- Dynamic module
 *
 * References:
 *   http://www.exslt.org/dyn/dyn.html
 *
 * See Copyright for the status of this software.
 *
 * Authors:
 *   Mark Vakoc <mark_vakoc@jdedwards.com>
 *   Thomas Broyer <tbroyer@ltgt.net>
 *
 * TODO:
 * elements:
 * functions:
 *    closure
 */

#define IN_LIBEXSLT
#include "libexslt/libexslt.h"

#include <math.h>

#include <libxml/tree.h>
#include <libxml/xpath.h>
#include <libxml/xpathInternals.h>

#include <libxslt/xsltutils.h>
#include <libxslt/xsltInternals.h>
#include <libxslt/extensions.h>
#include <libxslt/transform.h>

#include "exslt.h"

/**
 * exsltDynEvaluateFunction:
 * @ctxt:  an XPath parser context
 * @nargs:  the number of arguments
 *
 * Evaluates the string as an XPath expression and returns the result
 * value, which may be a boolean, number, string, node set, result tree
 * fragment or external object.
 */

static void
exsltDynEvaluateFunction (xmlXPathParserContextPtr ctxt, int nargs)
{
    xmlChar *str = NULL;
    xmlXPathObjectPtr ret = NULL;

    if (ctxt == NULL)
        return;
    if (nargs != 1) {
        xsltPrintErrorContext(xsltXPathGetTransformContext(ctxt), NULL, NULL);
        xsltGenericError(xsltGenericErrorContext,
                         "dyn:evalute() : invalid number of args %d\n", nargs);
        xmlXPathParserContextSetError(ctxt, XPATH_INVALID_ARITY);
        return;
    }
    str = xmlXPathPopString(ctxt);
    /* return an empty node-set if an empty string is passed in */
    if (!str || !xmlStrlen(str)) {
        if (str)
            xmlFree(str);
        valuePush(ctxt, xmlXPathNewNodeSet(NULL));
        return;
    }
#if LIBXML_VERSION >= 20911
    /*
         * Recursive evaluation can grow the call stack quickly.
         */
    xmlXPathContextSetDepth(
        xmlXPathParserContextGetContext(ctxt),
        xmlXPathContextGetDepth(xmlXPathParserContextGetContext(ctxt)) + 5);
#endif
    xmlResetLastError();
    ret = xmlXPathEval(str, xmlXPathParserContextGetContext(ctxt));
#if LIBXML_VERSION >= 20911
    xmlXPathContextSetDepth(
        xmlXPathParserContextGetContext(ctxt),
        xmlXPathContextGetDepth(xmlXPathParserContextGetContext(ctxt)) - 5);
#endif
    if (ret)
        valuePush(ctxt, ret);
    else {
        xsltTransformContextPtr tctxt = xsltXPathGetTransformContext(ctxt);
        const char *note = xsltLastXPathErrorMessage();
        char errbuf[256];

        snprintf(errbuf, sizeof(errbuf),
                 "dyn:evaluate(): unable to evaluate expression '%s'", str);

        /*
         * dyn:evaluate() gracefully degrades to an empty node-set on
         * failure, per the EXSLT spec, rather than aborting the
         * transform -- xslRuntimeError() never touches ctxt->state,
         * so reporting this doesn't leave the transform context in an
         * error state the way a raw xsltTransformError() call would.
         */
        xslRuntimeError(
            (tctxt != NULL) ? tctxt->inst : NULL, tctxt, errbuf, note);
        valuePush(ctxt, xmlXPathNewNodeSet(NULL));
    }
    xmlFree(str);
    return;
}

/**
 * exsltDynMapFunction:
 * @ctxt:  an XPath parser context
 * @nargs:  the number of arguments
 *
 * Evaluates the string as an XPath expression and returns the result
 * value, which may be a boolean, number, string, node set, result tree
 * fragment or external object.
 */

static void
exsltDynMapFunction (xmlXPathParserContextPtr ctxt, int nargs)
{
    xmlChar *str = NULL;
    xmlNodeSetPtr nodeset = NULL;
    xsltTransformContextPtr tctxt;
    xmlXPathCompExprPtr comp = NULL;
    xmlXPathObjectPtr ret = NULL;
    xmlDocPtr oldDoc, container = NULL;
    xmlNodePtr oldNode;
    int oldContextSize;
    int oldProximityPosition;
    int i, j;

    if (nargs != 2) {
        xmlXPathSetArityError(ctxt);
        return;
    }
    str = xmlXPathPopString(ctxt);
    if (xmlXPathCheckError(ctxt))
        goto cleanup;

    nodeset = xmlXPathPopNodeSet(ctxt);
    if (xmlXPathCheckError(ctxt))
        goto cleanup;

    ret = xmlXPathNewNodeSet(NULL);
    if (ret == NULL) {
        xsltGenericError(xsltGenericErrorContext,
                         "exsltDynMapFunction: ret == NULL\n");
        goto cleanup;
    }

    tctxt = xsltXPathGetTransformContext(ctxt);
    if (tctxt == NULL) {
        xsltTransformError(xsltXPathGetTransformContext(ctxt), NULL, NULL,
                           "dyn:map : internal error tctxt == NULL\n");
        goto cleanup;
    }

    if (str == NULL || !xmlStrlen(str)
        || !(comp = xmlXPathCtxtCompile(tctxt->xpathCtxt, str)))
        goto cleanup;

    oldDoc = xmlXPathContextGetDoc(xmlXPathParserContextGetContext(ctxt));
    oldNode = xmlXPathContextGetNode(xmlXPathParserContextGetContext(ctxt));
    oldContextSize
        = xmlXPathContextGetContextSize(xmlXPathParserContextGetContext(ctxt));
    oldProximityPosition = xmlXPathContextGetProximityPosition(
        xmlXPathParserContextGetContext(ctxt));

    /**
	 * since we really don't know we're going to be adding node(s)
	 * down the road we create the RVT regardless
	 */
    container = xsltCreateRVT(tctxt);
    if (container == NULL) {
        xsltTransformError(tctxt, NULL, NULL,
                           "dyn:map : internal error container == NULL\n");
        goto cleanup;
    }
    xsltRegisterLocalRVT(tctxt, container);
    if (nodeset && xmlNodeSetGetNodeNr(nodeset) > 0) {
        xmlXPathNodeSetSort(nodeset);
        xmlXPathContextSetContextSize(xmlXPathParserContextGetContext(ctxt),
                                      xmlNodeSetGetNodeNr(nodeset));
        xmlXPathContextSetProximityPosition(
            xmlXPathParserContextGetContext(ctxt), 0);
        for (i = 0; i < xmlNodeSetGetNodeNr(nodeset); i++) {
            xmlXPathObjectPtr subResult = NULL;
            xmlNodePtr cur = xmlNodeSetGetNodeEntry(nodeset, i);

            xmlXPathContextSetProximityPosition(
                xmlXPathParserContextGetContext(ctxt),
                xmlXPathContextGetProximityPosition(
                    xmlXPathParserContextGetContext(ctxt))
                    + 1);
            xmlXPathContextSetNode(xmlXPathParserContextGetContext(ctxt), cur);

            if (xmlNodeGetType(cur) == XML_NAMESPACE_DECL) {
                /*
                * The XPath module sets the owner element of a ns-node on
                * the ns->next field.
                */
                cur = (xmlNodePtr) xmlNsGetNext(xmlNodeAsNs(cur));
                if (cur == NULL
                    || xmlNodeGetType(cur) != XML_ELEMENT_NODE) {
                    xsltGenericError(
                        xsltGenericErrorContext,
                        "Internal error in exsltDynMapFunction: "
                        "Cannot retrieve the doc of a namespace node.\n");
                    continue;
                }
                xmlXPathContextSetDoc(xmlXPathParserContextGetContext(ctxt),
                                      xmlNodeGetDoc(cur));
            } else {
                xmlXPathContextSetDoc(xmlXPathParserContextGetContext(ctxt),
                                      xmlNodeGetDoc(cur));
            }

            xmlResetLastError();
            subResult = xmlXPathCompiledEval(
                comp, xmlXPathParserContextGetContext(ctxt));
            if (subResult == NULL) {
                const char *note = xsltLastXPathErrorMessage();
                char errbuf[256];

                snprintf(errbuf, sizeof(errbuf),
                         "dyn:map(): unable to evaluate expression '%s'",
                         str);

                /*
                 * dyn:map() gracefully degrades (skips this node) on a
                 * sub-expression failure, per the EXSLT spec, rather than
                 * aborting the transform -- xslRuntimeError() never
                 * touches ctxt->state, so this doesn't need to save and
                 * restore it the way a raw xsltTransformError() call would.
                 */
                xslRuntimeError(tctxt->inst, tctxt, errbuf, note);
            } else {
                switch (xmlXPathObjectGetType(subResult)) {
                case XPATH_NODESET:
                    if (xmlXPathObjectGetNodesetval(subResult) != NULL)
                        for (j = 0; j < xmlNodeSetGetNodeNr(
                                        xmlXPathObjectGetNodesetval(subResult));
                             j++)
                            xmlXPathNodeSetAdd(
                                xmlXPathObjectGetNodesetval(ret),
                                xmlNodeSetGetNodeEntry(
                                    xmlXPathObjectGetNodesetval(subResult), j));
                    break;
                case XPATH_BOOLEAN:
                    if (container != NULL) {
                        xmlNodePtr newChildNode = xmlNewTextChild(
                            xmlDocAsNode(container), NULL, xmlCharConstFromChar("boolean"),
                            xmlCharConstFromChar(xmlXPathObjectGetBoolval(subResult)
                                         ? "true"
                                         : ""));
                        if (newChildNode != NULL) {
                            xmlNodeSetNs(newChildNode,
                                         xmlNewNs(newChildNode,
                                                  xmlCharConstFromChar("http://exslt.org/common"),
                                                  xmlCharConstFromChar("exsl")));
                            xmlXPathNodeSetAddUnique(
                                xmlXPathObjectGetNodesetval(ret), newChildNode);
                        }
                    }
                    break;
                case XPATH_NUMBER:
                    if (container != NULL) {
                        xmlChar *val = xmlXPathCastNumberToString(
                            xmlXPathObjectGetFloatval(subResult));
                        xmlNodePtr newChildNode
                            = xmlNewTextChild(xmlDocAsNode(container), NULL,
                                              xmlCharConstFromChar("number"), val);
                        if (val != NULL)
                            xmlFree(val);

                        if (newChildNode != NULL) {
                            xmlNodeSetNs(newChildNode,
                                         xmlNewNs(newChildNode,
                                                  xmlCharConstFromChar("http://exslt.org/common"),
                                                  xmlCharConstFromChar("exsl")));
                            xmlXPathNodeSetAddUnique(
                                xmlXPathObjectGetNodesetval(ret), newChildNode);
                        }
                    }
                    break;
                case XPATH_STRING:
                    if (container != NULL) {
                        xmlNodePtr newChildNode = xmlNewTextChild(
                            xmlDocAsNode(container), NULL, xmlCharConstFromChar("string"),
                            xmlXPathObjectGetStringval(subResult));
                        if (newChildNode != NULL) {
                            xmlNodeSetNs(newChildNode,
                                         xmlNewNs(newChildNode,
                                                  xmlCharConstFromChar("http://exslt.org/common"),
                                                  xmlCharConstFromChar("exsl")));
                            xmlXPathNodeSetAddUnique(
                                xmlXPathObjectGetNodesetval(ret), newChildNode);
                        }
                    }
                    break;
                default:
                    break;
                }
                xmlXPathFreeObject(subResult);
            }
        }
    }
    xmlXPathContextSetDoc(xmlXPathParserContextGetContext(ctxt), oldDoc);
    xmlXPathContextSetNode(xmlXPathParserContextGetContext(ctxt), oldNode);
    xmlXPathContextSetContextSize(xmlXPathParserContextGetContext(ctxt),
                                  oldContextSize);
    xmlXPathContextSetProximityPosition(xmlXPathParserContextGetContext(ctxt),
                                        oldProximityPosition);

cleanup:
    /* restore the xpath context */
    if (comp != NULL)
        xmlXPathFreeCompExpr(comp);
    if (nodeset != NULL)
        xmlXPathFreeNodeSet(nodeset);
    if (str != NULL)
        xmlFree(str);
    valuePush(ctxt, ret);
    return;
}

/**
 * exsltDynMinMaxSumFunction:
 * @ctxt:  an XPath parser context
 * @nargs:  the number of arguments
 * @op:  'n' for dyn:min(), 'x' for dyn:max(), 's' for dyn:sum()
 *
 * Common worker for dyn:min(), dyn:max() and dyn:sum(): evaluates the
 * expression (default ".") against each node of the node-set in turn,
 * casts each result to a number, and reduces those numbers with @op.
 * Returns NaN for an empty node-set, per the EXSLT spec.
 */
static void
exsltDynMinMaxSumFunction (xmlXPathParserContextPtr ctxt, int nargs, int op)
{
    xmlChar *str = NULL;
    xmlNodeSetPtr nodeset = NULL;
    xsltTransformContextPtr tctxt;
    xmlXPathCompExprPtr comp = NULL;
    xmlDocPtr oldDoc;
    xmlNodePtr oldNode;
    int oldContextSize, oldProximityPosition;
    int i, nr;
    double result = 0;

    if (nargs != 1 && nargs != 2) {
        xmlXPathSetArityError(ctxt);
        return;
    }
    if (nargs == 2) {
        str = xmlXPathPopString(ctxt);
        if (xmlXPathCheckError(ctxt))
            goto cleanup;
    }
    nodeset = xmlXPathPopNodeSet(ctxt);
    if (xmlXPathCheckError(ctxt))
        goto cleanup;

    nr = (nodeset != NULL) ? xmlNodeSetGetNodeNr(nodeset) : 0;
    if (nr == 0) {
        xmlXPathReturnNumber(ctxt, NAN);
        goto cleanup;
    }

    tctxt = xsltXPathGetTransformContext(ctxt);
    if (tctxt == NULL) {
        xsltTransformError(xsltXPathGetTransformContext(ctxt), NULL, NULL,
                           "dyn:min/max/sum : internal error tctxt == NULL\n");
        xmlXPathReturnNumber(ctxt, NAN);
        goto cleanup;
    }

    comp = xmlXPathCtxtCompile(
        tctxt->xpathCtxt,
        (str != NULL) ? str : xmlCharConstFromChar("."));
    if (comp == NULL) {
        xmlXPathReturnNumber(ctxt, NAN);
        goto cleanup;
    }

    oldDoc = xmlXPathContextGetDoc(xmlXPathParserContextGetContext(ctxt));
    oldNode = xmlXPathContextGetNode(xmlXPathParserContextGetContext(ctxt));
    oldContextSize
        = xmlXPathContextGetContextSize(xmlXPathParserContextGetContext(ctxt));
    oldProximityPosition = xmlXPathContextGetProximityPosition(
        xmlXPathParserContextGetContext(ctxt));

    xmlXPathNodeSetSort(nodeset);
    xmlXPathContextSetContextSize(xmlXPathParserContextGetContext(ctxt), nr);
    xmlXPathContextSetProximityPosition(xmlXPathParserContextGetContext(ctxt),
                                        0);

    for (i = 0; i < nr; i++) {
        xmlNodePtr cur = xmlNodeSetGetNodeEntry(nodeset, i);
        xmlXPathObjectPtr subResult;
        double val;

        xmlXPathContextSetProximityPosition(
            xmlXPathParserContextGetContext(ctxt),
            xmlXPathContextGetProximityPosition(
                xmlXPathParserContextGetContext(ctxt))
                + 1);

        if (xmlNodeGetType(cur) == XML_NAMESPACE_DECL) {
            /*
            * The XPath module sets the owner element of a ns-node on
            * the ns->next field.
            */
            cur = (xmlNodePtr) xmlNsGetNext(xmlNodeAsNs(cur));
            if (cur == NULL || xmlNodeGetType(cur) != XML_ELEMENT_NODE)
                continue;
        }
        xmlXPathContextSetNode(xmlXPathParserContextGetContext(ctxt), cur);
        xmlXPathContextSetDoc(xmlXPathParserContextGetContext(ctxt),
                              xmlNodeGetDoc(cur));

        xmlResetLastError();
        subResult
            = xmlXPathCompiledEval(comp, xmlXPathParserContextGetContext(ctxt));
        if (subResult == NULL) {
            const char *note = xsltLastXPathErrorMessage();
            char errbuf[256];

            snprintf(errbuf, sizeof(errbuf),
                     "dyn:%s(): unable to evaluate expression '%s'",
                     (op == 'n') ? "min" : (op == 'x') ? "max" : "sum",
                     (str != NULL) ? (const char *) str : ".");

            /*
             * Degrade gracefully (skip this node) on a sub-expression
             * failure, matching dyn:map()'s handling just above.
             */
            xslRuntimeError(tctxt->inst, tctxt, errbuf, note);
            continue;
        }
        val = xmlXPathCastToNumber(subResult);
        xmlXPathFreeObject(subResult);

        if (i == 0)
            result = val;
        else if (op == 'n' && val < result)
            result = val;
        else if (op == 'x' && val > result)
            result = val;
        else if (op == 's')
            result += val;
    }

    xmlXPathContextSetDoc(xmlXPathParserContextGetContext(ctxt), oldDoc);
    xmlXPathContextSetNode(xmlXPathParserContextGetContext(ctxt), oldNode);
    xmlXPathContextSetContextSize(xmlXPathParserContextGetContext(ctxt),
                                  oldContextSize);
    xmlXPathContextSetProximityPosition(xmlXPathParserContextGetContext(ctxt),
                                        oldProximityPosition);

    xmlXPathReturnNumber(ctxt, result);

cleanup:
    if (comp != NULL)
        xmlXPathFreeCompExpr(comp);
    if (nodeset != NULL)
        xmlXPathFreeNodeSet(nodeset);
    if (str != NULL)
        xmlFree(str);
    return;
}

/**
 * exsltDynMinFunction:
 * @ctxt:  an XPath parser context
 * @nargs:  the number of arguments
 *
 * Implements dyn:min(node-set, expression?): the lowest number that
 * results from evaluating the expression (default ".") against each
 * node of the node-set.
 */
static void
exsltDynMinFunction (xmlXPathParserContextPtr ctxt, int nargs)
{
    exsltDynMinMaxSumFunction(ctxt, nargs, 'n');
}

/**
 * exsltDynMaxFunction:
 * @ctxt:  an XPath parser context
 * @nargs:  the number of arguments
 *
 * Implements dyn:max(node-set, expression?): the highest number that
 * results from evaluating the expression (default ".") against each
 * node of the node-set.
 */
static void
exsltDynMaxFunction (xmlXPathParserContextPtr ctxt, int nargs)
{
    exsltDynMinMaxSumFunction(ctxt, nargs, 'x');
}

/**
 * exsltDynSumFunction:
 * @ctxt:  an XPath parser context
 * @nargs:  the number of arguments
 *
 * Implements dyn:sum(node-set, expression?): the sum of the numbers
 * that result from evaluating the expression (default ".") against
 * each node of the node-set.
 */
static void
exsltDynSumFunction (xmlXPathParserContextPtr ctxt, int nargs)
{
    exsltDynMinMaxSumFunction(ctxt, nargs, 's');
}

/**
 * exsltDynRegister:
 *
 * Registers the EXSLT - Dynamic module
 */

void
exsltDynRegister (void)
{
    xsltRegisterExtModuleFunction((const xmlChar *) "evaluate",
                                  EXSLT_DYNAMIC_NAMESPACE,
                                  exsltDynEvaluateFunction);
    xsltRegisterExtModuleFunction((const xmlChar *) "map",
                                  EXSLT_DYNAMIC_NAMESPACE, exsltDynMapFunction);
    xsltRegisterExtModuleFunction((const xmlChar *) "min",
                                  EXSLT_DYNAMIC_NAMESPACE, exsltDynMinFunction);
    xsltRegisterExtModuleFunction((const xmlChar *) "max",
                                  EXSLT_DYNAMIC_NAMESPACE, exsltDynMaxFunction);
    xsltRegisterExtModuleFunction((const xmlChar *) "sum",
                                  EXSLT_DYNAMIC_NAMESPACE, exsltDynSumFunction);
}
