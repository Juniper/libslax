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
 * Navigation over the node store; see pin_nav.h.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "slaxconfig.h"
#include <parrotdb/pacommon.h>
#include <parrotdb/paconfig.h>
#include <parrotdb/pammap.h>
#include <parrotdb/pafixed.h>
#include <parrotdb/paarb.h>

#include <libxo/xo.h>
#include <libxo/xo_buf.h>

#include <libpin/pin_common.h>
#include <libpin/pin_node.h>
#include <libpin/pin_workspace.h>
#include <libpin/pin_output.h>
#include <libpin/pin_nav.h>

/* The text of a text, unescaped text, or attribute node */
static inline const char *
pin_nav_own_text (pin_workspace_t *pwp, pin_node_t *nodep)
{
    return pin_textpool_string(pwp, pa_arb_atom_of(pin_node_text(nodep)));
}

void
pin_nav_text_collect (pin_workspace_t *pwp, pin_node_t *nodep,
                      xo_buffer_t *xbp)
{
    pin_depth_t depth = nodep->pn_depth;

    for (pin_node_id_t cid = pin_node_child(nodep);
            !pin_node_id_is_null(cid); ) {
        pin_node_t *child = pin_node_addr(pwp, cid);
        if (child == NULL || child->pn_depth <= depth)
            break;

        if (child->pn_type == PIN_TYPE_TEXT
                || child->pn_type == PIN_TYPE_UNESC) {
            const char *text = pin_nav_own_text(pwp, child);
            if (text)
                xo_buf_append(xbp, text, (ssize_t) strlen(text));
        } else if (child->pn_type == PIN_TYPE_ELT)
            pin_nav_text_collect(pwp, child, xbp);

        cid = child->pn_next;
    }
}

const char *
pin_nav_node_text (pin_workspace_t *pwp, pin_node_id_t nid,
                   xo_buffer_t *xbp)
{
    pin_node_t *nodep = pin_node_addr(pwp, nid);
    if (nodep == NULL)
        return NULL;

    if (nodep->pn_type == PIN_TYPE_ATTRIB || nodep->pn_type == PIN_TYPE_TEXT
            || nodep->pn_type == PIN_TYPE_UNESC) {
        const char *text = pin_nav_own_text(pwp, nodep);
        return (text && *text) ? text : NULL;
    }

    xo_off_t off = xo_buf_offset(xbp);
    pin_nav_text_collect(pwp, nodep, xbp);
    if (xo_buf_offset(xbp) == off)
        return NULL;

    xo_buf_append(xbp, "", 1);
    return xo_buf_data(xbp, off);
}

const char *
pin_nav_string_value (pin_workspace_t *pwp, pin_node_t *nodep,
                      xo_buffer_t *xbp)
{
    switch (nodep->pn_type) {
    case PIN_TYPE_TEXT:
    case PIN_TYPE_UNESC:
    case PIN_TYPE_ATTRIB:;
        const char *text = pin_nav_own_text(pwp, nodep);
        return text ? text : "";

    case PIN_TYPE_ELT:
    case PIN_TYPE_ROOT:
        xo_buf_reset(xbp);
        pin_nav_text_collect(pwp, nodep, xbp);
        xo_buf_append(xbp, "", 1);
        return xo_buf_data(xbp, 0);
    }

    return "";
}

const char *
pin_nav_node_name (pin_workspace_t *pwp, pin_node_t *nodep,
                   xo_buffer_t *xbp)
{
    if (pin_name_id_is_null(nodep->pn_name))
        return "";

    if (nodep->pn_type != PIN_TYPE_ELT && nodep->pn_type != PIN_TYPE_ATTRIB
            && nodep->pn_type != PIN_TYPE_PI)
        return "";

    const char *name = pin_namepool_string(pwp, nodep->pn_name);
    if (name == NULL)
        return "";

    if (nodep->pn_type == PIN_TYPE_PI || nodep->pn_ns_map == PA_NULL_ATOM)
        return name;

    pin_ns_map_t *mp = pin_ns_map_addr(pwp, pin_ns_map_id(nodep->pn_ns_map));
    const char *prefix = mp ? pin_namepool_string(pwp, mp->pnm_prefix) : NULL;
    if (prefix == NULL || *prefix == '\0')
        return name;

    xo_buf_reset(xbp);
    xo_buf_append_str(xbp, prefix);
    xo_buf_append(xbp, ":", 1);
    xo_buf_append_str(xbp, name);
    xo_buf_append(xbp, "", 1);
    return xo_buf_data(xbp, 0);
}

pin_name_id_t
pin_nav_node_uri (pin_workspace_t *pwp, pin_node_t *nodep)
{
    if (nodep->pn_ns_map == PA_NULL_ATOM)
        return pin_name_id_null_atom();

    pin_ns_map_t *mp = pin_ns_map_addr(pwp, pin_ns_map_id(nodep->pn_ns_map));
    return mp ? mp->pnm_uri : pin_name_id_null_atom();
}

void
pin_nav_node_ns (pin_workspace_t *pwp, pin_node_t *nodep,
                 const char **prefixp, const char **urip)
{
    *prefixp = *urip = NULL;

    if (nodep->pn_ns_map == PA_NULL_ATOM)
        return;

    pin_ns_map_t *mp = pin_ns_map_addr(pwp, pin_ns_map_id(nodep->pn_ns_map));
    if (mp == NULL)
        return;

    *prefixp = pin_namepool_string(pwp, mp->pnm_prefix);
    *urip = pin_namepool_string(pwp, mp->pnm_uri);
}

/*
 * Return the first direct child element of nodep in no namespace
 * named step_name, or null.
 */
static pin_node_id_t
pin_nav_child_named (pin_workspace_t *pwp, pin_node_t *nodep,
                     pin_name_id_t step_name)
{
    pin_depth_t depth = nodep->pn_depth;

    for (pin_node_id_t cid = pin_node_child(nodep);
            !pin_node_id_is_null(cid); ) {
        pin_node_t *child = pin_node_addr(pwp, cid);
        if (child == NULL || child->pn_depth <= depth)
            break;

        if (child->pn_type == PIN_TYPE_ELT
                && child->pn_ns_map == PA_NULL_ATOM
                && pin_name_id_equal(child->pn_name, step_name))
            return cid;

        cid = child->pn_next;
    }

    return pin_node_id_null_atom();
}

pin_node_id_t
pin_nav_node_at_path (pin_workspace_t *pwp, pin_node_id_t start,
                      const char *path, size_t plen)
{
    pin_node_id_t target = start;
    const char *cp = path;
    size_t remaining = plen;

    while (remaining > 0) {
        const char *slash = memchr(cp, '/', remaining);
        size_t step_len = slash ? (size_t) (slash - cp) : remaining;

        if (step_len == 2 && cp[0] == '.' && cp[1] == '.') {
            pin_node_t *nodep = pin_node_addr(pwp, target);
            if (nodep == NULL || pin_node_id_is_null(nodep->pn_parent))
                return pin_node_id_null_atom();
            target = nodep->pn_parent;

        } else if (step_len > 0 && !(step_len == 1 && cp[0] == '.')) {
            char stepbuf[step_len + 1];
            memcpy(stepbuf, cp, step_len);
            stepbuf[step_len] = '\0';

            pin_name_id_t step_name = pin_namepool_atom(pwp, stepbuf, FALSE);
            pin_node_t *nodep = pin_node_addr(pwp, target);
            if (nodep == NULL || pin_name_id_is_null(step_name))
                return pin_node_id_null_atom();

            target = pin_nav_child_named(pwp, nodep, step_name);
            if (pin_node_id_is_null(target))
                return target;
        }

        if (slash == NULL)
            break;
        remaining -= step_len + 1;
        cp = slash + 1;
    }

    return target;
}

uint32_t
pin_nav_node_height (pin_workspace_t *pwp, pin_node_id_t id)
{
    uint32_t height = 0;

    for (;;) {
        pin_node_t *nodep = pin_node_addr(pwp, id);
        if (nodep == NULL || pin_node_id_is_null(nodep->pn_parent))
            break;
        id = nodep->pn_parent;
        height += 1;
    }

    return height;
}

/* The raw atom of an id, for ordering ids */
static inline pa_atom_t
pin_nav_id_atom (pin_node_id_t id)
{
    return pa_fixed_atom_of(pin_node_id_atom_of(id));
}

/*
 * Lift the deeper node to the other's height, then both together
 * until they share a parent, and see which of those two siblings
 * comes first.  An ancestor comes before its descendants.  Attributes
 * are the first children in the store, so they come before the
 * element's other children, as XPath wants.
 */
int
pin_nav_doc_compare (pin_workspace_t *pwp, pin_node_id_t id1,
                     pin_node_id_t id2)
{
    pin_node_id_t orig1 = id1;

    if (pin_node_id_equal(id1, id2))
        return 0;

    uint32_t height1 = pin_nav_node_height(pwp, id1);
    uint32_t height2 = pin_nav_node_height(pwp, id2);

    for ( ; height1 > height2; height1--)
        id1 = pin_nav_node_parent(pwp, id1);
    for ( ; height2 > height1; height2--)
        id2 = pin_nav_node_parent(pwp, id2);

    if (pin_node_id_equal(id1, id2))	/* One is the other's ancestor */
        return pin_node_id_equal(orig1, id1) ? -1 : 1;

    for (;;) {
        pin_node_id_t parent1 = pin_nav_node_parent(pwp, id1);
        pin_node_id_t parent2 = pin_nav_node_parent(pwp, id2);
        if (pin_node_id_equal(parent1, parent2))
            break;
        id1 = parent1;
        id2 = parent2;
    }

    pin_node_t *pnp = pin_node_addr(pwp, pin_nav_node_parent(pwp, id1));
    if (pnp == NULL)			/* Different trees */
        return (pin_nav_id_atom(id1) < pin_nav_id_atom(id2)) ? -1 : 1;

    pin_node_id_t cid = pin_node_child(pnp);
    while (!pin_node_id_is_null(cid)) {
        if (pin_node_id_equal(cid, id1))
            return -1;
        if (pin_node_id_equal(cid, id2))
            return 1;

        pin_node_t *child = pin_node_addr(pwp, cid);
        if (child == NULL || child->pn_depth <= pnp->pn_depth)
            break;
        cid = child->pn_next;
    }

    return 0;
}

/*
 * A merge sort, since qsort() can't pass the workspace along to the
 * compare function.
 */
void
pin_nav_doc_sort (pin_workspace_t *pwp, pin_node_id_t *ids,
                  pin_node_id_t *tmp, uint32_t count)
{
    if (count < 2)
        return;

    uint32_t half = count / 2;
    pin_nav_doc_sort(pwp, ids, tmp, half);
    pin_nav_doc_sort(pwp, ids + half, tmp, count - half);

    uint32_t i = 0, j = half, k = 0;
    while (i < half && j < count) {
        if (pin_nav_doc_compare(pwp, ids[i], ids[j]) <= 0)
            tmp[k++] = ids[i++];
        else
            tmp[k++] = ids[j++];
    }
    while (i < half)
        tmp[k++] = ids[i++];
    while (j < count)
        tmp[k++] = ids[j++];

    memcpy(ids, tmp, count * sizeof(*ids));
}

int
pin_nav_id_cmp (const void *one, const void *two)
{
    pa_atom_t atom1 = pin_nav_id_atom(*(const pin_node_id_t *) one);
    pa_atom_t atom2 = pin_nav_id_atom(*(const pin_node_id_t *) two);

    return (atom1 < atom2) ? -1 : (atom1 > atom2);
}

int
pin_nav_has_ancestor (pin_workspace_t *pwp, pin_node_id_t id,
                      const pin_node_id_t *ids, uint32_t count)
{
    for (id = pin_nav_node_parent(pwp, id); !pin_node_id_is_null(id);
            id = pin_nav_node_parent(pwp, id)) {
        if (bsearch(&id, ids, count, sizeof(id), pin_nav_id_cmp))
            return TRUE;
    }

    return FALSE;
}

int
pin_nav_test_node (pin_workspace_t *pwp, const pin_nav_test_t *ptp,
                   pin_node_t *nodep)
{
    switch (ptp->pnvt_type) {
    case PIN_NAV_TEST_NODE:
        return TRUE;

    case PIN_NAV_TEST_TEXT:
        return nodep->pn_type == PIN_TYPE_TEXT
            || nodep->pn_type == PIN_TYPE_UNESC;

    case PIN_NAV_TEST_COMMENT:
        return nodep->pn_type == PIN_TYPE_COMMENT;

    case PIN_NAV_TEST_STAR:
        return nodep->pn_type == ptp->pnvt_principal;

    case PIN_NAV_TEST_NAME:
        if (nodep->pn_type != ptp->pnvt_principal)
            return FALSE;
        if (!ptp->pnvt_ns_star
                && !pin_name_id_equal(nodep->pn_name, ptp->pnvt_name))
            return FALSE;
        return pin_name_id_equal(pin_nav_node_uri(pwp, nodep),
                                 ptp->pnvt_uri);
    }

    return FALSE;
}

/*
 * The state of one pin_nav_step, so the axis walkers take one
 * argument for the test and the result.
 */
typedef struct pin_nav_step_s {
    pin_workspace_t *pnst_workspace;	/* Where the nodes are */
    const pin_nav_test_t *pnst_test;	/* The node test */
    pin_nav_add_func_t pnst_add;	/* Takes each node that passes */
    void *pnst_opaque;			/* For pnst_add */
} pin_nav_step_t;

static int
pin_nav_step_add (pin_nav_step_t *psp, pin_node_id_t id, pin_node_t *nodep)
{
    if (!pin_nav_test_node(psp->pnst_workspace, psp->pnst_test, nodep))
        return 0;

    return psp->pnst_add(psp->pnst_opaque, id);
}

static int
pin_nav_step_descend (pin_nav_step_t *psp, pin_node_t *nodep)
{
    pin_workspace_t *pwp = psp->pnst_workspace;
    pin_node_id_t cid = pin_node_child(nodep);

    while (!pin_node_id_is_null(cid)) {
        pin_node_t *child = pin_node_addr(pwp, cid);
        if (child == NULL || child->pn_depth <= nodep->pn_depth)
            break;

        if (pin_nav_is_child_type(child->pn_type)) {
            if (pin_nav_step_add(psp, cid, child) < 0)
                return -1;
            if (pin_nav_step_descend(psp, child) < 0)
                return -1;
        }

        cid = child->pn_next;
    }

    return 0;
}

/*
 * The following-sibling or preceding-sibling axis, in axis order:
 * the preceding ones nearest first.  An attribute has no siblings.
 */
static int
pin_nav_step_sibling (pin_nav_step_t *psp, pin_node_id_t id,
                      pin_node_t *nodep, int preceding)
{
    pin_workspace_t *pwp = psp->pnst_workspace;

    if (!pin_nav_is_child_type(nodep->pn_type)
            || pin_node_id_is_null(nodep->pn_parent))
        return 0;

    pin_node_t *pnp = pin_node_addr(pwp, nodep->pn_parent);
    if (pnp == NULL)
        return 0;

    if (!preceding) {
        for (pin_node_id_t cid = nodep->pn_next; !pin_node_id_is_null(cid); ) {
            pin_node_t *child = pin_node_addr(pwp, cid);
            if (child == NULL || child->pn_depth <= pnp->pn_depth)
                break;
            if (pin_nav_is_child_type(child->pn_type)
                    && pin_nav_step_add(psp, cid, child) < 0)
                return -1;
            cid = child->pn_next;
        }
        return 0;
    }

    /* Collect the ones before 'id', then add them nearest first */
    uint32_t ids_count = 0, ids_max = 0;
    pin_node_id_t *ids = NULL;
    int rc = 0;

    for (pin_node_id_t cid = pin_node_child(pnp);
            !pin_node_id_is_null(cid) && !pin_node_id_equal(cid, id); ) {
        pin_node_t *child = pin_node_addr(pwp, cid);
        if (child == NULL || child->pn_depth <= pnp->pn_depth)
            break;

        if (pin_nav_is_child_type(child->pn_type)) {
            if (ids_count == ids_max) {
                ids_max = ids_max ? ids_max * 2 : 16;
                pin_node_id_t *newp = realloc(ids, ids_max * sizeof(*ids));
                if (newp == NULL) {
                    free(ids);
                    return -1;
                }
                ids = newp;
            }
            ids[ids_count] = cid;
            ids_count += 1;
        }

        cid = child->pn_next;
    }

    for (uint32_t i = ids_count; i > 0 && rc == 0; i--)
        rc = pin_nav_step_add(psp, ids[i - 1],
                              pin_node_addr(pwp, ids[i - 1]));

    free(ids);
    return rc;
}

int
pin_nav_step (pin_workspace_t *pwp, pin_node_id_t id, pin_nav_axis_t axis,
              const pin_nav_test_t *ptp, pin_nav_add_func_t add_func,
              void *opaque)
{
    pin_nav_step_t step = {
        .pnst_workspace = pwp,
        .pnst_test = ptp,
        .pnst_add = add_func,
        .pnst_opaque = opaque,
    };
    pin_node_t *nodep = pin_node_addr(pwp, id);
    if (nodep == NULL)
        return -1;

    switch (axis) {
    case PIN_NAV_AXIS_SELF:
        return pin_nav_step_add(&step, id, nodep);

    case PIN_NAV_AXIS_CHILD:
    case PIN_NAV_AXIS_ATTRIBUTE:;
        int want_attr = (axis == PIN_NAV_AXIS_ATTRIBUTE);
        pin_node_id_t cid = pin_node_child(nodep);

        while (!pin_node_id_is_null(cid)) {
            pin_node_t *child = pin_node_addr(pwp, cid);
            if (child == NULL || child->pn_depth <= nodep->pn_depth)
                break;

            if (want_attr ? child->pn_type == PIN_TYPE_ATTRIB
                    : pin_nav_is_child_type(child->pn_type)) {
                if (pin_nav_step_add(&step, cid, child) < 0)
                    return -1;
            }

            cid = child->pn_next;
        }
        return 0;

    case PIN_NAV_AXIS_PARENT:
        if (pin_node_id_is_null(nodep->pn_parent))
            return 0;

        return pin_nav_step_add(&step, nodep->pn_parent,
                                pin_node_addr(pwp, nodep->pn_parent));

    case PIN_NAV_AXIS_ANCESTOR:
    case PIN_NAV_AXIS_ANCESTOR_OR_SELF:
        if (axis == PIN_NAV_AXIS_ANCESTOR_OR_SELF
                && pin_nav_step_add(&step, id, nodep) < 0)
            return -1;

        for (pin_node_id_t pid = nodep->pn_parent;
                !pin_node_id_is_null(pid); ) {
            pin_node_t *pnp = pin_node_addr(pwp, pid);
            if (pnp == NULL)
                break;
            if (pin_nav_step_add(&step, pid, pnp) < 0)
                return -1;
            pid = pnp->pn_parent;
        }
        return 0;

    case PIN_NAV_AXIS_DESCENDANT:
    case PIN_NAV_AXIS_DESCENDANT_OR_SELF:
        if (axis == PIN_NAV_AXIS_DESCENDANT_OR_SELF
                && pin_nav_step_add(&step, id, nodep) < 0)
            return -1;

        return pin_nav_step_descend(&step, nodep);

    case PIN_NAV_AXIS_FOLLOWING_SIBLING:
    case PIN_NAV_AXIS_PRECEDING_SIBLING:
        return pin_nav_step_sibling(&step, id, nodep,
                                    axis == PIN_NAV_AXIS_PRECEDING_SIBLING);
    }

    return -1;
}

size_t
pin_nav_format_attrib (char *buf, size_t size, size_t pos,
                       const char *name, const char *value)
{
    size_t start = pos;

    if (pos > 0 && pos < size)
        buf[pos++] = ' ';

    for (const char *cp = name; *cp && pos < size; cp++)
        buf[pos++] = *cp;
    if (pos < size)
        buf[pos++] = '=';
    if (pos < size)
        buf[pos++] = '"';

    for (const char *cp = value; *cp && pos < size; cp++) {
        const char *esc = pin_output_escape_char((unsigned char) *cp, 1);
        if (esc == NULL)
            buf[pos++] = *cp;
        else {
            size_t elen = strlen(esc);
            if (pos + elen <= size) {
                memcpy(buf + pos, esc, elen);
                pos += elen;
            } else
                pos = size;
        }
    }

    if (pos + 2 > size) {		/* No room for the quote and NUL */
        if (start < size)
            buf[start] = '\0';
        return start;
    }

    buf[pos++] = '"';
    buf[pos] = '\0';
    return pos;
}

/*
 * Add an element's namespace declaration (a PIN_TYPE_NS node) to
 * the attribute text in "buf", as an "xmlns" pair.
 */
static size_t
pin_nav_format_ns (pin_workspace_t *pwp, pin_node_t *nsp,
                   char *buf, size_t size, size_t pos)
{
    pin_ns_map_t *mp = pin_ns_map_addr(pwp, pin_node_ns_contents(nsp));
    if (mp == NULL)
        return pos;

    const char *prefix = pin_namepool_string(pwp, mp->pnm_prefix);
    const char *uri = pin_namepool_string(pwp, mp->pnm_uri);
    char name[256];

    if (prefix == NULL || *prefix == '\0')
        snprintf(name, sizeof(name), "xmlns");
    else if (snprintf(name, sizeof(name), "xmlns:%s", prefix)
            >= (int) sizeof(name))
        return pos;

    return pin_nav_format_attrib(buf, size, pos, name, uri ? uri : "");
}

/*
 * Return TRUE if a namespace node for "prefix" is on an element from
 * "nodep" up to, but not including, "stop": a nearer declaration
 * that hides one on "stop".
 */
static int
pin_nav_ns_hidden (pin_workspace_t *pwp, pin_node_t *nodep,
                   pin_node_t *stop, pin_name_id_t prefix)
{
    for (pin_node_t *curp = nodep; curp && curp != stop;
            curp = pin_node_addr(pwp, curp->pn_parent)) {
        for (pin_node_t *cp = pin_node_addr(pwp, pin_node_child(curp));
                cp && cp->pn_type == PIN_TYPE_NS;
                cp = pin_node_addr(pwp, cp->pn_next)) {
            pin_ns_map_t *mp = pin_ns_map_addr(pwp, pin_node_ns_contents(cp));
            if (mp && pin_name_id_equal(mp->pnm_prefix, prefix))
                return TRUE;
        }

        if (pin_node_id_is_null(curp->pn_parent))
            break;
    }

    return FALSE;
}

/*
 * Add the namespaces in scope on an element from its ancestors, less
 * any it or a nearer ancestor declares, to the attribute text in
 * "buf".  The output drops any already in scope there.
 */
static size_t
pin_nav_format_inherited_ns (pin_workspace_t *pwp, pin_node_t *nodep,
                             char *buf, size_t size, size_t pos)
{
    for (pin_node_t *ancp = pin_node_addr(pwp, nodep->pn_parent); ancp;
            ancp = pin_node_addr(pwp, ancp->pn_parent)) {
        for (pin_node_t *cp = pin_node_addr(pwp, pin_node_child(ancp));
                cp && cp->pn_type == PIN_TYPE_NS;
                cp = pin_node_addr(pwp, cp->pn_next)) {
            pin_ns_map_t *mp = pin_ns_map_addr(pwp, pin_node_ns_contents(cp));
            if (mp && !pin_nav_ns_hidden(pwp, nodep, ancp, mp->pnm_prefix))
                pos = pin_nav_format_ns(pwp, cp, buf, size, pos);
        }

        if (pin_node_id_is_null(ancp->pn_parent))
            break;
    }

    return pos;
}

/*
 * Emit one node and its subtree.  Children are walked via
 * pin_node_child + pn_next (the sibling chain), never pn_next of the
 * node itself, which links to its siblings.
 */
static void
pin_nav_emit_node_r (pin_workspace_t *pwp, pin_node_id_t nid,
                     const pin_nav_sink_t *sinkp, void *opaque, int top)
{
    pin_node_t *nodep = pin_node_addr(pwp, nid);
    if (nodep == NULL)
        return;

    if (nodep->pn_type == PIN_TYPE_ELT) {
        char abuf[4096];
        size_t apos = 0;
        pin_depth_t elt_depth = nodep->pn_depth;
        const char *tag = pin_namepool_string(pwp, nodep->pn_name);
        const char *prefix, *uri;
        pin_nav_node_ns(pwp, nodep, &prefix, &uri);

        for (pin_node_id_t aid = pin_node_child(nodep);
                !pin_node_id_is_null(aid); ) {
            pin_node_t *ap = pin_node_addr(pwp, aid);
            if (ap == NULL || ap->pn_depth <= elt_depth)
                break;

            if (ap->pn_type == PIN_TYPE_NS)
                apos = pin_nav_format_ns(pwp, ap, abuf, sizeof(abuf), apos);
            else if (ap->pn_type == PIN_TYPE_ATTRIB) {
                const char *aname = pin_namepool_string(pwp, ap->pn_name);
                const char *aval = pin_nav_own_text(pwp, ap);
                const char *apfx, *auri;
                char qname[512];

                pin_nav_node_ns(pwp, ap, &apfx, &auri);
                if (aname && apfx && auri
                        && snprintf(qname, sizeof(qname), "%s:%s", apfx, aname)
                        < (int) sizeof(qname))
                    aname = qname;

                if (aname && aval)
                    apos = pin_nav_format_attrib(abuf, sizeof(abuf), apos,
                                                 aname, aval);
            }

            aid = ap->pn_next;
        }

        if (top)
            apos = pin_nav_format_inherited_ns(pwp, nodep, abuf,
                                               sizeof(abuf), apos);

        char *attribs = apos > 0 ? strndup(abuf, apos) : NULL;
        sinkp->pnvs_open(opaque, nodep->pn_name, uri ? prefix : NULL, tag,
                         attribs);
        free(attribs);

        for (pin_node_id_t cid = pin_node_child(nodep);
                !pin_node_id_is_null(cid); ) {
            pin_node_t *child = pin_node_addr(pwp, cid);
            if (child == NULL || child->pn_depth <= elt_depth)
                break;
            if (child->pn_type != PIN_TYPE_ATTRIB
                    && child->pn_type != PIN_TYPE_NS)
                pin_nav_emit_node_r(pwp, cid, sinkp, opaque, FALSE);
            cid = child->pn_next;
        }

        sinkp->pnvs_close(opaque, tag);

    } else if (nodep->pn_type == PIN_TYPE_ATTRIB) {
        const char *aname = pin_namepool_string(pwp, nodep->pn_name);
        const char *aval = pin_nav_own_text(pwp, nodep);
        const char *prefix, *uri;
        pin_nav_node_ns(pwp, nodep, &prefix, &uri);
        if (aname)
            sinkp->pnvs_attrib(opaque, prefix, uri, aname, aval ? aval : "");

    } else if (nodep->pn_type == PIN_TYPE_TEXT
            || nodep->pn_type == PIN_TYPE_UNESC) {
        const char *text = pin_nav_own_text(pwp, nodep);
        if (text)
            sinkp->pnvs_text(opaque, text, strlen(text), nodep->pn_type);

    } else if (nodep->pn_type == PIN_TYPE_COMMENT
            || nodep->pn_type == PIN_TYPE_PI) {
        const char *text = pin_textpool_string(pwp, nodep->pn_contents);
        if (text)
            sinkp->pnvs_text(opaque, text, strlen(text), nodep->pn_type);

    } else if (nodep->pn_type == PIN_TYPE_ROOT) {
        /*
         * Stop at the child that was last when we started, since a
         * fragment can be appended to itself.
         */
        pin_depth_t root_depth = nodep->pn_depth;
        pin_node_id_t last = pin_node_id_null_atom();
        for (pin_node_id_t cid = pin_node_child(nodep);
                !pin_node_id_is_null(cid); ) {
            pin_node_t *child = pin_node_addr(pwp, cid);
            if (child == NULL || child->pn_depth <= root_depth)
                break;
            last = cid;
            cid = child->pn_next;
        }

        for (pin_node_id_t cid = pin_node_child(nodep);
                !pin_node_id_is_null(last) && !pin_node_id_is_null(cid); ) {
            pin_node_t *child = pin_node_addr(pwp, cid);
            if (child == NULL || child->pn_depth <= root_depth)
                break;
            pin_node_id_t next = child->pn_next;
            pin_nav_emit_node_r(pwp, cid, sinkp, opaque, TRUE);
            if (pin_node_id_equal(cid, last))
                break;
            cid = next;
        }
    }
}

void
pin_nav_emit_node (pin_workspace_t *pwp, pin_node_id_t nid,
                   const pin_nav_sink_t *sinkp, void *opaque)
{
    pin_nav_emit_node_r(pwp, nid, sinkp, opaque, TRUE);
}
