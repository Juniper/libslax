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
 * Navigation over the node store; see nus_nav.h.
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

#include <libnus/nus_common.h>
#include <libnus/nus_node.h>
#include <libnus/nus_workspace.h>
#include <libnus/nus_tree.h>
#include <libnus/nus_output.h>
#include <libnus/nus_nav.h>

/* The text of a text, unescaped text, or attribute node */
static inline const char *
nus_nav_own_text (nus_workspace_t *pwp, nus_node_t *nodep)
{
    return nus_textpool_string(pwp, pa_arb_atom_of(nus_node_text(nodep)));
}

void
nus_nav_text_collect (nus_workspace_t *pwp, nus_node_t *nodep,
                      xo_buffer_t *xbp)
{
    nus_depth_t depth = nodep->nn_depth;

    for (nus_node_id_t cid = nus_node_child(nodep);
            !nus_node_id_is_null(cid); ) {
        nus_node_t *child = nus_node_addr(pwp, cid);
        if (child == NULL || child->nn_depth <= depth)
            break;

        if (child->nn_type == NUS_TYPE_TEXT
                || child->nn_type == NUS_TYPE_UNESC) {
            const char *text = nus_nav_own_text(pwp, child);
            if (text)
                xo_buf_append(xbp, text, (ssize_t) strlen(text));
        } else if (child->nn_type == NUS_TYPE_ELT)
            nus_nav_text_collect(pwp, child, xbp);

        cid = child->nn_next;
    }
}

const char *
nus_nav_node_text (nus_workspace_t *pwp, nus_node_id_t nid,
                   xo_buffer_t *xbp)
{
    nus_node_t *nodep = nus_node_addr(pwp, nid);
    if (nodep == NULL)
        return NULL;

    if (nodep->nn_type == NUS_TYPE_ATTRIB || nodep->nn_type == NUS_TYPE_TEXT
            || nodep->nn_type == NUS_TYPE_UNESC) {
        const char *text = nus_nav_own_text(pwp, nodep);
        return (text && *text) ? text : NULL;
    }

    if (nodep->nn_type == NUS_TYPE_COMMENT || nodep->nn_type == NUS_TYPE_PI) {
        const char *text = nus_nav_string_value(pwp, nodep, xbp);
        return *text ? text : NULL;
    }

    xo_off_t off = xo_buf_offset(xbp);
    nus_nav_text_collect(pwp, nodep, xbp);
    if (xo_buf_offset(xbp) == off)
        return NULL;

    xo_buf_append(xbp, "", 1);
    return xo_buf_data(xbp, off);
}

/*
 * Return the target of PI nodep in xbp.  An input PI has no name; its
 * contents are "target\ncontent".
 */
static const char *
nus_nav_pi_target (nus_workspace_t *pwp, nus_node_t *nodep,
                   xo_buffer_t *xbp)
{
    if (!nus_name_id_is_null(nodep->nn_name)) {
        const char *name = nus_namepool_string(pwp, nodep->nn_name);
        return name ? name : "";
    }

    const char *text = nus_textpool_string(pwp, nodep->nn_contents);
    if (text == NULL)
        return "";

    const char *nl = strchr(text, '\n');
    size_t len = nl ? (size_t) (nl - text) : strlen(text);

    xo_buf_reset(xbp);
    xo_buf_append(xbp, text, len);
    xo_buf_append(xbp, "", 1);
    return xo_buf_data(xbp, 0);
}

const char *
nus_nav_string_value (nus_workspace_t *pwp, nus_node_t *nodep,
                      xo_buffer_t *xbp)
{
    switch (nodep->nn_type) {
    case NUS_TYPE_TEXT:
    case NUS_TYPE_UNESC:
    case NUS_TYPE_ATTRIB:;
        const char *text = nus_nav_own_text(pwp, nodep);
        return text ? text : "";

    case NUS_TYPE_COMMENT:
        text = nus_textpool_string(pwp, nodep->nn_contents);
        return text ? text : "";

    case NUS_TYPE_PI:
        text = nus_textpool_string(pwp, nodep->nn_contents);
        if (text == NULL)
            return "";
        if (nus_name_id_is_null(nodep->nn_name)) {
            const char *nl = strchr(text, '\n');
            return nl ? nl + 1 : "";
        }
        return text;

    case NUS_TYPE_ELT:
    case NUS_TYPE_ROOT:
        xo_buf_reset(xbp);
        nus_nav_text_collect(pwp, nodep, xbp);
        xo_buf_append(xbp, "", 1);
        return xo_buf_data(xbp, 0);
    }

    return "";
}

const char *
nus_nav_node_name (nus_workspace_t *pwp, nus_node_t *nodep,
                   xo_buffer_t *xbp)
{
    if (nodep->nn_type == NUS_TYPE_PI)
        return nus_nav_pi_target(pwp, nodep, xbp);

    if (nus_name_id_is_null(nodep->nn_name))
        return "";

    if (nodep->nn_type != NUS_TYPE_ELT && nodep->nn_type != NUS_TYPE_ATTRIB)
        return "";

    const char *name = nus_namepool_string(pwp, nodep->nn_name);
    if (name == NULL)
        return "";

    if (nodep->nn_ns_map == PA_NULL_ATOM)
        return name;

    nus_ns_map_t *mp = nus_ns_map_addr(pwp, nus_ns_map_id(nodep->nn_ns_map));
    const char *prefix = mp ? nus_namepool_string(pwp, mp->nnm_prefix) : NULL;
    if (prefix == NULL || *prefix == '\0')
        return name;

    xo_buf_reset(xbp);
    xo_buf_append_str(xbp, prefix);
    xo_buf_append(xbp, ":", 1);
    xo_buf_append_str(xbp, name);
    xo_buf_append(xbp, "", 1);
    return xo_buf_data(xbp, 0);
}

nus_name_id_t
nus_nav_node_uri (nus_workspace_t *pwp, nus_node_t *nodep)
{
    if (nodep->nn_ns_map == PA_NULL_ATOM)
        return nus_name_id_null_atom();

    nus_ns_map_t *mp = nus_ns_map_addr(pwp, nus_ns_map_id(nodep->nn_ns_map));
    return mp ? mp->nnm_uri : nus_name_id_null_atom();
}

void
nus_nav_node_ns (nus_workspace_t *pwp, nus_node_t *nodep,
                 const char **prefixp, const char **urip)
{
    *prefixp = *urip = NULL;

    if (nodep->nn_ns_map == PA_NULL_ATOM)
        return;

    nus_ns_map_t *mp = nus_ns_map_addr(pwp, nus_ns_map_id(nodep->nn_ns_map));
    if (mp == NULL)
        return;

    *prefixp = nus_namepool_string(pwp, mp->nnm_prefix);
    *urip = nus_namepool_string(pwp, mp->nnm_uri);
}

/*
 * Return the first direct child element of nodep named step_name, or
 * null.  It must be in no namespace, unless any_ns is set.
 */
static nus_node_id_t
nus_nav_child_named (nus_workspace_t *pwp, nus_node_t *nodep,
                     nus_name_id_t step_name, int any_ns)
{
    nus_depth_t depth = nodep->nn_depth;

    for (nus_node_id_t cid = nus_node_child(nodep);
            !nus_node_id_is_null(cid); ) {
        nus_node_t *child = nus_node_addr(pwp, cid);
        if (child == NULL || child->nn_depth <= depth)
            break;

        if (child->nn_type == NUS_TYPE_ELT
                && (any_ns || child->nn_ns_map == PA_NULL_ATOM)
                && nus_name_id_equal(child->nn_name, step_name))
            return cid;

        cid = child->nn_next;
    }

    return nus_node_id_null_atom();
}

nus_node_id_t
nus_nav_node_at_path (nus_workspace_t *pwp, nus_node_id_t start,
                      const char *path, size_t plen)
{
    nus_node_id_t target = start;
    const char *cp = path;
    size_t remaining = plen;

    while (remaining > 0) {
        const char *slash = memchr(cp, '/', remaining);
        size_t step_len = slash ? (size_t) (slash - cp) : remaining;

        if (step_len == 2 && cp[0] == '.' && cp[1] == '.') {
            nus_node_t *nodep = nus_node_addr(pwp, target);
            if (nodep == NULL || nus_node_id_is_null(nodep->nn_parent))
                return nus_node_id_null_atom();
            target = nodep->nn_parent;

        } else if (step_len > 0 && !(step_len == 1 && cp[0] == '.')) {
            char stepbuf[step_len + 1];
            memcpy(stepbuf, cp, step_len);
            stepbuf[step_len] = '\0';

            /* "*:name": the local name, in any namespace */
            int any_ns = (step_len > 2 && cp[0] == '*' && cp[1] == ':');
            const char *local = any_ns ? stepbuf + 2 : stepbuf;

            nus_name_id_t step_name = nus_namepool_atom(pwp, local, FALSE);
            nus_node_t *nodep = nus_node_addr(pwp, target);
            if (nodep == NULL || nus_name_id_is_null(step_name))
                return nus_node_id_null_atom();

            target = nus_nav_child_named(pwp, nodep, step_name, any_ns);
            if (nus_node_id_is_null(target))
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
nus_nav_node_height (nus_workspace_t *pwp, nus_node_id_t id)
{
    uint32_t height = 0;

    for (;;) {
        nus_node_t *nodep = nus_node_addr(pwp, id);
        if (nodep == NULL || nus_node_id_is_null(nodep->nn_parent))
            break;
        id = nodep->nn_parent;
        height += 1;
    }

    return height;
}

/* The raw atom of an id, for ordering ids */
static inline pa_atom_t
nus_nav_id_atom (nus_node_id_t id)
{
    return pa_fixed_atom_of(nus_node_id_atom_of(id));
}

/*
 * Lift the deeper node to the other's height, then both together
 * until they share a parent, and see which of those two siblings
 * comes first.  An ancestor comes before its descendants.  Attributes
 * are the first children in the store, so they come before the
 * element's other children, as XPath wants.
 */
int
nus_nav_doc_compare (nus_workspace_t *pwp, nus_node_id_t id1,
                     nus_node_id_t id2)
{
    nus_node_id_t orig1 = id1;

    if (nus_node_id_equal(id1, id2))
        return 0;

    uint32_t height1 = nus_nav_node_height(pwp, id1);
    uint32_t height2 = nus_nav_node_height(pwp, id2);

    for ( ; height1 > height2; height1--)
        id1 = nus_nav_node_parent(pwp, id1);
    for ( ; height2 > height1; height2--)
        id2 = nus_nav_node_parent(pwp, id2);

    if (nus_node_id_equal(id1, id2))	/* One is the other's ancestor */
        return nus_node_id_equal(orig1, id1) ? -1 : 1;

    for (;;) {
        nus_node_id_t parent1 = nus_nav_node_parent(pwp, id1);
        nus_node_id_t parent2 = nus_nav_node_parent(pwp, id2);
        if (nus_node_id_equal(parent1, parent2))
            break;
        id1 = parent1;
        id2 = parent2;
    }

    nus_node_t *pnp = nus_node_addr(pwp, nus_nav_node_parent(pwp, id1));
    if (pnp == NULL)			/* Different trees */
        return (nus_nav_id_atom(id1) < nus_nav_id_atom(id2)) ? -1 : 1;

    nus_node_id_t cid = nus_node_child(pnp);
    while (!nus_node_id_is_null(cid)) {
        if (nus_node_id_equal(cid, id1))
            return -1;
        if (nus_node_id_equal(cid, id2))
            return 1;

        nus_node_t *child = nus_node_addr(pwp, cid);
        if (child == NULL || child->nn_depth <= pnp->nn_depth)
            break;
        cid = child->nn_next;
    }

    return 0;
}

/*
 * A merge sort, since qsort() can't pass the workspace along to the
 * compare function.
 */
void
nus_nav_doc_sort (nus_workspace_t *pwp, nus_node_id_t *ids,
                  nus_node_id_t *tmp, uint32_t count)
{
    if (count < 2)
        return;

    uint32_t half = count / 2;
    nus_nav_doc_sort(pwp, ids, tmp, half);
    nus_nav_doc_sort(pwp, ids + half, tmp, count - half);

    uint32_t i = 0, j = half, k = 0;
    while (i < half && j < count) {
        if (nus_nav_doc_compare(pwp, ids[i], ids[j]) <= 0)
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
nus_nav_id_cmp (const void *one, const void *two)
{
    pa_atom_t atom1 = nus_nav_id_atom(*(const nus_node_id_t *) one);
    pa_atom_t atom2 = nus_nav_id_atom(*(const nus_node_id_t *) two);

    return (atom1 < atom2) ? -1 : (atom1 > atom2);
}

int
nus_nav_has_ancestor (nus_workspace_t *pwp, nus_node_id_t id,
                      const nus_node_id_t *ids, uint32_t count)
{
    for (id = nus_nav_node_parent(pwp, id); !nus_node_id_is_null(id);
            id = nus_nav_node_parent(pwp, id)) {
        if (bsearch(&id, ids, count, sizeof(id), nus_nav_id_cmp))
            return TRUE;
    }

    return FALSE;
}

/*
 * Return TRUE if PI nodep's target is 'target'.  An input PI has no
 * name; its contents are "target\ncontent".
 */
static int
nus_nav_pi_target_equal (nus_workspace_t *pwp, nus_node_t *nodep,
                         const char *target, size_t len)
{
    if (!nus_name_id_is_null(nodep->nn_name)) {
        const char *name = nus_namepool_string(pwp, nodep->nn_name);
        return name && strlen(name) == len && memcmp(name, target, len) == 0;
    }

    const char *text = nus_textpool_string(pwp, nodep->nn_contents);
    if (text == NULL)
        return FALSE;

    return strncmp(text, target, len) == 0
        && (text[len] == '\n' || text[len] == '\0');
}

int
nus_nav_test_node (nus_workspace_t *pwp, const nus_nav_test_t *ptp,
                   nus_node_t *nodep)
{
    switch (ptp->nnvt_type) {
    case NUS_NAV_TEST_NODE:
        return TRUE;

    case NUS_NAV_TEST_TEXT:
        return nodep->nn_type == NUS_TYPE_TEXT
            || nodep->nn_type == NUS_TYPE_UNESC;

    case NUS_NAV_TEST_COMMENT:
        return nodep->nn_type == NUS_TYPE_COMMENT;

    case NUS_NAV_TEST_PI:
        if (nodep->nn_type != NUS_TYPE_PI)
            return FALSE;
        if (ptp->nnvt_target == NULL)
            return TRUE;
        return nus_nav_pi_target_equal(pwp, nodep, ptp->nnvt_target,
                                       ptp->nnvt_target_len);

    case NUS_NAV_TEST_STAR:
        return nodep->nn_type == ptp->nnvt_principal;

    case NUS_NAV_TEST_NAME:
        if (nodep->nn_type != ptp->nnvt_principal)
            return FALSE;
        if (!ptp->nnvt_ns_star
                && !nus_name_id_equal(nodep->nn_name, ptp->nnvt_name))
            return FALSE;
        if (ptp->nnvt_any_ns)
            return TRUE;
        return nus_name_id_equal(nus_nav_node_uri(pwp, nodep),
                                 ptp->nnvt_uri);
    }

    return FALSE;
}

/*
 * The state of one nus_nav_step, so the axis walkers take one
 * argument for the test and the result.
 */
typedef struct nus_nav_step_s {
    nus_workspace_t *nnst_workspace;	/* Where the nodes are */
    const nus_nav_test_t *nnst_test;	/* The node test */
    nus_nav_add_func_t nnst_add;	/* Takes each node that passes */
    void *nnst_opaque;			/* For nnst_add */
} nus_nav_step_t;

static int
nus_nav_step_add (nus_nav_step_t *psp, nus_node_id_t id, nus_node_t *nodep)
{
    if (!nus_nav_test_node(psp->nnst_workspace, psp->nnst_test, nodep))
        return 0;

    return psp->nnst_add(psp->nnst_opaque, id);
}

static int
nus_nav_step_descend (nus_nav_step_t *psp, nus_node_t *nodep)
{
    nus_workspace_t *pwp = psp->nnst_workspace;
    nus_node_id_t cid = nus_node_child(nodep);

    while (!nus_node_id_is_null(cid)) {
        nus_node_t *child = nus_node_addr(pwp, cid);
        if (child == NULL || child->nn_depth <= nodep->nn_depth)
            break;

        if (nus_nav_is_child_type(child->nn_type)) {
            if (nus_nav_step_add(psp, cid, child) < 0)
                return -1;
            if (nus_nav_step_descend(psp, child) < 0)
                return -1;
        }

        cid = child->nn_next;
    }

    return 0;
}

/*
 * The following-sibling or preceding-sibling axis, in axis order:
 * the preceding ones nearest first.  An attribute has no siblings.
 */
static int
nus_nav_step_sibling (nus_nav_step_t *psp, nus_node_id_t id,
                      nus_node_t *nodep, int preceding)
{
    nus_workspace_t *pwp = psp->nnst_workspace;

    if (!nus_nav_is_child_type(nodep->nn_type)
            || nus_node_id_is_null(nodep->nn_parent))
        return 0;

    nus_node_t *pnp = nus_node_addr(pwp, nodep->nn_parent);
    if (pnp == NULL)
        return 0;

    if (!preceding) {
        for (nus_node_id_t cid = nodep->nn_next; !nus_node_id_is_null(cid); ) {
            nus_node_t *child = nus_node_addr(pwp, cid);
            if (child == NULL || child->nn_depth <= pnp->nn_depth)
                break;
            if (nus_nav_is_child_type(child->nn_type)
                    && nus_nav_step_add(psp, cid, child) < 0)
                return -1;
            cid = child->nn_next;
        }
        return 0;
    }

    /* Collect the ones before 'id', then add them nearest first */
    uint32_t ids_count = 0, ids_max = 0;
    nus_node_id_t *ids = NULL;
    int rc = 0;

    for (nus_node_id_t cid = nus_node_child(pnp);
            !nus_node_id_is_null(cid) && !nus_node_id_equal(cid, id); ) {
        nus_node_t *child = nus_node_addr(pwp, cid);
        if (child == NULL || child->nn_depth <= pnp->nn_depth)
            break;

        if (nus_nav_is_child_type(child->nn_type)) {
            if (ids_count == ids_max) {
                ids_max = ids_max ? ids_max * 2 : 16;
                nus_node_id_t *newp = realloc(ids, ids_max * sizeof(*ids));
                if (newp == NULL) {
                    free(ids);
                    return -1;
                }
                ids = newp;
            }
            ids[ids_count] = cid;
            ids_count += 1;
        }

        cid = child->nn_next;
    }

    for (uint32_t i = ids_count; i > 0 && rc == 0; i--)
        rc = nus_nav_step_add(psp, ids[i - 1],
                              nus_node_addr(pwp, ids[i - 1]));

    free(ids);
    return rc;
}

int
nus_nav_step (nus_workspace_t *pwp, nus_node_id_t id, nus_nav_axis_t axis,
              const nus_nav_test_t *ptp, nus_nav_add_func_t add_func,
              void *opaque)
{
    nus_nav_step_t step = {
        .nnst_workspace = pwp,
        .nnst_test = ptp,
        .nnst_add = add_func,
        .nnst_opaque = opaque,
    };
    nus_node_t *nodep = nus_node_addr(pwp, id);
    if (nodep == NULL)
        return -1;

    switch (axis) {
    case NUS_NAV_AXIS_SELF:
        return nus_nav_step_add(&step, id, nodep);

    case NUS_NAV_AXIS_CHILD:
    case NUS_NAV_AXIS_ATTRIBUTE:;
        int want_attr = (axis == NUS_NAV_AXIS_ATTRIBUTE);
        nus_node_id_t cid = nus_node_child(nodep);

        while (!nus_node_id_is_null(cid)) {
            nus_node_t *child = nus_node_addr(pwp, cid);
            if (child == NULL || child->nn_depth <= nodep->nn_depth)
                break;

            if (want_attr ? child->nn_type == NUS_TYPE_ATTRIB
                    : nus_nav_is_child_type(child->nn_type)) {
                if (nus_nav_step_add(&step, cid, child) < 0)
                    return -1;
            }

            cid = child->nn_next;
        }
        return 0;

    case NUS_NAV_AXIS_PARENT:
        if (nus_node_id_is_null(nodep->nn_parent))
            return 0;

        return nus_nav_step_add(&step, nodep->nn_parent,
                                nus_node_addr(pwp, nodep->nn_parent));

    case NUS_NAV_AXIS_ANCESTOR:
    case NUS_NAV_AXIS_ANCESTOR_OR_SELF:
        if (axis == NUS_NAV_AXIS_ANCESTOR_OR_SELF
                && nus_nav_step_add(&step, id, nodep) < 0)
            return -1;

        for (nus_node_id_t pid = nodep->nn_parent;
                !nus_node_id_is_null(pid); ) {
            nus_node_t *pnp = nus_node_addr(pwp, pid);
            if (pnp == NULL)
                break;
            if (nus_nav_step_add(&step, pid, pnp) < 0)
                return -1;
            pid = pnp->nn_parent;
        }
        return 0;

    case NUS_NAV_AXIS_DESCENDANT:
    case NUS_NAV_AXIS_DESCENDANT_OR_SELF:
        if (axis == NUS_NAV_AXIS_DESCENDANT_OR_SELF
                && nus_nav_step_add(&step, id, nodep) < 0)
            return -1;

        return nus_nav_step_descend(&step, nodep);

    case NUS_NAV_AXIS_FOLLOWING_SIBLING:
    case NUS_NAV_AXIS_PRECEDING_SIBLING:
        return nus_nav_step_sibling(&step, id, nodep,
                                    axis == NUS_NAV_AXIS_PRECEDING_SIBLING);
    }

    return -1;
}

size_t
nus_nav_format_attrib (char *buf, size_t size, size_t pos,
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
        const char *esc = nus_output_escape_char((unsigned char) *cp, 1);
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
 * Add an element's namespace declaration (a NUS_TYPE_NS node) to
 * the attribute text in "buf", as an "xmlns" pair.
 */
static size_t
nus_nav_format_ns (nus_workspace_t *pwp, nus_node_t *nsp,
                   char *buf, size_t size, size_t pos)
{
    nus_ns_map_t *mp = nus_ns_map_addr(pwp, nus_node_ns_contents(nsp));
    if (mp == NULL)
        return pos;

    const char *prefix = nus_namepool_string(pwp, mp->nnm_prefix);
    const char *uri = nus_namepool_string(pwp, mp->nnm_uri);
    char name[256];

    if (prefix == NULL || *prefix == '\0')
        snprintf(name, sizeof(name), "xmlns");
    else if (snprintf(name, sizeof(name), "xmlns:%s", prefix)
            >= (int) sizeof(name))
        return pos;

    return nus_nav_format_attrib(buf, size, pos, name, uri ? uri : "");
}

/*
 * Return TRUE if a namespace node for "prefix" is on an element from
 * "nodep" up to, but not including, "stop": a nearer declaration
 * that hides one on "stop".
 */
static int
nus_nav_ns_hidden (nus_workspace_t *pwp, nus_node_t *nodep,
                   nus_node_t *stop, nus_name_id_t prefix)
{
    for (nus_node_t *curp = nodep; curp && curp != stop;
            curp = nus_node_addr(pwp, curp->nn_parent)) {
        for (nus_node_t *cp = nus_node_addr(pwp, nus_node_child(curp));
                cp && cp->nn_type == NUS_TYPE_NS;
                cp = nus_node_addr(pwp, cp->nn_next)) {
            nus_ns_map_t *mp = nus_ns_map_addr(pwp, nus_node_ns_contents(cp));
            if (mp && nus_name_id_equal(mp->nnm_prefix, prefix))
                return TRUE;
        }

        if (nus_node_id_is_null(curp->nn_parent))
            break;
    }

    return FALSE;
}

/*
 * Add the namespaces in scope on an element from its ancestors, less
 * any it or a nearer ancestor declares, to the attribute text in
 * "buf".  The output drops any already in scope there.
 */
size_t
nus_nav_inherited_ns (nus_workspace_t *pwp, nus_node_t *nodep,
                      char *buf, size_t size, size_t pos)
{
    for (nus_node_t *ancp = nus_node_addr(pwp, nodep->nn_parent); ancp;
            ancp = nus_node_addr(pwp, ancp->nn_parent)) {
        for (nus_node_t *cp = nus_node_addr(pwp, nus_node_child(ancp));
                cp && cp->nn_type == NUS_TYPE_NS;
                cp = nus_node_addr(pwp, cp->nn_next)) {
            nus_ns_map_t *mp = nus_ns_map_addr(pwp, nus_node_ns_contents(cp));
            if (mp && !nus_nav_ns_hidden(pwp, nodep, ancp, mp->nnm_prefix))
                pos = nus_nav_format_ns(pwp, cp, buf, size, pos);
        }

        if (nus_node_id_is_null(ancp->nn_parent))
            break;
    }

    return pos;
}

/*
 * Add every namespace in scope on an element, its own and then the
 * inherited ones, to the attribute text in "buf"
 */
size_t
nus_nav_scope_ns (nus_workspace_t *pwp, nus_node_t *nodep,
                  char *buf, size_t size, size_t pos)
{
    for (nus_node_t *cp = nus_node_addr(pwp, nus_node_child(nodep));
            cp && cp->nn_depth > nodep->nn_depth; ) {
        if (cp->nn_type == NUS_TYPE_NS)
            pos = nus_nav_format_ns(pwp, cp, buf, size, pos);
        else if (cp->nn_type != NUS_TYPE_ATTRIB
                 && cp->nn_type != NUS_TYPE_ATSTR
                 && cp->nn_type != NUS_TYPE_NSPREF)
            break;

        if (nus_node_id_is_null(cp->nn_next))
            break;
        cp = nus_node_addr(pwp, cp->nn_next);
    }

    return nus_nav_inherited_ns(pwp, nodep, buf, size, pos);
}

/*
 * Emit one node and its subtree.  Children are walked via
 * nus_node_child + nn_next (the sibling chain), never nn_next of the
 * node itself, which links to its siblings.
 */
static void
nus_nav_emit_node_r (nus_workspace_t *pwp, nus_node_id_t nid,
                     const nus_nav_sink_t *sinkp, void *opaque, int top)
{
    nus_node_t *nodep = nus_node_addr(pwp, nid);
    if (nodep == NULL)
        return;

    if (nodep->nn_type == NUS_TYPE_ELT) {
        char abuf[4096];
        size_t apos = 0;
        nus_depth_t elt_depth = nodep->nn_depth;
        const char *tag = nus_namepool_string(pwp, nodep->nn_name);
        const char *prefix, *uri;
        nus_nav_node_ns(pwp, nodep, &prefix, &uri);

        for (nus_node_id_t aid = nus_node_child(nodep);
                !nus_node_id_is_null(aid); ) {
            nus_node_t *ap = nus_node_addr(pwp, aid);
            if (ap == NULL || ap->nn_depth <= elt_depth)
                break;

            if (ap->nn_type == NUS_TYPE_NS)
                apos = nus_nav_format_ns(pwp, ap, abuf, sizeof(abuf), apos);
            else if (ap->nn_type == NUS_TYPE_ATTRIB) {
                const char *aname = nus_namepool_string(pwp, ap->nn_name);
                const char *aval = nus_nav_own_text(pwp, ap);
                const char *apfx, *auri;
                char qname[512];

                nus_nav_node_ns(pwp, ap, &apfx, &auri);
                if (aname && apfx && auri
                        && snprintf(qname, sizeof(qname), "%s:%s", apfx, aname)
                        < (int) sizeof(qname))
                    aname = qname;

                if (aname && aval)
                    apos = nus_nav_format_attrib(abuf, sizeof(abuf), apos,
                                                 aname, aval);
            }

            aid = ap->nn_next;
        }

        if (top)
            apos = nus_nav_inherited_ns(pwp, nodep, abuf, sizeof(abuf),
                                        apos);

        char *attribs = apos > 0 ? strndup(abuf, apos) : NULL;
        sinkp->nnvs_open(opaque, nodep->nn_name, uri ? prefix : NULL, tag,
                         attribs);
        free(attribs);

        for (nus_node_id_t cid = nus_node_child(nodep);
                !nus_node_id_is_null(cid); ) {
            nus_node_t *child = nus_node_addr(pwp, cid);
            if (child == NULL || child->nn_depth <= elt_depth)
                break;
            if (child->nn_type != NUS_TYPE_ATTRIB
                    && child->nn_type != NUS_TYPE_NS)
                nus_nav_emit_node_r(pwp, cid, sinkp, opaque, FALSE);
            cid = child->nn_next;
        }

        sinkp->nnvs_close(opaque, tag);

    } else if (nodep->nn_type == NUS_TYPE_ATTRIB) {
        const char *aname = nus_namepool_string(pwp, nodep->nn_name);
        const char *aval = nus_nav_own_text(pwp, nodep);
        const char *prefix, *uri;
        nus_nav_node_ns(pwp, nodep, &prefix, &uri);
        if (aname)
            sinkp->nnvs_attrib(opaque, prefix, uri, aname, aval ? aval : "");

    } else if (nodep->nn_type == NUS_TYPE_TEXT
            || nodep->nn_type == NUS_TYPE_UNESC) {
        const char *text = nus_nav_own_text(pwp, nodep);
        if (text)
            sinkp->nnvs_text(opaque, text, strlen(text), nodep->nn_type,
                             nus_tree_text_data_type(pwp, nid));

    } else if (nodep->nn_type == NUS_TYPE_COMMENT
            || nodep->nn_type == NUS_TYPE_PI) {
        const char *text = nus_textpool_string(pwp, nodep->nn_contents);
        if (text)
            sinkp->nnvs_text(opaque, text, strlen(text), nodep->nn_type,
                             BACK_DATA_TYPE_NONE);

    } else if (nodep->nn_type == NUS_TYPE_ROOT) {
        /*
         * Stop at the child that was last when we started, since a
         * fragment can be appended to itself.
         */
        nus_depth_t root_depth = nodep->nn_depth;
        nus_node_id_t last = nus_node_id_null_atom();
        for (nus_node_id_t cid = nus_node_child(nodep);
                !nus_node_id_is_null(cid); ) {
            nus_node_t *child = nus_node_addr(pwp, cid);
            if (child == NULL || child->nn_depth <= root_depth)
                break;
            last = cid;
            cid = child->nn_next;
        }

        for (nus_node_id_t cid = nus_node_child(nodep);
                !nus_node_id_is_null(last) && !nus_node_id_is_null(cid); ) {
            nus_node_t *child = nus_node_addr(pwp, cid);
            if (child == NULL || child->nn_depth <= root_depth)
                break;
            nus_node_id_t next = child->nn_next;
            nus_nav_emit_node_r(pwp, cid, sinkp, opaque, TRUE);
            if (nus_node_id_equal(cid, last))
                break;
            cid = next;
        }
    }
}

void
nus_nav_emit_node (nus_workspace_t *pwp, nus_node_id_t nid,
                   const nus_nav_sink_t *sinkp, void *opaque)
{
    nus_nav_emit_node_r(pwp, nid, sinkp, opaque, TRUE);
}
