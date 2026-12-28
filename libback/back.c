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
 * The back type table.  Entries start with no-op operations; the
 * library that implements a back type installs its own with
 * back_info_register().
 */

#include <libpsu/psucommon.h>
#include <libback/back.h>

static void
back_update_node_noop (xmlNodePtr nodep UNUSED, back_update_t what UNUSED)
{
    return;
}

#define BACK_INFO_INIT(_name) { _name, back_update_node_noop }

back_info_t back_info_table[BACK_TYPE_MAX] = {
    [BACK_TYPE_NONE] = BACK_INFO_INIT("none"),
    [BACK_TYPE_NUS] = BACK_INFO_INIT("libnus"),
};

void
back_info_register (back_type_t type, const back_info_t *bip)
{
    back_info_t *slotp = &back_info_table[type];

    if (bip->bi_update_node)
	slotp->bi_update_node = bip->bi_update_node;
}
