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

/* Mark the root's children added since "first" as reference data */
static void
yc_vn_mark_ref (yc_valid_t *vh, uint32_t first)
{
    for (uint32_t c = first; c; c = vh->yv_nodes[c].yvn_next)
        vh->yv_nodes[c].yvn_flags |= YVN_REF;
}

static void
yc_vn_load_ref (yc_valid_t *vh)
{
    yc_info_t *ip = yc_db_info(vh->yv_db);
    yc_vwalk_t quiet = { .yvw_class = YC_VC_CONFIG, .yvw_rules = YC_VR_PARTIAL,
                         .yvw_quiet = TRUE };
    uint32_t last = vh->yv_nodes[YC_VN_ROOT].yvn_last;

    if (vh->yv_ref == NULL)
        return;
    yc_vwalk_content(vh, YC_VN_ROOT, vh->yv_ref, yc_sn_num(ip->yi_roots[0]),
                     &quiet);
    yc_vn_mark_ref(vh, last ? vh->yv_nodes[last].yvn_next
                            : vh->yv_nodes[YC_VN_ROOT].yvn_child);
}

/* Find the action named by a yang:action element, or 0 */
static uint32_t
yc_vn_find_action (yc_valid_t *vh, uint32_t vn, yc_dnode_t *dnp)
{
    for (uint32_t c = vh->yv_nodes[vn].yvn_child; c;
                c = vh->yv_nodes[c].yvn_next) {
        yc_snode_rec_t *srp = yc_vh_snode(vh, vh->yv_nodes[c].yvn_snode);

        if (srp && srp->ysn_kind == YC_SN_ACTION) {
            *dnp = vh->yv_nodes[c].yvn_dnode;
            return vh->yv_nodes[c].yvn_snode;
        }
        uint32_t r = yc_vn_find_action(vh, c, dnp);

        if (r)
            return r;
    }
    return 0;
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
    yc_info_t *ip = yc_db_info(vh->yv_db);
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
        yc_vwalk_t data = { .yvw_class = YC_VC_DATA, .yvw_rules = YC_VR_PARTIAL };

        yc_vwalk_content(vh, YC_VN_ROOT, top, yc_sn_num(ip->yi_roots[0]),
                         &data);
        op = yc_vn_find_action(vh, YC_VN_ROOT, &odn);
        if (op == 0) {
            if (vh->yv_nerrors == 0)
                yc_vn_err(vh, YC_ET_PROTOCOL, YC_ETAG_OPERATION_NOT_SUPPORTED,
                          NULL, top, NULL, NULL, "no action found");
            return -1;
        }
        yc_view_reset(vh);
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

            if (flt) {
                /* The select expression of an xpath filter must parse */
                const char *ns, *an;
                char *value;

                for (unsigned i = 0; vh->yv_ops->ydo_attr(vh->yv_octx, flt, i,
                                        &ns, &an, &value) == 0; i++) {
                    if (strcmp(an, "select") == 0) {
                        const char *why;

                        if (yc_xrun_syntax(vh, value, &why) < 0)
                            yc_vn_err(vh, YC_ET_PROTOCOL,
                                      YC_ETAG_BAD_ATTRIBUTE, NULL, flt,
                                      "bad-attribute", "select", why);
                    }
                    free(value);
                }
            }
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
        yc_vwalk_t data = { .yvw_class = YC_VC_DATA, .yvw_rules = YC_VR_PARTIAL,
                            .yvw_quiet = TRUE };
        yc_info_t *ip = yc_db_info(vh->yv_db);

        yc_vwalk_content(vh, YC_VN_ROOT, op, yc_sn_num(ip->yi_roots[0]),
                         &data);
        uint32_t asn = yc_vn_find_action(vh, YC_VN_ROOT, &adn);

        yc_view_reset(vh);
        if (asn)
            yc_valid_content(vh, reply, YC_VC_ACTION_OUTPUT, YC_VR_FULL, flags, asn, YC_VN_ROOT);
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
