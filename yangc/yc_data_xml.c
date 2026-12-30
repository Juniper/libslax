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
 * The data adapter for libxml2 elements.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "slaxconfig.h"
#include <libxml/tree.h>
#include "yc_int.h"
#include "yc_data.h"

static xmlNodePtr
yc_xml_element (xmlNodePtr nodep)
{
    while (nodep && nodep->type != XML_ELEMENT_NODE)
        nodep = nodep->next;
    return nodep;
}

static yc_dnode_t
yc_xml_first_child (void *ctx UNUSED, yc_dnode_t node)
{
    xmlNodePtr nodep = node;

    return yc_xml_element(nodep->children);
}

static yc_dnode_t
yc_xml_next_sibling (void *ctx UNUSED, yc_dnode_t node)
{
    xmlNodePtr nodep = node;

    return yc_xml_element(nodep->next);
}

static yc_dnode_t
yc_xml_parent (void *ctx UNUSED, yc_dnode_t node)
{
    xmlNodePtr nodep = node;

    if (nodep->parent && nodep->parent->type == XML_ELEMENT_NODE)
        return nodep->parent;
    return NULL;
}

static const char *
yc_xml_name (void *ctx UNUSED, yc_dnode_t node)
{
    xmlNodePtr nodep = node;

    return (const char *) nodep->name;
}

static const char *
yc_xml_namespace (void *ctx UNUSED, yc_dnode_t node)
{
    xmlNodePtr nodep = node;

    return nodep->ns ? (const char *) nodep->ns->href : NULL;
}

/* Gather the text and CDATA children; NULL if there are none */
static char *
yc_xml_text (void *ctx UNUSED, yc_dnode_t node)
{
    xmlNodePtr nodep = node, cp;
    size_t len = 0, off = 0;
    char *out;

    for (cp = nodep->children; cp; cp = cp->next)
        if ((cp->type == XML_TEXT_NODE || cp->type == XML_CDATA_SECTION_NODE)
                && cp->content)
            len += strlen((const char *) cp->content);

    out = malloc(len + 1);
    if (out == NULL)
        return NULL;

    for (cp = nodep->children; cp; cp = cp->next)
        if ((cp->type == XML_TEXT_NODE || cp->type == XML_CDATA_SECTION_NODE)
                && cp->content) {
            size_t clen = strlen((const char *) cp->content);

            memcpy(out + off, cp->content, clen);
            off += clen;
        }

    out[off] = '\0';
    return out;
}

static int
yc_xml_attr (void *ctx UNUSED, yc_dnode_t node, unsigned index,
             const char **nsp, const char **namep, char **valuep)
{
    xmlNodePtr nodep = node;
    xmlAttrPtr ap = nodep->properties;

    for ( ; ap && index > 0; ap = ap->next)
        index -= 1;
    if (ap == NULL)
        return -1;

    *nsp = ap->ns ? (const char *) ap->ns->href : NULL;
    *namep = (const char *) ap->name;
    *valuep = (char *) xmlNodeListGetString(nodep->doc, ap->children, 1);
    if (*valuep == NULL)
        *valuep = strdup("");
    return 0;
}

static const char *
yc_xml_lookup_ns (void *ctx UNUSED, yc_dnode_t node, const char *prefix)
{
    xmlNodePtr nodep = node;
    xmlNsPtr nsp = xmlSearchNs(nodep->doc, nodep,
                               (const xmlChar *) prefix);

    return nsp ? (const char *) nsp->href : NULL;
}

static unsigned
yc_xml_line (void *ctx UNUSED, yc_dnode_t node)
{
    xmlNodePtr nodep = node;
    long line = xmlGetLineNo(nodep);

    return line > 0 ? (unsigned) line : 0;
}

static yc_dnode_t
yc_xml_add_child (void *ctx UNUSED, yc_dnode_t parent, const char *ns,
                  const char *name, const char *text)
{
    xmlNodePtr pp = parent, np;

    np = xmlNewDocNode(pp->doc, NULL, (const xmlChar *) name,
                       (const xmlChar *) text);
    if (np == NULL)
        return NULL;

    xmlAddChild(pp, np);

    if (ns) {
        /* Use the namespace in scope, else declare it on the new element */
        xmlNsPtr nsp = xmlSearchNsByHref(pp->doc, np, (const xmlChar *) ns);

        if (nsp == NULL)
            nsp = xmlNewNs(np, (const xmlChar *) ns, NULL);
        xmlSetNs(np, nsp);
    }

    return np;
}

static void
yc_xml_remove (void *ctx UNUSED, yc_dnode_t node)
{
    xmlNodePtr nodep = node;

    xmlUnlinkNode(nodep);
    xmlFreeNode(nodep);
}

static void
yc_xml_copy_text (void *ctx UNUSED, yc_dnode_t dst, yc_dnode_t src)
{
    xmlNodePtr dp = dst, sp = src;
    xmlChar *text = xmlNodeGetContent(sp);
    xmlNsPtr *list = xmlGetNsList(sp->doc, sp);

    /* Declare the prefixes a prefixed value (identityref) uses */
    for (int i = 0; text && list && list[i]; i++) {
        char pfx[128];

        if (list[i]->prefix == NULL)
            continue;
        snprintf(pfx, sizeof(pfx), "%s:", (const char *) list[i]->prefix);
        if (strstr((const char *) text, pfx) == NULL)
            continue;
        if (xmlSearchNs(dp->doc, dp, list[i]->prefix) == NULL)
            xmlNewNs(dp, list[i]->href, list[i]->prefix);
    }
    xmlFree(list);

    xmlNodeSetContent(dp, NULL);
    if (text) {
        xmlNodeAddContent(dp, text);
        xmlFree(text);
    }
}

static void
yc_xml_move_before (void *ctx UNUSED, yc_dnode_t node, yc_dnode_t ref)
{
    xmlNodePtr nodep = node, refp = ref, parent = nodep->parent;

    if (refp == nodep)
        return;
    xmlUnlinkNode(nodep);
    if (refp)
        xmlAddPrevSibling(refp, nodep);
    else if (parent)
        xmlAddChild(parent, nodep);
}

static yc_dnode_t
yc_xml_copy_child (void *ctx UNUSED, yc_dnode_t parent, yc_dnode_t src)
{
    xmlNodePtr pp = parent;
    xmlNodePtr np = xmlDocCopyNode(src, pp->doc, 1);

    if (np == NULL)
        return NULL;

    /* The edit's own attributes (operation, insert, ...) are not data */
    for (xmlAttrPtr ap = np->properties, next; ap; ap = next) {
        next = ap->next;
        if (ap->ns && ap->ns->href
                && (strcmp((const char *) ap->ns->href,
                           "urn:ietf:params:xml:ns:netconf:base:1.0") == 0
                    || strcmp((const char *) ap->ns->href,
                              "urn:ietf:params:xml:ns:yang:1") == 0))
            xmlRemoveProp(ap);
    }
    return xmlAddChild(pp, np);
}

static void
yc_xml_set_data_type (void *ctx UNUSED, yc_dnode_t node, unsigned type)
{
    ((xmlNodePtr) node)->data_type = type;
}

static unsigned
yc_xml_data_type (void *ctx UNUSED, yc_dnode_t node)
{
    return ((xmlNodePtr) node)->data_type;
}

const yc_data_ops_t yc_data_xml_ops = {
    .ydo_version = YC_DATA_OPS_VERSION,
    .ydo_first_child = yc_xml_first_child,
    .ydo_next_sibling = yc_xml_next_sibling,
    .ydo_parent = yc_xml_parent,
    .ydo_name = yc_xml_name,
    .ydo_namespace = yc_xml_namespace,
    .ydo_text = yc_xml_text,
    .ydo_attr = yc_xml_attr,
    .ydo_lookup_ns = yc_xml_lookup_ns,
    .ydo_line = yc_xml_line,
    .ydo_add_child = yc_xml_add_child,
    .ydo_remove = yc_xml_remove,
    .ydo_copy_text = yc_xml_copy_text,
    .ydo_move_before = yc_xml_move_before,
    .ydo_copy_child = yc_xml_copy_child,
    .ydo_set_data_type = yc_xml_set_data_type,
    .ydo_data_type = yc_xml_data_type,
};
