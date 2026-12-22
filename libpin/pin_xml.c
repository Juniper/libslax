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
 * The libxml2 bridge for extension functions: copying node-set
 * arguments from the store into libxml2 docs (pin_dyn_copy_nodes),
 * and node-sets from libxml2 back into the store
 * (pin_dyn_store_nodes).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#include "slaxconfig.h"
#include <libpsu/psulog.h>
#include <parrotdb/pacommon.h>
#include <parrotdb/paconfig.h>
#include <parrotdb/pammap.h>
#include <parrotdb/pafixed.h>

#include <libxo/xo.h>
#include <libxo/xo_buf.h>
#include <libxo/xo_filter.h>

#include <libnus/nus_common.h>
#include <libnus/nus_workspace.h>
#include <libpin/pin_exec.h>
#include <libpin/pin_rules.h>
#include <libnus/nus_tree.h>
#include <libpin/pin_parse.h>
#include <libnus/nus_source.h>
#include <libpin/pin_filter.h>
#include <libpin/pin_filter_int.h>
#include <libnus/nus_nav.h>
#include <libpin/pin_dyn.h>
#include <libpin/pin_alloc.h>
#include <libnus/nus_output_store.h>

#include <libxml/xpathInternals.h>
#include <libxml/parserInternals.h>
#include <libxml/uri.h>
#include <libback/back.h>

/*
 * A libxml2 doc that pin_dyn_copy_nodes made.  Each node copied from
 * the store keeps its store node's handle as its back reference
 * (BACK_TYPE_NUS) and the workspace as its back handle, so a function
 * that returns an argument's node gives back the store node itself;
 * the doc node stands for the root it was copied from, if any.  A
 * call whose arguments hold several roots gets a doc for each, since
 * each is a separate tree (two RTFs must not merge); the extra docs
 * are owned by the call's first doc and freed with it.
 */
typedef struct pin_xml_doc_s {
    xmlDocPtr pxd_doc;		/* The doc */
    xo_eval_node_t pxd_root;	/* The root the doc stands for, or 0 */
    xmlDocPtr pxd_owner;	/* The doc this one is freed with, or NULL */
} pin_xml_doc_t;

void
pin_xml_free_docs (xo_filter_data_t *dp)
{
    for (uint32_t i = 0; i < dp->xfd_docs_count; i++)
	xmlFreeDoc(dp->xfd_docs[i].pxd_doc);
    xo_free(dp->xfd_docs);
}

/*
 * Link a node as the last child of 'parent'.  xmlAddChild() would
 * merge adjacent text nodes, freeing one that a node-set may hold.
 */
static void
pin_xml_link (xmlNodePtr parent, xmlNodePtr nodep)
{
    nodep->parent = parent;
    nodep->doc = parent->doc;

    if (parent->last == NULL) {
	parent->children = nodep;
    } else {
	parent->last->next = nodep;
	nodep->prev = parent->last;
    }

    parent->last = nodep;
}

/*
 * Copying a call's node-set arguments into one libxml2 doc.  The map
 * pairs each copied store node with its copy, so an argument's nodes
 * can be found among the copies, wherever they landed.
 */
typedef struct pin_xml_map_s {
    xo_eval_node_t pxm_node;	/* The store node */
    xmlNodePtr pxm_copy;	/* Its copy */
} pin_xml_map_t;

typedef struct pin_xml_copy_s {
    nus_workspace_t *pxc_workspace; /* Where the store nodes are */
    pin_xml_map_t *pxc_map;	/* Copies made */
    uint32_t pxc_count;		/* Entries in use in pxc_map */
    uint32_t pxc_max;		/* Allocated size of pxc_map */
} pin_xml_copy_t;

/*
 * Record a copy: the map entry, plus the store node's handle as the
 * copy's back reference, for pin_xml_origin().
 */
static void
pin_xml_copy_record (pin_xml_copy_t *pxcp, nus_node_id_t id,
			xmlNodePtr nodep)
{
    xo_eval_node_t node = pin_filter_node_handle(id);

    if (nodep != xmlDocAsNode(nodep->doc)) {
	xmlNodeSetBackType(nodep, BACK_TYPE_NUS);
	xmlNodeSetBackReference(nodep, (void *) (uintptr_t) node);
	xmlNodeSetBackHandle(nodep, pxcp->pxc_workspace);
    }

    if (pxcp->pxc_count == pxcp->pxc_max) {
	uint32_t newmax = pxcp->pxc_max ? pxcp->pxc_max * 2 : 32;
	pin_xml_map_t *newp = xo_realloc(pxcp->pxc_map,
					 newmax * sizeof(*newp));
	if (newp == NULL)
	    return;

	pxcp->pxc_map = newp;
	pxcp->pxc_max = newmax;
    }

    pxcp->pxc_map[pxcp->pxc_count].pxm_node = node;
    pxcp->pxc_map[pxcp->pxc_count].pxm_copy = nodep;
    pxcp->pxc_count += 1;
}

static xmlNodePtr
pin_xml_copy (pin_xml_copy_t *pxcp, nus_node_id_t id,
		     xmlNodePtr parent);

/*
 * Copy the children of an element or root.  Namespace nodes aren't
 * copied; an element keeps its name, prefix and all, as one string.
 */
static void
pin_xml_copy_children (pin_xml_copy_t *pxcp, nus_node_t *np,
			      xmlNodePtr parent)
{
    nus_workspace_t *pwp = pxcp->pxc_workspace;
    nus_node_id_t cid = nus_node_child(np);

    while (!nus_node_id_is_null(cid)) {
	nus_node_t *child = nus_node_addr(pwp, cid);
	if (child == NULL || child->nn_depth <= np->nn_depth)
	    break;

	pin_xml_copy(pxcp, cid, parent);
	cid = child->nn_next;
    }
}

/*
 * The store holds a PI as "target\ncontent"
 */
static xmlNodePtr
pin_xml_pi (nus_workspace_t *pwp, nus_node_t *np, xmlDocPtr docp)
{
    const char *text = nus_textpool_string(pwp, np->nn_contents) ?: "";
    const char *nl = strchr(text, '\n');
    size_t tlen = nl ? (size_t) (nl - text) : strlen(text);
    char target[tlen + 1];

    memcpy(target, text, tlen);
    target[tlen] = '\0';

    return xmlNewDocPI(docp, (const xmlChar *) target,
		       (const xmlChar *) (nl ? nl + 1 : NULL));
}

static xmlNodePtr
pin_xml_copy (pin_xml_copy_t *pxcp, nus_node_id_t id,
		     xmlNodePtr parent)
{
    nus_workspace_t *pwp = pxcp->pxc_workspace;
    nus_node_t *np = nus_node_addr(pwp, id);
    xmlDocPtr docp = parent->doc;
    xmlNodePtr nodep = NULL;
    const char *name;
    const char *text;

    if (np == NULL)
	return NULL;

    switch (np->nn_type) {
    case NUS_TYPE_ELT:
	name = nus_namepool_string(pwp, np->nn_name);
	nodep = xmlNewDocNode(docp, NULL, (const xmlChar *) (name ?: ""),
			      NULL);
	if (nodep == NULL)
	    return NULL;

	/* BACK_DATA_TYPE_* values are XML_DATA_TYPE_* values */
	xmlNodeSetDataType(nodep, nus_node_data_type(np));
	pin_xml_copy_record(pxcp, id, nodep);
	pin_xml_link(parent, nodep);
	pin_xml_copy_children(pxcp, np, nodep);
	return nodep;

    case NUS_TYPE_ATTRIB:
	name = nus_namepool_string(pwp, np->nn_name);
	text = nus_textpool_string(pwp, pa_arb_atom_of(nus_node_text(np)));
	nodep = xmlAttrAsNode(xmlNewProp(parent,
					(const xmlChar *) (name ?: ""),
					(const xmlChar *) (text ?: "")));
	if (nodep != NULL)
	    pin_xml_copy_record(pxcp, id, nodep);
	return nodep;

    case NUS_TYPE_TEXT:
    case NUS_TYPE_UNESC:
	text = nus_textpool_string(pwp, pa_arb_atom_of(nus_node_text(np)));
	nodep = xmlNewDocText(docp, (const xmlChar *) (text ?: ""));
	if (nodep != NULL)
	    xmlNodeSetDataType(nodep, nus_tree_text_data_type(pwp, id));
	break;

    case NUS_TYPE_COMMENT:
	text = nus_textpool_string(pwp, np->nn_contents);
	nodep = xmlNewDocComment(docp, (const xmlChar *) (text ?: ""));
	break;

    case NUS_TYPE_PI:
	nodep = pin_xml_pi(pwp, np, docp);
	break;

    default:
	return NULL;
    }

    if (nodep != NULL) {
	pin_xml_copy_record(pxcp, id, nodep);
	pin_xml_link(parent, nodep);
    }

    return nodep;
}

/* Add a doc to the list of live copies; returns its entry */
static pin_xml_doc_t *
pin_xml_doc_add (xo_filter_data_t *dp, xmlDocPtr docp)
{
    if (dp->xfd_docs_count == dp->xfd_docs_max) {
	uint32_t newmax = dp->xfd_docs_max ? dp->xfd_docs_max * 2 : 4;
	pin_xml_doc_t *newp = xo_realloc(dp->xfd_docs,
					 newmax * sizeof(*newp));
	if (newp == NULL)
	    return NULL;

	dp->xfd_docs = newp;
	dp->xfd_docs_max = newmax;
    }

    pin_xml_doc_t *pxdp = &dp->xfd_docs[dp->xfd_docs_count];
    pxdp->pxd_doc = docp;
    pxdp->pxd_root = 0;
    pxdp->pxd_owner = NULL;
    dp->xfd_docs_count += 1;

    return pxdp;
}

static pin_xml_doc_t *
pin_xml_doc_find (xo_filter_data_t *dp, xmlDocPtr docp)
{
    for (uint32_t i = 0; docp != NULL && i < dp->xfd_docs_count; i++)
	if (dp->xfd_docs[i].pxd_doc == docp)
	    return &dp->xfd_docs[i];

    return NULL;
}

void
pin_dyn_free_doc (xo_filter_data_t *dp, xmlDocPtr docp)
{
    /* Walk down, so the swapped-in last entry was already seen */
    for (uint32_t i = dp->xfd_docs_count; i > 0; i--) {
	pin_xml_doc_t *ownedp = &dp->xfd_docs[i - 1];

	if (ownedp->pxd_owner != docp)
	    continue;

	xmlFreeDoc(ownedp->pxd_doc);
	dp->xfd_docs_count -= 1;
	*ownedp = dp->xfd_docs[dp->xfd_docs_count];
    }

    pin_xml_doc_t *pxdp = pin_xml_doc_find(dp, docp);

    if (pxdp != NULL) {
	dp->xfd_docs_count -= 1;
	*pxdp = dp->xfd_docs[dp->xfd_docs_count];
    }

    xmlFreeDoc(docp);
}

/*
 * The doc that stands for 'root' in a call whose first doc is 'docp':
 * the first doc if it has no root yet, else a new doc owned by it.
 */
static xmlDocPtr
pin_xml_root_doc (xo_filter_data_t *dp, xmlDocPtr docp,
		     xo_eval_node_t root)
{
    pin_xml_doc_t *pxdp = pin_xml_doc_find(dp, docp);

    if (pxdp == NULL)
	return NULL;

    if (pxdp->pxd_root == 0 || pxdp->pxd_root == root) {
	pxdp->pxd_root = root;
	return docp;
    }

    xmlDocPtr newp = xmlNewDoc((const xmlChar *) "1.0");
    if (newp == NULL)
	return NULL;

    pxdp = pin_xml_doc_add(dp, newp);
    if (pxdp == NULL) {
	xmlFreeDoc(newp);
	return NULL;
    }

    pxdp->pxd_root = root;
    pxdp->pxd_owner = docp;
    return newp;
}

static int
pin_xml_node_cmp (const void *one, const void *two)
{
    xo_eval_node_t node1 = *(const xo_eval_node_t *) one;
    xo_eval_node_t node2 = *(const xo_eval_node_t *) two;

    return (node1 < node2) ? -1 : (node1 > node2);
}

static int
pin_xml_map_cmp (const void *one, const void *two)
{
    return pin_xml_node_cmp(&((const pin_xml_map_t *) one)->pxm_node,
			       &((const pin_xml_map_t *) two)->pxm_node);
}

/*
 * The nodes to copy: every argument's nodes, sorted by id with
 * duplicates dropped.  Returns the count, or -1 if memory runs out.
 */
static ssize_t
pin_xml_arg_nodes (xo_filter_data_t *dp, int argc,
		      const xo_eval_ext_value_t *argv, nus_node_id_t **nodesp)
{
    uint32_t total = 0;

    for (int i = 0; i < argc; i++)
	if (argv[i].xee_type == XO_EVAL_EXT_NODESET)
	    total += pin_filter_ns_count(dp, argv[i].xee_ns);

    nus_node_id_t *nodes = xo_realloc(NULL, (total + 1) * sizeof(*nodes));
    if (nodes == NULL)
	return -1;

    uint32_t count = 0;
    for (int i = 0; i < argc; i++) {
	if (argv[i].xee_type != XO_EVAL_EXT_NODESET)
	    continue;

	uint32_t nsc = pin_filter_ns_count(dp, argv[i].xee_ns);
	for (uint32_t j = 0; j < nsc; j++)
	    nodes[count++] = nus_node_id(pin_filter_ns_get(dp, argv[i].xee_ns,
							   j));
    }

    qsort(nodes, count, sizeof(*nodes), nus_nav_id_cmp);

    uint32_t keep = 0;
    for (uint32_t i = 0; i < count; i++)
	if (!nus_node_id_is_null(nodes[i])
		&& (keep == 0 || !nus_node_id_equal(nodes[keep - 1], nodes[i])))
	    nodes[keep++] = nodes[i];

    *nodesp = nodes;
    return keep;
}

/*
 * Copy the outermost nodes, those with no ancestor among 'nodes', in
 * document order; their subtrees carry the rest.
 */
static int
pin_xml_copy_tops (xo_filter_data_t *dp, pin_xml_copy_t *pxcp,
		      pin_xml_doc_t *pxdp, nus_node_id_t *nodes,
		      uint32_t count)
{
    nus_workspace_t *pwp = dp->xfd_workspace;
    xmlDocPtr docp = pxdp->pxd_doc;
    nus_node_id_t *tops = xo_realloc(NULL, 2 * (count + 1) * sizeof(*tops));
    uint32_t ntops = 0;

    if (tops == NULL)
	return -1;

    for (uint32_t i = 0; i < count; i++)
	if (!nus_nav_has_ancestor(pwp, nodes[i], nodes, count))
	    tops[ntops++] = nodes[i];

    nus_nav_doc_sort(pwp, tops, tops + count + 1, ntops);

    for (uint32_t i = 0; i < ntops; i++) {
	nus_node_id_t id = tops[i];
	nus_node_t *np = nus_node_addr(pwp, id);

	if (np == NULL)
	    continue;

	switch (np->nn_type) {
	case NUS_TYPE_ROOT:;
	    xmlDocPtr rootp = pin_xml_root_doc(dp, docp,
						 pin_filter_node_handle(id));
	    if (rootp == NULL)
		break;

	    pin_xml_copy_children(pxcp, np, xmlDocAsNode(rootp));
	    pin_xml_copy_record(pxcp, id, xmlDocAsNode(rootp));

	    /*
	     * libxslt names an RTF's doc with a leading space
	     * (XSLT_IS_RES_TREE_FRAG), and functions given one look
	     * at its contents rather than at the doc.
	     */
	    if ((np->nn_flags & NNF_FRAGMENT) && rootp->name == NULL)
		rootp->name = (char *) xmlStrdup((const xmlChar *)
						 " fake node libxslt");
	    break;

	case NUS_TYPE_ATTRIB:;
	    xmlNodePtr holder = xmlNewDocNode(docp, NULL,
					      (const xmlChar *) "attribute",
					      NULL);
	    if (holder == NULL)
		break;

	    pin_xml_link(xmlDocAsNode(docp), holder);
	    pin_xml_copy(pxcp, id, holder);
	    break;

	default:
	    pin_xml_copy(pxcp, id, xmlDocAsNode(docp));
	    break;
	}
    }

    xo_free(tops);
    return 0;
}

/*
 * The BACK_TYPE_NUS update operation: a function changed a copy, so
 * make the same change to the store node it was copied from.  The
 * store keeps a data type on elements only (a text node's type is
 * its parent's), so a text node's type goes on its parent element.
 * Unlike core, node-type() on that element then reports it too.
 */
static void
pin_xml_update_node (BACK_OP_UPDATE_NODE_ARGS)
{
    nus_workspace_t *pwp = xmlNodeGetBackHandle(nodep);
    xo_eval_node_t node
	= (xo_eval_node_t) (uintptr_t) xmlNodeGetBackReference(nodep);

    if (pwp == NULL || node == 0)
	return;

    nus_node_t *np = nus_node_addr(pwp, nus_node_id(node));
    if (np != NULL && (np->nn_type == NUS_TYPE_TEXT
            || np->nn_type == NUS_TYPE_UNESC))
        np = nus_node_addr(pwp, np->nn_parent);

    if (np == NULL || np->nn_type != NUS_TYPE_ELT)
	return;

    if (what & BACK_UPDATE_DATA_TYPE)
	nus_node_set_data_type(np, xmlNodeGetDataType(nodep));
}

/*
 * Install pin_xml_update_node for BACK_TYPE_NUS.  Copies are the
 * only BACK_TYPE_NUS nodes, so this is done before the first one is
 * made.
 */
static void
pin_xml_back_register (void)
{
    static int registered;
    static const back_info_t info = {
	.bi_update_node = pin_xml_update_node,
    };

    if (registered)
	return;

    back_info_register(BACK_TYPE_NUS, &info);
    registered = TRUE;
}

xmlDocPtr
pin_dyn_copy_nodes (xo_filter_data_t *dp, int argc,
		    const xo_eval_ext_value_t *argv, xmlNodeSetPtr *sets)
{
    pin_xml_copy_t copy = { .pxc_workspace = dp->xfd_workspace };
    nus_node_id_t *nodes = NULL;
    pin_xml_doc_t *pxdp = NULL;
    xmlDocPtr docp = NULL;
    int nodesets = 0;

    for (int i = 0; i < argc; i++)
	if (argv[i].xee_type == XO_EVAL_EXT_NODESET && sets[i] != NULL)
	    nodesets += 1;

    if (nodesets == 0)
	return NULL;

    pin_xml_back_register();

    ssize_t count = pin_xml_arg_nodes(dp, argc, argv, &nodes);
    if (count < 0)
	return NULL;

    docp = xmlNewDoc((const xmlChar *) "1.0");
    if (docp == NULL)
	goto done;

    pxdp = pin_xml_doc_add(dp, docp);
    if (pxdp == NULL) {
	xmlFreeDoc(docp);
	docp = NULL;
	goto done;
    }

    if (pin_xml_copy_tops(dp, &copy, pxdp, nodes, count) < 0)
	goto done;

    qsort(copy.pxc_map, copy.pxc_count, sizeof(*copy.pxc_map),
	  pin_xml_map_cmp);

    /* A node with no copy (a namespace) is left out of its set */
    for (int i = 0; i < argc; i++) {
	if (argv[i].xee_type != XO_EVAL_EXT_NODESET || sets[i] == NULL)
	    continue;

	uint32_t nsc = pin_filter_ns_count(dp, argv[i].xee_ns);
	for (uint32_t j = 0; j < nsc; j++) {
	    pin_xml_map_t key = {
		.pxm_node = pin_filter_ns_get(dp, argv[i].xee_ns, j),
	    };
	    pin_xml_map_t *mp = bsearch(&key, copy.pxc_map, copy.pxc_count,
					   sizeof(key), pin_xml_map_cmp);
	    if (mp != NULL)
		xmlXPathNodeSetAdd(sets[i], mp->pxm_copy);
	}
    }

 done:
    xo_free(copy.pxc_map);
    xo_free(nodes);
    return docp;
}

/*
 * The store node a libxml2 node was copied from, or 0 if it wasn't
 * (it's new, or the holder of an attribute).  A doc node stands for
 * the root its doc was made for.
 */
static xo_eval_node_t
pin_xml_origin (xo_filter_data_t *dp, xmlNodePtr nodep)
{
    if (nodep == xmlDocAsNode(nodep->doc)) {
	pin_xml_doc_t *pxdp = pin_xml_doc_find(dp, nodep->doc);
	return pxdp ? pxdp->pxd_root : 0;
    }

    if (xmlNodeGetBackType(nodep) != BACK_TYPE_NUS)
	return 0;

    return (xo_eval_node_t) (uintptr_t) xmlNodeGetBackReference(nodep);
}

/* A sink takes the local name, with the prefix and URI apart */
static int
pin_xml_store_attrib (nus_output_t *sinkp, xmlAttrPtr attrp)
{
    xmlChar *value = xmlNodeListGetString(attrp->doc, attrp->children, 1);
    const char *prefix = attrp->ns ? (const char *) attrp->ns->prefix : NULL;
    const char *uri = attrp->ns ? (const char *) attrp->ns->href : NULL;

    int rc = sinkp->no_funcs->nof_attrib(sinkp->no_opaque, prefix, uri,
					 (const char *) attrp->name,
					 value ? (const char *) value : "");
    xmlFree(value);
    return rc;
}

/*
 * Copy a libxml2 node into the store through a store sink.  Namespace
 * declarations and DTD nodes have no store form and are left out.
 */
static int
pin_xml_store_copy (nus_output_t *sinkp, xmlNodePtr nodep)
{
    const nus_output_funcs_t *funcs = sinkp->no_funcs;
    void *opaque = sinkp->no_opaque;
    const char *content = (const char *) nodep->content;
    int rc = 0;

    switch (nodep->type) {
    case XML_DOCUMENT_NODE:
    case XML_HTML_DOCUMENT_NODE:
    case XML_DOCUMENT_FRAG_NODE:
	for (xmlNodePtr cp = nodep->children; cp && rc == 0; cp = cp->next)
	    rc = pin_xml_store_copy(sinkp, cp);
	break;

    case XML_ELEMENT_NODE:;
	const char *prefix = nodep->ns ? (const char *) nodep->ns->prefix
	    : NULL;
	const char *uri = nodep->ns ? (const char *) nodep->ns->href : NULL;
	rc = funcs->nof_open(opaque, prefix, uri, (const char *) nodep->name);

	for (xmlAttrPtr ap = nodep->properties; ap && rc == 0; ap = ap->next)
	    rc = pin_xml_store_attrib(sinkp, ap);

	for (xmlNodePtr cp = nodep->children; cp && rc == 0; cp = cp->next)
	    rc = pin_xml_store_copy(sinkp, cp);

	if (rc == 0)
	    rc = funcs->nof_close(opaque, NULL, NULL, NULL);
	break;

    case XML_ATTRIBUTE_NODE:
	rc = pin_xml_store_attrib(sinkp, xmlNodeAsAttr(nodep));
	break;

    case XML_TEXT_NODE:
    case XML_CDATA_SECTION_NODE:;
	/* An element's type rides on its first child's text */
	xmlNodePtr parent = nodep->parent;
	unsigned flags = (nodep->name == xmlStringTextNoenc)
	    ? NUS_OUTPUT_TEXT_UNESC : 0;

	if (parent && parent->type == XML_ELEMENT_NODE
		&& parent->children == nodep)
	    flags |= NUS_OUTPUT_TEXT_TYPE(xmlNodeGetDataType(parent));

	if (content != NULL)
	    rc = funcs->nof_text(opaque, content, strlen(content), flags);
	break;

    case XML_COMMENT_NODE:
	rc = funcs->nof_comment(opaque, content ?: "");
	break;

    case XML_PI_NODE:
	rc = funcs->nof_pi(opaque, (const char *) nodep->name, content);
	break;

    default:
	break;
    }

    return rc;
}

/* The last child of 'root', starting the walk from 'last' if set */
static nus_node_id_t
pin_xml_store_last (nus_workspace_t *pwp, nus_node_id_t root,
		       nus_node_id_t last)
{
    nus_node_t *rootp = nus_node_addr(pwp, root);
    nus_node_t *np = nus_node_id_is_null(last) ? rootp
	: nus_node_addr(pwp, last);
    if (rootp == NULL || np == NULL)
	return last;

    nus_node_id_t id = nus_node_id_is_null(last) ? nus_node_child(np)
	: np->nn_next;

    /* A last child's nn_next leads back up, to a shallower node */
    while (!nus_node_id_is_null(id)) {
	np = nus_node_addr(pwp, id);
	if (np == NULL || np->nn_depth <= rootp->nn_depth)
	    break;

	last = id;
	id = np->nn_next;
    }

    return last;
}

/*
 * Make a store fragment for a function's result and start a store
 * sink on it.  The exec state owns the fragment, freeing it when the
 * scope that made it ends.
 */
static nus_node_id_t
pin_xml_store_frag (xo_filter_data_t *dp, nus_output_t *sinkp)
{
    nus_workspace_t *pwp = dp->xfd_workspace;
    nus_node_id_t root = nus_output_store_root(pwp);

    if (nus_node_id_is_null(root))
	return root;

    pin_exec_frag_add(dp->xfd_esp, root);
    if (nus_output_store_init(sinkp, pwp, root) < 0)
	return nus_node_id_null_atom();

    return root;
}

char *
pin_xml_resolve_uri (const char *uri, const char *base)
{
    /*
     * xmlBuildURI() leaves the reference as-is (no "." or ".."
     * removed) for a base with no "/", such as a bare file name,
     * so one file could have two URIs; "./" fixes that.
     */
    char *dotted = NULL;
    if (base == NULL || strpbrk(base, "/:") == NULL) {
	size_t len = base ? strlen(base) : 0;
	dotted = xo_realloc(NULL, len + 3);
	if (dotted == NULL)
	    return NULL;
	memcpy(dotted, "./", 2);
	memcpy(dotted + 2, base ? base : "", len + 1);
	base = dotted;
    }

    xmlChar *full = xmlBuildURI((const xmlChar *) uri,
				(const xmlChar *) base);
    const char *cp = full ? (const char *) full : uri;

    /*
     * An empty reference gives back the dotted base itself, while
     * any other reference loses the "./" when xmlBuildURI() removes
     * dot segments.  Drop ours, so "" and the file's name agree.
     */
    if (dotted && strncmp(cp, "./", 2) == 0)
        cp += 2;

    char *res = pin_strdup(cp);

    if (full)
	xmlFree(full);
    xo_free(dotted);
    return res;
}

/*
 * The local path 'url' names, or NULL when it isn't a local file (a
 * remote scheme or host).  The result is freed with xo_free.
 */
static char *
pin_xml_doc_path (const char *url)
{
    xmlURIPtr up = xmlParseURI(url);
    if (up == NULL)
	return pin_strdup(url);	/* Not a URI; take it as a path */

    char *path = NULL;
    if (up->path && (up->scheme == NULL || strcmp(up->scheme, "file") == 0)
	    && (up->server == NULL || *up->server == '\0'
		|| strcmp(up->server, "localhost") == 0))
	path = pin_strdup(up->path);

    xmlFreeURI(up);
    return path;
}

/* Fill '*stampp' from 'stp' */
static void
pin_xml_stamp_fill (pin_doc_stamp_t *stampp, const struct stat *stp)
{
    memset(stampp, 0, sizeof(*stampp));
    stampp->pds_kind = PDS_KIND_FILE;
    stampp->pds_dev = (uint64_t) stp->st_dev;
    stampp->pds_ino = (uint64_t) stp->st_ino;
    stampp->pds_size = (int64_t) stp->st_size;
#if defined(HAVE_STRUCT_STAT_ST_MTIM)
    stampp->pds_sec = (int64_t) stp->st_mtim.tv_sec;
    stampp->pds_nsec = stp->st_mtim.tv_nsec;
#elif defined(HAVE_STRUCT_STAT_ST_MTIMESPEC)
    stampp->pds_sec = (int64_t) stp->st_mtimespec.tv_sec;
    stampp->pds_nsec = stp->st_mtimespec.tv_nsec;
#else /* HAVE_STRUCT_STAT_ST_MTIMESPEC */
    stampp->pds_sec = (int64_t) stp->st_mtime;
#endif /* HAVE_STRUCT_STAT_ST_MTIM */
}

/* Make '*stampp' an error stamp for 'err' */
static void
pin_xml_stamp_error (pin_doc_stamp_t *stampp, int err)
{
    memset(stampp, 0, sizeof(*stampp));
    stampp->pds_kind = PDS_KIND_ERROR;
    stampp->pds_errno = err;
}

void
pin_xml_doc_stamp (const char *url, pin_doc_stamp_t *stampp)
{
    char *path = pin_xml_doc_path(url);
    struct stat st;

    if (path == NULL) {
	memset(stampp, 0, sizeof(*stampp));
	stampp->pds_kind = PDS_KIND_NONE;
    } else if (stat(path, &st) < 0) {
	pin_xml_stamp_error(stampp, errno);
    } else {
	pin_xml_stamp_fill(stampp, &st);
    }

    xo_free(path);
}

int
pin_xml_doc_stamp_equal (const pin_doc_stamp_t *ap,
			 const pin_doc_stamp_t *bp)
{
    if (ap->pds_kind != bp->pds_kind)
	return FALSE;
    if (ap->pds_kind == PDS_KIND_ERROR)
	return ap->pds_errno == bp->pds_errno;
    if (ap->pds_kind == PDS_KIND_NONE)
	return TRUE;

    return ap->pds_dev == bp->pds_dev && ap->pds_ino == bp->pds_ino
	&& ap->pds_size == bp->pds_size && ap->pds_sec == bp->pds_sec
	&& ap->pds_nsec == bp->pds_nsec;
}

/* libxslt's options; its own warning stands in for libxml2's */
#define PIN_XML_DOC_OPTIONS (XML_PARSE_NOENT | XML_PARSE_DTDLOAD \
	| XML_PARSE_DTDATTR | XML_PARSE_NOCDATA \
	| XML_PARSE_NOERROR | XML_PARSE_NOWARNING)

/*
 * Read 'url', filling '*stampp'.  A local file is read from the
 * descriptor it was fstat'd on, so the stamp is the state that was
 * read.
 */
static xmlDocPtr
pin_xml_read_document (const char *url, pin_doc_stamp_t *stampp)
{
    char *path = pin_xml_doc_path(url);
    if (path == NULL) {
	memset(stampp, 0, sizeof(*stampp));
	stampp->pds_kind = PDS_KIND_NONE;
	return xmlReadFile(url, NULL, PIN_XML_DOC_OPTIONS);
    }

    xmlDocPtr docp = NULL;
    struct stat st;
    int fd = open(path, O_RDONLY);

    if (fd < 0) {
	pin_xml_stamp_error(stampp, errno);
    } else if (fstat(fd, &st) < 0) {
	pin_xml_stamp_error(stampp, errno);
    } else {
	pin_xml_stamp_fill(stampp, &st);
	docp = xmlReadFd(fd, url, NULL, PIN_XML_DOC_OPTIONS);
    }

    if (fd >= 0)
	close(fd);
    xo_free(path);
    return docp;
}

nus_node_id_t
pin_xml_store_document (nus_workspace_t *pwp, const char *url,
			struct _xmlDoc *docp, pin_doc_stamp_t *stampp)
{
    xmlDocPtr readp = NULL;

    if (docp == NULL) {
	readp = pin_xml_read_document(url, stampp);
	if (readp == NULL)
	    return nus_node_id_null_atom();
	docp = readp;
    } else {
	memset(stampp, 0, sizeof(*stampp));
	stampp->pds_kind = PDS_KIND_NONE;
    }

    nus_output_t sink = { .no_funcs = NULL };
    nus_node_id_t root = nus_output_store_root(pwp);

    if (!nus_node_id_is_null(root)) {
	if (nus_output_store_init(&sink, pwp, root) < 0) {
	    nus_output_store_free_root(pwp, root);
	    root = nus_node_id_null_atom();
	} else {
	    /* A failed copy can leave part of the document; keep it */
	    pin_xml_store_copy(&sink, (xmlNodePtr) docp);
	    nus_output_free(&sink);
	}
    }

    if (readp)
	xmlFreeDoc(readp);
    return root;
}

xo_eval_ext_value_t
pin_dyn_store_nodes (xo_filter_data_t *dp, xmlNodeSetPtr setp)
{
    xo_eval_ext_value_t rv = { .xee_type = XO_EVAL_EXT_MISSING };
    nus_workspace_t *pwp = dp->xfd_workspace;
    nus_output_t sink = { .no_funcs = NULL };
    nus_node_id_t root = nus_node_id_null_atom();
    nus_node_id_t last = nus_node_id_null_atom();
    int count = setp ? setp->nodeNr : 0;

    /* With no exec state, nothing could free a fragment */
    if (dp->xfd_esp == NULL)
	return rv;

    xo_eval_ns_t ns = pin_filter_ns_alloc(dp);
    pin_filter_ns_t *nsp = pin_filter_ns_addr(dp, ns);
    if (nsp == NULL)
	return rv;

    for (int i = 0; i < count; i++) {
	xmlNodePtr nodep = setp->nodeTab[i];
	xo_eval_node_t node = pin_xml_origin(dp, nodep);

	if (node != 0) {
	    pin_filter_ns_append_id(nsp, nus_node_id(node));
	    continue;
	}

	if (nodep->type == XML_NAMESPACE_DECL)
	    continue;

	/* A doc (an RTF) becomes a fragment of its own */
	if (nodep->type == XML_DOCUMENT_NODE
		|| nodep->type == XML_HTML_DOCUMENT_NODE) {
	    nus_output_t dsink = { .no_funcs = NULL };
	    nus_node_id_t droot = pin_xml_store_frag(dp, &dsink);
	    if (nus_node_id_is_null(droot))
		continue;

	    pin_xml_store_copy(&dsink, nodep);
	    nus_output_free(&dsink);
	    pin_filter_ns_append_id(nsp, droot);
	    continue;
	}

	/* Other new nodes share one fragment, each a child of its root */
	if (nus_node_id_is_null(root)) {
	    root = pin_xml_store_frag(dp, &sink);
	    if (nus_node_id_is_null(root))
		continue;
	}

	/* A failed copy can leave part of a node; it's still a node */
	pin_xml_store_copy(&sink, nodep);
	nus_node_id_t newlast = pin_xml_store_last(pwp, root, last);
	if (!nus_node_id_equal(newlast, last))
	    pin_filter_ns_append_id(nsp, newlast);
	last = newlast;
    }

    if (!nus_node_id_is_null(root))
	nus_output_free(&sink);

    rv.xee_type = XO_EVAL_EXT_NODESET;
    rv.xee_ns = ns;
    return rv;
}
