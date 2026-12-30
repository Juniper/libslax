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
 * The data adapter for libnus nodes.  A node is passed as its atom
 * number (the null atom is NULL), so nothing depends on where the
 * store keeps it.  The store has no line numbers, so a side table,
 * filled when a file is loaded, holds them.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "slaxconfig.h"
#include <libxml/parser.h>
#include <libxml/tree.h>
#include <parrotdb/pacommon.h>
#include <parrotdb/paconfig.h>
#include <parrotdb/pammap.h>
#include <parrotdb/pafixed.h>
#include <parrotdb/paarb.h>
#include <libnus/nus_common.h>
#include <libnus/nus_node.h>
#include <libnus/nus_workspace.h>
#include <libnus/nus_tree.h>
#include <libnus/nus_nav.h>
#include <libnus/nus_output.h>
#include <libnus/nus_output_store.h>
#include "yc_int.h"
#include "yc_data.h"

#define YC_XML_NS "http://www.w3.org/XML/1998/namespace"

struct yc_nus_s {
    pa_mmap_t *yn_mmap;
    nus_workspace_t *yn_work;
    nus_node_id_t *yn_roots;	/* Fragment roots, freed at close */
    unsigned yn_nroots;
    unsigned yn_maxroots;
    uint32_t *yn_lines;		/* Line of each element, by atom number */
    size_t yn_nlines;
};

static inline nus_node_id_t
yc_nus_id (yc_dnode_t node)
{
    return nus_node_id((pa_atom_t) (uintptr_t) node);
}

static inline yc_dnode_t
yc_nus_dnode (nus_node_id_t id)
{
    return (yc_dnode_t) (uintptr_t) pa_fixed_atom_of(nus_node_id_atom_of(id));
}

static inline nus_workspace_t *
yc_nus_work (void *ctx)
{
    return ((yc_nus_t *) ctx)->yn_work;
}

static inline nus_node_t *
yc_nus_node (void *ctx, yc_dnode_t node)
{
    return nus_node_addr(yc_nus_work(ctx), yc_nus_id(node));
}

/* The first element at or after "id" among a chain of siblings */
static yc_dnode_t
yc_nus_element (nus_workspace_t *pwp, nus_node_id_t id, nus_depth_t depth)
{
    while (!nus_node_id_is_null(id)) {
        nus_node_t *np = nus_node_addr(pwp, id);

        if (np == NULL || np->nn_depth != depth)
            return NULL;	/* The chain's end points back up */
        if (np->nn_type == NUS_TYPE_ELT)
            return yc_nus_dnode(id);
        id = np->nn_next;
    }
    return NULL;
}

static yc_dnode_t
yc_nus_first_child (void *ctx, yc_dnode_t node)
{
    nus_workspace_t *pwp = yc_nus_work(ctx);
    nus_node_t *np = yc_nus_node(ctx, node);

    return yc_nus_element(pwp, nus_node_child(np), np->nn_depth + 1);
}

static yc_dnode_t
yc_nus_next_sibling (void *ctx, yc_dnode_t node)
{
    nus_node_t *np = yc_nus_node(ctx, node);

    return yc_nus_element(yc_nus_work(ctx), np->nn_next, np->nn_depth);
}

static yc_dnode_t
yc_nus_parent (void *ctx, yc_dnode_t node)
{
    nus_workspace_t *pwp = yc_nus_work(ctx);
    nus_node_t *np = yc_nus_node(ctx, node);
    nus_node_t *pp = nus_node_addr(pwp, np->nn_parent);

    if (pp && pp->nn_type == NUS_TYPE_ELT)
        return yc_nus_dnode(np->nn_parent);
    return NULL;
}

static const char *
yc_nus_name (void *ctx, yc_dnode_t node)
{
    return nus_namepool_string(yc_nus_work(ctx),
                               yc_nus_node(ctx, node)->nn_name);
}

static const char *
yc_nus_namespace (void *ctx, yc_dnode_t node)
{
    const char *prefix, *uri;

    nus_nav_node_ns(yc_nus_work(ctx), yc_nus_node(ctx, node), &prefix, &uri);
    return (uri && *uri) ? uri : NULL;
}

/* The direct text and CDATA children; always a string unless malloc fails */
static char *
yc_nus_text (void *ctx, yc_dnode_t node)
{
    nus_workspace_t *pwp = yc_nus_work(ctx);
    nus_node_t *np = yc_nus_node(ctx, node);
    nus_depth_t depth = np->nn_depth;
    size_t len = 0, off = 0;
    char *out;

    for (int pass = 0; pass < 2; pass++) {
        for (nus_node_id_t cid = nus_node_child(np);
                !nus_node_id_is_null(cid); ) {
            nus_node_t *cp = nus_node_addr(pwp, cid);

            if (cp == NULL || cp->nn_depth <= depth)
                break;
            if (cp->nn_type == NUS_TYPE_TEXT || cp->nn_type == NUS_TYPE_UNESC) {
                const char *text = nus_textpool_string(pwp,
                                        pa_arb_atom_of(nus_node_text(cp)));

                if (text) {
                    size_t clen = strlen(text);

                    if (pass == 0)
                        len += clen;
                    else {
                        memcpy(out + off, text, clen);
                        off += clen;
                    }
                }
            }
            cid = cp->nn_next;
        }

        if (pass == 0) {
            out = malloc(len + 1);
            if (out == NULL)
                return NULL;
        }
    }

    out[off] = '\0';
    return out;
}

static int
yc_nus_attr (void *ctx, yc_dnode_t node, unsigned index,
             const char **nsp, const char **namep, char **valuep)
{
    nus_workspace_t *pwp = yc_nus_work(ctx);
    nus_node_t *np = yc_nus_node(ctx, node);
    nus_depth_t depth = np->nn_depth;

    if (!(np->nn_flags & NNF_ATTRIBS_PRESENT))
        return -1;

    for (nus_node_id_t cid = nus_node_child(np); !nus_node_id_is_null(cid); ) {
        nus_node_t *cp = nus_node_addr(pwp, cid);

        if (cp == NULL || cp->nn_depth <= depth)
            break;
        if (cp->nn_type == NUS_TYPE_ATTRIB) {
            if (index-- == 0) {
                const char *prefix, *uri;
                const char *value = nus_textpool_string(pwp,
                                        pa_arb_atom_of(nus_node_text(cp)));

                nus_nav_node_ns(pwp, cp, &prefix, &uri);
                *nsp = (uri && *uri) ? uri : NULL;
                *namep = nus_namepool_string(pwp, cp->nn_name);
                *valuep = strdup(value ? value : "");
                return 0;
            }
        } else if (cp->nn_type != NUS_TYPE_NS)
            break;		/* Attributes come first */
        cid = cp->nn_next;
    }

    return -1;
}

/*
 * Find the namespace declaration in scope at "np" for a prefix (NULL
 * or empty: the default) or, if "uri" is set, for a URI.  Returns the
 * map entry or NULL.
 */
static const nus_ns_map_t *
yc_nus_scope (nus_workspace_t *pwp, nus_node_t *np, const char *prefix,
              const char *uri)
{
    if (prefix && *prefix == '\0')
        prefix = NULL;

    for ( ; np; np = nus_node_addr(pwp, np->nn_parent)) {
        if (np->nn_type != NUS_TYPE_ELT)
            break;

        for (nus_node_id_t cid = nus_node_child(np);
                !nus_node_id_is_null(cid); ) {
            nus_node_t *cp = nus_node_addr(pwp, cid);

            if (cp == NULL || cp->nn_depth <= np->nn_depth)
                break;
            if (cp->nn_type == NUS_TYPE_NS) {
                const nus_ns_map_t *mp
                    = nus_ns_map_addr(pwp, nus_node_ns_contents(cp));
                const char *mpfx = mp ? nus_namepool_string(pwp,
                                                    mp->nnm_prefix) : NULL;
                const char *muri = mp ? nus_namepool_string(pwp,
                                                    mp->nnm_uri) : NULL;

                if (mp && muri && *muri) {
                    if (uri ? strcmp(muri, uri) == 0
                            : ((prefix == NULL && (mpfx == NULL || !*mpfx))
                               || (prefix && mpfx
                                   && strcmp(prefix, mpfx) == 0)))
                        return mp;
                }
            } else if (cp->nn_type != NUS_TYPE_ATTRIB)
                break;
            cid = cp->nn_next;
        }
    }

    return NULL;
}

static const char *
yc_nus_lookup_ns (void *ctx, yc_dnode_t node, const char *prefix)
{
    nus_workspace_t *pwp = yc_nus_work(ctx);
    const nus_ns_map_t *mp;

    if (prefix && strcmp(prefix, "xml") == 0)
        return YC_XML_NS;

    mp = yc_nus_scope(pwp, yc_nus_node(ctx, node), prefix, NULL);
    return mp ? nus_namepool_string(pwp, mp->nnm_uri) : NULL;
}

static unsigned
yc_nus_line (void *ctx, yc_dnode_t node)
{
    yc_nus_t *ynp = ctx;
    size_t atom = (size_t) (uintptr_t) node;

    return atom < ynp->yn_nlines ? ynp->yn_lines[atom] : 0;
}

/* Copy a string into the textpool; null atom on failure */
static pa_atom_t
yc_nus_text_atom (nus_workspace_t *pwp, const char *data)
{
    size_t len = strlen(data);
    pa_arb_atom_t atom = pa_arb_alloc(pwp->nw_textpool, len + 1);
    char *cp = pa_arb_atom_addr(pwp->nw_textpool, atom);

    if (cp == NULL)
        return PA_NULL_ATOM;
    memcpy(cp, data, len + 1);
    return pa_arb_atom_of(atom);
}

/* Make a node, set up as the last child of "parent" */
static nus_node_t *
yc_nus_new (nus_workspace_t *pwp, nus_node_id_t parent, nus_node_type_t type,
            nus_name_id_t name, pa_atom_t contents, nus_node_id_t *idp)
{
    nus_node_t *pp = nus_node_addr(pwp, parent);
    nus_node_t *np = nus_node_alloc(pwp, idp);

    if (pp == NULL || np == NULL)
        return NULL;

    np->nn_type = type;
    np->nn_flags = 0;
    np->nn_depth = pp->nn_depth + 1;
    np->nn_ns_map = PA_NULL_ATOM;
    np->nn_name = name;
    np->nn_contents = contents;
    nus_tree_append_child(pwp, parent, nus_node_id_null_atom(), *idp);
    return np;
}

static yc_dnode_t
yc_nus_add_child (void *ctx, yc_dnode_t parent, const char *ns,
                  const char *name, const char *text)
{
    nus_workspace_t *pwp = yc_nus_work(ctx);
    nus_node_id_t pid = yc_nus_id(parent), id, tid;
    nus_node_t *np, *pp = nus_node_addr(pwp, pid);
    nus_name_id_t nid = nus_namepool_atom(pwp, name, TRUE);

    np = yc_nus_new(pwp, pid, NUS_TYPE_ELT, nid, PA_NULL_ATOM, &id);
    if (np == NULL)
        return NULL;

    if (ns) {
        /* Use the namespace in scope, else declare it on the new element */
        const nus_ns_map_t *mp = yc_nus_scope(pwp, pp, NULL, ns);
        nus_ns_map_id_t mid;

        if (mp) {
            const char *pfx = nus_namepool_string(pwp, mp->nnm_prefix);

            mid = nus_ns_find(pwp, pfx, ns, TRUE);
        } else {
            nus_node_id_t xid;
            nus_node_t *xp;

            mid = nus_ns_find(pwp, NULL, ns, TRUE);
            xp = yc_nus_new(pwp, id, NUS_TYPE_NS, nus_name_id_null_atom(),
                            pa_fixed_atom_of(nus_ns_map_id_atom_of(mid)), &xid);
            if (xp == NULL)
                return NULL;
        }
        np = nus_node_addr(pwp, id);
        nus_node_set_ns_map(np, mid);
    }

    if (text && *text) {
        pa_atom_t atom = yc_nus_text_atom(pwp, text);

        if (yc_nus_new(pwp, id, NUS_TYPE_TEXT, nus_name_id_null_atom(), atom,
                       &tid) == NULL)
            return NULL;
    }

    return yc_nus_dnode(id);
}

static void
yc_nus_set_data_type (void *ctx, yc_dnode_t node, unsigned type)
{
    nus_node_set_data_type(yc_nus_node(ctx, node), (back_data_type_t) type);
}

static unsigned
yc_nus_data_type (void *ctx, yc_dnode_t node)
{
    return nus_node_data_type(yc_nus_node(ctx, node));
}

const yc_data_ops_t yc_data_nus_ops = {
    .ydo_version = YC_DATA_OPS_VERSION,
    .ydo_first_child = yc_nus_first_child,
    .ydo_next_sibling = yc_nus_next_sibling,
    .ydo_parent = yc_nus_parent,
    .ydo_name = yc_nus_name,
    .ydo_namespace = yc_nus_namespace,
    .ydo_text = yc_nus_text,
    .ydo_attr = yc_nus_attr,
    .ydo_lookup_ns = yc_nus_lookup_ns,
    .ydo_line = yc_nus_line,
    .ydo_add_child = yc_nus_add_child,
    .ydo_set_data_type = yc_nus_set_data_type,
    .ydo_data_type = yc_nus_data_type,
};

yc_nus_t *
yc_nus_open (void)
{
    yc_nus_t *ynp = calloc(1, sizeof(*ynp));

    if (ynp == NULL)
        return NULL;

    ynp->yn_mmap = pa_mmap_open(NULL, "ycdata", 0, 0644);
    if (ynp->yn_mmap)
        ynp->yn_work = nus_workspace_open(ynp->yn_mmap, "ycdata");
    if (ynp->yn_work == NULL) {
        yc_nus_close(ynp);
        return NULL;
    }
    return ynp;
}

void
yc_nus_close (yc_nus_t *ynp)
{
    if (ynp == NULL)
        return;

    for (unsigned i = 0; ynp->yn_work && i < ynp->yn_nroots; i++)
        nus_output_store_free_root(ynp->yn_work, ynp->yn_roots[i]);
    nus_workspace_close(ynp->yn_work);
    if (ynp->yn_mmap)
        pa_mmap_close(ynp->yn_mmap);
    free(ynp->yn_roots);
    free(ynp->yn_lines);
    free(ynp);
}

/* Send one libxml2 element, and what is under it, to the writer */
static int
yc_nus_feed (nus_output_writer_t *wrp, xmlNodePtr xp)
{
    xmlNsPtr nsp;
    xmlAttrPtr ap;
    xmlNodePtr cp;

    if (nus_output_open(wrp, xp->ns ? (const char *) xp->ns->prefix : NULL,
                        xp->ns ? (const char *) xp->ns->href : NULL,
                        (const char *) xp->name) < 0)
        return -1;

    for (nsp = xp->nsDef; nsp; nsp = nsp->next)
        if (nus_output_ns(wrp, (const char *) nsp->prefix,
                          (const char *) nsp->href) < 0)
            return -1;

    for (ap = xp->properties; ap; ap = ap->next) {
        xmlChar *value = xmlNodeListGetString(xp->doc, ap->children, 1);
        int rc = nus_output_attrib(wrp,
                        ap->ns ? (const char *) ap->ns->prefix : NULL,
                        ap->ns ? (const char *) ap->ns->href : NULL,
                        (const char *) ap->name,
                        value ? (const char *) value : "");

        xmlFree(value);
        if (rc < 0)
            return -1;
    }

    for (cp = xp->children; cp; cp = cp->next) {
        if (cp->type == XML_ELEMENT_NODE) {
            if (yc_nus_feed(wrp, cp) < 0)
                return -1;
        } else if ((cp->type == XML_TEXT_NODE
                    || cp->type == XML_CDATA_SECTION_NODE) && cp->content) {
            if (nus_output_text(wrp, (const char *) cp->content,
                                strlen((const char *) cp->content),
                                NUS_OUTPUT_TEXT_UNESC) < 0)
                return -1;
        }
    }

    return nus_output_close(wrp);
}

static void
yc_nus_set_line (yc_nus_t *ynp, nus_node_id_t id, unsigned line)
{
    size_t atom = pa_fixed_atom_of(nus_node_id_atom_of(id));

    if (atom >= ynp->yn_nlines) {
        size_t size = (atom + 1) * 2;
        uint32_t *lp = realloc(ynp->yn_lines, size * sizeof(*lp));

        if (lp == NULL)
            return;
        memset(lp + ynp->yn_nlines, 0,
               (size - ynp->yn_nlines) * sizeof(*lp));
        ynp->yn_lines = lp;
        ynp->yn_nlines = size;
    }
    ynp->yn_lines[atom] = line;
}

/* Record lines, walking the elements of both trees together */
static void
yc_nus_lines (yc_nus_t *ynp, nus_node_id_t id, xmlNodePtr xp)
{
    yc_dnode_t dn = yc_nus_dnode(id);
    long line = xmlGetLineNo(xp);
    xmlNodePtr cp;

    yc_nus_set_line(ynp, id, line > 0 ? (unsigned) line : 0);

    dn = yc_nus_first_child(ynp, dn);
    for (cp = xp->children; cp && dn; cp = cp->next) {
        if (cp->type != XML_ELEMENT_NODE)
            continue;
        yc_nus_lines(ynp, yc_nus_id(dn), cp);
        dn = yc_nus_next_sibling(ynp, dn);
    }
}

yc_dnode_t
yc_nus_load_xml (yc_nus_t *ynp, struct _xmlDoc *docp)
{
    xmlNodePtr top = xmlDocGetRootElement(docp);
    nus_workspace_t *pwp = ynp->yn_work;
    nus_node_id_t root = nus_output_store_root(pwp);
    nus_output_t sink;
    nus_output_writer_t writer;
    int rc;

    if (top == NULL || nus_node_id_is_null(root))
        return NULL;

    if (ynp->yn_nroots == ynp->yn_maxroots) {
        unsigned max = ynp->yn_maxroots ? ynp->yn_maxroots * 2 : 4;
        nus_node_id_t *rp = realloc(ynp->yn_roots, max * sizeof(*rp));

        if (rp == NULL)
            return NULL;
        ynp->yn_roots = rp;
        ynp->yn_maxroots = max;
    }
    ynp->yn_roots[ynp->yn_nroots++] = root;

    if (nus_output_store_init(&sink, pwp, root) < 0)
        return NULL;
    nus_output_writer_init(&writer, &sink);

    rc = nus_output_start(&writer);
    if (rc == 0)
        rc = yc_nus_feed(&writer, top);
    if (rc == 0)
        rc = nus_output_finish(&writer);

    nus_output_writer_cleanup(&writer);
    nus_output_free(&sink);
    if (rc < 0)
        return NULL;

    nus_node_t *rp = nus_node_addr(pwp, root);
    nus_node_id_t eid = nus_node_child(rp);

    yc_nus_lines(ynp, eid, top);
    return yc_nus_dnode(eid);
}

yc_dnode_t
yc_nus_load_file (yc_nus_t *ynp, const char *filename, int noblanks)
{
    xmlDocPtr docp = xmlReadFile(filename, NULL, XML_PARSE_NONET
                                 | (noblanks ? XML_PARSE_NOBLANKS : 0));
    yc_dnode_t dn;

    if (docp == NULL)
        return NULL;
    dn = yc_nus_load_xml(ynp, docp);
    xmlFreeDoc(docp);
    return dn;
}

/* Make libxml2 elements from the nus ones, for printing */
static void
yc_nus_copy (nus_workspace_t *pwp, nus_node_id_t id, xmlDocPtr docp,
             xmlNodePtr parent)
{
    nus_node_t *np = nus_node_addr(pwp, id);
    nus_depth_t depth = np->nn_depth;
    xmlNodePtr xp = xmlNewDocNode(docp, NULL,
            (const xmlChar *) nus_namepool_string(pwp, np->nn_name), NULL);
    const char *prefix, *uri;

    if (parent)
        xmlAddChild(parent, xp);
    else
        xmlDocSetRootElement(docp, xp);

    for (nus_node_id_t cid = nus_node_child(np); !nus_node_id_is_null(cid); ) {
        nus_node_t *cp = nus_node_addr(pwp, cid);

        if (cp == NULL || cp->nn_depth <= depth)
            break;
        if (cp->nn_type == NUS_TYPE_NS) {
            const nus_ns_map_t *mp
                = nus_ns_map_addr(pwp, nus_node_ns_contents(cp));
            const char *pfx = mp ? nus_namepool_string(pwp, mp->nnm_prefix)
                                 : NULL;
            const char *muri = mp ? nus_namepool_string(pwp, mp->nnm_uri)
                                  : NULL;

            if (muri)
                xmlNewNs(xp, (const xmlChar *) muri,
                         (pfx && *pfx) ? (const xmlChar *) pfx : NULL);
        }
        cid = cp->nn_next;
    }

    nus_nav_node_ns(pwp, np, &prefix, &uri);
    if (uri && *uri) {
        xmlNsPtr nsp = xmlSearchNsByHref(docp, xp, (const xmlChar *) uri);

        if (nsp)
            xmlSetNs(xp, nsp);
    }

    for (nus_node_id_t cid = nus_node_child(np); !nus_node_id_is_null(cid); ) {
        nus_node_t *cp = nus_node_addr(pwp, cid);

        if (cp == NULL || cp->nn_depth <= depth)
            break;
        if (cp->nn_type == NUS_TYPE_ATTRIB) {
            const char *aprefix, *auri;
            const char *value = nus_textpool_string(pwp,
                                    pa_arb_atom_of(nus_node_text(cp)));
            const xmlChar *aname = (const xmlChar *)
                nus_namepool_string(pwp, cp->nn_name);

            nus_nav_node_ns(pwp, cp, &aprefix, &auri);
            if (auri && *auri) {
                xmlNsPtr nsp = xmlSearchNsByHref(docp, xp,
                                                 (const xmlChar *) auri);

                xmlSetNsProp(xp, nsp, aname, (const xmlChar *) value);
            } else
                xmlSetProp(xp, aname, (const xmlChar *) value);
        } else if (cp->nn_type == NUS_TYPE_ELT) {
            yc_nus_copy(pwp, cid, docp, xp);
        } else if (cp->nn_type == NUS_TYPE_TEXT
                   || cp->nn_type == NUS_TYPE_UNESC) {
            const char *text = nus_textpool_string(pwp,
                                    pa_arb_atom_of(nus_node_text(cp)));

            if (text)
                xmlAddChild(xp, xmlNewDocText(docp, (const xmlChar *) text));
        }
        cid = cp->nn_next;
    }
}

struct _xmlDoc *
yc_nus_to_xml (yc_nus_t *ynp, yc_dnode_t top)
{
    xmlDocPtr docp = xmlNewDoc((const xmlChar *) "1.0");

    if (docp && top)
        yc_nus_copy(ynp->yn_work, yc_nus_id(top), docp, NULL);
    return docp;
}
