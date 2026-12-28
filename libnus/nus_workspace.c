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


#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdarg.h>
#include <unistd.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <assert.h>
#include <ctype.h>
#include <limits.h>

#include "slaxconfig.h"
#include <libpsu/psulog.h>
#include <parrotdb/pacommon.h>
#include <parrotdb/paconfig.h>
#include <parrotdb/pammap.h>
#include <parrotdb/pafixed.h>
#include <parrotdb/paarb.h>
#include <parrotdb/paistr.h>
#include <parrotdb/papat.h>
#include <parrotdb/pabitmap.h>
#include <libnus/nus_common.h>
#include <libnus/nus_tree.h>
#include <libnus/nus_workspace.h>
#include <libnus/nus_nodeset.h>

nus_workspace_t *
nus_workspace_open (pa_mmap_t *pmp, const char *name)
{
    pa_istr_t *names = NULL;
    pa_pat_t *names_index = NULL;
    pa_fixed_t *ns_map = NULL;
    pa_pat_t *ns_map_index = NULL;
    pa_fixed_t *srcfiles = NULL;
    pa_pat_t *srcfiles_index = NULL;
    pa_istr_t *pip = NULL;
    pa_arb_t *pap = NULL;
    pa_pat_t *ppp = NULL;
    nus_node_t *nodep = NULL;
    pa_fixed_t *nodes = NULL;
    nus_workspace_t *workp = NULL;
    char namebuf[PA_MMAP_HEADER_NAME_LEN];
    pa_fixed_t *nodeset_chunks = NULL, *nodeset_info = NULL;

    /* Holds the names of our elements, attributes, etc */
    nus_mk_name(namebuf, name, "names");
    nus_namepool_open(pmp, namebuf, &names, &names_index);
    if (names == NULL)
	goto fail;

    nus_mk_name(namebuf, name, "namespaces");
    nus_ns_open(pmp, namebuf, &ns_map, &ns_map_index);
    if (ns_map == NULL)
	goto fail;

    nus_mk_name(namebuf, name, "srcfiles");
    nus_srcfile_open(pmp, namebuf, &srcfiles, &srcfiles_index);
    if (srcfiles == NULL)
	goto fail;

    nodes = pa_fixed_open(pmp, nus_mk_name(namebuf, name, "nodes"), NUS_SHIFT,
			 sizeof(*nodep), NUS_MAX_ATOMS);
    if (nodes == NULL)
	goto fail;

    pap = pa_arb_open(pmp, nus_mk_name(namebuf, name, "data"));
    if (pap == NULL)
	goto fail;

    nodeset_chunks = pa_fixed_open(pmp,
			nus_mk_name(namebuf, name, "nodeset-chunks"), NUS_SHIFT,
			NUS_NODESET_CHUNK_SIZE, NUS_MAX_ATOMS);
    if (nodeset_chunks == NULL)
	goto fail;

    /* Ensure that our freshly allocated data is zeroed */
    pa_fixed_set_flags(nodeset_chunks, PFF_INIT_ZERO);

    nodeset_info = pa_fixed_open(pmp,
			nus_mk_name(namebuf, name, "nodeset-info"), NUS_SHIFT,
			sizeof(nus_nodeset_info_t), NUS_MAX_ATOMS);
    if (nodeset_info == NULL)
	goto fail;

    /* Ensure that our freshly allocated data is zeroed */
    pa_fixed_set_flags(nodeset_info, PFF_INIT_ZERO);

    workp = calloc(1, sizeof(*workp));
    if (workp == NULL)
	goto fail;

    workp->nw_mmap = pmp;
    workp->nw_nodes = nodes;
    workp->nw_names = names;
    workp->nw_names_index = names_index;
    workp->nw_ns_map = ns_map;
    workp->nw_ns_map_index = ns_map_index;
    workp->nw_srcfiles = srcfiles;
    workp->nw_srcfiles_index = srcfiles_index;
    workp->nw_textpool = pap;
    workp->nw_nodeset_chunks = nodeset_chunks;
    workp->nw_nodeset_info = nodeset_info;

    return workp;

 fail:
    if (nodeset_chunks != NULL)
	pa_fixed_close(nodeset_chunks);
    if (nodeset_info != NULL)
	pa_fixed_close(nodeset_info);
    if (pap != NULL)
	pa_arb_close(pap);
    if (pip != NULL)
	pa_istr_close(pip);
    if (ppp != NULL)
	pa_pat_close(ppp);
    if (nodes != NULL)
	pa_fixed_close(nodes);
    if (names != NULL)
	pa_istr_close(names);
    if (names_index != NULL)
	pa_pat_close(names_index);
    if (ns_map != NULL)
	pa_fixed_close(ns_map);
    if (ns_map_index != NULL)
	pa_pat_close(ns_map_index);
    if (srcfiles != NULL)
	nus_srcfile_close(srcfiles, srcfiles_index);

    return NULL;
}

/* Key function for the namepool patricia tree (istr-backed) */
static const psu_byte_t *
nus_namepool_key_func (pa_pat_t *pp, pa_pat_data_atom_t datom)
{
    return (const psu_byte_t *)
	pa_istr_atom_string(pp->pp_data,
			    pa_istr_atom(pa_pat_data_atom_of(datom)));
}

/*
 * Key function for a patricia tree over a pa_fixed table, keyed on
 * the bytes of the entry (the namespace map, the script files)
 */
static const uint8_t *
nus_ns_key_func (pa_pat_t *pp, pa_pat_data_atom_t datom)
{
    return pa_fixed_atom_addr(pp->pp_data,
			      pa_fixed_atom(pa_pat_data_atom_of(datom)));
}

void
nus_namepool_open (pa_mmap_t *pmap, const char *basename,
		  pa_istr_t **namesp, pa_pat_t **names_indexp)
{
    char namebuf[PA_MMAP_HEADER_NAME_LEN];
    pa_istr_t *pip = NULL;
    pa_pat_t *ppp = NULL;

    /* The name pool holds the names of our elements, attributes, etc */
    pip = pa_istr_open(pmap, nus_mk_name(namebuf, basename, "data"),
		       NUS_SHIFT, NUS_ISTR_SHIFT, NUS_MAX_ATOMS);
    if (pip == NULL)
	return;

    ppp = pa_pat_open(pmap, nus_mk_name(namebuf, basename, "index"),
		      pip, nus_namepool_key_func,
		      PA_PAT_MAXKEY, NUS_SHIFT, NUS_MAX_ATOMS);
    if (ppp == NULL) {
	pa_istr_close(pip);
	return;
    }

    *namesp = pip;
    *names_indexp = ppp;
}

void
nus_ns_open (pa_mmap_t *pmap, const char *basename,
	    pa_fixed_t **nsp, pa_pat_t **ns_indexp)
{
    char namebuf[PA_MMAP_HEADER_NAME_LEN];
    pa_fixed_t *pfp = NULL;
    pa_pat_t *ppp = NULL;

    /* The ns pool holds the names of our elements, attributes, etc */
    pfp = pa_fixed_open(pmap, nus_mk_name(namebuf, basename, "data"),
			NUS_SHIFT, sizeof(nus_ns_map_t), NUS_MAX_ATOMS);
    if (pfp == NULL)
	return;

    ppp = pa_pat_open(pmap, nus_mk_name(namebuf, basename, "index"),
		      pfp, nus_ns_key_func,
		      PA_PAT_MAXKEY, NUS_SHIFT, NUS_MAX_ATOMS);
    if (ppp == NULL) {
	pa_fixed_close(pfp);
	return;
    }

    *nsp = pfp;
    *ns_indexp = ppp;
}

/*
 * Open the script file table.  Like the namespace map, it is indexed
 * on the bytes of its entries.  Its size is capped so an id fits in
 * nus_srcloc_t's nsl_file.
 */
void
nus_srcfile_open (pa_mmap_t *pmap, const char *basename,
		  pa_fixed_t **srcfilesp, pa_pat_t **srcfiles_indexp)
{
    char namebuf[PA_MMAP_HEADER_NAME_LEN];
    pa_fixed_t *pfp = NULL;
    pa_pat_t *ppp = NULL;

    pfp = pa_fixed_open(pmap, nus_mk_name(namebuf, basename, "data"),
			NUS_SHIFT, sizeof(nus_srcfile_t), NUS_SRCFILE_MAX);
    if (pfp == NULL)
	return;

    ppp = pa_pat_open(pmap, nus_mk_name(namebuf, basename, "index"),
		      pfp, nus_ns_key_func,
		      PA_PAT_MAXKEY, NUS_SHIFT, NUS_SRCFILE_MAX);
    if (ppp == NULL) {
	pa_fixed_close(pfp);
	return;
    }

    *srcfilesp = pfp;
    *srcfiles_indexp = ppp;
}

void
nus_srcfile_close (pa_fixed_t *srcfiles, pa_pat_t *srcfiles_index)
{
    pa_pat_close(srcfiles_index);
    pa_fixed_close(srcfiles);
}

/*
 * The index key of a string too long for the patricia tree (or one
 * starting with NUS_NAMEPOOL_LONG): the marker byte, then the
 * string's FNV-1a hash and length in hex.  Returns the key's length.
 */
static size_t
nus_namepool_keyform (const char *data, size_t len, char *buf, size_t size)
{
    uint64_t hash = 0xcbf29ce484222325ULL;

    for (size_t i = 0; i < len; i++) {
	hash ^= (unsigned char) data[i];
	hash *= 0x100000001b3ULL;
    }

    int rc = snprintf(buf, size, "%c%016llx%zx", NUS_NAMEPOOL_LONG,
		      (unsigned long long) hash, len);
    return (rc > 0) ? (size_t) rc : 0;
}

/*
 * A string the patricia tree can't key directly is stored as
 * "keyform\0string" and indexed by its keyform.  Two strings can share
 * a keyform only by a hash collision; then the later one is stored
 * without an index entry, so a create still gets the right string
 * (as its own atom) and a find gets nothing.
 */
static nus_name_id_t
nus_namepool_atom_long (nus_workspace_t *pwp, const char *data, size_t len,
			nus_boolean_t createp)
{
    pa_pat_t *ppp = pwp->nw_names_index;
    char key[NUS_NAMEPOOL_KEYFORM_MAX];
    size_t klen = nus_namepool_keyform(data, len, key, sizeof(key));
    nus_boolean_t collided = FALSE;

    pa_pat_data_atom_t datom = pa_pat_get_atom(ppp, klen + 1, key);
    if (!pa_pat_data_is_null(datom)) {
	nus_name_id_t id = nus_name_id(pa_pat_data_atom_of(datom));
	if (strcmp(nus_namepool_string(pwp, id), data) == 0)
	    return id;
	collided = TRUE;
    }

    if (!createp)
	return nus_name_id(PA_NULL_ATOM);

    size_t blen = klen + 1 + len;
    char *buf = malloc(blen + 1);
    if (buf == NULL)
	return nus_name_id(PA_NULL_ATOM);

    memcpy(buf, key, klen + 1);
    memcpy(buf + klen + 1, data, len + 1);

    pa_istr_atom_t iatom = pa_istr_nstring(pwp->nw_names, buf, blen);
    free(buf);

    if (pa_istr_is_null(iatom)) {
	pa_warning(0, "namepool create failed for a %zu-byte string", len);
	return nus_name_id(PA_NULL_ATOM);
    }

    datom = pa_pat_data_atom(pa_istr_atom_of(iatom));
    if (!collided && !pa_pat_add(ppp, datom, klen + 1))
	pa_warning(0, "duplicate namepool key: %s", key + 1);

    return nus_name_id(pa_pat_data_atom_of(datom));
}

/*
 * Return a name atom for a string in the name pool.  Our patricia tree
 * has data atoms that are istr atoms, which we turn into name atoms.
 * It's some ugly "atom smashing" that keeps us type safe.  Think of it
 * as lead shielding.
 */
nus_name_id_t
nus_namepool_atom (nus_workspace_t *pwp, const char *data, nus_boolean_t createp)
{
    size_t slen = strlen(data);

    if (slen + 1 > PA_PAT_MAXKEY
	    || (unsigned char) data[0] == NUS_NAMEPOOL_LONG)
	return nus_namepool_atom_long(pwp, data, slen, createp);

    uint16_t len = slen + 1;
    pa_pat_t *ppp = pwp->nw_names_index;

    pa_pat_data_atom_t datom = pa_pat_get_atom(ppp, len, data);
    if (pa_pat_data_is_null(datom) && createp) {
	/* Allocate the name from our pool and add it to the tree */
	pa_istr_atom_t iatom = pa_istr_string(pwp->nw_names, data);
	datom = pa_pat_data_atom(pa_istr_atom_of(iatom));
	if (pa_istr_is_null(iatom))
	    pa_warning(0, "namepool create key failed for key '%s'", data);
	else if (!pa_pat_add(ppp, datom, len))
	    pa_warning(0, "duplicate key: %s", data);
    }

    return nus_name_id(pa_pat_data_is_null(datom) ? PA_NULL_ATOM
					           : pa_pat_data_atom_of(datom));
}

pa_arb_atom_t
nus_get_attrib (nus_workspace_t *pwp, nus_node_t *nodep, nus_name_id_t name_id)
{
    nus_node_id_t node_id;
    nus_depth_t depth = nodep->nn_depth;

    if (!(nodep->nn_flags & NNF_ATTRIBS_PRESENT))
	return pa_arb_atom(PA_NULL_ATOM);

#if 0 /* XXX */
    if (!(nodep->nn_flags & NNF_ATTRIBS_EXTRACTED))
	nus_node_attrib_extract(pwp, nodep);
#endif

    for (node_id = nus_node_child(nodep); !nus_node_id_is_null(node_id);
	 node_id = nodep->nn_next) {
	nodep = nus_node_addr(pwp, node_id);
	if (nodep == NULL)	/* Should not occur */
	    break;

	if (nodep->nn_depth <= depth)
	    break;		/* Found end of children */

	if (nodep->nn_type != NUS_TYPE_ATTRIB)
	    continue;

	if (nus_name_id_equal(nodep->nn_name, name_id))
	    return nus_node_text(nodep);
    }

    return pa_arb_atom(PA_NULL_ATOM);
}

/*
 * Find the index of a given prefix-to-uri mapping.
 *
 * Note that we allow empty strings for either of these values, since
 * that's how we define the current namespace (when prefix is empty)
 * or the default namespace (when uri is empty).
 *
 * Note also that different return values from this do not imply
 * different namespace, just different prefix mappings.  One can use
 * distinct prefixes to access same namespace, like:
 *    <a xmlns="a.men"><amen:b xmlns:amen="a.men"/></a>
 * Retaining this information allows us to emit XML identical to the
 * original input.  The cost is an extra lookup in nw_ns_map to see
 * the underlaying atom numbers of the URI strings (which reside in
 * the name pool).  Another fine engineering trade off that's such to
 * bite me in the lower cheeks one day.
 */
nus_ns_map_id_t
nus_ns_find (nus_workspace_t *pwp, const char *prefix, const char *uri,
	    nus_boolean_t createp)
{
    nus_name_id_t prefix_atom = nus_name_id_null_atom();
    nus_name_id_t uri_atom = nus_name_id_null_atom();

    if (prefix != NULL && *prefix != '\0') {
	prefix_atom = nus_namepool_atom(pwp, prefix, TRUE);
	if (nus_name_id_is_null(prefix_atom))
	    return nus_ns_map_id_null_atom();
    }

    if (uri != NULL && *uri != '\0') {
	uri_atom = nus_namepool_atom(pwp, uri, TRUE);
	if (nus_name_id_is_null(uri_atom))
	    return nus_ns_map_id_null_atom();
    }

    pa_pat_t *ppp = pwp->nw_ns_map_index;
    nus_ns_map_t ns = { prefix_atom, uri_atom };
    pa_pat_data_atom_t datom = pa_pat_get_atom(ppp, sizeof(ns), &ns);
    if (pa_pat_data_is_null(datom) && createp) {
	nus_ns_map_id_t ns_id;
	nus_ns_map_t *nsp = nus_ns_map_alloc(pwp, &ns_id);
	if (nsp == NULL) {
	    pa_warning(0, "namespace create key failed for '%s%s%s'",
		       prefix ?: "", prefix ? ":" : "", uri ?: "");
	    return nus_ns_map_id_null_atom();
	}

	*nsp = ns;		/* Initialize newly allocated ns_map entry */

	datom = pa_pat_data_atom(pa_fixed_atom_of(nus_ns_map_id_atom_of(ns_id)));
	if (!pa_pat_add(ppp, datom, sizeof(ns))) {
	    nus_ns_map_free(pwp, ns_id);

	    pa_warning(0, "duplicate key failure for namespace '%s%s%s'",
		       prefix ?: "", prefix ? ":" : "", uri ?: "");
	    return nus_ns_map_id_null_atom();
	}

	return ns_id;
    }

    return pa_pat_data_is_null(datom) ? nus_ns_map_id_null_atom()
				      : nus_ns_map_id(pa_pat_data_atom_of(datom));
}

nus_srcfile_id_t
nus_srcfile_find (nus_workspace_t *pwp, const char *path,
		  nus_boolean_t createp)
{
    if (path == NULL || *path == '\0')
	return nus_srcfile_id_null_atom();

    nus_name_id_t path_atom = nus_namepool_atom(pwp, path, createp);
    if (nus_name_id_is_null(path_atom))
	return nus_srcfile_id_null_atom();

    pa_pat_t *ppp = pwp->nw_srcfiles_index;
    nus_srcfile_t sf = { path_atom };
    pa_pat_data_atom_t datom = pa_pat_get_atom(ppp, sizeof(sf), &sf);
    if (!pa_pat_data_is_null(datom))
	return nus_srcfile_id(pa_pat_data_atom_of(datom));

    if (!createp)
	return nus_srcfile_id_null_atom();

    nus_srcfile_id_t sf_id;
    nus_srcfile_t *sfp = nus_srcfile_alloc(pwp, &sf_id);
    if (sfp == NULL)
	return nus_srcfile_id_null_atom();

    /* A "max-atoms" config setting could make the table too big */
    if (pa_fixed_atom_of(nus_srcfile_id_atom_of(sf_id)) > UINT16_MAX) {
	nus_srcfile_free(pwp, sf_id);
	return nus_srcfile_id_null_atom();
    }

    *sfp = sf;

    datom = pa_pat_data_atom(pa_fixed_atom_of(nus_srcfile_id_atom_of(sf_id)));
    if (!pa_pat_add(ppp, datom, sizeof(sf))) {
	nus_srcfile_free(pwp, sf_id);
	return nus_srcfile_id_null_atom();
    }

    return sf_id;
}

const char *
nus_srcloc_path (nus_workspace_t *pwp, const nus_srcloc_t *locp)
{
    if (locp == NULL || locp->nsl_file == 0)
	return NULL;

    nus_srcfile_t *sfp = nus_srcfile_addr(pwp, nus_srcfile_id(locp->nsl_file));
    if (sfp == NULL || nus_name_id_is_null(sfp->nsf_path))
	return NULL;

    return nus_namepool_string(pwp, sfp->nsf_path);
}

void
nus_namepool_close (pa_istr_t *names, pa_pat_t *names_index)
{
    pa_pat_close(names_index);
    pa_istr_close(names);
}

void
nus_ns_close (pa_fixed_t *ns_map, pa_pat_t *ns_map_index)
{
    pa_pat_close(ns_map_index);
    pa_fixed_close(ns_map);
}

void
nus_workspace_close (nus_workspace_t *workp)
{
    if (workp == NULL)
	return;

    pa_fixed_close(workp->nw_nodeset_info);
    pa_fixed_close(workp->nw_nodeset_chunks);
    pa_arb_close(workp->nw_textpool);
    nus_srcfile_close(workp->nw_srcfiles, workp->nw_srcfiles_index);
    nus_ns_close(workp->nw_ns_map, workp->nw_ns_map_index);
    nus_namepool_close(workp->nw_names, workp->nw_names_index);
    pa_fixed_close(workp->nw_nodes);

    free(workp);
}
