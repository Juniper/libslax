/*
 * Copyright (c) 2026, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Close/reopen test for the parrotdb layers: create, add, close,
 * reopen, verify, add more, close, reopen, verify.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <unistd.h>
#include <string.h>
#include <sys/types.h>
#include <assert.h>

#include <parrotdb/pacommon.h>
#include <parrotdb/paconfig.h>
#include <parrotdb/pammap.h>
#include <parrotdb/pafixed.h>
#include <parrotdb/paarb.h>
#include <parrotdb/paistr.h>
#include <parrotdb/papat.h>
#include <parrotdb/pabitmap.h>
#include <libpsu/psualloc.h>
#include <libpsu/psulog.h>

#define FILENAME "pa08.mmap"
#define SHIFT 6
#define MAX_ATOMS (1 << 12)
#define PASS_ONE 100
#define PASS_TWO 100

static int failures;

static void
check (const char *layer, const char *what, int ok)
{
    printf("%s: %s: %s\n", layer, what, ok ? "ok" : "FAIL");
    if (!ok)
	failures += 1;
}

static pa_mmap_t *
reopen (pa_mmap_t *pmp)
{
    if (pmp)
	pa_mmap_close(pmp);
    pmp = pa_mmap_open(FILENAME, "pa08", 0, 0644);
    assert(pmp);
    return pmp;
}

/* ---- fixed ---- */

static void
test_fixed (void)
{
    pa_mmap_t *pmp = reopen(NULL);
    pa_fixed_t *pfp;
    pa_fixed_atom_t atoms[PASS_ONE + PASS_TWO];
    int i, bad;

    pfp = pa_fixed_open(pmp, "fixed", SHIFT, sizeof(uint32_t) * 2, MAX_ATOMS);
    assert(pfp);
    for (i = 0; i < PASS_ONE; i++) {
	atoms[i] = pa_fixed_alloc_atom(pfp);
	*(uint32_t *) pa_fixed_atom_addr(pfp, atoms[i]) = 1000 + i;
    }
    pa_fixed_close(pfp);

    pmp = reopen(pmp);
    pfp = pa_fixed_open(pmp, "fixed", SHIFT, sizeof(uint32_t) * 2, MAX_ATOMS);
    assert(pfp);
    for (bad = 0, i = 0; i < PASS_ONE; i++)
	if (*(uint32_t *) pa_fixed_atom_addr(pfp, atoms[i]) != 1000U + i)
	    bad += 1;
    check("fixed", "data after reopen", bad == 0);

    for (i = PASS_ONE; i < PASS_ONE + PASS_TWO; i++) {
	atoms[i] = pa_fixed_alloc_atom(pfp);
	*(uint32_t *) pa_fixed_atom_addr(pfp, atoms[i]) = 1000 + i;
    }
    for (bad = 0, i = 0; i < PASS_ONE + PASS_TWO; i++)
	if (*(uint32_t *) pa_fixed_atom_addr(pfp, atoms[i]) != 1000U + i)
	    bad += 1;
    check("fixed", "old and new data after more allocs", bad == 0);
    for (bad = 0, i = 1; i < PASS_ONE + PASS_TWO; i++)
	if (atoms[i].pfa_atom == atoms[0].pfa_atom)
	    bad += 1;
    check("fixed", "no duplicate atoms", bad == 0);
    pa_fixed_close(pfp);
    pa_mmap_close(pmp);
}

/* ---- arb ---- */

static void
test_arb (void)
{
    pa_mmap_t *pmp = reopen(NULL);
    pa_arb_t *prp;
    pa_arb_atom_t atoms[PASS_ONE + PASS_TWO];
    char buf[32];
    int i, bad;

    prp = pa_arb_open(pmp, "arb");
    assert(prp);
    for (i = 0; i < PASS_ONE; i++) {
	atoms[i] = pa_arb_alloc(prp, 24);
	snprintf(buf, sizeof(buf), "arb-%d", i);
	strcpy(pa_arb_atom_addr(prp, atoms[i]), buf);
    }
    pa_arb_close(prp);

    pmp = reopen(pmp);
    prp = pa_arb_open(pmp, "arb");
    assert(prp);
    for (bad = 0, i = 0; i < PASS_ONE; i++) {
	snprintf(buf, sizeof(buf), "arb-%d", i);
	if (strcmp(pa_arb_atom_addr(prp, atoms[i]), buf) != 0)
	    bad += 1;
    }
    check("arb", "data after reopen", bad == 0);

    for (i = PASS_ONE; i < PASS_ONE + PASS_TWO; i++) {
	atoms[i] = pa_arb_alloc(prp, 24);
	snprintf(buf, sizeof(buf), "arb-%d", i);
	strcpy(pa_arb_atom_addr(prp, atoms[i]), buf);
    }
    for (bad = 0, i = 0; i < PASS_ONE + PASS_TWO; i++) {
	snprintf(buf, sizeof(buf), "arb-%d", i);
	if (strcmp(pa_arb_atom_addr(prp, atoms[i]), buf) != 0)
	    bad += 1;
    }
    check("arb", "old and new data after more allocs", bad == 0);
    pa_arb_close(prp);
    pa_mmap_close(pmp);
}

/* ---- istr (plain and interned) ---- */

static void
test_istr (int intern)
{
    const char *layer = intern ? "istr-intern" : "istr";
    pa_mmap_t *pmp = reopen(NULL);
    pa_istr_t *pip;
    pa_istr_atom_t atoms[PASS_ONE + PASS_TWO];
    char buf[32];
    int i, bad;

#define ISTR_OPEN() \
    (intern ? pa_istr_open_intern(pmp, layer, SHIFT, 2, MAX_ATOMS) \
	    : pa_istr_open(pmp, layer, SHIFT, 2, MAX_ATOMS))

    pip = ISTR_OPEN();
    assert(pip);
    for (i = 0; i < PASS_ONE; i++) {
	snprintf(buf, sizeof(buf), "string-%d", i);
	atoms[i] = intern ? pa_istr_intern_nstring(pip, buf, strlen(buf))
	    : pa_istr_string(pip, buf);
    }
    pa_istr_close(pip);

    pmp = reopen(pmp);
    pip = ISTR_OPEN();
    assert(pip);
    for (bad = 0, i = 0; i < PASS_ONE; i++) {
	snprintf(buf, sizeof(buf), "string-%d", i);
	const char *cp = pa_istr_atom_string(pip, atoms[i]);
	if (cp == NULL || strcmp(cp, buf) != 0)
	    bad += 1;
    }
    check(layer, "strings after reopen", bad == 0);

    if (intern) {
	for (bad = 0, i = 0; i < PASS_ONE; i++) {
	    snprintf(buf, sizeof(buf), "string-%d", i);
	    pa_istr_atom_t again = pa_istr_intern_nstring(pip, buf,
							  strlen(buf));
	    if (again.pia_atom != atoms[i].pia_atom)
		bad += 1;
	}
	check(layer, "intern finds old strings after reopen", bad == 0);
    }

    for (i = PASS_ONE; i < PASS_ONE + PASS_TWO; i++) {
	snprintf(buf, sizeof(buf), "string-%d", i);
	atoms[i] = intern ? pa_istr_intern_nstring(pip, buf, strlen(buf))
	    : pa_istr_string(pip, buf);
    }
    for (bad = 0, i = 0; i < PASS_ONE + PASS_TWO; i++) {
	snprintf(buf, sizeof(buf), "string-%d", i);
	const char *cp = pa_istr_atom_string(pip, atoms[i]);
	if (cp == NULL || strcmp(cp, buf) != 0)
	    bad += 1;
    }
    check(layer, "old and new strings after more adds", bad == 0);
    pa_istr_close(pip);
    pa_mmap_close(pmp);
}

/* ---- pat (keyed by istr) ---- */

static const uint8_t *
pat_key_func (pa_pat_t *root, pa_pat_data_atom_t datom)
{
    pa_istr_atom_t atom = pa_istr_atom(pa_pat_data_atom_of(datom));
    return (const uint8_t *) pa_istr_atom_string(root->pp_data, atom);
}

static void
test_pat (void)
{
    pa_mmap_t *pmp = reopen(NULL);
    pa_istr_t *pip;
    pa_pat_t *ppp;
    char buf[32];
    int i, bad;

#define PAT_OPEN() do { \
	pip = pa_istr_open(pmp, "pat.istr", SHIFT, 2, MAX_ATOMS); \
	assert(pip); \
	ppp = pa_pat_open(pmp, "pat", pip, pat_key_func, PA_PAT_MAXKEY, \
			  SHIFT, MAX_ATOMS); \
	assert(ppp); \
    } while (0)

#define PAT_ADD(_i) do { \
	snprintf(buf, sizeof(buf), "key-%d", (_i)); \
	pa_istr_atom_t ia = pa_istr_string(pip, buf); \
	pa_pat_add(ppp, pa_pat_data_atom(pa_istr_atom_of(ia)), \
		   strlen(buf) + 1); \
    } while (0)

#define PAT_CHECK(_n, _what) do { \
	for (bad = 0, i = 0; i < (_n); i++) { \
	    snprintf(buf, sizeof(buf), "key-%d", i); \
	    if (pa_pat_get(ppp, strlen(buf) + 1, buf) == NULL) \
		bad += 1; \
	} \
	check("pat", _what, bad == 0); \
    } while (0)

    PAT_OPEN();
    for (i = 0; i < PASS_ONE; i++)
	PAT_ADD(i);
    PAT_CHECK(PASS_ONE, "keys before close");
    pa_pat_close(ppp);
    pa_istr_close(pip);

    pmp = reopen(pmp);
    PAT_OPEN();
    PAT_CHECK(PASS_ONE, "keys after reopen");
    for (i = PASS_ONE; i < PASS_ONE + PASS_TWO; i++)
	PAT_ADD(i);
    PAT_CHECK(PASS_ONE + PASS_TWO, "old and new keys after more adds");
    pa_pat_close(ppp);
    pa_istr_close(pip);
    pa_mmap_close(pmp);
}

/* ---- bitmap ---- */

static void
test_bitmap (void)
{
    pa_mmap_t *pmp = reopen(NULL);
    pa_bitmap_t *pbp;
    pa_bitmap_id_t id, id2;
    unsigned i, bad;

    pbp = pa_bitmap_open(pmp, "bitmap");
    assert(pbp);
    id = pa_bitmap_alloc(pbp);
    for (i = 0; i < 2000; i += 7)
	pa_bitmap_set(pbp, id, i);
    pa_bitmap_close(pbp);

    pmp = reopen(pmp);
    pbp = pa_bitmap_open(pmp, "bitmap");
    assert(pbp);
    for (bad = 0, i = 0; i < 2000; i++)
	if (pa_bitmap_test(pbp, id, i) != (i % 7 == 0))
	    bad += 1;
    check("bitmap", "bits after reopen", bad == 0);

    id2 = pa_bitmap_alloc(pbp);
    check("bitmap", "new bitmap is distinct", pa_bitmap_atom_of(id2) != pa_bitmap_atom_of(id));
    for (i = 1; i < 2000; i += 11)
	pa_bitmap_set(pbp, id2, i);
    for (bad = 0, i = 0; i < 2000; i++)
	if (pa_bitmap_test(pbp, id, i) != (i % 7 == 0)
	    || pa_bitmap_test(pbp, id2, i) != (i % 11 == 1))
	    bad += 1;
    check("bitmap", "old and new bits after more sets", bad == 0);
    pa_bitmap_close(pbp);
    pa_mmap_close(pmp);
}

int
main (int argc UNUSED, char **argv UNUSED)
{
    psu_log_enable(TRUE);

    unlink(FILENAME);
    test_fixed();
    unlink(FILENAME);
    test_arb();
    unlink(FILENAME);
    test_istr(0);
    unlink(FILENAME);
    test_istr(1);
    unlink(FILENAME);
    test_pat();
    unlink(FILENAME);
    test_bitmap();
    unlink(FILENAME);

    printf("failures: %d\n", failures);
    return failures ? 1 : 0;
}
