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
#include <libpin/pin_common.h>
#include <libpin/pin_rules.h>
#include <libpin/pin_tree.h>
#include <libpin/pin_workspace.h>
#include <libpin/pin_parse.h>
#include <libpin/pin_filter.h>
#include <libxo/xo.h>
#include <libxo/xo_filter.h>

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
 * Fold an import_prec (0 = main; -1,-2,... = imported depth) into a 16-bit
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
pin_mode_key_build (pin_mode_key_t *key, pin_name_id_t mode_id,
		    float priority, int16_t import_prec, uint32_t uniq)
{
    key->pmk_mode_be = pin_hton32(pin_name_id_atom_of(mode_id));
    key->pmk_priority_inv_be = pin_hton16(pin_priority_inv_be(priority));
    key->pmk_import_prec_inv_be = pin_hton16(pin_import_prec_inv_be(import_prec));
    key->pmk_uniq_be = pin_hton32(uniq);
}

void
pin_apply_key2_build (pin_apply_key2_t *key, pin_name_id_t mode_id,
		      pin_name_id_t name_id)
{
    key->pak_mode_be = pin_hton32(pin_name_id_atom_of(mode_id));
    key->pak_name_be = pin_hton32(pin_name_id_atom_of(name_id));
}


pin_rulebook_t *
pin_rulebook_setup (pin_workspace_t *pwp,
		   pin_parse_t *script, const char *name)
{
    char namebuf[PA_MMAP_HEADER_NAME_LEN];
    pa_mmap_t *pmp = pwp->pw_mmap;
    pin_rulebook_info_t *infop;
    pa_fixed_t *rules;
    pa_fixed_t *states;
    pa_bitmap_t *bitmaps;

    infop = pa_mmap_header(pmp, pin_mk_name(namebuf, name, "rulebook.info"),
			  PA_TYPE_OPAQUE, 0, sizeof(*infop));

    rules = pa_fixed_open(pmp, pin_mk_name(namebuf, name, "rules.set"),
			  PIN_SHIFT, sizeof(pin_rule_t), PIN_MAX_ATOMS);

    states = pa_fixed_open(pmp, pin_mk_name(namebuf, name, "rulebook.states"),
			   PIN_SHIFT, sizeof(pin_rstate_t), PIN_MAX_ATOMS);

    bitmaps = pa_bitmap_open(pmp, pin_mk_name(namebuf, name, "rulebook.bitmaps"));

    pa_fixed_t *body_instrs =
	pa_fixed_open(pmp, pin_mk_name(namebuf, name, "rulebook.body"),
		      PIN_SHIFT, sizeof(pin_body_instr_t), PIN_MAX_ATOMS);

    pa_fixed_t *apply_entries =
	pa_fixed_open(pmp, pin_mk_name(namebuf, name, "apply.entries"),
		      PIN_SHIFT, sizeof(pin_apply_entry_t), PIN_MAX_ATOMS);

    pa_fixed_t *mode_entries =
	pa_fixed_open(pmp, pin_mk_name(namebuf, name, "mode.entries"),
		      PIN_SHIFT, sizeof(pin_mode_entry_t), PIN_MAX_ATOMS);

    pa_fixed_t *ops =
	pa_fixed_open(pmp, pin_mk_name(namebuf, name, "rulebook.ops"),
		      PIN_SHIFT, sizeof(pin_op_t), PIN_MAX_ATOMS);

    if (infop == NULL || rules == NULL || states == NULL
	    || bitmaps == NULL || body_instrs == NULL || apply_entries == NULL
	    || mode_entries == NULL || ops == NULL)
	return NULL;

    pa_pat_t *apply_pat = pa_pat_open(pmp,
				      pin_mk_name(namebuf, name, "apply.index"),
				      apply_entries, pin_apply_key_func,
				      sizeof(pin_apply_key2_t),
				      PIN_SHIFT, PIN_MAX_ATOMS);
    if (apply_pat == NULL)
	return NULL;

    pa_pat_t *mode_pat = pa_pat_open(pmp,
				     pin_mk_name(namebuf, name, "mode.index"),
				     mode_entries, pin_mode_key_func,
				     sizeof(pin_mode_key_t),
				     PIN_SHIFT, PIN_MAX_ATOMS);
    if (mode_pat == NULL)
	return NULL;


    pin_rulebook_t *prbp = calloc(1, sizeof(*prbp));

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
	 * parser state; pre-allocating here prevents later callers (e.g.
	 * pin_rulebook_add_foreach_state) from claiming atom 1 for their
	 * own state.  On reopen, prsi_initial_state is non-null so we skip.
	 */
	if (pin_rstate_id_is_null(infop->prsi_initial_state)) {
	    pin_rstate_id_t init_sid;
	    pin_rstate_t *init_statep = pin_rstate_alloc(prbp, &init_sid);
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

static pin_action_type_t
pin_rule_action_value (const char *name)
{
    pin_action_type_t type;
    for (type = 0; pin_action_names[type]; type++) {
	if (strcmp(name, pin_action_names[type]) == 0)
	    return type;
    }

    psu_log("unknown action: '%s'", name);
    return PIA_NONE;
}

static const char *
pin_rule_action_name (pin_action_type_t action)
{
    if (action < PSU_NUM_ELTS(pin_action_names))
	return pin_action_names[action];
    return "[unknown]";
}

static void
pin_rule_bitmap_add (pin_rulebook_t *prbp, pin_rule_t *prp, const char *tag)
{
    psu_log("pin_rule_bitmap_add: %p/%p/%s", prbp, prp, tag);

    /* Find the atom representing the tag */
    pin_name_id_t atom = pin_parse_namepool_atom(prbp->prb_script, tag);
    if (pin_name_id_is_null(atom))
	return;

    /* We need to allocate a bitmap for this rule, if we haven't already */
    if (pa_bitmap_is_null(prp->pr_bitmap)) {
	prp->pr_bitmap = pa_bitmap_alloc(prbp->prb_bitmaps);
	if (pa_bitmap_is_null(prp->pr_bitmap))
	    return;
    }

    /* Finally, we can set the atom's bit in the map */
    pa_bitmap_set(prbp->prb_bitmaps, prp->pr_bitmap, pin_name_id_atom_of(atom));
}

pin_rstate_id_t
pin_rulebook_add_foreach_state (pin_rulebook_t *prbp, const char *select_name,
				pin_action_type_t select_action,
				pin_action_type_t default_action)
{
    pin_rstate_id_t sid;
    pin_rstate_t *statep = pin_rstate_alloc(prbp, &sid);
    if (statep == NULL)
	return pin_rstate_id_null_atom();

    bzero(statep, sizeof(*statep));

    /* Catch-all default rule for unselected elements */
    if (default_action != PIA_NONE) {
	pin_rule_id_t def_rid;
	pin_rule_t *def_prp = pin_rule_alloc(prbp, &def_rid);
	if (def_prp) {
	    bzero(def_prp, sizeof(*def_prp));
	    def_prp->pr_flags = PRF_MATCH_ALL;
	    def_prp->pr_action = default_action;
	    statep->prbs_default_rule = def_rid;
	}
    }

    /* Explicit rule for the selected element */
    pin_name_id_t name_id = pin_namepool_atom(prbp->prb_workspace, select_name, TRUE);
    if (!pin_name_id_is_null(name_id)) {
	pin_rule_id_t rid;
	pin_rule_t *prp = pin_rule_alloc(prbp, &rid);
	if (prp) {
	    bzero(prp, sizeof(*prp));
	    prp->pr_action = select_action;
	    prp->pr_bitmap = pa_bitmap_alloc(prbp->prb_bitmaps);
	    if (!pa_bitmap_is_null(prp->pr_bitmap))
		pa_bitmap_set(prbp->prb_bitmaps, prp->pr_bitmap,
			      pin_name_id_atom_of(name_id));
	    statep->prbs_first_rule = rid;
	}
    }

    return sid;
}

pin_rstate_id_t
pin_rulebook_add_foreach_literal_state (pin_rulebook_t *prbp,
					const char *select_name,
					const char *literal_tag,
					const char *literal_text,
					pin_action_type_t default_action)
{
    pin_rstate_id_t sid;
    pin_rstate_t *statep = pin_rstate_alloc(prbp, &sid);
    if (statep == NULL)
	return pin_rstate_id_null_atom();

    bzero(statep, sizeof(*statep));

    /* Catch-all default rule for unselected elements */
    if (default_action != PIA_NONE) {
	pin_rule_id_t def_rid;
	pin_rule_t *def_prp = pin_rule_alloc(prbp, &def_rid);
	if (def_prp) {
	    bzero(def_prp, sizeof(*def_prp));
	    def_prp->pr_flags = PRF_MATCH_ALL;
	    def_prp->pr_action = default_action;
	    statep->prbs_default_rule = def_rid;
	}
    }

    /* Explicit PIA_LITERAL rule for the selected element */
    pin_name_id_t name_id = pin_namepool_atom(prbp->prb_workspace, select_name, TRUE);
    if (!pin_name_id_is_null(name_id)) {
	pin_rule_id_t rid;
	pin_rule_t *prp = pin_rule_alloc(prbp, &rid);
	if (prp) {
	    bzero(prp, sizeof(*prp));
	    prp->pr_action = PIA_LITERAL;
	    prp->pr_use_tag = literal_tag
		? pin_namepool_atom(prbp->prb_workspace, literal_tag, TRUE)
		: pin_name_id_null_atom();
	    prp->pr_literal_text = literal_text
		? pin_namepool_atom(prbp->prb_workspace, literal_text, TRUE)
		: pin_name_id_null_atom();
	    prp->pr_bitmap = pa_bitmap_alloc(prbp->prb_bitmaps);
	    if (!pa_bitmap_is_null(prp->pr_bitmap))
		pa_bitmap_set(prbp->prb_bitmaps, prp->pr_bitmap,
			      pin_name_id_atom_of(name_id));
	    statep->prbs_first_rule = rid;
	}
    }

    return sid;
}

pin_rstate_id_t
pin_rulebook_add_foreach_wrap_state (pin_rulebook_t *prbp,
				     const char *select_name,
				     const char *wrap_tag,
				     const char *pre_tag,
				     const char *pre_text,
				     pin_action_type_t default_action)
{
    pin_rstate_id_t sid;
    pin_rstate_t *statep = pin_rstate_alloc(prbp, &sid);
    if (statep == NULL)
	return pin_rstate_id_null_atom();

    bzero(statep, sizeof(*statep));

    if (default_action != PIA_NONE) {
	pin_rule_id_t def_rid;
	pin_rule_t *def_prp = pin_rule_alloc(prbp, &def_rid);
	if (def_prp) {
	    bzero(def_prp, sizeof(*def_prp));
	    def_prp->pr_flags = PRF_MATCH_ALL;
	    def_prp->pr_action = default_action;
	    statep->prbs_default_rule = def_rid;
	}
    }

    pin_name_id_t name_id = pin_namepool_atom(prbp->prb_workspace, select_name, TRUE);
    if (!pin_name_id_is_null(name_id)) {
	pin_rule_id_t rid;
	pin_rule_t *prp = pin_rule_alloc(prbp, &rid);
	if (prp) {
	    bzero(prp, sizeof(*prp));
	    prp->pr_action = PIA_WRAP;
	    prp->pr_use_tag = wrap_tag
		? pin_namepool_atom(prbp->prb_workspace, wrap_tag, TRUE)
		: pin_name_id_null_atom();
	    prp->pr_pre_tag = pre_tag
		? pin_namepool_atom(prbp->prb_workspace, pre_tag, TRUE)
		: pin_name_id_null_atom();
	    prp->pr_literal_text = pre_text
		? pin_namepool_atom(prbp->prb_workspace, pre_text, TRUE)
		: pin_name_id_null_atom();
	    prp->pr_bitmap = pa_bitmap_alloc(prbp->prb_bitmaps);
	    if (!pa_bitmap_is_null(prp->pr_bitmap))
		pa_bitmap_set(prbp->prb_bitmaps, prp->pr_bitmap,
			      pin_name_id_atom_of(name_id));
	    statep->prbs_first_rule = rid;
	}
    }

    return sid;
}

pin_rstate_id_t
pin_rulebook_add_foreach_body_state (pin_rulebook_t *prbp,
				     const char *select_name,
				     pin_body_instr_id_t body_head,
				     pin_body_retain_t retain,
				     pin_action_type_t default_action)
{
    pin_rstate_id_t sid;
    pin_rstate_t *statep = pin_rstate_alloc(prbp, &sid);
    if (statep == NULL)
	return pin_rstate_id_null_atom();

    bzero(statep, sizeof(*statep));

    if (default_action != PIA_NONE) {
	pin_rule_id_t def_rid;
	pin_rule_t *def_prp = pin_rule_alloc(prbp, &def_rid);
	if (def_prp) {
	    bzero(def_prp, sizeof(*def_prp));
	    def_prp->pr_flags = PRF_MATCH_ALL;
	    def_prp->pr_action = default_action;
	    statep->prbs_default_rule = def_rid;
	}
    }

    pin_name_id_t name_id = pin_namepool_atom(prbp->prb_workspace, select_name, TRUE);
    if (!pin_name_id_is_null(name_id)) {
	pin_rule_id_t rid;
	pin_rule_t *prp = pin_rule_alloc(prbp, &rid);
	if (prp) {
	    bzero(prp, sizeof(*prp));
	    prp->pr_body = body_head;
	    prp->pr_body_retain = retain;
	    prp->pr_bitmap = pa_bitmap_alloc(prbp->prb_bitmaps);
	    if (!pa_bitmap_is_null(prp->pr_bitmap))
		pa_bitmap_set(prbp->prb_bitmaps, prp->pr_bitmap,
			      pin_name_id_atom_of(name_id));
	    statep->prbs_first_rule = rid;
	}
    }

    return sid;
}

/*
 * Key function for the apply-templates patricia tree.
 * The key is pae_key2, a (mode, name) pair; see pin_apply_key2_t.
 */
static const psu_byte_t *
pin_apply_key_func (pa_pat_t *pp, pa_pat_data_atom_t datom)
{
    pin_apply_entry_t *ep = pa_fixed_atom_addr(
	(pa_fixed_t *) pp->pp_data,
	pa_fixed_atom(pa_pat_data_atom_of(datom)));
    return ep ? (const psu_byte_t *) &ep->pae_key2 : NULL;
}

/*
 * Key function for the mode-partition patricia tree.
 * The key is pme_key; see pin_mode_key_t.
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
			pin_name_id_t name_id, pin_name_id_t mode_id,
			pin_rule_id_t rid,
			float priority, int16_t import_prec)
{
    if (prbp->prb_apply_pat == NULL || prbp->prb_apply_entries == NULL)
	return -1;
    if (pin_name_id_is_null(name_id) || pin_rule_id_is_null(rid))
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
    for (pin_apply_id_t cur = prbp->prb_apply_list;
	 !pin_apply_id_is_null(cur); ) {
	pin_apply_entry_t *ep = pin_apply_addr(prbp, cur);
	cur = ep->pae_next;
	if (!pin_name_id_equal(ep->pae_name, name_id))
	    continue;
	if (!pin_name_id_equal(ep->pae_mode, mode_id))
	    continue;

	/* Found a conflict */
	bool new_wins;
	if (import_prec != ep->pae_import_prec)
	    new_wins = (import_prec > ep->pae_import_prec);
	else if (priority != ep->pae_priority)
	    new_wins = (priority > ep->pae_priority);
	else {
	    psu_log("template conflict for '%s': same priority %.2f and "
		    "import precedence %d; later definition wins",
		    pin_namepool_string(prbp->prb_workspace, name_id),
		    (double) priority, (int) import_prec);
	    new_wins = true;
	}

	if (!new_wins)
	    return 0;	/* Discard new; keep existing (pa_fixed slot wasted) */

	ep->pae_rule = rid;
	ep->pae_priority = priority;
	ep->pae_import_prec = import_prec;
	return 0;
    }

    /* No existing entry: allocate and prepend */
    pin_apply_id_t aid;
    pin_apply_entry_t *ep = pin_apply_alloc(prbp, &aid);
    if (ep == NULL)
	return -1;

    ep->pae_name = name_id;
    ep->pae_mode = mode_id;
    pin_apply_key2_build(&ep->pae_key2, mode_id, name_id);
    ep->pae_rule = rid;
    ep->pae_priority = priority;
    ep->pae_import_prec = import_prec;
    ep->pae_next = prbp->prb_apply_list;
    prbp->prb_apply_list = aid;

    /*
     * Register every entry in the Patricia tree, keyed by (mode, name), so
     * the O(log n) fast path in PBMODE_APPLY works for named modes too, not
     * just the default mode.
     */
    {
	pa_pat_data_atom_t datom = pa_pat_data_atom(
	    pa_fixed_atom_of(pin_apply_id_atom_of(aid)));

	if (!pa_pat_add(prbp->prb_apply_pat, datom, sizeof(pin_apply_key2_t))) {
	    pa_pat_node_t *existing = pa_pat_get(prbp->prb_apply_pat,
						 sizeof(pin_apply_key2_t),
						 &ep->pae_key2);
	    if (existing)
		existing->ppn_data = datom;
	}
    }

    return 0;
}

/*
 * Look up the rule registered for (mode_id, name_id) in the apply-templates
 * Patricia tree.  Mirrors the inline lookup pin_parse.c's PBMODE_APPLY
 * dispatch performs for the live-streaming case; this is the retained-tree
 * counterpart used by PIN_OP_APPLY (pin_exec.c).
 */
pin_apply_entry_t *
pin_rulebook_apply_find_entry (pin_rulebook_t *prbp, pin_name_id_t mode_id,
			       pin_name_id_t name_id)
{
    if (prbp == NULL || prbp->prb_apply_pat == NULL)
	return NULL;

    pin_apply_key2_t apply_key;
    pin_apply_key2_build(&apply_key, mode_id, name_id);

    pa_pat_node_t *pat_node = pa_pat_get(prbp->prb_apply_pat,
					 sizeof(apply_key), &apply_key);
    if (pat_node == NULL)
	return NULL;

    pa_pat_data_atom_t datom = pa_pat_node_data(prbp->prb_apply_pat, pat_node);
    if (pa_pat_data_is_null(datom))
	return NULL;

    return pin_apply_addr(prbp, pin_apply_id(pa_pat_data_atom_of(datom)));
}

pin_rule_t *
pin_rulebook_apply_find (pin_rulebook_t *prbp, pin_name_id_t mode_id,
			 pin_name_id_t name_id)
{
    pin_apply_entry_t *ep = pin_rulebook_apply_find_entry(prbp, mode_id,
							  name_id);
    if (ep == NULL)
	return NULL;

    return pin_rulebook_rule(prbp, ep->pae_rule);
}

int
pin_rulebook_match_pat_add (pin_rulebook_t *prbp, pin_name_id_t mode_id,
			    pin_rule_id_t rid, float priority,
			    int16_t import_prec, uint32_t prog)
{
    if (prbp->prb_match_pat_count >= prbp->prb_match_pat_size) {
	uint32_t size = prbp->prb_match_pat_size
	    ? prbp->prb_match_pat_size * 2 : 16;
	pin_match_pat_t *pats = realloc(prbp->prb_match_pats,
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
pin_rulebook_mode_register (pin_rulebook_t *prbp, pin_name_id_t mode_id,
			    const char *match_str, pin_rule_id_t rid,
			    float priority, int16_t import_prec)
{
    if (prbp->prb_mode_pat == NULL || prbp->prb_mode_entries == NULL)
	return -1;
    if (match_str == NULL || pin_rule_id_is_null(rid))
	return -1;

    /*
     * Intern match_str now: the caller (pin_compile_template) frees its own
     * copy right after this call returns, long before the deferred batch
     * compile (pin_compile_build_mode_filters) reads it back.
     */
    pin_name_id_t xpath_id = pin_namepool_atom(prbp->prb_workspace,
					       match_str, TRUE);

    pa_fixed_atom_t atom = pa_fixed_alloc_atom(prbp->prb_mode_entries);
    if (pa_fixed_is_null(atom))
	return -1;

    pin_mode_entry_t *ep = pa_fixed_atom_addr(prbp->prb_mode_entries, atom);
    if (ep == NULL)
	return -1;

    ep->pme_mode = mode_id;
    ep->pme_xpath_id = xpath_id;
    ep->pme_rule = rid;
    ep->pme_priority = priority;
    ep->pme_import_prec = import_prec;
    pin_mode_key_build(&ep->pme_key, mode_id, priority, import_prec,
		       prbp->prb_mode_uniq++);

    pa_pat_data_atom_t datom = pa_pat_data_atom(pa_fixed_atom_of(atom));
    if (!pa_pat_add(prbp->prb_mode_pat, datom, sizeof(pin_mode_key_t))) {
	/* prb_mode_uniq makes every key unique; a collision is real corruption */
	psu_log("pin_rulebook_mode_register: patricia insert failed for '%s'",
		match_str);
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
					sizeof(pin_mode_key_t), &prev->pme_key);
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
pin_rulebook_get_mode_filter (pin_rulebook_t *prbp, pin_name_id_t mode_id)
{
    for (uint32_t i = 0; i < prbp->prb_mode_filters_len; i++)
	if (pin_name_id_equal(prbp->prb_mode_filters[i].pmf_mode, mode_id))
	    return prbp->prb_mode_filters[i].pmf_xfp;
    return NULL;
}

int
pin_rulebook_set_mode_filter (pin_rulebook_t *prbp, pin_name_id_t mode_id,
			      xo_filter_t *xfp)
{
    if (prbp->prb_mode_filters_len >= prbp->prb_mode_filters_cap) {
	uint32_t newcap = prbp->prb_mode_filters_cap
	    ? prbp->prb_mode_filters_cap * 2 : 8;
	pin_mode_filter_t *np = realloc(prbp->prb_mode_filters,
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
	free(rules->prb_if_filters);
	rules->prb_if_filters = NULL;
	rules->prb_if_filter_count = 0;
	rules->prb_if_filter_size = 0;
    }
    if (rules->prb_mode_filters) {
	for (uint32_t i = 0; i < rules->prb_mode_filters_len; i++)
	    xo_filter_destroy_standalone(rules->prb_mode_filters[i].pmf_xfp);
	free(rules->prb_mode_filters);
	rules->prb_mode_filters = NULL;
	rules->prb_mode_filters_len = 0;
	rules->prb_mode_filters_cap = 0;
    }
    if (rules->prb_eval_ns) {
	for (uint32_t i = 0; i < rules->prb_eval_prog_count; i++)
	    free(rules->prb_eval_ns[i].pen_bindings);
	free(rules->prb_eval_ns);
	rules->prb_eval_ns = NULL;
    }
    if (rules->prb_eval_progs) {
	for (uint32_t i = 0; i < rules->prb_eval_prog_count; i++)
	    xo_eval_prog_destroy(rules->prb_eval_progs[i]);
	free(rules->prb_eval_progs);
	rules->prb_eval_progs = NULL;
	rules->prb_eval_prog_count = 0;
	rules->prb_eval_prog_size = 0;
    }
    if (rules->prb_eval_xfp) {
	xo_filter_destroy_standalone(rules->prb_eval_xfp);
	rules->prb_eval_xfp = NULL;
    }
    if (rules->prb_match_pats) {
	free(rules->prb_match_pats);
	rules->prb_match_pats = NULL;
	rules->prb_match_pat_count = 0;
	rules->prb_match_pat_size = 0;
    }
    free(rules->prb_keeps);
    rules->prb_keeps = NULL;
    rules->prb_keep_count = 0;
    rules->prb_keep_size = 0;

    if (rules->prb_named) {
	free(rules->prb_named);
	rules->prb_named = NULL;
	rules->prb_named_count = 0;
	rules->prb_named_size = 0;
    }
    if (rules->prb_funcs) {
	for (uint32_t i = 0; i < rules->prb_func_count; i++)
	    free(rules->prb_funcs[i].pf_params);
	free(rules->prb_funcs);
	rules->prb_funcs = NULL;
	rules->prb_func_count = 0;
	rules->prb_func_size = 0;
    }
    free(rules->prb_pattern_ns);
    rules->prb_pattern_ns = NULL;
    rules->prb_pattern_ns_count = 0;
    rules->prb_pattern_ns_size = 0;
    if (rules->prb_pending_calls) {
	free(rules->prb_pending_calls);
	rules->prb_pending_calls = NULL;
	rules->prb_pending_call_count = 0;
	rules->prb_pending_call_size = 0;
    }
    if (rules->prb_globals) {
	free(rules->prb_globals);
	rules->prb_globals = NULL;
	rules->prb_global_count = 0;
	rules->prb_global_size = 0;
    }
    if (rules->prb_strip_names) {
	free(rules->prb_strip_names);
	rules->prb_strip_names = NULL;
	rules->prb_strip_name_count = 0;
	rules->prb_strip_name_size = 0;
    }
    if (rules->prb_shallow_names) {
	free(rules->prb_shallow_names);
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

    free(rules);
}

int
pin_rulebook_strip_name_add (pin_rulebook_t *prbp,
                              pin_name_id_t name_id, int shallow)
{
    pin_name_id_t **listp;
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
	if (pin_name_id_equal((*listp)[i], name_id))
	    return 0;

    if (*countp >= *sizep) {
	uint32_t newsize = *sizep ? *sizep * 2 : 8;
	pin_name_id_t *np = realloc(*listp, newsize * sizeof(*np));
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
pin_rulebook_strip_mode (pin_rulebook_t *prbp, pin_name_id_t name_id)
{
    for (uint32_t i = 0; i < prbp->prb_strip_name_count; i++)
	if (pin_name_id_equal(prbp->prb_strip_names[i], name_id))
	    return PIN_STRIP_DEEP;
    for (uint32_t i = 0; i < prbp->prb_shallow_name_count; i++)
	if (pin_name_id_equal(prbp->prb_shallow_names[i], name_id))
	    return PIN_STRIP_SHALLOW;
    if (prbp->prb_strip_all)
	return PIN_STRIP_DEEP;
    if (prbp->prb_shallow_all)
	return PIN_STRIP_SHALLOW;
    return PIN_STRIP_NONE;
}

int
pin_rulebook_named_add (pin_rulebook_t *prbp, pin_name_id_t name_id,
                        pin_op_id_t ops_id)
{
    if (prbp->prb_named_count >= prbp->prb_named_size) {
	uint32_t newsize = prbp->prb_named_size ? prbp->prb_named_size * 2 : 8;
	pin_named_template_t *np = realloc(prbp->prb_named,
	                                   newsize * sizeof(*np));
	if (np == NULL)
	    return -1;
	prbp->prb_named = np;
	prbp->prb_named_size = newsize;
    }
    prbp->prb_named[prbp->prb_named_count].pnt_name = name_id;
    prbp->prb_named[prbp->prb_named_count].pnt_ops  = ops_id;
    prbp->prb_named_count += 1;
    return 0;
}

pin_op_id_t
pin_rulebook_named_find (pin_rulebook_t *prbp, pin_name_id_t name_id)
{
    for (uint32_t i = 0; i < prbp->prb_named_count; i++) {
	if (pin_name_id_equal(prbp->prb_named[i].pnt_name, name_id))
	    return prbp->prb_named[i].pnt_ops;
    }
    return pin_op_id_null_atom();
}

int
pin_rulebook_named_exists (pin_rulebook_t *prbp, pin_name_id_t name_id)
{
    for (uint32_t i = 0; i < prbp->prb_named_count; i++) {
	if (pin_name_id_equal(prbp->prb_named[i].pnt_name, name_id))
	    return 1;
    }
    return 0;
}

pin_function_t *
pin_rulebook_function_find (pin_rulebook_t *prbp, pin_name_id_t uri,
			    pin_name_id_t local)
{
    for (uint32_t i = 0; i < prbp->prb_func_count; i++) {
	pin_function_t *pfp = &prbp->prb_funcs[i];
	if (pin_name_id_equal(pfp->pf_uri, uri)
		&& pin_name_id_equal(pfp->pf_local, local))
	    return pfp;
    }

    return NULL;
}

pin_function_t *
pin_rulebook_function_add (pin_rulebook_t *prbp, pin_name_id_t uri,
			   pin_name_id_t local)
{
    pin_function_t *pfp = pin_rulebook_function_find(prbp, uri, local);
    if (pfp != NULL)
	return pfp;

    if (prbp->prb_func_count >= prbp->prb_func_size) {
	uint32_t newsize = prbp->prb_func_size ? prbp->prb_func_size * 2 : 8;
	pfp = realloc(prbp->prb_funcs, newsize * sizeof(*pfp));
	if (pfp == NULL)
	    return NULL;
	prbp->prb_funcs = pfp;
	prbp->prb_func_size = newsize;
    }

    pfp = &prbp->prb_funcs[prbp->prb_func_count];
    bzero(pfp, sizeof(*pfp));
    pfp->pf_uri = uri;
    pfp->pf_local = local;
    pfp->pf_ops = pin_op_id_null_atom();
    prbp->prb_func_count += 1;
    return pfp;
}

int
pin_rulebook_pattern_ns_add (pin_rulebook_t *prbp, pin_name_id_t prefix,
			     pin_name_id_t uri)
{
    for (uint32_t i = 0; i < prbp->prb_pattern_ns_count; i++) {
	pin_ns_map_t *nsp = &prbp->prb_pattern_ns[i];
	if (pin_name_id_equal(nsp->pnm_prefix, prefix)
		&& pin_name_id_equal(nsp->pnm_uri, uri))
	    return 0;
    }

    if (prbp->prb_pattern_ns_count >= prbp->prb_pattern_ns_size) {
	uint32_t newsize = prbp->prb_pattern_ns_size
	    ? prbp->prb_pattern_ns_size * 2 : 8;
	pin_ns_map_t *np = realloc(prbp->prb_pattern_ns,
				   newsize * sizeof(*np));
	if (np == NULL)
	    return -1;
	prbp->prb_pattern_ns = np;
	prbp->prb_pattern_ns_size = newsize;
    }

    pin_ns_map_t *nsp = &prbp->prb_pattern_ns[prbp->prb_pattern_ns_count];
    nsp->pnm_prefix = prefix;
    nsp->pnm_uri = uri;
    prbp->prb_pattern_ns_count += 1;
    return 0;
}

int
pin_rulebook_pending_call_add (pin_rulebook_t *prbp, pin_name_id_t name_id,
			       pin_name_id_t src_file, uint32_t src_line)
{
    if (prbp->prb_pending_call_count >= prbp->prb_pending_call_size) {
	uint32_t newsize = prbp->prb_pending_call_size
	    ? prbp->prb_pending_call_size * 2 : 8;
	pin_pending_call_t *np = realloc(prbp->prb_pending_calls,
	                                 newsize * sizeof(*np));
	if (np == NULL)
	    return -1;
	prbp->prb_pending_calls = np;
	prbp->prb_pending_call_size = newsize;
    }
    pin_pending_call_t *pcp
	= &prbp->prb_pending_calls[prbp->prb_pending_call_count];
    pcp->pc_name = name_id;
    pcp->pc_src_file = src_file;
    pcp->pc_src_line = src_line;
    prbp->prb_pending_call_count += 1;
    return 0;
}

int
pin_rulebook_global_add (pin_rulebook_t *prbp, pin_name_id_t name_id,
                         pin_name_id_t value_id, pin_boolean_t override)
{
    pin_global_var_t *gvp = NULL;

    for (uint32_t i = 0; i < prbp->prb_global_count; i++) {
	if (pin_name_id_equal(prbp->prb_globals[i].pgv_name, name_id)) {
	    gvp = &prbp->prb_globals[i];
	    break;
	}
    }

    if (gvp == NULL) {
	if (prbp->prb_global_count >= prbp->prb_global_size) {
	    uint32_t newsize = prbp->prb_global_size
		? prbp->prb_global_size * 2 : 8;
	    pin_global_var_t *np = realloc(prbp->prb_globals,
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

pin_name_id_t
pin_rulebook_global_override_find (pin_rulebook_t *prbp,
                                   pin_name_id_t name_id)
{
    if (prbp == NULL)
	return pin_name_id_null_atom();
    for (uint32_t i = 0; i < prbp->prb_global_count; i++) {
	pin_global_var_t *gvp = &prbp->prb_globals[i];
	if (pin_name_id_equal(gvp->pgv_name, name_id))
	    return gvp->pgv_override ? gvp->pgv_value : pin_name_id_null_atom();
    }
    return pin_name_id_null_atom();
}

pin_name_id_t
pin_rulebook_global_find (pin_rulebook_t *prbp, pin_name_id_t name_id)
{
    if (prbp == NULL)
	return pin_name_id_null_atom();
    for (uint32_t i = 0; i < prbp->prb_global_count; i++) {
	if (pin_name_id_equal(prbp->prb_globals[i].pgv_name, name_id))
	    return prbp->prb_globals[i].pgv_value;
    }
    return pin_name_id_null_atom();
}

int
pin_rulebook_global_defined (pin_rulebook_t *prbp, pin_name_id_t name_id)
{
    if (prbp == NULL)
	return 0;
    for (uint32_t i = 0; i < prbp->prb_global_count; i++) {
	if (pin_name_id_equal(prbp->prb_globals[i].pgv_name, name_id))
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
	xo_filter_t **newp = realloc(prbp->prb_if_filters,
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

uint32_t
pin_rulebook_eval_prog_add (pin_rulebook_t *prbp, xo_eval_prog_t *prog,
			      const pin_ns_map_t *ns_bindings,
			      uint32_t ns_count)
{
    if (prbp->prb_eval_prog_count >= prbp->prb_eval_prog_size) {
	uint32_t newsize = prbp->prb_eval_prog_size
			  ? prbp->prb_eval_prog_size * 2 : 8;
	xo_eval_prog_t **newp = realloc(prbp->prb_eval_progs,
					 newsize * sizeof(*newp));
	if (newp == NULL)
	    return UINT32_MAX;
	prbp->prb_eval_progs = newp;

	pin_eval_ns_t *newns = realloc(prbp->prb_eval_ns,
					 newsize * sizeof(*newns));
	if (newns == NULL)
	    return UINT32_MAX;
	prbp->prb_eval_ns = newns;

	prbp->prb_eval_prog_size = newsize;
    }

    pin_ns_map_t *snapshot = NULL;
    if (ns_count > 0) {
	snapshot = malloc(ns_count * sizeof(*snapshot));
	if (snapshot == NULL)
	    return UINT32_MAX;
	memcpy(snapshot, ns_bindings, ns_count * sizeof(*snapshot));
    }

    uint32_t idx = prbp->prb_eval_prog_count++;
    prbp->prb_eval_progs[idx] = prog;
    prbp->prb_eval_ns[idx].pen_bindings = snapshot;
    prbp->prb_eval_ns[idx].pen_count = ns_count;
    return idx;
}

const pin_ns_map_t *
pin_rulebook_eval_prog_ns (pin_rulebook_t *prbp, uint32_t idx, uint32_t *countp)
{
    if (idx >= prbp->prb_eval_prog_count) {
	*countp = 0;
	return NULL;
    }

    *countp = prbp->prb_eval_ns[idx].pen_count;
    return prbp->prb_eval_ns[idx].pen_bindings;
}

/*
 * Structure used to retain data while reversing the script input
 * hierarchy.  We save atom numbers here, as well as a stack of open
 * tags.
 */
struct prp_stack_s {
    pa_atom_t prps_state;	/* State atom (pin_rstate_t) */
    pin_rstate_t *prps_statep;	/* State array element */
    pin_rule_id_t prps_rule;	/* Current rule atom (pin_rule_t) */
    pin_rule_id_t *prps_nextp;	/* Location to store next atom */
};

typedef struct pin_rulebook_prep_s {
    pin_rulebook_t *prp_rulebook; /* Rules we are building */
    pin_parse_t *prp_script;	 /* Parsed script "workspace" */
    pin_name_id_t prp_atom_action;	/* Cached atom numbers */
    pin_name_id_t prp_atom_id;
    pin_name_id_t prp_atom_new_state;
    pin_name_id_t prp_atom_rule;
    pin_name_id_t prp_atom_script;
    pin_name_id_t prp_atom_state;
    pin_name_id_t prp_atom_tag;
    pin_name_id_t prp_atom_use_tag;

    int prp_depth;		/* Current depth of stack */
    int prp_size;		/* Allocated entries in prp_stack */
    struct prp_stack_s *prp_stack; /* Heap-allocated stack entries */
} pin_rulebook_prep_t;

static int
pin_rulebook_prep_cb (pin_parse_t *parsep, pin_node_type_t type,
		     pin_node_id_t node_atom UNUSED, pin_node_t *nodep,
		     const char *data, void *opaque)
{
    pin_tree_t *treep = parsep->pp_insert->pin_tree;
    pin_workspace_t *pwp = treep->pt_workspace;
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

#define GET_ATTRIB(_x) pin_get_attrib_string(pwp, nodep, prep->_x)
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
    case PIN_TYPE_OPEN:
	if (pin_name_id_equal(nodep->pn_name, prep->prp_atom_script)) {
	    psu_log("prep: open: script: %s", data);
	} else if (pin_name_id_equal(nodep->pn_name, prep->prp_atom_state)) {
	    psu_log("prep: open: state: %s", data);
	    id = GET_ATTRIB(prp_atom_id);
	    action = GET_ATTRIB(prp_atom_action);
	    psu_log("prep: open: state: [%s/%s]",
		    XX(id), XX(action));

	    /* Valid input requires a good state id number */
	    pin_rstate_id_t sid = pin_rstate_id(strtol(id, NULL, 0));
	    pa_atom_t sid_n = pa_fixed_atom_of(pin_rstate_id_atom_of(sid));
	    if (sid_n > pa_fixed_max_atoms(prbp->prb_states)) {
		psu_log("state id > max: %u .vs. %u",
			sid_n, pa_fixed_max_atoms(prbp->prb_states));
		break;
	    }

	    pin_rstate_t *statep = pin_rstate_element(prbp, sid);
	    if (statep) {
		bzero(statep, sizeof(*statep));

		/* Set the stack "next" point to the first rule of the state */
		stackp->prps_nextp = &statep->prbs_first_rule;

		/* If an action was defined, build a default rule */
		if (action) {
		    pin_rule_id_t rid;
		    pin_rule_t *prp = pin_rule_alloc(prbp, &rid);
		    if (prp == NULL)
			break;

		    bzero(prp, sizeof(*prp));
		    prp->pr_flags = PRF_MATCH_ALL;
		    prp->pr_action = pin_rule_action_value(action);

		    /* Record the rule as the default for this state */
		    statep->prbs_default_rule = rid;
		}
	    }

	    /* Update prsi_max_state */
	    if (sid_n > pa_fixed_atom_of(pin_rstate_id_atom_of(
					 prbp->prb_infop->prsi_max_state)))
		prbp->prb_infop->prsi_max_state = sid;

	} else if (pin_name_id_equal(nodep->pn_name, prep->prp_atom_rule)) {
	    psu_log("prep: open: rule: %s", data);
	    tag = GET_ATTRIB(prp_atom_tag);
	    action = GET_ATTRIB(prp_atom_action);
	    new_state = GET_ATTRIB(prp_atom_new_state);
	    use_tag = GET_ATTRIB(prp_atom_use_tag);
	    psu_log("prep: open: rule: [%s/%s/%s/%s]",
		    XX(tag), XX(action), XX(new_state), XX(use_tag));

	    pin_rule_id_t rid;
	    pin_rule_t *prp = pin_rule_alloc(prbp, &rid);
	    if (prp == NULL)
		break;

	    bzero(prp, sizeof(*prp));
	    if (tag)
		pin_rule_bitmap_add(prbp, prp, tag);

	    if (action)
		prp->pr_action = pin_rule_action_value(action);
	    if (use_tag)
		prp->pr_use_tag = pin_parse_namepool_atom(prbp->prb_script, use_tag);
	    if (new_state)
		prp->pr_new_state = pin_rstate_id(strtol(new_state, NULL, 0));

	    /* Add rule to linked list of rules */
	    *stackp->prps_nextp = stackp->prps_rule = rid;
	    stackp->prps_nextp = &prp->pr_next;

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
    pin_workspace_t *pwp = input->pp_insert->pin_tree->pt_workspace;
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
pin_rule_t *
pin_rulebook_find (pin_parse_t *parsep UNUSED, pin_rulebook_t *prbp,
		  pin_rstate_t *statep,
		  pin_name_id_t name_id,
		  const char *pref UNUSED, const char *name,
		  const char *attribs UNUSED)
{
    if (prbp == NULL)		/* No rulebook means no rules */
	return NULL;

    if (statep == NULL)
	return NULL;

    pin_rule_id_t rid;
    pin_rule_t *prp;
    for (rid = statep->prbs_first_rule; !pin_rule_id_is_null(rid);
	 rid = prp->pr_next) {
	prp = pin_rulebook_rule(prbp, rid);
	if (prp == NULL)
	    continue;

	/* See if our tag is in the bitmap for this rule */
	if (!pa_bitmap_test(prbp->prb_bitmaps, prp->pr_bitmap,
			    pin_name_id_atom_of(name_id)))
	    continue;

	psu_log("rule match: %u/'%s' rule %u: action %u/%s, flags %#x, "
		"use-tag %u, new_state %u",
		pin_name_id_atom_of(name_id), name ?: "",
		pa_fixed_atom_of(pin_rule_id_atom_of(rid)),
		prp->pr_action, pin_rule_action_name(prp->pr_action),
		prp->pr_flags, pin_name_id_atom_of(prp->pr_use_tag),
		pa_fixed_atom_of(pin_rstate_id_atom_of(prp->pr_new_state)));

	return prp;		/* Success! */
    }

    /* No explicit rule matched; fall back to the state's default rule */
    if (!pin_rule_id_is_null(statep->prbs_default_rule))
	return pin_rulebook_rule(prbp, statep->prbs_default_rule);

    return NULL;
}

/*
 * Turn a bitmap in a rule into a string, expanding names
 */
static const char *
pin_rule_bitmap_string (pin_rulebook_t *prbp, pin_rule_t *prp,
			char *buf, size_t bufsiz)
{
    pa_bitmap_t *pbp = prbp->prb_bitmaps;
    pa_bitmap_id_t bitmap = prp->pr_bitmap;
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
	str = pin_parse_namepool_string(prbp->prb_script, pin_name_id(num));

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

static pin_rule_id_t
pin_rulebook_dump_rule (pin_rulebook_t *prbp, pin_rule_id_t rid, const char *tag)
{
    pin_rule_t *rulep = pin_rulebook_rule(prbp, rid);
    if (rulep == NULL)
	return pin_rule_id_null_atom();

    const char *rname = pin_rule_action_name(rulep->pr_action);
    char buf[1024];

    psu_log("    %srule %u:", tag,
	    pa_fixed_atom_of(pin_rule_id_atom_of(rid)));
    psu_log("        bitmap: %s",
	    pin_rule_bitmap_string(prbp, rulep, buf, sizeof(buf)));
    psu_log("        flags %#x, action %u/%s, use-tag %u, "
	    "new_state %u, next %u",
	    rulep->pr_flags, rulep->pr_action, rname,
	    pin_name_id_atom_of(rulep->pr_use_tag),
	    pa_fixed_atom_of(pin_rstate_id_atom_of(rulep->pr_new_state)),
	    pa_fixed_atom_of(pin_rule_id_atom_of(rulep->pr_next)));

    return rulep->pr_next;
}

/*
 * Cause sometimes you just need to see what's really going on....
 */
void
pin_rulebook_dump (pin_rulebook_t *prbp)
{
    pa_atom_t sid;
    pa_atom_t max_sid = pa_fixed_atom_of(
		pin_rstate_id_atom_of(prbp->prb_infop->prsi_max_state));
    pin_rule_id_t rid;
    pin_rstate_t *statep;

    psu_log("dumping rulebook");

    for (sid = 1; sid <= max_sid; sid++) {
	statep = (pin_rstate_t *) pa_fixed_element(prbp->prb_states, sid);
	if (statep == NULL)
	    continue;

	psu_log("state %u: flags %#x, default rule %u",
		sid, statep->prbs_flags,
		pa_fixed_atom_of(pin_rule_id_atom_of(statep->prbs_default_rule)));

	/* Dump the full set of rules */
	for (rid = statep->prbs_first_rule; !pin_rule_id_is_null(rid); )
	    rid = pin_rulebook_dump_rule(prbp, rid, "");

	/* Dump the default rule */
	if (!pin_rule_id_is_null(statep->prbs_default_rule))
	    pin_rulebook_dump_rule(prbp, statep->prbs_default_rule, "default ");
    }
}
