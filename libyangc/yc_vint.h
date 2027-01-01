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
 * The validator's internals, shared by yc_valid.c, yc_view.c,
 * yc_xrun.c, yc_error.c, yc_vtype.c and yc_netconf.c.  Not installed.
 */

#ifndef LIBSLAX_YC_VINT_H
#define LIBSLAX_YC_VINT_H

#include <stdarg.h>

#include "slaxconfig.h"
#include "yc_int.h"
#include "yc_defs.h"
#include "yc_build.h"
#include "yc_store.h"
#include "yc_type.h"
#include "yc_valid.h"

/* Namespaces of NETCONF */
#define YC_NS_NETCONF	"urn:ietf:params:xml:ns:netconf:base:1.0"
#define YC_NS_YANG	"urn:ietf:params:xml:ns:yang:1"
#define YC_NS_WD	"urn:ietf:params:xml:ns:netconf:default:1.0"
#define YC_NS_NOTIF	"urn:ietf:params:xml:ns:netconf:notification:1.0"
#define YC_NS_ORIGIN	"urn:ietf:params:xml:ns:yang:ietf-origin"
#define YC_NS_XML	"http://www.w3.org/XML/1998/namespace"

/* A module that has a namespace */
typedef struct yc_vmod_s {
    uint32_t yvm_num;		/* Module table entry number */
    const char *yvm_name;
    const char *yvm_prefix;
    const char *yvm_ns;
} yc_vmod_t;

/*
 * The view: one vnode per data node, indexed from 1.  Index 1 is the
 * root of the accessible tree; its children are the top-level nodes.
 */
#define YC_VN_NONE	0
#define YC_VN_ROOT	1

#define YVN_DEFAULT	(1<<0)	/* A default; not in the caller's data */
#define YVN_NP		(1<<1)	/* A non-presence container not in the data */
#define YVN_REF		(1<<2)	/* From the reference datastore */
#define YVN_PRUNED	(1<<3)	/* Its when is false */
#define YVN_BAD		(1<<4)	/* Its value is not valid */
#define YVN_ENTRY	(1<<5)	/* Leaf-list or list entry */
#define YVN_WHEN_DONE	(1<<6)	/* Its when was evaluated */

typedef struct yc_vnode_s {
    uint32_t yvn_snode;		/* Schema node number; 0 for the root */
    uint32_t yvn_parent;
    uint32_t yvn_child;
    uint32_t yvn_last;		/* Last child */
    uint32_t yvn_next;
    uint32_t yvn_prev;
    uint32_t yvn_flags;		/* YVN_* */
    uint32_t yvn_order;		/* Document order, see yc_view_order */
    uint32_t yvn_run_end;	/* Last sibling of this node's run of the
				 * same schema node; valid after ordering */
    yc_dnode_t yvn_dnode;	/* The caller's node, or NULL */
    char *yvn_value;		/* The value of a leaf, or NULL */
} yc_vnode_t;

/* Walk state: what is being validated */
typedef struct yc_vwalk_s {
    yc_vclass_t yvw_class;
    yc_vrules_t yvw_rules;
    int yvw_quiet;		/* Reference data: no errors */
} yc_vwalk_t;

/* The classes that hold data, not an operation */
#define YC_VC_IS_TREE(c) ((c) == YC_VC_CONFIG || (c) == YC_VC_DATA \
                          || (c) == YC_VC_YANGDATA || (c) == YC_VC_STRUCTURE)

/* The index in yi_roots of the schema root that a tree class validates */
#define YC_VC_ROOT_INDEX(c) ((c) == YC_VC_YANGDATA ? 3 : \
                             (c) == YC_VC_STRUCTURE ? 4 : 0)

struct yc_xrun_s;

struct yc_valid_s {
    yc_db_t *yv_db;
    const yc_data_ops_t *yv_ops;
    void *yv_octx;		/* Passed to the adapter */
    yc_dnode_t yv_ref;		/* Reference datastore, or NULL */
    yc_vflags_t yv_flags;
    unsigned yv_max_errors;
    yc_error_func_t yv_func;
    void *yv_func_ctx;

    uint32_t yv_sroot;		/* Schema root of the tree being validated */
    yc_vmod_t *yv_mods;		/* Modules with namespaces */
    unsigned yv_mod_count;

    yc_type_t **yv_types;	/* Types built from the db, by table number */
    unsigned yv_type_max;

    yc_error_t *yv_errors;	/* Errors and warnings, in order */
    unsigned yv_error_count;	/* Entries in yv_errors */
    unsigned yv_error_max;
    unsigned yv_nerrors;	/* Of them, the errors */
    unsigned yv_nwarnings;

    yc_vnode_t *yv_nodes;	/* The view; entry 0 is not used */
    unsigned yv_node_count;	/* Used, including entry 0 */
    unsigned yv_node_max;
    int yv_order_dirty;		/* Document order needs renumbering */
    int yv_inst_done;		/* Defaults and NP containers are in */

    struct yc_vitab_s *yv_itabs; /* Leafref target value tables */
    unsigned yv_itab_count;

    yc_vwalk_t yv_walk;
    struct yc_xrun_s *yv_xr;	/* XPath state, made when needed */
};

/* Schema node access */
static inline uint32_t
yc_sn_num (yc_snode_id_t id)
{
    return yc_snode_id_atom_of(id).pfa_atom;
}

static inline yc_snode_rec_t *
yc_vh_snode (yc_valid_t *vh, uint32_t num)
{
    return num ? yc_snode_rec_addr(vh->yv_db, yc_snode_id(num)) : NULL;
}

static inline const char *
yc_vh_snode_name (yc_valid_t *vh, uint32_t num)
{
    yc_snode_rec_t *srp = yc_vh_snode(vh, num);

    return srp ? yc_db_name(vh->yv_db, srp->ysn_name) : NULL;
}

static inline yc_vnode_t *
yc_vn (yc_valid_t *vh, uint32_t index)
{
    return &vh->yv_nodes[index];
}

/* A reported error; the message is formatted by yc_vreport */
typedef struct yc_vrep_s {
    int yvr_type;		/* YC_ET_*, 0 is application */
    int yvr_severity;		/* YC_ES_* */
    int yvr_tag;		/* YC_ETAG_* */
    const char *yvr_app_tag;
    uint32_t yvr_vnode;		/* The node, or the parent of yvr_name */
    const char *yvr_name;	/* A child that is not in the view */
    const char *yvr_ns;		/* Its namespace */
    yc_dnode_t yvr_dnode;	/* The caller's node, if not from yvr_vnode */
    const char *yvr_info_name;
    const char *yvr_info_value;
    const char *yvr_info2_name;
    const char *yvr_info2_value;
    const char *yvr_path;	/* A ready-made path, with no vnode */
} yc_vrep_t;

/* yc_error.c */
void
yc_vreport (yc_valid_t *vh, const yc_vrep_t *rp, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

void
yc_valid_clear (yc_valid_t *vh);

/* Discard the entries from number "count" on */
void
yc_valid_truncate (yc_valid_t *vh, unsigned count);

/* True if the error limit says to stop walking */
int
yc_verror_stop (yc_valid_t *vh);

/* yc_vtype.c */
yc_type_t *
yc_vtype_get (yc_valid_t *vh, uint32_t tnum);

void
yc_vtype_free (yc_valid_t *vh);

int
yc_vtype_check (yc_valid_t *vh, uint32_t tnum, const char *text,
                yc_dnode_t dn, char **canonp, yc_verr_t *errp);

/* yc_valid.c */
const yc_vmod_t *
yc_vmod_by_ns (yc_valid_t *vh, const char *ns);

const yc_vmod_t *
yc_vmod_by_name (yc_valid_t *vh, const char *name);

const yc_vmod_t *
yc_vmod_by_num (yc_valid_t *vh, uint32_t num);

uint32_t
yc_vfind_child (yc_valid_t *vh, uint32_t sparent, uint32_t modnum,
                const char *name);

uint32_t
yc_vleaf_type (yc_valid_t *vh, const yc_snode_rec_t *srp);

int
yc_vwalk_content (yc_valid_t *vh, uint32_t vparent, yc_dnode_t dparent,
                  uint32_t sparent, const yc_vwalk_t *wp);

int
yc_vnode_is_config (yc_valid_t *vh, uint32_t vindex);

/* yc_view.c */
void
yc_view_reset (yc_valid_t *vh);

void
yc_vitab_free (yc_valid_t *vh);

uint32_t
yc_view_add (yc_valid_t *vh, uint32_t parent, uint32_t snode, yc_dnode_t dn,
             uint32_t flags);

void
yc_view_pop (yc_valid_t *vh, uint32_t index);

void
yc_view_set_value (yc_valid_t *vh, uint32_t index, const char *value);

void
yc_view_order (yc_valid_t *vh);

uint32_t
yc_view_child_by_snode (yc_valid_t *vh, uint32_t parent, uint32_t snode);

int
yc_view_instantiate (yc_valid_t *vh);

int
yc_view_materialize (yc_valid_t *vh, yc_dnode_t top);

int
yc_view_when_ok (yc_valid_t *vh, uint32_t vindex);

/* Evaluate the whens of schema node "snum" (a data, choice or case node);
 * "self" is the context of a when written on the node, "vindex" the node
 * the others are found from */
int
yc_view_whens (yc_valid_t *vh, uint32_t snum, uint32_t vindex, uint32_t self);

/* True if the schema node is not part of the content being validated */
int
yc_view_skip (yc_valid_t *vh, const yc_snode_rec_t *srp);

/* True if a child of "vindex" sits inside the case "casenum" */
int
yc_view_case_active (yc_valid_t *vh, uint32_t vindex, uint32_t casenum);

/* A path to a view node: module names where they change, or every step
 * prefixed (nc) with the namespaces it needs written to *nsp */
char *
yc_view_path (yc_valid_t *vh, uint32_t vindex, const char *extra_name,
              const char *extra_ns, int nc, char **nsp);

int
yc_validate_in (yc_valid_t *vh, yc_dnode_t top, yc_vclass_t cls,
                yc_vrules_t rules, yc_vflags_t flags);

void
yc_vfull (yc_valid_t *vh, uint32_t vroot, uint32_t sroot);

/* yc_xrun.c */
int
yc_xrun_open (yc_valid_t *vh);

void
yc_xrun_close (yc_valid_t *vh);

/* Run the expression "canon" with context "ctx"; return 0 and set
 * *resultp, or -1 with *whyp set to a message that stays valid until the
 * next call */
int
yc_xrun_bool (yc_valid_t *vh, const char *canon, uint32_t ctx, int *resultp,
              const char **whyp);

/* As above for a node-set; the caller frees *nodesp */
int
yc_xrun_nodes (yc_valid_t *vh, const char *canon, uint32_t ctx,
               uint32_t **nodesp, unsigned *countp, const char **whyp);

/* Check a must or when's expression, for a request's filter */
int
yc_xrun_syntax (yc_valid_t *vh, const char *text, const char **whyp);

/* yc_netconf.c */
int
yc_valid_content (yc_valid_t *vh, yc_dnode_t top, yc_vclass_t cls,
                  yc_vrules_t rules, yc_vflags_t flags, uint32_t snode,
                  uint32_t vparent);

#endif /* LIBSLAX_YC_VINT_H */
