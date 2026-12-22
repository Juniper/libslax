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
 * Internal to libpin: the eval filter's data, shared by pin_filter.c
 * (the libxo backend) and pin_xml.c (the libxml2 bridge).
 */

#ifndef LIBSLAX_PIN_FILTER_INT_H
#define LIBSLAX_PIN_FILTER_INT_H

#include <libxo/xo_filter.h>
#include <libnus/nus_common.h>
#include <libnus/nus_node.h>
#include <libnus/nus_workspace.h>
#include <libpin/pin_exec.h>
#include <libpin/pin_rules.h>

/*
 * Real definition of xo_filter_data_t for the pin backend.
 * Only pin_filter.c and pin_xml.c see the layout; the filter core
 * in xo_filter.so sees only the forward declaration from xo_filter.h.
 *
 * xfd_node_stack / xfd_node_depth track, for each depth of the live
 * xo_filter frame stack, the retained-tree node (if any) that corresponds
 * to the element currently open at that depth.  xfdo_event_open/close
 * push/pop a slot in lock-step with the filter's own frame stack;
 * pin_filter_set_cur_node fills in the real node id once pin_parse has
 * created (or reused) it, which happens slightly after the filter's own
 * open event fires.  Every input element has a node, discarded or not;
 * a slot left null_atom (an element opened only in the output) simply
 * yields "not found" lookups.
 */
struct xo_filter_data_s {
    nus_workspace_t *xfd_workspace; /* namepool and mmap backing */
    const char *xfd_attribs;        /* raw attr string for current token */
    char *xfd_value_buf;            /* scratch space for xfdo_value_of result */
    size_t xfd_value_buf_max;       /* allocated size of xfd_value_buf */
    nus_node_id_t *xfd_node_stack;  /* retained node per depth */
    size_t xfd_node_stack_max;      /* allocated slot count of xfd_node_stack */
    int xfd_node_depth;             /* index of the current (top) slot */
    pin_exec_state_t *xfd_esp;      /* current exec state, for xfdo_variable_of */
    const nus_ns_map_t *xfd_compile_ns; /* in-scope prefix/uri bindings at compile site */
    size_t xfd_compile_ns_count;    /* number of entries in xfd_compile_ns */
    struct pin_filter_ns_s *xfd_sets; /* node-sets handed to libxo */
    uint32_t xfd_sets_count;        /* slots in use or freed */
    uint32_t xfd_sets_max;          /* allocated slot count of xfd_sets */
    xo_buffer_t xfd_string_buf;     /* xfdo_string_value result */
    xo_buffer_t xfd_name_buf;       /* xfdo_node_name's "prefix:local" */
    xo_buffer_t xfd_result_buf;     /* A func:function's string result */
    struct pin_rulebook_s *xfd_rulebook; /* global variables, for $name */
    struct pin_xml_doc_s *xfd_docs; /* Live pin_dyn_copy_nodes docs */
    uint32_t xfd_docs_count;        /* Entries in use in xfd_docs */
    uint32_t xfd_docs_max;          /* Allocated size of xfd_docs */
    xo_filter_t *xfd_filter;        /* The filter this data belongs to */
    struct pin_parse_s *xfd_parse;  /* Parser whose exec state runs functions */
    pin_function_t *xfd_func;       /* func:function found by the last lookup */
};

/*
 * A node-set for libxo's evaluator.  The handle is the slot index + 1.
 * libxo never changes a set after it's built, so a copy shares the
 * slot and counts a reference; a slot with no references is free.
 */
typedef struct pin_filter_ns_s {
    nus_node_id_t *pfn_nodes;	/* Nodes, in the order appended */
    uint32_t pfn_count;		/* Nodes in use */
    uint32_t pfn_max;		/* Allocated size of pfn_nodes */
    uint32_t pfn_refs;		/* References; 0 means the slot is free */
} pin_filter_ns_t;

/*
 * Node-set ops for the eval filter.  libxo's evaluator walks the
 * retained tree through these: a node is a pin node atom and a
 * node-set is a slot in dp->xfd_sets.
 */
static inline xo_eval_node_t
pin_filter_node_handle (nus_node_id_t id)
{
    return pa_fixed_atom_of(nus_node_id_atom_of(id));
}

static inline nus_node_t *
pin_filter_node_addr (xo_filter_data_t *dp, xo_eval_node_t node)
{
    if (node == 0)
	return NULL;

    return nus_node_addr(dp->xfd_workspace, nus_node_id(node));
}

pin_filter_ns_t *
pin_filter_ns_addr (xo_filter_data_t *dp, xo_eval_ns_t ns);

xo_eval_ns_t
pin_filter_ns_alloc (xo_filter_data_t *dp);

int
pin_filter_ns_append_id (pin_filter_ns_t *nsp, nus_node_id_t id);

uint32_t
pin_filter_ns_count (xo_filter_data_t *dp, xo_eval_ns_t ns);

xo_eval_node_t
pin_filter_ns_get (xo_filter_data_t *dp, xo_eval_ns_t ns, uint32_t idx);

/*
 * Free the libxml2 docs pin_dyn_copy_nodes() made for dp, when the
 * filter is destroyed.
 */
void
pin_xml_free_docs (xo_filter_data_t *dp);

/*
 * Resolve 'uri' against 'base' (NULL for none).  The result is freed
 * with xo_free; NULL when out of memory.
 */
char *
pin_xml_resolve_uri (const char *uri, const char *base);

/*
 * Copy a document into a new store root, which the caller frees with
 * nus_output_store_free_root.  'docp' is the document, or NULL to read
 * 'url' as XML.  '*stampp' gets the state of the file that was read
 * (PDS_KIND_NONE for 'docp' or a URI that isn't a local file).
 * Returns the null atom when it can't be read.
 */
nus_node_id_t
pin_xml_store_document (nus_workspace_t *pwp, const char *url,
			struct _xmlDoc *docp, struct pin_doc_stamp_s *stampp);

/* Fill '*stampp' with the current state of 'url''s file */
void
pin_xml_doc_stamp (const char *url, struct pin_doc_stamp_s *stampp);

/* Are two stamps the same state of a file? */
int
pin_xml_doc_stamp_equal (const struct pin_doc_stamp_s *ap,
			 const struct pin_doc_stamp_s *bp);

#endif /* LIBSLAX_PIN_FILTER_INT_H */
