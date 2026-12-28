/*
 * Copyright (c) 2016-2017, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer <phil@>, April 2016
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <unistd.h>
#include <string.h>
#include <sys/types.h>
#include <assert.h>
#include <stddef.h>

#include <libpsu/psualloc.h>
#include <libpsu/psulog.h>
#include <parrotdb/pacommon.h>
#include <parrotdb/paconfig.h>
#include <parrotdb/pammap.h>
#include <parrotdb/pafixed.h>
#include <parrotdb/paistr.h>
#include <parrotdb/papat.h>

/*
 * We need to allocate "len" bytes of space, and return an atom
 * representing it.  Since we're not holding any information for
 * freeing that space, we can just pull off the next "n" atoms
 * and return them.  The inline version handles this for us, so
 * if we're here, there's not enough free atom to cover "len".
 * There are two cases: (a) len needs multiple pages, or (b) we
 * just need a single page.  Either way, we allocate a number of
 * pages, record the leftovers, and return the first atom.
 */
pa_istr_atom_t
pa_istr_nstring_alloc (pa_istr_t *pip, const char *string, size_t len)
{
    unsigned max_page = pip->pi_max_atoms >> pip->pi_shift;
    unsigned slot = pip->pi_next_page;

    if (slot >= max_page)	/* If we're out of slots, we're done */
	return pa_istr_null_atom();

    unsigned len_atoms = pa_items_shift32(len + 1, pip->pi_atom_shift);

    pa_atom_t count = 1 << pip->pi_shift; /* Atoms per page */
    size_t bytes_per_page = count << pip->pi_atom_shift;

    size_t size = pa_roundup32(len + 1, bytes_per_page);

    /* Make sure we're a full page for the underlaying allocator */
    if (pip->pi_shift > PA_MMAP_ATOM_SHIFT)
	size = pa_roundup_shift32(size, PA_MMAP_ATOM_SHIFT);

    /* Number of atoms needed to cover the allocation */
    unsigned num_atoms = size >> pip->pi_atom_shift;

    pa_mmap_atom_t matom = pa_mmap_alloc(pip->pi_mmap, size);
    if (pa_mmap_is_null(matom))
	return pa_istr_null_atom();

    /* Fill in the page table and advance the free-slot counter */
    pa_istr_page_set(pip, slot, matom);
    pip->pi_next_page += 1;

    pa_istr_data_atom_t atom;
    atom = pa_istr_data_atom(slot << pip->pi_shift); /* Turn matom to atom */

    /* If we allocated extra space, record it */
    if (size <= bytes_per_page && len_atoms < num_atoms) {
	pip->pi_left = count - len_atoms;
	pip->pi_free = pa_istr_data_atom(pa_istr_data_atom_of(atom) + len_atoms);
    }

    char *data = pa_istr_data_atom_addr(pip, atom);
    if (data) {
	memcpy(data, string, len);
	data[len] = '\0';
    }

    return pa_istr_atom_to_index(pip, atom);
}

/*
 * Key function for the intern patricia trie.  Given a pat data atom that
 * encodes a pa_istr_atom_t, return the stored string bytes as the key.
 * The key includes the NUL terminator so no string can be a prefix of another.
 */
static const psu_byte_t *
pa_istr_intern_key_func (pa_pat_t *pp, pa_pat_data_atom_t datom)
{
    pa_istr_t *pip = pp->pp_data;
    pa_istr_atom_t iatom = pa_istr_atom(pa_pat_data_atom_of(datom));
    return (const psu_byte_t *) pa_istr_atom_string(pip, iatom);
}

/*
 * Intern (deduplicate) a string: look it up in the patricia trie and return
 * the existing atom if found, otherwise allocate and register a new one.
 * Falls back to plain pa_istr_nstring when interning is not enabled.
 */
pa_istr_atom_t
pa_istr_intern_nstring (pa_istr_t *pip, const char *string, size_t len)
{
    if (pip->pi_intern == NULL)
	return pa_istr_nstring(pip, string, len);

    /* Key includes the NUL terminator; cap at PA_PAT_MAXKEY */
    uint16_t key_bytes = (len + 1 > PA_PAT_MAXKEY)
	? PA_PAT_MAXKEY : (uint16_t)(len + 1);

    pa_pat_node_t *node = pa_pat_get(pip->pi_intern, key_bytes, string);
    if (node != NULL) {
	pa_pat_data_atom_t datom = pa_pat_node_data(pip->pi_intern, node);
	return pa_istr_atom(pa_pat_data_atom_of(datom));
    }

    pa_istr_atom_t iatom = pa_istr_nstring(pip, string, len);
    if (!pa_istr_is_null(iatom)) {
	pa_pat_data_atom_t datom = pa_pat_data_atom(pa_istr_atom_of(iatom));
	pa_pat_add(pip->pi_intern, datom, key_bytes);
    }
    return iatom;
}

/*
 * The most brutal of the initializers: the caller has an existing
 * base and info block for our use.  We just take them.
 */
void
pa_istr_init_from_block (pa_istr_t *pip, void *base,
			 pa_istr_info_t *infop)
{
    pip->pi_base = base;
    pip->pi_infop = infop;
}

void
pa_istr_init (pa_mmap_t *pmp, pa_istr_t *pip, const char *name,
	      pa_shift_t shift, uint16_t atom_shift, uint32_t max_atoms)
{
    shift = pa_config_value32(name, "shift", shift);
    atom_shift = pa_config_value32(name, "atom-shift", atom_shift);
    max_atoms = pa_config_value32(name, "max-atoms", max_atoms);

    /* Round max_atoms up to the next page size */
    max_atoms = pa_roundup_shift32(max_atoms, shift);

    /* Fill in the rest of the fields from the argument list */
    pip->pi_shift = shift;
    pip->pi_atom_shift = atom_shift;
    pip->pi_max_atoms = max_atoms;
    pip->pi_mmap = pmp;

    if (pa_mmap_is_null(pip->pi_datap->pid_base)) {
	/* First creation: allocate and zero the page table */
	size_t size = (max_atoms >> shift) * sizeof(pa_mmap_atom_t);

	pa_mmap_atom_t atom = pa_mmap_alloc(pmp, size);
	pa_mmap_atom_t *real_base = pa_mmap_addr(pmp, atom);
	if (real_base == NULL)
	    return;

	bzero(real_base, size);
	pa_istr_base_set(pip, atom, real_base);
	pip->pi_free = pa_istr_data_null_atom();
    } else {
	/* Reopen: restore the in-memory page-table pointer */
	pip->pi_base = pa_mmap_addr(pmp, pip->pi_datap->pid_base);
    }

    /* Find next free page slot (O(n) once at open; O(1) on each alloc) */
    unsigned max_page = max_atoms >> shift;
    pa_page_t pg;
    for (pg = 1; pg < max_page; pg++)
	if (pa_istr_page_get(pip, pg) == NULL)
	    break;
    pip->pi_next_page = pg;
}

pa_istr_t *
pa_istr_setup (pa_mmap_t *pmp, pa_istr_info_t *piip, const char *name,
	       pa_shift_t shift, uint16_t atom_shift, uint32_t max_atoms)
{
    char namebuf[PA_MMAP_HEADER_NAME_LEN];
    pa_istr_t *pip = psu_calloc(sizeof(*pip));

    if (pip) {
	pip->pi_infop = piip;
	pip->pi_datap = &piip->pii_data;
	
	pa_config_name(namebuf, sizeof(namebuf), name, "data");
	pa_istr_init(pmp, pip, namebuf, shift, atom_shift, max_atoms);

	/*
	 * Now we build the index, used to turn our externally visible
	 * index numbers into atoms in our underlaying data store.
	 */
	pa_config_name(namebuf, sizeof(namebuf), name, "index");
	pip->pi_index = pa_fixed_setup(pmp, &piip->pii_index, namebuf,
				       shift, sizeof(pa_atom_t), max_atoms);
	if (pip->pi_index == NULL) {
	    psu_free(pip);
	    return NULL;
	}

	if (piip->pii_flags & PIIF_INTERN) {
	    pa_fixed_t *pfp;
	    pa_config_name(namebuf, sizeof(namebuf), name, "iidx");
	    pfp = pa_fixed_setup(pmp, &piip->pii_intern_nodes, namebuf,
				 shift, sizeof(pa_pat_node_t), max_atoms);
	    if (pfp == NULL) {
		pa_fixed_close(pip->pi_index);
		psu_free(pip);
		return NULL;
	    }
	    pip->pi_intern = pa_pat_root_init(NULL, &piip->pii_intern, pmp,
					      pfp, pip,
					      pa_istr_intern_key_func,
					      PA_PAT_MAXKEY);
	    if (pip->pi_intern == NULL) {
		pa_fixed_close(pfp);
		pa_fixed_close(pip->pi_index);
		psu_free(pip);
		return NULL;
	    }
	}
    }

    return pip;
}

pa_istr_t *
pa_istr_open (pa_mmap_t *pmp, const char *name, pa_shift_t shift,
		 uint16_t atom_shift, uint32_t max_atoms)
{
    pa_istr_info_t *piip = NULL;

    if (name) {
	piip = pa_mmap_header(pmp, name, PA_TYPE_ISTR, 0, sizeof(*piip));
	if (piip == NULL) {
	    pa_warning(0, "pa_istr header not found: %s", name);
	    return NULL;
	}
    }

    return pa_istr_setup(pmp, piip, name, shift, atom_shift, max_atoms);
}

void
pa_istr_close (pa_istr_t *pip)
{
    if (pip->pi_intern) {
	pa_fixed_t *nodes = pip->pi_intern->pp_nodes;
	pa_pat_close(pip->pi_intern);
	pa_fixed_close(nodes);
    }
    pa_fixed_close(pip->pi_index);
    psu_free(pip);
}

pa_istr_t *
pa_istr_open_intern (pa_mmap_t *pmp, const char *name, pa_shift_t shift,
		     uint16_t atom_shift, uint32_t max_atoms)
{
    pa_istr_info_t *piip = NULL;

    if (name) {
	piip = pa_mmap_header(pmp, name, PA_TYPE_ISTR, 0, sizeof(*piip));
	if (piip == NULL) {
	    pa_warning(0, "pa_istr header not found: %s", name);
	    return NULL;
	}
    }

    piip->pii_flags |= PIIF_INTERN;
    return pa_istr_setup(pmp, piip, name, shift, atom_shift, max_atoms);
}

/**
 * Dump the contents of the istr table, purely for developer entertainment
 */
void
pa_istr_dump (pa_istr_t *pip, psu_boolean_t full UNUSED)
{
    pa_istr_data_info_t *pidp = pip->pi_datap;

    psu_log("begin pa_istr dump of %p", pidp);

    psu_log("shift %u, atom-shift %u, max-atom %u, "
	    "free %#x, left %d, base-atom %#x",
	    pidp->pid_shift, pidp->pid_atom_shift, pidp->pid_max_atoms,
	    pa_istr_data_atom_of(pidp->pid_free), pidp->pid_left,
	    pa_mmap_atom_of(pidp->pid_base));

    psu_log("end pa_istr dump of %p", pidp);
}

