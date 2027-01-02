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
 * NETCONF payloads: requests, replies and notifications, and the
 * operation, input, output and notification content classes.
 */

#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "yc_vint.h"

/* Report a protocol or rpc level error against the caller's node */
static void
yc_vn_err (yc_valid_t *vh, int type, int tag, const char *app_tag,
           yc_dnode_t dn, const char *iname, const char *ivalue,
           const char *msg)
{
    yc_vrep_t rep = {
        .yvr_type = type, .yvr_severity = YC_ES_ERROR, .yvr_tag = tag,
        .yvr_app_tag = app_tag, .yvr_dnode = dn, .yvr_info_name = iname,
        .yvr_info_value = ivalue,
    };

    yc_vreport(vh, &rep, "%s", msg);
}

static int
yc_vn_is (yc_valid_t *vh, yc_dnode_t dn, const char *ns, const char *name)
{
    const char *dns = vh->yv_ops->ydo_namespace(vh->yv_octx, dn);

    return strcmp(vh->yv_ops->ydo_name(vh->yv_octx, dn), name) == 0
        && dns && strcmp(dns, ns) == 0;
}

static yc_dnode_t
yc_vn_child (yc_valid_t *vh, yc_dnode_t dn, const char *ns, const char *name)
{
    for (yc_dnode_t c = vh->yv_ops->ydo_first_child(vh->yv_octx, dn); c;
                c = vh->yv_ops->ydo_next_sibling(vh->yv_octx, c))
        if (yc_vn_is(vh, c, ns, name))
            return c;
    return NULL;
}

static int
yc_vn_has_attr (yc_valid_t *vh, yc_dnode_t dn, const char *name)
{
    const char *ns, *an;
    char *value;

    for (unsigned i = 0; vh->yv_ops->ydo_attr(vh->yv_octx, dn, i, &ns, &an,
                                              &value) == 0; i++) {
        free(value);
        if (strcmp(an, name) == 0)
            return TRUE;
    }
    return FALSE;
}

/* Find an rpc or notification by element name, in "root" of yi_roots */
static uint32_t
yc_vn_top (yc_valid_t *vh, int root, yc_dnode_t dn)
{
    yc_info_t *ip = yc_db_info(vh->yv_db);
    const char *ns = vh->yv_ops->ydo_namespace(vh->yv_octx, dn);
    const yc_vmod_t *vmp = ns ? yc_vmod_by_ns(vh, ns) : NULL;

    if (vmp == NULL)
        return 0;
    return yc_vfind_child(vh, yc_sn_num(ip->yi_roots[root]), vmp->yvm_num,
                          vh->yv_ops->ydo_name(vh->yv_octx, dn));
}

/* The INPUT or OUTPUT child of an rpc or action */
static uint32_t
yc_vn_io (yc_valid_t *vh, uint32_t snum, int kind)
{
    yc_snode_rec_t *srp = yc_vh_snode(vh, snum);

    for (yc_snode_id_t id = srp ? srp->ysn_child : yc_snode_id_null_atom();
                !yc_snode_id_is_null(id); ) {
        yc_snode_rec_t *cp = yc_snode_rec_addr(vh->yv_db, id);

        if (cp->ysn_kind == kind)
            return yc_sn_num(id);
        id = cp->ysn_next;
    }
    return 0;
}

/* Mark a view subtree as reference data */
static void
yc_vn_mark_ref (yc_valid_t *vh, uint32_t vn)
{
    vh->yv_nodes[vn].yvn_flags |= YVN_REF;
    for (uint32_t c = vh->yv_nodes[vn].yvn_child; c;
                c = vh->yv_nodes[c].yvn_next)
        yc_vn_mark_ref(vh, c);
}

/* Do two view nodes name the same instance (same schema, same keys)? */
static int
yc_vn_same (yc_valid_t *vh, uint32_t a, uint32_t b)
{
    yc_db_t *dbp = vh->yv_db;
    yc_snode_rec_t *srp = yc_vh_snode(vh, vh->yv_nodes[a].yvn_snode);

    if (vh->yv_nodes[a].yvn_snode != vh->yv_nodes[b].yvn_snode || srp == NULL)
        return FALSE;

    if (srp->ysn_kind == YC_SN_LEAF_LIST) {
        const char *x = vh->yv_nodes[a].yvn_value, *y = vh->yv_nodes[b].yvn_value;

        return x && y && strcmp(x, y) == 0;
    }

    if (srp->ysn_kind == YC_SN_LIST) {
        unsigned kcount = yc_list_count(dbp, srp->ysn_keys);
        const uint32_t *kitems = yc_list_items(dbp, srp->ysn_keys);

        for (unsigned k = 0; k < kcount; k++) {
            uint32_t ka = yc_view_child_by_snode(vh, a, kitems[k]);
            uint32_t kb = yc_view_child_by_snode(vh, b, kitems[k]);
            const char *x = ka ? vh->yv_nodes[ka].yvn_value : NULL;
            const char *y = kb ? vh->yv_nodes[kb].yvn_value : NULL;

            if (x == NULL || y == NULL || strcmp(x, y) != 0)
                return FALSE;
        }
    }
    return TRUE;
}

/* Move "c" to be the last child of "dst" */
static void
yc_vn_move (yc_valid_t *vh, uint32_t c, uint32_t dst)
{
    yc_vnode_t *np = &vh->yv_nodes[c], *pp;

    yc_view_pop(vh, c);
    pp = &vh->yv_nodes[dst];
    np->yvn_parent = dst;
    np->yvn_prev = pp->yvn_last;
    if (pp->yvn_last)
        vh->yv_nodes[pp->yvn_last].yvn_next = c;
    else
        pp->yvn_child = c;
    pp->yvn_last = c;
}

/*
 * Merge the reference children of "src" into "dst".  Request nodes in
 * "dst" are kept; where a request list entry has no reference entry,
 * report data-missing.  Reference nodes with no request counterpart
 * are moved, the others are merged below.
 */
static void
yc_vn_graft (yc_valid_t *vh, uint32_t dst, uint32_t src)
{
    for (uint32_t d = vh->yv_nodes[dst].yvn_child, dn; d; d = dn) {
        yc_snode_rec_t *srp = yc_vh_snode(vh, vh->yv_nodes[d].yvn_snode);
        uint32_t m = 0;

        dn = vh->yv_nodes[d].yvn_next;
        if (srp == NULL || (vh->yv_nodes[d].yvn_flags & YVN_REF))
            continue;

        for (uint32_t s = vh->yv_nodes[src].yvn_child; s;
                    s = vh->yv_nodes[s].yvn_next)
            if (yc_vn_same(vh, d, s)) {
                m = s;
                break;
            }

        if (m) {
            yc_vn_graft(vh, d, m);
            yc_view_pop(vh, m);
        } else if (srp->ysn_kind == YC_SN_LIST
                   && vh->yv_nodes[d].yvn_dnode) {
            yc_vn_err(vh, YC_ET_APPLICATION, YC_ETAG_DATA_MISSING, NULL,
                      vh->yv_nodes[d].yvn_dnode, NULL, NULL,
                      "list entry does not exist");
        }
    }

    for (uint32_t s = vh->yv_nodes[src].yvn_child, sn; s; s = sn) {
        sn = vh->yv_nodes[s].yvn_next;
        yc_vn_mark_ref(vh, s);
        if (src != dst)
            yc_vn_move(vh, s, dst);
    }
}

static void
yc_vn_load_ref (yc_valid_t *vh)
{
    yc_info_t *ip = yc_db_info(vh->yv_db);
    yc_vwalk_t quiet = { .yvw_class = YC_VC_CONFIG, .yvw_rules = YC_VR_PARTIAL,
                         .yvw_quiet = TRUE };
    yc_vwalk_t saved = vh->yv_walk;
    uint32_t holder;

    if (vh->yv_ref == NULL)
        return;

    /* Walk under a holder so nodes already in the view do not clash */
    holder = yc_view_add(vh, YC_VN_ROOT, 0, NULL, 0);
    if (holder == 0)
        return;
    yc_vwalk_content(vh, holder, vh->yv_ref, yc_sn_num(ip->yi_roots[0]),
                     &quiet);
    vh->yv_walk = saved;		/* Errors in the merge are reported */
    yc_vn_graft(vh, YC_VN_ROOT, holder);
    yc_view_pop(vh, holder);
}

/*
 * Find the action named by a yang:action element, or 0.  "*vnp" is its
 * view node.
 */
static uint32_t
yc_vn_find_action (yc_valid_t *vh, uint32_t vn, yc_dnode_t *dnp, uint32_t *vnp)
{
    for (uint32_t c = vh->yv_nodes[vn].yvn_child; c;
                c = vh->yv_nodes[c].yvn_next) {
        yc_snode_rec_t *srp = yc_vh_snode(vh, vh->yv_nodes[c].yvn_snode);

        if (srp && srp->ysn_kind == YC_SN_ACTION) {
            *dnp = vh->yv_nodes[c].yvn_dnode;
            *vnp = c;
            return vh->yv_nodes[c].yvn_snode;
        }
        uint32_t r = yc_vn_find_action(vh, c, dnp, vnp);

        if (r)
            return r;
    }
    return 0;
}

/*
 * Walk the data ancestors of the action in the yang:action element
 * "top" into a fresh view.  The action's own node is removed; its
 * parent in the view is returned in "*parentp" (the root for a
 * top-level action), so that input and output hang there.
 */
static uint32_t
yc_vn_action_chain (yc_valid_t *vh, yc_dnode_t top, yc_dnode_t *odnp,
                    uint32_t *parentp, int quiet)
{
    yc_info_t *ip = yc_db_info(vh->yv_db);
    yc_vwalk_t data = { .yvw_class = YC_VC_DATA, .yvw_rules = YC_VR_PARTIAL,
                        .yvw_quiet = quiet };
    uint32_t vn = 0, op;

    yc_vwalk_content(vh, YC_VN_ROOT, top, yc_sn_num(ip->yi_roots[0]), &data);
    op = yc_vn_find_action(vh, YC_VN_ROOT, odnp, &vn);
    *parentp = YC_VN_ROOT;
    if (op) {
        *parentp = vh->yv_nodes[vn].yvn_parent;
        yc_view_pop(vh, vn);
    }
    return op;
}

/*
 * The content classes for operations.  For RPC_* "top" is the rpc
 * element, for ACTION_* the yang:action element, and for NOTIFICATION
 * the notification element.  The view is already reset.
 */
int
yc_valid_content (yc_valid_t *vh, yc_dnode_t top, yc_vclass_t cls,
                  yc_vrules_t rules, yc_vflags_t flags UNUSED, uint32_t snode,
                  uint32_t vparent)
{
    yc_vwalk_t walk = { .yvw_class = cls, .yvw_rules = rules };
    yc_dnode_t odn = top;
    uint32_t op = snode, io = 0, vn;

    switch (cls) {
    case YC_VC_RPC_INPUT:
    case YC_VC_RPC_OUTPUT:
        if (op == 0)
            op = yc_vn_top(vh, 1, top);
        break;

    case YC_VC_NOTIFICATION:
        if (op == 0)
            op = yc_vn_top(vh, 2, top);
        break;

    case YC_VC_ACTION_INPUT:
    case YC_VC_ACTION_OUTPUT: {
        if (op)
            break;
        op = yc_vn_action_chain(vh, top, &odn, &vparent, FALSE);
        if (op == 0) {
            if (vh->yv_nerrors == 0)
                yc_vn_err(vh, YC_ET_PROTOCOL, YC_ETAG_OPERATION_NOT_SUPPORTED,
                          NULL, top, NULL, NULL, "no action found");
            return -1;
        }
        break;
    }

    default:
        break;
    }

    if (op == 0) {
        yc_vn_err(vh, YC_ET_PROTOCOL, YC_ETAG_OPERATION_NOT_SUPPORTED, NULL,
                  top, NULL, NULL, "unknown operation or notification");
        return -1;
    }

    if (cls == YC_VC_NOTIFICATION) {
        io = op;
    } else {
        io = yc_vn_io(vh, op, (cls == YC_VC_RPC_INPUT
                               || cls == YC_VC_ACTION_INPUT)
                      ? YC_SN_INPUT : YC_SN_OUTPUT);
        if (io == 0)
            return 0;		/* No parameters defined */
    }

    walk.yvw_class = cls;
    if (cls == YC_VC_RPC_INPUT || cls == YC_VC_ACTION_INPUT)
        yc_vn_load_ref(vh);

    vh->yv_walk = walk;
    vn = yc_view_add(vh, vparent, io, odn, 0);
    yc_vwalk_content(vh, vn, odn, io, &walk);

    if (rules == YC_VR_FULL)
        yc_vfull(vh, vn, io);

    return vh->yv_nerrors ? -1 : 0;
}

/*
 * Check the content of a subtree filter (RFC 6241 6).  Names resolve as
 * in a request, but keys and mandatory nodes are not required, and a
 * leaf may be empty (a selection node) or hold text (a content match).
 * An element that names nothing in the schema selects nothing, so it is
 * an error only with YC_VF_STRICT_FILTER.  Attributes are match
 * expressions and are not checked.
 */
static void
yc_vn_subtree (yc_valid_t *vh, yc_dnode_t parent, uint32_t sparent,
               const yc_vmod_t *pmod)
{
    const yc_data_ops_t *ops = vh->yv_ops;
    int strict = (vh->yv_flags & YC_VF_STRICT_FILTER) != 0;

    for (yc_dnode_t dn = ops->ydo_first_child(vh->yv_octx, parent);
                dn; dn = ops->ydo_next_sibling(vh->yv_octx, dn)) {
        const char *name = ops->ydo_name(vh->yv_octx, dn);
        const char *ns = ops->ydo_namespace(vh->yv_octx, dn);
        const yc_vmod_t *vmp = ns ? yc_vmod_by_ns(vh, ns) : pmod;
        uint32_t snum = vmp ? yc_vfind_child(vh, sparent, vmp->yvm_num, name)
                            : 0;
        yc_snode_rec_t *srp = yc_vh_snode(vh, snum);
        yc_dnode_t kid = ops->ydo_first_child(vh->yv_octx, dn);

        if (ns && vmp == NULL) {
            if (strict)
                yc_vn_err(vh, YC_ET_PROTOCOL, YC_ETAG_UNKNOWN_NAMESPACE, NULL,
                          dn, "bad-namespace", ns, "unknown namespace");
            continue;
        }
        if (srp == NULL) {
            if (strict)
                yc_vn_err(vh, YC_ET_PROTOCOL, YC_ETAG_UNKNOWN_ELEMENT, NULL,
                          dn, "bad-element", name,
                          "unknown element in filter");
            continue;
        }

        if (srp->ysn_kind == YC_SN_CONTAINER || srp->ysn_kind == YC_SN_LIST) {
            char *text = ops->ydo_text(vh->yv_octx, dn);
            const char *t = text;

            while (t && isspace((unsigned char) *t))
                t++;
            if (t && *t)
                yc_vn_err(vh, YC_ET_PROTOCOL, YC_ETAG_BAD_ELEMENT, NULL, dn,
                          "bad-element", name,
                          "text is not allowed in a containment node");
            free(text);
            yc_vn_subtree(vh, dn, snum, vmp);
        } else if (kid && (srp->ysn_kind == YC_SN_LEAF
                           || srp->ysn_kind == YC_SN_LEAF_LIST)) {
            yc_vn_err(vh, YC_ET_PROTOCOL, YC_ETAG_BAD_ELEMENT, NULL, dn,
                      "bad-element", name,
                      "a leaf in a filter cannot have child elements");
        }
    }
}

/* Check the filter element of get and get-config */
static void
yc_vn_filter (yc_valid_t *vh, yc_dnode_t flt)
{
    const yc_data_ops_t *ops = vh->yv_ops;
    yc_info_t *ip = yc_db_info(vh->yv_db);
    const char *ns, *an;
    char *value, *type = NULL, *select = NULL;

    for (unsigned i = 0; ops->ydo_attr(vh->yv_octx, flt, i,
                                       &ns, &an, &value) == 0; i++) {
        if (ns == NULL && strcmp(an, "type") == 0) {
            free(type);
            type = value;
        } else if (ns == NULL && strcmp(an, "select") == 0) {
            free(select);
            select = value;
        } else {
            free(value);
        }
    }

    if (type && strcmp(type, "subtree") != 0 && strcmp(type, "xpath") != 0) {
        /* Reported as a bad attribute value by the element walk */
    } else if (type && strcmp(type, "xpath") == 0) {
        const char *why;

        if (select == NULL)
            yc_vn_err(vh, YC_ET_PROTOCOL, YC_ETAG_MISSING_ATTRIBUTE, NULL,
                      flt, "bad-attribute", "select",
                      "an xpath filter needs a select attribute");
        else if (yc_xrun_syntax(vh, select, &why) < 0)
            yc_vn_err(vh, YC_ET_PROTOCOL, YC_ETAG_BAD_ATTRIBUTE, NULL, flt,
                      "bad-attribute", "select", why);
    } else {
        if (select)
            yc_vn_err(vh, YC_ET_PROTOCOL, YC_ETAG_BAD_ATTRIBUTE, NULL, flt,
                      "bad-attribute", "select",
                      "select is only for an xpath filter");
        yc_vn_subtree(vh, flt, yc_sn_num(ip->yi_roots[0]), NULL);
    }

    free(type);
    free(select);
}

/* The edit-config, copy-config and validate hooks: <config> contents */
static void
yc_vn_hooks (yc_valid_t *vh, yc_dnode_t op, const char *name, yc_vflags_t flags)
{
    yc_dnode_t cfg = NULL;
    yc_vrules_t rules = YC_VR_FULL;

    if (strcmp(name, "edit-config") == 0) {
        cfg = yc_vn_child(vh, op, YC_NS_NETCONF, "config");
        rules = YC_VR_EDIT;
    } else if (strcmp(name, "copy-config") == 0
               || strcmp(name, "validate") == 0) {
        yc_dnode_t src = yc_vn_child(vh, op, YC_NS_NETCONF, "source");

        if (src)
            cfg = yc_vn_child(vh, src, YC_NS_NETCONF, "config");
    }

    if (cfg == NULL) {
        if (strcmp(name, "get") == 0 || strcmp(name, "get-config") == 0) {
            yc_dnode_t flt = yc_vn_child(vh, op, YC_NS_NETCONF, "filter");

            if (flt)
                yc_vn_filter(vh, flt);
        }
        return;
    }

    yc_validate_in(vh, cfg, YC_VC_CONFIG, rules, flags);
}

int
yc_validate_request (yc_valid_t *vh, yc_dnode_t rpc, yc_vflags_t flags)
{
    yc_dnode_t op = NULL;
    unsigned n = 0;

    yc_valid_clear(vh);
    vh->yv_flags = flags;

    if (!yc_vn_is(vh, rpc, YC_NS_NETCONF, "rpc")) {
        yc_vn_err(vh, YC_ET_RPC, YC_ETAG_UNKNOWN_ELEMENT, NULL, rpc, NULL,
                  NULL, "not an rpc element");
        return (int) vh->yv_nerrors;
    }

    if (!yc_vn_has_attr(vh, rpc, "message-id"))
        yc_vn_err(vh, YC_ET_RPC, YC_ETAG_MISSING_ATTRIBUTE, NULL, rpc,
                  "bad-attribute", "message-id", "message-id is missing");

    for (yc_dnode_t c = vh->yv_ops->ydo_first_child(vh->yv_octx, rpc); c;
                c = vh->yv_ops->ydo_next_sibling(vh->yv_octx, c)) {
        if (n == 0)
            op = c;
        n += 1;
    }

    if (n != 1) {
        yc_vn_err(vh, YC_ET_RPC, n ? YC_ETAG_UNKNOWN_ELEMENT
                                   : YC_ETAG_MISSING_ELEMENT,
                  NULL, rpc, NULL, NULL,
                  n ? "rpc has more than one operation"
                    : "rpc has no operation");
        return (int) vh->yv_nerrors;
    }

    if (yc_vn_is(vh, op, YC_NS_YANG, "action")) {
        yc_valid_content(vh, op, YC_VC_ACTION_INPUT, YC_VR_FULL, flags, 0,
                         YC_VN_ROOT);
        return (int) vh->yv_nerrors;
    }

    if (yc_vn_top(vh, 1, op) == 0) {
        yc_vn_err(vh, YC_ET_PROTOCOL, YC_ETAG_OPERATION_NOT_SUPPORTED, NULL,
                  op, NULL, NULL, "operation is not supported");
        return (int) vh->yv_nerrors;
    }

    yc_view_reset(vh);
    yc_valid_content(vh, op, YC_VC_RPC_INPUT, YC_VR_FULL, flags, 0, YC_VN_ROOT);

    if (yc_vn_is(vh, op, YC_NS_NETCONF, vh->yv_ops->ydo_name(vh->yv_octx, op)))
        yc_vn_hooks(vh, op, vh->yv_ops->ydo_name(vh->yv_octx, op), flags);

    return (int) vh->yv_nerrors;
}

int
yc_validate_reply (yc_valid_t *vh, yc_dnode_t reply, yc_dnode_t request,
                   yc_vflags_t flags)
{
    yc_dnode_t first, op = NULL;

    yc_valid_clear(vh);
    vh->yv_flags = flags;

    if (!yc_vn_is(vh, reply, YC_NS_NETCONF, "rpc-reply")) {
        yc_vn_err(vh, YC_ET_RPC, YC_ETAG_UNKNOWN_ELEMENT, NULL, reply, NULL,
                  NULL, "not an rpc-reply element");
        return (int) vh->yv_nerrors;
    }

    first = vh->yv_ops->ydo_first_child(vh->yv_octx, reply);
    if (first && (yc_vn_is(vh, first, YC_NS_NETCONF, "ok")
                  || yc_vn_is(vh, first, YC_NS_NETCONF, "rpc-error")))
        return 0;

    if (request == NULL) {
        if (first)
            yc_vn_err(vh, YC_ET_RPC, YC_ETAG_UNKNOWN_ELEMENT, NULL, first,
                      NULL, NULL, "reply data needs the request");
        return (int) vh->yv_nerrors;
    }

    op = vh->yv_ops->ydo_first_child(vh->yv_octx, request);
    if (op == NULL)
        return 0;

    yc_view_reset(vh);
    if (yc_vn_is(vh, op, YC_NS_YANG, "action")) {
        yc_dnode_t adn = NULL;
        uint32_t parent = YC_VN_ROOT;
        uint32_t asn = yc_vn_action_chain(vh, op, &adn, &parent, TRUE);

        if (asn)
            yc_valid_content(vh, reply, YC_VC_ACTION_OUTPUT, YC_VR_FULL, flags,
                             asn, parent);
    } else {
        uint32_t rsn = yc_vn_top(vh, 1, op);

        if (rsn)
            yc_valid_content(vh, reply, YC_VC_RPC_OUTPUT, YC_VR_FULL, flags, rsn, YC_VN_ROOT);
    }
    return (int) vh->yv_nerrors;
}

/* A well-formed date-and-time, as eventTime needs */
static int
yc_vn_datetime (const char *s)
{
    int i;

    for (i = 0; i < 19; i++) {
        if (i == 4 || i == 7) {
            if (s[i] != '-')
                return FALSE;
        } else if (i == 10) {
            if (s[i] != 'T' && s[i] != 't')
                return FALSE;
        } else if (i == 13 || i == 16) {
            if (s[i] != ':')
                return FALSE;
        } else if (!isdigit((unsigned char) s[i]))
            return FALSE;
    }
    s += 19;
    if (*s == '.') {
        s += 1;
        if (!isdigit((unsigned char) *s))
            return FALSE;
        while (isdigit((unsigned char) *s))
            s += 1;
    }
    if (*s == 'Z' || *s == 'z')
        return s[1] == '\0';
    if ((*s == '+' || *s == '-') && isdigit((unsigned char) s[1])
            && isdigit((unsigned char) s[2]) && s[3] == ':'
            && isdigit((unsigned char) s[4]) && isdigit((unsigned char) s[5]))
        return s[6] == '\0';
    return FALSE;
}

int
yc_validate_notification (yc_valid_t *vh, yc_dnode_t notif, yc_vflags_t flags)
{
    yc_dnode_t when, body = NULL;
    unsigned n = 0;

    yc_valid_clear(vh);
    vh->yv_flags = flags;

    if (!yc_vn_is(vh, notif, YC_NS_NOTIF, "notification")) {
        yc_vn_err(vh, YC_ET_APPLICATION, YC_ETAG_UNKNOWN_ELEMENT, NULL, notif,
                  NULL, NULL, "not a notification element");
        return (int) vh->yv_nerrors;
    }

    when = yc_vn_child(vh, notif, YC_NS_NOTIF, "eventTime");
    if (when == NULL) {
        yc_vn_err(vh, YC_ET_APPLICATION, YC_ETAG_MISSING_ELEMENT, NULL, notif,
                  "bad-element", "eventTime", "eventTime is missing");
    } else {
        char *text = vh->yv_ops->ydo_text(vh->yv_octx, when);
        char *tp = text;

        while (tp && isspace((unsigned char) *tp))
            tp += 1;
        if (tp == NULL || !yc_vn_datetime(tp))
            yc_vn_err(vh, YC_ET_APPLICATION, YC_ETAG_INVALID_VALUE, NULL,
                      when, NULL, NULL,
                      "eventTime is not a valid date-and-time");
        free(text);
    }

    for (yc_dnode_t c = vh->yv_ops->ydo_first_child(vh->yv_octx, notif); c;
                c = vh->yv_ops->ydo_next_sibling(vh->yv_octx, c))
        if (c != when) {
            if (n == 0)
                body = c;
            n += 1;
        }

    if (n != 1) {
        yc_vn_err(vh, YC_ET_APPLICATION, n ? YC_ETAG_UNKNOWN_ELEMENT
                                           : YC_ETAG_MISSING_ELEMENT,
                  NULL, notif, NULL, NULL,
                  n ? "more than one notification in the message"
                    : "notification content is missing");
        return (int) vh->yv_nerrors;
    }

    yc_view_reset(vh);
    yc_valid_content(vh, body, YC_VC_NOTIFICATION, YC_VR_FULL, flags, 0,
                     YC_VN_ROOT);
    return (int) vh->yv_nerrors;
}
