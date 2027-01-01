/*
 * Copyright (c) 2016, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer (phil@) June 2016
 *
 * Parsing input means three distinct areas of work: parsing input, deciding
 * what to do with that input, and then doing it.  Our "pin_source" module
 * does the parsing, giving us back a "token" of input, which we pass to the
 * "rules" code to determine what needs done.  
 */

#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdbool.h>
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
#include <libpin/pin_rules.h>
#include <libnus/nus_tree.h>
#include <libnus/nus_workspace.h>
#include <libpin/pin_parse.h>
#include <libpin/pin_filter.h>
#include <libpin/pin_alloc.h>
#include <libpin/pin_filter_int.h>
#include <libxo/xo.h>
#include <libxo/xo_filter.h>
#include <libxml/tree.h>

static const psu_byte_t *pin_apply_key_func (pa_pat_t *, pa_pat_data_atom_t);
static const psu_byte_t *pin_mode_key_func (pa_pat_t *, pa_pat_data_atom_t);

/*
 * Portable big-endian helpers.  htobe16/32/64 aren't available on every
 * platform (notably Darwin, without extra headers), and nothing else in
 * this codebase depends on endian.h, so we just byte-swap by hand.
 */
static inline uint16_t
pin_hton16 (uint16_t v)
{
    return (uint16_t) ((v << 8) | (v >> 8));
}

static inline uint32_t
pin_hton32 (uint32_t v)
{
    return ((v & 0x000000ffu) << 24) | ((v & 0x0000ff00u) << 8)
	 | ((v & 0x00ff0000u) >> 8)  | ((v & 0xff000000u) >> 24);
}

/*
 * Fold a float priority into a 16-bit descending sort key: higher priority
 * produces a smaller value, so ascending Patricia traversal visits the
 * highest-priority entries first.  Values outside [-PIN_PRI_MAX, PIN_PRI_MAX]
 * are clamped rather than allowed to overflow the fixed-point range.
 */
static uint16_t
pin_priority_inv_be (float priority)
{
    double scaled = (double) priority * PIN_PRI_SCALE;
    double limit = PIN_PRI_MAX * PIN_PRI_SCALE;

    if (scaled > limit)
	scaled = limit;
    else if (scaled < -limit)
	scaled = -limit;

    int32_t iscaled = (int32_t) scaled;
    uint16_t biased = (uint16_t) (iscaled - INT16_MIN);
    return (uint16_t) (UINT16_MAX - biased);
}

/*
 * Fold an import_prec (0 = main; imports are negative) into a 16-bit
 * descending sort key, the same way pin_priority_inv_be does for priority.
 * Biasing into the full unsigned range before inverting avoids overflow for
 * any negative import_prec, since -INT16_MIN alone would already overflow
 * an int16_t accumulator.
 */
static uint16_t
pin_import_prec_inv_be (int16_t import_prec)
{
    uint16_t biased = (uint16_t) ((int32_t) import_prec - INT16_MIN);
    return (uint16_t) (UINT16_MAX - biased);
}

static void
pin_mode_key_build (nus_mode_key_t *key, nus_name_id_t mode_id,
		    float priority, int16_t import_prec, uint32_t uniq)
{
    key->nmk_mode_be = pin_hton32(nus_name_id_atom_of(mode_id));
    key->nmk_priority_inv_be = pin_hton16(pin_priority_inv_be(priority));
    key->nmk_import_prec_inv_be = pin_hton16(pin_import_prec_inv_be(import_prec));
    key->nmk_uniq_be = pin_hton32(uniq);
}

void
pin_apply_key2_build (nus_apply_key2_t *key, nus_name_id_t mode_id,
		      nus_name_id_t name_id)
{
    key->nak_mode_be = pin_hton32(nus_name_id_atom_of(mode_id));
    key->nak_name_be = pin_hton32(nus_name_id_atom_of(name_id));
}


pin_rulebook_t *
pin_rulebook_setup (nus_workspace_t *pwp,
		   pin_parse_t *script, const char *name)
{
    char namebuf[PA_MMAP_HEADER_NAME_LEN];
    pa_mmap_t *pmp = pwp->nw_mmap;
    pin_rulebook_info_t *infop;
    pa_fixed_t *rules;
    pa_fixed_t *states;
    pa_bitmap_t *bitmaps;

    infop = pa_mmap_header(pmp, nus_mk_name(namebuf, name, "rulebook.info"),
			  PA_TYPE_OPAQUE, 0, sizeof(*infop));

    rules = pa_fixed_open(pmp, nus_mk_name(namebuf, name, "rules.set"),
			  NUS_SHIFT, sizeof(nus_rule_t), NUS_MAX_ATOMS);

    states = pa_fixed_open(pmp, nus_mk_name(namebuf, name, "rulebook.states"),
			   NUS_SHIFT, sizeof(nus_rstate_t), NUS_MAX_ATOMS);

    bitmaps = pa_bitmap_open(pmp, nus_mk_name(namebuf, name, "rulebook.bitmaps"));

    pa_fixed_t *body_instrs =
	pa_fixed_open(pmp, nus_mk_name(namebuf, name, "rulebook.body"),
		      NUS_SHIFT, sizeof(nus_body_instr_t), NUS_MAX_ATOMS);

    pa_fixed_t *apply_entries =
	pa_fixed_open(pmp, nus_mk_name(namebuf, name, "apply.entries"),
		      NUS_SHIFT, sizeof(nus_apply_entry_t), NUS_MAX_ATOMS);

    pa_fixed_t *mode_entries =
	pa_fixed_open(pmp, nus_mk_name(namebuf, name, "mode.entries"),
		      NUS_SHIFT, sizeof(pin_mode_entry_t), NUS_MAX_ATOMS);

    pa_fixed_t *ops =
	pa_fixed_open(pmp, nus_mk_name(namebuf, name, "rulebook.ops"),
		      NUS_SHIFT, sizeof(nus_op_t), NUS_MAX_ATOMS);

    if (infop == NULL || rules == NULL || states == NULL
	    || bitmaps == NULL || body_instrs == NULL || apply_entries == NULL
	    || mode_entries == NULL || ops == NULL)
	return NULL;

    pa_pat_t *apply_pat = pa_pat_open(pmp,
				      nus_mk_name(namebuf, name, "apply.index"),
				      apply_entries, pin_apply_key_func,
				      sizeof(nus_apply_key2_t),
				      NUS_SHIFT, NUS_MAX_ATOMS);
    if (apply_pat == NULL)
	return NULL;

    pa_pat_t *mode_pat = pa_pat_open(pmp,
				     nus_mk_name(namebuf, name, "mode.index"),
				     mode_entries, pin_mode_key_func,
				     sizeof(nus_mode_key_t),
				     NUS_SHIFT, NUS_MAX_ATOMS);
    if (mode_pat == NULL)
	return NULL;


    pin_rulebook_t *prbp = pin_calloc(1, sizeof(*prbp));

    if (prbp) {
	prbp->prb_workspace = pwp;
	prbp->prb_infop = infop;
	prbp->prb_rules = rules;
	prbp->prb_states = states;
	prbp->prb_bitmaps = bitmaps;
	prbp->prb_body_instrs = body_instrs;
	prbp->prb_ops = ops;
	prbp->prb_apply_entries = apply_entries;
	prbp->prb_apply_pat = apply_pat;
	prbp->prb_mode_entries = mode_entries;
	prbp->prb_mode_pat = mode_pat;
	prbp->prb_script = script;

	/*
	 * Ensure PIN_STATE_INITIAL (atom 1) exists and is zeroed on a fresh
	 * pool.  pin_parse_set_rulebook hard-codes atom 1 as the initial
	 * parser state; pre-allocating here prevents later callers from
	 * claiming atom 1 for their own state.  On reopen, prsi_initial_state is non-null so we skip.
	 */
	if (nus_rstate_id_is_null(infop->prsi_initial_state)) {
	    nus_rstate_id_t init_sid;
	    nus_rstate_t *init_statep = pin_rstate_alloc(prbp, &init_sid);
	    if (init_statep) {
		bzero(init_statep, sizeof(*init_statep));
		infop->prsi_initial_state = init_sid;
	    }
	}
    }

    return prbp;
}

static const char *pin_action_names[] = {
    "none",			/* PIA_NONE */
    "discard",			/* PIA_DISCARD */
    "save",			/* PIA_SAVE */
    "save-simple",		/* PIA_SAVE_ATSTR */
    "save-with-attributes",	/* PIA_SAVE_ATTRIB */
    "emit",			/* PIA_EMIT */
    "return",			/* PIA_RETURN */
    "literal",			/* PIA_LITERAL */
    "wrap",			/* PIA_WRAP */
    NULL
};

static nus_action_type_t
pin_rule_action_value (const char *name)
{
    nus_action_type_t type;
    for (type = 0; pin_action_names[type]; type++) {
	if (strcmp(name, pin_action_names[type]) == 0)
	    return type;
    }

    psu_log("unknown action: '%s'", name);
    return PIA_NONE;
}

static const char *
pin_rule_action_name (nus_action_type_t action)
{
    if (action < PSU_NUM_ELTS(pin_action_names))
	return pin_action_names[action];
    return "[unknown]";
}

static void
pin_rule_bitmap_add (pin_rulebook_t *prbp, nus_rule_t *prp, const char *tag)
{
    psu_log("pin_rule_bitmap_add: %p/%p/%s", prbp, prp, tag);

    /* Find the atom representing the tag */
    nus_name_id_t atom = pin_parse_namepool_atom(prbp->prb_script, tag);
    if (nus_name_id_is_null(atom))
	return;

    /* We need to allocate a bitmap for this rule, if we haven't already */
    if (pa_bitmap_is_null(prp->nr_bitmap)) {
	prp->nr_bitmap = pa_bitmap_alloc(prbp->prb_bitmaps);
	if (pa_bitmap_is_null(prp->nr_bitmap))
	    return;
    }

    /* Finally, we can set the atom's bit in the map */
    pa_bitmap_set(prbp->prb_bitmaps, prp->nr_bitmap, nus_name_id_atom_of(atom));
}

/*
 * Key function for the apply-templates patricia tree.
 * The key is nae_key2, a (mode, name) pair; see nus_apply_key2_t.
 */
static const psu_byte_t *
pin_apply_key_func (pa_pat_t *pp, pa_pat_data_atom_t datom)
{
    nus_apply_entry_t *ep = pa_fixed_atom_addr(
	(pa_fixed_t *) pp->pp_data,
	pa_fixed_atom(pa_pat_data_atom_of(datom)));
    return ep ? (const psu_byte_t *) &ep->nae_key2 : NULL;
}

/*
 * Key function for the mode-partition patricia tree.
 * The key is pme_key; see nus_mode_key_t.
 */
static const psu_byte_t *
pin_mode_key_func (pa_pat_t *pp, pa_pat_data_atom_t datom)
{
    pin_mode_entry_t *ep = pa_fixed_atom_addr(
	(pa_fixed_t *) pp->pp_data,
	pa_fixed_atom(pa_pat_data_atom_of(datom)));
    return ep ? (const psu_byte_t *) &ep->pme_key : NULL;
}

int
pin_rulebook_apply_add (pin_rulebook_t *prbp,
			nus_name_id_t name_id, nus_name_id_t mode_id,
			nus_rule_id_t rid,
			float priority, int16_t import_prec)
{
    if (prbp->prb_apply_pat == NULL || prbp->prb_apply_entries == NULL)
	return -1;
    if (nus_name_id_is_null(name_id) || nus_rule_id_is_null(rid))
	return -1;

    /*
     * Scan for an existing (name, mode) entry.  If one is found, resolve the
     * conflict by priority and import precedence rather than "last wins".
     * We update the existing entry in-place so the list and Patricia tree
     * both automatically reflect the winner without relinking.
     *
     * Resolution order (XSLT section 5.5):
     *   1. Higher import_prec wins.
     *   2. Same import_prec: higher priority wins.
     *   3. Tie: emit a warning; treat new entry as winner.
     */
    for (nus_apply_id_t cur = prbp->prb_apply_list;
	 !nus_apply_id_is_null(cur); ) {
	nus_apply_entry_t *ep = pin_apply_addr(prbp, cur);
	cur = ep->nae_next;
	if (!nus_name_id_equal(ep->nae_name, name_id))
	    continue;
	if (!nus_name_id_equal(ep->nae_mode, mode_id))
	    continue;

	/* Found a conflict */
	bool new_wins;
	if (import_prec != ep->nae_import_prec)
	    new_wins = (import_prec > ep->nae_import_prec);
	else if (priority != ep->nae_priority)
	    new_wins = (priority > ep->nae_priority);
	else {
	    psu_log("template conflict for '%s': same priority %.2f and "
		    "import precedence %d; later definition wins",
		    nus_namepool_string(prbp->prb_workspace, name_id),
		    (double) priority, (int) import_prec);
	    new_wins = true;
	}

	/* The loser is still reachable by xsl:apply-imports */
	if (!new_wins)
	    return pin_rulebook_shadow_add(prbp, mode_id, name_id, rid,
					   priority, import_prec);

	if (pin_rulebook_shadow_add(prbp, mode_id, name_id, ep->nae_rule,
				    ep->nae_priority,
				    ep->nae_import_prec) < 0)
	    return -1;

	ep->nae_rule = rid;
	ep->nae_priority = priority;
	ep->nae_import_prec = import_prec;
	return 0;
    }

    /* No existing entry: allocate and prepend */
    nus_apply_id_t aid;
    nus_apply_entry_t *ep = pin_apply_alloc(prbp, &aid);
    if (ep == NULL)
	return -1;

    ep->nae_name = name_id;
    ep->nae_mode = mode_id;
    pin_apply_key2_build(&ep->nae_key2, mode_id, name_id);
    ep->nae_rule = rid;
    ep->nae_priority = priority;
    ep->nae_import_prec = import_prec;
    ep->nae_next = prbp->prb_apply_list;
    prbp->prb_apply_list = aid;

    /*
     * Register every entry in the Patricia tree, keyed by (mode, name), so
     * the lookup works for named modes too, not just the default mode.
     */
    {
	pa_pat_data_atom_t datom = pa_pat_data_atom(
	    pa_fixed_atom_of(nus_apply_id_atom_of(aid)));

	if (!pa_pat_add(prbp->prb_apply_pat, datom, sizeof(nus_apply_key2_t))) {
	    pa_pat_node_t *existing = pa_pat_get(prbp->prb_apply_pat,
						 sizeof(nus_apply_key2_t),
						 &ep->nae_key2);
	    if (existing)
		existing->ppn_data = datom;
	}
    }

    return 0;
}

/*
 * Look up the rule registered for (mode_id, name_id) in the apply-templates
 * Patricia tree.  Used by PIN_OP_APPLY (pin_exec.c).
 */
nus_apply_entry_t *
pin_rulebook_apply_find_entry (pin_rulebook_t *prbp, nus_name_id_t mode_id,
			       nus_name_id_t name_id)
{
    if (prbp == NULL || prbp->prb_apply_pat == NULL)
	return NULL;

    nus_apply_key2_t apply_key;
    pin_apply_key2_build(&apply_key, mode_id, name_id);

    pa_pat_node_t *pat_node = pa_pat_get(prbp->prb_apply_pat,
					 sizeof(apply_key), &apply_key);
    if (pat_node == NULL)
	return NULL;

    pa_pat_data_atom_t datom = pa_pat_node_data(prbp->prb_apply_pat, pat_node);
    if (pa_pat_data_is_null(datom))
	return NULL;

    return pin_apply_addr(prbp, nus_apply_id(pa_pat_data_atom_of(datom)));
}

int
pin_rulebook_shadow_add (pin_rulebook_t *prbp, nus_name_id_t mode_id,
			 nus_name_id_t name_id, nus_rule_id_t rid,
			 float priority, int16_t import_prec)
{
    if (prbp->prb_shadow_count >= prbp->prb_shadow_max) {
        uint32_t max = prbp->prb_shadow_max
            ? prbp->prb_shadow_max * 2 : 8;
        pin_shadow_rule_t *shadows = xo_realloc(prbp->prb_shadows,
                                             max * sizeof(*shadows));
        if (shadows == NULL)
            return -1;
        prbp->prb_shadows = shadows;
        prbp->prb_shadow_max = max;
    }

    pin_shadow_rule_t *psrp = &prbp->prb_shadows[prbp->prb_shadow_count];
    prbp->prb_shadow_count += 1;

    psrp->psr_mode = mode_id;
    psrp->psr_name = name_id;
    psrp->psr_rule = rid;
    psrp->psr_priority = priority;
    psrp->psr_import_prec = import_prec;
    return 0;
}

int
pin_rulebook_sib_add (pin_rulebook_t *prbp, nus_name_id_t name_id)
{
    if (pin_rulebook_sib_find(prbp, name_id))
        return 0;

    if (prbp->prb_sib_name_count >= prbp->prb_sib_name_max) {
        uint32_t max = prbp->prb_sib_name_max
            ? prbp->prb_sib_name_max * 2 : 8;
        nus_name_id_t *names = xo_realloc(prbp->prb_sib_names,
                                       max * sizeof(*names));
        if (names == NULL)
            return -1;
        prbp->prb_sib_names = names;
        prbp->prb_sib_name_max = max;
    }

    prbp->prb_sib_names[prbp->prb_sib_name_count] = name_id;
    prbp->prb_sib_name_count += 1;
    return 0;
}

nus_boolean_t
pin_rulebook_sib_find (pin_rulebook_t *prbp, nus_name_id_t name_id)
{
    for (uint32_t i = 0; i < prbp->prb_sib_name_count; i++)
        if (nus_name_id_equal(prbp->prb_sib_names[i], name_id))
            return TRUE;

    return FALSE;
}

nus_boolean_t
pin_rulebook_mode_misc_find (pin_rulebook_t *prbp, nus_name_id_t mode_id)
{
    for (uint32_t i = 0; i < prbp->prb_mode_misc_count; i++)
        if (nus_name_id_equal(prbp->prb_mode_misc[i], mode_id))
            return TRUE;

    return FALSE;
}

nus_boolean_t
pin_rulebook_mode_text_find (pin_rulebook_t *prbp, nus_name_id_t mode_id)
{
    for (uint32_t i = 0; i < prbp->prb_mode_text_count; i++)
        if (nus_name_id_equal(prbp->prb_mode_text[i], mode_id))
            return TRUE;

    return FALSE;
}

nus_rule_t *
pin_rulebook_apply_find (pin_rulebook_t *prbp, nus_name_id_t mode_id,
			 nus_name_id_t name_id)
{
    nus_apply_entry_t *ep = pin_rulebook_apply_find_entry(prbp, mode_id,
							  name_id);
    if (ep == NULL)
	return NULL;

    return pin_rulebook_rule(prbp, ep->nae_rule);
}

int
pin_rulebook_match_pat_add (pin_rulebook_t *prbp, nus_name_id_t mode_id,
			    nus_rule_id_t rid, float priority,
			    int16_t import_prec, uint32_t prog)
{
    if (prbp->prb_match_pat_count >= prbp->prb_match_pat_size) {
	uint32_t size = prbp->prb_match_pat_size
	    ? prbp->prb_match_pat_size * 2 : 16;
	pin_match_pat_t *pats = xo_realloc(prbp->prb_match_pats,
					size * sizeof(*pats));
	if (pats == NULL)
	    return -1;
	prbp->prb_match_pats = pats;
	prbp->prb_match_pat_size = size;
    }

    pin_match_pat_t *pmp = &prbp->prb_match_pats[prbp->prb_match_pat_count];
    prbp->prb_match_pat_count += 1;

    pmp->pmp_mode = mode_id;
    pmp->pmp_rule = rid;
    pmp->pmp_priority = priority;
    pmp->pmp_import_prec = import_prec;
    pmp->pmp_prog = prog;
    return 0;
}

int
pin_rulebook_mode_register (pin_rulebook_t *prbp, nus_name_id_t mode_id,
			    pin_xexpr_t *xexp, ssize_t alt,
			    nus_rule_id_t rid, float priority,
			    int16_t import_prec)
{
    if (prbp->prb_mode_pat == NULL || prbp->prb_mode_entries == NULL)
	return -1;
    if (xexp == NULL || alt <= 0 || nus_rule_id_is_null(rid))
	return -1;

    pa_fixed_atom_t atom = pa_fixed_alloc_atom(prbp->prb_mode_entries);
    if (pa_fixed_is_null(atom))
	return -1;

    pin_mode_entry_t *ep = pa_fixed_atom_addr(prbp->prb_mode_entries, atom);
    if (ep == NULL)
	return -1;

    ep->pme_mode = mode_id;
    ep->pme_xexpr = xexp;
    ep->pme_alt = alt;
    ep->pme_rule = rid;
    ep->pme_priority = priority;
    ep->pme_import_prec = import_prec;
    pin_mode_key_build(&ep->pme_key, mode_id, priority, import_prec,
		       prbp->prb_mode_uniq++);

    pa_pat_data_atom_t datom = pa_pat_data_atom(pa_fixed_atom_of(atom));
    if (!pa_pat_add(prbp->prb_mode_pat, datom, sizeof(nus_mode_key_t))) {
	/* prb_mode_uniq makes every key unique; a collision is real corruption */
	psu_log("pin_rulebook_mode_register: patricia insert failed for '%s'",
		xexp->px_text);
	return -1;
    }

    return 0;
}

pin_mode_entry_t *
pin_rulebook_mode_next (pin_rulebook_t *prbp, pin_mode_entry_t *prev)
{
    if (prbp->prb_mode_pat == NULL)
	return NULL;

    pa_pat_node_t *node;
    if (prev == NULL) {
	node = pa_pat_find_next(prbp->prb_mode_pat, NULL);
    } else {
	pa_pat_node_t *cur = pa_pat_get(prbp->prb_mode_pat,
					sizeof(nus_mode_key_t), &prev->pme_key);
	if (cur == NULL)
	    return NULL;
	node = pa_pat_find_next(prbp->prb_mode_pat, cur);
    }

    if (node == NULL)
	return NULL;

    pa_pat_data_atom_t datom = pa_pat_node_data(prbp->prb_mode_pat, node);
    if (pa_pat_data_is_null(datom))
	return NULL;

    return pa_fixed_atom_addr(prbp->prb_mode_entries,
			      pa_fixed_atom(pa_pat_data_atom_of(datom)));
}

xo_filter_t *
pin_rulebook_get_mode_filter (pin_rulebook_t *prbp, nus_name_id_t mode_id)
{
    for (uint32_t i = 0; i < prbp->prb_mode_filters_len; i++)
	if (nus_name_id_equal(prbp->prb_mode_filters[i].pmf_mode, mode_id))
	    return prbp->prb_mode_filters[i].pmf_xfp;
    return NULL;
}

int
pin_rulebook_set_mode_filter (pin_rulebook_t *prbp, nus_name_id_t mode_id,
			      xo_filter_t *xfp)
{
    if (prbp->prb_mode_filters_len >= prbp->prb_mode_filters_cap) {
	uint32_t newcap = prbp->prb_mode_filters_cap
	    ? prbp->prb_mode_filters_cap * 2 : 8;
	pin_mode_filter_t *np = xo_realloc(prbp->prb_mode_filters,
					newcap * sizeof(*np));
	if (np == NULL)
	    return -1;
	prbp->prb_mode_filters = np;
	prbp->prb_mode_filters_cap = newcap;
    }

    prbp->prb_mode_filters[prbp->prb_mode_filters_len].pmf_mode = mode_id;
    prbp->prb_mode_filters[prbp->prb_mode_filters_len].pmf_xfp = xfp;
    prbp->prb_mode_filters_len += 1;
    return 0;
}

pin_rulebook_t *
pin_rulebook_open (const char *name UNUSED)
{
    return NULL;
}

void
pin_rulebook_close (pin_rulebook_t *rules)
{
    if (rules == NULL)
	return;
    if (rules->prb_if_filters) {
	for (uint32_t i = 0; i < rules->prb_if_filter_count; i++)
	    xo_filter_destroy_standalone(rules->prb_if_filters[i]);
	xo_free(rules->prb_if_filters);
	rules->prb_if_filters = NULL;
	rules->prb_if_filter_count = 0;
	rules->prb_if_filter_size = 0;
    }
    if (rules->prb_mode_filters) {
	for (uint32_t i = 0; i < rules->prb_mode_filters_len; i++)
	    xo_filter_destroy_standalone(rules->prb_mode_filters[i].pmf_xfp);
	xo_free(rules->prb_mode_filters);
	rules->prb_mode_filters = NULL;
	rules->prb_mode_filters_len = 0;
	rules->prb_mode_filters_cap = 0;
    }
    if (rules->prb_eval_ns) {
	for (uint32_t i = 0; i < rules->prb_eval_prog_count; i++) {
	    xo_free(rules->prb_eval_ns[i].pen_bindings);
	    xo_free(rules->prb_eval_ns[i].pen_rtf_vars);
	    xo_free(rules->prb_eval_ns[i].pen_rtf_pos);
	}
	xo_free(rules->prb_eval_ns);
	rules->prb_eval_ns = NULL;
    }
    if (rules->prb_eval_progs) {
	for (uint32_t i = 0; i < rules->prb_eval_prog_count; i++)
	    xo_eval_prog_destroy(rules->prb_eval_progs[i]);
	xo_free(rules->prb_eval_progs);
	rules->prb_eval_progs = NULL;
	rules->prb_eval_prog_count = 0;
	rules->prb_eval_prog_size = 0;
    }
    pin_rulebook_xexpr_free(rules);
    for (uint32_t i = 0; i < rules->prb_style_docs_count; i++) {
	xmlFreeDoc(rules->prb_style_docs[i].psd_doc);
	xo_free(rules->prb_style_docs[i].psd_url);
    }
    xo_free(rules->prb_style_docs);
    rules->prb_style_docs = NULL;
    rules->prb_style_docs_count = 0;
    rules->prb_style_docs_max = 0;
    xo_free(rules->prb_style_url);
    rules->prb_style_url = NULL;
    for (uint32_t i = 0; i < rules->prb_ns_alias_count; i++) {
	xo_free(rules->prb_ns_aliases[i].pna_from);
	xo_free(rules->prb_ns_aliases[i].pna_to);
    }
    xo_free(rules->prb_ns_aliases);
    rules->prb_ns_aliases = NULL;
    rules->prb_ns_alias_count = 0;
    if (rules->prb_eval_xfp) {
	xo_filter_destroy_standalone(rules->prb_eval_xfp);
	rules->prb_eval_xfp = NULL;
    }
    if (rules->prb_dyn_exprs) {
	for (int i = 0; i < PIN_XEXPR_HASH; i++) {
	    pin_dyn_expr_t *pdep = rules->prb_dyn_exprs[i];
	    while (pdep) {
		pin_dyn_expr_t *next = pdep->pde_next;
		xo_free(pdep->pde_text);
		xo_free(pdep);
		pdep = next;
	    }
	}
	xo_free(rules->prb_dyn_exprs);
	rules->prb_dyn_exprs = NULL;
    }
    for (int i = 0; i < PIN_DYN_DEPTH_MAX; i++) {
	if (rules->prb_dyn_xfps[i]) {
	    xo_filter_destroy_standalone(rules->prb_dyn_xfps[i]);
	    rules->prb_dyn_xfps[i] = NULL;
	}
    }
    if (rules->prb_match_pats) {
	xo_free(rules->prb_match_pats);
	rules->prb_match_pats = NULL;
	rules->prb_match_pat_count = 0;
	rules->prb_match_pat_size = 0;
    }
    xo_free(rules->prb_shadows);
    rules->prb_shadows = NULL;
    rules->prb_shadow_count = 0;
    rules->prb_shadow_max = 0;
    xo_free(rules->prb_sib_names);
    rules->prb_sib_names = NULL;
    rules->prb_sib_name_count = 0;
    rules->prb_sib_name_max = 0;
    xo_free(rules->prb_mode_misc);
    rules->prb_mode_misc = NULL;
    rules->prb_mode_misc_count = 0;
    rules->prb_mode_misc_max = 0;
    xo_free(rules->prb_mode_text);
    rules->prb_mode_text = NULL;
    rules->prb_mode_text_count = 0;
    rules->prb_mode_text_max = 0;
    xo_free(rules->prb_keeps);
    rules->prb_keeps = NULL;
    rules->prb_keep_count = 0;
    rules->prb_keep_size = 0;
    xo_free(rules->prb_late_groups);
    rules->prb_late_groups = NULL;
    rules->prb_late_group_count = 0;
    xo_free(rules->prb_late_in);
    rules->prb_late_in = NULL;
    xo_free(rules->prb_late_spine);
    rules->prb_late_spine = NULL;
    rules->prb_late_mask_count = 0;

    if (rules->prb_named) {
	xo_free(rules->prb_named);
	rules->prb_named = NULL;
	rules->prb_named_count = 0;
	rules->prb_named_size = 0;
    }
    if (rules->prb_funcs) {
	for (uint32_t i = 0; i < rules->prb_func_count; i++)
	    xo_free(rules->prb_funcs[i].pf_params);
	xo_free(rules->prb_funcs);
	rules->prb_funcs = NULL;
	rules->prb_func_count = 0;
	rules->prb_func_size = 0;
    }
    for (uint32_t i = 0; i < rules->prb_key_count; i++)
	xo_free(rules->prb_keys[i].pk_defs);
    xo_free(rules->prb_keys);
    rules->prb_keys = NULL;
    rules->prb_key_count = 0;
    rules->prb_key_max = 0;
    if (rules->prb_pending_calls) {
	xo_free(rules->prb_pending_calls);
	rules->prb_pending_calls = NULL;
	rules->prb_pending_call_count = 0;
	rules->prb_pending_call_size = 0;
    }
    if (rules->prb_globals) {
	xo_free(rules->prb_globals);
	rules->prb_globals = NULL;
	rules->prb_global_count = 0;
	rules->prb_global_size = 0;
    }
    if (rules->prb_strip_names) {
	xo_free(rules->prb_strip_names);
	rules->prb_strip_names = NULL;
	rules->prb_strip_name_count = 0;
	rules->prb_strip_name_size = 0;
    }
    if (rules->prb_shallow_names) {
	xo_free(rules->prb_shallow_names);
	rules->prb_shallow_names = NULL;
	rules->prb_shallow_name_count = 0;
	rules->prb_shallow_name_size = 0;
    }

    /*
     * The tables live in the mmap; these calls free only the
     * handles.  The patricia roots refer to the entry tables, so
     * close them first.
     */
    pa_pat_close(rules->prb_apply_pat);
    pa_pat_close(rules->prb_mode_pat);
    pa_fixed_close(rules->prb_apply_entries);
    pa_fixed_close(rules->prb_mode_entries);
    pa_fixed_close(rules->prb_rules);
    pa_fixed_close(rules->prb_states);
    pa_fixed_close(rules->prb_body_instrs);
    pa_fixed_close(rules->prb_ops);
    if (rules->prb_bitmaps)
	pa_bitmap_close(rules->prb_bitmaps);

    xo_free(rules);
}

int
pin_rulebook_strip_name_add (pin_rulebook_t *prbp,
                              nus_name_id_t name_id, int shallow)
{
    nus_name_id_t **listp;
    uint32_t *countp, *sizep;

    if (shallow) {
	listp  = &prbp->prb_shallow_names;
	countp = &prbp->prb_shallow_name_count;
	sizep  = &prbp->prb_shallow_name_size;
    } else {
	listp  = &prbp->prb_strip_names;
	countp = &prbp->prb_strip_name_count;
	sizep  = &prbp->prb_strip_name_size;
    }

    for (uint32_t i = 0; i < *countp; i++)
	if (nus_name_id_equal((*listp)[i], name_id))
	    return 0;

    if (*countp >= *sizep) {
	uint32_t newsize = *sizep ? *sizep * 2 : 8;
	nus_name_id_t *np = xo_realloc(*listp, newsize * sizeof(*np));
	if (np == NULL)
	    return -1;
	*listp = np;
	*sizep = newsize;
    }
    (*listp)[*countp] = name_id;
    *countp += 1;
    return 0;
}

uint8_t
pin_rulebook_strip_mode (pin_rulebook_t *prbp, nus_name_id_t name_id)
{
    for (uint32_t i = 0; i < prbp->prb_strip_name_count; i++)
	if (nus_name_id_equal(prbp->prb_strip_names[i], name_id))
	    return PIN_STRIP_DEEP;
    for (uint32_t i = 0; i < prbp->prb_shallow_name_count; i++)
	if (nus_name_id_equal(prbp->prb_shallow_names[i], name_id))
	    return PIN_STRIP_SHALLOW;
    if (prbp->prb_strip_all)
	return PIN_STRIP_DEEP;
    if (prbp->prb_shallow_all)
	return PIN_STRIP_SHALLOW;
    return PIN_STRIP_NONE;
}

int
pin_rulebook_named_add (pin_rulebook_t *prbp, nus_name_id_t name_id,
                        nus_op_id_t ops_id, int16_t prec)
{
    for (uint32_t i = 0; i < prbp->prb_named_count; i++) {
        pin_named_template_t *pntp = &prbp->prb_named[i];
        if (!nus_name_id_equal(pntp->pnt_name, name_id))
            continue;

        if (prec >= pntp->pnt_prec) {
            pntp->pnt_ops = ops_id;
            pntp->pnt_prec = prec;
        }
        return 0;
    }

    if (prbp->prb_named_count >= prbp->prb_named_size) {
	uint32_t newsize = prbp->prb_named_size ? prbp->prb_named_size * 2 : 8;
	pin_named_template_t *np = xo_realloc(prbp->prb_named,
	                                   newsize * sizeof(*np));
	if (np == NULL)
	    return -1;
	prbp->prb_named = np;
	prbp->prb_named_size = newsize;
    }
    prbp->prb_named[prbp->prb_named_count].pnt_name = name_id;
    prbp->prb_named[prbp->prb_named_count].pnt_ops  = ops_id;
    prbp->prb_named[prbp->prb_named_count].pnt_prec = prec;
    prbp->prb_named_count += 1;
    return 0;
}

nus_op_id_t
pin_rulebook_named_find (pin_rulebook_t *prbp, nus_name_id_t name_id)
{
    for (uint32_t i = 0; i < prbp->prb_named_count; i++) {
	if (nus_name_id_equal(prbp->prb_named[i].pnt_name, name_id))
	    return prbp->prb_named[i].pnt_ops;
    }
    return nus_op_id_null_atom();
}

int
pin_rulebook_named_exists (pin_rulebook_t *prbp, nus_name_id_t name_id)
{
    for (uint32_t i = 0; i < prbp->prb_named_count; i++) {
	if (nus_name_id_equal(prbp->prb_named[i].pnt_name, name_id))
	    return 1;
    }
    return 0;
}

pin_function_t *
pin_rulebook_function_find (pin_rulebook_t *prbp, nus_name_id_t uri,
			    nus_name_id_t local)
{
    for (uint32_t i = 0; i < prbp->prb_func_count; i++) {
	pin_function_t *pfp = &prbp->prb_funcs[i];
	if (nus_name_id_equal(pfp->pf_uri, uri)
		&& nus_name_id_equal(pfp->pf_local, local))
	    return pfp;
    }

    return NULL;
}

pin_function_t *
pin_rulebook_function_add (pin_rulebook_t *prbp, nus_name_id_t uri,
			   nus_name_id_t local)
{
    pin_function_t *pfp = pin_rulebook_function_find(prbp, uri, local);
    if (pfp != NULL)
	return pfp;

    if (prbp->prb_func_count >= prbp->prb_func_size) {
	uint32_t newsize = prbp->prb_func_size ? prbp->prb_func_size * 2 : 8;
	pfp = xo_realloc(prbp->prb_funcs, newsize * sizeof(*pfp));
	if (pfp == NULL)
	    return NULL;
	prbp->prb_funcs = pfp;
	prbp->prb_func_size = newsize;
    }

    pfp = &prbp->prb_funcs[prbp->prb_func_count];
    bzero(pfp, sizeof(*pfp));
    pfp->pf_uri = uri;
    pfp->pf_local = local;
    pfp->pf_ops = nus_op_id_null_atom();
    prbp->prb_func_count += 1;
    return pfp;
}

uint32_t
pin_rulebook_key_find (pin_rulebook_t *prbp, nus_name_id_t uri,
		       nus_name_id_t local)
{
    for (uint32_t i = 0; i < prbp->prb_key_count; i++) {
	pin_key_t *pkp = &prbp->prb_keys[i];
	if (nus_name_id_equal(pkp->pk_uri, uri)
		&& nus_name_id_equal(pkp->pk_local, local))
	    return i;
    }

    return UINT32_MAX;
}

uint32_t
pin_rulebook_key_add (pin_rulebook_t *prbp, nus_name_id_t uri,
		      nus_name_id_t local)
{
    uint32_t idx = pin_rulebook_key_find(prbp, uri, local);
    if (idx != UINT32_MAX)
	return idx;

    if (prbp->prb_key_count >= prbp->prb_key_max) {
	uint32_t newmax = prbp->prb_key_max ? prbp->prb_key_max * 2 : 4;
	pin_key_t *newp = xo_realloc(prbp->prb_keys, newmax * sizeof(*newp));
	if (newp == NULL)
	    return UINT32_MAX;
	prbp->prb_keys = newp;
	prbp->prb_key_max = newmax;
    }

    idx = prbp->prb_key_count;
    bzero(&prbp->prb_keys[idx], sizeof(prbp->prb_keys[idx]));
    prbp->prb_keys[idx].pk_uri = uri;
    prbp->prb_keys[idx].pk_local = local;
    prbp->prb_key_count += 1;
    return idx;
}

int
pin_rulebook_key_def_add (pin_rulebook_t *prbp, uint32_t key,
			  uint32_t match, uint32_t use)
{
    pin_key_t *pkp = &prbp->prb_keys[key];
    if (pkp->pk_def_count >= pkp->pk_def_max) {
	uint32_t newmax = pkp->pk_def_max ? pkp->pk_def_max * 2 : 4;
	pin_key_def_t *newp = xo_realloc(pkp->pk_defs, newmax * sizeof(*newp));
	if (newp == NULL)
	    return -1;
	pkp->pk_defs = newp;
	pkp->pk_def_max = newmax;
    }

    pkp->pk_defs[pkp->pk_def_count].pkd_match = match;
    pkp->pk_defs[pkp->pk_def_count].pkd_use = use;
    pkp->pk_def_count += 1;
    return 0;
}

int
pin_rulebook_pending_call_add (pin_rulebook_t *prbp, nus_name_id_t name_id,
			       const nus_srcloc_t *locp)
{
    if (prbp->prb_pending_call_count >= prbp->prb_pending_call_size) {
	uint32_t newsize = prbp->prb_pending_call_size
	    ? prbp->prb_pending_call_size * 2 : 8;
	pin_pending_call_t *np = xo_realloc(prbp->prb_pending_calls,
	                                 newsize * sizeof(*np));
	if (np == NULL)
	    return -1;
	prbp->prb_pending_calls = np;
	prbp->prb_pending_call_size = newsize;
    }
    pin_pending_call_t *pcp
	= &prbp->prb_pending_calls[prbp->prb_pending_call_count];
    pcp->pc_name = name_id;
    pcp->pc_src = *locp;
    prbp->prb_pending_call_count += 1;
    return 0;
}

int
pin_rulebook_style_doc_add (pin_rulebook_t *prbp, struct _xmlDoc *docp)
{
    if (docp->URL == NULL)
        return -1;

    /* Keep the form document("") resolves to, so lookups match */
    char *url = pin_xml_resolve_uri("", (const char *) docp->URL);
    if (url == NULL)
        return -1;

    if (pin_rulebook_style_doc_find(prbp, url) != NULL) {
        xo_free(url);
        return -1;
    }

    if (prbp->prb_style_docs_count >= prbp->prb_style_docs_max) {
        uint32_t newmax = prbp->prb_style_docs_max
            ? prbp->prb_style_docs_max * 2 : 4;
        pin_style_doc_t *newp = xo_realloc(prbp->prb_style_docs,
                                           newmax * sizeof(*newp));
        if (newp == NULL) {
            xo_free(url);
            return -1;
        }

        prbp->prb_style_docs = newp;
        prbp->prb_style_docs_max = newmax;
    }

    pin_style_doc_t *psdp = &prbp->prb_style_docs[prbp->prb_style_docs_count];
    psdp->psd_url = url;
    psdp->psd_doc = docp;
    prbp->prb_style_docs_count += 1;
    return 0;
}

struct _xmlDoc *
pin_rulebook_style_doc_find (pin_rulebook_t *prbp, const char *url)
{
    for (uint32_t i = 0; i < prbp->prb_style_docs_count; i++) {
        if (strcmp(prbp->prb_style_docs[i].psd_url, url) == 0)
            return prbp->prb_style_docs[i].psd_doc;
    }

    return NULL;
}

int
pin_rulebook_global_add (pin_rulebook_t *prbp, nus_name_id_t name_id,
                         nus_name_id_t value_id, nus_boolean_t override)
{
    pin_global_var_t *gvp = NULL;

    for (uint32_t i = 0; i < prbp->prb_global_count; i++) {
	if (nus_name_id_equal(prbp->prb_globals[i].pgv_name, name_id)) {
	    gvp = &prbp->prb_globals[i];
	    break;
	}
    }

    if (gvp == NULL) {
	if (prbp->prb_global_count >= prbp->prb_global_size) {
	    uint32_t newsize = prbp->prb_global_size
		? prbp->prb_global_size * 2 : 8;
	    pin_global_var_t *np = xo_realloc(prbp->prb_globals,
					   newsize * sizeof(*np));
	    if (np == NULL)
		return -1;
	    prbp->prb_globals = np;
	    prbp->prb_global_size = newsize;
	}
	gvp = &prbp->prb_globals[prbp->prb_global_count];
	gvp->pgv_name = name_id;
	prbp->prb_global_count += 1;
    }

    gvp->pgv_value = value_id;
    gvp->pgv_override = override;
    return 0;
}

nus_name_id_t
pin_rulebook_global_override_find (pin_rulebook_t *prbp,
                                   nus_name_id_t name_id)
{
    if (prbp == NULL)
	return nus_name_id_null_atom();
    for (uint32_t i = 0; i < prbp->prb_global_count; i++) {
	pin_global_var_t *gvp = &prbp->prb_globals[i];
	if (nus_name_id_equal(gvp->pgv_name, name_id))
	    return gvp->pgv_override ? gvp->pgv_value : nus_name_id_null_atom();
    }
    return nus_name_id_null_atom();
}

nus_name_id_t
pin_rulebook_global_find (pin_rulebook_t *prbp, nus_name_id_t name_id)
{
    if (prbp == NULL)
	return nus_name_id_null_atom();
    for (uint32_t i = 0; i < prbp->prb_global_count; i++) {
	if (nus_name_id_equal(prbp->prb_globals[i].pgv_name, name_id))
	    return prbp->prb_globals[i].pgv_value;
    }
    return nus_name_id_null_atom();
}

int
pin_rulebook_global_defined (pin_rulebook_t *prbp, nus_name_id_t name_id)
{
    if (prbp == NULL)
	return 0;
    for (uint32_t i = 0; i < prbp->prb_global_count; i++) {
	if (nus_name_id_equal(prbp->prb_globals[i].pgv_name, name_id))
	    return 1;
    }
    return 0;
}

uint32_t
pin_rulebook_if_filter_add (pin_rulebook_t *prbp, xo_filter_t *xfp)
{
    if (prbp->prb_if_filter_count >= prbp->prb_if_filter_size) {
	uint32_t newsize = prbp->prb_if_filter_size
			  ? prbp->prb_if_filter_size * 2 : 8;
	xo_filter_t **newp = xo_realloc(prbp->prb_if_filters,
				     newsize * sizeof(*newp));
	if (newp == NULL)
	    return UINT32_MAX;
	prbp->prb_if_filters = newp;
	prbp->prb_if_filter_size = newsize;
    }
    uint32_t idx = prbp->prb_if_filter_count++;
    prbp->prb_if_filters[idx] = xfp;
    return idx;
}

/* Free one record's own strings */
static void
pin_xexpr_free (pin_xexpr_t *pxp)
{
    for (int i = 0; i < pxp->px_step_count; i++)
        xo_free(pxp->px_steps[i]);
    for (int i = 0; i < pxp->px_path_var_count; i++)
        xo_free(pxp->px_path_vars[i]);
    for (int i = 0; i < pxp->px_union_var_count; i++)
        xo_free(pxp->px_union_vars[i]);
    for (int i = 0; i < pxp->px_var_count; i++)
        xo_free(pxp->px_vars[i]);
    for (int i = 0; i < pxp->px_func_count; i++)
        xo_free(pxp->px_funcs[i]);

    xo_free(pxp->px_steps);
    xo_free(pxp->px_path_vars);
    xo_free(pxp->px_union_vars);
    xo_free(pxp->px_union_pos);
    xo_free(pxp->px_vars);
    xo_free(pxp->px_funcs);
    xo_free(pxp->px_name);
    xo_free(pxp->px_func);
    xo_free(pxp->px_text);
    xo_free(pxp);
}

void
pin_rulebook_xexpr_free (pin_rulebook_t *prbp)
{
    if (prbp->prb_xexprs == NULL)
        return;

    for (int i = 0; i < PIN_XEXPR_HASH; i++) {
        pin_xexpr_t *pxp = prbp->prb_xexprs[i];

        while (pxp) {
            pin_xexpr_t *next = pxp->px_next;
            pin_xexpr_free(pxp);
            pxp = next;
        }
    }

    xo_free(prbp->prb_xexprs);
    prbp->prb_xexprs = NULL;
}

xo_filter_t *
pin_rulebook_get_eval_filter (pin_rulebook_t *prbp)
{
    if (prbp->prb_eval_xfp == NULL) {
	prbp->prb_eval_xfp = pin_filter_create_eval(NULL,
						     prbp->prb_workspace);
	if (prbp->prb_eval_xfp)
	    pin_filter_set_rulebook(prbp->prb_eval_xfp, prbp);
    }
    return prbp->prb_eval_xfp;
}

void
pin_rulebook_set_module_loader (pin_rulebook_t *prbp,
				pin_module_loader_func_t func, void *opaque)
{
    prbp->prb_module_loader = func;
    prbp->prb_module_loader_opaque = opaque;
}

void
pin_rulebook_set_rtfs (pin_rulebook_t *prbp, bool rtfs)
{
    prbp->prb_rtfs = rtfs;
}

bool
pin_rulebook_get_rtfs (pin_rulebook_t *prbp)
{
    return prbp->prb_rtfs;
}

void
pin_rulebook_set_remove_unused (pin_rulebook_t *prbp, bool remove)
{
    prbp->prb_remove_unused = remove;
}

bool
pin_rulebook_get_remove_unused (pin_rulebook_t *prbp)
{
    return prbp->prb_remove_unused;
}

void
pin_rulebook_set_globals_once (pin_rulebook_t *prbp, bool once)
{
    prbp->prb_globals_once = once;
}

bool
pin_rulebook_get_globals_once (pin_rulebook_t *prbp)
{
    return prbp->prb_globals_once;
}

const char *
pin_rulebook_output_method_name (pin_rulebook_t *prbp)
{
    pin_output_settings_t *op = &prbp->prb_output;
    nus_name_id_t nid = op->pos_make;

    if (nus_name_id_is_null(nid))
        nid = op->pos_method;
    if (nus_name_id_is_null(nid))
        return NULL;

    return nus_namepool_string(prbp->prb_workspace, nid);
}

uint32_t
pin_rulebook_eval_prog_add (pin_rulebook_t *prbp, xo_eval_prog_t *prog,
			      const nus_ns_map_t *ns_bindings,
			      uint32_t ns_count)
{
    if (prbp->prb_eval_prog_count >= prbp->prb_eval_prog_size) {
	uint32_t newsize = prbp->prb_eval_prog_size
			  ? prbp->prb_eval_prog_size * 2 : 8;
	xo_eval_prog_t **newp = xo_realloc(prbp->prb_eval_progs,
					 newsize * sizeof(*newp));
	if (newp == NULL)
	    return UINT32_MAX;
	prbp->prb_eval_progs = newp;

	pin_eval_ns_t *newns = xo_realloc(prbp->prb_eval_ns,
					 newsize * sizeof(*newns));
	if (newns == NULL)
	    return UINT32_MAX;
	prbp->prb_eval_ns = newns;

	prbp->prb_eval_prog_size = newsize;
    }

    nus_ns_map_t *snapshot = NULL;
    if (ns_count > 0) {
	snapshot = xo_realloc(NULL, ns_count * sizeof(*snapshot));
	if (snapshot == NULL)
	    return UINT32_MAX;
	memcpy(snapshot, ns_bindings, ns_count * sizeof(*snapshot));
    }

    uint32_t idx = prbp->prb_eval_prog_count++;
    prbp->prb_eval_progs[idx] = prog;
    prbp->prb_eval_ns[idx].pen_bindings = snapshot;
    prbp->prb_eval_ns[idx].pen_count = ns_count;
    prbp->prb_eval_ns[idx].pen_src = (nus_srcloc_t) { 0 };
    prbp->prb_eval_ns[idx].pen_src_text = nus_name_id_null_atom();
    prbp->prb_eval_ns[idx].pen_rtf_vars = NULL;
    prbp->prb_eval_ns[idx].pen_rtf_count = 0;
    prbp->prb_eval_ns[idx].pen_rtf_paths = 0;
    prbp->prb_eval_ns[idx].pen_rtf_pos = NULL;
    return idx;
}

const nus_ns_map_t *
pin_rulebook_eval_prog_ns (pin_rulebook_t *prbp, uint32_t idx, uint32_t *countp)
{
    if (idx >= prbp->prb_eval_prog_count) {
	*countp = 0;
	return NULL;
    }

    *countp = prbp->prb_eval_ns[idx].pen_count;
    return prbp->prb_eval_ns[idx].pen_bindings;
}

void
pin_rulebook_eval_prog_set_src (pin_rulebook_t *prbp, uint32_t idx,
				const nus_srcloc_t *locp,
				nus_name_id_t src_text)
{
    if (idx >= prbp->prb_eval_prog_count)
	return;

    prbp->prb_eval_ns[idx].pen_src = *locp;
    prbp->prb_eval_ns[idx].pen_src_text = src_text;
}

nus_srcloc_t
pin_rulebook_eval_prog_src (pin_rulebook_t *prbp, uint32_t idx,
			    nus_name_id_t *textp)
{
    if (idx >= prbp->prb_eval_prog_count) {
	*textp = nus_name_id_null_atom();
	return (nus_srcloc_t) { 0 };
    }

    *textp = prbp->prb_eval_ns[idx].pen_src_text;
    return prbp->prb_eval_ns[idx].pen_src;
}

/*
 * Structure used to retain data while reversing the script input
 * hierarchy.  We save atom numbers here, as well as a stack of open
 * tags.
 */
struct prp_stack_s {
    pa_atom_t prps_state;	/* State atom (nus_rstate_t) */
    nus_rstate_t *prps_statep;	/* State array element */
    nus_rule_id_t prps_rule;	/* Current rule atom (nus_rule_t) */
    nus_rule_id_t *prps_nextp;	/* Location to store next atom */
};

typedef struct pin_rulebook_prep_s {
    pin_rulebook_t *prp_rulebook; /* Rules we are building */
    pin_parse_t *prp_script;	 /* Parsed script "workspace" */
    nus_name_id_t prp_atom_action;	/* Cached atom numbers */
    nus_name_id_t prp_atom_id;
    nus_name_id_t prp_atom_new_state;
    nus_name_id_t prp_atom_rule;
    nus_name_id_t prp_atom_script;
    nus_name_id_t prp_atom_state;
    nus_name_id_t prp_atom_tag;
    nus_name_id_t prp_atom_use_tag;

    int prp_depth;		/* Current depth of stack */
    int prp_size;		/* Allocated entries in prp_stack */
    struct prp_stack_s *prp_stack; /* Heap-allocated stack entries */
} pin_rulebook_prep_t;

static int
pin_rulebook_prep_cb (pin_parse_t *parsep, nus_node_type_t type,
		     nus_node_id_t node_atom UNUSED, nus_node_t *nodep,
		     const char *data, void *opaque)
{
    nus_tree_t *treep = parsep->pp_insert->pin_tree;
    nus_workspace_t *pwp = treep->nt_workspace;
    pin_rulebook_prep_t *prep = opaque;
    pin_rulebook_t *prbp = prep->prp_rulebook;
    const char *id, *action, *tag, *use_tag, *new_state;

    if (prep->prp_depth >= prep->prp_size) {
	int newsize = prep->prp_size ? prep->prp_size * 2 : 4;
	struct prp_stack_s *ns = xo_realloc(prep->prp_stack,
					    newsize * sizeof(*prep->prp_stack));
	if (ns == NULL)
	    return -1;
	bzero(ns + prep->prp_size,
	      (newsize - prep->prp_size) * sizeof(*ns));
	prep->prp_stack = ns;
	prep->prp_size = newsize;
    }

    struct prp_stack_s *stackp = &prep->prp_stack[prep->prp_depth];

#define GET_ATTRIB(_x) nus_get_attrib_string(pwp, nodep, prep->_x)
#define XX(_x) ((_x) ?: "")

#if 0
    int i;
    pa_fixed_t *pfp = prbp->prb_rules;
    pa_atom_t atom = pfp->pf_free;
    pa_fixed_page_entry_t *addr;
    for (i = 0; i < 5; i++) {
	addr = pa_fixed_atom_addr(pfp, atom);
	psu_log("rules: check: %u %p", atom, addr);
	if (addr == NULL)
	    break;
	atom = addr[0];
    }
#endif /* 0 */

    switch (type) {
    case NUS_TYPE_OPEN:
	if (nus_name_id_equal(nodep->nn_name, prep->prp_atom_script)) {
	    psu_log("prep: open: script: %s", data);
	} else if (nus_name_id_equal(nodep->nn_name, prep->prp_atom_state)) {
	    psu_log("prep: open: state: %s", data);
	    id = GET_ATTRIB(prp_atom_id);
	    action = GET_ATTRIB(prp_atom_action);
	    psu_log("prep: open: state: [%s/%s]",
		    XX(id), XX(action));

	    /* Valid input requires a good state id number */
	    nus_rstate_id_t sid = nus_rstate_id(strtol(id, NULL, 0));
	    pa_atom_t sid_n = pa_fixed_atom_of(nus_rstate_id_atom_of(sid));
	    if (sid_n > pa_fixed_max_atoms(prbp->prb_states)) {
		psu_log("state id > max: %u .vs. %u",
			sid_n, pa_fixed_max_atoms(prbp->prb_states));
		break;
	    }

	    nus_rstate_t *statep = pin_rstate_element(prbp, sid);
	    if (statep) {
		bzero(statep, sizeof(*statep));

		/* Set the stack "next" point to the first rule of the state */
		stackp->prps_nextp = &statep->nrs_first_rule;

		/* If an action was defined, build a default rule */
		if (action) {
		    nus_rule_id_t rid;
		    nus_rule_t *prp = pin_rule_alloc(prbp, &rid);
		    if (prp == NULL)
			break;

		    bzero(prp, sizeof(*prp));
		    prp->nr_flags = PRF_MATCH_ALL;
		    prp->nr_action = pin_rule_action_value(action);

		    /* Record the rule as the default for this state */
		    statep->nrs_default_rule = rid;
		}
	    }

	    /* Update prsi_max_state */
	    if (sid_n > pa_fixed_atom_of(nus_rstate_id_atom_of(
					 prbp->prb_infop->prsi_max_state)))
		prbp->prb_infop->prsi_max_state = sid;

	} else if (nus_name_id_equal(nodep->nn_name, prep->prp_atom_rule)) {
	    psu_log("prep: open: rule: %s", data);
	    tag = GET_ATTRIB(prp_atom_tag);
	    action = GET_ATTRIB(prp_atom_action);
	    new_state = GET_ATTRIB(prp_atom_new_state);
	    use_tag = GET_ATTRIB(prp_atom_use_tag);
	    psu_log("prep: open: rule: [%s/%s/%s/%s]",
		    XX(tag), XX(action), XX(new_state), XX(use_tag));

	    nus_rule_id_t rid;
	    nus_rule_t *prp = pin_rule_alloc(prbp, &rid);
	    if (prp == NULL)
		break;

	    bzero(prp, sizeof(*prp));
	    if (tag)
		pin_rule_bitmap_add(prbp, prp, tag);

	    if (action)
		prp->nr_action = pin_rule_action_value(action);
	    if (use_tag)
		prp->nr_use_tag = pin_parse_namepool_atom(prbp->prb_script, use_tag);
	    if (new_state)
		prp->nr_new_state = nus_rstate_id(strtol(new_state, NULL, 0));

	    /* Add rule to linked list of rules */
	    *stackp->prps_nextp = stackp->prps_rule = rid;
	    stackp->prps_nextp = &prp->nr_next;

	} else {
	    psu_log("prep: open: unknown: %s", data);
	}
	break;
    }

    return 0;
}

pin_rulebook_t *
pin_rulebook_prep (pin_parse_t *input, const char *name)
{
    nus_workspace_t *pwp = input->pp_insert->pin_tree->nt_workspace;
    pin_rulebook_t *prbp = pin_rulebook_setup(pwp, input, name);
    pin_rulebook_prep_t prep;

    if (prbp == NULL)
	return NULL;

    bzero(&prep, sizeof(prep));

    prep.prp_rulebook = prbp;
    prep.prp_script = input;

    /* We need all the atom number for the bits we care about */
    /* XXX rewrite as array/loop */
    prep.prp_atom_action = pin_parse_namepool_atom(input, "action");
    prep.prp_atom_id = pin_parse_namepool_atom(input, "id");
    prep.prp_atom_new_state = pin_parse_namepool_atom(input, "new-state");
    prep.prp_atom_rule = pin_parse_namepool_atom(input, "rule");
    prep.prp_atom_script = pin_parse_namepool_atom(input, "script");
    prep.prp_atom_state = pin_parse_namepool_atom(input, "state");
    prep.prp_atom_tag = pin_parse_namepool_atom(input, "tag");
    prep.prp_atom_use_tag = pin_parse_namepool_atom(input, "use-tag");

    pin_parse_emit(input, pin_rulebook_prep_cb, &prep);
    xo_free(prep.prp_stack);

    return prbp;
}

/*
 * Find the appropriate rule to process incoming data
 */
nus_rule_t *
pin_rulebook_find (pin_parse_t *parsep UNUSED, pin_rulebook_t *prbp,
		  nus_rstate_t *statep,
		  nus_name_id_t name_id,
		  const char *pref UNUSED, const char *name,
		  const char *attribs UNUSED)
{
    if (prbp == NULL)		/* No rulebook means no rules */
	return NULL;

    if (statep == NULL)
	return NULL;

    nus_rule_id_t rid;
    nus_rule_t *prp;
    for (rid = statep->nrs_first_rule; !nus_rule_id_is_null(rid);
	 rid = prp->nr_next) {
	prp = pin_rulebook_rule(prbp, rid);
	if (prp == NULL)
	    continue;

	/* See if our tag is in the bitmap for this rule */
	if (!pa_bitmap_test(prbp->prb_bitmaps, prp->nr_bitmap,
			    nus_name_id_atom_of(name_id)))
	    continue;

	psu_log("rule match: %u/'%s' rule %u: action %u/%s, flags %#x, "
		"use-tag %u, new_state %u",
		nus_name_id_atom_of(name_id), name ?: "",
		pa_fixed_atom_of(nus_rule_id_atom_of(rid)),
		prp->nr_action, pin_rule_action_name(prp->nr_action),
		prp->nr_flags, nus_name_id_atom_of(prp->nr_use_tag),
		pa_fixed_atom_of(nus_rstate_id_atom_of(prp->nr_new_state)));

	return prp;		/* Success! */
    }

    /* No explicit rule matched; fall back to the state's default rule */
    if (!nus_rule_id_is_null(statep->nrs_default_rule))
	return pin_rulebook_rule(prbp, statep->nrs_default_rule);

    return NULL;
}

/*
 * Turn a bitmap in a rule into a string, expanding names
 */
static const char *
pin_rule_bitmap_string (pin_rulebook_t *prbp, nus_rule_t *prp,
			char *buf, size_t bufsiz)
{
    pa_bitmap_t *pbp = prbp->prb_bitmaps;
    pa_bitmap_id_t bitmap = prp->nr_bitmap;
    pa_bitnumber_t num = PA_BITMAP_FIND_START;
    char *cp = buf;
    char *ep = buf + bufsiz;
    int rc;
    const char *str;

    for (;;) {
	/* Whiffle thru the set of bits */
	num = pa_bitmap_find_next(pbp, bitmap, num);
	if (num == PA_BITMAP_FIND_DONE)
	    break;

	/* Turn the bit into a string */
	str = pin_parse_namepool_string(prbp->prb_script, nus_name_id(num));

	/* Make some pretty pretty output */
	rc = snprintf(cp, ep - cp, "%s%d%s%s%s",
		      (cp == buf) ? "" : ", ", num,
		      str ? " (" : "", str ?: "", str ? ")" : "");
	if (rc >= ep - cp) {
	    /* Out of room; so sorry */
	    memcpy(ep - 5, "...", 4);
	    break;
	}
	cp += rc;
    }

    *cp = '\0';
    return buf;
}

static nus_rule_id_t
pin_rulebook_dump_rule (pin_rulebook_t *prbp, nus_rule_id_t rid, const char *tag)
{
    nus_rule_t *rulep = pin_rulebook_rule(prbp, rid);
    if (rulep == NULL)
	return nus_rule_id_null_atom();

    const char *rname = pin_rule_action_name(rulep->nr_action);
    char buf[1024];

    psu_log("    %srule %u:", tag,
	    pa_fixed_atom_of(nus_rule_id_atom_of(rid)));
    psu_log("        bitmap: %s",
	    pin_rule_bitmap_string(prbp, rulep, buf, sizeof(buf)));
    psu_log("        flags %#x, action %u/%s, use-tag %u, "
	    "new_state %u, next %u",
	    rulep->nr_flags, rulep->nr_action, rname,
	    nus_name_id_atom_of(rulep->nr_use_tag),
	    pa_fixed_atom_of(nus_rstate_id_atom_of(rulep->nr_new_state)),
	    pa_fixed_atom_of(nus_rule_id_atom_of(rulep->nr_next)));

    return rulep->nr_next;
}

/*
 * Cause sometimes you just need to see what's really going on....
 */
void
pin_rulebook_dump (pin_rulebook_t *prbp)
{
    pa_atom_t sid;
    pa_atom_t max_sid = pa_fixed_atom_of(
		nus_rstate_id_atom_of(prbp->prb_infop->prsi_max_state));
    nus_rule_id_t rid;
    nus_rstate_t *statep;

    psu_log("dumping rulebook");

    for (sid = 1; sid <= max_sid; sid++) {
	statep = (nus_rstate_t *) pa_fixed_element(prbp->prb_states, sid);
	if (statep == NULL)
	    continue;

	psu_log("state %u: flags %#x, default rule %u",
		sid, statep->nrs_flags,
		pa_fixed_atom_of(nus_rule_id_atom_of(statep->nrs_default_rule)));

	/* Dump the full set of rules */
	for (rid = statep->nrs_first_rule; !nus_rule_id_is_null(rid); )
	    rid = pin_rulebook_dump_rule(prbp, rid, "");

	/* Dump the default rule */
	if (!nus_rule_id_is_null(statep->nrs_default_rule))
	    pin_rulebook_dump_rule(prbp, statep->nrs_default_rule, "default ");
    }
}
