/*
 * Copyright (c) 2016, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer (phil@) July 2016
 *
 * A "workspace" is a space where we work, creating nodes, names,
 * atoms, etc.   It can commonize these pools from which these are
 * built, allowing multiple trees (documents) to share.
 */

#ifndef LIBSLAX_NUS_WORKSPACE_H
#define LIBSLAX_NUS_WORKSPACE_H

#include <string.h>
#include <parrotdb/pafixed.h>
#include <parrotdb/paarb.h>
#include <parrotdb/paistr.h>
#include <parrotdb/papat.h>
#include <libnus/nus_node.h>
#include <libnus/nus_srcfile.h>

typedef struct nus_workspace_s {
    pa_mmap_t *nw_mmap;	/* Base memory information */
    pa_fixed_t *nw_nodes;	/* Pool of nodes (nus_node_t) */
    pa_istr_t *nw_names;	/* Array of names (element, attr, etc) */
    pa_pat_t *nw_names_index;	/* Patricia tree for names */
    pa_fixed_t *nw_ns_map; /* Map from prefixes to URLs (nus_ns_map_t) */
    pa_pat_t *nw_ns_map_index;	/* Index of nw_ns_map entries */
    pa_fixed_t *nw_srcfiles;	/* Script files (nus_srcfile_t) */
    pa_pat_t *nw_srcfiles_index; /* Index of nw_srcfiles entries */
    pa_arb_t *nw_textpool;	/* Text data values */
    pa_fixed_t *nw_nodeset_chunks; /* Pool of chunks for nodesets node lists */
    pa_fixed_t *nw_nodeset_info; /* Pool of chunks for nodeset "info" data */
} nus_workspace_t;

nus_workspace_t *
nus_workspace_open (pa_mmap_t *pmp, const char *name);

void
nus_workspace_close (nus_workspace_t *workp);

void
nus_namepool_open (pa_mmap_t *pmap, const char *basename,
		  pa_istr_t **namesp, pa_pat_t **names_indexp);

void
nus_namepool_close (pa_istr_t *names, pa_pat_t *names_index);

void
nus_ns_open (pa_mmap_t *pmap, const char *basename,
	    pa_fixed_t **nsp, pa_pat_t **ns_indexp);

void
nus_ns_close (pa_fixed_t *ns_map, pa_pat_t *ns_map_index);

void
nus_srcfile_open (pa_mmap_t *pmap, const char *basename,
		  pa_fixed_t **srcfilesp, pa_pat_t **srcfiles_indexp);

void
nus_srcfile_close (pa_fixed_t *srcfiles, pa_pat_t *srcfiles_index);

nus_ns_map_id_t
nus_ns_find (nus_workspace_t *pwp, const char *prefix, const char *uri,
	    nus_boolean_t createp);

#include "gen/nus_node_gen.h"

nus_name_id_t
nus_namepool_atom (nus_workspace_t *pwp, const char *data, nus_boolean_t createp);

/*
 * A string too long for the name index (or one starting with this
 * byte) is stored behind a short key: "keyform\0string", where the
 * keyform starts with NUS_NAMEPOOL_LONG (see nus_namepool_atom).
 */
#define NUS_NAMEPOOL_LONG	0xff
#define NUS_NAMEPOOL_KEYFORM_MAX 40 /* Marker, hash and length, in hex */

static inline const char *
nus_namepool_string (nus_workspace_t *pwp, nus_name_id_t name_id)
{
    const char *str = pa_istr_atom_string(pwp->nw_names,
					  pa_istr_atom(name_id.nnid_atom));

    if (str && (unsigned char) str[0] == NUS_NAMEPOOL_LONG)
	str += strlen(str) + 1;

    return str;
}

pa_arb_atom_t
nus_get_attrib (nus_workspace_t *pwp, nus_node_t *nodep, nus_name_id_t name_id);

static inline const char *
nus_textpool_string (nus_workspace_t *pwp, pa_atom_t atom)
{
    return pa_arb_atom_addr(pwp->nw_textpool, pa_arb_atom(atom));
}

static inline const char *
nus_get_attrib_string (nus_workspace_t *pwp, nus_node_t *nodep,
		      nus_name_id_t name_id)
{
    pa_arb_atom_t atom = nus_get_attrib(pwp, nodep, name_id);
    return pa_arb_is_null(atom) ? NULL : nus_textpool_string(pwp, pa_arb_atom_of(atom));
}

#include "gen/nus_ns_map_gen.h"
#include "gen/nus_srcfile_gen.h"

/*
 * Return the id of the script file 'path', adding it if 'createp' is
 * set.  Returns the null id for a NULL or empty path, or when the
 * table is full.
 */
nus_srcfile_id_t
nus_srcfile_find (nus_workspace_t *pwp, const char *path,
		  nus_boolean_t createp);

/* Return the nsl_file value for a script file id */
static inline uint16_t
nus_srcfile_index (nus_srcfile_id_t id)
{
    return (uint16_t) pa_fixed_atom_of(nus_srcfile_id_atom_of(id));
}

/* Return the path of the file a location is in, or NULL if unknown */
const char *
nus_srcloc_path (nus_workspace_t *pwp, const nus_srcloc_t *locp);

#endif /* LIBSLAX_NUS_WORKSPACE_H */

