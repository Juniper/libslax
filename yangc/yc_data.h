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
 * The data adapter: the only way the validator reads (and, for
 * defaults, writes) instance data.  yc_data_xml.c implements it for
 * libxml2 nodes.
 */

#ifndef LIBSLAX_YC_DATA_H
#define LIBSLAX_YC_DATA_H

#include <stdint.h>

typedef void *yc_dnode_t;	/* An element of the caller's data */

#define YC_DATA_OPS_VERSION 1

/*
 * Only elements are visited.  Strings returned by name, namespace and
 * lookup_ns belong to the data and stay valid while it does; those
 * returned in "malloc'd" form are freed by the caller.
 */
typedef struct yc_data_ops_s {
    unsigned ydo_version;	/* YC_DATA_OPS_VERSION */

    yc_dnode_t (*ydo_first_child)(void *ctx, yc_dnode_t node);
    yc_dnode_t (*ydo_next_sibling)(void *ctx, yc_dnode_t node);
    yc_dnode_t (*ydo_parent)(void *ctx, yc_dnode_t node);
    const char *(*ydo_name)(void *ctx, yc_dnode_t node); /* Local name */
    const char *(*ydo_namespace)(void *ctx, yc_dnode_t node); /* URI or NULL */

    /* Text content, malloc'd, or NULL if there is none */
    char *(*ydo_text)(void *ctx, yc_dnode_t node);

    /*
     * Attribute "index" (from 0): return 0, setting the namespace
     * URI (or NULL), the local name and the malloc'd value; return
     * -1 when there are no more.  Namespace declarations are not
     * attributes.
     */
    int (*ydo_attr)(void *ctx, yc_dnode_t node, unsigned index,
                    const char **nsp, const char **namep, char **valuep);

    /* The namespace URI a prefix (NULL: the default) means at a node */
    const char *(*ydo_lookup_ns)(void *ctx, yc_dnode_t node,
                                 const char *prefix);

    /* Source line, or 0 if not known */
    unsigned (*ydo_line)(void *ctx, yc_dnode_t node);

    /*
     * Optional, used only to add defaults to the caller's data: make
     * a child element in the namespace "ns", with text (or NULL).
     */
    yc_dnode_t (*ydo_add_child)(void *ctx, yc_dnode_t parent, const char *ns,
                                const char *name, const char *text);

    /*
     * Optional, used only to apply edits (yc_edit.c).  The data is
     * changed in place, so the caller passes a copy.
     */

    /* Unlink "node" from its parent and free it with its content */
    void (*ydo_remove)(void *ctx, yc_dnode_t node);

    /*
     * Make "dst" take its text from "src" (a node of the same or
     * another document), along with any prefix declarations "src" has
     * in scope that "dst" lacks.
     */
    void (*ydo_copy_text)(void *ctx, yc_dnode_t dst, yc_dnode_t src);

    /* Move "node" before sibling "ref", or last under its parent if NULL */
    void (*ydo_move_before)(void *ctx, yc_dnode_t node, yc_dnode_t ref);

    /* Add a deep copy of "src" as the last child of "parent" */
    yc_dnode_t (*ydo_copy_child)(void *ctx, yc_dnode_t parent, yc_dnode_t src);

    /* Tag a leaf with a back_data_type_t value (optional) */
    void (*ydo_set_data_type)(void *ctx, yc_dnode_t node, unsigned type);

    /* Read back the tag (BACK_DATA_TYPE_*; 0 if none) (optional) */
    unsigned (*ydo_data_type)(void *ctx, yc_dnode_t node);
} yc_data_ops_t;

/* The adapter for libxml2 elements; "ctx" is not used */
extern const yc_data_ops_t yc_data_xml_ops;

/*
 * The adapter for libnus nodes; "ctx" is a yc_nus_t.  Data is loaded
 * from libxml2 (for line numbers), so the edit-only ops are not set.
 */
extern const yc_data_ops_t yc_data_nus_ops;

typedef struct yc_nus_s yc_nus_t;
struct _xmlDoc;

yc_nus_t *
yc_nus_open (void);

void
yc_nus_close (yc_nus_t *ynp);

/* Load a document into a store; returns the top element or NULL */
yc_dnode_t
yc_nus_load_file (yc_nus_t *ynp, const char *filename, int noblanks);

yc_dnode_t
yc_nus_load_xml (yc_nus_t *ynp, struct _xmlDoc *docp);

/* Make a libxml2 document from a store's elements, for printing */
struct _xmlDoc *
yc_nus_to_xml (yc_nus_t *ynp, yc_dnode_t top);

#endif /* LIBSLAX_YC_DATA_H */
