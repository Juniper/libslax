/*
 * Copyright (c) 2016, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer (phil@) August 2016
 *
 * Node set are ordered collections of nodes, and must be elastic to
 * allow for growth.  We make them in "chunks", which are pages of
 * node atom numbers, with a small overhead to tell us when to add the
 * next node.  A nodeset has in "info" section located in the memory
 * mapped segement that describes the node set's type and list of
 * chunks, which we wrap in a user-space data structure that keeps our
 * API sane.  This is not a "traditional" info data, since it lives in
 * a fixed-array to make creation of multiple node sets trivial.
 */

#ifndef LIBSLAX_NUS_NODESET_H
#define LIBSLAX_NUS_NODESET_H

#include "slaxconfig.h"
#include <libpsu/psulog.h>
#include <parrotdb/pafixed.h>

typedef uint8_t nus_nodeset_type_t;
typedef uint8_t nus_nodeset_flags_t;
typedef pa_atom_t nus_nodeset_chunk_id_t;

/*
 * Describes a node set, as viewed from the mmap.  first/last work
 * as a tail-queue to allow easy addition of new nodes.
 */
typedef struct nus_nodeset_info_s {
    nus_nodeset_type_t nnsi_type;   /* Node set type */
    nus_nodeset_flags_t nnsi_flags; /* Flags */
    uint16_t nnsi_chunk_size;	   /* Size of chunk */
    nus_nodeset_chunk_id_t nnsi_first; /* Start of chain of chunks */
    nus_nodeset_chunk_id_t nnsi_last; /* End of chain of chunks */
} nus_nodeset_info_t;

#define NUS_NSTYPE_NORMAL 0	/* Normal node set */
#define NUS_NSTYPE_RTF	1	/* Result tree fragment */
#define NUS_NSTYPE_VAR	2	/* Normal variable */
#define NUS_NSTYPE_MVAR	3	/* Mutable variable */

/*
 * The chunk is a page of nodes within a listed list.
 */
typedef struct nus_nodeset_chunk_s {
    nus_nodeset_chunk_id_t nnsc_next;		/* Next chunk in the chain */
    uint32_t nnsc_count;	/* Number of used nodes in this chunk */
    pa_atom_t nnsc_nodes[0];	/* Member nodes */
} nus_nodeset_chunk_t;

#define NUS_NODESET_CHUNK_SHIFT	8
#define NUS_NODESET_CHUNK_SIZE	(1 << NUS_NODESET_CHUNK_SHIFT)
#define NUS_NODESET_CHUNK_ALLOC_COUNT(_size) \
    ((_size - sizeof(nus_nodeset_chunk_t)) / sizeof(pa_atom_t))

/*
 * Number of nodes in a single chunk, meaning a page of node records,
 * minus the "overhead" (nus_nodeset_chunk_t).
 */
#define NUS_NODESET_NUM_PER_CHUNK \
    ((NUS_NODESET_CHUNK_SIZE - sizeof(nus_nodeset_chunk_t)) / sizeof(pa_atom_t))

typedef pa_atom_t nus_nodeset_info_atom_t; /* Our atom type */

typedef struct nus_nodeset_s {
    nus_workspace_t *nns_workspace; /* Current workspace */
    nus_nodeset_info_atom_t nns_info_atom;  /* Our info block's atom number */
    nus_nodeset_info_t *nns_infop;  /* Our info block pointer */
} nus_nodeset_t;

#define nns_type nns_infop->nnsi_type
#define nns_flags nns_infop->nnsi_flags
#define nns_first nns_infop->nnsi_first
#define nns_last nns_infop->nnsi_last

/* These includes need the above types */
#include "gen/nus_nodeset_chunk_gen.h"
#include "gen/nus_nodeset_info_gen.h"

/*
 * Create a nodeset in the given workspace with the given type and flags.
 * A nodeset consists of three parts: an "info" block that lives in
 * the mmap, holding the parameters for this nodeset, a "user space"
 * structure that points to the info block, and a series of "chunks",
 * into which new members are inserted.  Both our info and our chunks have
 * PFF_INIT_ZERO flag set, so we don't need to explicitly zero them when
 * allocated.
 */
static inline nus_nodeset_t *
nus_nodeset_alloc (nus_workspace_t *pwp, nus_nodeset_type_t type,
		  nus_nodeset_flags_t flags)
{
    nus_nodeset_info_atom_t info_atom;
    nus_nodeset_info_t *infop = nus_nodeset_info_alloc(pwp, &info_atom);
    if (infop == NULL)
	return NULL;

    nus_nodeset_t *nodeset = calloc(1, sizeof(*nodeset));
    if (nodeset == NULL) {
	nus_nodeset_info_free(pwp, info_atom);
	return NULL;
    }

    /* Fill in the structures */
    nodeset->nns_workspace = pwp;
    nodeset->nns_infop = infop;
    nodeset->nns_info_atom = info_atom;
    infop->nnsi_type = type;
    infop->nnsi_flags = flags;

    /*
     * We need to reverse the calculation for our chunk size, since
     * the config file might have doctored the size/shift away from
     * the default value (NUS_NODESET_CHUNK_SIZE).  Also pa_fixed rounds
     * the value up to word size, which shouldn't affect us, SNOs aren't.
     */
    infop->nnsi_chunk_size
	= NUS_NODESET_CHUNK_ALLOC_COUNT(pwp->nw_nodeset_chunks->pf_atom_size);

    return nodeset;
}

/*
 * Add a node to a nodeset, allocating a new chunk if needed
 */
static inline void
nus_nodeset_add (nus_nodeset_t *nodeset, pa_atom_t node_atom)
{
    nus_nodeset_chunk_t *chunkp;
    pa_atom_t atom;

    if (nodeset->nns_first == PA_NULL_ATOM) {
	/* Our nodeset is empty, so we allocate the first chunk */
	chunkp = nus_nodeset_chunk_alloc(nodeset, &atom);
	if (chunkp == NULL)
	    return;

	/*
	 * Atom is the atom of the new chunk, which we record as
	 * both the first and last chunk.
	 */
	nodeset->nns_first = nodeset->nns_last = atom;

    } else {
	/* Not empty; determing if the last chunk is full */
	chunkp = nus_nodeset_chunk_addr(nodeset, nodeset->nns_last);
	if (chunkp == NULL)
	    return;		/* Should not occur */

	if (chunkp->nnsc_count == nodeset->nns_infop->nnsi_chunk_size) {
	    /* Full house; make a new chunk */
	    nus_nodeset_chunk_t *newp = nus_nodeset_chunk_alloc(nodeset, &atom);
	    if (newp == NULL)
		return;		/* Out of memory */

	    chunkp->nnsc_next = atom; /* Add to linked list */
	    nodeset->nns_last = atom;

	    chunkp = newp;	/* Use newp as our chunk */
	}
    }

    /* Finally, add the node to the end of the last chunk */
    chunkp->nnsc_nodes[chunkp->nnsc_count++] = node_atom;
}

/*
 * Free a nodeset, releasing any resources it holds
 */
static inline void
nus_nodeset_free (nus_nodeset_t *nodeset)
{
    if (nodeset == NULL)
	return;

    nus_workspace_t *pwp = nodeset->nns_workspace;
    nus_nodeset_chunk_t *chunkp;
    nus_nodeset_chunk_id_t id, last_id;

    id = nodeset->nns_first;
    nodeset->nns_first = PA_NULL_ATOM;

    /* Free all the chunks inside this nodeset */
    for (chunkp = nus_nodeset_chunk_addr(nodeset, id); chunkp;
	 chunkp = nus_nodeset_chunk_addr(nodeset, id)) {
	last_id = id;
	id = chunkp->nnsc_next; /* Fetch before free */
	nus_nodeset_chunk_free(nodeset, last_id);
	if (id == PA_NULL_ATOM)
	    break;
    }

    /* Free the info and user-space pieces */
    nus_nodeset_info_free(pwp, nodeset->nns_info_atom);
    free(nodeset);
}

static inline void
nus_nodeset_dump (nus_nodeset_t *nodeset)
{
    if (nodeset == NULL)
	return;

    nus_nodeset_chunk_t *chunkp;
    nus_nodeset_chunk_id_t id = nodeset->nns_first;
    uint32_t j;

    psu_log("nodeset dump for %u: [%u:%u]",
	    nodeset->nns_info_atom, nodeset->nns_first, nodeset->nns_last);

    /* Visit all the chunks inside this nodeset */
    for (chunkp = nus_nodeset_chunk_addr(nodeset, id); chunkp;
	 chunkp = nus_nodeset_chunk_addr(nodeset, id)) {
	psu_log("  nodeset chunk %u: (%d)", id, chunkp->nnsc_count);
	for (j = 0; j < chunkp->nnsc_count; j++)
	    psu_log("    member %u", chunkp->nnsc_nodes[j]);
	id = chunkp->nnsc_next; /* Fetch before free */
    }
}

#endif /* LIBSLAX_NUS_NODESET_H */
