/*
 * Copyright (c) 2013, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * jsonwriter.c -- turn json-oriented XML into json text
 */

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>

#include <libxml/xmlmemory.h>
#include <libxml/parser.h>
#include <libxml/xmlsave.h>

#include <libslax/slax.h>
#include "slaxinternals.h"
#include "jsonlexer.h"
#include "jsonwriter.h"

/* Forward declarations */
static int
jsonWriteChildren (slax_writer_t *swp, xmlNodePtr parent, unsigned flags);

static const char *
jsonAttribValue (xmlNodePtr nodep, const char *name)
{
    xmlAttrPtr attr = xmlHasProp(nodep, (const xmlChar *) name);
    xmlNodePtr child = attr ? xmlAttrGetChildren(attr) : NULL;

    if (child && xmlNodeGetType(child) == XML_TEXT_NODE)
	return (const char *) xmlNodeGetContentRaw(child);

    return NULL;
}

static int
jsonHasChildNodes (xmlNodePtr nodep)
{
    if (nodep == NULL)
	return FALSE;

    for (nodep = xmlNodeGetChildren(nodep); nodep;
	 nodep = xmlNodeGetNext(nodep))
	if (xmlNodeGetType(nodep) != XML_TEXT_NODE)
	    return TRUE;

    return FALSE;
}

static const char *
jsonName (xmlNodePtr nodep)
{
    const char *name = jsonAttribValue(nodep, ATT_NAME);
    if (name == NULL)
	name = (const char *) xmlNodeGetName(nodep);

    return name;
}

static const char *
jsonValue (xmlNodePtr nodep)
{
    xmlNodePtr child = nodep ? xmlNodeGetChildren(nodep) : NULL;

    if (child && xmlNodeGetType(child) == XML_TEXT_NODE)
	return (const char *) xmlNodeGetContentRaw(child);

    return NULL;
}

static const char *
jsonNameNeedsQuotes (const char *str, unsigned flags)
{
    static const char illegal[] = "\":;{} \n\t";

    if ((flags & JWF_OPTIONAL_QUOTES) && str != NULL
	    && xmlValidateName((const xmlChar *) str, FALSE) == 0
	    && strcspn(str, illegal) == strlen(str))
	return "";

    return "\"";
}

/*
 * Write "str" with JSON's string escapes; a control character with
 * no short escape becomes \u00XX.  The text goes out in chunks, so
 * no buffer has to fit the whole escaped string.
 */
static void
jsonWriteEscaped (slax_writer_t *swp, const char *str)
{
    char buf[512];
    unsigned len = 0;

    for ( ; str && *str; str++) {
        unsigned char ch = (unsigned char) *str;
        char esc;

        if (len + sizeof("\\u0000") > sizeof(buf)) {
            buf[len] = '\0';
            slaxWrite(swp, "%s", buf);
            len = 0;
        }

        if (ch == '\b')
            esc = 'b';
        else if (ch == '\f')
            esc = 'f';
        else if (ch == '\n')
            esc = 'n';
        else if (ch == '\r')
            esc = 'r';
        else if (ch == '\t')
            esc = 't';
        else if (ch == '"' || ch == '\\')
            esc = ch;
        else if (ch < 0x20) {
            len += snprintf(buf + len, sizeof(buf) - len, "\\u%04x", ch);
            continue;
        } else {
            buf[len++] = ch;
            continue;
        }

        buf[len++] = '\\';
        buf[len++] = esc;
    }

    if (len != 0) {
        buf[len] = '\0';
        slaxWrite(swp, "%s", buf);
    }
}

/*
 * Write "name": unless inside an array
 */
static void
jsonWriteMember (slax_writer_t *swp, const char *name, unsigned flags)
{
    if (flags & JWF_ARRAY)
        return;

    const char *quote = jsonNameNeedsQuotes(name, flags);

    slaxWrite(swp, "%s", quote);
    jsonWriteEscaped(swp, name);
    slaxWrite(swp, "%s: ", quote);
}

/*
 * The text of a bare value.  An empty one has no JSON form: for a
 * "true", "false" or "null" type, the type is the value; for any
 * other, it is null.
 */
static const char *
jsonBareValue (const char *value, const char *type)
{
    if (value && value[strspn(value, " \t\n\r")] != '\0')
        return value;

    if (type && (streq(type, VAL_TRUE) || streq(type, VAL_FALSE)))
        return type;

    return VAL_NULL;
}

static void
jsonWriteNewline (slax_writer_t *swp, int delta, unsigned flags)
{
    if (flags & JWF_PRETTY)
	slaxWriteNewline(swp, delta);
    else
	slaxWrite(swp, " ");
}

static int
jsonWriteNode (slax_writer_t *swp, xmlNodePtr nodep, unsigned flags)
{
    const char *type = jsonAttribValue(nodep, ATT_TYPE);
    const char *name = jsonName(nodep);
    const char *comma = (flags & JWF_NOCOMMA) ? "" : ",";

    flags &= ~JWF_NOCOMMA; 	/* Do not pass this flag along */

    if (name == NULL)
	return 0;

    if (type) {
	if (streq(type, VAL_NUMBER) || streq(type, VAL_TRUE)
	        || streq(type, VAL_FALSE) || streq(type, VAL_NULL)) {
	    jsonWriteMember(swp, name, flags);
	    jsonWriteEscaped(swp, jsonBareValue(jsonValue(nodep), type));
	    slaxWrite(swp, "%s", comma);

	    jsonWriteNewline(swp, 0, flags);
	    return 0;

	} else if (streq(type, VAL_ARRAY)) {
	    jsonWriteMember(swp, name, flags);
	    slaxWrite(swp, "[");
	    jsonWriteNewline(swp, NEWL_INDENT, flags);

	    jsonWriteChildren(swp, nodep, JWF_ARRAY | flags);

	    slaxWrite(swp, "]%s", comma );
	    jsonWriteNewline(swp, NEWL_OUTDENT, flags);
	    return 0;

	} else if (streq(type, VAL_MEMBER)) {
	    flags |= JWF_ARRAY;
	    /* fall thru */
	}
    }

    if (jsonHasChildNodes(nodep)) {
	jsonWriteMember(swp, name, flags);
	slaxWrite(swp, "{");
	jsonWriteNewline(swp, NEWL_INDENT, flags);

	jsonWriteChildren(swp, nodep, flags & ~JWF_ARRAY);

	slaxWrite(swp, "}%s", comma);
	jsonWriteNewline(swp, NEWL_OUTDENT, flags);

    } else {
	const char *value = jsonValue(nodep);
	/*
	 * A node with no ATT_TYPE never went through JSON construction,
	 * but may still carry a data_type tag from xsltValueOf()/
	 * xsltCopyOf() (or xutil:set-node-type()); for those, write the
	 * value bare instead of defaulting to a quoted JSON string.
	 */
	xmlDataType data_type = type ? XML_DATA_TYPE_NONE : xmlNodeGetDataType(nodep);
	int bare = (data_type == XML_DATA_TYPE_BOOLEAN
		    || data_type == XML_DATA_TYPE_INT64
		    || data_type == XML_DATA_TYPE_UINT64
		    || data_type == XML_DATA_TYPE_DOUBLE);

	jsonWriteMember(swp, name, flags);

	if (bare) {
	    slaxWrite(swp, "%s%s", jsonBareValue(value, NULL), comma);

	} else {
	    slaxWrite(swp, "\"");
	    jsonWriteEscaped(swp, value);
	    slaxWrite(swp, "\"%s", comma);
	}
	jsonWriteNewline(swp, 0, flags);
    }

    return 0;
}

static int
jsonWriteChildren (slax_writer_t *swp UNUSED, xmlNodePtr parent,
		   unsigned flags)
{
    int rc = 0;
    unsigned nocomma = 0;

    /* jsonlint wants content grouped by name */
    slax_node_group_t *groups;
    slax_node_group_t *grp;

    groups = slaxNodeGroupCreate(parent, jsonName);

    for (grp = groups; grp; grp = grp->ng_next) {
	nocomma = 0;

        if (grp->ng_cur == 1) { /* Single node */
	    nocomma = (grp->ng_next == NULL) ? JWF_NOCOMMA : 0;

            jsonWriteNode(swp, grp->ng_nodes[0], flags | nocomma);

	} else { /* Multiple nodes */
	    if (!(flags & JWF_ARRAY)) {
		jsonWriteMember(swp, grp->ng_name, flags);
		slaxWrite(swp, "[");
		jsonWriteNewline(swp, NEWL_INDENT, flags);
	    }

            for (int i = 0; i < grp->ng_cur; i++) {
		nocomma = (i == grp->ng_cur - 1) ? JWF_NOCOMMA : 0;
                jsonWriteNode(swp, grp->ng_nodes[i],
			      flags | JWF_ARRAY | nocomma);
            }

	    if (!(flags & JWF_ARRAY)) {
		slaxWrite(swp, "]%s", (grp->ng_next == NULL) ? "" : ",");
		jsonWriteNewline(swp, NEWL_OUTDENT, flags);
	    }
        }
    }

    slaxNodeGroupFree(groups);

    return rc;
}

int
slaxJsonWriteNode (slaxWriterFunc_t func, void *data, xmlNodePtr nodep,
		       unsigned flags)
{
    slax_writer_t *swp = slaxGetWriter(func, data);
    const char *type = jsonAttribValue(nodep, ATT_TYPE);

    if (type && streq(type, VAL_ARRAY))
	flags |= JWF_ARRAY;

    slaxWrite(swp, (flags & JWF_ARRAY) ? "[" : "{");
    jsonWriteNewline(swp, NEWL_INDENT, flags);

    int rc = jsonWriteChildren(swp, nodep, flags);

    slaxWrite(swp, (flags & JWF_ARRAY) ? "]" : "}");
    slaxWriteNewline(swp, (flags & JWF_PRETTY) ? NEWL_OUTDENT : 0);

    slaxFreeWriter(swp);
    return rc;
}

int
slaxJsonWriteDoc (slaxWriterFunc_t func, void *data, xmlDocPtr docp,
		      unsigned flags)
{
    xmlNodePtr nodep = xmlDocGetRootElement(docp);
    if (nodep == NULL) {
        slaxLog("json-writer: XML document has no root element (ignored)");
        return -1;
    }
    return slaxJsonWriteNode(func, data, nodep, flags | JWF_ROOT);
}
